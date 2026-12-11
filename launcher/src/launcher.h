// Mars Rover Landing PC launcher (step 6.8): shared declarations.
//
// The launcher turns the player's own copy of the game into a native build:
//   1. Import: a GOD folder, a .zip holding one, or an extracted folder ->
//      extracted\ (the GOD is unpacked by "rexglue vfs dump"), checked file by
//      file against game_files.inc (sizes and SHA-256).
//   2. Tools: a portable build kit unpacked into tools\ (nothing is installed
//      in Windows, no admin): LLVM/Clang, CMake, Ninja, the MSVC C/C++ runtime
//      headers and libraries and the Windows SDK headers and libraries (both
//      fetched from Microsoft's Visual Studio package catalog), and the
//      ReXGlue SDK 0.13.1. Every download is pinned by URL and SHA-256
//      (toolchain.inc, written by scripts/gen_toolchain.py).
//   3. Build: cmake configure + build of recomp\ with that kit (the SDK's
//      CMake runs the codegen of extracted\default.xex as part of the build);
//      the VC++ runtime DLLs are copied next to marsrover.exe.
//   4. Play: recomp\out\build\win-amd64\Release\marsrover.exe.
// Nothing of the game ships with the launcher or the repository.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

// ---------------------------------------------------------------------------
// Texts (Portuguese / English). L("pt", "en") picks one at run time.
extern std::atomic<bool> g_pt;
inline const char* L(const char* pt, const char* en) { return g_pt ? pt : en; }

// ---------------------------------------------------------------------------
// Utilities (util.cpp).
std::wstring Widen(std::string_view s);
std::string Narrow(std::wstring_view s);
std::string U8(const fs::path& p);
std::string Format(const char* fmt, ...);
std::string HumanBytes(uint64_t bytes);
std::string ToLower(std::string s);

using LineFn = std::function<void(const std::string&)>;
// Runs a command line, sending each output line (stdout and stderr) to on_line.
// Returns the exit code, kRunFailed when it could not start, kRunCancelled
// when g_cancel stopped it. in_job: the process (and its children) die with the
// launcher and on cancel; the game itself is never started that way.
constexpr int kRunFailed = -100000;
constexpr int kRunCancelled = -100001;
// env: a full environment block (KEY=VALUE, NUL-separated, double NUL at the end), or null to inherit.
int RunProcess(const std::wstring& cmdline, const fs::path& cwd, const LineFn& on_line,
               bool in_job = true, const std::wstring* env = nullptr);

// Streams a .tar.zst; filter maps an entry name to the path to write it to
// (relative to dest), or nullopt to skip it.
using TarFilter = std::function<std::optional<fs::path>(const std::string& name)>;
bool ExtractTarZst(const fs::path& archive, const fs::path& dest, const TarFilter& filter, std::string& error);

bool Sha256File(const fs::path& file, std::string& hex, std::atomic<uint64_t>* bytes_done);
bool Download(const std::wstring& url, const fs::path& dest, uint64_t expected_size,
              std::string& error);

void InitJob();
void KillJob();

// ---------------------------------------------------------------------------
// Shared state between the UI thread and the worker (tasks.cpp).
enum class GameState { Unknown, Missing, Checking, Ok, Bad };

struct Status {
  GameState game = GameState::Unknown;
  std::string game_detail;
  bool checked = false;  // first refresh done
  bool kit = false;      // portable build kit unpacked and complete
  bool sdk = false;      // ReXGlue SDK
  uint64_t kit_download = 0;  // bytes still to download for the kit
  bool built = false;
  bool stale = false;  // port sources newer than marsrover.exe
  std::string built_when;
  bool kinect_runtime = false;
  uint64_t free_bytes = 0;
};

struct Progress {
  std::string task;     // what runs now ("" = idle)
  std::string step;     // current sub-step
  float fraction = -1;  // 0..1, or < 0 for "busy" without a known amount
  uint64_t bytes_total = 0;  // when set, fraction = g_bytes_done / bytes_total
};

extern std::mutex g_mutex;  // guards g_status, g_progress, g_log, g_message
extern Status g_status;
extern Progress g_progress;
extern std::vector<std::string> g_log;  // last lines shown in the window
struct Message {
  bool error = false;
  std::string text;
};
extern Message g_message;  // result of the last task, shown under the steps
extern std::atomic<bool> g_busy;
extern std::atomic<bool> g_cancel;
extern std::atomic<uint64_t> g_bytes_done;  // progress of hashing and copies

// Paths, relative to the launcher's own folder (the root of the starter zip).
struct Paths {
  fs::path root, extracted, recomp, tools, downloads, sdk, rexglue, kit, build_dir, exe, logs, ini;
};
extern Paths g_paths;
bool InitPaths();  // false when recomp\CMakeLists.txt is missing

void Log(const std::string& line);  // window + log file
void SetStep(const std::string& step, float fraction = -1);
void SetFraction(float fraction);  // keeps the step text

// Tasks: each one runs on the worker thread; the UI starts at most one.
void StartTask(const std::string& name, std::function<void()> fn);
void TaskRefresh(bool hash_game);
void TaskImport(const fs::path& source);
void TaskInstallTools();
void TaskBuild();
void TaskSetup(const fs::path& source);  // import + kit + build, each only if needed
void TaskBuildAndPlay();
extern std::atomic<int> g_stage;          // TaskSetup: 0 import, 1 tools, 2 build, 3 done
extern std::atomic<bool> g_play_started;  // TaskBuildAndPlay started the game

// gamesettings.cpp: the game's marsrover.toml, edited before playing.
void DrawGameSettings(bool kinect_runtime);
bool SetGameSettingArg(const std::string& arg);  // "table.key=value"
// wait_exit: wait for the game to close and give its exit code (--play --wait).
bool LaunchGame(std::string& error, int* wait_exit = nullptr);

// prepare.cpp: RecompLauncher's setup step (--prepare): the whole setup with
// no window, "progress <0..1> <text>" lines and the log on stdout.
int RunPrepare(const fs::path& game, bool accept_license);
void ConsoleWrite(const std::string& line);  // one line to stdout (UTF-8)
extern std::atomic<bool> g_console;          // Log() also writes to stdout
extern std::atomic<bool> g_input_rejected;   // the picked copy was refused

// Settings (launcher.ini next to the launcher).
std::string IniGet(const char* key, const char* def = "");
void IniSet(const char* key, const std::string& value);
