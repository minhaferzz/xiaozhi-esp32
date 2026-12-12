#include "wifi_board.h"
#include "display/lcd_display.h"
#include "esp_lcd_co5300.h"

#include "codecs/box_audio_codec.h"
#include "application.h"
#include "button.h"
#include "led/single_led.h"
#include "mcp_server.h"
#include "config.h"
#include "power_save_timer.h"
#include "axp2101.h"
#include "i2c_device.h"

#include <esp_log.h>
#include <esp_lcd_panel_vendor.h>
#include <driver/i2c_master.h>
#include <driver/spi_master.h>
#include <driver/gpio.h>
#include "esp_io_expander_tca9554.h"
#include "settings.h"
#include "vector_face.h"
#include "speaker_test.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string_view>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <esp_lcd_touch_cst9217.h>
#include <esp_lvgl_port.h>
#include <lvgl.h>

#define TAG "WaveshareEsp32s3TouchAMOLED1inch75"

class Pmic : public Axp2101 {
public:
    Pmic(i2c_master_bus_handle_t i2c_bus, uint8_t addr) : Axp2101(i2c_bus, addr) {
        WriteReg(0x22, 0b110); // PWRON > OFFLEVEL as POWEROFF Source enable
        WriteReg(0x27, 0x10);  // hold 4s to power off

        // Disable All DCs but DC1
        WriteReg(0x80, 0x01);
        // Disable All LDOs
        WriteReg(0x90, 0x00);
        WriteReg(0x91, 0x00);

        // Set DC1 to 3.3V
        WriteReg(0x82, (3300 - 1500) / 100);

        // Set ALDO1 to 3.3V
        WriteReg(0x92, (3300 - 500) / 100);

        // Enable ALDO1(MIC)
        WriteReg(0x90, 0x01);

        WriteReg(0x64, 0x02); // CV charger voltage setting to 4.1V

        WriteReg(0x61, 0x02); // set Main battery precharge current to 50mA
        WriteReg(0x62, 0x08); // set Main battery charger current to 400mA ( 0x08-200mA, 0x09-300mA, 0x0A-400mA )
        WriteReg(0x63, 0x01); // set Main battery term charge current to 25mA
    }
};

#define LCD_OPCODE_WRITE_CMD (0x02ULL)
#define LCD_OPCODE_READ_CMD (0x03ULL)
#define LCD_OPCODE_WRITE_COLOR (0x32ULL)

static const co5300_lcd_init_cmd_t vendor_specific_init[] = {
    // set display to qspi mode
    {0xFE, (uint8_t[]){0x20}, 1, 0},
    {0x19, (uint8_t[]){0x10}, 1, 0},
    {0x1C, (uint8_t[]){0xA0}, 1, 0},

    {0xFE, (uint8_t[]){0x00}, 1, 0},
    {0xC4, (uint8_t[]){0x80}, 1, 0},
    {0x3A, (uint8_t[]){0x55}, 1, 0},
    {0x35, (uint8_t[]){0x00}, 1, 0},
    {0x53, (uint8_t[]){0x20}, 1, 0},
    {0x51, (uint8_t[]){0xFF}, 1, 0},
    {0x63, (uint8_t[]){0xFF}, 1, 0},
    {0x2A, (uint8_t[]){0x00, 0x06, 0x01, 0xD7}, 4, 0},
    {0x2B, (uint8_t[]){0x00, 0x00, 0x01, 0xD1}, 4, 600},
    {0x11, NULL, 0, 600},
    {0x29, NULL, 0, 0},
};

// The "-usb-bottom" build is for enclosures that mount the board with its USB port at
// the bottom: the picture is turned 90 degrees counter-clockwise, and touch with it.
static constexpr bool kUsbBottom =
    std::string_view(BOARD_NAME) == "esp32-s3-touch-amoled-1.75-usb-bottom";

// 在waveshare_amoled_1_75类之前添加新的显示类
class CustomLcdDisplay : public SpiLcdDisplay {
public:
    static void rounder_event_cb(lv_event_t* e) {
        lv_area_t* area = (lv_area_t* )lv_event_get_param(e);
        uint16_t x1 = area->x1;
        uint16_t x2 = area->x2;

        uint16_t y1 = area->y1;
        uint16_t y2 = area->y2;

        // round the start of coordinate down to the nearest 2M number
        area->x1 = (x1 >> 1) << 1;
        area->y1 = (y1 >> 1) << 1;
        // round the end of coordinate up to the nearest 2N+1 number
        area->x2 = ((x2 >> 1) << 1) + 1;
        area->y2 = ((y2 >> 1) << 1) + 1;
    }

    CustomLcdDisplay(esp_lcd_panel_io_handle_t io_handle,
                     esp_lcd_panel_handle_t panel_handle,
                     int width,
                     int height,
                     int offset_x,
                     int offset_y,
                     bool mirror_x,
                     bool mirror_y,
                     bool swap_xy)
        : SpiLcdDisplay(io_handle, panel_handle,
                        width, height, offset_x, offset_y, mirror_x, mirror_y, swap_xy) {
        // Note: UI customization should be done in SetupUI(), not in constructor
        // to ensure lvgl objects are created before accessing them
    }

    virtual void SetupUI() override {
        // Call parent SetupUI() first to create all lvgl objects
        SpiLcdDisplay::SetupUI();

        DisplayLockGuard lock(this);
        lv_obj_set_style_pad_left(status_bar_, LV_HOR_RES*  0.1, 0);
        lv_obj_set_style_pad_right(status_bar_, LV_HOR_RES*  0.1, 0);
        lv_display_add_event_cb(display_, rounder_event_cb, LV_EVENT_INVALIDATE_AREA, NULL);
        if (kUsbBottom) {
            EnableCcwRotation();
        }

#if BOARD_USE_VECTOR_FACE
        // Fullscreen animated vector face: hide the stock emoji, icons and status text.
        face_ = std::make_unique<VectorFace>(lv_screen_active(), width_, height_);
        if (emoji_box_ != nullptr) lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
        if (top_bar_ != nullptr) lv_obj_add_flag(top_bar_, LV_OBJ_FLAG_HIDDEN);
        if (status_bar_ != nullptr) lv_obj_add_flag(status_bar_, LV_OBJ_FLAG_HIDDEN);
        // Keep camera previews, system messages and the low-battery popup above the face.
        if (preview_image_ != nullptr) lv_obj_move_foreground(preview_image_);
        if (bottom_bar_ != nullptr) {
            // The stock bar runs along the bottom edge, which the round screen cuts off.
            // Show messages as a card in the middle instead, inside the visible circle.
            const int32_t card_w = width_ * 7 / 10;  // fits the circle with margin
            lv_obj_set_size(bottom_bar_, card_w, LV_SIZE_CONTENT);
            lv_obj_set_style_max_height(bottom_bar_, height_ * 7 / 10, 0);
            lv_obj_set_style_radius(bottom_bar_, 28, 0);
            lv_obj_set_style_bg_color(bottom_bar_, lv_color_black(), 0);
            lv_obj_set_style_bg_opa(bottom_bar_, LV_OPA_COVER, 0);
            lv_obj_set_style_pad_all(bottom_bar_, 16, 0);
            lv_obj_align(bottom_bar_, LV_ALIGN_CENTER, 0, 0);
            if (chat_message_label_ != nullptr) {
                lv_obj_set_width(chat_message_label_, card_w - 32);
                lv_label_set_long_mode(chat_message_label_, LV_LABEL_LONG_WRAP);
                lv_obj_set_style_text_align(chat_message_label_, LV_TEXT_ALIGN_CENTER, 0);
                lv_obj_align(chat_message_label_, LV_ALIGN_CENTER, 0, 0);
            }
            lv_obj_move_foreground(bottom_bar_);
        }
        if (low_battery_popup_ != nullptr) lv_obj_move_foreground(low_battery_popup_);
#endif
    }

private:
    // Rotation is done in software as each strip is sent, so the panel keeps its normal
    // addressing (and its 6-pixel column offset) untouched.
    static inline esp_lcd_panel_handle_t rot_panel_ = nullptr;
    static inline uint16_t* rot_buf_ = nullptr;
    static inline int32_t rot_size_ = 0;

    void EnableCcwRotation() {
        const size_t pixels = static_cast<size_t>(width_) * 20;  // matches the LVGL strip buffer
        rot_buf_ = static_cast<uint16_t*>(
            heap_caps_malloc(pixels * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
        if (rot_buf_ == nullptr) {
            ESP_LOGE("AMOLED", "No memory for screen rotation, showing unrotated");
            return;
        }
        rot_panel_ = panel_;
        rot_size_ = width_;  // square panel
        lv_display_set_flush_cb(display_, RotatedFlush);
    }

    // Replaces the port's flush: turn the strip 90 degrees counter-clockwise, swap to the
    // panel's byte order and send it. The port's transfer-done callback still signals
    // LVGL when the DMA finishes, exactly as before.
    static void RotatedFlush(lv_display_t* /*disp*/, const lv_area_t* area, uint8_t* px_map) {
        const int32_t w = lv_area_get_width(area);
        const int32_t h = lv_area_get_height(area);
        const int32_t stride = lv_draw_buf_width_to_stride(w, LV_COLOR_FORMAT_RGB565) / 2;
        const uint16_t* src = reinterpret_cast<const uint16_t*>(px_map);
        // Screen point (x, y) shows picture point (size-1-y, x): the top of the picture
        // ends up on the left edge.
        for (int32_t y = 0; y < h; y++) {
            const uint16_t* row = src + y * stride;
            for (int32_t x = 0; x < w; x++) {
                rot_buf_[(w - 1 - x) * h + y] = __builtin_bswap16(row[x]);
            }
        }
        const int32_t x1 = area->y1;
        const int32_t y1 = rot_size_ - 1 - area->x2;
        esp_lcd_panel_draw_bitmap(rot_panel_, x1, y1, x1 + h, y1 + w, rot_buf_);
    }

public:
#if BOARD_USE_VECTOR_FACE
    virtual bool SetEmotion(const char* emotion) override {
        if (face_ == nullptr) {
            return SpiLcdDisplay::SetEmotion(emotion);
        }
        DisplayLockGuard lock(this);
        face_->SetEmotion(emotion);
        return true;
    }

    // Face only: hide the user/assistant subtitles, but still show system messages
    // (activation codes, Wi-Fi setup hints) so the device stays usable.
    virtual void SetChatMessage(const char* role, const char* content) override {
        if (face_ != nullptr && role != nullptr && strcmp(role, "system") != 0) {
            content = "";
        }
        SpiLcdDisplay::SetChatMessage(role, content);
        SyncMessageCard();
    }

    virtual void RemoveChatMessage(const char* role, const char* content) override {
        SpiLcdDisplay::RemoveChatMessage(role, content);
        SyncMessageCard();
    }

    virtual void ClearChatMessages() override {
        SpiLcdDisplay::ClearChatMessages();
        SyncMessageCard();
    }

private:
    // Keep the message card centred (the stock code re-anchors it to the bottom edge)
    // and hide the eyes while it is on screen, so setup text is easy to read.
    void SyncMessageCard() {
        if (face_ == nullptr || bottom_bar_ == nullptr) {
            return;
        }
        DisplayLockGuard lock(this);
        lv_obj_align(bottom_bar_, LV_ALIGN_CENTER, 0, 0);
        if (lv_obj_has_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_remove_flag(face_->root(), LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(face_->root(), LV_OBJ_FLAG_HIDDEN);
        }
    }

    std::unique_ptr<VectorFace> face_;
#endif
};

// Passes speech to the speaker unchanged, and tells the face how loud each chunk is
// so the eyes can move with the voice.
class VoiceLevelAudioCodec : public BoxAudioCodec {
public:
    using BoxAudioCodec::BoxAudioCodec;

    virtual void OutputData(std::vector<int16_t>& data) override {
        if (!data.empty()) {
            // ~50 dB (rms 316) is quiet, ~75 dB (rms 5600) is loud speech.
            VectorFace::SetVoiceLevel(Level(data.data(), data.size(), 1, 50.0f, 25.0f));
        }
        BoxAudioCodec::OutputData(data);
    }

    // Microphone: drives the listening dot. Samples are interleaved mic / speaker
    // echo, so only the first channel is measured.
    virtual bool InputData(std::vector<int16_t>& data) override {
        bool ok = BoxAudioCodec::InputData(data);
        const int channels = std::max(1, input_channels());
        if (ok && data.size() >= (size_t)channels) {
            float db = Db(data.data(), data.size(), channels);
            // Below the floor (room noise) nothing shows; a voice nearby fills the bands.
            VectorFace::SetMicLevel(std::clamp((db - kMicFloorDb) / kMicRangeDb, 0.0f, 1.0f));
            // Log the loudest chunk every ~3 s, to tune the floor on a real unit.
            mic_peak_db_ = std::max(mic_peak_db_, db);
            int64_t now_ms = esp_timer_get_time() / 1000;
            if (now_ms - mic_log_ms_ >= 3000) {
                ESP_LOGI("Mic", "peak %.1f dB (floor %.0f, full at %.0f)", mic_peak_db_,
                         kMicFloorDb, kMicFloorDb + kMicRangeDb);
                mic_peak_db_ = 0;
                mic_log_ms_ = now_ms;
            }
        }
        return ok;
    }

private:
    static constexpr float kMicFloorDb = 48.0f;  // measured: room 20-50 dB, voice 55-80 dB
    static constexpr float kMicRangeDb = 24.0f;
    float mic_peak_db_ = 0;
    int64_t mic_log_ms_ = 0;

    static float Db(const int16_t* d, size_t n, int stride) {
        int64_t sum = 0;
        size_t count = 0;
        for (size_t i = 0; i < n; i += stride, count++) {
            sum += (int32_t)d[i] * d[i];
        }
        float rms = sqrtf((float)sum / count);
        return 20.0f * log10f(rms + 1.0f);
    }
    static float Level(const int16_t* d, size_t n, int stride, float floor_db, float range_db) {
        return std::clamp((Db(d, n, stride) - floor_db) / range_db, 0.0f, 1.0f);
    }
};

// QMI8658 motion sensor on the shared I2C bus. Feeds the face two things: how far the
// robot is tilted from the way it normally sits, and when it is shaken.
class MotionSensor {
public:
    // Flip either sign if the eyes glance uphill instead of downhill on your unit.
    static constexpr float kRollSign = 1.0f;   // left/right tilt
    static constexpr float kPitchSign = 1.0f;  // tip back/forward

    static void Start(i2c_master_bus_handle_t bus) {
        if (!Open(bus)) {
            ESP_LOGW("Motion", "QMI8658 not found, tilt and shake reactions disabled");
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(30));  // first sample after power-up
        // Pick the byte order that reads ~1 g at rest (chips/settings differ).
        Vec le{}, be{};
        big_endian_ = false;
        bool ok = ReadAccel(le);
        big_endian_ = true;
        ok = ok && ReadAccel(be);
        auto err = [](const Vec& v) { return fabsf(sqrtf(v.x * v.x + v.y * v.y + v.z * v.z) - 1.0f); };
        big_endian_ = ok && err(be) < err(le);
        const Vec& g = big_endian_ ? be : le;
        ESP_LOGI("Motion", "QMI8658 ready, %s-endian, gravity %.2f %.2f %.2f g",
                 big_endian_ ? "big" : "little", g.x, g.y, g.z);
        xTaskCreate(Task, "motion", 3072, nullptr, 2, nullptr);
    }

private:
    struct Vec { float x, y, z; };
    static inline i2c_master_dev_handle_t dev_ = nullptr;
    static inline bool big_endian_ = false;

    static esp_err_t Write(uint8_t reg, uint8_t value) {
        const uint8_t data[] = {reg, value};
        return i2c_master_transmit(dev_, data, sizeof(data), 50);
    }
    static esp_err_t Read(uint8_t reg, uint8_t* data, size_t len) {
        return i2c_master_transmit_receive(dev_, &reg, 1, data, len, 50);
    }

    static bool Open(i2c_master_bus_handle_t bus) {
        for (uint8_t address : {uint8_t{0x6B}, uint8_t{0x6A}}) {
            if (i2c_master_probe(bus, address, 50) != ESP_OK) {
                continue;
            }
            i2c_device_config_t cfg = {};
            cfg.device_address = address;
            cfg.scl_speed_hz = 400000;
            if (i2c_master_bus_add_device(bus, &cfg, &dev_) != ESP_OK) {
                return false;
            }
            uint8_t id = 0;
            // Who-am-I 0x05; then auto-increment + little-endian, +/-8 g at 250 Hz,
            // accelerometer on.
            esp_err_t id_err = Read(0x00, &id, 1);
            ESP_LOGI("Motion", "Sensor at 0x%02x, id 0x%02x (%s)", address, id, esp_err_to_name(id_err));
            if (id_err == ESP_OK && id == 0x05 && Write(0x02, 0x40) == ESP_OK &&
                Write(0x03, 0x25) == ESP_OK && Write(0x08, 0x01) == ESP_OK) {
                return true;
            }
            i2c_master_bus_rm_device(dev_);
            dev_ = nullptr;
            return false;
        }
        return false;
    }

    static bool ReadAccel(Vec& a) {  // in g
        uint8_t d[6];
        if (Read(0x35, d, sizeof(d)) != ESP_OK) {
            return false;
        }
        auto axis = [&](int i) {
            uint16_t raw = big_endian_ ? (d[i] << 8) | d[i + 1] : d[i] | (d[i + 1] << 8);
            return (int16_t)raw / 4096.0f;
        };
        a = {axis(0), axis(2), axis(4)};
        return true;
    }

    // Degrees past a small dead zone, scaled so ~25 degrees is a full glance.
    static float Glance(float sin_angle) {
        float deg = asinf(std::clamp(sin_angle, -1.0f, 1.0f)) * 57.2958f;
        float mag = std::clamp((fabsf(deg) - 3.0f) / 22.0f, 0.0f, 1.0f);
        return deg < 0 ? -mag : mag;
    }

    static void Task(void*) {
        Vec g{}, rest{}, prev{};
        bool first = true;
        float shake_energy = 0;
        uint32_t log_count = 0;
        int64_t last_shake_ms = -10000;
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(40));
            Vec a;
            if (!ReadAccel(a)) {
                continue;
            }
            if (first) {
                g = rest = prev = a;
                first = false;
                continue;
            }

            // Shake: lots of fast change in a short time (a single bump is not enough).
            float jolt = fabsf(a.x - prev.x) + fabsf(a.y - prev.y) + fabsf(a.z - prev.z);
            prev = a;
            shake_energy = shake_energy * 0.7f + jolt;
            int64_t now_ms = esp_timer_get_time() / 1000;
            if (shake_energy > 3.0f && now_ms - last_shake_ms > 3000) {
                last_shake_ms = now_ms;
                VectorFace::Shake();
                ESP_LOGI("Motion", "Shake (energy %.1f)", shake_energy);
            }

            // Gravity, smoothed.
            g.x += (a.x - g.x) * 0.3f;
            g.y += (a.y - g.y) * 0.3f;
            g.z += (a.z - g.z) * 0.3f;
            float g_len = sqrtf(g.x * g.x + g.y * g.y + g.z * g.z);
            float rest_len = sqrtf(rest.x * rest.x + rest.y * rest.y + rest.z * rest.z);
            if (g_len < 0.5f || rest_len < 0.5f) {
                VectorFace::SetTilt(0, 0);  // free fall or mid-shake: no clear "down"
                continue;
            }
            // How far each screen edge dipped compared with the resting pose, the same way
            // whether it stands, leans back or lies flat. On this board the sensor's x axis
            // runs along the panel's up/down and y along its left/right (measured).
            float dx = g.x / g_len - rest.x / rest_len;  // + = panel bottom dipped
            float dy = g.y / g_len - rest.y / rest_len;  // + = panel right dipped
            float dz = g.z / g_len - rest.z / rest_len;

            // "Rest" is whatever pose it settles in: small tilts re-centre slowly (~20 s),
            // a whole new pose (over ~20-35 degrees, like laying it down) is learned in ~2 s.
            float change = sqrtf(dx * dx + dy * dy + dz * dz);
            float k = 0.002f + 0.02f * std::clamp((change - 0.35f) / 0.25f, 0.0f, 1.0f);
            rest.x += (g.x - rest.x) * k;
            rest.y += (g.y - rest.y) * k;
            rest.z += (g.z - rest.z) * k;

            // Picture turned CCW in the usb-bottom build: its right is the panel's top,
            // its bottom the panel's right.
            float tx = kUsbBottom ? -dx : dy;
            float ty = kUsbBottom ? dy : dx;
            tx = kRollSign * Glance(tx);
            ty = kPitchSign * Glance(ty);
            VectorFace::SetTilt(tx, ty);
            if (++log_count % 75 == 0) {  // every ~3 s, to tune tilt on a real unit
                ESP_LOGI("Motion", "g %.2f %.2f %.2f  rest %.2f %.2f %.2f  look %.2f %.2f", g.x,
                         g.y, g.z, rest.x, rest.y, rest.z, tx, ty);
            }
        }
    }
};

class CustomBacklight : public Backlight {
public:
    CustomBacklight(esp_lcd_panel_io_handle_t panel_io) : Backlight(), panel_io_(panel_io) {}

protected:
    esp_lcd_panel_io_handle_t panel_io_;

    virtual void SetBrightnessImpl(uint8_t brightness) override {
        auto display = Board::GetInstance().GetDisplay();
        DisplayLockGuard lock(display);
        uint8_t data[1] = {((uint8_t)((255*  brightness) / 100))};
        int lcd_cmd = 0x51;
        lcd_cmd &= 0xff;
        lcd_cmd <<= 8;
        lcd_cmd |= LCD_OPCODE_WRITE_CMD << 24;
        esp_lcd_panel_io_tx_param(panel_io_, lcd_cmd, &data, sizeof(data));
    }
};

class WaveshareEsp32s3TouchAMOLED1inch75 : public WifiBoard {
private:
    i2c_master_bus_handle_t i2c_bus_;
    Pmic* pmic_ = nullptr;
    Button boot_button_;
    CustomLcdDisplay* display_;
    CustomBacklight* backlight_;
    esp_io_expander_handle_t io_expander = NULL;
    PowerSaveTimer* power_save_timer_;

    void InitializePowerSaveTimer() {
        power_save_timer_ = new PowerSaveTimer(-1, 60, 300);
        power_save_timer_->OnEnterSleepMode([this]() {
            GetDisplay()->SetPowerSaveMode(true);
            GetBacklight()->SetBrightness(20); });
        power_save_timer_->OnExitSleepMode([this]() {
            GetDisplay()->SetPowerSaveMode(false);
            GetBacklight()->RestoreBrightness(); });
        power_save_timer_->OnShutdownRequest([this](){ 
            pmic_->PowerOff(); });
        power_save_timer_->SetEnabled(true);
    }

    void InitializeCodecI2c() {
        // Initialize I2C peripheral
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_));
        // A restart can land mid-transfer while a chip on this bus (power, touch, motion
        // sensor) is still powered and holding the data line low. Clock it free before
        // talking to anything, or the first write fails and the board restarts forever.
        esp_err_t err = i2c_master_bus_reset(i2c_bus_);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "I2C bus reset: %s", esp_err_to_name(err));
        }
    }

    void InitializeTca9554(void) {
        esp_err_t ret = esp_io_expander_new_i2c_tca9554(i2c_bus_, I2C_ADDRESS, &io_expander);
        if (ret != ESP_OK)
            ESP_LOGE(TAG, "TCA9554 create returned error");
        ret = esp_io_expander_set_dir(io_expander, IO_EXPANDER_PIN_NUM_4, IO_EXPANDER_INPUT);
        ESP_ERROR_CHECK(ret);
    }

    void InitializeAxp2101() {
        ESP_LOGI(TAG, "Init AXP2101");
        // After a reset that lands while the power chip is mid-transfer, it can stay
        // silent for a moment. Give it up to ~2 s (freeing the bus between tries)
        // instead of failing the first write and restarting in a loop.
        for (int attempt = 1; attempt <= 20; attempt++) {
            esp_err_t err = i2c_master_probe(i2c_bus_, 0x34, 50);
            if (err == ESP_OK) {
                if (attempt > 1) {
                    ESP_LOGW(TAG, "AXP2101 answered on try %d", attempt);
                }
                break;
            }
            ESP_LOGW(TAG, "AXP2101 not answering (try %d): %s, SDA=%d SCL=%d", attempt,
                     esp_err_to_name(err), gpio_get_level(AUDIO_CODEC_I2C_SDA_PIN),
                     gpio_get_level(AUDIO_CODEC_I2C_SCL_PIN));
            i2c_master_bus_reset(i2c_bus_);
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        pmic_ = new Pmic(i2c_bus_, 0x34);
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.sclk_io_num = EXAMPLE_PIN_NUM_LCD_PCLK;
        buscfg.data0_io_num = EXAMPLE_PIN_NUM_LCD_DATA0;
        buscfg.data1_io_num = EXAMPLE_PIN_NUM_LCD_DATA1;
        buscfg.data2_io_num = EXAMPLE_PIN_NUM_LCD_DATA2;
        buscfg.data3_io_num = EXAMPLE_PIN_NUM_LCD_DATA3;
        buscfg.max_transfer_sz = DISPLAY_WIDTH*  DISPLAY_HEIGHT*  sizeof(uint16_t);
        buscfg.flags = SPICOMMON_BUSFLAG_QUAD;
        ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });

        // Hold BOOT while the robot is idle: play the speaker test (speaker_test.h).
        boot_button_.OnLongPress([this]() {
            if (Application::GetInstance().GetDeviceState() == kDeviceStateIdle) {
                SpeakerTest::Start(GetAudioCodec());
            }
        });

#if CONFIG_USE_DEVICE_AEC
        boot_button_.OnDoubleClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateIdle) {
                app.SetAecMode(app.GetAecMode() == kAecOff ? kAecOnDeviceSide : kAecOff);
            }
        });
#endif
    }

    void InitializeDisplay() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;

        // 液晶屏控制IO初始化
        ESP_LOGD(TAG, "Install panel IO");
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = EXAMPLE_PIN_NUM_LCD_CS;
        io_config.dc_gpio_num = GPIO_NUM_NC;
        io_config.spi_mode = 0;
        io_config.pclk_hz = 40 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 32;
        io_config.lcd_param_bits = 8;
        io_config.flags.quad_mode = true;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI2_HOST, &io_config, &panel_io));

        // 初始化液晶屏驱动芯片
        ESP_LOGD(TAG, "Install LCD driver");
        const co5300_vendor_config_t vendor_config = {
            .init_cmds = &vendor_specific_init[0],
            .init_cmds_size = sizeof(vendor_specific_init) / sizeof(co5300_lcd_init_cmd_t),
            .flags = {
                .use_qspi_interface = 1,
            }};

        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = EXAMPLE_PIN_NUM_LCD_RST;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = 16;
        panel_config.vendor_config = (void* )&vendor_config;
        ESP_ERROR_CHECK(esp_lcd_new_panel_co5300(panel_io, &panel_config, &panel));
        esp_lcd_panel_set_gap(panel, 0x06, 0);
        esp_lcd_panel_reset(panel);
        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, false);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        esp_lcd_panel_disp_on_off(panel, true);
        display_ = new CustomLcdDisplay(panel_io, panel,
                                        DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
        backlight_ = new CustomBacklight(panel_io);
        backlight_->RestoreBrightness();
    }

    void InitializeTouch() {
        esp_lcd_touch_handle_t tp;
        esp_lcd_touch_config_t tp_cfg = {
            .x_max = DISPLAY_WIDTH - 1,
            .y_max = DISPLAY_HEIGHT - 1,
            .rst_gpio_num = PIN_NUM_TOUCH_RST,
            .int_gpio_num = PIN_NUM_TOUCH_INT,
            .levels = {
                .reset = 0,
                .interrupt = 0,
            },
            // Mirroring is applied first, then the swap: with the picture turned
            // counter-clockwise, picture (x, y) = (raw y, x_max - raw x).
            .flags = {
                .swap_xy = kUsbBottom ? 1u : 0u,
                .mirror_x = 1,
                .mirror_y = kUsbBottom ? 0u : 1u,
            },
        };
        esp_lcd_panel_io_handle_t tp_io_handle = NULL;
        esp_lcd_panel_io_i2c_config_t tp_io_config = ESP_LCD_TOUCH_IO_I2C_CST9217_CONFIG();
        tp_io_config.scl_speed_hz = 400*  1000;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c_bus_, &tp_io_config, &tp_io_handle));
        ESP_LOGI(TAG, "Initialize touch controller");
        ESP_ERROR_CHECK(esp_lcd_touch_new_i2c_cst9217(tp_io_handle, &tp_cfg, &tp));
        const lvgl_port_touch_cfg_t touch_cfg = {
            .disp = lv_display_get_default(),
            .handle = tp,
        };
        lvgl_port_add_touch(&touch_cfg);
        ESP_LOGI(TAG, "Touch panel initialized successfully");
    }

    // 初始化工具
    void InitializeTools() {
        auto &mcp_server = McpServer::GetInstance();
        mcp_server.AddTool("self.system.reconfigure_wifi",
            "End this conversation and enter WiFi configuration mode.\n"
            "**CAUTION** You must ask the user to confirm this action.",
            PropertyList(), [this](const PropertyList& properties) {
                EnterWifiConfigMode();
                return true;
            });
        mcp_server.AddTool("self.speaker.test",
            "Play a speaker test: a chime, tone steps from low to high, a sweep and "
            "loudness steps, about 20 seconds. It starts once this conversation has ended "
            "and the robot is idle, so tell the user it will play after you say goodbye, "
            "and to listen for buzzing or rattling.",
            PropertyList(), [this](const PropertyList& properties) {
                return SpeakerTest::Start(GetAudioCodec());
            });
    }

public:
    WaveshareEsp32s3TouchAMOLED1inch75() : boot_button_(BOOT_BUTTON_GPIO) {
        InitializePowerSaveTimer();
        InitializeCodecI2c();
#if CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75
        InitializeTca9554();
#endif
        InitializeAxp2101();
        InitializeSpi();
        InitializeDisplay();
        InitializeTouch();
        MotionSensor::Start(i2c_bus_);
        InitializeButtons();
        InitializeTools();
    }

    virtual AudioCodec* GetAudioCodec() override {
        static VoiceLevelAudioCodec audio_codec(
            i2c_bus_, 
            AUDIO_INPUT_SAMPLE_RATE, 
            AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK, 
            AUDIO_I2S_GPIO_BCLK, 
            AUDIO_I2S_GPIO_WS, 
            AUDIO_I2S_GPIO_DOUT, 
            AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN, 
            AUDIO_CODEC_ES8311_ADDR, 
            AUDIO_CODEC_ES7210_ADDR, 
            AUDIO_INPUT_REFERENCE);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    virtual Backlight* GetBacklight() override {
        return backlight_;
    }

    virtual bool GetBatteryLevel(int &level, bool &charging, bool &discharging) override {
        // Sleep and auto power-off only on battery. Start from "unknown" so the first
        // check applies the real power source: a robot that starts up already plugged
        // in must turn the sleep timer off too, not just one that gets plugged in later.
        static int last_discharging = -1;
        charging = pmic_->IsCharging();
        discharging = pmic_->IsDischarging();
        if ((int)discharging != last_discharging) {
            power_save_timer_->SetEnabled(discharging);
            last_discharging = discharging;
        }

        level = pmic_->GetBatteryLevel();
        return true;
    }

    virtual void SetPowerSaveLevel(PowerSaveLevel level) override {
        if (level != PowerSaveLevel::LOW_POWER) {
            power_save_timer_->WakeUp();
        }
        WifiBoard::SetPowerSaveLevel(level);
    }
};

DECLARE_BOARD(WaveshareEsp32s3TouchAMOLED1inch75);
