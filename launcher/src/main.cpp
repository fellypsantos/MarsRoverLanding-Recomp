// Mars Rover Landing PC launcher: window (Win32 + Direct3D 11 + Dear ImGui).
//
// Command line:
//   --play   start the built game at once, without the window (for shortcuts);
//            falls back to the window when the game is not built yet.
//   --wait   with --play: stay until the game closes and exit with its code
//            (RecompLauncher follows the game through the launcher).
//   --prepare [--game=<copy>]  the whole setup with no window (RecompLauncher's
//            setup step, prepare.cpp).

#include "launcher.h"

#include <algorithm>
#include <deque>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {

ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;
IDXGISwapChain* g_swapchain = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
UINT g_resize_w = 0, g_resize_h = 0;
HWND g_hwnd = nullptr;
float g_scale = 1.0f;
ImFont* g_font = nullptr;
ImFont* g_bold = nullptr;
std::wstring g_dropped;  // path dropped on the window, handled by the UI loop
std::deque<std::function<void()>> g_queue;  // --import / --install-tools / --build
bool g_quit_when_done = false;
bool g_auto_done = false;  // the automatic resume was considered
int g_exit_code = 0;

// Testing: MARSROVER_MONITOR=n opens the window on \\.\DISPLAYn (the game
// reads the same variable), so test runs stay off the player's main screen.
bool MonitorWorkArea(RECT& out) {
  wchar_t buf[16];
  if (!GetEnvironmentVariableW(L"MARSROVER_MONITOR", buf, 16)) return false;
  struct Ctx {
    std::wstring name;
    RECT r;
    bool found;
  } ctx{L"\\\\.\\DISPLAY" + std::wstring(buf), {}, false};
  EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM lp) -> BOOL {
    auto* c = reinterpret_cast<Ctx*>(lp);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(m, &mi) && c->name == mi.szDevice) {
      c->r = mi.rcWork;
      c->found = true;
      return FALSE;
    }
    return TRUE;
  }, (LPARAM)&ctx);
  if (ctx.found) out = ctx.r;
  return ctx.found;
}

const ImVec4 kAccent(0.87f, 0.42f, 0.22f, 1.0f);  // Mars orange
const ImVec4 kOk(0.42f, 0.80f, 0.45f, 1.0f);
const ImVec4 kWarn(0.95f, 0.75f, 0.30f, 1.0f);
const ImVec4 kErr(0.95f, 0.38f, 0.35f, 1.0f);
const ImVec4 kMuted(0.62f, 0.62f, 0.66f, 1.0f);

void CreateRenderTarget() {
  ID3D11Texture2D* back = nullptr;
  g_swapchain->GetBuffer(0, IID_PPV_ARGS(&back));
  g_device->CreateRenderTargetView(back, nullptr, &g_rtv);
  back->Release();
}

void CleanupRenderTarget() {
  if (g_rtv) g_rtv->Release();
  g_rtv = nullptr;
}

bool CreateDevice(HWND hwnd) {
  DXGI_SWAP_CHAIN_DESC sd{};
  sd.BufferCount = 2;
  sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  sd.OutputWindow = hwnd;
  sd.SampleDesc.Count = 1;
  sd.Windowed = TRUE;
  sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
  D3D_FEATURE_LEVEL got;
  HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
                                             D3D11_SDK_VERSION, &sd, &g_swapchain, &g_device, &got, &g_context);
  if (hr == DXGI_ERROR_UNSUPPORTED)
    hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION,
                                       &sd, &g_swapchain, &g_device, &got, &g_context);
  if (FAILED(hr)) return false;
  CreateRenderTarget();
  return true;
}

void CleanupDevice() {
  CleanupRenderTarget();
  if (g_swapchain) g_swapchain->Release();
  if (g_context) g_context->Release();
  if (g_device) g_device->Release();
}

bool ConfirmClose() {
  if (!g_busy) return true;
  int r = MessageBoxW(g_hwnd,
                      Widen(L("Uma tarefa ainda está em andamento e será interrompida. Fechar mesmo assim?",
                              "A task is still running and will be stopped. Close anyway?"))
                          .c_str(),
                      L"Mars Rover Landing", MB_YESNO | MB_ICONWARNING);
  return r == IDYES;
}

LRESULT WINAPI WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return true;
  switch (msg) {
    case WM_SIZE:
      if (wp != SIZE_MINIMIZED) {
        g_resize_w = LOWORD(lp);
        g_resize_h = HIWORD(lp);
      }
      return 0;
    case WM_GETMINMAXINFO: {
      auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
      mm->ptMinTrackSize = {LONG(760 * g_scale), LONG(600 * g_scale)};
      return 0;
    }
    case WM_DROPFILES: {
      wchar_t buf[MAX_PATH * 4];
      if (DragQueryFileW((HDROP)wp, 0, buf, MAX_PATH * 4)) g_dropped = buf;
      DragFinish((HDROP)wp);
      return 0;
    }
    case WM_SYSCOMMAND:
      if ((wp & 0xfff0) == SC_KEYMENU) return 0;
      break;
    case WM_CLOSE:
      if (!ConfirmClose()) return 0;
      break;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

// Shell file dialogs (run on the UI thread; the loop waits meanwhile).
fs::path PickPath(bool folder) {
  IFileOpenDialog* dlg = nullptr;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))))
    return {};
  DWORD opts = 0;
  dlg->GetOptions(&opts);
  dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | (folder ? FOS_PICKFOLDERS : 0));
  std::wstring zip_name = Widen(L("Pacote GOD compactado (*.zip)", "Zipped GOD package (*.zip)"));
  std::wstring all_name = Widen(L("Todos os arquivos (cabeçalho GOD, default.xex)", "All files (GOD header, default.xex)"));
  COMDLG_FILTERSPEC filters[] = {{zip_name.c_str(), L"*.zip"}, {all_name.c_str(), L"*.*"}};
  if (!folder) dlg->SetFileTypes(2, filters);
  dlg->SetTitle(Widen(folder ? L("Escolha a pasta do jogo (GOD ou extraída)", "Pick the game folder (GOD or extracted)")
                             : L("Escolha o .zip do jogo", "Pick the game's .zip"))
                    .c_str());
  fs::path result;
  if (SUCCEEDED(dlg->Show(g_hwnd))) {
    IShellItem* item = nullptr;
    if (SUCCEEDED(dlg->GetResult(&item))) {
      PWSTR p = nullptr;
      if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
        result = p;
        CoTaskMemFree(p);
      }
      item->Release();
    }
  }
  dlg->Release();
  return result;
}

void StartImport(const fs::path& p) {
  if (p.empty()) return;
  StartTask(L("Importando o jogo", "Importing the game"), [p] { TaskImport(p); });
}

void OpenFolder(const fs::path& p) {
  std::error_code ec;
  fs::create_directories(p, ec);
  ShellExecuteW(nullptr, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void OpenUrl(const wchar_t* url) { ShellExecuteW(nullptr, L"open", url, nullptr, nullptr, SW_SHOWNORMAL); }

// ---------------------------------------------------------------------------
// UI pieces.

enum class Badge { Pending, Active, Done, Error };
float g_header_y = 0;  // top of the current step's title row

void StepHeader(int number, const char* title, Badge badge) {
  g_header_y = ImGui::GetCursorPosY();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 p = ImGui::GetCursorScreenPos();
  float r = 13.0f * g_scale;
  ImVec2 c(p.x + r, p.y + r);
  ImVec4 col = badge == Badge::Done ? kOk : badge == Badge::Error ? kErr : badge == Badge::Active ? kAccent : kMuted;
  dl->AddCircleFilled(c, r, ImGui::GetColorU32(col));
  if (badge == Badge::Done) {
    ImU32 w = IM_COL32(20, 20, 24, 255);
    float s = r * 0.45f;
    dl->AddLine(ImVec2(c.x - s, c.y), ImVec2(c.x - s * 0.25f, c.y + s * 0.75f), w, 2.5f * g_scale);
    dl->AddLine(ImVec2(c.x - s * 0.25f, c.y + s * 0.75f), ImVec2(c.x + s, c.y - s * 0.7f), w, 2.5f * g_scale);
  } else {
    char num[4];
    snprintf(num, sizeof(num), "%d", number);
    ImGui::PushFont(g_bold, 17.0f);
    ImVec2 ts = ImGui::CalcTextSize(num);
    dl->AddText(ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), IM_COL32(20, 20, 24, 255), num);
    ImGui::PopFont();
  }
  ImGui::Dummy(ImVec2(r * 2, r * 2));
  ImGui::SameLine(0, 10 * g_scale);
  ImGui::SetCursorPosY(ImGui::GetCursorPosY() + r - 11 * g_scale);
  ImGui::PushFont(g_bold, 20.0f);
  ImGui::TextUnformatted(title);
  ImGui::PopFont();
}

// Buttons on the right of a step's title row. Call after StepHeader, with the
// labels that will be drawn, then draw them with SameLine between them.
void RightButtons(std::initializer_list<const char*> labels, float extra = 0) {
  const ImGuiStyle& st = ImGui::GetStyle();
  float w = extra;
  for (const char* l : labels) w += ImGui::CalcTextSize(l, nullptr, true).x + st.FramePadding.x * 2;
  w += st.ItemSpacing.x * (labels.size() ? labels.size() - 1 : 0);
  ImGui::SameLine();
  ImGui::SetCursorPosX(ImGui::GetWindowWidth() - st.WindowPadding.x - w);
}

void StatusText(const ImVec4& color, const std::string& text) {
  ImGui::Indent(36 * g_scale);
  ImGui::PushStyleColor(ImGuiCol_Text, color);
  ImGui::PushTextWrapPos(0);
  ImGui::TextUnformatted(text.c_str());
  ImGui::PopTextWrapPos();
  ImGui::PopStyleColor();
  ImGui::Unindent(36 * g_scale);
}

bool BeginCard(const char* id) {
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.12f, 0.12f, 0.15f, 1.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8 * g_scale);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * g_scale, 10 * g_scale));
  bool open = ImGui::BeginChild(id, ImVec2(0, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
  return open;
}

void EndCard() {
  ImGui::EndChild();
  ImGui::PopStyleVar(2);
  ImGui::PopStyleColor();
  ImGui::Spacing();
}

bool ActionButton(const char* label, bool primary = false) {
  if (primary) {
    ImGui::PushStyleColor(ImGuiCol_Button, kAccent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.95f, 0.50f, 0.28f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.75f, 0.35f, 0.18f, 1));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.06f, 0.05f, 1));
  }
  bool r = ImGui::Button(label);
  if (primary) ImGui::PopStyleColor(4);
  return r;
}

// Picking the game starts the whole setup: import, build kit, build.
std::atomic<bool> g_setup_running{false};

void StartSetup(const fs::path& p) {
  // The welcome screen says that picking the game accepts the license of
  // Microsoft's libraries the kit downloads.
  if (!p.empty()) IniSet("msvc_license_accepted", "1");
  g_setup_running = true;
  StartTask(L("Preparando o jogo", "Preparing the game"), [p] {
    TaskSetup(p);
    g_setup_running = false;
  });
}

void LicenseNotice() {
  ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
  ImGui::PushTextWrapPos(0);
  ImGui::TextUnformatted(L("Ao escolher o jogo, você aceita a licença das Ferramentas de Build do Visual Studio, que "
                           "cobre as bibliotecas do Visual C++ e do Windows SDK que o kit baixa da Microsoft.",
                           "By picking the game, you accept the Visual Studio Build Tools license, which covers the "
                           "Visual C++ and Windows SDK libraries the kit downloads from Microsoft."));
  ImGui::PopTextWrapPos();
  ImGui::PopStyleColor();
  if (ImGui::SmallButton(L("Ler a licença", "Read the license")))
    OpenUrl(L"https://go.microsoft.com/fwlink/?LinkId=2327714");
}

void PickButtons(bool primary) {
  if (ActionButton(L("Escolher a pasta do jogo...", "Pick the game folder..."), primary)) StartSetup(PickPath(true));
  ImGui::SameLine();
  if (ActionButton(L("Escolher o .zip do jogo...", "Pick the game's .zip..."), primary)) StartSetup(PickPath(false));
}

void DrawWelcome(const Status& st, const Message& msg) {
  const bool game_ok = st.game == GameState::Ok;
  if (BeginCard("welcome")) {
    if (!game_ok) {
      ImGui::PushFont(g_bold, 22.0f);
      ImGui::TextUnformatted(L("Escolha a sua cópia do jogo", "Pick your copy of the game"));
      ImGui::PopFont();
      ImGui::PushTextWrapPos(0);
      ImGui::TextUnformatted(L("A pasta do pacote Games on Demand (58480836), o .zip dele, ou uma pasta já extraída "
                               "com o default.xex. Também dá para arrastar a pasta ou o .zip para esta janela.",
                               "The Games on Demand package folder (58480836), its .zip, or an extracted folder "
                               "holding default.xex. You can also drop the folder or the .zip on this window."));
      ImGui::PopTextWrapPos();
      if (st.game == GameState::Bad)
        StatusText(kErr, std::string(L("A cópia instalada não confere: ", "The installed copy does not match: ")) +
                             st.game_detail);
      ImGui::Spacing();
      PickButtons(true);
      ImGui::Spacing();
      ImGui::PushTextWrapPos(0);
      ImGui::TextUnformatted(L("Depois disso o launcher faz tudo sozinho: confere os 339 arquivos, baixa um kit de "
                               "compilação portátil (~740 MB, só na primeira vez; nada é instalado no Windows) e "
                               "compila o jogo no seu PC (alguns minutos). No fim, é só clicar em JOGAR.",
                               "After that the launcher does everything by itself: it checks the 339 files, downloads "
                               "a portable build kit (~740 MB, the first time only; nothing is installed in Windows) "
                               "and builds the game on your PC (a few minutes). Then just click PLAY."));
      ImGui::PopTextWrapPos();
      ImGui::Spacing();
      LicenseNotice();
    } else {
      // The game is there but the setup did not finish (closed, cancelled or failed).
      ImGui::PushFont(g_bold, 22.0f);
      ImGui::TextUnformatted(L("Falta terminar a preparação", "The setup is not finished"));
      ImGui::PopFont();
      ImGui::PushTextWrapPos(0);
      ImGui::TextUnformatted(L("O jogo já foi conferido. Continue para baixar o que falta e compilar.",
                               "The game is already checked. Continue to download what is missing and build."));
      ImGui::PopTextWrapPos();
      ImGui::Spacing();
      if (ActionButton(L("Continuar", "Continue"), true)) {
        IniSet("msvc_license_accepted", "1");
        StartSetup({});
      }
      ImGui::SameLine();
      PickButtons(false);
      ImGui::Spacing();
      LicenseNotice();
    }
  }
  EndCard();
  (void)msg;
}

void StageRow(int number, int stage, const char* title, const char* detail) {
  int now = g_stage;
  Badge b = now > stage ? Badge::Done : now == stage ? Badge::Active : Badge::Pending;
  StepHeader(number, title, b);
  StatusText(now == stage ? ImGui::GetStyle().Colors[ImGuiCol_Text] : kMuted, detail);
  ImGui::Spacing();
}

void DrawPreparing() {
  if (BeginCard("preparing")) {
    ImGui::PushFont(g_bold, 22.0f);
    ImGui::TextUnformatted(L("Preparando o jogo", "Preparing the game"));
    ImGui::PopFont();
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", L("Pode deixar a janela aberta: quando terminar, o botão JOGAR aparece.",
                               "You can leave this window open: when it is done, the PLAY button shows up."));
    ImGui::PopStyleColor();
    ImGui::Spacing();
    StageRow(1, 0, L("Conferir a cópia do jogo", "Check the copy of the game"),
             L("Extrai o pacote e confere os 339 arquivos.", "Extracts the package and checks the 339 files."));
    StageRow(2, 1, L("Baixar o kit de compilação", "Download the build kit"),
             L("Compilador, bibliotecas e ReXGlue SDK (~740 MB, só na primeira vez).",
               "Compiler, libraries and ReXGlue SDK (~740 MB, the first time only)."));
    StageRow(3, 2, L("Compilar o jogo", "Build the game"),
             L("Traduz o código do Xbox 360 para C++ e compila (alguns minutos).",
               "Translates the Xbox 360 code to C++ and compiles it (a few minutes)."));
  }
  EndCard();
}

void DrawReady(const Status& st) {
  if (BeginCard("play")) {
    ImGui::PushFont(g_bold, 26.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(46 * g_scale, 10 * g_scale));
    if (ActionButton(L("JOGAR", "PLAY"), true)) {
      if (st.stale) {
        StartTask(L("Compilando e abrindo o jogo", "Building and starting the game"), [] { TaskBuildAndPlay(); });
      } else {
        std::string err;
        if (LaunchGame(err)) {
          if (IniGet("close_on_play", "1") == "1") PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
        } else {
          std::lock_guard lk(g_mutex);
          g_message = {true, err};
        }
      }
    }
    ImGui::PopStyleVar();
    ImGui::PopFont();
    ImGui::SameLine(0, 24 * g_scale);
    ImGui::BeginGroup();
    bool close_on_play = IniGet("close_on_play", "1") == "1";
    if (ImGui::Checkbox(L("Fechar o launcher ao abrir o jogo", "Close the launcher when the game starts"), &close_on_play))
      IniSet("close_on_play", close_on_play ? "1" : "0");
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    if (st.stale)
      ImGui::TextUnformatted(L("O código do port mudou: o jogo será recompilado antes de abrir.",
                               "The port's code changed: the game is rebuilt before it starts."));
    else
      ImGui::TextUnformatted(Format(L("Compilado em %s. No jogo, F1 abre estas mesmas opções.",
                                      "Built on %s. In game, F1 opens these same options."),
                                    st.built_when.c_str()).c_str());
    ImGui::PopStyleColor();
    ImGui::EndGroup();
  }
  EndCard();

  if (BeginCard("settings")) {
    ImGui::PushFont(g_bold, 20.0f);
    ImGui::TextUnformatted(L("Configurações do jogo", "Game settings"));
    ImGui::PopFont();
    DrawGameSettings(st.kinect_runtime);
  }
  EndCard();
}

void DrawAdvanced(const Status& st, bool busy) {
  if (!ImGui::CollapsingHeader(L("Avançado", "Advanced"))) return;
  ImGui::BeginDisabled(busy);
  if (ImGui::Button(L("Trocar a cópia do jogo (pasta)...", "Replace the game copy (folder)..."))) StartSetup(PickPath(true));
  ImGui::SameLine();
  if (ImGui::Button(L("(.zip)...", "(.zip)..."))) StartSetup(PickPath(false));
  ImGui::SameLine();
  if (ImGui::Button(L("Conferir os arquivos do jogo", "Check the game files")))
    StartTask(L("Conferindo o jogo", "Checking the game"), [] { TaskRefresh(true); });
  ImGui::BeginDisabled(!(st.game == GameState::Ok && st.kit && st.sdk));
  if (ImGui::Button(L("Recompilar o jogo", "Rebuild the game")))
    StartTask(L("Compilando", "Building"), [] { TaskBuild(); });
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button(L("Pasta de logs", "Logs folder"))) OpenFolder(g_paths.logs);
  ImGui::SameLine();
  if (ImGui::Button(L("Pasta do jogo compilado", "Built game folder"))) OpenFolder(g_paths.exe.parent_path());
  ImGui::EndDisabled();
  ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
  ImGui::TextWrapped("%s", st.kit ? L("Kit de compilação: LLVM/Clang 23, CMake 4.5, Ninja, Visual C++ 14.52, Windows SDK "
                                      "10.0.26100, ReXGlue SDK 0.13.1 (em tools\\).",
                                      "Build kit: LLVM/Clang 23, CMake 4.5, Ninja, Visual C++ 14.52, Windows SDK "
                                      "10.0.26100, ReXGlue SDK 0.13.1 (in tools\\).")
                                  : L("Kit de compilação: ainda não baixado.", "Build kit: not downloaded yet."));
  ImGui::PopStyleColor();
  ImGui::TextUnformatted(L("Detalhes:", "Details:"));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.05f, 0.05f, 0.06f, 1));
  if (ImGui::BeginChild("log", ImVec2(0, 220.0f * g_scale), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar)) {
    static size_t last_count = 0;
    std::lock_guard lk(g_mutex);
    ImGuiListClipper clip;
    clip.Begin((int)g_log.size());
    while (clip.Step())
      for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) ImGui::TextUnformatted(g_log[i].c_str());
    if (g_log.size() != last_count && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 40 * g_scale)
      ImGui::SetScrollHereY(1.0f);
    last_count = g_log.size();
  }
  ImGui::EndChild();
  ImGui::PopStyleColor();
}

void DrawUi() {
  Status st;
  Progress pr;
  Message msg;
  {
    std::lock_guard lk(g_mutex);
    st = g_status;
    pr = g_progress;
    msg = g_message;
  }
  const bool busy = g_busy;
  const bool game_ok = st.game == GameState::Ok;
  const bool ready = game_ok && st.kit && st.sdk && st.built;

  ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(vp->WorkPos);
  ImGui::SetNextWindowSize(vp->WorkSize);
  ImGui::Begin("##main", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoBringToFrontOnFocus);

  // Header.
  ImGui::PushFont(g_bold, 30.0f);
  ImGui::PushStyleColor(ImGuiCol_Text, kAccent);
  ImGui::TextUnformatted("MARS ROVER LANDING");
  ImGui::PopStyleColor();
  ImGui::PopFont();
  ImGui::SameLine();
  {
    const char* other = g_pt ? "English" : "Português";
    float w = ImGui::CalcTextSize(other).x + ImGui::GetStyle().FramePadding.x * 2;
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - w);
    if (ImGui::Button(other)) {
      g_pt = !g_pt;
      IniSet("language", g_pt ? "pt" : "en");
    }
  }
  ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
  ImGui::TextUnformatted(L("Port para PC por recompilação estática (ReXGlue). Traga a sua própria cópia do jogo.",
                           "PC port by static recompilation (ReXGlue). Bring your own copy of the game."));
  ImGui::PopStyleColor();
  ImGui::Spacing();

  // Body scrolls; the status row and the footer stay at the bottom.
  const float line = ImGui::GetTextLineHeightWithSpacing();
  const float status_h = line + ImGui::GetFrameHeightWithSpacing();
  const float bottom_h = status_h + line * 2 + ImGui::GetStyle().ItemSpacing.y * 3;
  ImGui::BeginChild("body", ImVec2(0, -bottom_h));
  if (!st.checked) {
    ImGui::TextDisabled("%s", L("Verificando...", "Checking..."));
  } else if (busy && g_setup_running) {
    DrawPreparing();
  } else if (!ready) {
    ImGui::BeginDisabled(busy);
    DrawWelcome(st, msg);
    ImGui::EndDisabled();
  } else {
    ImGui::BeginDisabled(busy);
    DrawReady(st);
    ImGui::EndDisabled();
  }
  DrawAdvanced(st, busy);
  ImGui::EndChild();

  // Result of the last task, or the running task.
  ImGui::BeginChild("status", ImVec2(0, status_h));
  if (!msg.text.empty() && !busy) {
    ImGui::PushStyleColor(ImGuiCol_Text, msg.error ? kErr : kOk);
    ImGui::TextWrapped("%s", msg.text.c_str());
    ImGui::PopStyleColor();
  }
  if (busy) {
    ImGui::PushFont(g_bold, 0.0f);
    ImGui::TextUnformatted(pr.task.c_str());
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextUnformatted(pr.step.c_str());
    ImGui::PopStyleColor();
    float f = pr.fraction;
    if (pr.bytes_total) f = float(double(g_bytes_done.load()) / double(pr.bytes_total));
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, kAccent);
    float bar_w = ImGui::GetContentRegionAvail().x - 110 * g_scale;
    if (f >= 0) ImGui::ProgressBar(f, ImVec2(bar_w, 0));
    else ImGui::ProgressBar(-1.0f * (float)ImGui::GetTime(), ImVec2(bar_w, 0), L("trabalhando...", "working..."));
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::Button(L("Cancelar", "Cancel"), ImVec2(-1, 0))) g_cancel = true;
  }
  ImGui::EndChild();

  // Footer.
  ImGui::Separator();
  ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
  if (st.kinect_runtime)
    ImGui::TextUnformatted(L("Kinect: runtime 1.8 instalado.", "Kinect: runtime 1.8 installed."));
  else
    ImGui::TextUnformatted(L("Kinect: runtime 1.8 não encontrado (opcional; sem ele, joga-se com o controle).",
                             "Kinect: runtime 1.8 not found (optional; without it, play with a pad)."));
  if (!st.kinect_runtime) {
    ImGui::SameLine();
    if (ImGui::SmallButton(L("Baixar", "Download"))) OpenUrl(L"https://www.microsoft.com/download/details.aspx?id=40277");
  }
  ImGui::SameLine();
  ImGui::TextUnformatted(Format(L("  |  Livre no disco: %s", "  |  Free disk: %s"), HumanBytes(st.free_bytes).c_str()).c_str());
  if (st.free_bytes && st.free_bytes < (4ull << 30) && !ready) {
    ImGui::SameLine();
    ImGui::TextColored(kErr, "%s", L("(recomendado: 4 GB)", "(recommended: 4 GB)"));
  }
  ImGui::TextUnformatted(L("Projeto de um fã, não oficial e sem ligação com a Microsoft ou a NASA. Não contém arquivos do jogo.",
                           "Unofficial project by a fan, not affiliated with Microsoft or NASA. Contains no game files."));
  ImGui::PopStyleColor();

  ImGui::End();
}

void SetupStyle() {
  ImGuiStyle& s = ImGui::GetStyle();
  ImGui::StyleColorsDark();
  s.WindowPadding = ImVec2(22, 16);
  s.FramePadding = ImVec2(12, 6);
  s.ItemSpacing = ImVec2(10, 8);
  s.FrameRounding = 6;
  s.GrabRounding = 6;
  s.ScrollbarRounding = 6;
  s.WindowBorderSize = 0;
  ImVec4* c = s.Colors;
  c[ImGuiCol_WindowBg] = ImVec4(0.075f, 0.075f, 0.09f, 1);
  c[ImGuiCol_Button] = ImVec4(0.22f, 0.22f, 0.27f, 1);
  c[ImGuiCol_ButtonHovered] = ImVec4(0.30f, 0.30f, 0.36f, 1);
  c[ImGuiCol_ButtonActive] = ImVec4(0.18f, 0.18f, 0.22f, 1);
  c[ImGuiCol_Header] = ImVec4(0.16f, 0.16f, 0.20f, 1);
  c[ImGuiCol_HeaderHovered] = ImVec4(0.22f, 0.22f, 0.27f, 1);
  c[ImGuiCol_HeaderActive] = ImVec4(0.18f, 0.18f, 0.22f, 1);
  c[ImGuiCol_CheckMark] = kAccent;
  c[ImGuiCol_FrameBg] = ImVec4(0.16f, 0.16f, 0.20f, 1);
  c[ImGuiCol_FrameBgHovered] = ImVec4(0.22f, 0.22f, 0.27f, 1);
  c[ImGuiCol_Separator] = ImVec4(0.22f, 0.22f, 0.27f, 1);
  s.ScaleAllSizes(g_scale);
  s.FontScaleDpi = g_scale;
}

void LoadFonts() {
  ImGuiIO& io = ImGui::GetIO();
  wchar_t win[MAX_PATH];
  GetWindowsDirectoryW(win, MAX_PATH);
  fs::path fonts = fs::path(win) / L"Fonts";
  std::error_code ec;
  if (fs::exists(fonts / L"segoeui.ttf", ec)) g_font = io.Fonts->AddFontFromFileTTF(U8(fonts / L"segoeui.ttf").c_str(), 17.0f);
  if (!g_font) g_font = io.Fonts->AddFontDefault();
  if (fs::exists(fonts / L"segoeuib.ttf", ec)) g_bold = io.Fonts->AddFontFromFileTTF(U8(fonts / L"segoeuib.ttf").c_str(), 17.0f);
  if (!g_bold) g_bold = g_font;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
  int argc = 0;
  wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  const bool prepare = std::any_of(argv + 1, argv + argc, [](const wchar_t* a) { return std::wstring(a) == L"--prepare"; });
  if (!InitPaths()) {
    if (prepare) {  // no window in the setup step
      ConsoleWrite("recomp\\CMakeLists.txt not found next to the launcher. Reinstall the game.");
      return 1;
    }
    MessageBoxW(nullptr,
                L"recomp\\CMakeLists.txt não encontrado ao lado do launcher. Extraia o zip inteiro e abra o "
                L"launcher de dentro da pasta.\n\nrecomp\\CMakeLists.txt not found next to the launcher. Extract "
                L"the whole zip and run the launcher from inside its folder.",
                L"Mars Rover Landing", MB_ICONERROR);
    return 1;
  }
  std::string lang = IniGet("language");
  g_pt = lang.empty() ? PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_PORTUGUESE : lang == "pt";

  bool play = false, wait = false, accept_license = false;
  fs::path game;
  for (int i = 1; i < argc; ++i) {
    std::wstring a = argv[i];
    if (a == L"--play") play = true;
    else if (a == L"--wait") wait = true;
    else if (a == L"--prepare") continue;
    else if (a.rfind(L"--game=", 0) == 0) game = a.substr(7);
    else if (a == L"--game" && i + 1 < argc) game = argv[++i];
    else if (a == L"--game-setting" && i + 1 < argc) {
      SetGameSettingArg(Narrow(argv[++i]));
    } else if (a == L"--setup" && i + 1 < argc) {
      fs::path p = argv[++i];
      g_queue.push_back([p] { StartSetup(p); });
    } else if (a == L"--import" && i + 1 < argc) {
      fs::path p = argv[++i];
      g_queue.push_back([p] { StartImport(p); });
    } else if (a == L"--accept-license") {
      accept_license = true;
      IniSet("msvc_license_accepted", "1");
    } else if (a == L"--install-tools")
      g_queue.push_back([] { StartTask(L("Instalando as ferramentas", "Installing the tools"), [] { TaskInstallTools(); }); });
    else if (a == L"--build")
      g_queue.push_back([] { StartTask(L("Compilando", "Building"), [] { TaskBuild(); }); });
    else if (a == L"--quit-when-done")
      g_quit_when_done = true;
  }
  LocalFree(argv);
  if (prepare) ExitProcess(RunPrepare(game, accept_license));
  g_auto_done = !g_queue.empty();  // command-line steps: no automatic resume
  if (play) {
    std::string err;
    int code = 0;
    if (LaunchGame(err, wait ? &code : nullptr)) return code;
  }

  InitJob();
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  ImGui_ImplWin32_EnableDpiAwareness();
  g_scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));

  WNDCLASSEXW wc{sizeof(wc), CS_CLASSDC, WndProc, 0, 0, inst};
  wc.hIcon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE);
  wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                 GetSystemMetrics(SM_CYSMICON), 0);
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = L"MarsRoverLauncher";
  RegisterClassExW(&wc);
  int w = int(900 * g_scale), h = int(820 * g_scale);
  RECT work{};
  if (!MonitorWorkArea(work)) SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
  h = std::min<int>(h, work.bottom - work.top - 40);
  g_hwnd = CreateWindowW(wc.lpszClassName, L"Mars Rover Landing — Launcher", WS_OVERLAPPEDWINDOW,
                         work.left + (work.right - work.left - w) / 2, work.top + (work.bottom - work.top - h) / 2,
                         w, h, nullptr, nullptr, inst, nullptr);
  if (!CreateDevice(g_hwnd)) {
    CleanupDevice();
    MessageBoxW(nullptr, L"Direct3D 11 is not available.", L"Mars Rover Landing", MB_ICONERROR);
    return 1;
  }
  DragAcceptFiles(g_hwnd, TRUE);
  ShowWindow(g_hwnd, SW_SHOWDEFAULT);
  UpdateWindow(g_hwnd);

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
  SetupStyle();
  LoadFonts();
  ImGui_ImplWin32_Init(g_hwnd);
  ImGui_ImplDX11_Init(g_device, g_context);

  Log("Mars Rover Landing launcher, folder " + U8(g_paths.root));
  StartTask(L("Verificando", "Checking"), [] { TaskRefresh(false); });

  bool done = false;
  while (!done) {
    // Idle: wake on input, or every 100 ms to follow the worker.
    if (!g_busy) MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_ALLINPUT);
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&m);
      DispatchMessageW(&m);
      if (m.message == WM_QUIT) done = true;
    }
    if (done) break;
    if (!g_dropped.empty() && !g_busy) {
      StartSetup(g_dropped);
      g_dropped.clear();
    }
    // Command-line steps run one after the other; an error stops the rest.
    if (!g_busy) {
      bool failed;
      {
        std::lock_guard lk(g_mutex);
        failed = g_message.error;
      }
      if (failed) g_queue.clear();
      if (!g_queue.empty()) {
        auto next = std::move(g_queue.front());
        g_queue.pop_front();
        next();
      } else if (g_quit_when_done) {
        g_exit_code = failed ? 1 : 0;
        PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
        g_quit_when_done = false;
      }
    }
    // Once the first check is done: an unfinished setup (the launcher was
    // closed or the download failed) resumes by itself.
    if (!g_busy && !g_auto_done) {
      Status st;
      {
        std::lock_guard lk(g_mutex);
        st = g_status;
      }
      if (st.checked) {
        g_auto_done = true;
        bool ready = st.game == GameState::Ok && st.kit && st.sdk && st.built;
        if (st.game == GameState::Ok && !ready && IniGet("msvc_license_accepted") == "1") StartSetup({});
      }
    }
    // "PLAY" after an automatic rebuild: the task started the game.
    if (g_play_started.exchange(false) && IniGet("close_on_play", "1") == "1") PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
    if (g_resize_w && g_resize_h) {
      CleanupRenderTarget();
      g_swapchain->ResizeBuffers(0, g_resize_w, g_resize_h, DXGI_FORMAT_UNKNOWN, 0);
      g_resize_w = g_resize_h = 0;
      CreateRenderTarget();
    }
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    DrawUi();
    ImGui::Render();
    const float clear[4] = {0.075f, 0.075f, 0.09f, 1};
    g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
    g_context->ClearRenderTargetView(g_rtv, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    g_swapchain->Present(1, 0);
  }

  g_cancel = true;
  KillJob();
  ImGui_ImplDX11_Shutdown();
  ImGui_ImplWin32_Shutdown();
  ImGui::DestroyContext();
  CleanupDevice();
  DestroyWindow(g_hwnd);
  // A worker may still be inside a task: leave without waiting for it.
  ExitProcess(g_exit_code);
}
