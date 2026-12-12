#include "speaker_test.h"

#include "application.h"
#include "assets/lang_config.h"
#include "audio_codec.h"

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

namespace {

constexpr char TAG[] = "SpeakerTest";
constexpr float kTwoPi = 6.28318530718f;
constexpr int kWaitForIdleMs = 120000;

std::atomic<bool> running{false};

// Writes tones to the codec in 20 ms chunks. Gives up (aborted() turns true) as soon
// as the robot leaves the idle state, so the test never talks over a conversation.
class ToneWriter {
public:
    explicit ToneWriter(AudioCodec* codec)
        : codec_(codec), rate_(codec->output_sample_rate()), chunk_(rate_ / 50) {
        buf_.reserve(chunk_);
    }

    bool aborted() const { return aborted_; }

    // A sine wave of `amp` (0..1 of full scale) for `ms`. If f1 differs from f0 the
    // pitch glides from f0 to f1 evenly per octave, logging the frequency each second.
    // Short fades at both ends keep it from clicking.
    void Tone(float f0, float f1, float amp, int ms) {
        const int n = rate_ * ms / 1000;
        const int fade = rate_ * 8 / 1000;
        const bool sweep = f0 != f1;
        int next_log = sweep ? 0 : n;
        for (int i = 0; i < n && !aborted_; i++) {
            float f = sweep ? f0 * powf(f1 / f0, (float)i / n) : f0;
            if (i >= next_log) {
                ESP_LOGI(TAG, "  sweep at %.0f Hz", f);
                next_log += rate_;
            }
            float env = std::min({1.0f, (float)i / fade, (float)(n - i) / fade});
            buf_.push_back((int16_t)(32767.0f * amp * env * sinf(phase_)));
            phase_ += kTwoPi * f / rate_;
            if (phase_ > kTwoPi) {
                phase_ -= kTwoPi;
            }
            if ((int)buf_.size() == chunk_) {
                Flush();
            }
        }
        Flush();
        phase_ = 0;
    }

    void Silence(int ms) { Tone(0, 0, 0, ms); }

private:
    AudioCodec* codec_;
    int rate_;
    int chunk_;
    float phase_ = 0;
    bool aborted_ = false;
    std::vector<int16_t> buf_;

    void Flush() {
        if (buf_.empty()) {
            return;
        }
        if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
            ESP_LOGI(TAG, "Robot is busy, stopping the test");
            aborted_ = true;
            buf_.clear();
            return;
        }
        // The audio service powers the output down after a while with no speech.
        if (!codec_->output_enabled()) {
            codec_->EnableOutput(true);
        }
        codec_->OutputData(buf_);
        buf_.clear();
    }
};

bool WaitUntilIdle() {
    auto& app = Application::GetInstance();
    for (int waited = 0; waited < kWaitForIdleMs; waited += 100) {
        if (app.GetDeviceState() == kDeviceStateIdle && app.GetAudioService().IsPlaybackIdle()) {
            vTaskDelay(pdMS_TO_TICKS(500));  // let the last sound finish ringing out
            return app.GetDeviceState() == kDeviceStateIdle;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return false;
}

void Run(AudioCodec* codec) {
    if (!WaitUntilIdle()) {
        ESP_LOGW(TAG, "Robot never went idle, skipping the speaker test");
        return;
    }
    const bool was_enabled = codec->output_enabled();
    ToneWriter w(codec);
    ESP_LOGI(TAG, "Speaker test, %d Hz, volume %d", codec->output_sample_rate(),
             codec->output_volume());

    ESP_LOGI(TAG, "1/5 chime");
    for (float f : {523.25f, 659.25f, 783.99f, 1046.5f}) {
        w.Tone(f, f, 0.5f, 180);
        w.Silence(40);
    }
    w.Silence(500);

    ESP_LOGI(TAG, "2/5 tone steps");
    for (float f : {100.0f, 200.0f, 400.0f, 800.0f, 1600.0f, 3200.0f, 6400.0f}) {
        if (w.aborted()) {
            break;
        }
        ESP_LOGI(TAG, "  %.0f Hz", f);
        w.Tone(f, f, 0.6f, 600);
        w.Silence(150);
    }
    w.Silence(500);

    if (!w.aborted()) {
        ESP_LOGI(TAG, "3/5 sweep 80 Hz -> 12 kHz");
    }
    w.Tone(80, 12000, 0.5f, 8000);
    w.Silence(500);

    if (!w.aborted()) {
        ESP_LOGI(TAG, "4/5 loudness steps at 1 kHz");
    }
    for (float amp : {0.1f, 0.25f, 0.5f, 0.75f, 0.95f}) {
        if (w.aborted()) {
            break;
        }
        ESP_LOGI(TAG, "  %.0f%% of full scale", amp * 100);
        w.Tone(1000, 1000, amp, 700);
        w.Silence(200);
    }
    w.Silence(300);

    if (!was_enabled && !w.aborted()) {
        // Hand the output back powered down, the way the audio service left it.
        codec->EnableOutput(false);
    }
    if (!w.aborted()) {
        ESP_LOGI(TAG, "5/5 stock sound through the normal playback path");
        Application::GetInstance().PlaySound(Lang::Sounds::OGG_SUCCESS);
        ESP_LOGI(TAG, "Speaker test done");
    }
}

}  // namespace

namespace SpeakerTest {

bool Start(AudioCodec* codec) {
    if (running.exchange(true)) {
        return false;
    }
    xTaskCreate(
        [](void* arg) {
            Run(static_cast<AudioCodec*>(arg));
            running = false;
            vTaskDelete(nullptr);
        },
        "speaker_test", 4096, codec, 3, nullptr);
    return true;
}

}  // namespace SpeakerTest
