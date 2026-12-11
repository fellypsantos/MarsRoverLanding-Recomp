// Mars Rover Landing PC launcher: the setup step for RecompLauncher.
//
//   "Mars Rover Launcher.exe" --prepare [--game=<copy>] [--accept-license]
//
// Runs the same setup as picking the game in the window (import and check the
// copy, the build kit, the build), with no window and no questions. It prints
// "progress <0..1> <text>" lines and the log on stdout, in UTF-8, and ends with
// the reason when it fails. Exit codes: 0 ready, 1 failed, 2 the copy is wrong
// or missing ("wrong-input game <reason>" before it), 3 the license of the
// build kit was not accepted. When the game is already built from the current
// sources it prints "progress 1 Already built" and exits with 0 at once.
//
// The copy is unpacked into extracted\ and kept there, so a later run (a new
// release of the port) builds again without it. Without --prepare nothing here
// runs: the launcher behaves as before.

#include "launcher.h"

#include <algorithm>
#include <cmath>
#include <thread>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace {

std::mutex g_out_mutex;
HANDLE g_out = nullptr;
bool g_out_opened = false;
bool g_out_is_console = false;

// The launcher is a window program: stdout is the pipe RecompLauncher gives
// it, or, from a terminal, the parent's console.
void OpenOut() {
  g_out_opened = true;
  g_out = GetStdHandle(STD_OUTPUT_HANDLE);
  if ((!g_out || g_out == INVALID_HANDLE_VALUE) && AttachConsole(ATTACH_PARENT_PROCESS))
    g_out = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                        nullptr);
  if (g_out == INVALID_HANDLE_VALUE) g_out = nullptr;
  DWORD mode = 0;
  g_out_is_console = g_out && GetConsoleMode(g_out, &mode);
  if (g_out_is_console) SetConsoleOutputCP(CP_UTF8);
}

// A leftover of a run that was stopped half way (the launcher ends the whole
// process tree on cancel): put the game back or throw the half copy away.
void CleanLeftovers() {
  std::error_code ec;
  fs::path old = g_paths.root / L"extracted.old";
  if (fs::exists(old, ec)) {
    if (!fs::exists(g_paths.extracted, ec)) fs::rename(old, g_paths.extracted, ec);
    else fs::remove_all(old, ec);
  }
  fs::remove_all(g_paths.root / L"extracted.new", ec);
  fs::remove_all(g_paths.tools / L"_import", ec);
}

Status Snapshot() {
  std::lock_guard lk(g_mutex);
  return g_status;
}

// The setup's three stages as one bar: checking the copy, the build kit
// (mostly downloads) and the build (the longest).
void PrintProgress(std::atomic<bool>& done) {
  static const float kStart[] = {0.0f, 0.10f, 0.40f, 1.0f};
  std::string last_text;
  float last = -1;
  while (!done) {
    Progress pr;
    {
      std::lock_guard lk(g_mutex);
      pr = g_progress;
    }
    int stage = std::clamp(g_stage.load(), 0, 3);
    float f = pr.bytes_total ? float(double(g_bytes_done.load()) / double(pr.bytes_total)) : pr.fraction;
    float lo = kStart[stage], hi = kStart[std::min(stage + 1, 3)];
    float overall = lo + (f >= 0 ? std::clamp(f, 0.0f, 1.0f) : 0.0f) * (hi - lo);
    overall = std::max(overall, last);  // the codegen's own [n/total] lines would move it back
    std::string text = pr.step.empty() ? pr.task : pr.step;
    if (!text.empty() && (text != last_text || std::fabs(overall - last) >= 0.005f)) {
      ConsoleWrite(Format("progress %.3f %s", overall, text.c_str()));
      last_text = text;
      last = overall;
    }
    for (int i = 0; i < 5 && !done; ++i) Sleep(100);
  }
}

}  // namespace

void ConsoleWrite(const std::string& line) {
  std::lock_guard lk(g_out_mutex);
  if (!g_out_opened) OpenOut();
  if (!g_out) return;
  std::string l = line + (g_out_is_console ? "\r\n" : "\n");
  DWORD written = 0;
  WriteFile(g_out, l.data(), DWORD(l.size()), &written, nullptr);
}

int RunPrepare(const fs::path& game, bool accept_license) {
  g_console = true;
  InitJob();  // what the step starts ends with it
  if (accept_license) IniSet("msvc_license_accepted", "1");
  Log("Mars Rover Landing launcher, setup step (--prepare), folder " + U8(g_paths.root));
  CleanLeftovers();

  ConsoleWrite(std::string("progress 0 ") + L("Verificando o que já está pronto", "Checking what is already there"));
  TaskRefresh(false);
  Status st = Snapshot();
  if (st.game == GameState::Ok && st.kit && st.sdk && st.built && !st.stale) {
    ConsoleWrite("progress 1 Already built");
    return 0;
  }

  fs::path source;
  if (st.game != GameState::Ok) {
    if (game.empty()) {
      ConsoleWrite(std::string("wrong-input game ") +
                   L("Escolha a sua cópia do Mars Rover Landing (o pacote Games on Demand 58480836).",
                     "Pick your copy of Mars Rover Landing (the Games on Demand package 58480836)."));
      return 2;
    }
    source = game;
  } else if (!game.empty()) {
    Log("the copy in extracted\\ is already checked; it is not imported again");
  }

  if (!st.kit && IniGet("msvc_license_accepted") != "1") {
    ConsoleWrite(L("O kit de compilação baixa as bibliotecas do Visual C++ e do Windows SDK da Microsoft. Aceite a "
                   "licença das Ferramentas de Build do Visual Studio (--accept-license) e tente de novo.",
                   "The build kit downloads Microsoft's Visual C++ and Windows SDK libraries. Accept the Visual "
                   "Studio Build Tools license (--accept-license) and try again."));
    return 3;
  }

  std::atomic<bool> done{false};
  std::thread printer([&] { PrintProgress(done); });
  try {
    TaskSetup(source);
  } catch (const std::exception& e) {
    std::lock_guard lk(g_mutex);
    g_message = {true, e.what()};
  }
  done = true;
  printer.join();

  if (g_stage == 3) {
    ConsoleWrite(std::string("progress 1 ") + L("Pronto para jogar", "Ready to play"));
    return 0;
  }
  Message msg;
  {
    std::lock_guard lk(g_mutex);
    msg = g_message;
  }
  if (msg.text.empty()) msg.text = L("A preparação não terminou.", "The setup did not finish.");
  if (g_input_rejected) {
    ConsoleWrite("wrong-input game " + msg.text);
    return 2;
  }
  ConsoleWrite(msg.text);
  return 1;
}
