#pragma once

#include <lvgl.h>

#include <atomic>
#include <cstdint>

// A cute, fully vector robot face: two big flat eyes with eyelids, crescent
// smiling eyes and tears. Expressions are interpolated, the eyes blink and glance
// around on their own, and they react to listening / speaking.
//
// Rendering: the whole face is one LVGL object painted in its own draw callback with
// plain fills and triangles (no shadows, transforms or corner masks), and only the
// pixels that changed since the last frame are invalidated.
//
// All methods must be called with the LVGL lock held.
class VectorFace {
public:
    VectorFace(lv_obj_t* parent, int width, int height);
    ~VectorFace();

    VectorFace(const VectorFace&) = delete;
    VectorFace& operator=(const VectorFace&) = delete;

    // Accepts the standard xiaozhi emotion names; unknown names fall back to neutral.
    void SetEmotion(const char* emotion);
    lv_obj_t* root() const { return root_; }

    // Loudness (0..1) of the speech currently going to the speaker. Called from the
    // audio task for every chunk it plays; safe to call from any task, no lock needed.
    static void SetVoiceLevel(float level);
    // Loudness (0..1) at the microphone; it nods along while you speak. Any task.
    static void SetMicLevel(float level);

    // Motion sensor input, safe to call from any task. Tilt is -1..1 per axis (+x: the
    // right side is lower, +y: the top is tipped away); the eyes glance toward the low
    // side while idle. Shake() makes the face dizzy for a moment.
    static void SetTilt(float x, float y);
    static void Shake();

    // Every member is a float so the whole struct can be interpolated element-wise.
    struct EyeParams {
        float w, h;        // size in design pixels (466px reference)
        float radius;      // corner roundness, 0..0.5 of the shorter side
        float top_lid;     // 0..1, how far the upper lid comes down
        float top_angle;   // degrees; positive = inner corner lower (angry)
        float smile;       // 0..1; 1 = crescent smiling eye (the eye squashes shut, then
                           // pops open as a crescent once this passes 0.5)
        float dx, dy;      // offset from the eye's rest position
    };
    enum class Motion : uint8_t { kNone, kBounce, kPulse, kTremble, kBreathe };

    struct FaceParams {
        EyeParams left, right;
        float r, g, b;  // eye colour
    };

private:
    // Integer screen geometry for one eye, computed once per frame. Compared with
    // memcmp to decide whether anything needs to be redrawn.
    struct EyeFrame {
        lv_area_t eye;
        int32_t radius;
        bool top_on, smile_on;
        lv_point_t top[4];      // quad: top-left, top-right, bottom-right, bottom-left
        lv_area_t smile_outer;  // crescent = top half of this circle...
        lv_area_t smile_inner;  // ...minus this lower, larger circle
        int32_t smile_base_y;   // the crescent's flat base line (tips)
    };
    struct Frame {
        EyeFrame eyes[2];
        lv_color_t color;
        bool tear_on;
        lv_area_t tear;
        lv_opa_t tear_opa;
    };

    static void TimerCb(lv_timer_t* timer);
    static void TouchCb(lv_event_t* e);
    void OnTouch(lv_event_code_t code, const lv_point_t& p);
    int EyeAt(const lv_point_t& p) const;  // 0 = left eye, 1 = right eye, -1 = neither
    void Poke(int eye, uint32_t now);
    void SetOverride(const EyeParams& eyes, uint8_t r, uint8_t g, uint8_t b, Motion motion,
                     uint32_t duration_ms, bool hold);
    static void DrawCb(lv_event_t* e);
    void Tick();
    void Draw(lv_layer_t* layer);
    void BuildEye(EyeFrame& f, const EyeParams& p, float cx, float cy, float blink, float look_x,
                  float look_y, float scale, bool mirror);
    void InvalidateEye(const EyeFrame& f);

    lv_obj_t* root_ = nullptr;
    lv_timer_t* timer_ = nullptr;

    int width_, height_;
    float s_;  // design-to-screen scale

    Frame frame_{};
    bool have_frame_ = false;

    FaceParams cur_{};
    FaceParams target_{};
    Motion motion_ = Motion::kNone;
    bool tears_ = false;
    bool idle_life_ = true;  // blinks + glances

    float look_x_ = 0, look_y_ = 0, look_tx_ = 0, look_ty_ = 0;
    uint32_t next_look_ms_ = 0;
    uint32_t next_blink_ms_ = 0;
    uint32_t blink_start_ms_ = 0;
    bool blinking_ = false;
    bool double_blink_ = false;
    uint32_t tear_start_ms_ = 0;
    float state_scale_ = 1.0f;
    float voice_env_ = 0.0f;  // smoothed voice level, drives the talking bounce
    float tilt_look_x_ = 0.0f, tilt_look_y_ = 0.0f;
    uint32_t last_log_ms_ = 0;
    uint32_t seen_shakes_ = 0;
    uint32_t dizzy_start_ms_ = 0;
    bool dizzy_ = false;
    float dizzy_amt_ = 0.0f;  // 0..1 blend toward the dizzy eye shape

    // Touch reactions: a temporary face on top of the current emotion.
    bool override_on_ = false;
    bool override_hold_ = false;  // stays while the finger is still petting
    uint32_t override_until_ = 0;
    FaceParams override_face_{};
    Motion override_motion_ = Motion::kNone;
    int poke_eye_ = -1;
    uint32_t poke_until_ = 0;
    uint32_t poke_times_[3] = {};  // last three pokes, for "annoyed"
    int poke_count_ = 0;
    bool touching_ = false, petting_ = false;
    uint32_t touch_down_ms_ = 0;
    lv_point_t touch_start_{}, touch_last_{};
    int32_t drag_px_ = 0;

    float listen_amt_ = 0.0f;  // eases the listening pose in and out
    float mic_env_ = 0.0f;  // smoothed microphone level

    static std::atomic<float> mic_level_;
    static std::atomic<uint32_t> mic_ms_;
    static std::atomic<float> voice_level_;
    static std::atomic<uint32_t> voice_ms_;  // lv_tick of the last chunk
    static std::atomic<float> tilt_x_, tilt_y_;
    static std::atomic<uint32_t> shakes_;
};
