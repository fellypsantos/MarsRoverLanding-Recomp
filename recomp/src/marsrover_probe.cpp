// marsrover - counting probes on script natives (step 3.6 diagnostics).
//
// Which natives the script calls in each phase, and with which constant
// parameters. Every 5 s the log gets one "[probe]" line per native that ran,
// with its call count over that window and the bytecode signatures seen (the
// first bytes at FFrame::Code; 24 XX = byte constant XX, e.g. a joint index).
// Off by default since step 6.5: MARSROVER_DEBUG_LOG=1 (every diagnostic) or
// MARSROVER_PROBE=1 (only these) turn it on.

#include <array>
#include <atomic>
#include <chrono>
#include <format>
#include <mutex>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <rex/logging/log_category.h>

#include "marsrover_options.h"
#include "marsrover_probe.h"
#include "marsrover_scriptdump.h"

namespace {

using rex::be_u32;
using rex::u32;
using rex::u8;

constexpr unsigned kMaxProbes = 64;
constexpr unsigned kMaxSigs = 12;
constexpr unsigned kSigBytes = 6;

struct Sig {
  std::array<u8, kSigBytes> bytes{};
  u32 count = 0;
};

struct Probe {
  const char* name = nullptr;
  u32 total = 0;
  u32 window = 0;
  Sig sigs[kMaxSigs];
  unsigned nsigs = 0;
  bool vtable_logged = false;
};

std::mutex g_mutex;
Probe g_probes[kMaxProbes];
std::chrono::steady_clock::time_point g_last_dump = std::chrono::steady_clock::now();

bool Enabled() {
  static const bool enabled = [] {
    char buf[8] = {};
    return MarsroverDebugLog() ||
           (GetEnvironmentVariableA("MARSROVER_PROBE", buf, sizeof(buf)) && buf[0] == '1');
  }();
  return enabled;
}

void DumpLocked() {
  std::string lines;
  for (auto& p : g_probes) {
    if (!p.name || !p.window) {
      continue;
    }
    std::string sigs;
    for (unsigned i = 0; i < p.nsigs; ++i) {
      sigs += " [";
      for (u8 b : p.sigs[i].bytes) {
        sigs += std::format("{:02X}", b);
      }
      sigs += std::format(" x{}]", p.sigs[i].count);
      p.sigs[i].count = 0;
    }
    REXLOG_CAT_INFO(::rex::log::cpu, "[probe] {} {}/5s (total {}){}", p.name, p.window, p.total,
                    sigs);
    p.window = 0;
  }
}

}  // namespace

bool MarsroverDebugLog() {
  static const bool on = [] {
    char buf[8] = {};
    return GetEnvironmentVariableA("MARSROVER_DEBUG_LOG", buf, sizeof(buf)) && buf[0] == '1';
  }();
  return on;
}

void MarsroverProbeHit(unsigned index, const char* name, PPCContext& ctx, uint8_t* base) {
  // UGestureManager::Tick runs from RovGameInfo.Tick: a way into the game
  // mode objects for MARSROVER_SCRIPT_DUMP (once a second is plenty).
  if (index == 28 && ctx.r4.u32 && MarsroverScriptDumpEnabled()) {
    static std::atomic<u32> ticks{0};
    if (ticks.fetch_add(1) % 8 == 0) {
      MarsroverWatchGameMode(base, ctx.r4.u32);
    }
  }
  if (!Enabled() || index >= kMaxProbes) {
    return;
  }
  std::array<u8, kSigBytes> sig{};
  const u32 frame = ctx.r4.u32;
  u32 self = ctx.r3.u32;
  u32 vtable = 0;
  if (frame) {
    const u32 code = *rex::memory::GuestPtr<be_u32*>(base, frame + 24);
    if (code) {
      const u8* p = rex::memory::GuestPtr<u8*>(base, code);
      for (unsigned i = 0; i < kSigBytes; ++i) {
        sig[i] = p[i];
      }
    }
  }
  if (self) {
    vtable = *rex::memory::GuestPtr<be_u32*>(base, self);
  }
  std::lock_guard lock(g_mutex);
  Probe& p = g_probes[index];
  p.name = name;
  ++p.total;
  ++p.window;
  if (!p.vtable_logged && vtable) {
    p.vtable_logged = true;
    // The virtuals the bone getters call: poser +0x180, gesture manager +0x128.
    const u32 v180 = *rex::memory::GuestPtr<be_u32*>(base, vtable + 0x180);
    const u32 v128 = *rex::memory::GuestPtr<be_u32*>(base, vtable + 0x128);
    REXLOG_CAT_INFO(::rex::log::cpu,
                    "[probe] first {}: this {:#010x} vtable {:#010x} (+0x128 {:#010x}, +0x180 "
                    "{:#010x})",
                    name, self, vtable, v128, v180);
  }
  bool matched = false;
  for (unsigned i = 0; i < p.nsigs; ++i) {
    if (p.sigs[i].bytes == sig) {
      ++p.sigs[i].count;
      matched = true;
      break;
    }
  }
  if (!matched && p.nsigs < kMaxSigs) {
    p.sigs[p.nsigs].bytes = sig;
    p.sigs[p.nsigs].count = 1;
    ++p.nsigs;
  }
  const auto now = std::chrono::steady_clock::now();
  if (now - g_last_dump >= std::chrono::seconds(5)) {
    g_last_dump = now;
    DumpLocked();
  }
}
