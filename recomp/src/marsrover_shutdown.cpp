// marsrover - clean shutdown when the window closes.
//
// Before (logs 034-061): closing the window logged "Guest thread ... entry
// 823B9E28 still running after 2000 ms", then the GPU error "indirect buffer
// failed to execute a packet", and the process took ~2.4 s to exit.
//
// What happens (runtime source: tools/rexglue-src, v0.13.1). TitleApp::OnStop
// unloads the title: TerminateTitle runs the title terminate notifications,
// asks every guest thread to stop (a thread stops at its next kernel call:
// KernelThread::CheckStop) and waits terminate_timeout_ms (2 s); then
// DetachSystems shuts the GPU down. Two things went wrong:
//
// 1. The rendering thread (UE3 FRenderingThread, runnable vtable 0x821DC408,
//    RenderingThreadMain sub_8249C6F0) was inside a D3D GPU wait: sub_82B58C08
//    waiting for ring buffer space polls sub_82B461A0, a pure spin (db16cyc)
//    that makes no kernel call, so it could not be stopped. That spin only
//    gives up when the device's "GPU hung" bits (byte +11069, 0x02) are set,
//    which D3D's own watchdog sub_82B654B0 does after 5 s without progress.
// 2. The GPU command processor was inside a WAIT_REG_MEM when the GPU was shut
//    down; CommandProcessor::ExecutePacketType3_WAIT_REG_MEM returns false when
//    the worker stops, which logs the error. The GPU stops advancing as soon
//    as the title starts terminating, so the wait never ends.
//
// The fix:
// - MarsroverShutdownBegin (called from MarsroverApp::OnStop, before the
//   unload) first parks the game thread (step 6.5: otherwise it keeps queuing
//   frames and the rendering thread never idles), then the rendering thread in
//   its own sleep (appSleep,
//   sub_8304E670 -> KeDelayExecutionThread), a kernel call the runtime can
//   stop, and waits until the GPU ring has drained (its read pointer stops
//   moving). The GPU is then idle when the title is torn down.
// - The D3D terminate notification hook sets the "GPU hung" bits, so a D3D
//   wait that is still running gives up at once instead of spinning (safety
//   net in case the park times out).
//
// MARSROVER_SHUTDOWN_TRACE=1 also logs which UE3 runnable threads start and
// stop, and samples the host stacks of those still running while the title
// unloads, as module+RVA. tools/map_lookup.py turns the marsrover.exe RVAs into
// sub_XXXXXXXX with the linker map (Release/marsrover.map).

#include <atomic>
#include <chrono>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>

#include "generated/default/marsrover_funcs.h"

namespace {

using rex::be_u32;
using rex::u32;
using rex::u8;

constexpr u32 kRenderingThreadVtable = 0x821DC408;  // FRenderingThread
constexpr u32 kDevicePtrPtr = 0x82000AFC;           // holds &g_pDevice (lis -32256 + 2812)
constexpr u32 kDeviceHungFlags = 11069;             // byte; 0x02 = D3D waits give up
constexpr u32 kDeviceReadPtrWriteback = 11024;      // guest pointer to the GPU read pointer
constexpr u32 kDeviceWritePtr = 11036;              // CPU write position in the ring

u32 U32(u8* base, u32 a) { return *rex::memory::GuestPtr<be_u32*>(base, a); }

bool Trace() {
  static const bool on = [] {
    char buf[8] = {};
    return GetEnvironmentVariableA("MARSROVER_SHUTDOWN_TRACE", buf, sizeof(buf)) && buf[0] == '1';
  }();
  return on;
}

std::atomic<u8*> g_base{nullptr};
std::atomic<DWORD> g_render_tid{0};
std::atomic<bool> g_quiesce{false};
std::atomic<bool> g_render_parked{false};
std::atomic<DWORD> g_game_tid{0};
std::atomic<bool> g_game_parked{false};

u32 Device(u8* base) {
  const u32 var = U32(base, kDevicePtrPtr);
  return var ? U32(base, var) : 0;
}

// --- MARSROVER_SHUTDOWN_TRACE --------------------------------------------------

struct Running {
  DWORD tid;
  u32 vtable;
};

std::mutex g_mutex;
std::vector<Running> g_running;

std::string Where(DWORD64 pc) {
  HMODULE mod = nullptr;
  if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCSTR>(pc), &mod)) {
    return std::format("{:#x}", pc);
  }
  char path[MAX_PATH] = {};
  GetModuleFileNameA(mod, path, MAX_PATH);
  const char* name = strrchr(path, '\\');
  name = name ? name + 1 : path;
  return std::format("{}+{:#x}", name, pc - reinterpret_cast<DWORD64>(mod));
}

void SampleThread(DWORD tid, u32 vtable, int round) {
  HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                        FALSE, tid);
  if (!h) {
    return;
  }
  if (SuspendThread(h) == DWORD(-1)) {
    CloseHandle(h);
    return;
  }
  CONTEXT c{};
  c.ContextFlags = CONTEXT_FULL;
  std::string frames;
  if (GetThreadContext(h, &c)) {
    for (int i = 0; i < 24 && c.Rip; ++i) {
      frames += " " + Where(c.Rip);
      DWORD64 image = 0;
      PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &image, nullptr);
      if (!fn) {
        c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
        c.Rsp += 8;
        continue;
      }
      void* handler_data = nullptr;
      DWORD64 frame = 0;
      RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c.Rip, fn, &c, &handler_data, &frame, nullptr);
    }
  }
  ResumeThread(h);
  CloseHandle(h);
  REXLOG_CAT_INFO(::rex::log::cpu, "[shutdown] sample {} host {:#06x} vtable {:#010x}:{}", round,
                  tid, vtable, frames);
}

void StartStackSampler() {
  std::thread([] {
    const int delays[] = {300, 700, 700};
    for (int round = 0; round < 3; ++round) {
      Sleep(delays[round]);
      std::vector<Running> running;
      {
        std::lock_guard lock(g_mutex);
        running = g_running;
      }
      for (const auto& r : running) {
        SampleThread(r.tid, r.vtable, round);
      }
    }
  }).detach();
}

// --- MARSROVER_HANG_TRACE ------------------------------------------------------
// Pings the game window every 500 ms; when it does not answer for 2 s, samples
// the stacks of every thread of the process (twice, 1 s apart).

HWND FindOwnWindow() {
  struct Find {
    DWORD pid;
    HWND hwnd;
  } f{GetCurrentProcessId(), nullptr};
  EnumWindows(
      [](HWND h, LPARAM p) -> BOOL {
        auto* f = reinterpret_cast<Find*>(p);
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == f->pid && IsWindowVisible(h) && !GetWindow(h, GW_OWNER)) {
          f->hwnd = h;
          return FALSE;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&f));
  return f.hwnd;
}

void SampleAllThreads(int round) {
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snap == INVALID_HANDLE_VALUE) return;
  THREADENTRY32 te{};
  te.dwSize = sizeof(te);
  const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
  for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
    if (te.th32OwnerProcessID == pid && te.th32ThreadID != self) {
      SampleThread(te.th32ThreadID, 0, round);
    }
  }
  CloseHandle(snap);
}

void StartHangTrace() {
  std::thread([] {
    HWND hwnd = nullptr;
    int hung_ms = 0, rounds = 0;
    for (;;) {
      Sleep(500);
      if (!hwnd || !IsWindow(hwnd)) {
        hwnd = FindOwnWindow();
        continue;
      }
      DWORD_PTR result = 0;
      if (SendMessageTimeoutA(hwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 500, &result)) {
        hung_ms = 0;
        rounds = 0;
        continue;
      }
      hung_ms += 1000;
      if (hung_ms >= 2000 && rounds < 2) {
        REXLOG_CAT_WARN(::rex::log::cpu, "[hang] window {:#x} not answering for {} ms, round {}",
                        reinterpret_cast<uintptr_t>(hwnd), hung_ms, rounds);
        SampleAllThreads(100 + rounds);
        ++rounds;
      }
    }
  }).detach();
}

// --- Quiesce -------------------------------------------------------------------

// Parks the rendering thread and waits for the GPU ring to drain. UI thread.
void Quiesce() {
  u8* base = g_base.load();
  if (!base || !g_render_tid.load()) {
    REXLOG_CAT_INFO(::rex::log::cpu, "[shutdown] no rendering thread yet, nothing to drain");
    return;
  }
  using clock = std::chrono::steady_clock;
  const auto t0 = clock::now();
  const auto ms = [&] {
    return std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - t0).count();
  };
  g_quiesce = true;
  while (!g_render_parked && ms() < 300) {
    Sleep(1);
  }
  const bool parked = g_render_parked;
  const long long parked_ms = ms();
  const bool game_parked = g_game_parked;
  if (!parked && Trace()) {
    SampleThread(g_render_tid.load(), kRenderingThreadVtable, 50);
    SampleAllThreads(60);
  }

  // Drained = the GPU read pointer has not moved for 50 ms (it reaches the last
  // kicked command; anything the parked thread wrote but did not kick stays).
  const u32 device = Device(base);
  const u32 rptr_addr = device ? U32(base, device + kDeviceReadPtrWriteback) : 0;
  bool drained = false;
  u32 rptr = 0;
  if (rptr_addr) {
    rptr = U32(base, rptr_addr);
    auto still_since = clock::now();
    while (ms() < 600) {
      Sleep(5);
      const u32 now = U32(base, rptr_addr);
      if (now != rptr) {
        rptr = now;
        still_since = clock::now();
      } else if (clock::now() - still_since >= std::chrono::milliseconds(50)) {
        drained = true;
        break;
      }
    }
  }
  REXLOG_CAT_INFO(::rex::log::cpu,
                  "[shutdown] game thread {}; rendering thread {} after {} ms; GPU ring {} "
                  "after {} ms (read {:#x}, write {:#x})",
                  game_parked ? "parked" : "NOT parked", parked ? "parked" : "NOT parked",
                  parked_ms, drained ? "drained" : "NOT drained",
                  ms(), rptr, device ? U32(base, device + kDeviceWritePtr) : 0);
}

}  // namespace

// Called once at start-up: MARSROVER_HANG_TRACE=1 starts the hang watchdog.
void MarsroverHangTraceStart() {
  char buf[4] = {};
  if (GetEnvironmentVariableA("MARSROVER_HANG_TRACE", buf, sizeof(buf)) && buf[0] == '1') {
    REXLOG_CAT_INFO(::rex::log::cpu, "[hang] watchdog on");
    StartHangTrace();
  }
}

// Called on the UI thread when the window closes, before the title is unloaded.
void MarsroverShutdownBegin() {
  REXLOG_CAT_INFO(::rex::log::cpu, "[shutdown] window closed, unloading the title");
  Quiesce();
  if (Trace()) {
    StartStackSampler();
  }
}

// appSleep(ms, alertable) -> sub_8305FD18 -> KeDelayExecutionThread. The
// rendering thread sleeps here between commands. Once the window closes it
// stays here: every KeDelayExecutionThread is a point where the runtime can
// stop the thread, and nothing new reaches the GPU in the meantime.
REX_EXTERN(__imp__sub_8304E670);

// Parks the calling thread for good: appSleep(10 ms) in a loop. Every
// KeDelayExecutionThread is a point where the runtime can stop the thread.
[[noreturn]] static void ParkForever(PPCContext& ctx, u8* base) {
  for (;;) {
    ctx.r3.u64 = 10;  // ms
    ctx.r4.u64 = 0;   // not alertable
    __imp__sub_8304E670(ctx, base);
  }
}

// The game thread (UE3 main loop) keeps queuing frames, so the rendering
// thread never runs out of work and never reaches appSleep. Until step 6.4 the
// SDL3 pad driver stopped the game as a side effect (its XamInputGetState
// waited for the busy UI thread); since hid.drivers = xinput (log 093 on) the
// park timed out, the GPU was still busy at the unload and the GPU error came
// back (log 097). The game thread now parks itself once the window closes, at
// its per-frame skeleton fetch or in appSleep, whichever comes first.
[[noreturn]] static void ParkGameThread(PPCContext& ctx, u8* base) {
  if (!g_game_parked.exchange(true)) {
    REXLOG_CAT_INFO(::rex::log::cpu, "[shutdown] game thread parked");
  }
  ParkForever(ctx, base);
}

REX_HOOK_RAW(sub_8304E670) {
  if (g_quiesce.load(std::memory_order_relaxed) && g_game_tid.load() == GetCurrentThreadId()) {
    ParkGameThread(ctx, base);
  }
  if (g_quiesce.load(std::memory_order_relaxed) && GetCurrentThreadId() == g_render_tid.load()) {
    if (!g_render_parked.exchange(true)) {
      REXLOG_CAT_INFO(::rex::log::cpu, "[shutdown] rendering thread parked in appSleep");
    }
    ParkForever(ctx, base);
  }
  __imp__sub_8304E670(ctx, base);
}

// Called by the game thread once per frame (sub_82B74498 hook in
// marsrover_skeleton.cpp), before the frame fetch: remembers the thread and
// parks it once the window has closed.
void MarsroverGameThreadTick(PPCContext& ctx, u8* base) {
  g_game_tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
  if (g_quiesce.load(std::memory_order_relaxed)) {
    ParkGameThread(ctx, base);
  }
}

// D3D's title terminate notification (calls VdShutdownEngines). Sets the
// "GPU hung" bits afterwards, so any D3D wait still spinning (sub_82B461A0)
// gives up at once and the thread reaches a kernel call where it can stop.
REX_EXTERN(__imp__sub_82B63FE0);

REX_HOOK_RAW(sub_82B63FE0) {
  const u32 device = Device(base);
  __imp__sub_82B63FE0(ctx, base);
  if (device) {
    u8* flags = base + device + kDeviceHungFlags;
    const u8 before = *flags;
    *flags = before | 0x03;
    REXLOG_CAT_INFO(::rex::log::cpu,
                    "[shutdown] D3D terminate: device {:#010x} hung flags {:#04x} -> {:#04x} "
                    "(D3D waits give up)",
                    device, before, *flags);
  }
}

// UE3 FRunnableThreadXenon::Run (sub_823B9E28 branches here): Init, Run, Exit
// of the runnable at this+8. Records the rendering thread's host id.
REX_EXTERN(__imp__sub_823B9E30);

REX_HOOK_RAW(sub_823B9E30) {
  g_base = base;
  const u32 self = ctx.r3.u32;
  const u32 runnable = self ? U32(base, self + 8) : 0;
  const u32 vtable = runnable ? U32(base, runnable) : 0;
  const DWORD tid = GetCurrentThreadId();
  if (vtable == kRenderingThreadVtable) {
    g_render_tid = tid;
  }
  if (Trace()) {
    REXLOG_CAT_INFO(::rex::log::cpu,
                    "[thread] start host {:#06x}: FRunnableThread {:#010x} runnable {:#010x} "
                    "vtable {:#010x} Run {:#010x}",
                    tid, self, runnable, vtable, vtable ? U32(base, vtable + 4) : 0);
    std::lock_guard lock(g_mutex);
    g_running.push_back({tid, vtable});
  }
  __imp__sub_823B9E30(ctx, base);
  if (Trace()) {
    {
      std::lock_guard lock(g_mutex);
      std::erase_if(g_running, [tid](const Running& r) { return r.tid == tid; });
    }
    REXLOG_CAT_INFO(::rex::log::cpu, "[thread] exit host {:#06x}: runnable {:#010x}", tid,
                    runnable);
  }
}
