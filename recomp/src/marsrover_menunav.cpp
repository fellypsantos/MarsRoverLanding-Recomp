// marsrover - menu navigation with the controller (step 3.8).
//
// The menus are Scaleform movies whose buttons are selected by holding a hand
// cursor over them (0.5 s pre-select, then 1.3 s). The D-pad and the buttons
// of the pad do nothing there (tested: the game receives them, log 041). The
// hover logic is native, in UFlintNuiButtonManager::UpdateButtons
// (vtable 0x822B40D0 slot 0x138 = sub_82AE63C8, from execUpdateButtons
// 0x82AD5718), with dt in f1:
//   manager +0x3C HoverPreSelectTimeInSeconds (0.5), +0x40 HoverSelectTimeInSeconds
//   (1.3), +0x64/+0x68 TArray<UFlintNuiButton*>, +0x78/+0x7C hovered cursor/button.
//   button +0x7C state (0 off, 1 idle, 2 pre-selected), +0x80/+0x84 centre and
//   +0x88/+0x8C half extents (1280x720 UI space), +0x94 pre-select progress,
//   +0x98 select progress, both in percent (selected at 100), +0x9C/+0xA0
//   FString movie name.
// The manager in use is game(0x842E4A74)+0x714. Virtual +0x130 (sub_82AE6060)
// writes the name of the top-level movie into an FString: only the buttons of
// that movie take hover. A selection calls the cursor manager's ButtonSelected
// (vtable 0x822B3F80 slot 0x134 = sub_82AE7128).
//
// Main menu (log 043): LAUNCH (640,549), HELP & OPTIONS (1060,65), ABORT
// (180,65), MISSION INFO (1087,290).
//
// What the pad does here:
//   D-pad  picks the nearest button in that direction (the first press picks
//          the button nearest the centre of the screen). The right hand is
//          raised and the cursor is put on the button's centre.
//   A      confirms at once (see the hook below; tries for at most 1 s). A D-pad cursor resting on a
//          button only pre-selects it (highlight); the selection waits for A.
//   B      back: picks and confirms the top-left button (BACK/CANCEL), except
//          on the main menu, where that button is ABORT.
// A stick, shoulder or trigger gives the cursor back to the hand. After a
// selection the hand drops, so the next screen is not hovered by accident.
// marsrover.menu_dpad (settings window) turns this off.

#include <atomic>
#include <cmath>
#include <cstdint>
#include <format>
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
#include <rex/ppc/call.h>
#include <rex/ppc/hook.h>
#include <rex/ppc/recompiled_code.h>
#include <rex/types.h>

#include "generated/default/marsrover_funcs.h"
#include "marsrover_menunav.h"
#include "marsrover_options.h"

namespace {

using rex::be_f32;
using rex::be_u16;
using rex::be_u32;
using rex::u16;
using rex::u32;
using rex::u8;

constexpr u32 kGameGlobal = 0x842E4A74;
constexpr u32 kGMalloc = 0x842D35F0;
constexpr u16 kDpadUp = 0x0001, kDpadDown = 0x0002, kDpadLeft = 0x0004, kDpadRight = 0x0008;
constexpr u16 kButtonA = 0x1000;
constexpr u16 kButtonB = 0x2000;
constexpr DWORD kConfirmWindowMs = 1000;  // How long A keeps trying.
constexpr float kProgressDone = 100.0f;    // Progress is in percent (0x8219F534).

// marsrover.menu_dpad in the settings (the old MARSROVER_MENUNAV=0 still works).
bool Enabled() { return MarsroverMenuDpad(); }

struct NavButton {
  u32 obj;
  float x, y, ex, ey;
};

// Shared between the game thread (button and cursor updates) and the skeleton
// thread (hand raise, hand input).
std::atomic<bool> g_holding{false};      // The right hand is raised for the D-pad cursor.
std::atomic<u32> g_selected{0};          // UFlintNuiButton the D-pad picked, 0 none.
std::atomic<float> g_target_x{640.0f};   // Its centre, 1280x720.
std::atomic<float> g_target_y{360.0f};
std::atomic<bool> g_selection_event{false};
DWORD g_next_check = 0;          // Game thread only.
bool g_confirm_pending = false;  // B picked BACK: confirm it like A.

u32 U32(u8* base, u32 a) { return *rex::memory::GuestPtr<be_u32*>(base, a); }
float F32(u8* base, u32 a) { return *rex::memory::GuestPtr<be_f32*>(base, a); }
u8 U8(u8* base, u32 a) { return *rex::memory::GuestPtr<u8*>(base, a); }

std::u16string GuestWide(u8* base, u32 data, u32 num) {
  std::u16string out;
  if (!data) return out;
  for (u32 i = 0; i < num && i < 256; ++i) {
    const char16_t c = char16_t(uint16_t(*rex::memory::GuestPtr<be_u16*>(base, data + 2 * i)));
    if (!c) break;
    out += c;
  }
  return out;
}

std::string Narrow(const std::u16string& w) {
  std::string out;
  for (char16_t c : w) out += (c < 128) ? char(c) : '?';
  return out;
}

// Calls the manager's GetTopLevelMovieName (sub_82AE6060) on the game thread,
// with the FString in the free stack under r1, and frees its buffer.
bool TopMovieName(PPCContext& ctx, u8* base, u32 manager, std::u16string& out) {
  const u32 saved_r1 = ctx.r1.u32;
  const u32 fstring = (saved_r1 - 0x40) & ~0xFu;
  std::memset(rex::memory::GuestPtr<u8*>(base, fstring), 0, 12);
  ctx.r1.u64 = fstring - 0x10;
  const u32 ok = rex::ppc::Call<u32>(ctx, base, sub_82AE6060, manager, fstring);
  ctx.r1.u64 = saved_r1;
  const u32 data = U32(base, fstring);
  out = GuestWide(base, data, U32(base, fstring + 4));
  if (data) {
    const u32 gmalloc = U32(base, kGMalloc);
    PPCFunc* free_fn = gmalloc ? rex::ppc::ResolveFunction(U32(base, U32(base, gmalloc) + 0xC))
                               : nullptr;
    if (free_fn) {
      const u32 r1 = ctx.r1.u32;
      ctx.r1.u64 = fstring - 0x10;
      rex::ppc::Call<void>(ctx, base, *free_fn, gmalloc, data);
      ctx.r1.u64 = r1;
    }
  }
  return (ok & 0xFF) != 0;
}

// The buttons that take hover now: state != 0 and in the top-level movie.
std::vector<NavButton> ActiveButtons(PPCContext& ctx, u8* base, u32 manager,
                                     std::string* movie_out) {
  std::vector<NavButton> list;
  std::u16string top;
  if (!TopMovieName(ctx, base, manager, top)) {
    return list;
  }
  if (movie_out) *movie_out = Narrow(top);
  const u32 data = U32(base, manager + 0x64);
  const u32 count = U32(base, manager + 0x68);
  for (u32 i = 0; i < count && i < 64; ++i) {
    const u32 b = U32(base, data + 4 * i);
    if (!b || U8(base, b + 0x7C) == 0) continue;
    if (GuestWide(base, U32(base, b + 0x9C), U32(base, b + 0xA0)) != top) continue;
    list.push_back({b, F32(base, b + 0x80), F32(base, b + 0x84), F32(base, b + 0x88),
                    F32(base, b + 0x8C)});
  }
  return list;
}

// From (x, y), the best button in direction (dx, dy): ahead of it, scored by
// the distance along the direction plus twice the sideways distance.
const NavButton* Step(const std::vector<NavButton>& list, u32 from, float x, float y, float dx,
                      float dy) {
  const NavButton* best = nullptr;
  float best_score = 1e30f;
  for (const auto& b : list) {
    if (b.obj == from) continue;
    const float vx = b.x - x, vy = b.y - y;
    const float along = vx * dx + vy * dy;
    if (along <= 1.0f) continue;
    const float side = std::fabs(vx * dy - vy * dx);
    const float score = along + 2.0f * side;
    if (score < best_score) {
      best_score = score;
      best = &b;
    }
  }
  return best;
}

u16 PadButtons() {
  u16 b = MarsroverPadScriptButtons();
  const u16 physical = MarsroverPadPhysicalButtons();
  if (physical && MarsroverWindowFocused()) b |= physical;
  return b;
}

void Select(const NavButton& b, const std::string& movie) {
  g_target_x = b.x;
  g_target_y = b.y;
  g_selected = b.obj;
  if (!g_holding.exchange(true)) {
    REXLOG_CAT_INFO(::rex::log::cpu, "[menu] D-pad cursor on (hand raised)");
  }
  REXLOG_CAT_INFO(::rex::log::cpu, "[menu] D-pad: button {:#010x} at ({:.0f}, {:.0f}) in '{}'",
                  b.obj, b.x, b.y, movie);
}

void Release(const char* why) {
  g_selected = 0;
  if (g_holding.exchange(false)) {
    REXLOG_CAT_INFO(::rex::log::cpu, "[menu] D-pad cursor off ({})", why);
  }
}

}  // namespace

bool MenuNavHoldsRightHand() { return g_holding.load(); }

void MenuNavOnHandInput() {
  if (g_holding.load()) Release("hand input");
}

void MenuNavPlaceCursor(u8* base, u32 cursor_manager) {
  if (!g_holding.load() || !g_selected.load()) return;
  // +0xEC + 4c: active hand of cursor c (-1 none); +0x11C + 8c: its position.
  for (u32 c = 0; c < 2; ++c) {
    if (int32_t(U32(base, cursor_manager + 0xEC + 4 * c)) < 0) continue;
    *rex::memory::GuestPtr<be_f32*>(base, cursor_manager + 0x11C + 8 * c) = g_target_x.load();
    *rex::memory::GuestPtr<be_f32*>(base, cursor_manager + 0x120 + 8 * c) = g_target_y.load();
  }
}

// UFlintNuiCursorManager::ButtonSelected(cursor): a button was selected.
REX_EXTERN(__imp__sub_82AE7128);

REX_HOOK_RAW(sub_82AE7128) {
  g_selection_event = true;
  __imp__sub_82AE7128(ctx, base);
}

REX_EXTERN(__imp__sub_82AE63C8);

REX_HOOK_RAW(sub_82AE63C8) {
  const u32 self = ctx.r3.u32;
  if (!Enabled() || U32(base, U32(base, kGameGlobal) + 0x714) != self) {
    __imp__sub_82AE63C8(ctx, base);
    return;
  }

  const u16 buttons = PadButtons();
  static u16 last = 0;
  const u16 pressed = buttons & ~last;
  last = buttons;

  // D-pad: pick a button.
  const u16 dpad = pressed & (kDpadUp | kDpadDown | kDpadLeft | kDpadRight);
  if (dpad) {
    std::string movie;
    const auto list = ActiveButtons(ctx, base, self, &movie);
    const u32 current = g_holding.load() ? g_selected.load() : 0;
    const NavButton* cur = nullptr;
    for (const auto& b : list) {
      if (b.obj == current) cur = &b;
    }
    const NavButton* next = nullptr;
    if (!cur) {
      // First press: the button nearest the centre of the screen.
      float best = 1e30f;
      for (const auto& b : list) {
        const float d = (b.x - 640.0f) * (b.x - 640.0f) + (b.y - 360.0f) * (b.y - 360.0f);
        if (d < best) {
          best = d;
          next = &b;
        }
      }
    } else {
      const float dx = (dpad & kDpadRight) ? 1.0f : (dpad & kDpadLeft) ? -1.0f : 0.0f;
      const float dy = (dpad & kDpadDown) ? 1.0f : (dpad & kDpadUp) ? -1.0f : 0.0f;
      next = Step(list, cur->obj, cur->x, cur->y, dx, dy);
      if (!next) next = cur;
    }
    if (next) {
      Select(*next, movie);
    } else {
      REXLOG_CAT_INFO(::rex::log::cpu, "[menu] D-pad: no button takes hover now");
    }
  }

  // B: back. The BACK/CANCEL buttons sit in the top-left corner (ini:
  // FNBT_OCAP_Small_TopL at (195, 157); BACK at about (110, 80) in Help &
  // Options). On the main menu that corner is ABORT, so B does nothing there.
  if (pressed & kButtonB) {
    std::string movie;
    const auto list = ActiveButtons(ctx, base, self, &movie);
    const NavButton* back = nullptr;
    for (const auto& b : list) {
      if (b.x < 400.0f && b.y < 250.0f && (!back || b.x + b.y < back->x + back->y)) back = &b;
    }
    if (back && movie.find("MainMenu") == std::string::npos) {
      Select(*back, movie);
      g_confirm_pending = true;
      REXLOG_CAT_INFO(::rex::log::cpu, "[menu] B: back");
    } else {
      REXLOG_CAT_INFO(::rex::log::cpu, "[menu] B: no back button on '{}'", movie);
    }
  }

  // A: confirm. The target is the D-pad button, or else the button the hand
  // cursor is on when A is pressed. Only that button is pushed: on each frame
  // it is under the cursor (its pre-select progress grows), its progress is
  // set just short of the end, so the game selects it on the next frame. A
  // cursor still gliding towards it never selects another button on the way.
  static u32 confirm_target = 0;
  static DWORD confirm_until = 0;
  const DWORD now = GetTickCount();
  if ((pressed & kButtonA) || g_confirm_pending) {
    g_confirm_pending = false;
    u32 target = g_holding.load() ? g_selected.load() : 0;
    if (!target) {
      // The hovered button: the one with the most pre-select progress.
      const u32 data = U32(base, self + 0x64);
      const u32 count = U32(base, self + 0x68);
      float best = 0.0f;
      for (u32 i = 0; i < count && i < 64; ++i) {
        const u32 b = U32(base, data + 4 * i);
        if (b && F32(base, b + 0x94) > best) {
          best = F32(base, b + 0x94);
          target = b;
        }
      }
    }
    if (target) {
      confirm_target = target;
      confirm_until = now + kConfirmWindowMs;
      g_selection_event = false;
      REXLOG_CAT_INFO(::rex::log::cpu, "[menu] A: confirming button {:#010x}", target);
    } else {
      REXLOG_CAT_INFO(::rex::log::cpu, "[menu] A: no button under the cursor");
    }
  }
  const bool confirming = confirm_target && int32_t(confirm_until - now) > 0;
  if (!confirming) {
    confirm_target = 0;
  }

  __imp__sub_82AE63C8(ctx, base);

  if (confirming && F32(base, confirm_target + 0x94) > 0.0f) {
    if (F32(base, confirm_target + 0x94) < kProgressDone) {
      *rex::memory::GuestPtr<be_f32*>(base, confirm_target + 0x94) = kProgressDone;
    }
    *rex::memory::GuestPtr<be_f32*>(base, confirm_target + 0x98) = kProgressDone - 0.1f;
  }

  // A D-pad cursor resting on a button only pre-selects it (the highlight);
  // the selection itself waits for A.
  if (g_holding.load()) {
    const u32 data = U32(base, self + 0x64);
    const u32 count = U32(base, self + 0x68);
    for (u32 i = 0; i < count && i < 64; ++i) {
      const u32 b = U32(base, data + 4 * i);
      if (b && b != confirm_target && F32(base, b + 0x98) > 0.0f) {
        *rex::memory::GuestPtr<be_f32*>(base, b + 0x98) = 0.0f;
      }
    }
  }

  if (g_selection_event.exchange(false)) {
    confirm_target = 0;
    Release("button selected");
  } else if (g_holding.load() && g_selected.load() && int32_t(now - g_next_check) >= 0) {
    // The picked button left the screen (another movie took over): drop it.
    g_next_check = now + 250;
    const u32 sel = g_selected.load();
    bool alive = false;
    if (U8(base, sel + 0x7C) != 0) {
      const auto list = ActiveButtons(ctx, base, self, nullptr);
      for (const auto& b : list) alive = alive || b.obj == sel;
    }
    if (!alive) Release("screen changed");
  }
}
