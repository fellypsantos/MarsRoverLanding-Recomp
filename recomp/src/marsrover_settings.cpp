// marsrover - the player's settings and the game's settings window (step 6.2).
//
// The options used to be environment variables. They are now settings of the
// ReXGlue registry, scope "marsrover" (marsrover_settings.h), saved in
// marsrover.toml next to the executable, and edited in a window of our own
// drawn with the runtime's ImGui overlay:
//   - F1 (setting ui.bind.marsrover) or View/Back + Start on the pad opens and
//     closes it; B or the Close button closes it too.
//   - It takes the game's input while open (the game sees no pad or keys, and
//     the gamepad skeleton stays still); the pad drives the window instead
//     (D-pad, A, B), as does the mouse or the keyboard.
//   - Every change is saved at once. Everything applies live except the quick
//     start, which is read at start-up.
//   - Texts in Portuguese and English (marsrover.language, "auto" follows the
//     Windows display language).
// The old MARSROVER_* variables still work (environment layer, above the file),
// so the test scripts keep their switches.

#include "marsrover_settings.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <xinput.h>

#include <imgui.h>

#include <rex/input_keys.h>
#include <rex/logging/log_category.h>
#include <rex/path_settings.h>
#include <rex/ui/ui_system.h>

#include "marsrover_kinect.h"
#include "marsrover_options.h"

namespace {

constexpr const char* kOverlayName = "marsrover";

std::atomic<MarsroverSettings*> g_settings{nullptr};
std::atomic<rex::ui::IUISystem*> g_ui{nullptr};
std::vector<rex::ScopeGuard> g_binds;
std::vector<std::string> g_legacy_notes;  // Logged once the log is open.
ImFont* g_font = nullptr;

using Clock = std::chrono::steady_clock;
const Clock::time_point g_t0 = Clock::now();
int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - g_t0).count();
}
// The window is open while it is being drawn (one frame per presented frame).
std::atomic<int64_t> g_last_draw_ms{-100000};
// Tests: ask the open window to close itself, as B or its close button do.
std::atomic<bool> g_close_request{false};

// ---------------------------------------------------------------------------
// Old environment variables (before step 6.2) -> settings.

struct Legacy {
  const char* env;
  const char* name;
};
constexpr Legacy kLegacy[] = {
    {"MARSROVER_QUICKSTART", "marsrover.quick_start"},
    {"MARSROVER_SKIP_INTRO", "marsrover.skip_intro"},
    {"MARSROVER_MONITOR", "marsrover.monitor"},
    {"MARSROVER_KINECT", "marsrover.kinect"},
    {"MARSROVER_KINECT_SMOOTH", "marsrover.kinect_smooth"},
    {"MARSROVER_KINECT_DEPTH", "marsrover.kinect_depth"},
    {"MARSROVER_KINECT_TILT", "marsrover.kinect_tilt"},
    {"MARSROVER_KINECT_AUTOTILT", "marsrover.kinect_autotilt"},
    {"MARSROVER_MENUNAV", "marsrover.menu_dpad"},
    {"MARSROVER_AUTO_MODE", "marsrover.auto_mode"},
    {"MARSROVER_STICK_CURVE", "marsrover.stick_curve"},
    {"MARSROVER_BG_INPUT", "marsrover.background_input"},
};

// ---------------------------------------------------------------------------
// Texts.

bool Portuguese() {
  MarsroverSettings* s = g_settings.load();
  const std::string lang = s ? s->language.Get() : "auto";
  if (lang == "pt") return true;
  if (lang == "en") return false;
  return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_PORTUGUESE;
}

const char* Tr(const char* pt, const char* en) { return Portuguese() ? pt : en; }

// ---------------------------------------------------------------------------
// The pad, read straight from XInput (the runtime blocks the game's pad while
// the window is open, and its ImGui has no gamepad backend).

using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

XInputGetStateFn LoadXInput() {
  for (const wchar_t* dll : {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"}) {
    if (HMODULE module = LoadLibraryW(dll)) {
      if (auto fn = reinterpret_cast<XInputGetStateFn>(GetProcAddress(module, "XInputGetState"))) {
        return fn;
      }
    }
  }
  return nullptr;
}

WORD ReadPadButtons() {
  static const XInputGetStateFn get_state = LoadXInput();
  if (!get_state) {
    return 0;
  }
  for (DWORD user = 0; user < XUSER_MAX_COUNT; ++user) {
    XINPUT_STATE state{};
    if (get_state(user, &state) != ERROR_SUCCESS) {
      continue;
    }
    const XINPUT_GAMEPAD& g = state.Gamepad;
    WORD b = g.wButtons;
    // The left stick works as a D-pad too.
    constexpr SHORT kTilt = 20000;
    if (g.sThumbLY > kTilt) b |= XINPUT_GAMEPAD_DPAD_UP;
    if (g.sThumbLY < -kTilt) b |= XINPUT_GAMEPAD_DPAD_DOWN;
    if (g.sThumbLX < -kTilt) b |= XINPUT_GAMEPAD_DPAD_LEFT;
    if (g.sThumbLX > kTilt) b |= XINPUT_GAMEPAD_DPAD_RIGHT;
    return b;
  }
  return 0;
}

// ---------------------------------------------------------------------------
// Saving.

void Save() {
  const std::filesystem::path file = REX_PATHS().config_file.Get();
  if (file.empty()) {
    return;
  }
  auto result = REX_SETTINGS().Save(file);
  if (!result) {
    REXLOG_CAT_WARN(::rex::log::cpu, "[settings] could not save {}: {}", file.string(),
                    result.error().message);
  }
}

template <typename T>
void Change(rex::Setting<T>& setting, const T& value) {
  auto result = setting.Set(value);
  if (!result) {
    REXLOG_CAT_WARN(::rex::log::cpu, "[settings] {} not changed: {}", setting.GetName(),
                    result.error().message);
    return;
  }
  REXLOG_CAT_INFO(::rex::log::cpu, "[settings] {} = {}", setting.GetName(), setting.GetText());
  Save();
}

// The value the window shows: the staged one, so a kRequiresRestart change
// shows at once (Get() keeps the start-up value until the next start).
bool Staged(const rex::Setting<bool>& setting) { return setting.GetText() == "true"; }

void ResetGraphics();

void ResetAll(MarsroverSettings& s) {
  for (rex::SettingBase* setting : REX_SETTINGS().Enumerate("marsrover")) {
    auto result = setting->Reset();
    if (!result) {
      REXLOG_CAT_WARN(::rex::log::cpu, "[settings] {} not reset: {}", setting->GetName(),
                      result.error().message);
    }
  }
  (void)s;
  ResetGraphics();
  REXLOG_CAT_INFO(::rex::log::cpu, "[settings] defaults restored");
  Save();
}

// ---------------------------------------------------------------------------
// Graphics (step 6.6): settings of the runtime's other scopes, found by name.

struct Named {
  const char* name;
  rex::SettingBase* setting = nullptr;
};
Named g_fullscreen{"ui.fullscreen"};
Named g_window_width{"ui.window_width"};
Named g_window_height{"ui.window_height"};
Named g_scale_x{"gpu.resolution_scale_x"};
Named g_scale_y{"gpu.resolution_scale_y"};
Named g_letterbox{"gpu.xenos.present_letterbox"};
Named g_aniso{"gpu.anisotropic_override"};
Named g_post_effect{"gpu.xenos.swap_post_effect"};
Named g_vsync{"gpu.vsync"};  // Step 6.7, with marsrover.fps.
Named* const kGraphics[] = {&g_fullscreen, &g_window_width, &g_window_height, &g_scale_x,
                            &g_scale_y,    &g_letterbox,    &g_aniso,         &g_post_effect,
                            &g_vsync};

void FindGraphicsSettings() {
  for (Named* n : kGraphics) {
    auto found = REX_SETTINGS().Find(n->name);
    n->setting = found ? *found : nullptr;
    if (!n->setting) {
      REXLOG_CAT_WARN(::rex::log::cpu, "[settings] {} not found: no such option in the window",
                      n->name);
    }
  }
}

// The staged text (a kRequiresRestart change shows at once).
std::string TextOf(const Named& n) { return n.setting ? n.setting->GetText() : std::string(); }
int IntOf(const Named& n, int fallback) {
  const std::string text = TextOf(n);
  return text.empty() ? fallback : std::atoi(text.c_str());
}
bool BoolOf(const Named& n) { return TextOf(n) == "true"; }

bool ChangeText(const Named& n, const std::string& text, bool save = true) {
  if (!n.setting) {
    return false;
  }
  auto result = n.setting->SetText(rex::SettingLayer::kRuntime, text);
  if (!result) {
    REXLOG_CAT_WARN(::rex::log::cpu, "[settings] {} not changed: {}", n.name,
                    result.error().message);
    return false;
  }
  REXLOG_CAT_INFO(::rex::log::cpu, "[settings] {} = {}", n.name, n.setting->GetText());
  if (save) {
    Save();
  }
  return true;
}

bool RestartPending(const Named& n) { return n.setting && n.setting->IsRestartPending(); }

// Window sizes offered in window mode: 16:9, the ones that fit the work area of
// the monitor the window is on (frame included), plus the current one.
struct Size {
  int w, h;
};
constexpr Size kWindowSizes[] = {{960, 540},   {1024, 576},  {1280, 720},  {1366, 768},
                                 {1600, 900},  {1920, 1080}, {2560, 1440}, {3200, 1800},
                                 {3840, 2160}};

HWND GameWindow(rex::ui::IUISystem& ui) {
  auto native = ui.GetNativeWindow();
  if (!native || native->type != rex::NativeWindow::Type::kWin32) {
    return nullptr;
  }
  return reinterpret_cast<HWND>(native->window);
}

std::vector<Size> FittingSizes(rex::ui::IUISystem& ui, Size current) {
  RECT work{0, 0, 16384, 16384};
  RECT frame{0, 0, 0, 0};
  if (HWND hwnd = GameWindow(ui)) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info)) {
      work = info.rcWork;
    }
    AdjustWindowRectEx(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0);
  }
  const int max_w = (work.right - work.left) - (frame.right - frame.left);
  const int max_h = (work.bottom - work.top) - (frame.bottom - frame.top);
  std::vector<Size> sizes;
  for (const Size& s : kWindowSizes) {
    if ((s.w <= max_w && s.h <= max_h) || (s.w == current.w && s.h == current.h)) {
      sizes.push_back(s);
    }
  }
  if (sizes.empty()) {
    sizes.push_back(kWindowSizes[0]);
  }
  return sizes;
}

// After a new window size: center the window on its monitor's work area.
void CenterGameWindow(rex::ui::IUISystem& ui) {
  HWND hwnd = GameWindow(ui);
  if (!hwnd || IsZoomed(hwnd)) {
    return;
  }
  MONITORINFO info{};
  info.cbSize = sizeof(info);
  RECT rect{};
  if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info) ||
      !GetWindowRect(hwnd, &rect)) {
    return;
  }
  const RECT& work = info.rcWork;
  const int w = rect.right - rect.left;
  const int h = rect.bottom - rect.top;
  const int x = work.left + std::max(0, static_cast<int>((work.right - work.left - w) / 2));
  const int y = work.top + std::max(0, static_cast<int>((work.bottom - work.top - h) / 2));
  SetWindowPos(hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// Alt+Enter switches between fullscreen and window, as in most PC games.
class FullscreenHotkey final : public rex::ui::IUIEventListener {
 public:
  void OnUIEvent(const rex::ui::UIEvent&) override {}
  void OnInputEvent(rex::InputEvent& event) override {
    if (event.type != rex::InputEvent::Type::kKeyDown || event.repeat ||
        event.key != rex::VirtualKey::kReturn || event.modifiers != rex::KeyModifiers::kAlt) {
      return;
    }
    event.handled = true;
    const bool was_fullscreen = BoolOf(g_fullscreen);
    REXLOG_CAT_INFO(::rex::log::cpu, "[settings] Alt+Enter");
    rex::ui::IUISystem* ui = g_ui.load();
    if (ChangeText(g_fullscreen, was_fullscreen ? "false" : "true") && was_fullscreen && ui) {
      ui->PostTask([ui] { CenterGameWindow(*ui); });
    }
  }
};
FullscreenHotkey g_fullscreen_hotkey;

void ResetGraphics() {
  for (Named* n : kGraphics) {
    if (!n->setting) {
      continue;
    }
    auto result = n->setting->Reset();
    if (!result) {
      REXLOG_CAT_WARN(::rex::log::cpu, "[settings] {} not reset: {}", n->name,
                      result.error().message);
    }
  }
}

// ---------------------------------------------------------------------------
// Widgets.

void Checkbox(rex::Setting<bool>& setting, const char* label, const char* hint = nullptr) {
  bool value = Staged(setting);
  if (ImGui::Checkbox(label, &value)) {
    Change(setting, value);
  }
  if (hint) {
    ImGui::SameLine();
    ImGui::TextDisabled("%s", hint);
  }
}

void Checkbox(const Named& n, const char* label) {
  bool value = BoolOf(n);
  if (n.setting && ImGui::Checkbox(label, &value)) {
    ChangeText(n, value ? "true" : "false");
  }
}

// [-] value [+], so the pad's D-pad and A can use it as easily as the mouse.
bool Stepper(const char* id, const std::string& text, bool* minus, bool* plus) {
  ImGui::PushID(id);
  *minus = ImGui::Button(" - ");
  ImGui::SameLine();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(text.c_str());
  ImGui::SameLine();
  *plus = ImGui::Button(" + ");
  ImGui::PopID();
  return *minus || *plus;
}

void Section(const char* title) {
  ImGui::Spacing();
  ImGui::SeparatorText(title);
}

const char* KinectStatusText(kinect::Status status) {
  switch (status) {
    case kinect::Status::kOff: return Tr("desligado", "off");
    case kinect::Status::kNoRuntime:
      return Tr("runtime 1.8 não instalado", "runtime 1.8 not installed");
    case kinect::Status::kNoSensor: return Tr("sensor não encontrado", "no sensor found");
    case kinect::Status::kRunning: return Tr("funcionando", "running");
  }
  return "?";
}

// ---------------------------------------------------------------------------
// The window.

class SettingsWindow final : public rex::ui::DialogBase {
 public:
  bool WantsExclusiveInput() const override { return true; }

  void OnShow() override {
    appearing_ = true;
    pad_prev_ = ReadPadButtons();  // Buttons already held (the combo) are not presses.
    // Tests: MARSROVER_SETTINGS_TAB=n opens on tab n (0 Start, 1 Graphics...).
    char tab[8] = {};
    if (GetEnvironmentVariableA("MARSROVER_SETTINGS_TAB", tab, sizeof(tab))) {
      tab_request_ = std::clamp(std::atoi(tab), 0, kTabs - 1);
    }
    REXLOG_CAT_INFO(::rex::log::cpu, "[settings] window opened");
  }

  bool Draw(ImGuiIO& io) override {
    MarsroverSettings* s = g_settings.load();
    rex::ui::IUISystem* ui = g_ui.load();
    if (!s || !ui) {
      return true;
    }
    g_last_draw_ms = NowMs();
    FeedPad(io, *ui);

    const float size = std::clamp(std::floor(io.DisplaySize.y / 40.0f), 14.0f, 40.0f);
    ImGui::PushFont(g_font, size);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));  // Tabs change its size.
    if (appearing_) {
      ImGui::SetNextWindowFocus();
    }
    bool keep = true;
    const std::string title =
        std::format("{}###marsrover_settings", Tr("Mars Rover - Configurações", "Mars Rover - Settings"));
    if (ImGui::Begin(title.c_str(), &keep,
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse |
                         ImGuiWindowFlags_NoSavedSettings)) {
      DrawContents(*s);
    }
    ImGui::End();
    ImGui::PopFont();
    appearing_ = false;
    if (g_close_request.exchange(false)) {
      close_ = true;
    }
    if (!keep || close_) {
      close_ = false;
      Close(*ui);
    }
    return true;
  }

 private:
  void Close(rex::ui::IUISystem& ui) {
    g_last_draw_ms = -100000;
    REXLOG_CAT_INFO(::rex::log::cpu, "[settings] window closed");
    ui.PostTask([&ui] { ui.ShowOverlay(kOverlayName, false); });
  }

  // The pad as ImGui gamepad navigation: D-pad / left stick move, A activates,
  // B closes the window.
  void FeedPad(ImGuiIO& io, rex::ui::IUISystem& ui) {
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    const WORD now = ui.IsFocused() || MarsroverBackgroundInput() ? ReadPadButtons() : 0;
    const WORD fresh = now & ~pad_prev_;
    // A button held when the window opened counts only after it is released.
    held_at_open_ &= now;
    if (appearing_) {
      held_at_open_ = now;
    }
    const WORD live = now & ~held_at_open_;
    io.AddKeyEvent(ImGuiKey_GamepadDpadUp, (live & XINPUT_GAMEPAD_DPAD_UP) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadDpadDown, (live & XINPUT_GAMEPAD_DPAD_DOWN) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, (live & XINPUT_GAMEPAD_DPAD_LEFT) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadDpadRight, (live & XINPUT_GAMEPAD_DPAD_RIGHT) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadFaceDown, (live & XINPUT_GAMEPAD_A) != 0);
    if (fresh & ~held_at_open_ & XINPUT_GAMEPAD_B) {
      close_ = true;
    }
    // LB / RB switch tabs.
    if (fresh & XINPUT_GAMEPAD_LEFT_SHOULDER) {
      tab_request_ = (tab_ + kTabs - 1) % kTabs;
    }
    if (fresh & XINPUT_GAMEPAD_RIGHT_SHOULDER) {
      tab_request_ = (tab_ + 1) % kTabs;
    }
    pad_prev_ = now;
  }

  // One tab: selected by a click, or by LB/RB through tab_request_.
  bool Tab(int index, const char* label, const char* id) {
    const std::string text = std::format("{}###{}", label, id);
    const ImGuiTabItemFlags flags = tab_request_ == index ? ImGuiTabItemFlags_SetSelected : 0;
    if (!ImGui::BeginTabItem(text.c_str(), nullptr, flags)) {
      return false;
    }
    tab_ = index;
    ImGui::Spacing();
    return true;
  }

  void DrawContents(MarsroverSettings& s) {
    if (ImGui::BeginTabBar("tabs")) {
      if (Tab(0, Tr("Início", "Start"), "start")) {
        DrawStart(s);
        ImGui::EndTabItem();
      }
      if (Tab(1, Tr("Gráficos", "Graphics"), "graphics")) {
        DrawGraphics(s);
        ImGui::EndTabItem();
      }
      if (Tab(2, "Kinect", "kinect")) {
        DrawKinect(s);
        ImGui::EndTabItem();
      }
      if (Tab(3, Tr("Controle", "Gamepad"), "gamepad")) {
        DrawGamepad(s);
        ImGui::EndTabItem();
      }
      ImGui::EndTabBar();
    }
    tab_request_ = -1;
    DrawFooter(s);
  }

  void DrawStart(MarsroverSettings& s) {
    Checkbox(s.quick_start,
             Tr("Início rápido (pula os vídeos e entra direto na missão)",
               "Quick start (skip the movies and go straight to the mission)"));
    if (s.quick_start.IsRestartPending()) {
      ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "%s",
                         Tr("Vale a partir da próxima vez que o jogo abrir.",
                           "Applies the next time the game starts."));
    }
    Checkbox(s.skip_intro,
             Tr("Pular a cena da cápsula chegando a Marte (o A também pula)",
               "Skip the cinematic of the capsule reaching Mars (A also skips it)"));
    {
      const int monitor = s.monitor.Get();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(Tr("Monitor:", "Monitor:"));
      ImGui::SameLine();
      const std::string text =
          monitor == 0 ? std::string(Tr("automático", "automatic")) : std::to_string(monitor);
      bool minus = false, plus = false;
      if (Stepper("monitor", text, &minus, &plus)) {
        Change(s.monitor, std::clamp(monitor + (plus ? 1 : -1), 0, 16));
      }
    }
    {
      const std::string lang = s.language.Get();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(Tr("Idioma:", "Language:"));
      ImGui::SameLine();
      if (ImGui::RadioButton(Tr("Automático", "Automatic"), lang == "auto")) {
        Change(s.language, std::string("auto"));
      }
      ImGui::SameLine();
      if (ImGui::RadioButton("Português", lang == "pt")) {
        Change(s.language, std::string("pt"));
      }
      ImGui::SameLine();
      if (ImGui::RadioButton("English", lang == "en")) {
        Change(s.language, std::string("en"));
      }
    }

  }

  void DrawGraphics(MarsroverSettings& s) {
    rex::ui::IUISystem* ui = g_ui.load();
    const ImVec4 kNote(1.0f, 0.8f, 0.3f, 1.0f);
    bool restart = false;

    // Display mode: borderless fullscreen or a window (applies at once).
    const bool fullscreen = BoolOf(g_fullscreen);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(Tr("Exibição:", "Display:"));
    ImGui::SameLine();
    if (ImGui::RadioButton(Tr("Tela cheia", "Fullscreen"), fullscreen)) {
      ChangeText(g_fullscreen, "true");
    }
    ImGui::SameLine();
    if (ImGui::RadioButton(Tr("Janela", "Window"), !fullscreen) && fullscreen &&
        ChangeText(g_fullscreen, "false") && ui) {
      ui->PostTask([ui] { CenterGameWindow(*ui); });
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", Tr("(ou Alt+Enter)", "(or Alt+Enter)"));

    // Window size (window mode only; the border can be dragged too).
    {
      Size current{IntOf(g_window_width, 0), IntOf(g_window_height, 0)};
      if (current.w <= 0 || current.h <= 0) {
        current = {1280, 720};  // 0 = the video mode, which we keep at 720p.
      }
      // A window resized by its border: show the size it has now.
      if (HWND hwnd = (!fullscreen && ui) ? GameWindow(*ui) : nullptr) {
        RECT client{};
        if (!IsIconic(hwnd) && GetClientRect(hwnd, &client) && client.right > 0 && client.bottom > 0) {
          current = {static_cast<int>(client.right), static_cast<int>(client.bottom)};
        }
      }
      ImGui::BeginDisabled(fullscreen || !ui);
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(Tr("Tamanho da janela:", "Window size:"));
      ImGui::SameLine();
      bool minus = false, plus = false;
      if (Stepper("window_size", std::format("{} x {}", current.w, current.h), &minus, &plus) &&
          ui) {
        // The next bigger or smaller size (a size dragged by hand lies between two).
        const std::vector<Size> sizes = FittingSizes(*ui, current);
        Size wanted = current;
        if (plus) {
          for (auto it = sizes.begin(); it != sizes.end(); ++it) {
            if (it->w > current.w) { wanted = *it; break; }
          }
        } else {
          for (auto it = sizes.rbegin(); it != sizes.rend(); ++it) {
            if (it->w < current.w) { wanted = *it; break; }
          }
        }
        if (wanted.w != current.w || wanted.h != current.h) {
          ChangeText(g_window_width, std::to_string(wanted.w), false);
          ChangeText(g_window_height, std::to_string(wanted.h));
          // The size is applied by tasks queued on the UI thread; center after them.
          ui->PostTask([ui] { CenterGameWindow(*ui); });
        }
      }
      ImGui::EndDisabled();
      if (fullscreen) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", Tr("(no modo janela)", "(in window mode)"));
      }
    }

    // Draw resolution: the runtime's integer scale of the game's 1280x720.
    {
      const int scale = std::max(IntOf(g_scale_x, 1), IntOf(g_scale_y, 1));
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(Tr("Resolução interna:", "Render resolution:"));
      ImGui::SameLine();
      std::string text = std::format("{}x  ({} x {})", scale, 1280 * scale, 720 * scale);
      if (scale == 1) {
        text += Tr("  original", "  original");
      }
      bool minus = false, plus = false;
      if (Stepper("scale", text, &minus, &plus)) {
        const std::string next = std::to_string(std::clamp(scale + (plus ? 1 : -1), 1, 3));
        ChangeText(g_scale_x, next, false);
        ChangeText(g_scale_y, next);
      }
      restart |= RestartPending(g_scale_x) || RestartPending(g_scale_y);
    }

    // Anti-aliasing: the runtime's FXAA on the final image.
    {
      const std::string effect = TextOf(g_post_effect);
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(Tr("Suavização:", "Anti-aliasing:"));
      ImGui::SameLine();
      if (ImGui::RadioButton(Tr("Nenhuma", "None"), effect == "none" || effect.empty())) {
        ChangeText(g_post_effect, "none");
      }
      ImGui::SameLine();
      if (ImGui::RadioButton("FXAA", effect == "fxaa")) {
        ChangeText(g_post_effect, "fxaa");
      }
      ImGui::SameLine();
      if (ImGui::RadioButton(Tr("FXAA forte", "FXAA strong"), effect == "fxaa_extreme")) {
        ChangeText(g_post_effect, "fxaa_extreme");
      }
      restart |= RestartPending(g_post_effect);
    }

    // Anisotropic filtering (-1 the game's choice, 0 off, 1..5 = 1x..16x).
    {
      const int aniso = std::clamp(IntOf(g_aniso, 3), -1, 5);
      static const char* const kAniso[] = {"1x", "2x", "4x", "8x", "16x"};
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(Tr("Filtro anisotrópico:", "Anisotropic filtering:"));
      ImGui::SameLine();
      const std::string text = aniso < 0    ? std::string(Tr("do jogo", "game's"))
                               : aniso == 0 ? std::string(Tr("desligado", "off"))
                                            : std::string(kAniso[aniso - 1]);
      bool minus = false, plus = false;
      if (Stepper("aniso", text, &minus, &plus)) {
        ChangeText(g_aniso, std::to_string(std::clamp(aniso + (plus ? 1 : -1), -1, 5)));
      }
    }

    // Frame rate (step 6.7): marsrover.fps and the runtime's vsync, at once.
    {
      static constexpr int kRates[] = {30, 60, 120, 144, 240};
      const int fps = s.fps.Get();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(Tr("Taxa de quadros:", "Frame rate:"));
      ImGui::SameLine();
      std::string text = std::format("{} FPS", fps);
      if (fps <= 30) {
        text += Tr("  original", "  original");
      }
      bool minus = false, plus = false;
      if (Stepper("fps", text, &minus, &plus)) {
        int next = fps;
        if (plus) {
          for (const int r : kRates) {
            if (r > fps) { next = r; break; }
          }
        } else {
          for (auto it = std::rbegin(kRates); it != std::rend(kRates); ++it) {
            if (*it < fps) { next = *it; break; }
          }
        }
        if (next != fps) {
          Change(s.fps, next);
        }
      }
      ImGui::SameLine();
      ImGui::TextDisabled(Tr("(agora: %.0f)", "(now: %.0f)"), MarsroverMeasuredFps());
    }
    {
      const bool vsync = BoolOf(g_vsync);
      bool value = vsync;
      if (ImGui::Checkbox(Tr("Sincronia vertical (vsync)", "Vertical sync (vsync)"), &value)) {
        ChangeText(g_vsync, value ? "true" : "false");
      }
      // The window's monitor shows at most its own refresh rate.
      int refresh = 0;
      if (HWND hwnd = ui ? GameWindow(*ui) : nullptr) {
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info) &&
            EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode)) {
          refresh = static_cast<int>(mode.dmDisplayFrequency);
        }
      }
      ImGui::SameLine();
      if (refresh > 1) {
        ImGui::TextDisabled(Tr("(monitor: %d Hz)", "(monitor: %d Hz)"), refresh);
      }
      if (vsync && refresh > 1 && s.fps.Get() > refresh) {
        ImGui::TextDisabled("%s", Tr("Com vsync, o máximo é a taxa do monitor.",
                                     "With vsync, the most is the monitor's rate."));
      }
      if (!vsync) {
        ImGui::TextDisabled("%s", Tr("Sem vsync a imagem pode cortar; o jogo limita a taxa sozinho.",
                                     "Without vsync the image may tear; the game holds the rate itself."));
      }
      if (s.fps.Get() > 30) {
        ImGui::TextDisabled("%s", Tr("Acima de 30 FPS com o Kinect ainda não foi testado.",
                                     "Above 30 FPS with the Kinect is not tested yet."));
      }
    }

    Checkbox(g_letterbox, Tr("Manter a proporção 16:9 (faixas pretas)",
                            "Keep the 16:9 shape (black bars)"));

    if (restart) {
      ImGui::TextColored(kNote, "%s",
                         Tr("Resolução interna e suavização valem a partir da próxima vez que o jogo abrir.",
                           "Render resolution and anti-aliasing apply the next time the game starts."));
    }
  }

  void DrawKinect(MarsroverSettings& s) {
    {
      const kinect::Status status = kinect::GetStatus();
      std::string line = std::format("{} {}", Tr("Sensor:", "Sensor:"), KinectStatusText(status));
      if (status == kinect::Status::kRunning) {
        const uint32_t players = kinect::LastTrackedCount();
        line += std::format(" | {} {}", players,
                            players == 1 ? Tr("jogador", "player") : Tr("jogadores", "players"));
        int angle = 0;
        if (kinect::GetElevation(&angle)) {
          line += std::format(" | {} {}°", Tr("inclinação", "tilt"), angle);
        }
      }
      ImGui::TextUnformatted(line.c_str());
      ImGui::TextDisabled("%s %s | %s %s", Tr("Controlando:", "Driving:"),
                          MarsroverSkeletonFromKinect() ? "Kinect" : Tr("controle", "gamepad"),
                          Tr("modo", "mode"),
                          MarsroverBodyMode() ? Tr("corpo", "body") : Tr("mãos", "hands"));
    }
    Checkbox(s.kinect, Tr("Usar o Kinect", "Use the Kinect"),
             Tr("(desligado: só o controle)", "(off: gamepad only)"));
    ImGui::BeginDisabled(!s.kinect.Get());
    Checkbox(s.kinect_smooth, Tr("Suavizar os movimentos", "Smooth the movements"));
    Checkbox(s.kinect_depth, Tr("Imagem do jogador no quadro \"User\"", "Player image in the \"User\" frame"));
    Checkbox(s.kinect_tilt, Tr("Motor de inclinação", "Tilt motor"));
    ImGui::BeginDisabled(!s.kinect_tilt.Get());
    Checkbox(s.kinect_autotilt, Tr("Inclinação automática (enquadra o jogador)",
                                  "Automatic tilt (frames the player)"));
    {
      int angle = 0;
      const bool known = kinect::GetElevation(&angle);
      ImGui::BeginDisabled(!known);
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(Tr("Inclinar agora:", "Tilt now:"));
      ImGui::SameLine();
      bool minus = false, plus = false;
      if (Stepper("tilt", known ? std::format("{}°", angle) : std::string("--"), &minus, &plus)) {
        kinect::RequestElevation(angle + (plus ? 3 : -3));
      }
      ImGui::EndDisabled();
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();

  }

  void DrawGamepad(MarsroverSettings& s) {
    Checkbox(s.menu_dpad, Tr("Menus pelo D-pad (A confirma, B volta)",
                            "Menus by D-pad (A confirms, B goes back)"));
    Checkbox(s.auto_mode, Tr("Trocar mãos/corpo sozinho em cada fase",
                            "Switch hands/body by itself at each phase"));
    {
      const double curve = s.stick_curve.Get();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(Tr("Curva do analógico (cursor):", "Stick curve (cursor):"));
      ImGui::SameLine();
      bool minus = false, plus = false;
      if (Stepper("curve", std::format("{:.2f}", curve), &minus, &plus)) {
        Change(s.stick_curve, std::clamp(curve + (plus ? 0.25 : -0.25), 1.0, 4.0));
      }
      ImGui::SameLine();
      ImGui::TextDisabled("%s", Tr("(1 = linear)", "(1 = linear)"));
    }
    Checkbox(s.background_input, Tr("Ler o controle com a janela fora de foco",
                                   "Read the gamepad when the window is not focused"));

  }

  void DrawFooter(MarsroverSettings& s) {
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextDisabled("%s", Tr("Salvo automaticamente em marsrover.toml. F1 ou View + Start abre e fecha.",
                                "Saved automatically in marsrover.toml. F1 or View + Start opens and closes."));
    ImGui::TextDisabled("%s", Tr("Controle: LB/RB trocam de aba, D-pad escolhe, A confirma, B fecha.",
                                "Gamepad: LB/RB switch tabs, D-pad moves, A confirms, B closes."));
    if (ImGui::Button(Tr("Restaurar padrões", "Restore defaults"))) {
      ResetAll(s);
    }
    ImGui::SameLine();
    if (ImGui::Button(Tr("Fechar (B)", "Close (B)"))) {
      close_ = true;
    }
    if (appearing_) {
      ImGui::SetItemDefaultFocus();
    }
  }

  static constexpr int kTabs = 4;
  int tab_ = 0;
  int tab_request_ = -1;
  bool appearing_ = false;
  bool close_ = false;
  WORD pad_prev_ = 0;
  WORD held_at_open_ = 0;
};

std::unique_ptr<rex::ui::IDialog> MakeSettingsWindow(rex::ui::IUISystem&) {
  return std::make_unique<SettingsWindow>();
}

}  // namespace

// ---------------------------------------------------------------------------

MarsroverSettings::MarsroverSettings() : SettingOwner("marsrover") { g_settings = this; }

MarsroverSettings::~MarsroverSettings() {
  MarsroverSettingsRelease();
  g_settings = nullptr;
}

rex::Result<void> MarsroverSettingsConfigure(MarsroverSettings& settings,
                                             rex::SettingsRegistry& registry) {
  if (auto result = registry.Register(settings); !result) {
    return result;
  }
  // The runtime's pads come from XInput, not SDL3. With SDL3 a pad read (game
  // thread, XamInputGetState) holds the input system's mutex while it waits for
  // SDL_PumpEvents on the UI thread, and closing the settings window releases
  // the input block on the UI thread under that same mutex: a deadlock (log
  // 092, "window closed" then Windows ends the hung app). XInput never calls
  // the UI thread. Our own pad code reads XInput too. The file
  // ([hid] drivers) or --hid.drivers can still choose another driver.
  {
    auto result = registry.SetText(rex::SettingLayer::kTitle, "hid.drivers", "xinput");
    g_legacy_notes.push_back(std::format("runtime pads: hid.drivers = xinput (title default) {}",
                                         result ? "applied" : result.error().message));
  }
  // The game always sees a 1280x720 video mode, as on the Xbox. Unpinned, the
  // runtime would hand it the window size (ui.window_width/height) instead.
  for (const auto& [name, value] : {std::pair{"ui.video_mode_width", "1280"},
                                    std::pair{"ui.video_mode_height", "720"}}) {
    auto result = registry.SetText(rex::SettingLayer::kTitle, name, value);
    g_legacy_notes.push_back(std::format("video mode: {} = {} (title default) {}", name, value,
                                         result ? "applied" : result.error().message));
  }
  for (const Legacy& legacy : kLegacy) {
    char buf[64] = {};
    if (!GetEnvironmentVariableA(legacy.env, buf, sizeof(buf))) {
      continue;
    }
    auto result = registry.SetText(rex::SettingLayer::kEnvironment, legacy.name, buf);
    g_legacy_notes.push_back(std::format("old variable {}={} -> {} {}", legacy.env, buf, legacy.name,
                                         result ? "applied" : result.error().message));
  }
  return rex::Ok();
}

void MarsroverSettingsInit(MarsroverSettings& s, rex::ui::IUISystem& ui) {
  for (const std::string& note : g_legacy_notes) {
    REXLOG_CAT_INFO(::rex::log::cpu, "[settings] {}", note);
  }
  g_legacy_notes.clear();

  // The Kinect worker reads its own atomics (it builds without rex headers).
  kinect::Options& k = kinect::GetOptions();
  g_binds.push_back(s.kinect.Bind([&k](const bool& v) { k.enabled = v; }));
  g_binds.push_back(s.kinect_smooth.Bind([&k](const bool& v) { k.smooth = v; }));
  g_binds.push_back(s.kinect_depth.Bind([&k](const bool& v) { k.depth = v; }));
  g_binds.push_back(s.kinect_tilt.Bind([&k](const bool& v) { k.tilt = v; }));
  g_binds.push_back(s.kinect_autotilt.Bind([&k](const bool& v) { k.autotilt = v; }));

  REXLOG_CAT_INFO(::rex::log::cpu,
                  "[settings] quick_start {} skip_intro {} | kinect {} smooth {} depth {} tilt {} autotilt {} | "
                  "menu_dpad {} auto_mode {} stick_curve {:.2f} background_input {} | monitor {} "
                  "language {} | file {}",
                  s.quick_start.Get(), s.skip_intro.Get(), s.kinect.Get(), s.kinect_smooth.Get(), s.kinect_depth.Get(),
                  s.kinect_tilt.Get(), s.kinect_autotilt.Get(), s.menu_dpad.Get(),
                  s.auto_mode.Get(), s.stick_curve.Get(), s.background_input.Get(),
                  s.monitor.Get(), s.language.Get(), REX_PATHS().config_file.Get().string());

  FindGraphicsSettings();
  {
    std::string line;
    for (const Named* n : kGraphics) {
      line += std::format(" {}={}", n->name, TextOf(*n));
    }
    REXLOG_CAT_INFO(::rex::log::cpu, "[settings] graphics:{} marsrover.fps={}", line, s.fps.Get());
  }

  // Step 6.7: the frame rate follows marsrover.fps and gpu.vsync, from the
  // window, the file or anywhere else.
  {
    static std::atomic<int> fps{30};
    static std::atomic<bool> vsync{true};
    rex::Setting<bool>* vsync_setting = nullptr;
    if (g_vsync.setting && g_vsync.setting->GetType() == rex::SettingType::kBool) {
      vsync_setting = static_cast<rex::Setting<bool>*>(g_vsync.setting);
      vsync = vsync_setting->Get();
    }
    g_binds.push_back(s.fps.Bind([](const i32& v) {  // Applies both once now.
      fps = v;
      MarsroverFpsApply(fps, vsync);
    }));
    if (vsync_setting) {
      g_binds.push_back(vsync_setting->OnChange([](const bool& v) {
        vsync = v;
        MarsroverFpsApply(fps, vsync);
      }));
    }
  }

  if (ui.IsHeadless()) {
    return;
  }
  g_ui = &ui;
  g_binds.push_back(ui.AddEventListener(g_fullscreen_hotkey));
  const bool ran = ui.RunSynchronous([&ui] {
    // A readable font for the window (the runtime's is a 10 px pixel font).
    char windows[MAX_PATH] = {};
    GetWindowsDirectoryA(windows, sizeof(windows));
    const std::string font = std::string(windows) + "\\Fonts\\segoeui.ttf";
    if (GetFileAttributesA(font.c_str()) != INVALID_FILE_ATTRIBUTES) {
      ImFontConfig config;
      config.OversampleH = config.OversampleV = 1;
      g_font = ui.GetFonts().AddFontFromFileTTF(font.c_str(), 18.0f, &config);
    }
    const rex::ui::OverlayConfig overlays[] = {
        {kOverlayName, rex::KeyChord{rex::VirtualKey::kF1}, &MakeSettingsWindow},
    };
    auto result = ui.AddOverlays(overlays);
    REXLOG_CAT_INFO(::rex::log::cpu, "[settings] window on F1 (ui.bind.{}) {}, font {}",
                    kOverlayName, result ? "added" : result.error().message,
                    g_font ? "Segoe UI" : "default");
  });
  if (!ran) {
    REXLOG_CAT_WARN(::rex::log::cpu, "[settings] UI thread not running: no settings window");
  }
  // Tests: MARSROVER_SETTINGS_AT=N[,M...] toggles the window N (then M...)
  // seconds after start-up: "7,12" opens it at 7 s and closes it at 12 s.
  char buf[64] = {};
  if (GetEnvironmentVariableA("MARSROVER_SETTINGS_AT", buf, sizeof(buf))) {
    std::vector<int> times;
    for (const char* p = buf; *p;) {
      const int seconds = std::atoi(p);
      if (seconds > 0) times.push_back(seconds);
      p = std::strchr(p, ',');
      if (!p) break;
      ++p;
    }
    if (!times.empty()) {
      std::thread([times] {
        int elapsed = 0;
        for (const int t : times) {
          if (t > elapsed) Sleep(static_cast<DWORD>(t - elapsed) * 1000);
          elapsed = std::max(elapsed, t);
          if (MarsroverSettingsOpen()) {
            g_close_request = true;  // The window's own close path (B, X, Close).
          } else {
            MarsroverSettingsToggle();
          }
        }
      }).detach();
    }
  }
}

void MarsroverSettingsRelease() {
  g_binds.clear();
  g_ui = nullptr;
}

// ---------------------------------------------------------------------------
// Accessors (marsrover_options.h).

bool MarsroverQuickStart() {
  MarsroverSettings* s = g_settings.load();
  return s && s->quick_start.Get();
}

bool MarsroverSkipIntro() {
  MarsroverSettings* s = g_settings.load();
  return s && s->skip_intro.Get();
}

bool MarsroverMenuDpad() {
  MarsroverSettings* s = g_settings.load();
  return !s || s->menu_dpad.Get();
}

bool MarsroverAutoMode() {
  MarsroverSettings* s = g_settings.load();
  return !s || s->auto_mode.Get();
}

float MarsroverStickCurve() {
  MarsroverSettings* s = g_settings.load();
  return s ? static_cast<float>(s->stick_curve.Get()) : 2.0f;
}

bool MarsroverBackgroundInput() {
  MarsroverSettings* s = g_settings.load();
  return s && s->background_input.Get();
}

void MarsroverCenterWindow() {
  rex::ui::IUISystem* ui = g_ui.load();
  if (!ui || BoolOf(g_fullscreen)) {
    return;
  }
  ui->PostTask([ui] { CenterGameWindow(*ui); });
}

bool MarsroverSettingsOpen() { return NowMs() - g_last_draw_ms.load() < 250; }

void MarsroverSettingsToggle() {
  rex::ui::IUISystem* ui = g_ui.load();
  if (!ui) {
    return;
  }
  REXLOG_CAT_INFO(::rex::log::cpu, "[settings] toggling the window (pad combo or test timer)");
  ui->PostTask([ui] { ui->ToggleOverlay(kOverlayName); });
}
