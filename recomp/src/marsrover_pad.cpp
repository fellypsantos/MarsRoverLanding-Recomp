// marsrover - the game's own view of the controller (XamInputGetState).
//
// The game polls XamInputGetState for users 0-3 on its input thread
// (sub_82A96330, and sub_82A961D0 for a single poll): flags 1 (gamepad), then
// flags 8 when that fails, into a ring of 84-byte records (a timestamp and four
// "connected + XINPUT_STATE" slots). UE3 turns those states into
// XboxTypeS_* keys, which [GFxUI.KeyMap] maps for Scaleform.
//
// This hook watches what the game receives (button changes go to the log as
// [pad]) and, for automated tests, can press buttons on a schedule:
//   MARSROVER_PADSCRIPT=20:down,22:down,24:a     seconds since the first poll
//   (each press is held for 0.25 s; names: a b x y up down left right start
//   back lb rb ls rs).
// With MARSROVER_PAD=0 the physical controller is hidden from the game too, so
// a scripted run only sees the script.

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>
#include <rex/types.h>

#include "generated/default/marsrover_funcs.h"
#include "marsrover_menunav.h"
#include "marsrover_options.h"

namespace {

using rex::u16;
using rex::u32;
using rex::u8;

struct ScriptPress {
  double at;
  u16 buttons;
};

u16 ButtonFromName(const std::string& n) {
  if (n == "up") return 0x0001;
  if (n == "down") return 0x0002;
  if (n == "left") return 0x0004;
  if (n == "right") return 0x0008;
  if (n == "start") return 0x0010;
  if (n == "back") return 0x0020;
  if (n == "ls") return 0x0040;
  if (n == "rs") return 0x0080;
  if (n == "lb") return 0x0100;
  if (n == "rb") return 0x0200;
  if (n == "a") return 0x1000;
  if (n == "b") return 0x2000;
  if (n == "x") return 0x4000;
  if (n == "y") return 0x8000;
  return 0;
}

std::string Env(const char* name) {
  char buf[1024] = {};
  DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
  return (n > 0 && n < sizeof(buf)) ? std::string(buf, n) : std::string();
}

const std::vector<ScriptPress>& Script() {
  static const std::vector<ScriptPress> script = [] {
    std::vector<ScriptPress> out;
    std::string s = Env("MARSROVER_PADSCRIPT");
    size_t pos = 0;
    while (pos < s.size()) {
      size_t end = s.find(',', pos);
      if (end == std::string::npos) end = s.size();
      std::string item = s.substr(pos, end - pos);
      size_t colon = item.find(':');
      if (colon != std::string::npos) {
        u16 b = ButtonFromName(item.substr(colon + 1));
        if (b) out.push_back({std::atof(item.substr(0, colon).c_str()), b});
      }
      pos = end + 1;
    }
    if (!out.empty()) {
      REXLOG_CAT_INFO(::rex::log::cpu, "[pad] script: {} presses (MARSROVER_PADSCRIPT)",
                      out.size());
    }
    return out;
  }();
  return script;
}

bool HidePhysicalPad() {
  static const bool hide = Env("MARSROVER_PAD") == "0";
  return hide;
}

double Now() {
  static LARGE_INTEGER freq = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return f;
  }();
  LARGE_INTEGER c;
  QueryPerformanceCounter(&c);
  return double(c.QuadPart) / double(freq.QuadPart);
}

u16 ScriptButtons() {
  const auto& script = Script();
  if (script.empty()) return 0;
  static const double t0 = Now();
  const double t = Now() - t0;
  u16 b = 0;
  for (const auto& p : script) {
    if (t >= p.at && t < p.at + 0.25) b |= p.buttons;
  }
  return b;
}

PPCFunc* FindRuntimeExport(const char* name) {
  HMODULE module = GetModuleHandleW(L"rexkernel.dll");
  return module ? reinterpret_cast<PPCFunc*>(GetProcAddress(module, name)) : nullptr;
}

std::atomic<u16> g_physical_buttons{0};
std::atomic<u16> g_script_buttons{0};

}  // namespace

u16 MarsroverPadPhysicalButtons() { return g_physical_buttons.load(); }
u16 MarsroverPadScriptButtons() { return g_script_buttons.load(); }

// XamInputGetState(user, flags, XINPUT_STATE* state) -> ERROR_SUCCESS or
// ERROR_DEVICE_NOT_CONNECTED. XINPUT_STATE is big-endian: packet u32, then
// buttons u16, triggers u8 u8, thumbs i16 x4.
REX_HOOK_RAW(__imp__XamInputGetState) {
  const u32 user = ctx.r3.u32;
  const u32 flags = ctx.r4.u32;
  const u32 state_address = ctx.r5.u32;
  static PPCFunc* const original = FindRuntimeExport("__imp__XamInputGetState");
  static std::atomic<u32> calls{0};
  if (calls.fetch_add(1) < 4 && MarsroverDebugLog()) {
    REXLOG_CAT_INFO(::rex::log::cpu, "[pad] XamInputGetState(user {}, flags {:#x}) first calls",
                    user, flags);
  }

  u32 result = 0x48F;  // ERROR_DEVICE_NOT_CONNECTED
  if (original && !HidePhysicalPad()) {
    original(ctx, base);
    result = ctx.r3.u32;
  }

  const u16 scripted = (user == 0) ? ScriptButtons() : 0;
  const bool scripting = !Script().empty() && user == 0;
  if (user == 0 && flags == 1) {
    u16 physical = 0;
    if (state_address && result == 0) {
      const u8* s = base + state_address;
      physical = u16((s[4] << 8) | s[5]);
    }
    g_physical_buttons = physical;
    g_script_buttons = scripted;
  }
  if (state_address && (scripting || (HidePhysicalPad() && user == 0))) {
    u8* s = base + state_address;
    if (result != 0) {
      std::memset(s, 0, 16);
      result = 0;
    }
    // The packet number must change whenever the state does: the runtime's
    // number plus one per change of the scripted buttons.
    static u16 last_scripted = 0;
    static u32 script_changes = 0;
    if (scripted != last_scripted) {
      last_scripted = scripted;
      ++script_changes;
    }
    const u16 buttons = u16((s[4] << 8) | s[5]) | scripted;
    s[4] = u8(buttons >> 8);
    s[5] = u8(buttons);
    const u32 packet = u32((s[0] << 24) | (s[1] << 16) | (s[2] << 8) | s[3]) + script_changes;
    s[0] = u8(packet >> 24); s[1] = u8(packet >> 16); s[2] = u8(packet >> 8); s[3] = u8(packet);
  }

  // Step 6.2: View/Back + Start opens the settings window, so while View/Back
  // is held the game does not see Start.
  if (state_address && result == 0) {
    u8* s = base + state_address;
    constexpr u16 kStart = 0x0010, kBack = 0x0020;
    const u16 buttons = u16((s[4] << 8) | s[5]);
    if ((buttons & kBack) && (buttons & kStart)) {
      const u16 hidden = buttons & ~kStart;
      s[4] = u8(hidden >> 8);
      s[5] = u8(hidden);
    }
  }

  if (user == 0 && flags == 1 && state_address && result == 0) {
    u8* s = base + state_address;
    static u16 last = 0;
    u16 buttons = u16((s[4] << 8) | s[5]);
    if (buttons != last) {
      REXLOG_CAT_INFO(::rex::log::cpu, "[pad] game sees buttons {:#06x} (was {:#06x})", buttons,
                      last);
      last = buttons;
    }
  }
  ctx.r3.u64 = result;
}
