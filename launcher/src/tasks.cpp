// Mars Rover Landing PC launcher: the work behind each step (import, tools,
// build, play). Everything here runs on the worker thread, except LaunchGame.

#include "launcher.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cwctype>
#include <ctime>
#include <fstream>
#include <thread>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// ---------------------------------------------------------------------------
// Shared state.

std::atomic<bool> g_pt{false};
std::mutex g_mutex;
Status g_status;
Progress g_progress;
std::vector<std::string> g_log;
Message g_message;
std::atomic<bool> g_busy{false};
std::atomic<bool> g_cancel{false};
std::atomic<uint64_t> g_bytes_done{0};
std::atomic<bool> g_play_started{false};
std::atomic<bool> g_console{false};
std::atomic<bool> g_input_rejected{false};
Paths g_paths;

namespace {

// The supported copy of the game: Mars Rover Landing, Games on Demand package
// 58480836 (the only release). Names, sizes and SHA-256 of a good extraction.
struct RefFile {
  const char* path;
  uint64_t size;
  const char* sha256;
};
const RefFile kGameFiles[] = {
#include "game_files.inc"
};

// ReXGlue SDK used by the port (recomp\CMakeLists.txt asks for 0.13.1).
constexpr const wchar_t* kSdkUrl =
    L"https://github.com/rexglue/rexglue-sdk/releases/download/v0.13.1/rexglue-sdk-0.13.1-win-amd64.zip";
constexpr const char* kSdkZip = "rexglue-sdk-0.13.1-win-amd64.zip";
constexpr const char* kSdkSha256 = "a8bbb1fc3aa7a42044af3e404d47770e06aa2ebfc99053d23c30b14893980d12";
constexpr uint64_t kSdkSize = 107844988;

// Portable build kit (scripts/gen_toolchain.py): LLVM, CMake, Ninja, and the
// MSVC runtime and Windows SDK packages of Microsoft's Visual Studio catalog.
struct KitFile {
  const char* kind;  // llvm, cmake, ninja, msvc, redist, sdkmsi, sdkcab
  const char* name;
  const char* url;
  uint64_t size;
  const char* sha256;
};
const KitFile kKitFiles[] = {
#include "toolchain.inc"
};
// Written to tools\toolchain\kit.txt once the kit is complete. A launcher with
// another kit sees a different id and fetches its own.
constexpr const char* kKitId = "llvm-23.1.7 cmake-4.5.1 ninja-1.13.2 msvc-14.52.37025 winsdk-10.0.26100.0";
constexpr const char* kLlvmTop = "clang+llvm-23.1.7-x86_64-pc-windows-msvc/";
constexpr const char* kLlvmClangMajor = "23";
constexpr const char* kWinSdkVersion = "10.0.26100.0";

std::ofstream g_logfile;

std::wstring Quote(const fs::path& p) { return L"\"" + p.native() + L"\""; }

fs::path SystemDir() {
  wchar_t buf[MAX_PATH];
  GetSystemDirectoryW(buf, MAX_PATH);
  return buf;
}

fs::path KnownDir(const wchar_t* env) {
  wchar_t buf[MAX_PATH];
  DWORD n = GetEnvironmentVariableW(env, buf, MAX_PATH);
  return (n && n < MAX_PATH) ? fs::path(buf) : fs::path();
}


void SetMessage(bool error, const std::string& text) {
  {
    std::lock_guard lk(g_mutex);
    g_message = {error, text};
  }
  Log(std::string(error ? "ERROR: " : "OK: ") + text);
}

int64_t FileTimeKey(const fs::path& p) {
  std::error_code ec;
  auto t = fs::last_write_time(p, ec);
  return ec ? 0 : (int64_t)t.time_since_epoch().count();
}

// ---------------------------------------------------------------------------
// Game files.

uint64_t GameTotalBytes() {
  uint64_t t = 0;
  for (auto& f : kGameFiles) t += f.size;
  return t;
}

// Every reference file present with the right size?
GameState QuickCheckGame(const fs::path& dir, std::string& detail) {
  std::error_code ec;
  if (!fs::exists(dir / "default.xex", ec)) {
    detail.clear();
    return GameState::Missing;
  }
  int missing = 0, wrong = 0;
  std::string first;
  for (auto& f : kGameFiles) {
    fs::path p = dir / fs::path(Widen(f.path));
    auto size = fs::file_size(p, ec);
    if (ec) ++missing;
    else if (size != f.size) ++wrong;
    else continue;
    if (first.empty()) first = f.path;
  }
  if (!missing && !wrong) return GameState::Ok;
  if (missing && wrong)
    detail = Format(L("%d arquivo(s) faltando e %d com tamanho diferente (ex.: %s)",
                      "%d file(s) missing and %d with a different size (e.g. %s)"),
                    missing, wrong, first.c_str());
  else if (missing)
    detail = Format(L("%d arquivo(s) faltando (ex.: %s)", "%d file(s) missing (e.g. %s)"), missing, first.c_str());
  else
    detail = Format(L("%d arquivo(s) com tamanho diferente (ex.: %s)", "%d file(s) with a different size (e.g. %s)"),
                    wrong, first.c_str());
  return GameState::Bad;
}

// Hash every reference file.
GameState FullVerify(const fs::path& dir, std::string& detail) {
  {
    std::lock_guard lk(g_mutex);
    g_progress.bytes_total = GameTotalBytes();
  }
  g_bytes_done = 0;
  int bad = 0;
  std::string first;
  for (auto& f : kGameFiles) {
    if (g_cancel) break;
    SetStep(Format(L("Conferindo %s", "Checking %s"), f.path));
    std::string hex;
    fs::path p = dir / fs::path(Widen(f.path));
    if (!Sha256File(p, hex, &g_bytes_done) || hex != f.sha256) {
      if (g_cancel) break;
      if (!bad) first = f.path;
      ++bad;
      Log(Format("mismatch: %s", f.path));
    }
  }
  {
    std::lock_guard lk(g_mutex);
    g_progress.bytes_total = 0;
  }
  if (g_cancel) {
    detail = L("Conferência cancelada", "Check cancelled");
    return GameState::Unknown;
  }
  if (!bad) return GameState::Ok;
  detail = Format(L("%d arquivo(s) diferentes da versão suportada (ex.: %s)",
                    "%d file(s) differ from the supported release (e.g. %s)"),
                  bad, first.c_str());
  return GameState::Bad;
}

std::string VerifiedKey() {
  return Format("%lld:%llu", (long long)FileTimeKey(g_paths.extracted / "default.xex"),
                (unsigned long long)GameTotalBytes());
}

bool IsGodHeader(const fs::path& p) {
  std::error_code ec;
  if (!fs::is_regular_file(p, ec) || fs::file_size(p, ec) > (1 << 20)) return false;
  fs::path data = p;
  data += L".data";
  if (!fs::is_directory(data, ec)) return false;
  char magic[4] = {};
  std::ifstream f(p, std::ios::binary);
  f.read(magic, 4);
  return !memcmp(magic, "LIVE", 4) || !memcmp(magic, "PIRS", 4) || !memcmp(magic, "CON ", 4);
}

// Finds what a picked folder holds: an extracted game (default.xex) or a GOD
// header. Searches a few levels down, shallowest first.
bool FindGame(const fs::path& dir, fs::path& extracted, fs::path& god) {
  std::error_code ec;
  if (fs::exists(dir / "default.xex", ec)) {
    extracted = dir;
    return true;
  }
  int best = 1 << 30;
  for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec);
       it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) break;
    if (it.depth() > 6) {
      it.disable_recursion_pending();
      continue;
    }
    const fs::path& p = it->path();
    if (ToLower(U8(p.filename())) == "default.xex" && it.depth() < best) {
      extracted = p.parent_path();
      god.clear();
      best = it.depth();
    } else if (it.depth() < best && IsGodHeader(p)) {
      god = p;
      extracted.clear();
      best = it.depth();
    }
  }
  return !extracted.empty() || !god.empty();
}

bool SdkPresent() {
  std::error_code ec;
  return fs::exists(g_paths.rexglue, ec) &&
         fs::exists(g_paths.sdk / "lib" / "cmake" / "rexglue", ec);
}

bool EnsureSdk() {
  if (SdkPresent()) return true;
  std::error_code ec;
  fs::create_directories(g_paths.downloads, ec);
  fs::path zip = g_paths.downloads / kSdkZip;
  std::string hex;
  if (!fs::exists(zip, ec) || !Sha256File(zip, hex, nullptr) || hex != kSdkSha256) {
    SetStep(L("Baixando o ReXGlue SDK 0.13.1 (103 MB)", "Downloading the ReXGlue SDK 0.13.1 (103 MB)"), 0);
    Log("download: " + Narrow(kSdkUrl));
    fs::path part = zip;
    part += L".part";
    std::string err;
    if (!Download(kSdkUrl, part, kSdkSize, err)) {
      fs::remove(part, ec);
      if (!g_cancel)
        SetMessage(true, Format(L("Não foi possível baixar o ReXGlue SDK: %s",
                                  "Could not download the ReXGlue SDK: %s"), err.c_str()));
      return false;
    }
    SetStep(L("Conferindo o SDK baixado", "Checking the downloaded SDK"));
    if (!Sha256File(part, hex, nullptr) || hex != kSdkSha256) {
      fs::remove(part, ec);
      SetMessage(true, L("O SDK baixado não tem o SHA-256 esperado; tente de novo.",
                         "The downloaded SDK does not have the expected SHA-256; try again."));
      return false;
    }
    fs::rename(part, zip, ec);
  }
  SetStep(L("Descompactando o ReXGlue SDK", "Unpacking the ReXGlue SDK"));
  fs::path sdk_root = g_paths.sdk.parent_path();  // tools\rexglue-sdk
  fs::remove_all(g_paths.sdk, ec);
  fs::create_directories(sdk_root, ec);
  int rc = RunProcess(Quote(SystemDir() / L"tar.exe") + L" -xf " + Quote(zip) + L" -C " + Quote(sdk_root),
                      g_paths.root, Log);
  if (rc != 0 || !SdkPresent()) {
    if (rc != kRunCancelled)
      SetMessage(true, L("Falha ao descompactar o ReXGlue SDK (veja os detalhes).",
                         "Unpacking the ReXGlue SDK failed (see the details)."));
    return false;
  }
  fs::remove(zip, ec);  // unpacked: the 103 MB archive is no longer needed
  Log("ReXGlue SDK ready: " + U8(g_paths.sdk));
  return true;
}

// ---------------------------------------------------------------------------
// Portable build kit.

fs::path KitDownloads() { return g_paths.downloads / L"kit"; }

uint64_t KitTotalBytes() {
  uint64_t t = 0;
  for (auto& f : kKitFiles) t += f.size;
  return t;
}

bool KitComplete() {
  std::error_code ec;
  const fs::path& k = g_paths.kit;
  std::ifstream id(k / L"kit.txt");
  std::string line;
  std::getline(id, line);
  if (line != kKitId) return false;
  for (const wchar_t* f : {L"llvm/bin/clang.exe", L"llvm/bin/clang++.exe", L"llvm/bin/lld-link.exe",
                           L"cmake/bin/cmake.exe", L"ninja/ninja.exe", L"msvc/include/vector",
                           L"msvc/lib/x64/msvcrt.lib", L"winsdk/include/um/windows.h",
                           L"winsdk/lib/um/x64/kernel32.lib", L"winsdk/lib/ucrt/x64/ucrt.lib",
                           L"redist/vcruntime140.dll"})
    if (!fs::exists(k / f, ec)) return false;
  return true;
}

// Downloads one pinned file of the kit into tools\_downloads\kit (kept until
// the kit is complete, so an interrupted install resumes from there).
bool FetchKitFile(const KitFile& f, int index, int count) {
  std::error_code ec;
  fs::create_directories(KitDownloads(), ec);
  fs::path out = KitDownloads() / fs::path(Widen(f.name));
  std::string hex;
  if (fs::exists(out, ec) && fs::file_size(out, ec) == f.size && Sha256File(out, hex, nullptr) && hex == f.sha256)
    return true;
  fs::path part = out;
  part += L".part";
  SetStep(Format(L("Baixando %d de %d: %s (%s)", "Downloading %d of %d: %s (%s)"), index, count, f.name,
                 HumanBytes(f.size).c_str()),
          0);
  Log(Format("download %s", f.url));
  std::string err;
  if (!Download(Widen(f.url), part, f.size, err)) {
    fs::remove(part, ec);
    if (!g_cancel)
      SetMessage(true, Format(L("Não foi possível baixar %s: %s", "Could not download %s: %s"), f.name, err.c_str()));
    return false;
  }
  if (!Sha256File(part, hex, nullptr) || hex != f.sha256) {
    fs::remove(part, ec);
    SetMessage(true, Format(L("%s não tem o SHA-256 esperado; tente de novo.",
                              "%s does not have the expected SHA-256; try again."), f.name));
    return false;
  }
  fs::rename(part, out, ec);
  return true;
}

bool Unzip(const fs::path& zip, const fs::path& dir) {
  std::error_code ec;
  fs::create_directories(dir, ec);
  return RunProcess(Quote(SystemDir() / L"tar.exe") + L" -xf " + Quote(zip) + L" -C " + Quote(dir), g_paths.root,
                    Log) == 0;
}

fs::path FirstSubdir(const fs::path& dir) {
  std::error_code ec;
  for (auto& e : fs::directory_iterator(dir, ec))
    if (e.is_directory()) return e.path();
  return {};
}

bool CopyTree(const fs::path& from, const fs::path& to) {
  std::error_code ec;
  fs::create_directories(to, ec);
  fs::copy(from, to, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
  if (ec) Log("copy failed: " + U8(from) + ": " + ec.message());
  return !ec;
}

// Copies the files (not the subfolders) of a folder whose name ends in ext.
bool CopyFiles(const fs::path& from, const fs::path& to, const wchar_t* ext) {
  std::error_code ec;
  fs::create_directories(to, ec);
  int n = 0;
  for (auto& e : fs::directory_iterator(from, ec)) {
    if (!e.is_regular_file() || ToLower(U8(e.path().extension())) != Narrow(ext)) continue;
    fs::copy_file(e.path(), to / e.path().filename(), fs::copy_options::overwrite_existing, ec);
    if (ec) return false;
    ++n;
  }
  return n > 0;
}

bool InstallKit() {
  std::error_code ec;
  const fs::path& kit = g_paths.kit;
  fs::path tmp = g_paths.tools / L"_kit_tmp";
  int count = (int)(sizeof(kKitFiles) / sizeof(kKitFiles[0]));

  // 1. Everything is downloaded and checked first.
  for (int i = 0; i < count; ++i)
    if (!FetchKitFile(kKitFiles[i], i + 1, count)) return false;

  fs::remove_all(kit, ec);
  fs::remove_all(tmp, ec);
  fs::create_directories(kit, ec);
  auto fail = [&](const char* pt, const char* en) {
    if (!g_cancel) SetMessage(true, L(pt, en));
    return false;
  };

  for (auto& f : kKitFiles) {
    if (g_cancel) return false;
    fs::path file = KitDownloads() / fs::path(Widen(f.name));
    std::string kind = f.kind;
    if (kind == "llvm") {
      // Only the compiler, the linker, the archiver, the resource and
      // manifest tools, and the compiler's own headers.
      const std::string top = kLlvmTop;
      const std::string inc = std::string("lib/clang/") + kLlvmClangMajor + "/include/";
      std::string err;
      bool ok = ExtractTarZst(file, kit / L"llvm", [&](const std::string& name) -> std::optional<fs::path> {
        if (name.rfind(top, 0) != 0) return std::nullopt;
        std::string rel = name.substr(top.size());
        if (rel == "bin/clang.exe" || rel == "bin/lld-link.exe" || rel == "bin/llvm-ar.exe" ||
            rel == "bin/llvm-rc.exe" || rel == "bin/llvm-mt.exe" || rel.rfind(inc, 0) == 0)
          return fs::path(Widen(rel));
        if (rel == "include/llvm/Support/LICENSE.TXT") return fs::path(L"LICENSE.TXT");
        return std::nullopt;
      }, err);
      if (!ok) {
        Log("LLVM: " + err);
        return fail("Falha ao descompactar o LLVM (veja os detalhes).", "Unpacking LLVM failed (see the details).");
      }
      // The C++ driver is the same program under another name.
      // (a hard link where the file system allows it, else a copy).
      fs::create_hard_link(kit / L"llvm/bin/clang.exe", kit / L"llvm/bin/clang++.exe", ec);
      if (ec) fs::copy_file(kit / L"llvm/bin/clang.exe", kit / L"llvm/bin/clang++.exe", fs::copy_options::overwrite_existing, ec);
    } else if (kind == "cmake") {
      SetStep(L("Descompactando o CMake", "Unpacking CMake"));
      fs::path t = tmp / L"cmake";
      if (!Unzip(file, t)) return fail("Falha ao descompactar o CMake.", "Unpacking CMake failed.");
      fs::path top = FirstSubdir(t);
      fs::remove_all(top / L"doc", ec);
      fs::remove_all(top / L"man", ec);
      fs::rename(top, kit / L"cmake", ec);
      if (ec) return fail("Falha ao instalar o CMake.", "Installing CMake failed.");
    } else if (kind == "ninja") {
      if (!Unzip(file, kit / L"ninja")) return fail("Falha ao descompactar o Ninja.", "Unpacking Ninja failed.");
    } else if (kind == "msvc" || kind == "redist") {
      SetStep(Format(L("Descompactando %s", "Unpacking %s"), f.name));
      fs::path t = tmp / fs::path(Widen(f.name)).stem();
      if (!Unzip(file, t)) return fail("Falha ao descompactar um pacote do Visual C++.", "Unpacking a Visual C++ package failed.");
      if (kind == "msvc") {
        // Contents\VC\Tools\MSVC\<version>\{include, lib\x64}
        fs::path ver = FirstSubdir(t / L"Contents/VC/Tools/MSVC");
        if (fs::exists(ver / L"include", ec) && !CopyTree(ver / L"include", kit / L"msvc/include"))
          return fail("Falha ao copiar os cabeçalhos do Visual C++.", "Copying the Visual C++ headers failed.");
        if (fs::exists(ver / L"lib/x64", ec)) CopyFiles(ver / L"lib/x64", kit / L"msvc/lib/x64", L".lib");
      } else {
        // Contents\VC\Redist\MSVC\<version>\x64\Microsoft.VC<nnn>.CRT\*.dll
        fs::path x64 = FirstSubdir(t / L"Contents/VC/Redist/MSVC") / L"x64";
        bool ok = false;
        for (auto& e : fs::directory_iterator(x64, ec)) {
          std::string n = U8(e.path().filename());
          if (n.rfind("Microsoft.VC", 0) == 0 && n.size() > 4 && n.substr(n.size() - 4) == ".CRT")
            ok = CopyFiles(e.path(), kit / L"redist", L".dll");
        }
        if (!ok) return fail("Falha ao copiar o runtime do Visual C++.", "Copying the Visual C++ runtime failed.");
      }
      fs::remove_all(t, ec);
    }
  }

  // Windows SDK: "msiexec /a" unpacks each .msi (its .cab files sit next to
  // it in the download folder) without installing anything.
  fs::path sdk_tmp = tmp / L"winsdk";
  int msi_i = 0, msi_n = 0;
  for (auto& f : kKitFiles)
    if (std::string(f.kind) == "sdkmsi") ++msi_n;
  for (auto& f : kKitFiles) {
    if (std::string(f.kind) != "sdkmsi") continue;
    if (g_cancel) return false;
    ++msi_i;
    SetStep(Format(L("Extraindo o Windows SDK (%d de %d)", "Extracting the Windows SDK (%d of %d)"), msi_i, msi_n),
            float(msi_i - 1) / float(msi_n));
    fs::path msi = KitDownloads() / fs::path(Widen(f.name));
    int rc = RunProcess(Quote(SystemDir() / L"msiexec.exe") + L" /a " + Quote(msi) + L" /quiet /qn TARGETDIR=" +
                            Quote(sdk_tmp),
                        g_paths.root, Log);
    if (rc != 0) {
      Log(Format("msiexec %s -> %d", f.name, rc));
      return fail("Falha ao extrair o Windows SDK (veja os detalhes).", "Extracting the Windows SDK failed (see the details).");
    }
  }
  fs::path kits = sdk_tmp / L"Windows Kits/10";
  std::wstring v = Widen(kWinSdkVersion);
  for (const wchar_t* d : {L"ucrt", L"um", L"shared", L"winrt", L"cppwinrt"})
    if (!CopyTree(kits / L"Include" / v / d, kit / L"winsdk/include" / d))
      return fail("Falha ao copiar os cabeçalhos do Windows SDK.", "Copying the Windows SDK headers failed.");
  for (const wchar_t* d : {L"ucrt", L"um"})
    if (!CopyTree(kits / L"Lib" / v / d / L"x64", kit / L"winsdk/lib" / d / L"x64"))
      return fail("Falha ao copiar as bibliotecas do Windows SDK.", "Copying the Windows SDK libraries failed.");

  fs::remove_all(tmp, ec);
  std::ofstream(kit / L"kit.txt") << kKitId << "\n";
  if (!KitComplete()) return fail("O kit de compilação ficou incompleto (veja os detalhes).", "The build kit is incomplete (see the details).");
  // The downloads are no longer needed.
  fs::remove_all(KitDownloads(), ec);
  Log("build kit ready: " + U8(kit));
  return true;
}

// The build's environment: only the kit (and Windows itself) on PATH, the
// kit's headers and libraries in INCLUDE and LIB, nothing from a Visual
// Studio or another compiler the player may have installed.
std::wstring KitEnvironment() {
  struct Var {
    std::wstring name, value;
  };
  std::vector<Var> vars;
  wchar_t* block = GetEnvironmentStringsW();
  for (wchar_t* p = block; *p; p += wcslen(p) + 1) {
    std::wstring kv = p;
    size_t eq = kv.find(L'=', 1);
    if (eq == std::wstring::npos) continue;
    vars.push_back({kv.substr(0, eq), kv.substr(eq + 1)});
  }
  FreeEnvironmentStringsW(block);
  auto lower = [](std::wstring s) {
    for (auto& c : s) c = towlower(c);
    return s;
  };
  const wchar_t* drop[] = {L"path", L"include", L"lib", L"libpath", L"cc", L"cxx", L"cflags", L"cxxflags",
                           L"ldflags", L"cmake_generator", L"cmake_toolchain_file", L"cmake_prefix_path",
                           L"vsinstalldir", L"vcinstalldir", L"vctoolsinstalldir", L"windowssdkdir",
                           L"ucrtversion", L"universalcrtsdkdir"};
  std::erase_if(vars, [&](const Var& v) {
    std::wstring n = lower(v.name);
    for (auto* d : drop)
      if (n == d) return true;
    return false;
  });
  const fs::path& k = g_paths.kit;
  std::wstring sys = SystemDir().native();
  std::wstring win = fs::path(sys).parent_path().native();
  vars.push_back({L"PATH", (k / L"llvm\\bin").native() + L";" + (k / L"cmake\\bin").native() + L";" +
                               (k / L"ninja").native() + L";" + sys + L";" + win + L";" + sys + L"\\Wbem"});
  std::wstring inc;
  inc += (k / L"msvc\\include").native();
  for (const wchar_t* d : {L"ucrt", L"um", L"shared", L"winrt", L"cppwinrt"})
    inc += L";" + (k / L"winsdk\\include" / d).native();
  vars.push_back({L"INCLUDE", inc});
  vars.push_back({L"LIB", (k / L"msvc\\lib\\x64").native() + L";" + (k / L"winsdk\\lib\\ucrt\\x64").native() + L";" +
                              (k / L"winsdk\\lib\\um\\x64").native()});
  std::sort(vars.begin(), vars.end(), [&](const Var& a, const Var& b) { return lower(a.name) < lower(b.name); });
  std::wstring env;
  for (auto& v : vars) {
    env += v.name + L"=" + v.value;
    env.push_back(L'\0');
  }
  env.push_back(L'\0');
  return env;
}

// ---------------------------------------------------------------------------
// Build status.

// The port's sources by SHA-256, one "<sha256> <path>" line each, kept in
// recomp\out\build\win-amd64\sources.sha256 after every build. An update
// unpacked over the folder may bring sources older than the build, so their
// times alone cannot tell that they changed.
fs::path SourceStampPath() { return g_paths.build_dir / L"sources.sha256"; }

std::vector<std::string> SourceStamp() {
  std::vector<fs::path> files;
  std::error_code ec;
  for (auto* f : {L"CMakeLists.txt", L"CMakePresets.json", L"marsrover_manifest.toml"})
    files.push_back(g_paths.recomp / f);
  for (auto& dir : {g_paths.recomp / L"src", g_paths.recomp / L"third_party"})
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec))
      if (it->is_regular_file()) files.push_back(it->path());
  std::sort(files.begin(), files.end());
  std::vector<std::string> lines;
  for (auto& f : files) {
    std::string hex;
    if (!Sha256File(f, hex, nullptr)) hex = "missing";
    std::string rel = U8(f.lexically_relative(g_paths.recomp));
    std::replace(rel.begin(), rel.end(), '\\', '/');
    lines.push_back(hex + " " + rel);
  }
  return lines;
}

// The stamp of the last build; empty when there is none (built before stamps).
std::vector<std::string> ReadSourceStamp() {
  std::vector<std::string> lines;
  std::ifstream in(SourceStampPath());
  for (std::string l; std::getline(in, l);)
    if (!l.empty()) lines.push_back(l);
  return lines;
}

void WriteSourceStamp() {
  std::ofstream out(SourceStampPath(), std::ios::binary | std::ios::trunc);
  for (auto& l : SourceStamp()) out << l << "\n";
}

// Before a build: the sources that differ from the last build's get the
// current time, so Ninja (and CMake, for CMakeLists.txt) rebuild them.
void TouchChangedSources() {
  std::vector<std::string> old = ReadSourceStamp(), now = SourceStamp();
  if (old.empty() || old == now) return;
  std::error_code ec;
  const auto t = fs::file_time_type::clock::now();
  auto path_of = [](const std::string& l) { return l.substr(l.find(' ') + 1); };
  std::vector<std::string> now_paths;
  for (auto& l : now) {
    now_paths.push_back(path_of(l));
    if (std::find(old.begin(), old.end(), l) == old.end()) {
      Log("changed since the last build: " + path_of(l));
      fs::last_write_time(g_paths.recomp / fs::path(Widen(path_of(l))), t, ec);
    }
  }
  for (auto& l : old)
    if (std::find(now_paths.begin(), now_paths.end(), path_of(l)) == now_paths.end())
      fs::last_write_time(g_paths.recomp / L"CMakeLists.txt", t, ec);  // a file went away
}

void DetectBuild(Status& st) {
  std::error_code ec;
  st.built = fs::exists(g_paths.exe, ec);
  st.stale = false;
  st.built_when.clear();
  if (!st.built) return;
  auto exe_time = fs::last_write_time(g_paths.exe, ec);
  auto newer = [&](const fs::path& p) {
    std::error_code e2;
    return fs::last_write_time(p, e2) > exe_time && !e2;
  };
  for (auto* f : {L"CMakeLists.txt", L"CMakePresets.json", L"marsrover_manifest.toml"})
    if (newer(g_paths.recomp / f)) st.stale = true;
  for (auto& dir : {g_paths.recomp / L"src", g_paths.recomp / L"third_party"})
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec))
      if (it->is_regular_file() && newer(it->path())) st.stale = true;
  if (!st.stale) {
    std::vector<std::string> stamp = ReadSourceStamp();
    if (!stamp.empty() && stamp != SourceStamp()) st.stale = true;
  }
  auto sys = std::chrono::clock_cast<std::chrono::system_clock>(exe_time);
  std::time_t t = std::chrono::system_clock::to_time_t(sys);
  std::tm tm{};
  localtime_s(&tm, &t);
  char buf[64];
  std::strftime(buf, sizeof(buf), "%d/%m/%Y %H:%M", &tm);
  st.built_when = buf;
}

void DetectMisc(Status& st) {
  std::error_code ec;
  st.sdk = SdkPresent();
  st.kinect_runtime = fs::exists(SystemDir() / L"Kinect10.dll", ec);
  ULARGE_INTEGER free{};
  if (GetDiskFreeSpaceExW(g_paths.root.c_str(), &free, nullptr, nullptr)) st.free_bytes = free.QuadPart;
}

void UpdateGameStatus(GameState s, const std::string& detail) {
  std::lock_guard lk(g_mutex);
  g_status.game = s;
  g_status.game_detail = detail;
}

void RefreshTools() {
  Status st;
  {
    std::lock_guard lk(g_mutex);
    st = g_status;
  }
  st.kit = KitComplete();
  st.kit_download = st.kit ? 0 : KitTotalBytes();
  st.checked = true;
  DetectBuild(st);
  DetectMisc(st);
  std::lock_guard lk(g_mutex);
  g_status.checked = st.checked;
  g_status.kit = st.kit;
  g_status.kit_download = st.kit_download;
  g_status.sdk = st.sdk;
  g_status.built = st.built;
  g_status.stale = st.stale;
  g_status.built_when = st.built_when;
  g_status.kinect_runtime = st.kinect_runtime;
  g_status.free_bytes = st.free_bytes;
}

void RefreshGame(bool force_hash) {
  std::string detail;
  GameState s = QuickCheckGame(g_paths.extracted, detail);
  if (s == GameState::Ok && (force_hash || IniGet("game_verified") != VerifiedKey())) {
    UpdateGameStatus(GameState::Checking, "");
    s = FullVerify(g_paths.extracted, detail);
    if (s == GameState::Ok) IniSet("game_verified", VerifiedKey());
  }
  if (s != GameState::Ok && s != GameState::Unknown) IniSet("game_verified", "");
  UpdateGameStatus(s, detail);
}

}  // namespace

// ---------------------------------------------------------------------------

bool InitPaths() {
  wchar_t buf[MAX_PATH * 2];
  GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
  Paths& p = g_paths;
  p.root = fs::path(buf).parent_path();
  p.extracted = p.root / L"extracted";
  p.recomp = p.root / L"recomp";
  p.tools = p.root / L"tools";
  p.downloads = p.tools / L"_downloads";
  p.sdk = p.tools / L"rexglue-sdk" / L"win-amd64";
  p.rexglue = p.sdk / L"bin" / L"rexglue.exe";
  p.kit = p.tools / L"toolchain";
  p.build_dir = p.recomp / L"out" / L"build" / L"win-amd64";
  p.exe = p.build_dir / L"Release" / L"marsrover.exe";
  p.logs = p.root / L"logs";
  p.ini = p.root / L"launcher.ini";
  std::error_code ec;
  return fs::exists(p.recomp / L"CMakeLists.txt", ec);
}

std::string IniGet(const char* key, const char* def) {
  wchar_t buf[1024];
  GetPrivateProfileStringW(L"launcher", Widen(key).c_str(), Widen(def).c_str(), buf, 1024,
                           g_paths.ini.c_str());
  return Narrow(buf);
}

void IniSet(const char* key, const std::string& value) {
  WritePrivateProfileStringW(L"launcher", Widen(key).c_str(), Widen(value).c_str(), g_paths.ini.c_str());
}

void Log(const std::string& line) {
  std::lock_guard lk(g_mutex);
  if (!g_logfile.is_open()) {
    std::error_code ec;
    fs::create_directories(g_paths.logs, ec);
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &t);
    char name[64];
    std::strftime(name, sizeof(name), "launcher-%Y%m%d-%H%M%S.log", &tm);
    g_logfile.open(g_paths.logs / name, std::ios::binary);
  }
  g_logfile << line << "\r\n";
  g_logfile.flush();
  if (g_console) ConsoleWrite(line);
  g_log.push_back(line);
  if (g_log.size() > 4000) g_log.erase(g_log.begin(), g_log.begin() + 1000);
}

void SetFraction(float fraction) {
  std::lock_guard lk(g_mutex);
  g_progress.fraction = fraction;
}

void SetStep(const std::string& step, float fraction) {
  std::lock_guard lk(g_mutex);
  g_progress.step = step;
  g_progress.fraction = fraction;
}

void StartTask(const std::string& name, std::function<void()> fn) {
  if (g_busy.exchange(true)) return;
  g_cancel = false;
  {
    std::lock_guard lk(g_mutex);
    g_progress = {name, "", -1, 0};
    g_message = {};
  }
  Log("== " + name);
  std::thread([fn] {
    try {
      fn();
    } catch (const std::exception& e) {
      SetMessage(true, e.what());
    }
    if (g_cancel) SetMessage(true, L("Cancelado.", "Cancelled."));
    {
      std::lock_guard lk(g_mutex);
      g_progress = {};
    }
    g_busy = false;
  }).detach();
}

void TaskRefresh(bool hash_game) {
  SetStep(L("Verificando ferramentas", "Checking tools"));
  RefreshTools();
  SetStep(L("Verificando a cópia do jogo", "Checking the game copy"));
  RefreshGame(hash_game);
  if (hash_game) {
    std::lock_guard lk(g_mutex);
    if (g_status.game == GameState::Ok)
      g_message = {false, L("A cópia do jogo confere com a versão suportada.",
                            "The game copy matches the supported release.")};
  }
}

bool ImportGame(const fs::path& picked) {
  std::error_code ec;
  fs::path import_tmp = g_paths.tools / L"_import";
  fs::path source = picked;
  struct Cleanup {
    fs::path dir;
    ~Cleanup() {
      std::error_code e;
      fs::remove_all(dir, e);
    }
  } cleanup{import_tmp};

  // 1. A .zip is unpacked first (Windows' own tar.exe reads zip archives).
  if (ToLower(U8(source.extension())) == ".zip") {
    SetStep(L("Descompactando o .zip", "Unpacking the .zip"));
    fs::remove_all(import_tmp, ec);
    fs::create_directories(import_tmp, ec);
    int rc = RunProcess(Quote(SystemDir() / L"tar.exe") + L" -xf " + Quote(source) + L" -C " + Quote(import_tmp),
                        g_paths.root, Log);
    if (rc != 0) {
      g_input_rejected = rc != kRunCancelled;
      if (rc != kRunCancelled)
        SetMessage(true, L("Não foi possível descompactar o .zip (veja os detalhes).",
                           "Could not unpack the .zip (see the details)."));
      return false;
    }
    source = import_tmp;
  }

  // 2. What is it?
  fs::path extracted, god;
  if (fs::is_regular_file(source, ec)) {
    if (ToLower(U8(source.filename())) == "default.xex") extracted = source.parent_path();
    else if (IsGodHeader(source)) god = source;
  } else if (fs::is_directory(source, ec)) {
    SetStep(L("Procurando o jogo", "Looking for the game"));
    FindGame(source, extracted, god);
  }
  if (extracted.empty() && god.empty()) {
    g_input_rejected = true;
    SetMessage(true, L("Não encontrei o jogo aí. Escolha a pasta do pacote GOD (58480836), o .zip dele "
                       "ou uma pasta com o default.xex.",
                       "No game found there. Pick the GOD package folder (58480836), its .zip or a "
                       "folder holding default.xex."));
    return false;
  }

  // Already our own extracted folder: only check it.
  if (!extracted.empty() && fs::equivalent(extracted, g_paths.extracted, ec)) {
    TaskRefresh(true);
    std::lock_guard lk(g_mutex);
    return g_status.game == GameState::Ok;
  }

  // 3. Unpack or copy into extracted.new, check it, then swap it in.
  fs::path target = g_paths.root / L"extracted.new";
  fs::remove_all(target, ec);
  if (!god.empty()) {
    Log("GOD package: " + U8(god));
    if (!EnsureSdk()) return false;  // the SDK's "rexglue vfs dump" unpacks it
    SetStep(L("Extraindo o pacote GOD", "Extracting the GOD package"));
    int rc = RunProcess(Quote(g_paths.rexglue) + L" vfs dump " + Quote(god) + L" " + Quote(target), g_paths.root, Log);
    if (rc != 0) {
      fs::remove_all(target, ec);
      g_input_rejected = rc != kRunCancelled;
      if (rc != kRunCancelled)
        SetMessage(true, L("Falha ao extrair o pacote GOD (veja os detalhes).",
                           "Extracting the GOD package failed (see the details)."));
      return false;
    }
  } else {
    Log("extracted game: " + U8(extracted));
    {
      std::lock_guard lk(g_mutex);
      g_progress.bytes_total = GameTotalBytes();
    }
    g_bytes_done = 0;
    for (auto& f : kGameFiles) {
      if (g_cancel) break;
      fs::path rel = Widen(f.path);
      SetStep(Format(L("Copiando %s", "Copying %s"), f.path));
      fs::create_directories((target / rel).parent_path(), ec);
      if (!fs::copy_file(extracted / rel, target / rel, fs::copy_options::overwrite_existing, ec)) {
        fs::remove_all(target, ec);
        g_input_rejected = true;
        SetMessage(true, Format(L("Falta o arquivo %s na pasta escolhida.",
                                  "The picked folder lacks %s."), f.path));
        return false;
      }
      g_bytes_done += f.size;
    }
    {
      std::lock_guard lk(g_mutex);
      g_progress.bytes_total = 0;
    }
    if (g_cancel) {
      fs::remove_all(target, ec);
      return false;
    }
  }

  std::string detail;
  GameState s = QuickCheckGame(target, detail);
  if (s == GameState::Ok) s = FullVerify(target, detail);
  if (s != GameState::Ok) {
    fs::remove_all(target, ec);
    if (s == GameState::Unknown) return false;  // cancelled
    g_input_rejected = true;
    SetMessage(true, std::string(L("Esta cópia não é a versão suportada do Mars Rover Landing: ",
                                   "This copy is not the supported release of Mars Rover Landing: ")) +
                         detail);
    return false;
  }

  SetStep(L("Instalando os arquivos do jogo", "Installing the game files"));
  fs::path old = g_paths.root / L"extracted.old";
  fs::remove_all(old, ec);
  if (fs::exists(g_paths.extracted, ec)) fs::rename(g_paths.extracted, old, ec);
  if (ec) {
    SetMessage(true, L("Não foi possível substituir a pasta extracted (algum arquivo aberto?).",
                       "Could not replace the extracted folder (a file still open?)."));
    fs::remove_all(target, ec);
    return false;
  }
  fs::rename(target, g_paths.extracted, ec);
  fs::remove_all(old, ec);
  IniSet("game_verified", VerifiedKey());
  UpdateGameStatus(GameState::Ok, "");
  RefreshTools();
  SetMessage(false, L("Jogo importado e conferido.", "Game imported and checked."));
  return true;
}

bool BuildGame();

void TaskImport(const fs::path& picked) { ImportGame(picked); }
void TaskBuild() { BuildGame(); }

std::atomic<int> g_stage{0};

// Everything up to "ready to play", in one go: import (when a copy was
// picked), the build kit and the SDK, and the build. Each part is skipped
// when it is already done, so the same task also resumes an interrupted setup.
void TaskSetup(const fs::path& source) {
  g_stage = 0;
  if (!source.empty()) {
    if (!ImportGame(source)) return;
  } else {
    std::lock_guard lk(g_mutex);
    if (g_status.game != GameState::Ok) {
      g_message = {true, L("Escolha a sua cópia do jogo.", "Pick your copy of the game.")};
      return;
    }
  }
  g_stage = 1;
  if (!EnsureSdk()) return;
  if (!KitComplete() && !InstallKit()) {
    RefreshTools();
    return;
  }
  RefreshTools();
  g_stage = 2;
  bool need_build;
  {
    std::lock_guard lk(g_mutex);
    need_build = !g_status.built || g_status.stale;
  }
  if (need_build && !BuildGame()) return;
  g_stage = 3;
  SetMessage(false, L("Tudo pronto! Clique em JOGAR.", "All set! Click PLAY."));
}

void TaskBuildAndPlay() {
  if (!BuildGame()) return;
  std::string err;
  if (LaunchGame(err)) g_play_started = true;
  else SetMessage(true, err);
}

void TaskInstallTools() {
  if (IniGet("msvc_license_accepted") != "1") {
    SetMessage(true, L("Aceite a licença das bibliotecas da Microsoft para continuar.",
                       "Accept the license of Microsoft's libraries to continue."));
    return;
  }
  if (!EnsureSdk()) return;
  if (!KitComplete() && !InstallKit()) {
    RefreshTools();
    return;
  }
  RefreshTools();
  SetMessage(false, L("Ferramentas prontas.", "Tools ready."));
}

bool BuildGame() {
  Status st;
  {
    std::lock_guard lk(g_mutex);
    st = g_status;
  }
  if (st.game != GameState::Ok || !st.kit || !st.sdk) {
    SetMessage(true, L("Faltam passos anteriores.", "Earlier steps are missing."));
    return false;
  }
  std::error_code ec;
  // Saves set aside by a clean start (below) go back, also after a run that
  // was stopped half way.
  auto restore_user = [&] {
    fs::path user = g_paths.exe.parent_path() / L"user";
    fs::path kept = g_paths.build_dir.parent_path() / L"user.keep";
    if (fs::exists(kept, ec) && !fs::exists(user, ec)) {
      fs::create_directories(user.parent_path(), ec);
      fs::rename(kept, user, ec);
    }
  };
  restore_user();

  // Start clean when the build tree was configured from another folder (the
  // starter was moved or renamed: stale absolute paths) or with another
  // compiler (an older kit, or a Visual Studio build of the developers).
  {
    std::ifstream cache(g_paths.build_dir / L"CMakeCache.txt");
    std::string line, home;
    while (std::getline(cache, line))
      if (line.rfind("CMAKE_HOME_DIRECTORY:INTERNAL=", 0) == 0) home = line.substr(30);
    cache.close();  // open, it kept the build tree from being removed below
    bool other_folder = !home.empty() && !fs::equivalent(fs::path(Widen(home)), g_paths.recomp, ec);
    bool other_kit = !home.empty() && IniGet("build_kit") != kKitId;
    if (other_folder || other_kit) {
      Log(other_folder ? "build tree from another folder (" + home + "): starting clean"
                       : std::string("build tree from another compiler: starting clean"));
      // The player's settings live next to marsrover.exe: keep them.
      fs::path toml = g_paths.exe.parent_path() / L"marsrover.toml";
      std::string saved;
      {
        std::ifstream in(toml, std::ios::binary);
        saved.assign(std::istreambuf_iterator<char>(in), {});
      }
      // So do their saves (user\, next to it): moved aside and back.
      fs::path user = g_paths.exe.parent_path() / L"user";
      fs::path kept = g_paths.build_dir.parent_path() / L"user.keep";
      if (fs::exists(user, ec) && !fs::exists(kept, ec)) fs::rename(user, kept, ec);
      if (ec) {
        SetMessage(true, L("Não foi possível guardar a pasta user (algum arquivo aberto?).",
                           "Could not set the user folder aside (a file still open?)."));
        return false;
      }
      fs::remove_all(g_paths.build_dir, ec);
      if (ec) Log("could not remove the build tree: " + ec.message());
      if (!saved.empty()) {
        fs::create_directories(toml.parent_path(), ec);
        std::ofstream(toml, std::ios::binary) << saved;
      }
      if (other_folder) fs::remove_all(g_paths.recomp / L"generated", ec);
      restore_user();
    }
  }
  TouchChangedSources();

  std::wstring env = KitEnvironment();
  fs::path cmake = g_paths.kit / L"cmake/bin/cmake.exe";
  std::string sdk = U8(g_paths.sdk);
  std::replace(sdk.begin(), sdk.end(), '\\', '/');

  SetStep(L("Configurando (CMake)", "Configuring (CMake)"));
  int rc = RunProcess(Quote(cmake) + L" --preset win-amd64 \"-DCMAKE_PREFIX_PATH=" + Widen(sdk) +
                          L"\" -DCMAKE_RC_COMPILER=llvm-rc -DCMAKE_MT=llvm-mt",
                      g_paths.recomp, Log, true, &env);
  if (rc != 0) {
    if (rc != kRunCancelled)
      SetMessage(true, L("A configuração do CMake falhou (veja os detalhes).", "CMake configure failed (see the details)."));
    return false;
  }
  IniSet("build_kit", kKitId);

  SetStep(L("Traduzindo o código do jogo e compilando (alguns minutos)",
            "Translating the game code and compiling (a few minutes)"));
  auto t0 = std::chrono::steady_clock::now();
  rc = RunProcess(Quote(cmake) + L" --build --preset win-amd64-release", g_paths.recomp,
                  [&](const std::string& l) {
                    Log(l);
                    int n = 0, total = 0;
                    if (sscanf_s(l.c_str(), "[%d/%d]", &n, &total) == 2 && total > 0) {
                      std::string what = l.find("Generating") != std::string::npos
                                             ? L("Traduzindo o código do jogo (rexglue codegen)",
                                                 "Translating the game code (rexglue codegen)")
                                             : Format(L("Compilando %d de %d", "Compiling %d of %d"), n, total);
                      SetStep(what, float(n) / float(total));
                    }
                  },
                  true, &env);
  auto secs = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - t0).count();
  if (rc == 0) {
    // The game needs the VC++ runtime; ship it next to the executable, so a
    // PC without the VC++ Redistributable runs it too.
    if (!CopyFiles(g_paths.kit / L"redist", g_paths.exe.parent_path(), L".dll"))
      Log("warning: could not copy the VC++ runtime DLLs");
    WriteSourceStamp();
  }
  RefreshTools();
  if (rc != 0) {
    if (rc != kRunCancelled)
      SetMessage(true, L("O build falhou (veja os detalhes e o log em logs\\).",
                         "The build failed (see the details and the log in logs\\)."));
    return false;
  }
  SetMessage(false, Format(L("Build pronto em %lld min %02lld s.", "Build done in %lld min %02lld s."),
                           (long long)(secs / 60), (long long)(secs % 60)));
  return true;
}

bool LaunchGame(std::string& error, int* wait_exit) {
  std::error_code ec;
  if (!fs::exists(g_paths.exe, ec)) {
    error = L("O jogo ainda não foi compilado.", "The game is not built yet.");
    return false;
  }
  std::wstring cl = L"\"" + g_paths.exe.native() + L"\" \"--title.game_root=" + g_paths.extracted.native() + L"\"";
  STARTUPINFOW si{sizeof(si)};
  PROCESS_INFORMATION pi{};
  std::wstring dir = g_paths.exe.parent_path().native();
  if (!CreateProcessW(nullptr, cl.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) {
    error = Format(L("Não foi possível abrir o jogo (erro %lu).", "Could not start the game (error %lu)."),
                   GetLastError());
    return false;
  }
  CloseHandle(pi.hThread);
  Log("game started: " + Narrow(cl));
  if (wait_exit) {  // --play --wait: the launcher lasts as long as the game
    DWORD code = 0;
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    *wait_exit = int(code);
  }
  CloseHandle(pi.hProcess);
  return true;
}
