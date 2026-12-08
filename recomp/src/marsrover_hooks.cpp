// marsrover - ReXGlue Recompiled Project
//
// Kinect (NUI) stubs, step 3.1: the sensor and its tilt motor answer
// "connected, ready, level". No camera data is produced here; the synthetic
// skeleton comes later, injected at sub_82B74498 (see docs/kinect-re.md).
//
// Step 3.2: XamContentOpenFile/XamContentClose mount the tracker database
// packages, and XMsg calls to the XAM NUI app (0xFE) succeed, so the NUI init
// (sub_82CDB7E0) returns 0. The LZX decoder for the databases is in
// marsrover_ldi.cpp.
//
// The runtime only has generic stubs for most of these imports. A generic stub
// writes nothing and leaves r3 untouched, so the caller reads its own first
// argument back as the result. For XamXStudioRequest that means a positive
// "Kinect Studio is present" answer. The definitions below take precedence over
// the import libraries at link time.

#include <atomic>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <rex/filesystem/file_system.h>
#include <rex/kernel/heap.h>
#include <rex/kernel/object/object_block.h>
#include <rex/kernel/thread_state.h>
#include <rex/kernel/title_runtime.h>
#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>
#include <rex/types.h>

#include "generated/default/marsrover_funcs.h"
#include "marsrover_kinect.h"
#include "marsrover_options.h"

namespace {

using rex::be_i32;
using rex::be_u32;
using rex::i32;
using rex::u32;
using rex::u8;

constexpr u32 kS_OK = 0x00000000;
constexpr u32 kE_INVALIDARG = 0x80070057;
constexpr u32 kSTATUS_SUCCESS = 0x00000000;

// Logs the first n calls of a call site at Info level.
#define NUI_LOG(n, fmt, ...)                                                     \
  REXLOG_CAT_FIRST(::rex::log::cpu, ::rex::log::Level::kInfo, n, "[nui] " fmt \
                   __VA_OPT__(, ) __VA_ARGS__)

// Elevation limits checked by the game (sub_82CD0848 and sub_82CD1188).
constexpr i32 kMaxElevation = 27;

// The tilt motor is instant: the camera is already at the last angle set.
std::atomic<i32> g_elevation{0};
std::atomic<u32> g_tilt_callback{0};

// ---------------------------------------------------------------------------
// Kinect Studio (XStudio). The NUI library asks it first and only falls back
// to the real device when it fails. E_INVALIDARG is the answer sub_82CD08F0
// expects when Kinect Studio is absent.

u32 XamXStudioRequest_shim(u32 request, u32 data) {
  NUI_LOG(16, "XamXStudioRequest({:#x}, {:#010x}) -> E_INVALIDARG", request, data);
  return kE_INVALIDARG;
}

// ---------------------------------------------------------------------------
// Camera driver (PsCamDeviceRequest). Only the device state request is
// answered; every other code succeeds without data. Each new code is logged
// once with its first six words.

std::atomic<u32> g_cam_requests{0};

// Request word 0 is the code. Code 0 asks for the device state, returned in
// word 1; the camera thread (sub_82CDA5E8) polls it every 30 ms through
// sub_82CD8640 while the camera is "not connected" (states 0, 1). States 2, 3
// and 5 mark it connected (flag 0x8424B0AC), 4 also configures the streams.
// We answer 2: connected, no frames. The streams then report E_PENDING
// (0x8000000A) instead of "device not connected" (0x8007048F), and the thread
// stops polling. After it the driver gets codes 5, 0x23 and 0x24, whose words
// 4-5 register callbacks (0x82CD8978 with context 0x8424B0D8, 0x82CCE9A0,
// 0x82CD4CF8); none is called here. MARSROVER_CAM_STATE overrides the state,
// 0 brings back "not connected".
constexpr u32 kCameraConnected = 2;

u32 CameraState() {
  static const u32 state = [] {
    char buf[16] = {};
    return GetEnvironmentVariableA("MARSROVER_CAM_STATE", buf, sizeof(buf)) ? u32(std::atoi(buf))
                                                                            : kCameraConnected;
  }();
  return state;
}

std::mutex g_cam_mutex;
std::map<u32, u32> g_cam_codes;  // code -> calls

u32 PsCamDeviceRequest_shim(be_u32* request) {
  const u32 count = g_cam_requests.fetch_add(1) + 1;
  if (!request) {
    NUI_LOG(4, "PsCamDeviceRequest(null) -> STATUS_SUCCESS");
    return kSTATUS_SUCCESS;
  }
  const u32 code = request[0];
  bool first = false;
  {
    std::lock_guard lock(g_cam_mutex);
    first = g_cam_codes[code]++ == 0;
  }
  if (first) {
    REXLOG_CAT_INFO(::rex::log::cpu,
                    "[nui] PsCamDeviceRequest new code {:#x}: {:08x} {:08x} {:08x} {:08x} {:08x} "
                    "{:08x} (call #{})",
                    code, u32(request[0]), u32(request[1]), u32(request[2]), u32(request[3]),
                    u32(request[4]), u32(request[5]), count);
  }
  if ((count & 0x3FF) == 0) {
    REXLOG_CAT_INFO(::rex::log::cpu, "[nui] PsCamDeviceRequest call #{} (code {:#x})", count, code);
  }
  if (code == 0) {
    request[1] = CameraState();
  }
  return kSTATUS_SUCCESS;
}

// X_NUI_DEVICE_STATUS, 6 words. The game only reads +0x0C, in a console
// information report (sub_82DDCAF0), next to the video mode and speaker setup.
// The runtime writes 0 there ("not connected"); 1 is our "connected".
void XamNuiGetDeviceStatus_shim(be_u32* status) {
  if (!status) {
    return;
  }
  std::memset(status, 0, 6 * sizeof(be_u32));
  status[3] = 1;
  NUI_LOG(2, "XamNuiGetDeviceStatus -> connected");
}

// ---------------------------------------------------------------------------
// Tilt motor.

// (LONG* angle, DWORD* flags). Flags bit 0 means "moving" (sub_82BAE748).
// Step 5.2: with the real Kinect running, the angle is the sensor's (read by
// the Kinect thread, marsrover_kinect.cpp); otherwise the last angle set.
u32 XamNuiCameraElevationGetAngle_shim(be_i32* angle, be_u32* flags) {
  int real = 0;
  const bool sensor = kinect::GetElevation(&real);
  const i32 value = sensor ? i32(real) : g_elevation.load();
  if (angle) {
    *angle = value;
  }
  if (flags) {
    *flags = 0;
  }
  NUI_LOG(4, "XamNuiCameraElevationGetAngle -> {} degrees ({}), idle", value,
          sensor ? "real sensor" : "no sensor");
  return kS_OK;
}

u32 XamNuiCameraElevationSetAngle_shim(i32 angle) {
  if (angle > kMaxElevation) {
    angle = kMaxElevation;
  } else if (angle < -kMaxElevation) {
    angle = -kMaxElevation;
  }
  g_elevation.store(angle);
  // The real motor moves on a helper thread (rate-limited, MARSROVER_KINECT_TILT=0 ignores it).
  kinect::RequestElevation(angle);
  NUI_LOG(8, "XamNuiCameraElevationSetAngle({}) -> sent to the Kinect motor", angle);
  return kS_OK;
}

u32 XamNuiCameraElevationStopMovement_shim() {
  NUI_LOG(2, "XamNuiCameraElevationStopMovement");
  return kS_OK;
}

// Tilt status, 0x50 bytes. The caller fills +0x00 (size 0x50) and +0x04
// (magic 'XtSs'). sub_82CD2010 reads +0x24 and +0x28 (accelerometer, turned
// into an angle with atan2) and +0x2C (flags: bits 0-1 moving, bit 3 error).
// Everything after the header is zeroed: level, idle, no error.
constexpr u32 kTiltStatusSize = 0x50;

u32 XamNuiCameraTiltGetStatus_shim(u8* status) {
  if (!status) {
    return kE_INVALIDARG;
  }
  be_u32 size;
  std::memcpy(&size, status, sizeof(size));
  const u32 n = u32(size) < kTiltStatusSize ? u32(size) : kTiltStatusSize;
  if (n > 8) {
    std::memset(status + 8, 0, n - 8);
  }
  NUI_LOG(2, "XamNuiCameraTiltGetStatus(size {:#x}) -> level, idle", u32(size));
  return kS_OK;
}

u32 XamNuiCameraTiltReportStatus_shim(u32 code, u32 data) {
  NUI_LOG(8, "XamNuiCameraTiltReportStatus({:#x}, {:#010x})", code, data);
  return kS_OK;
}

// The callback (0x82CD1370) is never called: the motor never changes state on
// its own.
u32 XamNuiCameraTiltSetCallback_shim(u32 callback) {
  g_tilt_callback.store(callback);
  NUI_LOG(2, "XamNuiCameraTiltSetCallback({:#010x})", callback);
  return kS_OK;
}

u32 XamNuiCameraRememberFloor_shim(u32 a, u32 b, u32 c) {
  NUI_LOG(4, "XamNuiCameraRememberFloor({:#x}, {:#x}, {:#x})", a, b, c);
  return kS_OK;
}

// ---------------------------------------------------------------------------
// Kinect microphone array. The game resolves XamVoiceSetMicArrayIdleUsers
// (xam ordinal 0x48C) at run time and calls it through sub_8307F950, so the
// game's wrapper is replaced instead of the import.

u32 XamVoiceSetMicArrayIdleUsers_shim(u32 idle_users, u32 flags) {
  NUI_LOG(2, "XamVoiceSetMicArrayIdleUsers({:#x}, {:#x})", idle_users, flags);
  return kS_OK;
}

// ---------------------------------------------------------------------------
// Content packages, step 3.2. The NUI initialisation (sub_82CDB7E0) mounts its
// tracker databases with
//   XamContentOpenFile(255, "stexemplar", "game:\\Database.xmplr", 67, 0, 0, 0)
// and reads them through "stexemplar:\\...". The files are PIRS (STFS)
// packages. The runtime's XamContentOpenFile only knows installed content, so
// it fails and the NUI init returns 0x8301000D. Here the package file is
// mounted in place as a read only STFS device and linked as "root:".

constexpr u32 kX_ERROR_SUCCESS = 0;
constexpr u32 kX_ERROR_FILE_NOT_FOUND = 2;
constexpr u32 kX_ERROR_ALREADY_EXISTS = 183;
constexpr u32 kX_ERROR_FUNCTION_FAILED = 1627;

#define CONTENT_LOG(n, fmt, ...)                                                     \
  REXLOG_CAT_FIRST(::rex::log::cpu, ::rex::log::Level::kInfo, n, "[content] " fmt \
                   __VA_OPT__(, ) __VA_ARGS__)

std::string ToLower(std::string_view s) {
  std::string out(s);
  for (char& c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

bool StartsWithNoCase(std::string_view s, std::string_view prefix) {
  if (s.size() < prefix.size()) {
    return false;
  }
  for (size_t i = 0; i < prefix.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(s[i])) !=
        std::tolower(static_cast<unsigned char>(prefix[i]))) {
      return false;
    }
  }
  return true;
}

// Root names this file mounted, lower case, mapped to the guest mount path.
std::mutex g_content_mutex;
std::map<std::string, std::string> g_content_roots;

void LogMountsOnce(rex::filesystem::IFileSystem& fs) {
  static std::atomic_flag logged;
  if (logged.test_and_set()) {
    return;
  }
  for (const auto& m : fs.GetMounts()) {
    CONTENT_LOG(32, "mount {} -> {} (type {})", m.path, m.source.string(),
                static_cast<int>(m.type));
  }
  for (const char* link : {"game:", "update:", "d:", "cache:"}) {
    const auto target = fs.FindLink(link);
    CONTENT_LOG(8, "link {} -> {}", link, target ? *target : std::string("(none)"));
  }
}

// Turns a guest path such as "game:\\Database.xmplr" into the host file behind
// it, through the link and a host directory mount.
std::optional<std::filesystem::path> ResolveHostPath(rex::filesystem::IFileSystem& fs,
                                                     std::string_view guest) {
  const size_t colon = guest.find(':');
  if (colon == std::string_view::npos) {
    return std::nullopt;
  }
  const auto target = fs.FindLink(guest.substr(0, colon + 1));
  if (!target) {
    return std::nullopt;
  }
  std::string rest(guest.substr(colon + 1));
  while (!rest.empty() && (rest.front() == '\\' || rest.front() == '/')) {
    rest.erase(rest.begin());
  }
  std::string device = *target;
  while (!device.empty() && (device.back() == '\\' || device.back() == '/')) {
    device.pop_back();
  }
  for (const auto& m : fs.GetMounts()) {
    if (m.type != rex::filesystem::ProviderType::kHostDirectory) {
      continue;
    }
    std::string mount = m.path;
    while (!mount.empty() && (mount.back() == '\\' || mount.back() == '/')) {
      mount.pop_back();
    }
    if (!StartsWithNoCase(device, mount)) {
      continue;
    }
    std::string sub = device.substr(mount.size());
    if (!sub.empty() && sub.front() != '\\') {
      continue;  // "\\Device\\Cdrom0" must not match "\\Device\\Cdrom".
    }
    std::filesystem::path host = m.source;
    std::string relative = sub + "\\" + rest;
    size_t start = 0;
    while (start <= relative.size()) {
      size_t end = relative.find('\\', start);
      if (end == std::string::npos) {
        end = relative.size();
      }
      if (end > start) {
        host /= relative.substr(start, end - start);
      }
      start = end + 1;
    }
    std::error_code ec;
    if (std::filesystem::is_regular_file(host, ec)) {
      return host;
    }
  }
  return std::nullopt;
}

u32 XamContentOpenFile_shim(u32 user_index, const char* root_name, const char* path, u32 flags,
                            be_u32* disposition, be_u32* license_mask, u32 overlapped) {
  if (!root_name || !path) {
    return kX_ERROR_FUNCTION_FAILED;
  }
  rex::kernel::TitleRuntime* runtime = REX_RUNTIME();
  if (!runtime) {
    return kX_ERROR_FUNCTION_FAILED;
  }
  auto& fs = runtime->GetFileSystem();
  LogMountsOnce(fs);

  const std::string root = ToLower(root_name);
  const std::string link = root + ":";
  const std::string device = "\\Device\\MarsRoverContent\\" + root;

  const auto host = ResolveHostPath(fs, path);
  if (!host) {
    CONTENT_LOG(32, "XamContentOpenFile({}, {}, {}, {:#x}) -> not found", user_index, root_name,
                path, flags);
    return kX_ERROR_FILE_NOT_FOUND;
  }

  std::lock_guard lock(g_content_mutex);
  if (g_content_roots.contains(root)) {
    // Still mounted from an earlier open whose files stayed open at close.
    CONTENT_LOG(32, "XamContentOpenFile({}, {}) -> reusing {}", root_name, path, device);
  } else {
    rex::filesystem::MountEntry entry;
    entry.path = device;
    entry.type = rex::filesystem::ProviderType::kSTFS;
    entry.source = *host;
    entry.flags = rex::filesystem::MountFlags::kNone;
    if (auto mounted = fs.Mount(entry); !mounted) {
      CONTENT_LOG(32, "XamContentOpenFile({}, {}): mount of {} failed: {}", root_name, path,
                  host->string(), mounted.error().GetDescription());
      return kX_ERROR_FUNCTION_FAILED;
    }
    if (auto linked = fs.Link(link, device); !linked) {
      CONTENT_LOG(32, "XamContentOpenFile({}, {}): link {} failed: {}", root_name, path, link,
                  linked.error().GetDescription());
      (void)fs.Unmount(device);
      return kX_ERROR_ALREADY_EXISTS;
    }
    g_content_roots.emplace(root, device);
    CONTENT_LOG(32, "XamContentOpenFile({}, {}, {}, {:#x}) -> mounted {} as {}", user_index,
                root_name, path, flags, host->string(), link);
  }

  if (disposition) {
    *disposition = 2;  // Opened an existing package.
  }
  if (license_mask) {
    *license_mask = 0xFFFFFFFF;
  }
  if (overlapped) {
    CONTENT_LOG(4, "XamContentOpenFile: overlapped {:#010x} not completed", overlapped);
  }
  return kX_ERROR_SUCCESS;
}

// Closes a root this file mounted. Returns false for other roots.
bool CloseOurContent(std::string_view root_name) {
  const std::string root = ToLower(root_name);
  std::lock_guard lock(g_content_mutex);
  const auto it = g_content_roots.find(root);
  if (it == g_content_roots.end()) {
    return false;
  }
  rex::kernel::TitleRuntime* runtime = REX_RUNTIME();
  if (!runtime) {
    return true;
  }
  auto& fs = runtime->GetFileSystem();
  if (auto unmounted = fs.Unmount(it->second); !unmounted) {
    // Files of the package are still open: keep the mount for the next open.
    CONTENT_LOG(32, "XamContentClose({}): kept mounted ({})", root_name,
                unmounted.error().GetDescription());
    return true;
  }
  (void)fs.Unlink(root + ":");
  CONTENT_LOG(32, "XamContentClose({}) -> unmounted", root_name);
  g_content_roots.erase(it);
  return true;
}

// An import as the runtime implements it, from the exports of rexkernel.dll.
// Our REX_EXPORT definitions replace the import for the game; this reaches the
// runtime's version behind them.
PPCFunc* FindRuntimeExport(const char* name) {
  HMODULE module = GetModuleHandleW(L"rexkernel.dll");
  return module ? reinterpret_cast<PPCFunc*>(GetProcAddress(module, name)) : nullptr;
}

// Runs the runtime's version of an import. Returns false, with r3 untouched,
// when there is none or the call would come back to the hook.
bool CallRuntimeExport(PPCFunc* original, PPCContext& ctx, u8* base) {
  thread_local int depth = 0;
  if (!original || depth > 0) {
    return false;
  }
  ++depth;
  original(ctx, base);
  --depth;
  return true;
}

}  // namespace

REX_EXPORT(__imp__XamContentOpenFile, XamContentOpenFile_shim);

// XamContentClose(root_name, overlapped): our roots here, the rest (saves and
// other content) in the runtime.
REX_HOOK_RAW(__imp__XamContentClose) {
  const u32 root_address = ctx.r3.u32;
  if (root_address) {
    const char* root = rex::memory::GuestPtr<const char*>(base, root_address);
    if (CloseOurContent(root)) {
      ctx.r3.u64 = kX_ERROR_SUCCESS;
      return;
    }
  }
  static PPCFunc* const original = FindRuntimeExport("__imp__XamContentClose");
  if (!CallRuntimeExport(original, ctx, base)) {
    CONTENT_LOG(4, "XamContentClose: runtime implementation unavailable");
    ctx.r3.u64 = kX_ERROR_FILE_NOT_FOUND;
  }
}

// ---------------------------------------------------------------------------
// XAM NUI service, step 3.2. The NUI library talks to XAM app 0xFE through
// XMsg calls (wrappers sub_8305AA88..sub_8305B550 and sub_8305E9A8..
// sub_8305EB90; message groups 0x2A0xx identity I/O, 0x2B0xx, 0x2C0xx). The
// runtime has no app 0xFE and answers E_FAIL, which fails the NUI init at
// sub_82CE3430 (message 0x2C009). Here every 0xFE message succeeds and is
// logged with the start of its buffer; other apps go to the runtime.

namespace {

constexpr u32 kXamNuiApp = 0xFE;

// Start-up chatter: only with MARSROVER_DEBUG_LOG=1 (step 6.5).
#define XMSG_LOG(n, fmt, ...)                                                   \
  do {                                                                         \
    if (MarsroverDebugLog()) {                                                 \
      REXLOG_CAT_FIRST(::rex::log::cpu, ::rex::log::Level::kInfo, n, "[xmsg] " fmt \
                       __VA_OPT__(, ) __VA_ARGS__);                          \
    }                                                                          \
  } while (0)

void LogNuiMessage(const char* kind, u8* base, u32 message, u32 buffer, u32 length,
                   u32 overlapped) {
  u32 w[6] = {};
  if (buffer) {
    const be_u32* words = rex::memory::GuestPtr<const be_u32*>(base, buffer);
    for (int i = 0; i < 6; ++i) {
      w[i] = words[i];
    }
  }
  XMSG_LOG(64, "{} app 0xFE msg {:#07x} buf {:#010x} len {:#x} ovl {:#010x}: {:08x} {:08x} "
           "{:08x} {:08x} {:08x} {:08x}",
           kind, message, buffer, length, overlapped, w[0], w[1], w[2], w[3], w[4], w[5]);
}

}  // namespace

// XMsgInProcessCall(app, message, buffer, length)
REX_HOOK_RAW(__imp__XMsgInProcessCall) {
  if (ctx.r3.u32 == kXamNuiApp) {
    LogNuiMessage("InProcessCall", base, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, 0);
    ctx.r3.u64 = kS_OK;
    return;
  }
  static PPCFunc* const original = FindRuntimeExport("__imp__XMsgInProcessCall");
  if (!CallRuntimeExport(original, ctx, base)) {
    ctx.r3.u64 = 0x80004005;
  }
}

// XMsgSystemProcessCall(app, message, buffer, length)
REX_HOOK_RAW(__imp__XMsgSystemProcessCall) {
  if (ctx.r3.u32 == kXamNuiApp) {
    LogNuiMessage("SystemProcessCall", base, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, 0);
    ctx.r3.u64 = kS_OK;
    return;
  }
  static PPCFunc* const original = FindRuntimeExport("__imp__XMsgSystemProcessCall");
  if (!CallRuntimeExport(original, ctx, base)) {
    ctx.r3.u64 = 0x80004005;
  }
}

// XMsgStartIORequest(app, message, overlapped, buffer, length). Answered
// synchronously; an overlapped is marked complete with success.
REX_HOOK_RAW(__imp__XMsgStartIORequest) {
  if (ctx.r3.u32 == kXamNuiApp) {
    const u32 overlapped = ctx.r5.u32;
    LogNuiMessage("StartIORequest", base, ctx.r4.u32, ctx.r6.u32, ctx.r7.u32, overlapped);
    if (overlapped) {
      // XOVERLAPPED: +0 InternalLow (result), +4 InternalHigh (length),
      // +0x18 dwExtendedError.
      be_u32* o = rex::memory::GuestPtr<be_u32*>(base, overlapped);
      o[0] = 0;
      o[1] = 0;
      o[6] = 0;
    }
    ctx.r3.u64 = 0;
    return;
  }
  static PPCFunc* const original = FindRuntimeExport("__imp__XMsgStartIORequest");
  if (!CallRuntimeExport(original, ctx, base)) {
    ctx.r3.u64 = 0x80004005;
  }
}

REX_EXPORT(__imp__XamXStudioRequest, XamXStudioRequest_shim);
REX_EXPORT(__imp__PsCamDeviceRequest, PsCamDeviceRequest_shim);
REX_EXPORT(__imp__XamNuiGetDeviceStatus, XamNuiGetDeviceStatus_shim);
REX_EXPORT(__imp__XamNuiCameraElevationGetAngle, XamNuiCameraElevationGetAngle_shim);
REX_EXPORT(__imp__XamNuiCameraElevationSetAngle, XamNuiCameraElevationSetAngle_shim);
REX_EXPORT(__imp__XamNuiCameraElevationStopMovement, XamNuiCameraElevationStopMovement_shim);
REX_EXPORT(__imp__XamNuiCameraTiltGetStatus, XamNuiCameraTiltGetStatus_shim);
REX_EXPORT(__imp__XamNuiCameraTiltReportStatus, XamNuiCameraTiltReportStatus_shim);
REX_EXPORT(__imp__XamNuiCameraTiltSetCallback, XamNuiCameraTiltSetCallback_shim);
REX_EXPORT(__imp__XamNuiCameraRememberFloor, XamNuiCameraRememberFloor_shim);

REX_HOOK(sub_8307F950, XamVoiceSetMicArrayIdleUsers_shim);

// XamNuiGetTrueColorInfo (xam ordinal 0x8DF) is resolved at run time by
// sub_82CE3AC0(a, info, buffer, size, &size), which returns E_NOTIMPL when the
// ordinal is missing. Its caller (sub_82CF5490) then uses the colour tables
// built into the game, so the wrapper answers like a console without it.
u32 XamNuiGetTrueColorInfo_shim(u32 a, u32 info, u32 buffer, u32 size, u32 out_size) {
  NUI_LOG(2, "XamNuiGetTrueColorInfo({:#x}, {}, {:#010x}, {:#x}) -> E_NOTIMPL", a, info, buffer,
          size);
  return 0x80004001;
}

REX_HOOK(sub_82CE3AC0, XamNuiGetTrueColorInfo_shim);

// ---------------------------------------------------------------------------
// Diagnostics: the result of the NUI initialisation. sub_82CDB7E0 opens the
// tracker databases (stexemplar:, nuiidentity:) with XamContentOpenFile and
// only then runs sub_82CDAE20, which starts the camera and the motor.

REX_DETOUR(sub_82CDB7E0, u32, (PPCContext & ctx)) {
  const u32 result = original(ctx);
  NUI_LOG(4, "NUI init sub_82CDB7E0 -> {:#010x}", result);
  return result;
}

REX_DETOUR(sub_82CDAE20, u32, (PPCContext & ctx)) {
  const u32 result = original(ctx);
  NUI_LOG(4, "NUI device start sub_82CDAE20 -> {:#010x}", result);
  return result;
}

// ---------------------------------------------------------------------------
// Camera stream objects, step 3.3. sub_82CD3C08 creates each stream with
//   ObCreateObject(0x83C3D190, 0, 0x7C, &object)
// where 0x83C3D190 is an X_OBJECT_TYPE of the game itself (zero in the image).
// The body starts with a KEVENT that sub_82CD34F8 initialises (type 1, wait
// list pointing at itself); the game then waits on it and sets it with the
// kernel calls, and reaches it again through
//   ObOpenObjectByPointer(object, &handle)
//   ObReferenceObjectByHandle(handle, 0x83C3D190, &object)   (sub_82CD3080, sub_82CD33A8)
// The runtime only has a generic stub for ObCreateObject. Here the block is
// allocated with its X_OBJECT_HEADER pointing at the game's type and one
// reference, like the console. The Ob calls that see these objects are logged;
// when the runtime rejects the game's type, the handles they opened are
// resolved here.

namespace {

constexpr u32 kSTATUS_INVALID_PARAMETER = 0xC000000D;
constexpr u32 kSTATUS_NO_MEMORY = 0xC0000017;

// Start-up chatter: only with MARSROVER_DEBUG_LOG=1 (step 6.5).
#define OB_LOG(n, fmt, ...)                                                   \
  do {                                                                         \
    if (MarsroverDebugLog()) {                                                 \
      REXLOG_CAT_FIRST(::rex::log::cpu, ::rex::log::Level::kInfo, n, "[ob] " fmt \
                       __VA_OPT__(, ) __VA_ARGS__);                          \
    }                                                                          \
  } while (0)

struct GameObject {
  u32 type = 0;
  u32 size = 0;
};

std::mutex g_ob_mutex;
std::map<u32, GameObject> g_game_objects;  // body address -> object
std::map<u32, u32> g_game_handles;         // handle -> body address

std::optional<GameObject> FindGameObject(u32 body) {
  std::lock_guard lock(g_ob_mutex);
  const auto it = g_game_objects.find(body);
  return it == g_game_objects.end() ? std::nullopt : std::optional(it->second);
}

be_u32* ObjectHeader(u8* base, u32 body) {
  // X_OBJECT_HEADER, 0x10 bytes before the body: pointer_count, handle_count,
  // object_type_ptr, flags.
  return rex::memory::GuestPtr<be_u32*>(base, body - 0x10);
}

}  // namespace

// ObCreateObject(object_type, object_attributes, body_size, &object)
REX_HOOK_RAW(__imp__ObCreateObject) {
  const u32 type = ctx.r3.u32;
  const u32 attributes = ctx.r4.u32;
  const u32 size = ctx.r5.u32;
  const u32 out = ctx.r6.u32;
  auto* thread = rex::kernel::ThreadState::Get();
  if (!out || !size || !thread || !thread->GetAddressSpace()) {
    OB_LOG(16, "ObCreateObject(type {:#010x}, attr {:#010x}, size {:#x}) -> invalid", type,
           attributes, size);
    ctx.r3.u64 = kSTATUS_INVALID_PARAMETER;
    return;
  }
  rex::kernel::ObjectBlockOptions options;
  if (attributes) {
    // Only the root directory / name matter for named objects, and the game
    // passes none. The pool choice of the attributes is not read here.
    OB_LOG(4, "ObCreateObject: attributes {:#010x} ignored", attributes);
  }
  const rex::kernel::ObjectBlock block =
      rex::kernel::AllocObjectBlock(thread->GetAddressSpace(), size, type, nullptr, options);
  if (!block.address) {
    OB_LOG(16, "ObCreateObject(type {:#010x}, size {:#x}) -> no memory", type, size);
    ctx.r3.u64 = kSTATUS_NO_MEMORY;
    return;
  }
  std::memset(rex::memory::GuestPtr<u8*>(base, block.address), 0, size);
  be_u32* header = ObjectHeader(base, block.address);
  header[0] = 1;  // The creator's reference.
  {
    std::lock_guard lock(g_ob_mutex);
    g_game_objects[block.address] = GameObject{type, size};
  }
  *rex::memory::GuestPtr<be_u32*>(base, out) = block.address;
  OB_LOG(32, "ObCreateObject(type {:#010x}, size {:#x}) -> {:#010x} (header type {:#010x})",
         type, size, block.address, u32(header[2]));
  ctx.r3.u64 = kSTATUS_SUCCESS;
}

// ObOpenObjectByPointer(object, &handle)
REX_HOOK_RAW(__imp__ObOpenObjectByPointer) {
  const u32 object = ctx.r3.u32;
  const u32 out = ctx.r4.u32;
  static PPCFunc* const original = FindRuntimeExport("__imp__ObOpenObjectByPointer");
  const bool ours = FindGameObject(object).has_value();
  if (!CallRuntimeExport(original, ctx, base)) {
    ctx.r3.u64 = kSTATUS_INVALID_PARAMETER;
  }
  if (!ours) {
    return;
  }
  const u32 status = ctx.r3.u32;
  const u32 handle = (status == kSTATUS_SUCCESS && out) ? u32(*rex::memory::GuestPtr<be_u32*>(base, out)) : 0;
  if (handle) {
    std::lock_guard lock(g_ob_mutex);
    g_game_handles[handle] = object;
  }
  OB_LOG(32, "ObOpenObjectByPointer({:#010x}) -> {:#010x}, handle {:#010x}", object, status,
         handle);
}

// ObReferenceObjectByHandle(handle, object_type, &object)
REX_HOOK_RAW(__imp__ObReferenceObjectByHandle) {
  const u32 handle = ctx.r3.u32;
  const u32 type = ctx.r4.u32;
  const u32 out = ctx.r5.u32;
  u32 ours = 0;
  {
    std::lock_guard lock(g_ob_mutex);
    if (const auto it = g_game_handles.find(handle); it != g_game_handles.end()) {
      ours = it->second;
    }
  }
  static PPCFunc* const original = FindRuntimeExport("__imp__ObReferenceObjectByHandle");
  if (!CallRuntimeExport(original, ctx, base)) {
    ctx.r3.u64 = kSTATUS_INVALID_PARAMETER;
  }
  if (!ours) {
    return;
  }
  const u32 status = ctx.r3.u32;
  const u32 got = (status == kSTATUS_SUCCESS && out) ? u32(*rex::memory::GuestPtr<be_u32*>(base, out)) : 0;
  if (status == kSTATUS_SUCCESS && got == ours) {
    OB_LOG(16, "ObReferenceObjectByHandle({:#010x}, type {:#010x}) -> {:#010x} (runtime)", handle,
           type, got);
    return;
  }
  // The runtime does not know the game's type (or returned another body):
  // answer from the handle this file saw opened.
  const auto object = FindGameObject(ours);
  if (type && object && object->type != type) {
    OB_LOG(16, "ObReferenceObjectByHandle({:#010x}, type {:#010x}): type mismatch ({:#010x})",
           handle, type, object->type);
    return;
  }
  be_u32* header = ObjectHeader(base, ours);
  header[0] = u32(header[0]) + 1;
  if (out) {
    *rex::memory::GuestPtr<be_u32*>(base, out) = ours;
  }
  OB_LOG(8, "ObReferenceObjectByHandle({:#010x}, type {:#010x}): runtime {:#010x}/{:#010x}, "
         "answered {:#010x}", handle, type, status, got, ours);
  ctx.r3.u64 = kSTATUS_SUCCESS;
}

// ObReferenceObject(object) / ObDereferenceObject(object). The runtime does not
// know the game's objects ("not released, status 0xc000000d"), so their count
// is kept here in the X_OBJECT_HEADER. The blocks are never freed: the game
// creates three streams at the NUI start and keeps them.
REX_HOOK_RAW(__imp__ObReferenceObject) {
  const u32 object = ctx.r3.u32;
  if (FindGameObject(object)) {
    be_u32* header = ObjectHeader(base, object);
    header[0] = u32(header[0]) + 1;
    OB_LOG(8, "ObReferenceObject({:#010x}) -> count {}", object, u32(header[0]));
    ctx.r3.u64 = 0;
    return;
  }
  static PPCFunc* const original = FindRuntimeExport("__imp__ObReferenceObject");
  if (!CallRuntimeExport(original, ctx, base)) {
    ctx.r3.u64 = 0;
  }
}

REX_HOOK_RAW(__imp__ObDereferenceObject) {
  const u32 object = ctx.r3.u32;
  if (FindGameObject(object)) {
    be_u32* header = ObjectHeader(base, object);
    const u32 count = u32(header[0]);
    if (count > 1) {
      header[0] = count - 1;
    } else {
      OB_LOG(16, "ObDereferenceObject({:#010x}): last reference, block kept", object);
    }
    OB_LOG(8, "ObDereferenceObject({:#010x}) -> count {}", object, u32(header[0]));
    ctx.r3.u64 = 0;
    return;
  }
  static PPCFunc* const original = FindRuntimeExport("__imp__ObDereferenceObject");
  if (!CallRuntimeExport(original, ctx, base)) {
    ctx.r3.u64 = 0;
  }
}

// Diagnostics: sub_82CD3080(stream_handle, timeout_ms, &frame) takes the next
// frame of a camera stream. With no camera data it should time out or report
// "no frame"; the first answers and every 512th are logged.
REX_DETOUR(sub_82CD3080, u32, (PPCContext & ctx)) {
  const u32 handle = ctx.r3.u32;
  const u32 timeout = ctx.r4.u32;
  const u32 result = original(ctx);
  static std::atomic<u32> calls{0};
  const u32 n = calls.fetch_add(1) + 1;
  if (MarsroverDebugLog() && (n <= 12 || (n & 0x1FF) == 0)) {
    REXLOG_CAT_INFO(::rex::log::cpu, "[nui] stream frame #{} sub_82CD3080({:#010x}, {}) -> {:#010x}",
                    n, handle, i32(timeout), result);
  }
  return result;
}
