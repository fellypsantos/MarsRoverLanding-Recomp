// marsrover - UnrealScript bytecode dumps (diagnostics, MARSROVER_SCRIPT_DUMP=1).
//
// Used to find out how a phase uses the player (step 6.3: the entry phase is
// GameModeEntry, everything scaled by DeltaTime). The log lines "[script]"
// are decoded by tools/ue3_bytecode.py. Layouts (this UE3 build): UObject
// +0x28 Outer, +0x2C Name (FName index), +0x34 Class; UStruct +0x4C/+0x50 the
// Script TArray; FFrame +0x10 Node, +0x14 Object, +0x18 Code, +0x20 Previous.
// Object references inside bytecode are 8 bytes.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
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

#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>
#include <rex/types.h>

#include "marsrover_scriptdump.h"

namespace {

using rex::be_u32;
using rex::u32;
using rex::u8;


bool GuestReadable(u8* base, u32 addr, u32 size) {
  MEMORY_BASIC_INFORMATION mbi{};
  const u8* p = base + addr;
  if (addr < 0x10000 || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
  return p + size <= static_cast<const u8*>(mbi.BaseAddress) + mbi.RegionSize;
}

std::string FNameText(u8* base, u32 index) {
  constexpr u32 kGNames = 0x842F82E8;
  auto u32_at = [&](u32 a) -> u32 { return *rex::memory::GuestPtr<be_u32*>(base, a); };
  if (index >= u32_at(kGNames + 4)) return {};
  const u32 e = u32_at(u32_at(kGNames) + 4 * index);
  if (!GuestReadable(base, e, 72)) return {};
  std::string s;
  for (u32 i = 0; i < 64; ++i) {
    const char c = char(*rex::memory::GuestPtr<u8*>(base, e + 8 + i));
    if (!c) break;
    s += c;
  }
  return s;
}

std::string GuestName(u8* base, u32 obj) {
  if (!obj) return "null";
  if (!GuestReadable(base, obj, 0x40)) return "?";
  const std::string n = FNameText(base, *rex::memory::GuestPtr<be_u32*>(base, obj + 0x2C));
  return n.empty() ? "?" : n;
}


// Script bytes of a UStruct: the TArray at +0x4C.
void DumpScript(u8* base, u32 node, const std::string& label, int depth,
                std::vector<u32>& seen) {
  auto u32_at = [&](u32 a) -> u32 { return *rex::memory::GuestPtr<be_u32*>(base, a); };
  if (std::find(seen.begin(), seen.end(), node) != seen.end()) return;
  seen.push_back(node);
  const u32 data = u32_at(node + 0x4C);
  const u32 num = u32_at(node + 0x50);
  if (!num || num > 0x8000 || !GuestReadable(base, data, num)) return;
  REXLOG_CAT_INFO(::rex::log::cpu, "[script] FUNC {:#010x} {} {} bytes at {:#010x}", node, label,
                  num, data);
  for (u32 i = 0; i < num; i += 32) {
    std::string hex;
    for (u32 j = i; j < num && j < i + 32; ++j) {
      hex += std::format("{:02x}", *rex::memory::GuestPtr<u8*>(base, data + j));
    }
    REXLOG_CAT_INFO(::rex::log::cpu, "[script]   {:04x} {}", i, hex);
  }
  std::vector<u32> objs;
  for (u32 i = 0; i + 4 <= num; ++i) {
    const u8* b = rex::memory::GuestPtr<u8*>(base, data + i);
    const u32 v = (u32(b[0]) << 24) | (u32(b[1]) << 16) | (u32(b[2]) << 8) | b[3];
    if (b[0] == 0x1B || b[0] == 0x1C) {
      // handled below through v of the next offset
    }
    if (v >= 0x40000000 && v < 0x80000000 && (v & 3) == 0 && GuestReadable(base, v, 0x60) &&
        std::find(objs.begin(), objs.end(), v) == objs.end()) {
      const u32 klass = u32_at(v + 0x34);
      if (!GuestReadable(base, klass, 0x60)) continue;
      const std::string name = GuestName(base, v);
      const std::string cname = GuestName(base, klass);
      if (name.empty() || name == "?" || cname.empty() || cname == "?") continue;
      objs.push_back(v);
      std::string words;
      if (cname.size() > 8 && cname.ends_with("Property")) {
        for (u32 o = 0x3C; o < 0x80; o += 4) words += std::format(" {:x}", u32_at(v + o));
      }
      REXLOG_CAT_INFO(::rex::log::cpu, "[script]   OBJ {:#010x} {}.{} class {}{}", v,
                      GuestName(base, u32_at(v + 0x28)), name, cname, words);
      if (depth < 2 && cname == "Function") {
        DumpScript(base, v, GuestName(base, u32_at(v + 0x28)) + "." + name, depth + 1, seen);
      }
    }
  }
  for (u32 i = 0; i + 5 <= num; ++i) {
    const u8* b = rex::memory::GuestPtr<u8*>(base, data + i);
    if (b[0] != 0x1B) continue;
    const u32 idx = (u32(b[1]) << 24) | (u32(b[2]) << 16) | (u32(b[3]) << 8) | b[4];
    const std::string n = FNameText(base, idx);
    if (!n.empty()) {
      REXLOG_CAT_INFO(::rex::log::cpu, "[script]   NAME +{:04x} {:#x} {}", i, idx, n);
    }
  }
}

u32 U32(u8* base, u32 a) { return *rex::memory::GuestPtr<be_u32*>(base, a); }

// Float properties logged against the wall clock (is the script's DeltaTime real time?).
struct Watched {
  u32 klass;
  u32 offset;
  std::string label;
  char type = 'f';  // f float, i int, b byte
};
std::vector<Watched> g_watched;

// Tests only: MARSROVER_SETPROP=Class.bProp sets that bool property on the
// game mode objects of that class (e.g. GameModeDescent.bNoFailMode).
struct BoolSet {
  u32 klass;
  u32 offset;
  u32 mask;
};
std::vector<BoolSet> g_bool_sets;

// The objects of class `klass` linked from `object` (scan of its first 0x800 bytes).
std::vector<u32> GameModeObjects(u8* base, u32 object) {
  std::vector<u32> out;
  if (!GuestReadable(base, object, 0x800)) return out;
  for (u32 off = 0x3C; off < 0x800; off += 4) {
    const u32 v = U32(base, object + off);
    if (v < 0x40000000 || v >= 0x80000000 || (v & 3) || !GuestReadable(base, v, 0x40)) continue;
    const u32 k = U32(base, v + 0x34);
    if (!GuestReadable(base, k, 0x60)) continue;
    const std::string cname = GuestName(base, k);
    if (cname.rfind("GameMode", 0) == 0 && std::find(out.begin(), out.end(), v) == out.end()) {
      out.push_back(v);
    }
  }
  return out;
}

// Every UFunction whose Outer is `klass`: the class's Children list is found
// as the field pointing at an object owned by the class, then followed through
// the UField::Next offset that also points at objects owned by the class.
void DumpClass(u8* base, u32 klass, std::vector<u32>& seen) {
  const std::string cname = GuestName(base, klass);
  REXLOG_CAT_INFO(::rex::log::cpu, "[script] CLASS {:#010x} {}", klass, cname);
  auto owned = [&](u32 v) {
    return v >= 0x40000000 && v < 0x80000000 && !(v & 3) && GuestReadable(base, v, 0x60) &&
           U32(base, v + 0x28) == klass;
  };
  std::vector<u32> members;
  for (u32 off = 0x38; off < 0x100 && members.empty(); off += 4) {
    const u32 first = U32(base, klass + off);
    if (!owned(first)) continue;
    for (u32 next_off = 0x30; next_off < 0x48; next_off += 4) {
      std::vector<u32> chain{first};
      for (u32 cur = first; chain.size() < 400;) {
        const u32 n = U32(base, cur + next_off);
        if (!owned(n) || std::find(chain.begin(), chain.end(), n) != chain.end()) break;
        chain.push_back(n);
        cur = n;
      }
      if (chain.size() > members.size()) members = chain;
    }
    if (members.size() < 3) members.clear();
  }
  std::string list;
  for (u32 m : members) {
    list += " " + GuestName(base, m);
  }
  REXLOG_CAT_INFO(::rex::log::cpu, "[script] CLASS {} members ({}):{}", cname, members.size(), list);
  static const std::string setprop = [] {
    const char* v = std::getenv("MARSROVER_SETPROP");
    return std::string(v ? v : "");
  }();
  for (u32 m : members) {
    const std::string n = GuestName(base, m);
    if (!setprop.empty() && setprop == cname + "." + n &&
        GuestName(base, U32(base, m + 0x34)) == "BoolProperty") {
      g_bool_sets.push_back({klass, U32(base, m + 0x54), U32(base, m + 0x74)});
      REXLOG_CAT_INFO(::rex::log::cpu, "[script] setprop {}: offset {:#x} mask {:#x}", setprop,
                      U32(base, m + 0x54), U32(base, m + 0x74));
    }
    const std::string pc = GuestName(base, U32(base, m + 0x34));
    if (pc == "FloatProperty" &&
        (n == "TimeRemaining" || n == "TimeInLevel" || n == "PyroStartTimer" ||
         n == "PyroSectionalTimer")) {
      g_watched.push_back({klass, U32(base, m + 0x54), cname + "." + n, 'f'});
    }
    if ((pc == "IntProperty" && (n == "CurrentRoundNumber" || n == "NumberOfFails")) ||
        (pc == "ByteProperty" && (n == "DescentState" || n == "InteractiveState"))) {
      g_watched.push_back({klass, U32(base, m + 0x54), cname + "." + n, pc[0] == 'I' ? 'i' : 'b'});
    }
  }
  for (u32 m : members) {
    if (GuestName(base, U32(base, m + 0x34)) == "Function") {
      DumpScript(base, m, cname + "." + GuestName(base, m), 1, seen);
    }
  }
}

}  // namespace

bool MarsroverScriptDumpEnabled() {
  static const bool on = std::getenv("MARSROVER_SCRIPT_DUMP") != nullptr;
  return on;
}

void MarsroverDumpScriptFrames(u8* base, u32 frame) {
  std::vector<u32> seen;
  for (int depth = 0; frame && depth < 3; ++depth) {
    const u32 node = U32(base, frame + 0x10);
    const u32 object = U32(base, frame + 0x14);
    const u32 code = U32(base, frame + 0x18);
    REXLOG_CAT_INFO(::rex::log::cpu, "[script] frame {}: node {:#010x} object {:#010x} {} code {:#010x}",
                    depth, node, object, GuestName(base, object), code);
    DumpScript(base, node, GuestName(base, U32(base, node + 0x28)) + "." + GuestName(base, node), 0,
               seen);
    frame = U32(base, frame + 0x20);
  }
}

void MarsroverWatchGameMode(u8* base, u32 frame) {
  static std::mutex mutex;
  static std::vector<u32> classes_seen;
  static std::vector<u32> funcs_seen;
  std::lock_guard lock(mutex);
  for (int depth = 0; frame && depth < 4; ++depth) {
    if (!GuestReadable(base, frame, 0x24)) return;
    const u32 object = U32(base, frame + 0x14);
    if (GuestReadable(base, object, 0x40) && GuestName(base, U32(base, object + 0x34)) == "RovGameInfo") {
      static const auto t0 = std::chrono::steady_clock::now();
      static double last_log = -1;
      const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      // The scans are slow (VirtualQuery per pointer): at most every 3 s, so a
      // 240 FPS run stays at 240.
      static std::vector<u32> modes;
      static double last_scan = -10;
      const bool scan = now - last_scan >= 3.0;
      if (scan) {
        last_scan = now;
        modes = GameModeObjects(base, object);
      }
      for (u32 mode : modes) {
        static bool entry_logged = false;
        if (!entry_logged && GuestName(base, U32(base, mode + 0x34)) == "GameModeEntry") {
          entry_logged = true;
          auto f = [&](u32 o) { return float(*rex::memory::GuestPtr<rex::be_f32*>(base, mode + o)); };
          REXLOG_CAT_INFO(::rex::log::cpu,
                          "[script] entry tunables: MetersToDegreesPod {:.3f} MaxMovement {:.3f} MetersToDriftPod "
                          "{:.3f} Nudge {:.3f}->{:.3f} PerfectZone {:.3f} ScoreZone {:.3f} AlignmentInterpSpeed "
                          "{:.3f} RotationInterpSpeed {:.3f}",
                          f(0x160), f(0x168), f(0x16C), f(0x190), f(0x194), f(0x1A0), f(0x1A4), f(0x1C0),
                          f(0x1C4));
        }
        static bool tunables_logged = false;
        if (!tunables_logged && GuestName(base, U32(base, mode + 0x34)) == "GameModeDescent") {
          tunables_logged = true;
          auto f = [&](u32 o) { return float(*rex::memory::GuestPtr<rex::be_f32*>(base, mode + o)); };
          for (u32 i = 0; i < 3; ++i) {
            const u32 t = 0x10C + i * 0x1C;
            REXLOG_CAT_INFO(::rex::log::cpu,
                            "[script] TargetsInfo[{}]: StartTime {:.2f} {:.2f} {:.2f} {:.2f} RandomTimeDelay {:.2f} "
                            "PyroLength {:.2f} PerfectLength {:.2f}",
                            i, f(t), f(t + 4), f(t + 8), f(t + 12), f(t + 0x10), f(t + 0x14), f(t + 0x18));
          }
          REXLOG_CAT_INFO(::rex::log::cpu, "[script] NumFailsForEasyMode {} flags+0x70 {:#x}",
                          static_cast<int32_t>(U32(base, mode + 0x164)), U32(base, mode + 0x70));
        }
        for (const auto& b : g_bool_sets) {
          if (U32(base, mode + 0x34) == b.klass) {
            auto& w = *rex::memory::GuestPtr<be_u32*>(base, mode + b.offset);
            w = u32(w) | b.mask;
          }
        }
      }
      if (now - last_log >= 0.5) {
        last_log = now;
        std::string vals;
        for (u32 mode : modes) {
          for (const auto& w : g_watched) {
            if (U32(base, mode + 0x34) == w.klass) {
              if (w.type == 'f')
                vals += std::format(" {}={:.3f}", w.label,
                                    float(*rex::memory::GuestPtr<rex::be_f32*>(base, mode + w.offset)));
              else if (w.type == 'i')
                vals += std::format(" {}={}", w.label, static_cast<int32_t>(U32(base, mode + w.offset)));
              else
                vals += std::format(" {}={}", w.label, *rex::memory::GuestPtr<u8*>(base, mode + w.offset));
            }
          }
        }
        if (!vals.empty()) {
          REXLOG_CAT_INFO(::rex::log::cpu, "[script] watch t={:.3f}{}", now, vals);
        }
      }
      for (u32 mode : scan ? modes : std::vector<u32>{}) {
        // The HUD movies the mode drives (HudPhase2 and the like) and their parents.
        for (u32 off = 0x3C; off < 0x600; off += 4) {
          const u32 v = U32(base, mode + off);
          if (v < 0x40000000 || v >= 0x80000000 || (v & 3) || !GuestReadable(base, v, 0x40)) continue;
          u32 k = U32(base, v + 0x34);
          for (int up = 0; up < 4 && GuestReadable(base, k, 0x80); ++up) {
            const std::string kn = GuestName(base, k);
            if (kn.find("Hud") == std::string::npos && kn.find("HUD") == std::string::npos &&
                kn.find("GFx") == std::string::npos) break;
            // Objects the HUD holds directly (static arrays like PyrosContainer[4]),
            // checked every time: they appear once the phase builds its widgets.
            for (u32 o = 0x3C; o < 0x400; o += 4) {
              const u32 e = U32(base, v + o);
              if (e < 0x40000000 || e >= 0x80000000 || (e & 3) || !GuestReadable(base, e, 0x40)) continue;
              const u32 ek = U32(base, e + 0x34);
              if (!GuestReadable(base, ek, 0x80) || GuestName(base, U32(base, ek + 0x34)) != "Class") continue;
              const std::string ekn = GuestName(base, ek);
              if (ekn.rfind("Rov_", 0) != 0 && ekn.find("Pyro") == std::string::npos) continue;
              if (std::find(classes_seen.begin(), classes_seen.end(), ek) != classes_seen.end()) continue;
              classes_seen.push_back(ek);
              REXLOG_CAT_INFO(::rex::log::cpu, "[script] held object {:#010x} at hud+{:#x}, class {}", e, o, ekn);
              DumpClass(base, ek, funcs_seen);
            }
            if (std::find(classes_seen.begin(), classes_seen.end(), k) == classes_seen.end()) {
              classes_seen.push_back(k);
              REXLOG_CAT_INFO(::rex::log::cpu, "[script] hud object {:#010x} at mode+{:#x}, class {}",
                              v, off, kn);
              // UGFxMoviePlayer +60 = FGFxMovie, +52 of that = the Scaleform view.
              const u32 movie = U32(base, v + 60);
              if (GuestReadable(base, movie, 0x80)) {
                const u32 view = U32(base, movie + 52);
                if (GuestReadable(base, view, 0x40)) {
                  const u32 vt = U32(base, view);
                  std::string slots;
                  for (u32 i = 0; i < 64 && GuestReadable(base, vt + 4 * i, 4); ++i)
                    slots += std::format(" {}:{:08x}", 4 * i, U32(base, vt + 4 * i));
                  REXLOG_CAT_INFO(::rex::log::cpu, "[script] gfx movie {:#010x} view {:#010x} vtable {:#010x}:{}",
                                  movie, view, vt, slots);
                }
              }
              DumpClass(base, k, funcs_seen);
              // Its TArrays of objects (PyrosContainer and the like): the element classes.
              for (u32 o = 0x3C; o < 0x400; o += 4) {
                const u32 data = U32(base, v + o);
                const u32 num = U32(base, v + o + 4);
                if (num == 0 || num > 16 || data < 0x40000000 || data >= 0x80000000 ||
                    !GuestReadable(base, data, 4 * num)) continue;
                const u32 e = U32(base, data);
                if (e < 0x40000000 || e >= 0x80000000 || (e & 3) || !GuestReadable(base, e, 0x40)) continue;
                const u32 ek = U32(base, e + 0x34);
                if (!GuestReadable(base, ek, 0x80) || GuestName(base, U32(base, ek + 0x34)) != "Class" ||
                    std::find(classes_seen.begin(), classes_seen.end(), ek) != classes_seen.end()) continue;
                classes_seen.push_back(ek);
                REXLOG_CAT_INFO(::rex::log::cpu, "[script] array element {:#010x} at hud+{:#x}[{}], class {}",
                                e, o, num, GuestName(base, ek));
                DumpClass(base, ek, funcs_seen);
              }
            }
            // UStruct::SuperField: the field of the class pointing at another class.
            u32 super = 0;
            for (u32 o = 0x3C; o < 0x60 && !super; o += 4) {
              const u32 c = U32(base, k + o);
              if (c != k && GuestReadable(base, c, 0x40) && U32(base, c + 0x34) == U32(base, k + 0x34)) super = c;
            }
            k = super;
          }
        }
      }
      for (u32 mode : scan ? modes : std::vector<u32>{}) {
        u32 klass = U32(base, mode + 0x34);
        if (std::find(classes_seen.begin(), classes_seen.end(), klass) != classes_seen.end()) continue;
        classes_seen.push_back(klass);
        const u32 vt = U32(base, mode);
        REXLOG_CAT_INFO(::rex::log::cpu,
                        "[script] game mode object {:#010x} class {} vtable {:#010x} (+288 {:#010x} "
                        "+292 {:#010x} +296 {:#010x} +300 {:#010x} +304 {:#010x})",
                        mode, GuestName(base, klass), vt, U32(base, vt + 288), U32(base, vt + 292),
                        U32(base, vt + 296), U32(base, vt + 300), U32(base, vt + 304));
        DumpClass(base, klass, funcs_seen);
      }
      return;
    }
    frame = U32(base, frame + 0x20);
  }
}

std::string MarsroverClassName(uint8_t* base, uint32_t object) {
  if (!GuestReadable(base, object, 0x40)) return {};
  return GuestName(base, U32(base, object + 0x34));
}
