// marsrover - frame rate above 30 FPS (step 6.7).
//
// How the game holds 30 FPS: the Xbox 360 D3D in the game paces its flips on
// the guest vertical blanks. Each swap (sub_82B59A48) packs the front buffer
// address, the presentation interval and a "late" threshold into one word and
// queues a GPU interrupt that calls sub_82B59898 with it:
//   bits 12-31  front buffer address (4 KB aligned)
//   bits  8-11  vblanks per flip, from D3DRS_PRESENTINTERVAL (device+14000):
//               DEFAULT/ONE -> 1, TWO -> 2, THREE -> 3, IMMEDIATE -> 0
//   bits  0- 7  a flip that arrives later than its vblank flips at once when
//               it is less than this percent into the next vblank period,
//               otherwise it waits for the next vblank (the game sends 0)
// sub_82B59898 sets the flip's target to (vblank of the last flip + interval)
// and queues it on the device (+16980, 8 entries); the vblank handler
// (sub_82B59768, +16952 counts the vblanks) flips when the count reaches the
// target. The game uses interval 2 on 60 Hz blanks: 30 FPS. The CPU side then
// waits for ring space, so the whole game runs at the flip rate.
//
// UE3 moves everything by the real frame time (variable time step): at 60 FPS
// a matinee still plays 1.00 s per second (log 121). UE3 also has its own
// limiter, GEngine->GetMaxTickRate: bSmoothFrameRate with Min/Max
// SmoothedFrameRate 22/62 from the ini, which holds the game at ~60 whatever
// the vblanks. GEngine is the global 0x842E4A74 (a FlintGameEngine, vtable
// 0x822BA7D0); MaxSmoothedFrameRate is at +0x4AC and MinSmoothedFrameRate at
// +0x4B0 (found by a memory scan: the only 62.0, 22.0 pairs are this object
// and the class defaults of Engine, GameEngine and FlintGameEngine).
//
// What marsrover.fps = N does (marsrover_settings.cpp calls MarsroverFpsApply):
// - vsync on, N = 30: nothing, the game as it was.
// - vsync on, N > 30: the runtime's guest vblank (gpu.vblank_rate, title
//   layer, so it is never saved) runs at N Hz; each flip is rewritten to
//   interval 1 and threshold 100, so a late frame flips at once instead of
//   waiting a whole vblank (with threshold 0 at 120 Hz the game snapped to 60
//   because its frames take ~7.5 ms); the UE3 limiter is set to 1000 (off).
// - vsync off: the runtime sends vblanks at 1 kHz whatever gpu.vblank_rate
//   says, so the UE3 limiter holds N (Min = Max = N), 30 included.
// Measured on this PC (log 130, no limit): ~120-135 FPS in the entry phase.

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <format>
#include <string>

#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>
#include <rex/settings_registry.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "marsrover_options.h"

namespace {

using rex::u32;
using rex::u64;

constexpr u32 kGEngine = 0x842E4A74;
constexpr u32 kFlintGameEngineVtable = 0x822BA7D0;
constexpr u32 kMaxSmoothed = 0x4AC;
constexpr u32 kMinSmoothed = 0x4B0;
constexpr u32 kDevicePtr = 0x82000AFC;  // *(*kDevicePtr) is the D3D device.
constexpr u32 kDeviceVblanks = 16952;
constexpr float kNoLimit = 1000.0f;

std::atomic<int> g_target{30};
std::atomic<bool> g_vsync{true};
std::atomic<float> g_measured{0.0f};

// MARSROVER_FPS_LOG=1 (or MARSROVER_DEBUG_LOG=1): flips and vblanks per
// second every 5 s.
bool FpsLog() {
  static const bool on = [] {
    const char* v = std::getenv("MARSROVER_FPS_LOG");
    return (v && *v && *v != '0') || MarsroverDebugLog();
  }();
  return on;
}

u32 Rd(rex::u8* base, u32 a) { return _byteswap_ulong(*reinterpret_cast<const u32*>(base + a)); }
void Wr(rex::u8* base, u32 a, u32 v) { *reinterpret_cast<u32*>(base + a) = _byteswap_ulong(v); }
u32 Bits(float f) {
  u32 b;
  std::memcpy(&b, &f, 4);
  return b;
}
float Float(u32 b) {
  float f;
  std::memcpy(&f, &b, 4);
  return f;
}

// GEngine's limiter: the values to hold, or the game's own (restored after we
// changed them).
void ApplyEngineLimit(rex::u8* base, int target, bool vsync) {
  static u32 orig_max = 0, orig_min = 0;  // The game's, read before the first change.
  const u32 engine = Rd(base, kGEngine);
  if (engine < 0x40000000 || engine >= 0x80000000 || Rd(base, engine) != kFlintGameEngineVtable) {
    return;
  }
  const u32 max_now = Rd(base, engine + kMaxSmoothed);
  const u32 min_now = Rd(base, engine + kMinSmoothed);
  u32 want_max, want_min;
  if (vsync && target <= 30) {
    if (!orig_max) return;  // Never changed.
    want_max = orig_max;
    want_min = orig_min;
  } else {
    const float cap = vsync ? kNoLimit : float(target);
    want_max = want_min = Bits(cap);
  }
  if (max_now == want_max && min_now == want_min) return;
  if (!orig_max) {
    orig_max = max_now;
    orig_min = min_now;
  }
  Wr(base, engine + kMaxSmoothed, want_max);
  Wr(base, engine + kMinSmoothed, want_min);
  REXLOG_CAT_INFO(::rex::log::cpu, "[fps] engine limiter (GEngine {:#010x}): {:g}/{:g} -> {:g}/{:g}",
                  engine, Float(max_now), Float(min_now), Float(want_max), Float(want_min));
}

}  // namespace

void MarsroverFpsApply(int target, bool vsync) {
  target = std::clamp(target, 30, 240);
  g_target = target;
  g_vsync = vsync;
  // The guest vblank rate, at the title layer so the config file never gets
  // it. A player's own gpu.vblank_rate (file, environment) wins.
  const double rate = (vsync && target > 30) ? double(target) : 0.0;
  auto result =
      REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "gpu.vblank_rate", std::to_string(rate));
  REXLOG_CAT_INFO(::rex::log::cpu, "[fps] target {} FPS, vsync {}: {}{}", target,
                  vsync ? "on" : "off",
                  !vsync ? "1 kHz vblanks, the game's limiter holds the rate"
                  : target > 30
                      ? std::format("vblanks at {} Hz, interval 1, late frames flip at once", target)
                      : std::string("the game's own pacing (2 vblanks of 60 Hz)"),
                  result ? "" : std::format(" (gpu.vblank_rate kept: {})", result.error().message));
}

float MarsroverMeasuredFps() { return g_measured.load(); }

REX_EXTERN(__imp__sub_82B59898);

REX_HOOK_RAW(sub_82B59898) {
  const u32 packed = ctx.r3.u32;
  const u32 interval = (packed >> 8) & 0xF;
  const int target = g_target.load();
  const bool vsync = g_vsync.load();
  if (target > 30 || !vsync) {
    ctx.r3.u64 = (packed & ~0xFFFu) | (1u << 8) | 100u;
  }
  ApplyEngineLimit(base, target, vsync);

  // Flips per second, for the settings window (every 0.5 s).
  {
    static u64 start = GetTickCount64();
    static u32 flips = 0;
    ++flips;
    const u64 now = GetTickCount64();
    if (now - start >= 500) {
      g_measured = float(flips * 1000.0 / double(now - start));
      start = now;
      flips = 0;
    }
  }

  if (FpsLog()) {
    static u64 window_start = GetTickCount64();
    static u32 flips = 0, last_vblanks = 0, last_interval = ~0u;
    ++flips;
    const u64 now = GetTickCount64();
    const u64 elapsed = now - window_start;
    if (elapsed >= 5000 || interval != last_interval) {
      const u32 device = Rd(base, Rd(base, kDevicePtr));
      const u32 vblanks = device ? Rd(base, device + kDeviceVblanks) : 0;
      if (elapsed > 0 && last_interval != ~0u) {
        REXLOG_CAT_INFO(::rex::log::cpu,
                        "[fps] {:.1f} flips/s, {:.1f} vblanks/s over {} ms (game interval {}, "
                        "target {}, vsync {})",
                        flips * 1000.0 / double(elapsed),
                        (vblanks - last_vblanks) * 1000.0 / double(elapsed), elapsed,
                        last_interval, target, vsync ? "on" : "off");
      }
      if (interval != last_interval) {
        REXLOG_CAT_INFO(::rex::log::cpu, "[fps] game interval now {} (threshold {}%)", interval,
                        packed & 0xFF);
      }
      last_interval = interval;
      last_vblanks = vblanks;
      window_start = now;
      flips = 0;
    }
  }
  __imp__sub_82B59898(ctx, base);
}
