// marsrover - stubs of our own for imports the runtime only has a generic stub
// for (step 6.5).
//
// A generic ReXGlue stub logs "__imp__Name stub" and returns its first
// argument in r3, which an HRESULT caller can read as success with garbage
// output. Each stub here returns what the game's caller expects, picked from
// the calling code (tools/asm_around.py on recomp/generated/default):
//
// - EtxProducerRegister / EtxProducerUnregister (ETX event tracing, NUI
//   start-up at sub_82CDAxxx and exit): the result is ignored. ERROR_SUCCESS.
// - XamXlfsInitializeUploadQueue (sub_82CE99xx, log upload for Xbox LIVE):
//   the caller only checks r3 < 0. The generic stub returned a stack pointer
//   (positive, "success"); S_OK takes the same branch.
// - XamNuiIdentityGetSessionId: a 64-bit id. NUI identity stores it
//   (+0x24AD8 of its state, at init and in sub_82D18658) and sub_82CDE048
//   only syncs the identities of the 6 skeleton slots (XamUserNuiGetUserIndex,
//   another stub) while a new call returns the stored value. The generic stub
//   left whatever r3 held (a heap pointer, 0x407D4800 in log 106), so the ids
//   never matched and that sync never ran. A constant 0 made it run (log 105).
//   Returns a counter instead: every call is a new session, the sync is
//   skipped, as in every tested run.
// - XamGetActiveDashAppInfo(info): the caller zeroes the 16-byte info first and
//   ignores the result. Leaves it zeroed, returns ERROR_SUCCESS.
// - XamProfileCreateEnumerator / XamProfileEnumerate (sub_82CE0650, which lists
//   up to 256 local profiles for NUI identity, the sign-in by face, on its own
//   thread): the generic stubs answered "success" with handle 0 (log 106), so
//   each Enumerate "succeeded" with whatever XUID was on the caller's stack.
//   XamCacheReset, which the caller reaches when the list completes, never
//   showed up in any log, so the list never completed: most likely the XUID
//   read 0, which the caller skips, and the thread kept enumerating forever.
//   Answering "no profiles" (ERROR_NO_MORE_FILES) instead lets NUI identity go
//   on into code that never ran here (sub_82CEE5xx: XamCacheReset and
//   XamUserNuiGetUserIndex, stubs too; log 104). So Enumerate fails with
//   ERROR_FUNCTION_FAILED: sub_82CE0650 returns that error at once, and NUI
//   identity skips its profile cache, as before. The caller closes handle 0,
//   which the kernel refuses quietly.

#include <atomic>

#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>

namespace {

constexpr rex::u32 kErrorSuccess = 0;
constexpr rex::u32 kErrorFunctionFailed = 0x65B;

// One line per stub, the first time the game calls it.
void Once(std::atomic<bool>& seen, const char* what) {
  if (!seen.exchange(true)) {
    REXLOG_CAT_DEBUG(::rex::log::cpu, "[stub] {}", what);
  }
}

}  // namespace

REX_HOOK_RAW(__imp__EtxProducerRegister) {
  static std::atomic<bool> seen{false};
  Once(seen, "EtxProducerRegister -> ERROR_SUCCESS");
  ctx.r3.u64 = kErrorSuccess;
}

REX_HOOK_RAW(__imp__EtxProducerUnregister) {
  static std::atomic<bool> seen{false};
  Once(seen, "EtxProducerUnregister -> ERROR_SUCCESS");
  ctx.r3.u64 = kErrorSuccess;
}

REX_HOOK_RAW(__imp__XamXlfsInitializeUploadQueue) {
  static std::atomic<bool> seen{false};
  Once(seen, "XamXlfsInitializeUploadQueue -> S_OK");
  ctx.r3.u64 = 0;
}

REX_HOOK_RAW(__imp__XamNuiIdentityGetSessionId) {
  static std::atomic<bool> seen{false};
  static std::atomic<rex::u64> session{0};
  Once(seen, "XamNuiIdentityGetSessionId -> a new id on every call");
  ctx.r3.u64 = session.fetch_add(1) + 1;
}

REX_HOOK_RAW(__imp__XamGetActiveDashAppInfo) {
  static std::atomic<bool> seen{false};
  Once(seen, "XamGetActiveDashAppInfo -> ERROR_SUCCESS (info left zeroed)");
  ctx.r3.u64 = kErrorSuccess;
}

// XamProfileCreateEnumerator(device_id, HANDLE* out)
REX_HOOK_RAW(__imp__XamProfileCreateEnumerator) {
  static std::atomic<bool> seen{false};
  Once(seen, "XamProfileCreateEnumerator -> ERROR_SUCCESS, handle 0");
  const rex::u32 out = ctx.r4.u32;
  if (out) {
    *rex::memory::GuestPtr<rex::be_u32*>(base, out) = 0u;
  }
  ctx.r3.u64 = kErrorSuccess;
}

// XamProfileEnumerate(handle, flags, buffer, overlapped)
REX_HOOK_RAW(__imp__XamProfileEnumerate) {
  static std::atomic<bool> seen{false};
  Once(seen, "XamProfileEnumerate -> ERROR_FUNCTION_FAILED (NUI identity stays off)");
  ctx.r3.u64 = kErrorFunctionFailed;
}

