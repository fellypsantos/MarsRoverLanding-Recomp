// marsrover - synthetic skeleton (step 3.4) and menu hands (step 3.5)
//
// sub_82CCDA08 is the XDK's NuiSkeletonGetNextFrame(timeout_ms, frame*). It
// copies a 0xAB0-byte NUI_SKELETON_FRAME out of the tracker's ring (filled by
// the depth pipeline, which never runs here because the camera has no frames).
// Its only caller is sub_82B741B8, once per game tick (sub_82AF1F20 ->
// sub_82B758B0 -> sub_82B74F10). Everything after it is the game's own code:
// sub_82BA8D60 turns the raw frame into the game's 0xB10 frame, giving each
// tracking ID a player object (stride 0x1C64) whose pointer lands at
// +0x48 + 4*slot, and sub_82B757B8 publishes it for sub_82B74498.
//
// Here the whole function is replaced: a gamepad-driven skeleton is written in
// the console layout (big endian), at 30 Hz like the sensor. Between frames it
// answers E_PENDING, as the original does with a zero timeout.
//
// Raw layout (same as NUI_SKELETON_FRAME of the PC SDK 1.x, 16-byte aligned):
//   +0x00 i64 liTimeStamp (ms)    +0x08 dwFrameNumber   +0x0C dwFlags
//   +0x10 vFloorClipPlane         +0x20 vNormalToGravity
//   +0x30 + i*0x1C0 NUI_SKELETON_DATA[6]:
//     +0x000 eTrackingState (2 = TRACKED)   +0x004 dwTrackingID
//     +0x008 dwEnrollmentIndex              +0x00C dwUserIndex
//     +0x010 Position                       +0x020 SkeletonPositions[20]
//     +0x160 eSkeletonPositionTrackingState[20]   +0x1B0 dwQualityFlags
//
// Skeleton space: metres, camera at the origin, +y up, +z away from the camera
// towards the player, +x to the sensor's left (the player's right).
//
// Gamepad:
//   left / right stick   raise that hand and move it in front of the body
//   LB / RB              raise that hand without moving the stick
//   LT / RT              push that hand forward (the Kinect menus' "press")
// A raised hand drives the menu cursor (hover a button to select it).
//   View/Back            toggle BODY mode: left stick moves the whole body
//                        (x/z), right stick leans the upper body; hands down
//                        (on release; View/Back + Start opens the settings)
//
// Player options live in the settings window (marsrover_settings.cpp, F1 or
// View/Back + Start): background_input, auto_mode, quick_start, kinect,
// kinect_smooth, stick_curve. The old MARSROVER_* names of those still work.
//
// Environment (tests and debugging):
//   MARSROVER_SKELETON=0        synthetic skeleton off (the original runs)
//   MARSROVER_HANDS=0           hand processor hook off (no menu cursor)
//   MARSROVER_HOLD=l|r|lr       keep that hand raised (tests without a pad)
//   MARSROVER_RSTICK=x,y        pin the right stick (also MARSROVER_LSTICK)
//   MARSROVER_MODE=body         start in body mode
//
// Phase 5: with the Kinect for Windows runtime 1.8 and a sensor, the frame
// comes from the real Kinect whenever it tracks somebody (see FillFrame).

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <xinput.h>

#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>
#include <rex/types.h>

#include "generated/default/marsrover_funcs.h"
#include "marsrover_kinect.h"
#include "marsrover_menunav.h"
#include "marsrover_options.h"
#include "marsrover_scriptdump.h"

namespace {

using rex::be_f32;
using rex::be_u32;
using rex::be_u64;
using rex::u32;
using rex::u64;
using rex::u8;

#define SKEL_LOG(n, fmt, ...)                                                     \
  REXLOG_CAT_FIRST(::rex::log::cpu, ::rex::log::Level::kInfo, n, "[skel] " fmt \
                   __VA_OPT__(, ) __VA_ARGS__)

constexpr u32 kS_OK = 0x00000000;
constexpr u32 kE_POINTER = 0x80070057;  // What the original returns for a null frame.
constexpr u32 kE_PENDING = 0x8000000A;

constexpr u32 kFrameSize = 0xAB0;
constexpr u32 kSkeletonOffset = 0x30;
constexpr u32 kSkeletonStride = 0x1C0;
constexpr u32 kSkeletonCount = 6;
constexpr u32 kJointCount = 20;

constexpr u32 kTracked = 2;           // NUI_SKELETON_TRACKED / NUI_SKELETON_POSITION_TRACKED
constexpr u32 kTrackingId = 1;        // Any stable non-zero id.
constexpr double kFramePeriodMs = 1000.0 / 30.0;

enum Joint : u32 {
  kHipCenter, kSpine, kShoulderCenter, kHead,
  kShoulderLeft, kElbowLeft, kWristLeft, kHandLeft,
  kShoulderRight, kElbowRight, kWristRight, kHandRight,
  kHipLeft, kKneeLeft, kAnkleLeft, kFootLeft,
  kHipRight, kKneeRight, kAnkleRight, kFootRight,
};

struct Vec3 {
  float x = 0, y = 0, z = 0;
};

Vec3 Lerp(const Vec3& a, const Vec3& b, float t) {
  return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}

// The camera is 0.8 m above the floor and level; the player stands 2.2 m away.
constexpr float kCameraHeight = 0.8f;
constexpr float kPlayerDistance = 2.2f;

// Neutral standing pose, arms down. x > 0 is the player's right.
Vec3 NeutralJoint(u32 joint) {
  const float z = kPlayerDistance;
  auto at = [&](float x, float height, float dz = 0.0f) {
    return Vec3{x, height - kCameraHeight, z + dz};
  };
  switch (joint) {
    case kHipCenter: return at(0.0f, 0.95f);
    case kSpine: return at(0.0f, 1.15f);
    case kShoulderCenter: return at(0.0f, 1.45f);
    case kHead: return at(0.0f, 1.65f);
    case kShoulderLeft: return at(-0.18f, 1.42f);
    case kElbowLeft: return at(-0.22f, 1.15f);
    case kWristLeft: return at(-0.24f, 0.92f);
    case kHandLeft: return at(-0.25f, 0.85f, -0.02f);
    case kShoulderRight: return at(0.18f, 1.42f);
    case kElbowRight: return at(0.22f, 1.15f);
    case kWristRight: return at(0.24f, 0.92f);
    case kHandRight: return at(0.25f, 0.85f, -0.02f);
    case kHipLeft: return at(-0.09f, 0.92f);
    case kKneeLeft: return at(-0.10f, 0.50f, -0.02f);
    case kAnkleLeft: return at(-0.10f, 0.08f);
    case kFootLeft: return at(-0.10f, 0.03f, -0.08f);
    case kHipRight: return at(0.09f, 0.92f);
    case kKneeRight: return at(0.10f, 0.50f, -0.02f);
    case kAnkleRight: return at(0.10f, 0.08f);
    case kFootRight: return at(0.10f, 0.03f, -0.08f);
    default: return at(0.0f, 1.0f);
  }
}

// ---------------------------------------------------------------------------
// Gamepad, read straight from XInput (the game does not use it for menus).

using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

XInputGetStateFn LoadXInput() {
  for (const wchar_t* dll : {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"}) {
    if (HMODULE module = LoadLibraryW(dll)) {
      if (auto fn = reinterpret_cast<XInputGetStateFn>(GetProcAddress(module, "XInputGetState"))) {
        SKEL_LOG(1, "gamepad through XInputGetState of {}",
                 std::string(dll, dll + wcslen(dll)));
        return fn;
      }
    }
  }
  SKEL_LOG(1, "no XInput DLL: the skeleton stays in the neutral pose");
  return nullptr;
}

struct Pad {
  bool connected = false;
  float lx = 0, ly = 0, rx = 0, ry = 0;  // -1..1, deadzone removed
  float lt = 0, rt = 0;                  // 0..1
  bool lb = false, rb = false;
  bool back = false;                     // View/Back held
};

// Body mode (step 3.6): View/Back toggles between moving the hands (menus) and
// moving the whole body (the entry phase steers with HIP_CENTER's position,
// read by the script through UGestureManager::GetJointPosition(0)).
// MARSROVER_MODE=body starts in body mode.
// MARSROVER_MODE=body@N switches to body mode N seconds after the first
// skeleton frame (tests: menus first, then the entry phase).
std::atomic<bool> g_body_mode{[] {
  char buf[16] = {};
  GetEnvironmentVariableA("MARSROVER_MODE", buf, sizeof(buf));
  return std::string(buf) == "body";
}()};

float BodyModeAfter() {
  static const float after = [] {
    char buf[16] = {};
    float s = -1.0f;
    if (GetEnvironmentVariableA("MARSROVER_MODE", buf, sizeof(buf))) {
      std::sscanf(buf, "body@%f", &s);
    }
    return s;
  }();
  return after;
}

// MARSROVER_BODY_SWEEP=x|z|y (1 = x): in body mode the body sways on that axis
// with a 6 s period: x sideways, z forward/back, y crouching. For test runs
// without a controller. Returns 0 when off.
char BodySweep() {
  static const char axis = [] {
    char buf[8] = {};
    if (!GetEnvironmentVariableA("MARSROVER_BODY_SWEEP", buf, sizeof(buf))) {
      return '\0';
    }
    return buf[0] == '1' ? 'x' : buf[0];
  }();
  return axis;
}

// Automatic mode (step 3.7). The script asks UGestureManager::GetJointPosition
// for joints, and the phases differ in which ones they ask for (log 037):
//   atmospheric entry   HIP_CENTER only, about 30 times a second
//   powered descent     HIP_CENTER, HEAD and both hands (about 120 a second)
//   menus, parachute    none (a few stray HIP_CENTER reads between phases)
// So "the hip is read steadily and no other joint is" means body mode. Every
// 0.5 s the reads of that window are classified; two windows in a row of the
// same kind switch the mode, only on a change of phase, so View/Back still
// overrides until the next phase. marsrover.auto_mode (settings) turns it off.
std::atomic<u32> g_hip_reads{0};
std::atomic<u32> g_other_reads{0};

void UpdateAutoMode() {
  if (!MarsroverAutoMode()) {
    return;
  }
  using clock = std::chrono::steady_clock;
  static clock::time_point window_start = clock::now();
  static u32 hip_seen = 0, other_seen = 0;
  static bool phase_body = false;  // The phase the last switch was made for.
  static int streak = 0;           // Windows in a row that disagree with phase_body.
  const auto now = clock::now();
  if (now - window_start < std::chrono::milliseconds(500)) {
    return;
  }
  window_start = now;
  const u32 hip = g_hip_reads.load(), other = g_other_reads.load();
  const u32 hip_delta = hip - hip_seen, other_delta = other - other_seen;
  hip_seen = hip;
  other_seen = other;
  // 30 reads a second is 15 a window; 8 leaves room for a slow frame.
  const bool body = hip_delta >= 8 && other_delta == 0;
  streak = body != phase_body ? streak + 1 : 0;
  if (streak < 2) {
    return;
  }
  streak = 0;
  phase_body = body;
  if (g_body_mode.load() != body) {
    g_body_mode = body;
    REXLOG_CAT_INFO(::rex::log::cpu, "[skel] mode: {} (auto: hip reads {}, other joints {} in 0.5 s)",
                    body ? "BODY" : "HANDS", hip_delta, other_delta);
  }
}

// Quick start, menu half (the movies are skipped in marsrover_quickstart.cpp).
// The title screen passes by itself once the skeleton is tracked; then the
// right hand is held over LAUNCH (right stick (0, -0.595) with the default
// curve, the same spot the test runs use) until the mission's entry phase
// switches to body mode. Any button or stick on the pad cancels it, so the
// menus stay usable; it only runs once per launch of the game.
constexpr float kLaunchStickX = 0.0f;
constexpr float kLaunchStickY = -0.595f;

void ApplyAutoLaunch(Pad& pad, bool touched) {
  static bool active = MarsroverQuickStart();
  if (!active) {
    return;
  }
  if (touched || g_body_mode.load()) {
    active = false;
    REXLOG_CAT_INFO(::rex::log::cpu, "[quick] auto launch {}",
                    touched ? "cancelled by the gamepad" : "done (mission started)");
    return;
  }
  static bool logged = false;
  if (!logged) {
    logged = true;
    REXLOG_CAT_INFO(::rex::log::cpu,
                    "[quick] auto launch: right hand held over LAUNCH until the mission starts "
                    "(any pad input cancels; marsrover.quick_start turns it off)");
  }
  pad.rb = true;
  pad.rx = kLaunchStickX;
  pad.ry = kLaunchStickY;
}

// Whether the last frame came from the Kinect (shown in the settings window).
std::atomic<bool> g_from_kinect{false};

// When the real pad's sticks, shoulders, triggers or View/Back were last used
// (the Kinect source yields to the pad while nobody is tracked, see FillFrame).
std::chrono::steady_clock::time_point g_pad_touched{};

float Axis(SHORT v, SHORT deadzone) {
  const float f = v < 0 ? v / 32768.0f : v / 32767.0f;
  const float dz = deadzone / 32767.0f;
  if (std::fabs(f) < dz) {
    return 0.0f;
  }
  return (f > 0 ? f - dz : f + dz) / (1.0f - dz);
}

// The player may keep another game running on the main monitor with the same
// controller, so the pad only drives the skeleton while our window has the
// focus. marsrover.background_input (settings) reads it always.
bool HasFocus() {
  if (MarsroverBackgroundInput()) {
    return true;
  }
  DWORD pid = 0;
  GetWindowThreadProcessId(GetForegroundWindow(), &pid);
  const bool focused = pid == GetCurrentProcessId();
  static bool was_focused = true;
  if (focused != was_focused) {
    was_focused = focused;
    REXLOG_CAT_INFO(::rex::log::cpu, "[skel] window {} focus: gamepad {}",
                    focused ? "got" : "lost", focused ? "active" : "ignored");
  }
  return focused;
}

Pad ReadPad() {
  static const XInputGetStateFn get_state = LoadXInput();
  Pad pad;
  if (!get_state) {
    return pad;
  }
  // MARSROVER_PAD=0 ignores the physical pad (automatic test runs, while the
  // player uses the same controller in another game).
  static const bool pad_off = [] {
    char buf[8] = {};
    return GetEnvironmentVariableA("MARSROVER_PAD", buf, sizeof(buf)) && buf[0] == '0';
  }();
  const bool focused = !pad_off && HasFocus();
  bool start = false;
  for (DWORD user = 0; user < XUSER_MAX_COUNT; ++user) {
    XINPUT_STATE state{};
    if (get_state(user, &state) != ERROR_SUCCESS) {
      continue;
    }
    const XINPUT_GAMEPAD& g = state.Gamepad;
    pad.connected = true;
    if (!focused) {
      break;  // Connected, but the sticks belong to the other window.
    }
    pad.lx = Axis(g.sThumbLX, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE);
    pad.ly = Axis(g.sThumbLY, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE);
    pad.rx = Axis(g.sThumbRX, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE);
    pad.ry = Axis(g.sThumbRY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE);
    pad.lt = g.bLeftTrigger / 255.0f;
    pad.rt = g.bRightTrigger / 255.0f;
    pad.lb = (g.wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0;
    pad.rb = (g.wButtons & XINPUT_GAMEPAD_RIGHT_SHOULDER) != 0;
    pad.back = (g.wButtons & XINPUT_GAMEPAD_BACK) != 0;
    start = (g.wButtons & XINPUT_GAMEPAD_START) != 0;
    break;
  }
  // Step 6.2: View/Back + Start opens or closes the settings window. View/Back
  // alone still toggles body mode, now when it is released, so the combo does
  // not switch the mode too.
  static bool back_held = false;
  static bool combo = false;
  bool back_tap = false;
  if (pad.back) {
    if (!back_held) {
      back_held = true;
      combo = false;
    }
    if (start && !combo) {
      combo = true;
      MarsroverSettingsToggle();
    }
  } else if (back_held) {
    back_held = false;
    back_tap = !combo;
  }
  // While the settings window is open the pad drives the window only.
  if (MarsroverSettingsOpen()) {
    Pad idle;
    idle.connected = pad.connected;
    return idle;
  }
  const bool touched = pad.lx != 0 || pad.ly != 0 || pad.rx != 0 || pad.ry != 0 ||
                       pad.lt > 0.05f || pad.rt > 0.05f || pad.lb || pad.rb || pad.back;
  if (touched) {
    g_pad_touched = std::chrono::steady_clock::now();
  }
  // Step 3.8: the D-pad drives the menu cursor until a stick, shoulder or
  // trigger is used again; meanwhile the right hand stays raised.
  if (touched) {
    MenuNavOnHandInput();
  }
  const bool menu_nav = MenuNavHoldsRightHand();
  static const auto first_read = std::chrono::steady_clock::now();
  const float since = std::chrono::duration<float>(std::chrono::steady_clock::now() - first_read).count();
  static bool timed_switch_done = false;
  if (!timed_switch_done && BodyModeAfter() >= 0.0f && since >= BodyModeAfter()) {
    timed_switch_done = true;
    back_tap = true;  // Same as pressing View/Back once.
  }
  if (back_tap) {
    const bool body = !g_body_mode.load();
    g_body_mode = body;
    REXLOG_CAT_INFO(::rex::log::cpu, "[skel] mode: {}",
                    body ? "BODY (left stick moves the body, right stick leans)"
                         : "HANDS (sticks move the hands)");
  }
  UpdateAutoMode();
  // MARSROVER_HOLD=l|r|lr keeps that hand raised (as if LB/RB were held), for
  // test runs without a controller.
  static const std::string hold = [] {
    char buf[8] = {};
    GetEnvironmentVariableA("MARSROVER_HOLD", buf, sizeof(buf));
    return std::string(buf);
  }();
  pad.lb = pad.lb || hold.find('l') != std::string::npos;
  pad.rb = pad.rb || hold.find('r') != std::string::npos;
  // MARSROVER_RSTICK=x,y / MARSROVER_LSTICK=x,y pin a stick (-1..1), for tests.
  auto pinned = [](const char* name, float& x, float& y) {
    char buf[32] = {};
    if (GetEnvironmentVariableA(name, buf, sizeof(buf))) {
      std::sscanf(buf, "%f,%f", &x, &y);
    }
  };
  static float rsx = 0, rsy = 0, lsx = 0, lsy = 0;
  static const bool pins = (pinned("MARSROVER_RSTICK", rsx, rsy),
                            pinned("MARSROVER_LSTICK", lsx, lsy), true);
  (void)pins;
  // The pins are for the menus: in body mode the sticks are the pad's own, or
  // the test sweep.
  if (!g_body_mode) {
    if (rsx != 0 || rsy != 0) {
      pad.rx = rsx;
      pad.ry = rsy;
    }
    if (lsx != 0 || lsy != 0) {
      pad.lx = lsx;
      pad.ly = lsy;
    }
  } else if (BodySweep() && pad.lx == 0 && pad.ly == 0 && pad.rt == 0) {
    const float wave = std::sin(since * 2.0f * 3.14159265f / 6.0f);
    switch (BodySweep()) {
      case 'x': pad.lx = wave; break;
      case 'z': pad.ly = wave; break;
      case 'y': pad.rt = 0.5f + 0.5f * wave; break;
      default: break;
    }
  }
  ApplyAutoLaunch(pad, touched || menu_nav);
  // MARSROVER_HAND_SWEEP=1: in hands mode the right hand circles (4 s a turn),
  // to test the menu cursor with a moving hand.
  static const bool hand_sweep = std::getenv("MARSROVER_HAND_SWEEP") != nullptr;
  if (hand_sweep && !g_body_mode) {
    const float a = since * 2.0f * 3.14159265f / 4.0f;
    pad.rx = 0.5f * std::cos(a);
    pad.ry = 0.5f * std::sin(a);
    pad.rb = true;
  }
  if (menu_nav && !g_body_mode) {
    pad.rb = true;
  }
  static bool was_connected = false;
  if (pad.connected != was_connected) {
    was_connected = pad.connected;
    REXLOG_CAT_INFO(::rex::log::cpu, "[skel] gamepad {}",
                    pad.connected ? "connected" : "disconnected");
  }
  return pad;
}

// ---------------------------------------------------------------------------
// Arm model. A raised hand moves on a plane 0.35 m in front of its shoulder;
// the stick spans 0.45 m sideways and 0.40 m up and down. The trigger pushes it
// up to 0.25 m further towards the camera. Hands move with a short filter so
// a released stick does not teleport them.

struct Arm {
  Vec3 hand;
  bool init = false;
};

// The menu cursor (UFlintNuiCursorManager, step 3.5) maps a hand to the screen
// as x' = 2.6 * (hand.x - spine.x -/+ 0.3 * torso) -/+ 0.07 and
// y' = 3 * (hand.y - spine.y + 0.1 * torso) - 0.65, both in -1..1, with
// torso = head.y - spine.y (0.5 m here). So the centre of the screen is the
// hand right in front of its shoulder, 0.10 m below it; +-0.42 m sideways and
// +-0.40 m up and down reach a little past the edges. The hand only becomes a
// cursor when it is in front of the spine (z) and not lower than y' = -0.7.
Vec3 RaisedHand(const Vec3& shoulder, float sx, float sy, float push, float side) {
  (void)side;
  return {shoulder.x + sx * 0.42f, shoulder.y - 0.10f + sy * 0.40f,
          shoulder.z - 0.35f - push * 0.25f};
}

// Stick response curve: the deflection's length is raised to this power
// (marsrover.stick_curve in the settings, default 2), so small movements near
// the centre move the cursor little while a full push still reaches the edges.
// 1 = linear.
float StickCurve() { return std::clamp(MarsroverStickCurve(), 1.0f, 4.0f); }

// Then the stick's round gate is stretched to a square: a full diagonal
// reaches (1, 1) instead of (0.71, 0.71), so the corners of the screen (the
// four parachute squares, step 3.6) are reachable.
void ApplyCurve(float& sx, float& sy) {
  const float m = std::sqrt(sx * sx + sy * sy);
  const float big = std::max(std::fabs(sx), std::fabs(sy));
  if (m <= 0.0f || big <= 0.0f) {
    return;
  }
  const float curved = std::pow(std::min(m, 1.0f), StickCurve());
  const float scale = curved / big;
  sx = std::clamp(sx * scale, -1.0f, 1.0f);
  sy = std::clamp(sy * scale, -1.0f, 1.0f);
}

void UpdateArm(Arm& arm, const Vec3& shoulder, const Vec3& rest, float sx, float sy, bool hold,
               float push, float side) {
  const bool raised = hold || push > 0.05f || sx != 0.0f || sy != 0.0f;
  ApplyCurve(sx, sy);
  const Vec3 target = raised ? RaisedHand(shoulder, sx, sy, push, side) : rest;
  if (!arm.init) {
    arm.hand = target;
    arm.init = true;
    return;
  }
  // Short filter (about 0.1 s at 30 Hz) so the cursor glides instead of jumping.
  arm.hand = Lerp(arm.hand, target, 0.30f);
}

// Elbow and wrist between the shoulder and the hand, the elbow dropped a little.
void PlaceArm(Vec3* joints, u32 shoulder, u32 elbow, u32 wrist, u32 hand, const Vec3& h,
              float side) {
  const Vec3 s = joints[shoulder];
  Vec3 e = Lerp(s, h, 0.5f);
  e.y -= 0.08f;
  e.x += side * 0.04f;
  joints[elbow] = e;
  joints[wrist] = Lerp(e, h, 0.88f);
  joints[hand] = h;
}

std::mutex g_skel_mutex;
Arm g_left, g_right;

// Body mode. The left stick is a "foot joystick": the whole skeleton walks
// +-0.8 m sideways (stick right = the player's right, +x) and +-0.8 m towards
// or away from the camera (stick up = a step forward, towards the camera, -z).
// The right stick leans the upper body around the hips, up to 25 degrees
// sideways and forwards. RT crouches: hips and everything above them drop up
// to 0.40 m and the knees bend forward. All glide with a short filter, like a
// person moving.
constexpr float kBodyRangeX = 0.8f;
constexpr float kCrouchDepth = 0.40f;
constexpr float kBodyRangeZ = 0.8f;
constexpr float kLeanMaxRad = 25.0f * 3.14159265f / 180.0f;

struct Body {
  float x = 0, z = 0;           // Hip offset from the neutral spot, metres.
  float lean_x = 0, lean_z = 0; // Upper-body lean, radians (+x right, +z backwards).
  float crouch = 0;             // 0 standing .. 1 deep crouch.
};
Body g_body;

void UpdateBody(const Pad& pad, bool body_mode) {
  float sx = body_mode ? pad.lx : 0.0f, sy = body_mode ? pad.ly : 0.0f;
  float lx = body_mode ? pad.rx : 0.0f, ly = body_mode ? pad.ry : 0.0f;
  ApplyCurve(sx, sy);
  ApplyCurve(lx, ly);
  const float k = 0.20f;  // About 0.15 s to settle at 30 Hz.
  g_body.x += (sx * kBodyRangeX - g_body.x) * k;
  g_body.z += (-sy * kBodyRangeZ - g_body.z) * k;
  g_body.lean_x += (lx * kLeanMaxRad - g_body.lean_x) * k;
  g_body.lean_z += (-ly * kLeanMaxRad - g_body.lean_z) * k;
  const float crouch = body_mode ? pad.rt : 0.0f;
  g_body.crouch += (crouch - g_body.crouch) * k;
}

// Moves every joint by the hip offset, then tilts the joints above the hips
// around HIP_CENTER (legs stay put).
void ApplyBody(Vec3* joints) {
  const Vec3 hip = NeutralJoint(kHipCenter);
  const float sx = std::sin(g_body.lean_x), cx = std::cos(g_body.lean_x);
  const float sz = std::sin(g_body.lean_z), cz = std::cos(g_body.lean_z);
  for (u32 j = 0; j < kJointCount; ++j) {
    Vec3& p = joints[j];
    const bool upper = j <= kHandRight;  // Hips, spine, head, shoulders and arms.
    if (upper && j != kHipCenter) {
      const float h = p.y - hip.y;
      // Sideways lean in the x/y plane, then forward lean in the z/y plane.
      const float x1 = (p.x - hip.x) * cx + h * sx;
      const float y1 = -(p.x - hip.x) * sx + h * cx;
      const float z1 = (p.z - hip.z) * cz + y1 * sz;
      const float y2 = -(p.z - hip.z) * sz + y1 * cz;
      p = {hip.x + x1, hip.y + y2, hip.z + z1};
    }
    const float drop = g_body.crouch * kCrouchDepth;
    if (upper) {
      p.y -= drop;
    } else if (j == kKneeLeft || j == kKneeRight) {
      p.y -= drop * 0.5f;
      p.z -= drop * 0.4f;  // Knees go forward, towards the camera.
    } else if (j == kHipLeft || j == kHipRight) {
      p.y -= drop;
    }
    p.x += g_body.x;
    p.z += g_body.z;
  }
}

void BuildSkeleton(Vec3* joints, const Pad& pad) {
  for (u32 j = 0; j < kJointCount; ++j) {
    joints[j] = NeutralJoint(j);
  }
  std::lock_guard lock(g_skel_mutex);
  const bool body_mode = g_body_mode.load();
  // In body mode the hands rest at the sides (the sticks belong to the body).
  const Pad hands = body_mode ? Pad{} : pad;
  UpdateArm(g_left, joints[kShoulderLeft], NeutralJoint(kHandLeft), hands.lx, hands.ly, hands.lb,
            hands.lt, -1.0f);
  UpdateArm(g_right, joints[kShoulderRight], NeutralJoint(kHandRight), hands.rx, hands.ry,
            hands.rb, hands.rt, 1.0f);
  PlaceArm(joints, kShoulderLeft, kElbowLeft, kWristLeft, kHandLeft, g_left.hand, -1.0f);
  PlaceArm(joints, kShoulderRight, kElbowRight, kWristRight, kHandRight, g_right.hand, 1.0f);
  UpdateBody(pad, body_mode);
  ApplyBody(joints);
}

// ---------------------------------------------------------------------------

void StoreVec(be_f32* out, const Vec3& v, float w) {
  out[0] = v.x;
  out[1] = v.y;
  out[2] = v.z;
  out[3] = w;
}

bool SkeletonEnabled() {
  static const bool enabled = [] {
    char buf[8] = {};
    return !(GetEnvironmentVariableA("MARSROVER_SKELETON", buf, sizeof(buf)) && buf[0] == '0');
  }();
  return enabled;
}

using Clock = std::chrono::steady_clock;
const Clock::time_point g_start = Clock::now();
std::atomic<u32> g_frame_number{0};
std::atomic<u64> g_next_frame_us{0};

// Diagnostics (>30 FPS with the Kinect): MARSROVER_TICK_TRACE=a,b logs every
// skeleton call, joint read and cursor update between a and b seconds.
bool TickTrace() {
  static const auto window = [] {
    char buf[32] = {};
    double a = -1, b = -1;
    if (GetEnvironmentVariableA("MARSROVER_TICK_TRACE", buf, sizeof(buf))) {
      std::sscanf(buf, "%lf,%lf", &a, &b);
    }
    return std::pair<double, double>(a, b);
  }();
  if (window.first < 0) {
    return false;
  }
  const double t = std::chrono::duration<double>(Clock::now() - g_start).count();
  return t >= window.first && t <= window.second;
}

// ---------------------------------------------------------------------------
// Phase 5: the real Kinect (marsrover_kinect.cpp). The PC runtime 1.8 uses the
// same skeleton space as the console (metres, +x the player's right, +y up, +z
// away from the sensor) and the same 20 joints in the same order, so a frame
// only changes byte order and the skeleton stride (0x1B4 on the PC, 0x1C0 here).
//
// Source rule: whenever the sensor tracks somebody, the frame is the Kinect's.
// While it runs but tracks nobody, the frame is still the Kinect's (empty, so
// the game asks the player to step up, as on the console), unless the pad was
// used in the last 5 s: then the pad's synthetic skeleton plays. Without the
// runtime or a sensor, or with MARSROVER_KINECT=0, the pad always plays.
constexpr u32 kPadYieldMs = 5000;

void KinectLog(const char* line) { REXLOG_CAT_INFO(::rex::log::cpu, "{}", line); }

void StoreVec(be_f32* out, const kinect::Vec4& v) {
  out[0] = v.x;
  out[1] = v.y;
  out[2] = v.z;
  out[3] = v.w;
}

bool IsZero(const kinect::Vec4& v) { return v.x == 0 && v.y == 0 && v.z == 0 && v.w == 0; }

void WriteKinectFrame(u8* frame, const kinect::SkeletonFrame& k) {
  // No floor seen yet (nobody in view, floor hidden): the synthetic height, with
  // the gravity direction when the Kinect thread knows the tilt (step 5.2).
  if (IsZero(k.vFloorClipPlane)) {
    const Vec3 up = IsZero(k.vNormalToGravity)
                        ? Vec3{0.0f, 1.0f, 0.0f}
                        : Vec3{k.vNormalToGravity.x, k.vNormalToGravity.y, k.vNormalToGravity.z};
    StoreVec(reinterpret_cast<be_f32*>(frame + 0x10), up, kCameraHeight);
  } else {
    StoreVec(reinterpret_cast<be_f32*>(frame + 0x10), k.vFloorClipPlane);
  }
  if (IsZero(k.vNormalToGravity)) {
    StoreVec(reinterpret_cast<be_f32*>(frame + 0x20), Vec3{0.0f, 1.0f, 0.0f}, 0.0f);
  } else {
    StoreVec(reinterpret_cast<be_f32*>(frame + 0x20), k.vNormalToGravity);
  }
  for (u32 i = 0; i < kSkeletonCount; ++i) {
    const kinect::SkeletonSlot& s = k.SkeletonData[i];
    u8* skel = frame + kSkeletonOffset + i * kSkeletonStride;
    *reinterpret_cast<be_u32*>(skel + 0x000) = s.eTrackingState;
    *reinterpret_cast<be_u32*>(skel + 0x004) = s.dwTrackingID;
    *reinterpret_cast<be_u32*>(skel + 0x008) = s.dwEnrollmentIndex;
    *reinterpret_cast<be_u32*>(skel + 0x00C) = s.dwUserIndex;
    StoreVec(reinterpret_cast<be_f32*>(skel + 0x010), s.Position);
    for (u32 j = 0; j < kJointCount; ++j) {
      StoreVec(reinterpret_cast<be_f32*>(skel + 0x020 + j * 0x10), s.SkeletonPositions[j]);
      *reinterpret_cast<be_u32*>(skel + 0x160 + j * 4) = s.eSkeletonPositionTrackingState[j];
    }
    *reinterpret_cast<be_u32*>(skel + 0x1B0) = s.dwQualityFlags;
  }
}

void WriteSyntheticFrame(u8* frame, const Vec3* joints) {
  // Floor plane Ax + By + Cz + D = 0: level floor, D = camera height.
  StoreVec(reinterpret_cast<be_f32*>(frame + 0x10), Vec3{0.0f, 1.0f, 0.0f}, kCameraHeight);
  StoreVec(reinterpret_cast<be_f32*>(frame + 0x20), Vec3{0.0f, 1.0f, 0.0f}, 0.0f);

  u8* skel = frame + kSkeletonOffset;  // Skeleton 0 only; 1..5 stay NOT_TRACKED.
  *reinterpret_cast<be_u32*>(skel + 0x000) = kTracked;
  *reinterpret_cast<be_u32*>(skel + 0x004) = kTrackingId;
  *reinterpret_cast<be_u32*>(skel + 0x008) = 0;  // dwEnrollmentIndex
  *reinterpret_cast<be_u32*>(skel + 0x00C) = 0;  // dwUserIndex
  StoreVec(reinterpret_cast<be_f32*>(skel + 0x010), joints[kHipCenter], 1.0f);
  for (u32 j = 0; j < kJointCount; ++j) {
    StoreVec(reinterpret_cast<be_f32*>(skel + 0x020 + j * 0x10), joints[j], 1.0f);
    *reinterpret_cast<be_u32*>(skel + 0x160 + j * 4) = kTracked;
  }
  *reinterpret_cast<be_u32*>(skel + 0x1B0) = 0;  // dwQualityFlags: not clipped
}

enum class Source { kNone, kGamepad, kKinect };

u32 FillFrame(u8* frame) {
  static const bool kinect_started = [] {
    kinect::SetLogger(KinectLog);
    kinect::Start();
    return true;
  }();
  (void)kinect_started;

  const u64 now_us =
      std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - g_start).count();
  const u64 period_us = static_cast<u64>(kFramePeriodMs * 1000.0);

  static kinect::SkeletonFrame kframe{};
  static u64 kseq = 0;
  const bool fresh = kinect::Latest(&kframe, &kseq);
  const bool kinect_live =
      kinect::GetStatus() == kinect::Status::kRunning && kinect::MsSinceLastFrame() < 1000;
  const u32 tracked = kinect::TrackedCount(kframe);
  const auto pad_idle = std::chrono::steady_clock::now() - g_pad_touched;
  const bool use_kinect =
      kinect_live && (tracked > 0 || pad_idle > std::chrono::milliseconds(kPadYieldMs));

  if (use_kinect) {
    // The sensor sets the pace (30 Hz): one game frame per new Kinect frame.
    if (!fresh) {
      return kE_PENDING;
    }
    g_next_frame_us = now_us + period_us;
  } else {
    u64 due = g_next_frame_us.load();
    if (now_us < due) {
      return kE_PENDING;
    }
    // Late by more than a frame: restart the clock instead of bursting.
    const u64 next = (now_us - due > period_us) ? now_us + period_us : due + period_us;
    if (!g_next_frame_us.compare_exchange_strong(due, next)) {
      return kE_PENDING;
    }
  }

  // The pad is read every frame either way: View/Back, the D-pad menus and the
  // switch back to the pad all need it.
  const Pad pad = ReadPad();
  Vec3 joints[kJointCount];
  BuildSkeleton(joints, pad);

  g_from_kinect = use_kinect;
  static Source last_source = Source::kNone;
  const Source source = use_kinect ? Source::kKinect : Source::kGamepad;
  if (source != last_source) {
    last_source = source;
    REXLOG_CAT_INFO(::rex::log::cpu, "[skel] source: {}",
                    use_kinect ? std::format("KINECT ({} tracked)", tracked)
                               : std::format("GAMEPAD (kinect {}{})",
                                             kinect::StatusName(kinect::GetStatus()),
                                             kinect_live ? ", pad used, nobody tracked" : ""));
  }
  static u32 last_tracked = 0;
  if (use_kinect && tracked != last_tracked) {
    REXLOG_CAT_INFO(::rex::log::cpu, "[skel] kinect: {} player(s) tracked", tracked);
  }
  last_tracked = use_kinect ? tracked : 0;

  std::memset(frame, 0, kFrameSize);
  const u32 number = g_frame_number.fetch_add(1) + 1;
  *reinterpret_cast<be_u64*>(frame + 0x00) = now_us / 1000;
  *reinterpret_cast<be_u32*>(frame + 0x08) = number;
  *reinterpret_cast<be_u32*>(frame + 0x0C) = 0;
  if (use_kinect) {
    WriteKinectFrame(frame, kframe);
  } else {
    WriteSyntheticFrame(frame, joints);
  }

  if (MarsroverDebugLog()) {
    SKEL_LOG(4, "frame #{} delivered ({}, pad {})", number, use_kinect ? "kinect" : "pad",
             pad.connected ? "connected" : "absent");
  }
  if (number % 300 == 0 && MarsroverDebugLog()) {
    // What the game got for the first tracked skeleton.
    Vec3 shown[kJointCount] = {};
    bool any = !use_kinect;
    if (use_kinect) {
      for (const auto& s : kframe.SkeletonData) {
        if (s.eTrackingState == kinect::kTracked) {
          for (u32 j = 0; j < kJointCount; ++j) {
            shown[j] = {s.SkeletonPositions[j].x, s.SkeletonPositions[j].y,
                        s.SkeletonPositions[j].z};
          }
          any = true;
          break;
        }
      }
    } else {
      std::copy(joints, joints + kJointCount, shown);
    }
    REXLOG_CAT_INFO(::rex::log::cpu,
                    "[skel] frame #{}: source {}, pad {}, mode {}, {}", number,
                    use_kinect ? "kinect" : "pad", pad.connected ? "on" : "off",
                    g_body_mode.load() ? "body" : "hands",
                    any ? std::format("hip ({:.2f}, {:.2f}, {:.2f}), head ({:.2f}, {:.2f}, {:.2f}), "
                                      "left hand ({:.2f}, {:.2f}, {:.2f}), right hand ({:.2f}, "
                                      "{:.2f}, {:.2f})",
                                      shown[kHipCenter].x, shown[kHipCenter].y, shown[kHipCenter].z,
                                      shown[kHead].x, shown[kHead].y, shown[kHead].z,
                                      shown[kHandLeft].x, shown[kHandLeft].y, shown[kHandLeft].z,
                                      shown[kHandRight].x, shown[kHandRight].y,
                                      shown[kHandRight].z)
                        : std::string("nobody tracked"));
  }
  return kS_OK;
}

}  // namespace

bool MarsroverWindowFocused() { return HasFocus(); }
bool MarsroverSkeletonFromKinect() { return g_from_kinect.load(); }
bool MarsroverBodyMode() { return g_body_mode.load(); }

// Diagnostics: what the game sees in the frame sub_82B74498 returns. Frame
// +0x08 is the game's 0xB10 skeleton frame; its +0x48 + 4*slot holds the
// player object of each slot (+0x0C == 1 engaged, +0x18 position).
REX_EXTERN(__imp__sub_82B74498);
void MarsroverGameThreadTick(PPCContext& ctx, u8* base);  // marsrover_shutdown.cpp

REX_HOOK_RAW(sub_82B74498) {
  MarsroverGameThreadTick(ctx, base);  // parks the game thread once the window closes
  __imp__sub_82B74498(ctx, base);
  const u32 frame = ctx.r3.u32;
  static std::atomic<u32> calls{0};
  const u32 n = calls.fetch_add(1) + 1;
  if (frame && MarsroverDebugLog() && (n <= 3 || n % 300 == 0)) {
    u8* membase = base;
    const u32 skel = *rex::memory::GuestPtr<be_u32*>(membase, frame + 8);
    std::string players;
    if (skel) {
      for (u32 slot = 0; slot < kSkeletonCount; ++slot) {
        const u32 player = *rex::memory::GuestPtr<be_u32*>(membase, skel + 0x48 + slot * 4);
        const u32 state = *rex::memory::GuestPtr<be_u32*>(membase, skel + 0x90 + slot * 0x1C0);
        if (player || state) {
          const u32 engaged = player ? u32(*rex::memory::GuestPtr<be_u32*>(membase, player + 0x0C)) : 0;
          players += std::format(" [slot {} state {} player {:#010x} +0C={}]", slot, state, player,
                                 engaged);
        }
      }
    }
    REXLOG_CAT_INFO(::rex::log::cpu, "[skel] game frame call #{}: frame {:#010x} skel {:#010x}{}", n,
                    frame, skel, players.empty() ? std::string(" (no skeletons)") : players);
  }
}

// Step 3.5: the hand processor (object 0x846C3E00, vtable 0x82001620, run by
// the NUI runtime every tick). sub_82B90720(this, in, ?, r6) needs two camera
// images (in+4, in+12): without them it returns E_FAIL before writing the hand
// vectors, which stay at zero, and UFlintNuiCursorManager never activates a hand
// (it wants z > 0, the hand in front of the body). Per tracked slot it does:
//   sub_82BC0840(depth, ...) -> per-slot struct (*(this+0xD0) + slot*0x140):
//       +0x00 tracking id, +0x20 left hand, +0xA0 right hand (skeleton space,
//       refined from the depth image), +0x138 = 0
//   this+0x10 + 16*slot = left, this+0x70 + 16*slot = right (raw)
//   sub_82BBD8A0(this+0xE0, skel+0x60, slot, v1 = left, v2 = right): rotates by
//       gravity, subtracts a smoothed spine, adds (-/+0.3, 0.1) x torso, flips z;
//       results at filter+0x60 (left) and filter+0x50 (right)
//   this+0x10 / this+0x70 = filtered left / right
// With the images missing, the same loop runs here with the skeleton's own hand
// joints as the raw positions. MARSROVER_HANDS=0 keeps the original behaviour.
REX_EXTERN(__imp__sub_82B90720);

namespace {

bool HandsEnabled() {
  static const bool enabled = [] {
    char buf[8] = {};
    return !(GetEnvironmentVariableA("MARSROVER_HANDS", buf, sizeof(buf)) && buf[0] == '0');
  }();
  return enabled;
}

// A guest vector (16 big-endian bytes) into a VMX register (byte-reversed).
template <typename VReg>
void LoadGuestVector(VReg& v, const u8* guest) {
  for (int i = 0; i < 16; ++i) {
    v.u8[i] = guest[15 - i];
  }
}

}  // namespace

REX_HOOK_RAW(sub_82B90720) {
  u8* membase = base;
  auto u32_at = [&](u32 a) -> u32 { return *rex::memory::GuestPtr<be_u32*>(membase, a); };
  auto ptr = [&](u32 a) -> u8* { return rex::memory::GuestPtr<u8*>(membase, a); };
  const u32 self = ctx.r3.u32;
  const u32 in = ctx.r4.u32;
  const u32 extra = ctx.r6.u32;
  if (!HandsEnabled() || !in || (u32_at(in + 4) && u32_at(in + 12))) {
    __imp__sub_82B90720(ctx, base);
    return;
  }
  const u32 skel = u32_at(in + 28);
  u32 done = 0;
  for (u32 slot = 0; skel && extra && u32_at(extra + 8) && slot < kSkeletonCount; ++slot) {
    const u32 data = skel + 0x90 + slot * 0x1C0;  // NUI_SKELETON_DATA in the 0xB10 frame
    if (u32_at(data) != kTracked) {
      continue;
    }
    const u32 per = u32_at(self + 0xD0) + slot * 0x140;
    const u32 id = u32_at(data + 4);
    if (u32_at(per) != id) {
      ctx.r3.u64 = per;
      sub_82B90610(ctx, base);  // Reset the slot, as sub_82BC0840 does.
      *rex::memory::GuestPtr<be_u32*>(membase, per) = id;
    }
    std::memcpy(ptr(per + 0x20), ptr(data + 0x20 + kHandLeft * 0x10), 0x10);
    std::memcpy(ptr(per + 0xA0), ptr(data + 0x20 + kHandRight * 0x10), 0x10);
    *rex::memory::GuestPtr<be_u32*>(membase, per + 0x138) = 0;
    std::memcpy(ptr(self + 0x10 + slot * 0x10), ptr(per + 0x20), 0x10);
    std::memcpy(ptr(self + 0x70 + slot * 0x10), ptr(per + 0xA0), 0x10);

    LoadGuestVector(ctx.v1, ptr(per + 0x20));
    LoadGuestVector(ctx.v2, ptr(per + 0xA0));
    ctx.r3.u64 = self + 0xE0;
    ctx.r4.u64 = skel + 0x60;
    ctx.r5.u64 = slot;
    sub_82BBD8A0(ctx, base);
    std::memcpy(ptr(self + 0x10 + slot * 0x10), ptr(self + 0xE0 + 0x60), 0x10);
    std::memcpy(ptr(self + 0x70 + slot * 0x10), ptr(self + 0xE0 + 0x50), 0x10);
    ++done;
  }
  static std::atomic<u32> calls{0};
  const u32 n = calls.fetch_add(1) + 1;
  if (MarsroverDebugLog() && (n <= 3 || n % 300 == 0)) {
    auto vec = [&](u32 a) {
      const be_f32* f = rex::memory::GuestPtr<be_f32*>(membase, a);
      return std::format("({:.2f}, {:.2f}, {:.2f})", float(f[0]), float(f[1]), float(f[2]));
    };
    REXLOG_CAT_INFO(::rex::log::cpu,
                    "[hands] processor call #{}: no camera images, {} slot(s) from the skeleton; "
                    "slot 0 left {} right {}",
                    n, done, vec(self + 0x10), vec(self + 0x70));
  }
  ctx.r3.u64 = kS_OK;
}

// Diagnostics, step 3.5: UFlintNuiCursorManager's UpdateCursorPositions
// (vtable 0x822B3F80 slot 0x13C, reached from execUpdateCursorPositions
// 0x82AD0360). Per cursor c (12 bytes from +0x104): +0x104/+0x108 + 12c are
// hand timers, +0x10C/+0x10D + 12c hand states (0 off, 1/2 active). +0xEC + 4c
// is the active hand (-1 none), +0x11C + 8c the cursor position. The state
// bytes are pre-filled with 0xAA to see whether the hand loop ran at all.
REX_EXTERN(__imp__sub_82AE75F8);

namespace {

// Above 30 FPS (step 6.3, the user's Kinect test at 120 FPS): the skeleton
// still comes 30 times a second, and the manager only moves a cursor when a
// new one arrives, so the cursor stood still for 3 of every 4 frames and then
// jumped. Here each cursor glides from where it was drawn to the game's newest
// position over one skeleton period, every frame. That costs up to one period
// (33 ms) of delay, so it only runs when frames are shorter than 25 ms. The
// buttons read the same position, so hover follows what is drawn.
// MARSROVER_CURSOR_SMOOTH=0 turns it off.
void SmoothCursors(u8* base, u32 self, float dt) {
  struct State {
    bool valid = false;
    float from_x = 0, from_y = 0;   // drawn when the newest position arrived
    float to_x = 0, to_y = 0;       // the game's newest position
    float shown_x = 0, shown_y = 0;
    Clock::time_point since{};    // start of the glide
    Clock::time_point arrived{};  // when the newest position arrived
    float period = 1.0f / 30.0f;
  };
  static State st[2];
  static const bool enabled = [] {
    const char* v = std::getenv("MARSROVER_CURSOR_SMOOTH");
    return !(v && v[0] == '0');
  }();
  auto f32_ref = [&](u32 a) -> be_f32& { return *rex::memory::GuestPtr<be_f32*>(base, a); };
  auto i32_at = [&](u32 a) -> int32_t {
    return static_cast<int32_t>(u32(*rex::memory::GuestPtr<be_u32*>(base, a)));
  };
  const auto now = Clock::now();
  for (u32 c = 0; c < 2; ++c) {
    State& s = st[c];
    be_f32& px = f32_ref(self + 0x11C + 8 * c);
    be_f32& py = f32_ref(self + 0x120 + 8 * c);
    const float x = px, y = py;
    if (!enabled || dt <= 0.0f || dt >= 0.025f || i32_at(self + 0xEC + 4 * c) < 0 || x < -50.0f) {
      s.valid = false;
      continue;
    }
    if (!s.valid) {
      s = State{};
      s.valid = true;
      s.from_x = s.to_x = s.shown_x = x;
      s.from_y = s.to_y = s.shown_y = y;
      s.since = s.arrived = now;
      continue;
    }
    // New data, unless it is what the game had or what was written here last
    // frame (in case the manager keeps the field between skeletons).
    const bool same_as_game = x == s.to_x && y == s.to_y;
    const bool same_as_shown = x == s.shown_x && y == s.shown_y;
    if (!same_as_game && !same_as_shown) {
      const float gap = std::chrono::duration<float>(now - s.arrived).count();
      s.arrived = now;
      s.period = std::clamp(gap, 0.02f, 0.06f);
      const float jump = std::hypot(x - s.shown_x, y - s.shown_y);
      s.from_x = jump > 250.0f ? x : s.shown_x;  // a new hand: no glide across the screen
      s.from_y = jump > 250.0f ? y : s.shown_y;
      s.to_x = x;
      s.to_y = y;
      // The glide starts one frame back, so the cursor already moves now and
      // lands as the next skeleton arrives (no still frame every period).
      s.since = now - std::chrono::duration_cast<Clock::duration>(std::chrono::duration<float>(dt));
    }
    const float t =
        std::clamp(std::chrono::duration<float>(now - s.since).count() / s.period, 0.0f, 1.0f);
    s.shown_x = s.from_x + (s.to_x - s.from_x) * t;
    s.shown_y = s.from_y + (s.to_y - s.from_y) * t;
    px = s.shown_x;
    py = s.shown_y;
  }
}

}  // namespace

REX_HOOK_RAW(sub_82AE75F8) {
  const u32 self = ctx.r3.u32;
  const float dt = static_cast<float>(ctx.f1.f64);
  u8* membase = base;
  auto u32_at = [&](u32 a) -> u32 { return *rex::memory::GuestPtr<be_u32*>(membase, a); };
  auto f32_at = [&](u32 a) -> float { return *rex::memory::GuestPtr<be_f32*>(membase, a); };
  auto u8_at = [&](u32 a) -> u8& { return *rex::memory::GuestPtr<u8*>(membase, a); };

  static std::atomic<u32> calls{0};
  const u32 n = calls.fetch_add(1) + 1;
  const bool log = MarsroverDebugLog() && (n <= 3 || n % 300 == 0);

  u8 saved[2][2];
  for (u32 c = 0; c < 2; ++c) {
    for (u32 h = 0; h < 2; ++h) {
      saved[c][h] = u8_at(self + 0x10C + 12 * c + h);
      u8_at(self + 0x10C + 12 * c + h) = 0xAA;
    }
  }
  __imp__sub_82AE75F8(ctx, base);
  std::string states;
  for (u32 c = 0; c < 2; ++c) {
    for (u32 h = 0; h < 2; ++h) {
      u8& s = u8_at(self + 0x10C + 12 * c + h);
      if (s == 0xAA) {
        s = saved[c][h];
        states += " -";
      } else {
        states += std::format(" {}", s);
      }
    }
    states += " |";
  }
  SmoothCursors(base, self, dt);
  MenuNavPlaceCursor(base, self);
  if (TickTrace()) {
    REXLOG_CAT_INFO(::rex::log::cpu, "[tt] cursor dt {:.4f} active {} {} states{} pos ({:.1f}, {:.1f})",
                    dt, static_cast<int32_t>(u32_at(self + 0xEC)),
                    static_cast<int32_t>(u32_at(self + 0xF0)), states, f32_at(self + 0x11C),
                    f32_at(self + 0x120));
  }
  if (!log) {
    return;
  }
  if (n == 1) {
    std::string params;
    for (u32 off = 0x3C; off <= 0xA8; off += 4) {
      params += std::format(" {:02X}={:.3f}", off, f32_at(self + off));
    }
    REXLOG_CAT_INFO(::rex::log::cpu, "[cursor] this {:#010x} flags+E8 {:#010x} params{}", self,
                    u32_at(self + 0xE8), params);
  }
  // Player object of slot 0 (nui+0x80+0x44): per joint j, +0x199C + 0x24j is the
  // count of the tracking-state history and +0x19B0 + 0x24j its data pointer.
  constexpr u32 kPlayer = 0x84304F34;
  std::string joints;
  for (u32 j : {7u, 11u}) {
    const u32 r = kPlayer + j * 0x24;
    const u32 count = u32_at(r + 0x199C);
    const u32 ptr = u32_at(r + 0x19B0);
    const u32 state = (count && ptr) ? u32_at(ptr) : 0xFFFFFFFF;
    joints += std::format(" j{}: hist {} state {} poscount {}", j, count, state,
                          u32_at(r + 0xE5C));
  }
  REXLOG_CAT_INFO(::rex::log::cpu,
                  "[cursor] call #{} dt {:.3f}: active hand {} {} states{} timers {:.2f} {:.2f} "
                  "pos ({:.1f}, {:.1f}){}",
                  n, dt, static_cast<int32_t>(u32_at(self + 0xEC)),
                  static_cast<int32_t>(u32_at(self + 0xF0)), states, f32_at(self + 0x104),
                  f32_at(self + 0x108), f32_at(self + 0x11C), f32_at(self + 0x120), joints);
}

REX_EXTERN(__imp__sub_82CCDA08);

// NuiSkeletonGetNextFrame(timeout_ms, NUI_SKELETON_FRAME* frame) -> HRESULT
REX_HOOK_RAW(sub_82CCDA08) {
  if (!SkeletonEnabled()) {
    __imp__sub_82CCDA08(ctx, base);
    return;
  }
  const u32 frame = ctx.r4.u32;
  if (!frame) {
    ctx.r3.u64 = kE_POINTER;
    return;
  }
  ctx.r3.u64 = FillFrame(rex::memory::GuestPtr<u8*>(base, frame));
  if (TickTrace()) {
    const u8* f = rex::memory::GuestPtr<u8*>(base, frame);
    const be_f32* hip = reinterpret_cast<const be_f32*>(f + kSkeletonOffset + 0x20);
    REXLOG_CAT_INFO(::rex::log::cpu, "[tt] skel hr {:#010x} hip ({:.3f}, {:.3f}, {:.3f})", ctx.r3.u32,
                    float(hip[0]), float(hip[1]), float(hip[2]));
  }
}

// Step 3.6: UGestureManager::execGetJointPosition(byte joint) -> vector. The
// entry phase calls it about 30 times a second with joint 0 (HIP_CENTER) to
// steer the capsule. The vector comes from the gesture manager's virtual
// +0x128 (0x82B408A0). Logged every 60 calls: the joint and what the script got.
REX_EXTERN(__imp__sub_82B3ACA0);


REX_HOOK_RAW(sub_82B3ACA0) {
  u8* membase = base;
  const u32 stack = ctx.r4.u32;
  const u32 out = ctx.r5.u32;
  u32 joint = 0xFFFFFFFF;
  if (stack) {
    const u32 code = *rex::memory::GuestPtr<be_u32*>(membase, stack + 24);
    const u8* p = code ? rex::memory::GuestPtr<u8*>(membase, code) : nullptr;
    if (p && p[0] == 0x24) {  // EX_ByteConst
      joint = p[1];
    }
  }
  __imp__sub_82B3ACA0(ctx, base);
  (joint == kHipCenter ? g_hip_reads : g_other_reads).fetch_add(1);
  // Tests only: MARSROVER_AUTOPILOT=1 answers the entry phase's hip read with
  // GameModeEntry.TargetPosition (+0x98), so a scripted run aligns perfectly
  // and reaches the descent.
  static const bool autopilot = std::getenv("MARSROVER_AUTOPILOT") != nullptr;
  if (autopilot && stack && out && joint == kHipCenter) {
    const u32 object = *rex::memory::GuestPtr<be_u32*>(membase, stack + 0x14);
    if (MarsroverClassName(membase, object) == "GameModeEntry") {
      std::memcpy(rex::memory::GuestPtr<u8*>(membase, out), rex::memory::GuestPtr<u8*>(membase, object + 0x98), 12);
    }
  }
  if (stack && joint == kHipCenter && MarsroverScriptDumpEnabled()) {
    static std::atomic<int> reads{0};
    if (reads.fetch_add(1) == 200) {  // Well inside the entry phase.
      MarsroverDumpScriptFrames(base, stack);
    }
  }
  if (out && TickTrace()) {
    const be_f32* v = rex::memory::GuestPtr<be_f32*>(membase, out);
    REXLOG_CAT_INFO(::rex::log::cpu, "[tt] joint {} -> ({:.3f}, {:.3f}, {:.3f})",
                    static_cast<int32_t>(joint), float(v[0]), float(v[1]), float(v[2]));
  }
  static std::atomic<u32> calls{0};
  const u32 n = calls.fetch_add(1) + 1;
  if (out && MarsroverDebugLog() && (n <= 3 || n % 60 == 0)) {
    const be_f32* v = rex::memory::GuestPtr<be_f32*>(membase, out);
    REXLOG_CAT_INFO(::rex::log::cpu,
                    "[joint] GetJointPosition call #{}: joint {} -> ({:.3f}, {:.3f}, {:.3f}), mode {}",
                    n, static_cast<int32_t>(joint), float(v[0]), float(v[1]), float(v[2]),
                    g_body_mode.load() ? "body" : "hands");
  }
}
