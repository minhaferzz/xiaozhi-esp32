#include "vector_face.h"

#include <esp_log.h>
#include <esp_random.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "application.h"

namespace {

constexpr float kPi = 3.14159265f;
constexpr uint32_t kFrameMs = 33;          // ~30 fps
constexpr uint32_t kBlinkMs = 170;
constexpr float kEyeSpacing = 92.0f;       // half distance between eye centres (design px)
constexpr float kEyeCenterY = -6.0f;       // eyes sit slightly above the middle
constexpr float kLookRangeX = 34.0f;
constexpr float kLookRangeY = 24.0f;
constexpr float kTiltRangeX = 56.0f;  // design px the eyes travel for a full tilt
constexpr float kTiltRangeY = 40.0f;
// Listening: small nods while you speak.
constexpr float kNodDepth = 12.0f;       // design px the eyes dip at full voice
constexpr float kPetDistance = 60.0f;      // design px of stroking before it counts as petting
constexpr float kTapSlop = 20.0f;          // design px a tap may wander
constexpr uint32_t kTapMaxMs = 500;
constexpr uint32_t kPetAfterglowMs = 1200; // happy eyes after the finger lifts
constexpr uint32_t kPokeMs = 600;
constexpr uint32_t kAnnoyedWindowMs = 1500;  // three pokes within this...
constexpr uint32_t kAnnoyedMs = 1800;        // ...make it annoyed for this long
constexpr float kPokeHalfW = 65.0f, kPokeHalfH = 80.0f;
constexpr uint32_t kDizzyMs = 2600;        // whole dizzy reaction
constexpr uint32_t kDizzyHoldMs = 2000;    // droopy lids, then ease back
constexpr float kDizzyOrbit = 16.0f;       // design px the eyes circle by
constexpr uint32_t kVoiceTimeoutMs = 150;   // no audio for this long = silence
constexpr float kLidOverhang = 2.0f;       // lids reach this far past the eye (design px)

using EyeParams = VectorFace::EyeParams;
using FaceParams = VectorFace::FaceParams;

//                            w     h   rad  top  angle smile dx   dy
constexpr EyeParams kNeutral{120, 150, .45f, 0, 0, 0, 0, 0};
constexpr EyeParams kHappy{128, 136, .50f, 0, 0, 1, 0, 0};
constexpr EyeParams kLaugh{138, 136, .50f, 0, 0, 1, 0, -6};
constexpr EyeParams kSad{116, 138, .45f, .36f, -18, 0, 0, 12};
constexpr EyeParams kAngry{124, 132, .36f, .42f, 24, 0, 0, 4};
constexpr EyeParams kLove{128, 136, .50f, 0, 0, 1, 0, 0};
constexpr EyeParams kShyL{112, 122, .50f, 0, 0, 1, 10, 18};
constexpr EyeParams kShyR{112, 122, .50f, 0, 0, 1, -10, 18};  // dx is mirrored: same way
constexpr EyeParams kSurprised{140, 176, .50f, 0, 0, 0, 0, -6};
constexpr EyeParams kShocked{150, 188, .50f, 0, 0, 0, 0, -10};
constexpr EyeParams kThinkL{118, 140, .45f, .22f, -8, 0, 18, -20};
constexpr EyeParams kThinkR{118, 140, .45f, .10f, 0, 0, -18, -20};  // dx mirrored
constexpr EyeParams kWinkClosed{128, 136, .50f, 0, 0, 1, 0, 4};
constexpr EyeParams kCool{132, 112, .22f, .44f, 0, 0, 0, 6};
constexpr EyeParams kRelaxed{126, 122, .50f, .38f, 0, 0, 0, 6};
constexpr EyeParams kConfident{126, 124, .36f, .30f, 8, 0, 0, 0};
constexpr EyeParams kSleepy{126, 16, .50f, 0, 0, 0, 0, 22};
constexpr EyeParams kSillyBig{142, 172, .50f, 0, 0, 0, -4, -6};
constexpr EyeParams kSillySmall{88, 100, .50f, 0, 0, 0, 6, 14};
constexpr EyeParams kConfusedL{120, 150, .45f, .22f, -10, 0, 0, 0};
constexpr EyeParams kConfusedR{104, 118, .45f, 0, 0, 0, 0, -10};

struct Rgb {
    float r, g, b;
};
constexpr Rgb kCyan{70, 232, 255};
constexpr Rgb kPink{255, 110, 175};
constexpr Rgb kRed{255, 90, 74};
constexpr Rgb kBlue{110, 165, 255};
constexpr Rgb kYellow{255, 214, 80};
constexpr Rgb kGreen{120, 255, 170};
constexpr Rgb kDim{60, 170, 200};

using Motion = VectorFace::Motion;

struct Expression {
    const char* name;
    EyeParams left, right;  // `right` is mirrored horizontally when applied
    Rgb color;
    Motion motion;
    bool tears;
    bool idle_life;
};

const Expression kExpressions[] = {
    {"neutral", kNeutral, kNeutral, kCyan, Motion::kNone, false, true},
    {"happy", kHappy, kHappy, kCyan, Motion::kNone, false, true},
    {"laughing", kLaugh, kLaugh, kCyan, Motion::kBounce, false, false},
    {"funny", kLaugh, kHappy, kYellow, Motion::kBounce, false, false},
    {"sad", kSad, kSad, kBlue, Motion::kNone, false, true},
    {"crying", kSad, kSad, kBlue, Motion::kTremble, true, false},
    {"angry", kAngry, kAngry, kRed, Motion::kTremble, false, false},
    {"loving", kLove, kLove, kPink, Motion::kPulse, false, true},
    {"embarrassed", kShyL, kShyR, kPink, Motion::kNone, false, true},
    {"surprised", kSurprised, kSurprised, kCyan, Motion::kNone, false, true},
    {"shocked", kShocked, kShocked, kCyan, Motion::kTremble, false, false},
    {"thinking", kThinkL, kThinkR, kCyan, Motion::kNone, false, false},
    {"winking", kWinkClosed, kNeutral, kCyan, Motion::kNone, false, false},
    {"cool", kCool, kCool, kCyan, Motion::kNone, false, true},
    {"relaxed", kRelaxed, kRelaxed, kCyan, Motion::kBreathe, false, true},
    {"delicious", kHappy, kHappy, kYellow, Motion::kBounce, false, false},
    {"kissy", kWinkClosed, kHappy, kPink, Motion::kPulse, false, false},
    {"confident", kConfident, kConfident, kCyan, Motion::kNone, false, true},
    {"sleepy", kSleepy, kSleepy, kDim, Motion::kBreathe, false, false},
    {"silly", kSillyBig, kSillySmall, kGreen, Motion::kBounce, false, false},
    {"confused", kConfusedL, kConfusedR, kCyan, Motion::kNone, false, true},
};

const Expression& FindExpression(const char* name) {
    if (name != nullptr) {
        for (const auto& e : kExpressions) {
            if (strcmp(e.name, name) == 0) {
                return e;
            }
        }
    }
    return kExpressions[0];
}

uint32_t RandRange(uint32_t lo, uint32_t hi) { return lo + esp_random() % (hi - lo + 1); }

float RandUnit() { return (esp_random() % 2001) / 1000.0f - 1.0f; }  // -1..1

void Lerp(FaceParams& cur, const FaceParams& target, float k) {
    static_assert(sizeof(FaceParams) % sizeof(float) == 0, "FaceParams must be all floats");
    auto* c = reinterpret_cast<float*>(&cur);
    auto* t = reinterpret_cast<const float*>(&target);
    for (size_t i = 0; i < sizeof(FaceParams) / sizeof(float); i++) {
        c[i] += (t[i] - c[i]) * k;
    }
}

int R(float v) { return static_cast<int>(lroundf(v)); }

lv_area_t MakeArea(float x, float y, float w, float h) {
    lv_area_t a;
    a.x1 = R(x);
    a.y1 = R(y);
    a.x2 = a.x1 + std::max(R(w), 1) - 1;
    a.y2 = a.y1 + std::max(R(h), 1) - 1;
    return a;
}

lv_area_t Grow(const lv_area_t& a, int32_t d) {
    return lv_area_t{a.x1 - d, a.y1 - d, a.x2 + d, a.y2 + d};
}

void FillRect(lv_layer_t* layer, const lv_area_t& a, int32_t radius, lv_color_t color,
              lv_opa_t opa) {
    if (opa == 0) {
        return;
    }
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_color = color;
    dsc.bg_opa = opa;
    dsc.radius = radius;
    lv_draw_rect(layer, &dsc, &a);
}

void FillTriangle(lv_layer_t* layer, lv_point_t a, lv_point_t b, lv_point_t c, lv_color_t color) {
    lv_draw_triangle_dsc_t dsc;
    lv_draw_triangle_dsc_init(&dsc);
    dsc.color = color;
    dsc.opa = LV_OPA_COVER;
    dsc.p[0].x = a.x;
    dsc.p[0].y = a.y;
    dsc.p[1].x = b.x;
    dsc.p[1].y = b.y;
    dsc.p[2].x = c.x;
    dsc.p[2].y = c.y;
    lv_draw_triangle(layer, &dsc);
}

}  // namespace

std::atomic<float> VectorFace::voice_level_{0.0f};
std::atomic<uint32_t> VectorFace::voice_ms_{0};

std::atomic<float> VectorFace::tilt_x_{0.0f};
std::atomic<float> VectorFace::tilt_y_{0.0f};
std::atomic<uint32_t> VectorFace::shakes_{0};

void VectorFace::SetTilt(float x, float y) {
    tilt_x_.store(x, std::memory_order_relaxed);
    tilt_y_.store(y, std::memory_order_relaxed);
}

void VectorFace::Shake() {
    shakes_.fetch_add(1, std::memory_order_relaxed);
}

std::atomic<float> VectorFace::mic_level_{0.0f};
std::atomic<uint32_t> VectorFace::mic_ms_{0};

void VectorFace::SetMicLevel(float level) {
    mic_level_.store(level, std::memory_order_relaxed);
    mic_ms_.store(lv_tick_get(), std::memory_order_relaxed);
}

void VectorFace::SetVoiceLevel(float level) {
    voice_level_.store(level, std::memory_order_relaxed);
    voice_ms_.store(lv_tick_get(), std::memory_order_relaxed);
}

VectorFace::VectorFace(lv_obj_t* parent, int width, int height)
    : width_(width), height_(height), s_(std::min(width, height) / 466.0f) {
    root_ = lv_obj_create(parent);
    lv_obj_remove_style_all(root_);
    lv_obj_set_style_bg_color(root_, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_remove_flag(root_, (lv_obj_flag_t)(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    lv_obj_set_size(root_, width, height);
    lv_obj_set_pos(root_, 0, 0);
    lv_obj_add_event_cb(root_, DrawCb, LV_EVENT_DRAW_MAIN, this);
    // Touch: taps, pokes and petting. No scroll chaining, so a stroke never turns into
    // a scroll of the screen behind.
    lv_obj_add_flag(root_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(root_, (lv_obj_flag_t)(LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_GESTURE_BUBBLE));
    lv_obj_add_event_cb(root_, TouchCb, LV_EVENT_PRESSED, this);
    lv_obj_add_event_cb(root_, TouchCb, LV_EVENT_PRESSING, this);
    lv_obj_add_event_cb(root_, TouchCb, LV_EVENT_RELEASED, this);
    lv_obj_add_event_cb(root_, TouchCb, LV_EVENT_PRESS_LOST, this);

    SetEmotion("neutral");
    cur_ = target_;
    uint32_t now = lv_tick_get();
    next_blink_ms_ = now + 1500;
    next_look_ms_ = now + 2500;

    Tick();  // build the first frame before anything is drawn
    timer_ = lv_timer_create(TimerCb, kFrameMs, this);
}

VectorFace::~VectorFace() {
    if (timer_ != nullptr) {
        lv_timer_delete(timer_);
    }
    if (root_ != nullptr) {
        lv_obj_delete(root_);
    }
}

void VectorFace::SetEmotion(const char* emotion) {
    const Expression& e = FindExpression(emotion);
    target_.left = e.left;
    target_.right = e.right;
    target_.r = e.color.r;
    target_.g = e.color.g;
    target_.b = e.color.b;
    motion_ = e.motion;
    idle_life_ = e.idle_life;
    if (e.tears && !tears_) {
        tear_start_ms_ = lv_tick_get();
    }
    tears_ = e.tears;
    if (!idle_life_) {
        look_tx_ = 0;
        look_ty_ = 0;
    }
}

void VectorFace::TimerCb(lv_timer_t* timer) {
    static_cast<VectorFace*>(lv_timer_get_user_data(timer))->Tick();
}

void VectorFace::DrawCb(lv_event_t* e) {
    static_cast<VectorFace*>(lv_event_get_user_data(e))->Draw(lv_event_get_layer(e));
}

namespace {
// Dizzy: slightly squashed eyes with droopy, level lids.
constexpr VectorFace::EyeParams kDizzyEye{118, 128, .45f, .18f, 0, 0, 0, 0};

VectorFace::EyeParams Mix(const VectorFace::EyeParams& a, const VectorFace::EyeParams& b,
                          float k) {
    VectorFace::EyeParams o = a;
    const float* pb = &b.w;
    float* po = &o.w;
    for (size_t i = 0; i < sizeof(o) / sizeof(float); i++) {
        po[i] += (pb[i] - po[i]) * k;
    }
    return o;
}
}  // namespace

void VectorFace::TouchCb(lv_event_t* e) {
    lv_indev_t* indev = lv_indev_active();
    if (indev == nullptr) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    static_cast<VectorFace*>(lv_event_get_user_data(e))->OnTouch(lv_event_get_code(e), p);
}

void VectorFace::OnTouch(lv_event_code_t code, const lv_point_t& p) {
    const uint32_t now = lv_tick_get();
    switch (code) {
        case LV_EVENT_PRESSED:
            touching_ = true;
            petting_ = false;
            touch_down_ms_ = now;
            touch_start_ = touch_last_ = p;
            drag_px_ = 0;
            break;
        case LV_EVENT_PRESSING:
            if (!touching_) {
                break;
            }
            drag_px_ += std::abs(p.x - touch_last_.x) + std::abs(p.y - touch_last_.y);
            touch_last_ = p;
            if (!petting_ && drag_px_ > kPetDistance * s_) {
                petting_ = true;  // pink happy eyes, hopping, while the stroking goes on
                SetOverride(kHappy, kPink.r, kPink.g, kPink.b, Motion::kBounce, 0, true);
            }
            break;
        case LV_EVENT_RELEASED:
        case LV_EVENT_PRESS_LOST: {
            if (!touching_) {
                break;
            }
            touching_ = false;
            if (petting_) {
                petting_ = false;
                SetOverride(kHappy, kCyan.r, kCyan.g, kCyan.b, Motion::kNone, kPetAfterglowMs,
                            false);
                break;
            }
            const bool tap = code == LV_EVENT_RELEASED && drag_px_ <= kTapSlop * s_ &&
                             now - touch_down_ms_ <= kTapMaxMs;
            if (!tap) {
                break;
            }
            int eye = EyeAt(touch_start_);
            if (eye >= 0) {
                Poke(eye, now);
            } else {
                // Same as the BOOT button: start talking, or interrupt it.
                Application::GetInstance().ToggleChatState();
            }
            break;
        }
        default:
            break;
    }
}

int VectorFace::EyeAt(const lv_point_t& p) const {
    if (!have_frame_) {
        return -1;
    }
    for (int i = 0; i < 2; i++) {
        const lv_area_t& a = frame_.eyes[i].eye;
        const float cx = (a.x1 + a.x2) / 2.0f, cy = (a.y1 + a.y2) / 2.0f;
        if (fabsf(p.x - cx) <= kPokeHalfW * s_ && fabsf(p.y - cy) <= kPokeHalfH * s_) {
            return i;
        }
    }
    return -1;
}

void VectorFace::Poke(int eye, uint32_t now) {
    poke_times_[poke_count_ % 3] = now;
    poke_count_++;
    if (poke_count_ >= 3 && now - poke_times_[poke_count_ % 3] <= kAnnoyedWindowMs) {
        // The oldest of the last three was recent enough: that's enough poking.
        poke_count_ = 0;
        poke_until_ = 0;
        SetOverride(kAngry, kRed.r, kRed.g, kRed.b, Motion::kNone, kAnnoyedMs, false);
        return;
    }
    poke_eye_ = eye;
    poke_until_ = now + kPokeMs;
}

void VectorFace::SetOverride(const EyeParams& eyes, uint8_t r, uint8_t g, uint8_t b,
                             Motion motion, uint32_t duration_ms, bool hold) {
    override_face_.left = eyes;
    override_face_.right = eyes;
    override_face_.r = r;
    override_face_.g = g;
    override_face_.b = b;
    override_motion_ = motion;
    override_hold_ = hold;
    override_until_ = lv_tick_get() + duration_ms;
    override_on_ = true;
}

void VectorFace::Tick() {
    const uint32_t now = lv_tick_get();
    const float t = now / 1000.0f;
    const DeviceState state = Application::GetInstance().GetDeviceState();
    const bool sleepy = motion_ == Motion::kBreathe && target_.left.h < 40;

    // Ease toward the target expression, or a touch reaction sitting on top of it.
    FaceParams goal = target_;
    Motion motion = motion_;
    bool tears = tears_;
    if (override_on_ && !override_hold_ && (int32_t)(now - override_until_) >= 0) {
        override_on_ = false;
    }
    if (override_on_) {
        goal = override_face_;
        motion = override_motion_;
        tears = false;
    }
    if (poke_eye_ >= 0 && (int32_t)(now - poke_until_) >= 0) {
        poke_eye_ = -1;
    }
    if (poke_eye_ >= 0) {  // squint just the poked eye
        EyeParams& e = poke_eye_ == 0 ? goal.left : goal.right;
        e.h = 14;
        e.smile = 0;
        e.top_lid = 0;
    }
    Lerp(cur_, goal, 0.22f);

    // Listening: eyes open a touch wider and focus forward.
    float want_scale = (state == kDeviceStateListening) ? 1.07f : 1.0f;
    state_scale_ += (want_scale - state_scale_) * 0.2f;

    // Motion sensor: only while idle, so it never interrupts listening or talking.
    const bool idle = state == kDeviceStateIdle && !sleepy;
    const uint32_t shakes = shakes_.load(std::memory_order_relaxed);
    if (shakes != seen_shakes_) {
        seen_shakes_ = shakes;
        if (idle) {
            dizzy_ = true;
            dizzy_start_ms_ = now;
        }
    }
    const uint32_t dizzy_ms = now - dizzy_start_ms_;
    if (dizzy_ && (!idle || dizzy_ms >= kDizzyMs)) {
        dizzy_ = false;
    }
    dizzy_amt_ += ((dizzy_ && dizzy_ms < kDizzyHoldMs ? 1.0f : 0.0f) - dizzy_amt_) * 0.2f;
    // Eyes circle in opposite directions, slowing to a stop.
    const float orbit = dizzy_ ? (1.0f - dizzy_ms / (float)kDizzyMs) * kDizzyOrbit : 0.0f;

    float want_tx = 0.0f, want_ty = 0.0f;
    if (idle && !dizzy_) {
        want_tx = tilt_x_.load(std::memory_order_relaxed);
        want_ty = tilt_y_.load(std::memory_order_relaxed);
    }
    tilt_look_x_ += (want_tx - tilt_look_x_) * 0.15f;
    tilt_look_y_ += (want_ty - tilt_look_y_) * 0.15f;
    const bool tilted = fabsf(tilt_look_x_) > 0.1f || fabsf(tilt_look_y_) > 0.1f;

    // Glances (paused while tilted or dizzy, so those read clearly).
    bool can_glance = idle_life_ && !sleepy && state != kDeviceStateListening && !tilted &&
                      !dizzy_;
    if (can_glance && (int32_t)(now - next_look_ms_) >= 0) {
        if (esp_random() % 3 == 0) {
            look_tx_ = 0;
            look_ty_ = 0;
        } else {
            look_tx_ = RandUnit();
            look_ty_ = RandUnit() * 0.7f;
        }
        next_look_ms_ = now + RandRange(1200, 4200);
    } else if (!can_glance) {
        look_tx_ = 0;
        look_ty_ = 0;
    }
    if (state == kDeviceStateConnecting) {
        look_tx_ = 0.6f;  // "hmm, let me think"
        look_ty_ = -0.8f;
    }
    look_x_ += (look_tx_ - look_x_) * 0.35f;
    look_y_ += (look_ty_ - look_y_) * 0.35f;

    // Blinks.
    float blink = 1.0f;
    if (!sleepy) {
        if (!blinking_ && (int32_t)(now - next_blink_ms_) >= 0) {
            blinking_ = true;
            blink_start_ms_ = now;
        }
        if (blinking_) {
            float p = (now - blink_start_ms_) / (float)kBlinkMs;
            if (p >= 1.0f) {
                blinking_ = false;
                if (!double_blink_ && esp_random() % 5 == 0) {
                    double_blink_ = true;
                    next_blink_ms_ = now + 90;
                } else {
                    double_blink_ = false;
                    next_blink_ms_ = now + RandRange(2200, 6000);
                }
            } else {
                blink = 1.0f - sinf(p * kPi) * 0.93f;
            }
        }
    }

    // Body motion.
    float bob = 0, jitter = 0, scale = state_scale_;
    switch (motion) {
        case Motion::kBounce:
            bob = -fabsf(sinf(t * 9.0f)) * 10.0f;
            break;
        case Motion::kPulse:
            scale *= 1.0f + sinf(t * 6.0f) * 0.04f;
            break;
        case Motion::kTremble:
            jitter = sinf(t * 47.0f) * 1.6f;
            break;
        case Motion::kBreathe:
            bob = sinf(t * 1.6f) * 4.0f;
            break;
        default:
            break;
    }
    // Talking: the eyes squash and hop with the voice itself, and settle in pauses.
    float voice = 0.0f;
    if (state == kDeviceStateSpeaking &&
        now - voice_ms_.load(std::memory_order_relaxed) < kVoiceTimeoutMs) {
        voice = voice_level_.load(std::memory_order_relaxed);
    }
    voice_env_ += (voice - voice_env_) * (voice > voice_env_ ? 0.55f : 0.28f);
    if (voice_env_ < 0.01f) {
        voice_env_ = 0.0f;  // let the face settle completely between sentences
    }
    bob -= voice_env_ * 9.0f;

    // Listening: it perks up a little and nods along with your voice, holding still
    // while you pause.
    const bool listening = state == kDeviceStateListening;
    listen_amt_ += ((listening ? 1.0f : 0.0f) - listen_amt_) * 0.12f;
    float mic = 0.0f;
    if (listening && now - mic_ms_.load(std::memory_order_relaxed) < kVoiceTimeoutMs) {
        mic = mic_level_.load(std::memory_order_relaxed);
    }
    mic_env_ += (mic - mic_env_) * (mic > mic_env_ ? 0.45f : 0.25f);
    if (mic_env_ < 0.01f) {
        mic_env_ = 0.0f;
    }
    bob += mic_env_ * kNodDepth - listen_amt_ * 4.0f;  // nod down; perk up a little

    const float cx = width_ / 2.0f;
    const float cy = height_ / 2.0f + (kEyeCenterY + bob) * s_;
    // Tilt has its own, larger reach than the random glances, so it reads as gravity.
    const float lx = (look_x_ * kLookRangeX + tilt_look_x_ * kTiltRangeX + jitter) * s_;
    const float ly = (look_y_ * kLookRangeY + tilt_look_y_ * kTiltRangeY) * s_;
    if (now - last_log_ms_ >= 3000) {
        last_log_ms_ = now;
        ESP_LOGI("Face", "state %d idle %d dizzy %d tilt in %.2f %.2f shown %.2f %.2f",
                 (int)state, idle, dizzy_, want_tx, want_ty, tilt_look_x_, tilt_look_y_);
    }
    const float spin = t * 7.0f;
    const float ox = cosf(spin) * orbit * s_, oy = sinf(spin) * orbit * s_;

    EyeParams left = cur_.left, right = cur_.right;
    if (dizzy_amt_ > 0.01f) {
        left = Mix(left, kDizzyEye, dizzy_amt_);
        right = Mix(right, kDizzyEye, dizzy_amt_);
    }

    Frame f;
    memset(&f, 0, sizeof(f));  // padding too, so memcmp below is meaningful
    f.color = lv_color_make(R(cur_.r), R(cur_.g), R(cur_.b));
    BuildEye(f.eyes[0], left, cx - kEyeSpacing * s_, cy, blink, lx + ox, ly + oy, scale, false);
    BuildEye(f.eyes[1], right, cx + kEyeSpacing * s_, cy, blink, lx - ox, ly - oy, scale, true);


    // Tears roll from under the left eye.
    if (tears) {
        const uint32_t period = 1400;
        float p = ((now - tear_start_ms_) % period) / (float)period;
        const lv_area_t& eye = f.eyes[0].eye;
        float ex = eye.x1 + (eye.x2 - eye.x1) * 0.7f;
        float ey = eye.y2 + 6 * s_ + p * 90 * s_;
        f.tear_on = true;
        f.tear = MakeArea(ex, ey, 16 * s_, 22 * s_);
        f.tear_opa = R((1.0f - p) * 230);
    }

    // Only touch the display when the picture actually changed.
    if (have_frame_ && memcmp(&f, &frame_, sizeof(f)) == 0) {
        return;
    }
    if (have_frame_) {
        InvalidateEye(frame_.eyes[0]);
        InvalidateEye(frame_.eyes[1]);
        if (frame_.tear_on) {
            lv_obj_invalidate_area(root_, &frame_.tear);
        }
    }
    frame_ = f;
    have_frame_ = true;
    InvalidateEye(frame_.eyes[0]);
    InvalidateEye(frame_.eyes[1]);
    if (frame_.tear_on) {
        lv_obj_invalidate_area(root_, &frame_.tear);
    }
}

void VectorFace::BuildEye(EyeFrame& f, const EyeParams& p, float cx, float cy, float blink,
                          float look_x, float look_y, float scale, bool mirror) {
    const float dir = mirror ? -1.0f : 1.0f;
    const float w = p.w * s_ * scale * (1.0f + 0.06f * voice_env_);  // voice squash: wider...
    const float ecx = cx + p.dx * dir * s_ + look_x;
    const float ecy = cy + p.dy * s_ + look_y;

    // Smiling eye: past the half-way point the eye is drawn as a crescent (the top of
    // a circle with a larger circle cut out below it, so the tips taper to points).
    if (p.smile >= 0.5f) {
        const float pop = std::min((p.smile - 0.5f) * 2.0f, 1.0f);
        const float r = w / 2 * (0.75f + 0.25f * pop);
        const float ccy = ecy + r * 0.35f;
        const float d = r * 0.75f;                   // inner circle sits this far lower
        const float ri = sqrtf(r * r + d * d);        // ...and passes through both tips
        f.smile_on = true;
        f.smile_outer = MakeArea(ecx - r, ccy - r, 2 * r, 2 * r);
        f.smile_inner = MakeArea(ecx - ri, ccy + d - ri, 2 * ri, 2 * ri);
        f.smile_base_y = R(ccy);
        f.eye = MakeArea(ecx - r, ccy - r, 2 * r, r);  // bounding box, for invalidation
        return;
    }

    // Normal eye. On the way into a smile it squashes shut first, like a blink.
    const float squash = std::min(p.smile * 2.0f, 1.0f);
    const float full_h = p.h * s_ * scale * (1.0f - 0.14f * voice_env_);  // ...and shorter
    const float h = std::max(full_h * blink * (1.0f - 0.96f * squash), 6.0f * s_);
    const float x0 = ecx - w / 2, y0 = ecy - h / 2;

    f.eye = MakeArea(x0, y0, w, h);
    f.radius = R(p.radius * std::min(w, h));

    // Upper lid: everything above a tilted line `top_lid` down the eye. It reaches a
    // little past the eye so no anti-aliased sliver of the covered part shows.
    f.top_on = p.top_lid > 0.01f;
    if (f.top_on) {
        const float g = kLidOverhang * s_ + 1;
        const float yc = y0 + p.top_lid * h;
        const float slope = tanf(p.top_angle * dir * kPi / 180.0f);
        const float xl = x0 - g, xr = x0 + w + g, yt = y0 - g;
        auto line_y = [&](float x) { return R(std::clamp(yc + slope * (x - ecx), yt, y0 + h)); };
        f.top[0] = {R(xl), R(yt)};
        f.top[1] = {R(xr), R(yt)};
        f.top[2] = {R(xr), line_y(xr)};
        f.top[3] = {R(xl), line_y(xl)};
    }
}

void VectorFace::InvalidateEye(const EyeFrame& f) {
    lv_area_t a = Grow(f.eye, R(kLidOverhang * s_) + 3);
    lv_obj_invalidate_area(root_, &a);
}

void VectorFace::Draw(lv_layer_t* layer) {
    if (!have_frame_) {
        return;
    }
    const lv_color_t black = lv_color_black();

    for (const EyeFrame& f : frame_.eyes) {
        if (f.smile_on) {
            // Top half of the outer circle...
            lv_area_t saved = layer->_clip_area;
            lv_area_t clip = saved;
            clip.y2 = std::min(saved.y2, f.smile_base_y);
            if (clip.y1 <= clip.y2) {
                layer->_clip_area = clip;
                FillRect(layer, f.smile_outer, LV_RADIUS_CIRCLE, frame_.color, LV_OPA_COVER);
                layer->_clip_area = saved;
            }
            // ...minus the lower circle, which leaves the crescent.
            FillRect(layer, f.smile_inner, LV_RADIUS_CIRCLE, black, LV_OPA_COVER);
            continue;
        }

        FillRect(layer, f.eye, f.radius, frame_.color, LV_OPA_COVER);

        if (f.top_on) {
            FillTriangle(layer, f.top[0], f.top[1], f.top[2], black);
            FillTriangle(layer, f.top[0], f.top[2], f.top[3], black);
        }
    }

    if (frame_.tear_on) {
        FillRect(layer, frame_.tear, LV_RADIUS_CIRCLE, lv_color_make(120, 190, 255),
                 frame_.tear_opa);
    }
}
