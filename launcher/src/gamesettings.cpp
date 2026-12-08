// Mars Rover Landing PC launcher: the game's settings, before playing.
//
// The game keeps its settings in marsrover.toml next to marsrover.exe (the
// ReXGlue settings registry writes it; the game's F1 window edits it). The
// launcher reads and writes the same file, so both show the same values. Only
// the keys below are touched; every other line of the file is kept. A key
// that is absent means the game's default, so "Restore defaults" removes keys.

#include "launcher.h"

#include <algorithm>
#include <fstream>
#include <sstream>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <imgui.h>

namespace {

// ---------------------------------------------------------------------------
// A small TOML model: enough for the file toml++ writes (tables and
// "key = value" lines; values kept as written).

struct TomlTable {
  std::string name;  // "" = root, "gpu.xenos"
  std::vector<std::pair<std::string, std::string>> keys;
};

std::string Trim(std::string s) {
  size_t a = s.find_first_not_of(" \t\r\n");
  size_t b = s.find_last_not_of(" \t\r\n");
  return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

class Toml {
 public:
  bool Load(const fs::path& path) {
    tables_.clear();
    tables_.push_back({"", {}});
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::string line, pending_key, pending_value;
    int depth = 0;
    while (std::getline(in, line)) {
      if (depth > 0) {  // inside a multi-line array
        pending_value += "\n" + line;
        depth += Brackets(line);
        if (depth <= 0) tables_.back().keys.push_back({pending_key, pending_value});
        continue;
      }
      std::string t = Trim(line);
      if (t.empty() || t[0] == '#') continue;
      if (t[0] == '[') {
        size_t end = t.find(']');
        tables_.push_back({Trim(t.substr(1, end - 1)), {}});
        continue;
      }
      size_t eq = t.find('=');
      if (eq == std::string::npos) continue;
      std::string key = Trim(t.substr(0, eq));
      std::string value = Trim(t.substr(eq + 1));
      depth = value.size() && value[0] == '[' ? Brackets(value) : 0;
      if (depth > 0) {
        pending_key = key;
        pending_value = value;
      } else {
        tables_.back().keys.push_back({key, value});
      }
    }
    return true;
  }

  bool Save(const fs::path& path) const {
    std::ostringstream out;
    bool first = true;
    for (auto& t : tables_) {
      if (t.keys.empty()) continue;
      if (!t.name.empty()) {
        if (!first) out << "\n";
        out << "[" << t.name << "]\n";
      }
      for (auto& [k, v] : t.keys) out << k << " = " << v << "\n";
      first = false;
    }
    fs::path tmp = path;
    tmp += L".launcher";
    {
      std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
      if (!f) return false;
      f << out.str();
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    return !ec;
  }

  const std::string* Get(const std::string& table, const std::string& key) const {
    for (auto& t : tables_)
      if (t.name == table)
        for (auto& [k, v] : t.keys)
          if (k == key) return &v;
    return nullptr;
  }

  void Set(const std::string& table, const std::string& key, const std::string& raw) {
    for (auto& t : tables_)
      if (t.name == table) {
        for (auto& [k, v] : t.keys)
          if (k == key) {
            v = raw;
            return;
          }
        t.keys.push_back({key, raw});
        return;
      }
    tables_.push_back({table, {{key, raw}}});
  }

  void Remove(const std::string& table, const std::string& key) {
    for (auto& t : tables_)
      if (t.name == table) std::erase_if(t.keys, [&](auto& kv) { return kv.first == key; });
  }

 private:
  static int Brackets(const std::string& s) {
    int d = 0;
    bool quote = false;
    char q = 0;
    for (char c : s) {
      if (quote) {
        if (c == q) quote = false;
      } else if (c == '\'' || c == '"') {
        quote = true;
        q = c;
      } else if (c == '[') {
        ++d;
      } else if (c == ']') {
        --d;
      }
    }
    return d;
  }

  std::vector<TomlTable> tables_;
};

// ---------------------------------------------------------------------------
// The settings the launcher offers: the same as the game's F1 window.

struct Key {
  const char* table;
  const char* key;
};
// marsrover.* (the game's own) and the runtime's ui.* and gpu.* settings.
constexpr Key kQuickStart{"marsrover", "quick_start"}, kSkipIntro{"marsrover", "skip_intro"},
    kMonitor{"marsrover", "monitor"}, kLanguage{"marsrover", "language"}, kFps{"marsrover", "fps"},
    kKinect{"marsrover", "kinect"}, kKinectSmooth{"marsrover", "kinect_smooth"},
    kKinectDepth{"marsrover", "kinect_depth"}, kKinectTilt{"marsrover", "kinect_tilt"},
    kKinectAutotilt{"marsrover", "kinect_autotilt"}, kMenuDpad{"marsrover", "menu_dpad"},
    kAutoMode{"marsrover", "auto_mode"}, kStickCurve{"marsrover", "stick_curve"},
    kBackgroundInput{"marsrover", "background_input"}, kFullscreen{"ui", "fullscreen"},
    kWindowW{"ui", "window_width"}, kWindowH{"ui", "window_height"}, kScaleX{"gpu", "resolution_scale_x"},
    kScaleY{"gpu", "resolution_scale_y"}, kAniso{"gpu", "anisotropic_override"}, kVsync{"gpu", "vsync"},
    kPostEffect{"gpu.xenos", "swap_post_effect"}, kLetterbox{"gpu.xenos", "present_letterbox"};
constexpr Key kAllKeys[] = {kQuickStart, kSkipIntro, kMonitor,     kLanguage,      kFps,       kKinect,
                            kKinectSmooth, kKinectDepth, kKinectTilt, kKinectAutotilt, kMenuDpad, kAutoMode,
                            kStickCurve, kBackgroundInput, kFullscreen, kWindowW,    kWindowH,  kScaleX,
                            kScaleY,     kAniso,        kVsync,       kPostEffect,    kLetterbox};

struct WindowSize {
  int w, h;
};
constexpr WindowSize kWindowSizes[] = {{960, 540},   {1024, 576},  {1280, 720},  {1366, 768}, {1600, 900},
                                       {1920, 1080}, {2560, 1440}, {3200, 1800}, {3840, 2160}};
constexpr int kRates[] = {30, 60, 120, 144, 240};

Toml g_toml;
fs::path g_toml_path;
fs::file_time_type g_toml_time{};
int g_tab = 0;

struct MonitorInfo {
  int number;  // \\.\DISPLAY<n>
  int w, h, hz;
  bool primary;
};
std::vector<MonitorInfo> g_monitors;

void ListMonitors() {
  g_monitors.clear();
  EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM) -> BOOL {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(m, &mi)) return TRUE;
    std::wstring dev = mi.szDevice;
    size_t p = dev.find(L"DISPLAY");
    if (p == std::wstring::npos) return TRUE;
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm);
    g_monitors.push_back({_wtoi(dev.c_str() + p + 7), int(dm.dmPelsWidth), int(dm.dmPelsHeight),
                          int(dm.dmDisplayFrequency), (mi.dwFlags & MONITORINFOF_PRIMARY) != 0});
    return TRUE;
  }, 0);
  std::sort(g_monitors.begin(), g_monitors.end(), [](auto& a, auto& b) { return a.number < b.number; });
}

// Typed access with the game's defaults.
bool GetBool(Key k, bool def) {
  const std::string* v = g_toml.Get(k.table, k.key);
  return v ? *v == "true" : def;
}
int GetInt(Key k, int def) {
  const std::string* v = g_toml.Get(k.table, k.key);
  return v ? atoi(v->c_str()) : def;
}
double GetFloat(Key k, double def) {
  const std::string* v = g_toml.Get(k.table, k.key);
  return v ? atof(v->c_str()) : def;
}
std::string GetString(Key k, const char* def) {
  const std::string* v = g_toml.Get(k.table, k.key);
  if (!v || v->size() < 2) return def;
  return v->substr(1, v->size() - 2);  // 'text' or "text"
}

void Store() {
  if (!g_toml.Save(g_toml_path)) Log("could not write " + U8(g_toml_path));
  std::error_code ec;
  g_toml_time = fs::last_write_time(g_toml_path, ec);
}
void SetBool(Key k, bool v) {
  g_toml.Set(k.table, k.key, v ? "true" : "false");
  Store();
}
void SetInt(Key k, int v) {
  g_toml.Set(k.table, k.key, std::to_string(v));
  Store();
}
void SetFloat(Key k, double v) {
  g_toml.Set(k.table, k.key, Format("%.2f", v));
  Store();
}
void SetString(Key k, const std::string& v) {
  g_toml.Set(k.table, k.key, "'" + v + "'");
  Store();
}

// ---------------------------------------------------------------------------
// Widgets.

float g_label_w = 0;

void Label(const char* text) {
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(text);
  ImGui::SameLine(g_label_w);
}

// "-  value  +"; returns -1, 0 or +1.
int Stepper(const char* id, const std::string& value, float width = 0) {
  int r = 0;
  ImGui::PushID(id);
  if (ImGui::Button("-")) r = -1;
  ImGui::SameLine();
  float w = width ? width : ImGui::CalcTextSize(value.c_str()).x + ImGui::GetStyle().FramePadding.x * 2;
  ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.5f, 0.5f));
  ImGui::BeginDisabled();
  ImGui::Button(value.c_str(), ImVec2(w, 0));
  ImGui::EndDisabled();
  ImGui::PopStyleVar();
  ImGui::SameLine();
  if (ImGui::Button("+")) r = 1;
  ImGui::PopID();
  return r;
}

void Check(Key k, bool def, const char* text) {
  bool v = GetBool(k, def);
  if (ImGui::Checkbox(text, &v)) SetBool(k, v);
}

void Note(const char* text) {
  ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.62f, 0.62f, 0.66f, 1.0f));
  ImGui::PushTextWrapPos(0);
  ImGui::TextUnformatted(text);
  ImGui::PopTextWrapPos();
  ImGui::PopStyleColor();
}

const MonitorInfo* FindMonitor(int number) {
  for (auto& m : g_monitors)
    if (m.number == number) return &m;
  return nullptr;
}

std::string MonitorText(int number) {
  if (number == 0) return L("automático", "automatic");
  const MonitorInfo* m = FindMonitor(number);
  if (!m) return Format(L("%d (desconectado: abre no principal)", "%d (not connected: opens on the main one)"), number);
  return Format("%d  (%dx%d, %d Hz%s)", number, m->w, m->h, m->hz, m->primary ? L(", principal", ", main") : "");
}

void DrawStart() {
  Check(kQuickStart, false, L("Início rápido (pula os vídeos e entra direto na missão)",
                              "Quick start (skips the movies and goes straight to the mission)"));
  Check(kSkipIntro, false, L("Pular a cena da cápsula chegando a Marte (o A também pula)",
                             "Skip the cinematic of the capsule reaching Mars (A skips it too)"));
  ImGui::Spacing();
  {
    int monitor = GetInt(kMonitor, 2);
    Label(L("Monitor:", "Monitor:"));
    if (int d = Stepper("monitor", MonitorText(monitor))) SetInt(kMonitor, std::clamp(monitor + d, 0, 16));
  }
  {
    std::string lang = GetString(kLanguage, "auto");
    Label(L("Idioma das configurações:", "Settings language:"));
    if (ImGui::RadioButton(L("Automático", "Automatic"), lang == "auto")) SetString(kLanguage, "auto");
    ImGui::SameLine();
    if (ImGui::RadioButton("Português", lang == "pt")) SetString(kLanguage, "pt");
    ImGui::SameLine();
    if (ImGui::RadioButton("English", lang == "en")) SetString(kLanguage, "en");
  }
}

void DrawGraphics() {
  const bool fullscreen = GetBool(kFullscreen, true);
  Label(L("Exibição:", "Display:"));
  if (ImGui::RadioButton(L("Tela cheia", "Fullscreen"), fullscreen)) SetBool(kFullscreen, true);
  ImGui::SameLine();
  if (ImGui::RadioButton(L("Janela", "Window"), !fullscreen)) SetBool(kFullscreen, false);
  ImGui::SameLine();
  ImGui::TextDisabled("%s", L("(no jogo, Alt+Enter troca)", "(in game, Alt+Enter switches)"));
  {
    int w = GetInt(kWindowW, 0), h = GetInt(kWindowH, 0);
    if (w <= 0 || h <= 0) w = 1280, h = 720;
    int index = 2;
    for (int i = 0; i < (int)std::size(kWindowSizes); ++i)
      if (kWindowSizes[i].w == w && kWindowSizes[i].h == h) index = i;
    ImGui::BeginDisabled(fullscreen);
    Label(L("Tamanho da janela:", "Window size:"));
    if (int d = Stepper("winsize", Format("%d x %d", w, h), 130 * ImGui::GetStyle().FontScaleDpi)) {
      index = std::clamp(index + d, 0, (int)std::size(kWindowSizes) - 1);
      g_toml.Set(kWindowW.table, kWindowW.key, std::to_string(kWindowSizes[index].w));
      SetInt(kWindowH, kWindowSizes[index].h);
    }
    ImGui::EndDisabled();
  }
  {
    int scale = std::clamp(std::max(GetInt(kScaleX, 1), GetInt(kScaleY, 1)), 1, 3);
    Label(L("Resolução interna:", "Render resolution:"));
    std::string text = Format("%dx  (%d x %d)%s", scale, 1280 * scale, 720 * scale,
                              scale == 1 ? L("  original", "  original") : "");
    if (int d = Stepper("scale", text)) {
      int next = std::clamp(scale + d, 1, 3);
      g_toml.Set(kScaleX.table, kScaleX.key, std::to_string(next));
      SetInt(kScaleY, next);
    }
  }
  {
    std::string effect = GetString(kPostEffect, "none");
    Label(L("Suavização:", "Anti-aliasing:"));
    if (ImGui::RadioButton(L("Nenhuma", "None"), effect == "none" || effect.empty())) SetString(kPostEffect, "none");
    ImGui::SameLine();
    if (ImGui::RadioButton("FXAA", effect == "fxaa")) SetString(kPostEffect, "fxaa");
    ImGui::SameLine();
    if (ImGui::RadioButton(L("FXAA forte", "FXAA strong"), effect == "fxaa_extreme")) SetString(kPostEffect, "fxaa_extreme");
  }
  {
    int aniso = std::clamp(GetInt(kAniso, 3), -1, 5);
    static const char* const kAnisoText[] = {"1x", "2x", "4x", "8x", "16x"};
    Label(L("Filtro anisotrópico:", "Anisotropic filtering:"));
    std::string text = aniso < 0 ? L("do jogo", "game's") : aniso == 0 ? L("desligado", "off") : kAnisoText[aniso - 1];
    if (int d = Stepper("aniso", text, 90 * ImGui::GetStyle().FontScaleDpi)) SetInt(kAniso, std::clamp(aniso + d, -1, 5));
  }
  ImGui::Spacing();
  {
    int fps = GetInt(kFps, 30);
    Label(L("Taxa de quadros:", "Frame rate:"));
    if (int d = Stepper("fps", Format("%d FPS%s", fps, fps <= 30 ? L("  original", "  original") : ""),
                        130 * ImGui::GetStyle().FontScaleDpi)) {
      int next = fps;
      if (d > 0) {
        for (int r : kRates)
          if (r > fps) {
            next = r;
            break;
          }
      } else {
        for (int i = (int)std::size(kRates) - 1; i >= 0; --i)
          if (kRates[i] < fps) {
            next = kRates[i];
            break;
          }
      }
      SetInt(kFps, next);
    }
  }
  const bool vsync = GetBool(kVsync, true);
  Check(kVsync, true, L("Sincronia vertical (vsync)", "Vertical sync (vsync)"));
  int monitor = GetInt(kMonitor, 2);
  const MonitorInfo* m = FindMonitor(monitor ? monitor : 1);
  if (!m && !g_monitors.empty()) m = &g_monitors[0];
  if (vsync && m && GetInt(kFps, 30) > m->hz)
    Note(Format(L("Com vsync, o máximo é a taxa do monitor (%d Hz).", "With vsync, the most is the monitor's rate (%d Hz)."),
                m->hz).c_str());
  if (!vsync) Note(L("Sem vsync a imagem pode cortar; o jogo limita a taxa sozinho.",
                     "Without vsync the image may tear; the game holds the rate itself."));
  if (GetInt(kFps, 30) > 30)
    Note(L("Acima de 30 FPS com o Kinect ainda não foi testado.", "Above 30 FPS with the Kinect is not tested yet."));
  Check(kLetterbox, true, L("Manter a proporção 16:9 (faixas pretas)", "Keep the 16:9 aspect ratio (black bars)"));
}

void DrawKinect(bool runtime) {
  if (!runtime)
    Note(L("O runtime do Kinect 1.8 não está instalado: o jogo usa só o controle.",
           "The Kinect 1.8 runtime is not installed: the game uses the gamepad only."));
  Check(kKinect, true, L("Usar o Kinect (desligado: só o controle)", "Use the Kinect (off: gamepad only)"));
  Check(kKinectSmooth, true, L("Suavizar os movimentos", "Smooth the movements"));
  Check(kKinectDepth, true, L("Imagem do jogador no quadro \"User\"", "Player image in the \"User\" frame"));
  Check(kKinectTilt, true, L("Motor de inclinação", "Tilt motor"));
  Check(kKinectAutotilt, true, L("Inclinação automática (enquadra o jogador)", "Automatic tilt (frames the player)"));
}

void DrawPad() {
  Check(kMenuDpad, true, L("Menus pelo D-pad (A confirma, B volta)", "Menus by D-pad (A confirms, B goes back)"));
  Check(kAutoMode, true, L("Trocar mãos/corpo sozinho em cada fase", "Switch hands/body by itself at each phase"));
  {
    double curve = GetFloat(kStickCurve, 2.0);
    Label(L("Curva do analógico (cursor):", "Stick curve (cursor):"));
    if (int d = Stepper("curve", Format("%.2f", curve))) SetFloat(kStickCurve, std::clamp(curve + d * 0.25, 1.0, 4.0));
    ImGui::SameLine();
    ImGui::TextDisabled("%s", L("(1 = linear)", "(1 = linear)"));
  }
  Check(kBackgroundInput, false, L("Ler o controle com a janela fora de foco", "Read the gamepad when the window is not focused"));
}

}  // namespace

// Reloads marsrover.toml when the game (or anything) changed it.
void GameSettingsRefresh() {
  g_toml_path = g_paths.exe.parent_path() / L"marsrover.toml";
  std::error_code ec;
  auto t = fs::last_write_time(g_toml_path, ec);
  if (ec) t = {};
  if (t != g_toml_time || g_monitors.empty()) {
    g_toml.Load(g_toml_path);
    g_toml_time = t;
    ListMonitors();
  }
}

// --game-setting gpu.vsync=false, --game-setting marsrover.fps=60: writes one
// key of marsrover.toml (the value as TOML: true, 60, 'fxaa'), as the screen does.
bool SetGameSettingArg(const std::string& arg) {
  size_t eq = arg.find('=');
  size_t dot = arg.rfind('.', eq);
  if (eq == std::string::npos || dot == std::string::npos || dot == 0) return false;
  GameSettingsRefresh();
  g_toml.Set(Trim(arg.substr(0, dot)), Trim(arg.substr(dot + 1, eq - dot - 1)), Trim(arg.substr(eq + 1)));
  Store();
  Log("game setting " + arg);
  return true;
}

void DrawGameSettings(bool kinect_runtime) {
  GameSettingsRefresh();
  g_label_w = 230 * ImGui::GetStyle().FontScaleDpi;
  if (ImGui::BeginTabBar("game_settings")) {
    if (ImGui::BeginTabItem(L("Gráficos", "Graphics"))) {
      DrawGraphics();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(L("Início", "Start"))) {
      DrawStart();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Kinect")) {
      DrawKinect(kinect_runtime);
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(L("Controle", "Gamepad"))) {
      DrawPad();
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
  ImGui::Spacing();
  if (ImGui::Button(L("Restaurar padrões", "Restore defaults"))) {
    for (auto& k : kAllKeys) g_toml.Remove(k.table, k.key);
    Store();
  }
  ImGui::SameLine();
  ImGui::TextDisabled("%s", L("Salvo em marsrover.toml; no jogo, F1 muda as mesmas opções.",
                              "Saved in marsrover.toml; in game, F1 changes the same options."));
}
