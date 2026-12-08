// marsrover - quiet answers for the files the game expects to miss (step 6.5).
//
// At start-up the game looks for files that do not exist on the disc, and has
// a plan B for each. The runtime logs every such miss ("E filesystem no mount
// covers 'UPDATE:'", "W kernel NtCreateFile failed path=..."), ~25 lines per
// run that look like problems and hide real ones. They are:
//
// - devices that only exist on a console or devkit, where the runtime has no
//   mount: UPDATE:\ (title update partition), ShaderDumpxe:\ (shader dumps of
//   a debug build), devkit:\senoverride\...\transport.ini (devkit network
//   override). If a mount or link for one of them ever exists (an update
//   folder, say), the runtime answers as before.
// - UE3 debug switch files: game:\override.txt, D:\Binaries\EpicInternal.txt.
// - probes with a fallback on the disc:
//   * <name>.xxx or <name>.txt next to a file with the same stem: Wwise looks
//     for a cooked package before the loose Init.bnk / 593052291.xma, UE3 for
//     Textures.xxx next to Textures.tfc, Bink for MSLogo.xxx and MSLogo.txt
//     (subtitles) next to MSLogo.bik.
//   * <dir>\English(US)\Init.bnk when <dir>\Init.bnk exists (Wwise's
//     localized folder first).
//   * D:\FlintGame\Splash\... when D:\Engine\Splash\... exists (the Kinect
//     splash bitmap falls back to the engine's).
//
// For those paths, when the file really is missing, NtCreateFile / NtOpenFile /
// NtQueryFullAttributesFile return the same status the runtime would
// (0xC0000034 name not found, 0xC000003A path not found), without the log
// lines. Every other path, and every probe whose file exists, goes to the
// runtime untouched. MARSROVER_FS_LOG=1 lists the quiet answers.

#include <algorithm>
#include <atomic>
#include <cctype>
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
#include <rex/kernel/title_runtime.h>
#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>
#include <rex/types.h>

namespace {

using rex::be_u16;
using rex::be_u32;
using rex::u16;
using rex::u32;
using rex::u8;
namespace fs = rex::filesystem;

constexpr u32 kStatusNameNotFound = 0xC0000034;  // STATUS_OBJECT_NAME_NOT_FOUND
constexpr u32 kStatusPathNotFound = 0xC000003A;  // STATUS_OBJECT_PATH_NOT_FOUND
constexpr u32 kObDosDevices = 0xFFFFFFFD;
constexpr u32 kFileOpen = 1;  // NtCreateFile disposition FILE_OPEN

PPCFunc* FindRuntimeExport(const char* name) {
  HMODULE module = GetModuleHandleW(L"rexkernel.dll");
  return module ? reinterpret_cast<PPCFunc*>(GetProcAddress(module, name)) : nullptr;
}

bool ListQuiet() {
  static const bool on = [] {
    char buf[4] = {};
    return GetEnvironmentVariableA("MARSROVER_FS_LOG", buf, sizeof(buf)) && buf[0] == '1';
  }();
  return on;
}

std::string Lower(std::string_view s) {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return char(std::tolower(c)); });
  return out;
}

// Path of an X_OBJECT_ATTRIBUTES (root_directory, name_ptr -> X_ANSI_STRING),
// without the \??\ prefix. Empty when it is relative to an open directory.
std::string GuestPath(u8* base, u32 attrs) {
  if (!attrs) return {};
  const u32 root = *rex::memory::GuestPtr<be_u32*>(base, attrs);
  if (root != 0 && root != kObDosDevices) return {};
  const u32 name = *rex::memory::GuestPtr<be_u32*>(base, attrs + 4);
  if (!name) return {};
  const u16 length = *rex::memory::GuestPtr<be_u16*>(base, name);
  const u32 buffer = *rex::memory::GuestPtr<be_u32*>(base, name + 4);
  if (!buffer || !length) return {};
  std::string path(reinterpret_cast<const char*>(base + buffer), length);
  if (path.starts_with("\\??\\")) path.erase(0, 4);
  return path;
}

fs::IFileSystem* FileSystem() {
  rex::kernel::TitleRuntime* runtime = REX_RUNTIME();
  return runtime ? &runtime->GetFileSystem() : nullptr;
}

bool Exists(fs::IFileSystem& files, const std::string& path) {
  return static_cast<bool>(files.Stat(path));
}

// Status for a missing path on a mounted device, or 0 when it exists (or the
// lookup failed in a way the runtime should report itself).
u32 MissingStatus(fs::IFileSystem& files, const std::string& path) {
  auto stat = files.Stat(path);
  if (stat) return 0;
  switch (fs::CodeOf(stat.error())) {
    case fs::FileSystemError::kNotFound:
      return kStatusNameNotFound;
    case fs::FileSystemError::kPathNotFound:
      return kStatusPathNotFound;
    default:
      return 0;
  }
}

// The status to return quietly for an expected miss, or 0 to let the runtime
// handle the call.
u32 ExpectedMiss(u8* base, u32 attrs) {
  const std::string path = GuestPath(base, attrs);
  const size_t colon = path.find(':');
  if (colon == std::string::npos) return 0;
  const std::string lower = Lower(path);
  const std::string device = lower.substr(0, colon);
  fs::IFileSystem* files = FileSystem();
  if (!files) return 0;

  // Console/devkit-only devices: quiet only while nothing is mounted there.
  if (device == "update" || device == "shaderdumpxe" || device == "devkit") {
    if (files->FindLink(device + ":")) return 0;
    for (const auto& mount : files->GetMounts()) {
      if (Lower(mount.path).starts_with(device + ":")) return 0;
    }
    return kStatusNameNotFound;  // what the runtime returns for "no mount covers"
  }

  const size_t slash = lower.rfind('\\');
  if (slash == std::string::npos || slash < colon) return 0;
  const std::string file = lower.substr(slash + 1);
  const std::string folder = path.substr(0, slash);  // original case
  const size_t dot = file.rfind('.');
  const std::string ext = dot == std::string::npos ? "" : file.substr(dot + 1);
  const std::string stem = path.substr(slash + 1, dot == std::string::npos ? std::string::npos : dot);

  constexpr std::string_view kSplash = "d:\\flintgame\\splash\\";
  const bool splash = lower.starts_with(kSplash);
  const bool debug_file = file == "override.txt" || file == "epicinternal.txt";
  if (!debug_file && !splash && ext != "xxx" && ext != "txt" && ext != "bnk") return 0;
  const u32 status = MissingStatus(*files, path);
  if (!status) return 0;

  if (debug_file) return status;
  if (splash) {
    return Exists(*files, "D:\\Engine\\Splash\\" + path.substr(kSplash.size())) ? status : 0;
  }
  if (ext == "bnk") {
    // <dir>\<language>\<name>.bnk -> <dir>\<name>.bnk
    const size_t up = folder.rfind('\\');
    if (up == std::string::npos || up < colon) return 0;
    return Exists(*files, folder.substr(0, up) + path.substr(slash)) ? status : 0;
  }
  // .xxx / .txt: another file with the same stem in the same folder.
  if (status != kStatusNameNotFound) return 0;
  auto list = files->List(folder, stem + ".*");
  if (!list) return 0;
  while (auto entry = (*list)->Next()) {
    if (Lower(entry->name) != file) return status;
  }
  return 0;
}

void NoteQuiet(const char* call, u8* base, u32 attrs, u32 status) {
  static std::atomic<bool> first{true};
  if (first.exchange(false)) {
    REXLOG_CAT_INFO(::rex::log::cpu,
                    "[fs] files the game expects to miss (update/devkit devices, Wwise/Bink/UE3 "
                    "probes with a fallback) are answered quietly; MARSROVER_FS_LOG=1 lists them");
  }
  if (ListQuiet()) {
    REXLOG_CAT_INFO(::rex::log::cpu, "[fs] {} '{}' -> {:#x} (expected, quiet)", call,
                    GuestPath(base, attrs), status);
  }
}

}  // namespace

// NtCreateFile(handle_out, access, attrs, io_status, alloc_size, file_attrs,
//              share, disposition, options)
REX_HOOK_RAW(__imp__NtCreateFile) {
  static PPCFunc* const original = FindRuntimeExport("__imp__NtCreateFile");
  const u32 handle_out = ctx.r3.u32, attrs = ctx.r5.u32, io_status = ctx.r6.u32;
  if (ctx.r10.u32 == kFileOpen) {
    if (const u32 status = ExpectedMiss(base, attrs)) {
      NoteQuiet("NtCreateFile", base, attrs, status);
      if (handle_out) *rex::memory::GuestPtr<be_u32*>(base, handle_out) = 0xFFFFFFFFu;
      if (io_status) {
        *rex::memory::GuestPtr<be_u32*>(base, io_status) = status;
        *rex::memory::GuestPtr<be_u32*>(base, io_status + 4) =
            u32(fs::OpenAction::kDoesNotExist);
      }
      ctx.r3.u64 = status;
      return;
    }
  }
  original(ctx, base);
}

// NtOpenFile(handle_out, access, attrs, io_status, share, options)
REX_HOOK_RAW(__imp__NtOpenFile) {
  static PPCFunc* const original = FindRuntimeExport("__imp__NtOpenFile");
  const u32 handle_out = ctx.r3.u32, attrs = ctx.r5.u32, io_status = ctx.r6.u32;
  if (const u32 status = ExpectedMiss(base, attrs)) {
    NoteQuiet("NtOpenFile", base, attrs, status);
    if (handle_out) *rex::memory::GuestPtr<be_u32*>(base, handle_out) = 0xFFFFFFFFu;
    if (io_status) {
      *rex::memory::GuestPtr<be_u32*>(base, io_status) = status;
      *rex::memory::GuestPtr<be_u32*>(base, io_status + 4) = u32(fs::OpenAction::kDoesNotExist);
    }
    ctx.r3.u64 = status;
    return;
  }
  original(ctx, base);
}

// NtQueryFullAttributesFile(attrs, info)
REX_HOOK_RAW(__imp__NtQueryFullAttributesFile) {
  static PPCFunc* const original = FindRuntimeExport("__imp__NtQueryFullAttributesFile");
  const u32 attrs = ctx.r3.u32;
  if (const u32 status = ExpectedMiss(base, attrs)) {
    NoteQuiet("NtQueryFullAttributesFile", base, attrs, status);
    ctx.r3.u64 = status;
    return;
  }
  original(ctx, base);
}
