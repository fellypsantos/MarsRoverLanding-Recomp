// marsrover - real depth image for the HUD "User" frame (step 5.2)
//
// The game's NUI runtime (object nui = 0x84304E70) reads its image streams in
// sub_82B74C98(nui, idx), once per tick for idx 0..10 (sub_82B75408):
//   handle   = nui + 0xACF4 + idx*24 -> sub_82CD3080(handle, 10 ms, &frame)
//   hr       -> nui + 0xACF0 + idx*24 (also the return value)
//   frame +0 (8 bytes, timestamp) -> nui + 0xACE0 + idx*24, +8 -> nui + 0xACE8 + idx*24
//   ring     = nui + 0xADF8 + idx*16: three object pointers, +8 count, +12 index
//   object   = ring[index] (allocated by sub_82B740C0(nui, idx) when null);
//              its virtual +36 copies the frame's texture (frame +20) to obj+16
// Image objects by idx (jump table 0x82000C50): 0/4 = 640x480 u16 (0x96010
// bytes), 1,2/5,6 = 320x240 u16 (0x25810), 3/7 = 80x60 u16, 8-10 = colour
// 640x480x4. Pixels are linear and big endian at obj+16.
//
// The console streams idx 1 (depth 320x240), 3 (80x60) and 8 (colour): their
// states (nui + 0x38 + 4*idx) are 1; idx 0 is 4 (an empty object each tick).
// Ring 1 becomes sample+4 (sub_82B745A8) and game frame +0x00 (sub_82B75558),
// which the HUD "User" box (the depth PIP of FlintGameViewportClient, 120x90 at
// 1081,569) draws, with the hand blobs (FlintHudSkeleton BlobColors) on top.
// Each pixel is depth_mm << 3 | player.
//
// The camera streams never deliver here, so the box only showed the blobs.
// With the real Kinect's depth running (marsrover_kinect.cpp), this hook
// writes each new Kinect depth image into ring 1 (every other pixel of the
// 640x480 image). The hand processor (sub_82B90720) wants sample+4 and +12
// (ring 3), and ring 3 stays empty, so the menu cursor keeps the skeleton
// path of step 3.5. Checked (log 057): blobs land on the hands, so the PC and
// console images share the same orientation.
//
// Debug: UFlintCheatManager::execSetDepthView(bool) (0x82ACAD98 -> vtable
// +0x160 = sub_82ADA238) sets 0x842E5FE0; then sub_82AF01C8 copies ring 0 (or
// ring 1) into a 640x480 texture that the renderer (sub_8274A408) draws in the
// top-left corner. MARSROVER_DEPTH_VIEW=1 sets the flag and fills ring 0.
//
// Environment:
//   MARSROVER_KINECT_DEPTH=0    no depth stream (the original runs)
//   MARSROVER_DEPTH_VIEW=1      the cheat's full-size depth view (top left)

#include <atomic>
#include <cstdint>
#include <cstring>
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
#include <rex/ppc/hook.h>
#include <rex/types.h>

#include "generated/default/marsrover_funcs.h"
#include "marsrover_kinect.h"

namespace {

using rex::be_u16;
using rex::be_u32;
using rex::be_u64;
using rex::u32;
using rex::u64;
using rex::u8;

constexpr u32 kRingBase = 0xADF8;     // nui + idx*16
constexpr u32 kResultBase = 0xACF0;   // nui + idx*24
constexpr u32 kStampBase = 0xACE0;    // nui + idx*24 (8 bytes) and +8
constexpr u32 kHudEnabled = 0x842E5FE0;
constexpr u32 kHudPlayersOnly = 0x842E5FE4;
constexpr u32 kNoData = 0x83010001;   // E_NUI_FRAME_NO_DATA, what the empty streams answer

u32 U32(u8* base, u32 a) { return *rex::memory::GuestPtr<be_u32*>(base, a); }
void SetU32(u8* base, u32 a, u32 v) { *rex::memory::GuestPtr<be_u32*>(base, a) = v; }

}  // namespace

REX_EXTERN(__imp__sub_82B74C98);

namespace {

bool DepthViewForced() {
  static const bool on = [] {
    char buf[8] = {};
    return GetEnvironmentVariableA("MARSROVER_DEPTH_VIEW", buf, sizeof(buf)) && buf[0] == '1';
  }();
  return on;
}

struct RingFeed {
  uint64_t seq = 0;
  u32 delivered = 0;
};

}  // namespace

REX_HOOK_RAW(sub_82B74C98) {
  const u32 nui = ctx.r3.u32;
  const u32 idx = ctx.r4.u32;
  // Ring 1 always (the console's depth stream); ring 0 only for the cheat's debug view.
  const bool ours = idx == 1 || (idx == 0 && DepthViewForced());
  if (!ours || !kinect::DepthRunning()) {
    __imp__sub_82B74C98(ctx, base);
    return;
  }

  static std::atomic<u32> calls{0};
  if (calls.fetch_add(1) == 0) {
    std::string states;
    for (u32 i = 0; i < 11; ++i) {
      states += std::format(" {}", int32_t(U32(base, nui + 0x38 + 4 * i)));
    }
    REXLOG_CAT_INFO(::rex::log::cpu,
                    "[depth] Kinect depth -> ring 1 (320x240){} (nui {:#010x}); stream states{}; "
                    "sample flags {} {} {} {}",
                    DepthViewForced() ? " and ring 0 (640x480, debug view on)" : "", nui, states,
                    U32(base, nui + 0x48), U32(base, nui + 0x4C), U32(base, nui + 0x50),
                    U32(base, nui + 0x54));
  }
  if (idx == 0) {
    SetU32(base, kHudEnabled, 1);  // What UFlintCheatManager::execSetDepthView(true) does.
  }

  // The game thread calls this for idx 0..10 in a row, so one buffer serves both rings.
  static std::vector<uint16_t> pixels(kinect::kDepthWidth * kinect::kDepthHeight);
  static RingFeed feeds[2];
  RingFeed& feed = feeds[idx];
  if (!kinect::LatestDepth(pixels.data(), &feed.seq)) {
    SetU32(base, nui + kResultBase + idx * 24, kNoData);
    ctx.r3.u64 = kNoData;
    return;
  }

  // Next ring slot, as the original does: fill slots 0 and 1, then alternate.
  const u32 ring = nui + kRingBase + idx * 16;
  const u32 count = U32(base, ring + 8);
  u32 slot;
  if (count == 2) {
    slot = U32(base, ring + 12) + 1;
    if (slot >= 2) slot = 0;
  } else {
    slot = count;
    SetU32(base, ring + 8, count + 1 > 2 ? 2 : count + 1);
  }
  u32 obj = U32(base, ring + 4 * slot);
  if (!obj) {
    obj = rex::ppc::Call<u32>(ctx, base, sub_82B740C0, nui, idx);
    SetU32(base, ring + 4 * slot, obj);
  }
  if (!obj) {
    ctx.r3.u64 = kNoData;
    return;
  }
  be_u16* dst = rex::memory::GuestPtr<be_u16*>(base, obj + 16);
  if (idx == 0) {
    for (size_t i = 0; i < pixels.size(); ++i) {
      dst[i] = pixels[i];
    }
  } else {
    // 320x240: every other pixel of every other row (keeps the player bits intact).
    for (u32 y = 0; y < 240; ++y) {
      const uint16_t* src = pixels.data() + (2 * y) * kinect::kDepthWidth;
      for (u32 x = 0; x < 320; ++x) {
        dst[y * 320 + x] = src[2 * x];
      }
    }
  }
  ++feed.delivered;
  *rex::memory::GuestPtr<be_u64*>(base, nui + kStampBase + idx * 24) = u64(feed.delivered) * 33;
  SetU32(base, nui + kStampBase + idx * 24 + 8, feed.delivered);
  SetU32(base, ring + 12, slot);  // Publish after the pixels are in place.
  SetU32(base, nui + kResultBase + idx * 24, 0);
  ctx.r3.u64 = 0;

  if (feed.delivered == 1 || feed.delivered % 900 == 0) {
    uint32_t players = 0;
    uint32_t valid = 0;
    for (uint16_t p : pixels) {
      players += (p & 7) != 0;
      valid += (p >> 3) != 0;
    }
    REXLOG_CAT_INFO(::rex::log::cpu,
                    "[depth] ring {} frame #{} -> slot {} obj {:#010x}: {}% with depth, {}% player; "
                    "centre {} mm",
                    idx, feed.delivered, slot, obj, valid * 100 / pixels.size(),
                    players * 100 / pixels.size(), pixels[240 * 640 + 320] >> 3);
  }
}
