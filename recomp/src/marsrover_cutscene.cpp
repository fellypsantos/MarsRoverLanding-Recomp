// marsrover - skipping the mission's opening cutscene (step 6.4).
//
// After LAUNCH the mission plays one long matinee (SeqAct_Interp_0 with
// InterpData_0, 94.95 s) that keeps running under the whole entry phase. Its
// event tracks (read from memory, log 084):
//   group "Test":  StartVoiceOfAllen 1.06 (the narrator's credit), StartVO 5.04
//                  (the narration), StartGameplay 18.77, Halfway 48.59, ninty 83.10
//   group "Audio": Turb_Start 5.00, Burn_Start 9.00 (turbulence and burn sounds)
// StartGameplay ends the cinematic: Kismet then shows the entry tutorial and
// the 3-2-1 countdown (about 9 s, driven by Kismet, not by the matinee) and
// the playable phase starts. No matinee here has bIsSkippable, so UE3's own
// CANCELMATINEE does nothing, and skipping to the end would skip the phase.
//
// The skip moves the matinee to just before StartGameplay with
// SetPosition(t, bJump = FALSE): the tracks are evaluated there and the events
// on the way fire (the audio ones), except StartVoiceOfAllen and StartVO, whose
// keys are moved out of the way during the call, so the intro narration does
// not play over the tutorial. StartGameplay then fires on the next frame as
// usual. Tested (logs 080-081): the playable phase starts 18 s earlier, with
// the matinee where the game expects it (a jump past StartGameplay only
// shortens the phase, because the tutorial still takes its 9 s).
//
// When: always on A pressed during the cinematic (a press that started before
// the cinematic does not count), and by itself when marsrover.skip_intro is on.
//
// Matinee in this build (USeqAct_Interp, vtable 0x822226C0, StaticClass
// sub_825EFBD8):
//   +368 PlayRate  +372 Position  +380 flags (0x80000000 bIsPlaying,
//   0x40000000 bPaused, 0x00040000 bIsSkippable)  +396 InterpData
//   +400/+404 GroupInst (virtual +292 = group actor).
//   InterpData +148 InterpLength, +0x9C/+0xA0 InterpGroups.
//   InterpGroup +0x40/+0x44 InterpTracks, +0x4C GroupName (FName).
//   InterpTrackEvent +0x80/+0x84 EventTrack, keys of 12 bytes {f32 Time, FName}.
//   UObject +0x2C/+0x30 Name (FName index, number + 1).
// sub_8267C4B8 = StepInterp(DeltaTime in f1), once a frame on the game thread
// for every playing matinee. sub_8267DA30 = SetPosition(f1, bJump in r5).
// GNames (TArray<FNameEntry*>) is at 0x842F82E8, text at entry +8.
// ULocalPlayer::Exec (sub_827518C0) holds CANCELMATINEE.
//
// Diagnostics: MARSROVER_CUT_LOG=1 logs every matinee once a second.

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <string>
#include <unordered_map>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <rex/logging/log_category.h>
#include <rex/ppc/call.h>
#include <rex/ppc/hook.h>
#include <rex/ppc/recompiled_code.h>
#include <rex/types.h>

#include "generated/default/marsrover_funcs.h"
#include "marsrover_menunav.h"
#include "marsrover_options.h"

namespace {

using rex::be_f32;
using rex::be_u32;
using rex::u16;
using rex::u32;
using rex::u8;

constexpr u32 kGNames = 0x842F82E8;
constexpr u32 kNameText = 8;
constexpr u32 kPlaying = 0x80000000u;
constexpr u16 kButtonA = 0x1000;
constexpr float kBeforeEvent = 0.1f;  // The skip lands this far before StartGameplay.
constexpr float kNoKey = 1.0e6f;      // Time given to a suppressed key during the jump.
const char* const kGameplayEvent = "StartGameplay";
const char* const kSuppressed[] = {"StartVoiceOfAllen", "StartVO"};

u32 U32(u8* base, u32 a) { return *rex::memory::GuestPtr<be_u32*>(base, a); }
float F32(u8* base, u32 a) { return *rex::memory::GuestPtr<be_f32*>(base, a); }
void SetF32(u8* base, u32 a, float v) { *rex::memory::GuestPtr<be_f32*>(base, a) = v; }

bool Readable(u8* base, u32 addr, u32 size) {
  MEMORY_BASIC_INFORMATION mbi{};
  const u8* p = base + addr;
  if (addr < 0x10000 || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
  return p + size <= static_cast<const u8*>(mbi.BaseAddress) + mbi.RegionSize;
}

// FName to text through GNames ("" when it cannot be read).
std::string NameOf(u8* base, u32 index, u32 number) {
  if (index >= U32(base, kGNames + 4)) return {};
  const u32 e = U32(base, U32(base, kGNames) + 4 * index);
  if (!Readable(base, e, kNameText + 64)) return {};
  std::string s;
  for (u32 i = 0; i < 64; ++i) {
    const char c = char(*rex::memory::GuestPtr<u8*>(base, e + kNameText + i));
    if (!c) break;
    s += c;
  }
  if (number) s += std::format("_{}", number - 1);
  return s;
}

std::string ObjName(u8* base, u32 obj) { return NameOf(base, U32(base, obj + 0x2C), U32(base, obj + 0x30)); }

bool NamesOk(u8* base) {
  static int ok = -1;
  if (ok < 0) {
    ok = Readable(base, kGNames, 12) && U32(base, kGNames + 4) > 1000 && NameOf(base, 0, 0) == "None";
    REXLOG_CAT_INFO(::rex::log::cpu, "[cut] GNames at {:#010x}: {}", kGNames,
                    ok ? std::format("{} names", U32(base, kGNames + 4)) : "not found, no skip");
  }
  return ok == 1;
}

struct EventKey {
  u32 addr;  // Guest address of the key (its f32 Time).
  float time;
  std::string name;
  std::string group;
};

// Every event key of the matinee's InterpTrackEvent tracks.
std::vector<EventKey> EventKeys(u8* base, u32 interp) {
  std::vector<EventKey> keys;
  const u32 data = U32(base, interp + 396);
  if (!data) return keys;
  const u32 groups = U32(base, data + 0x9C);
  for (u32 g = 0; g < U32(base, data + 0xA0) && g < 64; ++g) {
    const u32 grp = U32(base, groups + 4 * g);
    if (!grp) continue;
    const std::string group = NameOf(base, U32(base, grp + 0x4C), U32(base, grp + 0x50));
    const u32 tracks = U32(base, grp + 0x40);
    for (u32 t = 0; t < U32(base, grp + 0x44) && t < 64; ++t) {
      const u32 tr = U32(base, tracks + 4 * t);
      if (!tr || ObjName(base, tr).rfind("InterpTrackEvent", 0) != 0) continue;
      const u32 a = U32(base, tr + 0x80);
      for (u32 k = 0; k < U32(base, tr + 0x84) && k < 256; ++k) {
        const u32 key = a + 12 * k;
        keys.push_back({key, F32(base, key), NameOf(base, U32(base, key + 4), U32(base, key + 8)), group});
      }
    }
  }
  return keys;
}

struct Matinee {
  bool inspected = false;
  float gameplay = -1.0f;  // Time of StartGameplay, -1 when it has none.
  bool done = false;       // Skipped, or past the cinematic.
  float last_pos = 0.0f;
  DWORD next_log = 0;
};
std::unordered_map<u32, Matinee> g_matinees;  // Game thread only.
u16 g_prev_buttons = 0xFFFF;                   // Held at the start: not a press.

u16 PadButtons() {
  u16 b = MarsroverPadScriptButtons();
  if (MarsroverWindowFocused()) b |= MarsroverPadPhysicalButtons();
  return b;
}

void Inspect(u8* base, u32 interp, Matinee& m) {
  m.inspected = true;
  const auto keys = EventKeys(base, interp);
  if (keys.empty()) return;
  std::string list;
  for (const auto& k : keys) {
    list += std::format(" {}:{}@{:.2f}", k.group, k.name, k.time);
    if (k.name == kGameplayEvent) m.gameplay = k.time;
  }
  REXLOG_CAT_INFO(::rex::log::cpu, "[cut] matinee {:#010x} {} ({:.2f} s) events:{}", interp,
                  ObjName(base, interp), F32(base, U32(base, interp + 396) + 148), list);
}

void Skip(PPCContext& ctx, u8* base, u32 interp, Matinee& m, const char* why) {
  m.done = true;
  const float from = F32(base, interp + 372);
  const float target = m.gameplay - kBeforeEvent;
  // Keys to keep quiet during the jump.
  std::vector<std::pair<u32, float>> moved;
  for (const auto& k : EventKeys(base, interp)) {
    if (k.time <= from || k.time > target) continue;
    for (const char* name : kSuppressed) {
      if (k.name == name) {
        moved.emplace_back(k.addr, k.time);
        SetF32(base, k.addr, kNoKey);
      }
    }
  }
  rex::ppc::Call<void>(ctx, base, sub_8267DA30, interp, target, u32{0});
  for (const auto& [addr, time] : moved) SetF32(base, addr, time);
  REXLOG_CAT_INFO(::rex::log::cpu,
                  "[cut] intro skipped ({}): {:.2f} -> {:.2f} s, {} narration event(s) held back",
                  why, from, F32(base, interp + 372), moved.size());
}

}  // namespace

REX_EXTERN(__imp__sub_8267C4B8);

REX_HOOK_RAW(sub_8267C4B8) {
  const u32 interp = ctx.r3.u32;
  Matinee& m = g_matinees[interp];
  // A matinee that starts over (mission retried, level reloaded and the
  // address reused) is looked at again.
  const float now_pos = F32(base, interp + 372);
  if (m.inspected && now_pos + 0.5f < m.last_pos) m = Matinee{};
  m.last_pos = now_pos;
  // Before it plays the matinee may have no InterpData yet.
  if (!m.inspected && (U32(base, interp + 380) & kPlaying) && U32(base, interp + 396) &&
      NamesOk(base)) {
    Inspect(base, interp, m);
  }

  static const bool log = std::getenv("MARSROVER_CUT_LOG") != nullptr;
  if (log) {
    const DWORD now = GetTickCount();
    if (int32_t(now - m.next_log) >= 0) {
      m.next_log = now + 1000;
      REXLOG_CAT_INFO(::rex::log::cpu, "[cut] {:#010x} flags {:#010x} pos {:.2f}", interp,
                      U32(base, interp + 380), F32(base, interp + 372));
    }
  }

  if (m.gameplay > 0.0f && !m.done) {
    const float pos = F32(base, interp + 372);
    const u16 buttons = PadButtons();
    const u16 pressed = buttons & ~g_prev_buttons;
    g_prev_buttons = buttons;
    if (pos >= m.gameplay - kBeforeEvent - 0.4f) {
      m.done = true;  // Too close to the end of the cinematic to bother.
    } else if ((U32(base, interp + 380) & kPlaying) && pos > 0.0f) {
      if (MarsroverSkipIntro()) {
        Skip(ctx, base, interp, m, "marsrover.skip_intro");
      } else if (pressed & kButtonA) {
        Skip(ctx, base, interp, m, "A");
      }
    }
  }
  __imp__sub_8267C4B8(ctx, base);
}
