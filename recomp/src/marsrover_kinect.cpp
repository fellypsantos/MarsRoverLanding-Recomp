// marsrover - real Kinect through Kinect10.dll (see marsrover_kinect.h).
//
// Environment:
//   MARSROVER_KINECT=0          never touch the sensor (gamepad skeleton only)
//   MARSROVER_KINECT_SMOOTH=0   no NuiTransformSmooth (raw joints)
//   MARSROVER_KINECT_DEPTH=0    no depth stream (step 5.2)
//   MARSROVER_KINECT_TILT=0     never move the motor (step 5.2)
//   MARSROVER_KINECT_AUTOTILT=0 no automatic framing of the player (step 5.2)

#include "marsrover_kinect.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <objbase.h>
#include <windows.h>

namespace kinect {
namespace {

// NuiApi.h / NuiSkeleton.h, declared here so the build needs no SDK.
constexpr DWORD kInitUsesDepthAndPlayerIndex = 0x00000001;  // NUI_INITIALIZE_FLAG_USES_DEPTH_AND_PLAYER_INDEX
constexpr DWORD kInitUsesSkeleton = 0x00000008;  // NUI_INITIALIZE_FLAG_USES_SKELETON
constexpr HRESULT kFrameNoData = static_cast<HRESULT>(0x83010001);  // E_NUI_FRAME_NO_DATA

constexpr int kImageTypeDepthAndPlayerIndex = 0;  // NUI_IMAGE_TYPE_DEPTH_AND_PLAYER_INDEX
constexpr int kResolution320x240 = 1;             // NUI_IMAGE_RESOLUTION_320x240
constexpr int kResolution640x480 = 2;             // NUI_IMAGE_RESOLUTION_640x480

struct SmoothParams {  // NUI_TRANSFORM_SMOOTH_PARAMETERS
  float fSmoothing, fCorrection, fPrediction, fJitterRadius, fMaxDeviationRadius;
};

// NuiImageBuffer.h: INuiFrameTexture (an IUnknown).
struct LockedRect {  // NUI_LOCKED_RECT
  INT Pitch;
  INT size;
  BYTE* pBits;
};
struct INuiFrameTexture : IUnknown {
  virtual int STDMETHODCALLTYPE BufferLen() = 0;
  virtual int STDMETHODCALLTYPE Pitch() = 0;
  virtual HRESULT STDMETHODCALLTYPE LockRect(UINT level, LockedRect* rect, RECT* area, DWORD flags) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level, void* desc) = 0;
  virtual HRESULT STDMETHODCALLTYPE UnlockRect(UINT level) = 0;
};
struct ImageFrame {  // NUI_IMAGE_FRAME (SDK 1.5+)
  LARGE_INTEGER liTimeStamp;
  DWORD dwFrameNumber;
  int eImageType;
  int eResolution;
  INuiFrameTexture* pFrameTexture;
  DWORD dwFrameFlags;
  struct {
    int eDigitalZoom;
    LONG lCenterX;
    LONG lCenterY;
  } ViewArea;
};

using NuiGetSensorCountFn = HRESULT(WINAPI*)(int*);
using NuiInitializeFn = HRESULT(WINAPI*)(DWORD);
using NuiShutdownFn = void(WINAPI*)();
using NuiSkeletonTrackingEnableFn = HRESULT(WINAPI*)(HANDLE, DWORD);
using NuiSkeletonGetNextFrameFn = HRESULT(WINAPI*)(DWORD, SkeletonFrame*);
using NuiTransformSmoothFn = HRESULT(WINAPI*)(SkeletonFrame*, const SmoothParams*);
using NuiImageStreamOpenFn = HRESULT(WINAPI*)(int type, int resolution, DWORD flags, DWORD frame_limit,
                                              HANDLE event, HANDLE* stream);
// The flat API (NuiImageCamera.h) hands out a pointer to the SDK's frame; the
// struct-filling form belongs to INuiSensor only.
using NuiImageStreamGetNextFrameFn = HRESULT(WINAPI*)(HANDLE, DWORD, const ImageFrame**);
using NuiImageStreamReleaseFrameFn = HRESULT(WINAPI*)(HANDLE, const ImageFrame*);
using NuiCameraElevationSetAngleFn = HRESULT(WINAPI*)(LONG);
using NuiCameraElevationGetAngleFn = HRESULT(WINAPI*)(LONG*);

std::atomic<LogFn> g_log{nullptr};

void Log(const char* fmt, ...) {
  char line[512];
  va_list args;
  va_start(args, fmt);
  std::vsnprintf(line, sizeof(line), fmt, args);
  va_end(args);
  if (LogFn fn = g_log.load()) {
    fn(line);
  }
}

using Clock = std::chrono::steady_clock;

Options g_options;
std::atomic<Status> g_status{Status::kNoSensor};
std::atomic<uint32_t> g_last_tracked{0};
std::mutex g_mutex;
SkeletonFrame g_frame{};
uint64_t g_seq = 0;
std::atomic<int64_t> g_last_frame_ms{-1};
const Clock::time_point g_t0 = Clock::now();

// Depth (step 5.2), always kDepthWidth x kDepthHeight.
std::mutex g_depth_mutex;
std::vector<uint16_t> g_depth(kDepthWidth * kDepthHeight);
uint64_t g_depth_seq = 0;
std::atomic<int64_t> g_last_depth_ms{-1};

// Tilt motor (step 5.2).
constexpr int kNoRequest = 1000;
std::atomic<int> g_tilt_request{kNoRequest};
std::atomic<int> g_elevation{0};
std::atomic<bool> g_elevation_known{false};
std::atomic<bool> g_tilt_busy{false};
int64_t g_last_tilt_ms = -100000;
NuiCameraElevationSetAngleFn g_set_angle = nullptr;
NuiCameraElevationGetAngleFn g_get_angle = nullptr;

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - g_t0).count();
}

void SetStatus(Status s) {
  if (g_status.exchange(s) != s) {
    Log("[kinect] status: %s", StatusName(s));
  }
}

void ReadElevation() {
  LONG angle = 0;
  if (g_get_angle && SUCCEEDED(g_get_angle(&angle))) {
    g_elevation = static_cast<int>(angle);
    g_elevation_known = true;
  }
}

// Called from the worker loop: starts a helper thread for a pending tilt
// request, no more often than every 1.5 s.
void ServiceTilt() {
  if (!g_options.tilt.load()) {
    g_tilt_request = kNoRequest;  // Motor off in the settings: drop requests.
    return;
  }
  if (!g_set_angle || g_tilt_busy.load() || g_tilt_request.load() == kNoRequest ||
      NowMs() - g_last_tilt_ms < 1500) {
    return;
  }
  const int target = g_tilt_request.exchange(kNoRequest);
  if (target == kNoRequest) {
    return;
  }
  g_tilt_busy = true;
  g_last_tilt_ms = NowMs();
  std::thread([target] {
    const HRESULT hr = g_set_angle(target);
    ReadElevation();
    Log("[kinect] tilt: NuiCameraElevationSetAngle(%d) -> hr 0x%08lX, now %d degrees", target,
        static_cast<unsigned long>(hr), g_elevation.load());
    g_tilt_busy = false;
  }).detach();
}

// Automatic tilt (step 5.2, the user's request): the Xbox frames the player
// with the motor (NuiCameraAdjustTilt behind the game's FlintMotorManager);
// the PC runtime has nothing like it, and the game never asks here. With a
// player tracked and steady, this picks the angle that centres the body in the
// sensor's 43-degree vertical view, keeping the head inside it, and moves the
// motor when that differs by 3 degrees or more (at most every 4 s).
// Options::autotilt (marsrover.kinect_autotilt) turns it off.
constexpr float kPi = 3.14159265f;
constexpr float kHalfFovDeg = 21.5f;     // NUI_CAMERA_DEPTH_NOMINAL_VERTICAL_FOV / 2
constexpr float kHeadRoom = 0.15f;       // above the head joint
constexpr float kBodyEstimate = 1.85f;   // top of the head to the floor, when the feet are unknown
constexpr int kTiltThresholdDeg = 3;
constexpr int64_t kSteadyMs = 1500;
constexpr int64_t kTiltIntervalMs = 4000;
constexpr int64_t kForgetMs = 3000;      // nobody tracked this long: the next player is centred again

struct AutoTiltState {
  bool framed = false;        // step 6.3: the player was centred once; now only keep them in view
  int candidate = 1000;
  int64_t since_ms = 0;
  int64_t last_move_ms = -100000;
  int64_t last_seen_ms = 0;   // last frame with a tracked player
  int search_attempts = 0;    // since the player was last seen
};

// Nobody tracked (the sensor may be looking at the floor or the ceiling): like
// the console's FlintMotorManager (maxMotorAttemptsToFindSkeleton), try a few
// angles. The first aims at the middle of a person standing 2 m away (1.0 m
// up) when the floor is known, then +15 and 0 degrees.
constexpr int64_t kSearchAfterMs = 3000;
constexpr int kSearchAttempts = 3;

void SearchTilt(const SkeletonFrame& f, AutoTiltState& st, int64_t now) {
  if (st.search_attempts >= kSearchAttempts || now - st.last_seen_ms < kSearchAfterMs ||
      now - st.last_move_ms < kTiltIntervalMs) {
    return;
  }
  const int current = g_elevation.load();
  int target;
  const char* how;
  if (st.search_attempts == 0 && f.vFloorClipPlane.w > 0.3f && f.vFloorClipPlane.y > 0.5f) {
    const float h = f.vFloorClipPlane.w;
    target = static_cast<int>(std::lround(std::atan2(1.0f - h, 2.0f) * 180.0f / kPi));
    how = "aim at a standing player from the floor plane";
  } else {
    target = st.search_attempts <= 1 ? 15 : 0;
    how = "search";
  }
  ++st.search_attempts;
  if (std::abs(target - current) < kTiltThresholdDeg) {
    return;
  }
  Log("[kinect] auto tilt: nobody tracked for %.0f s (%s, attempt %d/%d): %d -> %d degrees",
      (now - st.last_seen_ms) / 1000.0, how, st.search_attempts, kSearchAttempts, current, target);
  st.last_move_ms = now;
  RequestElevation(target);
}

void AutoTilt(const SkeletonFrame& f, AutoTiltState& st) {
  if (!g_set_angle || !g_elevation_known.load() || g_tilt_busy.load()) {
    return;
  }
  // The tracked skeleton nearest to the sensor's axis.
  const SkeletonSlot* s = nullptr;
  for (const auto& c : f.SkeletonData) {
    if (c.eTrackingState == kTracked && (!s || std::abs(c.Position.x) < std::abs(s->Position.x))) {
      s = &c;
    }
  }
  const int64_t now = NowMs();
  if (st.last_seen_ms == 0) {
    st.last_seen_ms = now;  // Give the tracker a moment after start-up.
  }
  if (!s) {
    st.candidate = 1000;
    if (now - st.last_seen_ms > kForgetMs) {
      st.framed = false;  // The player left: centre the next one again.
    }
    SearchTilt(f, st, now);
    return;
  }
  st.last_seen_ms = now;
  st.search_attempts = 0;
  // Level (gravity) frame: rotate by the current elevation.
  const int current = g_elevation.load();
  const float a = current * kPi / 180.0f;
  auto level_y = [&](const Vec4& v) { return v.y * std::cos(a) + v.z * std::sin(a); };
  auto level_z = [&](const Vec4& v) { return v.z * std::cos(a) - v.y * std::sin(a); };
  constexpr uint32_t kHipCenter = 0, kHead = 3, kAnkleL = 14, kFootL = 15, kAnkleR = 18, kFootR = 19;
  constexpr uint32_t kClippedBottom = 0x8, kClippedTop = 0x4;
  const Vec4& head = s->SkeletonPositions[kHead];
  const float dist = level_z(head);
  if (dist < 0.8f) {
    return;
  }
  const float top = level_y(head) + kHeadRoom;
  float bottom = 0;
  const char* how = nullptr;
  float feet = 1e9f;
  for (uint32_t j : {kAnkleL, kFootL, kAnkleR, kFootR}) {
    if (s->eSkeletonPositionTrackingState[j] == kTracked) {
      feet = std::min(feet, level_y(s->SkeletonPositions[j]));
    }
  }
  if (feet < 1e8f && !(s->dwQualityFlags & kClippedBottom)) {
    bottom = feet - 0.05f;
    how = "feet";
  } else if (f.vFloorClipPlane.w > 0.3f && f.vFloorClipPlane.y > 0.5f) {
    bottom = -f.vFloorClipPlane.w;  // the sensor's height above the floor
    how = "floor plane";
  } else {
    bottom = top - kBodyEstimate;
    how = "estimate";
  }
  const float deg = 180.0f / kPi;
  float target_f = std::atan2((top + bottom) * 0.5f, dist) * deg;
  // Never cut the head off: the top must stay 1 degree inside the view.
  target_f = std::max(target_f, std::atan2(top, dist) * deg - (kHalfFovDeg - 1.0f));
  if ((s->dwQualityFlags & kClippedTop) && s->eSkeletonPositionTrackingState[kHead] != kTracked) {
    target_f = std::max(target_f, current + 5.0f);
    how = "head clipped";
  }
  int target = static_cast<int>(std::lround(target_f));
  target = target < -27 ? -27 : target > 27 ? 27 : target;
  // Step 6.3: every move blinds the tracker for about a second, and the game
  // pauses when it loses the skeleton. So the player is centred once; after
  // that the motor only moves when the head joint reaches the top edge or the
  // hip comes near the bottom edge, not
  // because the player stepped forward or back (the entry phase is played
  // that way, log 137).
  const char* why = "centre";
  if (st.framed) {
    const float head_deg = std::atan2(level_y(head), dist) * deg - current;  // the joint itself
    const Vec4& hip = s->SkeletonPositions[kHipCenter];
    const float hip_deg = std::atan2(level_y(hip), level_z(hip)) * deg - current;
    const bool head_out = head_deg > kHalfFovDeg - 0.5f ||
                          ((s->dwQualityFlags & kClippedTop) &&
                           s->eSkeletonPositionTrackingState[kHead] != kTracked);
    const bool hip_out = hip_deg < -(kHalfFovDeg - 3.0f);
    if (!head_out && !hip_out) {
      st.candidate = 1000;
      return;
    }
    why = head_out ? "head leaving the view" : "hip leaving the view";
  }
  if (std::abs(target - current) < kTiltThresholdDeg) {
    st.framed = true;
    st.candidate = 1000;
    return;
  }
  if (std::abs(target - st.candidate) > 2) {
    st.candidate = target;
    st.since_ms = now;
    return;
  }
  if (now - st.since_ms < kSteadyMs || now - st.last_move_ms < kTiltIntervalMs) {
    return;
  }
  // Heights are relative to the sensor (level), so -bottom is the sensor's height.
  Log("[kinect] auto tilt (%s): top of head %+.2f m, bottom %+.2f m (%s), distance %.2f m: %d -> %d degrees",
      why, top, bottom, how, dist, current, target);
  st.last_move_ms = now;
  st.candidate = 1000;
  st.framed = true;
  RequestElevation(target);
}

// Copies one depth frame into g_depth (upscaling 320x240).
bool StoreDepth(HANDLE stream, NuiImageStreamGetNextFrameFn next, NuiImageStreamReleaseFrameFn release,
                int resolution) {
  const ImageFrame* frame = nullptr;
  if (FAILED(next(stream, 0, &frame)) || !frame) {
    return false;
  }
  bool ok = false;
  LockedRect rect{};
  INuiFrameTexture* texture = frame->pFrameTexture;
  if (texture && SUCCEEDED(texture->LockRect(0, &rect, nullptr, 0)) &&
      rect.pBits) {
    const uint32_t w = resolution == kResolution640x480 ? 640 : 320;
    const uint32_t h = resolution == kResolution640x480 ? 480 : 240;
    const uint32_t scale = kDepthWidth / w;
    if (rect.size >= static_cast<INT>(rect.Pitch * (h - 1) + w * 2)) {
      std::lock_guard lock(g_depth_mutex);
      for (uint32_t y = 0; y < kDepthHeight; ++y) {
        const auto* src = reinterpret_cast<const uint16_t*>(rect.pBits + rect.Pitch * (y / scale));
        uint16_t* dst = g_depth.data() + y * kDepthWidth;
        if (scale == 1) {
          std::memcpy(dst, src, kDepthWidth * 2);
        } else {
          for (uint32_t x = 0; x < kDepthWidth; ++x) {
            dst[x] = src[x / scale];
          }
        }
      }
      ++g_depth_seq;
      ok = true;
    }
    texture->UnlockRect(0);
  }
  release(stream, frame);
  if (ok) {
    g_last_depth_ms = NowMs();
  }
  return ok;
}

void Worker() {
  HMODULE dll = LoadLibraryW(L"Kinect10.dll");
  if (!dll) {
    SetStatus(Status::kNoRuntime);
    Log("[kinect] Kinect10.dll not found (install the Kinect for Windows Runtime/SDK 1.8): "
        "gamepad skeleton only");
    return;
  }
  auto get_count = reinterpret_cast<NuiGetSensorCountFn>(GetProcAddress(dll, "NuiGetSensorCount"));
  auto init = reinterpret_cast<NuiInitializeFn>(GetProcAddress(dll, "NuiInitialize"));
  auto shutdown = reinterpret_cast<NuiShutdownFn>(GetProcAddress(dll, "NuiShutdown"));
  auto enable = reinterpret_cast<NuiSkeletonTrackingEnableFn>(
      GetProcAddress(dll, "NuiSkeletonTrackingEnable"));
  auto next = reinterpret_cast<NuiSkeletonGetNextFrameFn>(
      GetProcAddress(dll, "NuiSkeletonGetNextFrame"));
  auto smooth = reinterpret_cast<NuiTransformSmoothFn>(GetProcAddress(dll, "NuiTransformSmooth"));
  auto image_open = reinterpret_cast<NuiImageStreamOpenFn>(GetProcAddress(dll, "NuiImageStreamOpen"));
  auto image_next = reinterpret_cast<NuiImageStreamGetNextFrameFn>(
      GetProcAddress(dll, "NuiImageStreamGetNextFrame"));
  auto image_release = reinterpret_cast<NuiImageStreamReleaseFrameFn>(
      GetProcAddress(dll, "NuiImageStreamReleaseFrame"));
  if (!get_count || !init || !shutdown || !enable || !next || !smooth) {
    SetStatus(Status::kNoRuntime);
    Log("[kinect] Kinect10.dll is missing NUI exports: gamepad skeleton only");
    return;
  }
  AutoTiltState autotilt;
  g_set_angle = reinterpret_cast<NuiCameraElevationSetAngleFn>(
      GetProcAddress(dll, "NuiCameraElevationSetAngle"));
  g_get_angle = reinterpret_cast<NuiCameraElevationGetAngleFn>(
      GetProcAddress(dll, "NuiCameraElevationGetAngle"));
  const bool can_depth = image_open && image_next && image_release;
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  // The SDK's defaults: light smoothing, a little prediction.
  const SmoothParams params{0.5f, 0.5f, 0.5f, 0.05f, 0.04f};
  HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  HANDLE depth_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  HRESULT last_error = S_OK;

  for (;;) {
    // Turned off in the settings: the sensor stays closed (free for other
    // programs) until it is turned on again.
    if (!g_options.enabled.load()) {
      SetStatus(Status::kOff);
      last_error = S_OK;
      Sleep(250);
      continue;
    }
    const bool want_depth = can_depth && g_options.depth.load();
    int count = 0;
    HRESULT hr = get_count(&count);
    if (SUCCEEDED(hr) && count > 0) {
      hr = init(kInitUsesSkeleton | (want_depth ? kInitUsesDepthAndPlayerIndex : 0));
    } else if (SUCCEEDED(hr)) {
      hr = E_FAIL;
    }
    if (SUCCEEDED(hr)) {
      ResetEvent(event);
      hr = enable(event, 0);
      if (FAILED(hr)) {
        shutdown();
      }
    }
    if (FAILED(hr)) {
      SetStatus(Status::kNoSensor);
      if (hr != last_error) {
        last_error = hr;
        Log("[kinect] no sensor yet (%d found, hr 0x%08lX); retrying every 2 s", count,
            static_cast<unsigned long>(hr));
      }
      Sleep(2000);
      continue;
    }
    last_error = S_OK;
    Log("[kinect] sensor started (%d found), skeleton tracking on, smoothing %s, depth %s",
        count, g_options.smooth.load() ? "on" : "off", want_depth ? "on" : "off");

    // Depth with player index: 640x480 like the console's HUD stream, else 320x240.
    HANDLE depth_stream = nullptr;
    int depth_resolution = -1;
    if (want_depth) {
      for (int res : {kResolution640x480, kResolution320x240}) {
        ResetEvent(depth_event);
        const HRESULT dhr = image_open(kImageTypeDepthAndPlayerIndex, res, 0, 2, depth_event,
                                       &depth_stream);
        if (SUCCEEDED(dhr)) {
          depth_resolution = res;
          break;
        }
        Log("[kinect] depth stream %s refused (hr 0x%08lX)",
            res == kResolution640x480 ? "640x480" : "320x240", static_cast<unsigned long>(dhr));
        depth_stream = nullptr;
      }
      if (depth_stream) {
        Log("[kinect] depth stream open: %s, depth << 3 | player",
            depth_resolution == kResolution640x480 ? "640x480" : "320x240 (upscaled)");
      }
    }
    ReadElevation();
    if (g_elevation_known) {
      Log("[kinect] tilt: sensor at %d degrees%s", g_elevation.load(),
          g_options.tilt.load() ? "" : " (motor off in the settings: requests ignored)");
    }

    int64_t last_ok = NowMs();
    uint64_t frames = 0;
    uint64_t depth_frames = 0;
    for (;;) {
      if (!g_options.enabled.load()) {
        Log("[kinect] turned off in the settings: closing the sensor");
        break;
      }
      if (can_depth && g_options.depth.load() != want_depth) {
        Log("[kinect] depth turned %s in the settings: restarting the sensor",
            want_depth ? "off" : "on");
        break;
      }
      ServiceTilt();
      HANDLE events[2] = {event, depth_event};
      const DWORD n = depth_stream ? 2 : 1;
      const DWORD w = WaitForMultipleObjects(n, events, FALSE, 500);
      if (w == WAIT_TIMEOUT || w == WAIT_FAILED) {
        if (NowMs() - last_ok > 3000) {
          Log("[kinect] no frames for 3 s (sensor unplugged?): restarting");
          break;
        }
        continue;
      }
      if (depth_stream && WaitForSingleObject(depth_event, 0) == WAIT_OBJECT_0) {
        if (StoreDepth(depth_stream, image_next, image_release, depth_resolution) &&
            ++depth_frames == 1) {
          Log("[kinect] first depth frame");
        }
      }
      if (WaitForSingleObject(event, 0) != WAIT_OBJECT_0) {
        continue;
      }
      SkeletonFrame f;
      std::memset(&f, 0, sizeof(f));
      hr = next(0, &f);
      if (hr == kFrameNoData) {
        continue;
      }
      if (FAILED(hr)) {
        Log("[kinect] NuiSkeletonGetNextFrame failed (hr 0x%08lX): restarting",
            static_cast<unsigned long>(hr));
        break;
      }
      // The PC runtime leaves vNormalToGravity at zero; the console fills it from
      // the accelerometer, and the game rotates the hands by it (sub_82BBD8A0).
      // Up, in sensor space, for a sensor tilted up by a: (0, cos a, sin a).
      if (f.vNormalToGravity.x == 0 && f.vNormalToGravity.y == 0 && f.vNormalToGravity.z == 0 &&
          g_elevation_known.load()) {
        const float a = g_elevation.load() * 3.14159265f / 180.0f;
        f.vNormalToGravity = Vec4{0.0f, std::cos(a), std::sin(a), 0.0f};
      }
      if (g_options.smooth.load()) {
        smooth(&f, &params);
      }
      last_ok = NowMs();
      g_last_frame_ms = last_ok;
      {
        std::lock_guard lock(g_mutex);
        g_frame = f;
        ++g_seq;
      }
      g_last_tracked = TrackedCount(f);
      SetStatus(Status::kRunning);
      if (g_options.tilt.load() && g_options.autotilt.load()) {
        AutoTilt(f, autotilt);
      }
      if (++frames == 1) {
        Log("[kinect] first skeleton frame (#%lu, %u tracked)",
            static_cast<unsigned long>(f.dwFrameNumber), TrackedCount(f));
      }
    }
    while (g_tilt_busy.load()) {
      Sleep(50);
    }
    g_elevation_known = false;
    g_last_tracked = 0;
    shutdown();
    SetStatus(Status::kNoSensor);
    if (g_options.enabled.load()) {
      Sleep(1000);
    }
  }
}

}  // namespace

void SetLogger(LogFn fn) { g_log = fn; }

void Start() {
  static std::once_flag once;
  std::call_once(once, [] {
    if (!g_options.enabled.load()) {
      g_status = Status::kOff;
      Log("[kinect] off in the settings (marsrover.kinect): sensor not used until turned on");
    }
    std::thread(Worker).detach();
  });
}

Options& GetOptions() { return g_options; }

Status GetStatus() { return g_status.load(); }

uint32_t LastTrackedCount() { return g_last_tracked.load(); }

const char* StatusName(Status s) {
  switch (s) {
    case Status::kOff: return "off";
    case Status::kNoRuntime: return "no runtime";
    case Status::kNoSensor: return "no sensor";
    case Status::kRunning: return "running";
  }
  return "?";
}

bool Latest(SkeletonFrame* out, uint64_t* seq) {
  std::lock_guard lock(g_mutex);
  if (g_seq == *seq) {
    return false;
  }
  *seq = g_seq;
  *out = g_frame;
  return true;
}

uint32_t MsSinceLastFrame() {
  const int64_t last = g_last_frame_ms.load();
  return last < 0 ? 0xFFFFFFFFu : static_cast<uint32_t>(NowMs() - last);
}

uint32_t TrackedCount(const SkeletonFrame& f) {
  uint32_t n = 0;
  for (const auto& s : f.SkeletonData) {
    n += s.eTrackingState == kTracked;
  }
  return n;
}

bool LatestDepth(uint16_t* out, uint64_t* seq) {
  std::lock_guard lock(g_depth_mutex);
  if (g_depth_seq == *seq) {
    return false;
  }
  *seq = g_depth_seq;
  std::memcpy(out, g_depth.data(), g_depth.size() * sizeof(uint16_t));
  return true;
}

bool DepthRunning() {
  const int64_t last = g_last_depth_ms.load();
  return last >= 0 && NowMs() - last < 1000;
}

void RequestElevation(int degrees) {
  g_tilt_request = degrees < -27 ? -27 : degrees > 27 ? 27 : degrees;
}

bool GetElevation(int* degrees) {
  if (!g_elevation_known.load() || g_status.load() != Status::kRunning) {
    return false;
  }
  *degrees = g_elevation.load();
  return true;
}

}  // namespace kinect
