// marsrover - ReXGlue Recompiled Project

#include <cstdio>
#include <cstdlib>
#include <string>

#include <rex/app/title_app.h>
#include <rex/logging/log_category.h>
#include <rex/setting.h>
#include <rex/settings_registry.h>
#include <rex/ui/ui_system.h>
#include <rex/ui/window.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "generated/default/marsrover_init.h"
#include "marsrover_settings.h"

void MarsroverShutdownBegin();  // marsrover_shutdown.cpp
void MarsroverHangTraceStart();  // marsrover_shutdown.cpp

namespace {

// The monitor the game opens on: \\.\DISPLAY<n> with n from marsrover.monitor
// (default 2, the player keeps another game on the main monitor; the old
// MARSROVER_MONITOR still works). 0 leaves the runtime's choice. Returns false
// when that monitor is not connected.
bool FindTargetMonitor(int wanted, RECT& out, int& number) {
  number = wanted;
  if (number <= 0) {
    return false;
  }
  struct Search {
    std::string name;
    RECT rect{};
    bool found = false;
  } search{"\\\\.\\DISPLAY" + std::to_string(number)};
  EnumDisplayMonitors(
      nullptr, nullptr,
      [](HMONITOR mon, HDC, LPRECT, LPARAM param) -> BOOL {
        auto& s = *reinterpret_cast<Search*>(param);
        MONITORINFOEXA info{};
        info.cbSize = sizeof(info);
        if (GetMonitorInfoA(mon, &info) && s.name == info.szDevice) {
          s.rect = info.rcMonitor;
          s.found = true;
          return FALSE;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&search));
  out = search.rect;
  return search.found;
}

}  // namespace

class MarsroverApp : public rex::app::TitleApp {
 public:
  MarsroverApp() : TitleApp("marsrover", kPPCImageConfig) {}

 protected:
  // Step 6.2: the player's settings (marsrover.toml, settings window on F1).
  rex::Result<void> OnConfigure(rex::SettingsRegistry& settings) override {
    if (auto result = TitleApp::OnConfigure(settings); !result) {
      return result;
    }
    return MarsroverSettingsConfigure(settings_, settings);
  }

  rex::Result<void> OnInit() override {
    if (auto result = TitleApp::OnInit(); !result) {
      return result;
    }
    MarsroverSettingsInit(settings_, GetUI());
    MarsroverHangTraceStart();
    // A new monitor in the settings moves the window at once.
    monitor_watch_ = settings_.monitor.OnChange([this](const i32&) {
      GetUI().PostTask([this] {
        MoveToTargetMonitor();
        MarsroverCenterWindow();
      });
    });
    return rex::Ok();
  }

  rex::Result<void> OnTitleLaunch(rex::kernel::TitleRuntime& title) override {
    MoveToTargetMonitor();
    MarsroverCenterWindow();  // A window bigger than the work area keeps its title bar visible.
    return TitleApp::OnTitleLaunch(title);
  }

  void OnStop() override {
    MarsroverShutdownBegin();
    monitor_watch_ = rex::ScopeGuard();
    MarsroverSettingsRelease();
    TitleApp::OnStop();
  }

 private:
  void MoveToTargetMonitor() {
    RECT target{};
    int number = 0;
    if (!FindTargetMonitor(settings_.monitor.Get(), target, number)) {
      REXLOG_CAT_INFO(::rex::log::cpu, "[window] DISPLAY{} not connected, staying put", number);
      return;
    }
    auto& ui = GetUI();
    int index = -1;
    for (const auto& d : ui.GetDisplays()) {
      REXLOG_CAT_INFO(::rex::log::cpu, "[window] display {} '{}' at ({}, {}) {}x{}", d.index,
                      d.name, d.x, d.y, d.width, d.height);
      if (d.x == target.left && d.y == target.top) {
        index = d.index;
      }
    }
    if (index < 0) {
      REXLOG_CAT_INFO(::rex::log::cpu, "[window] DISPLAY{} not among the displays", number);
      return;
    }
    auto result = ui.GetSettings().monitor.Set(rex::SettingLayer::kRuntime, index);
    REXLOG_CAT_INFO(::rex::log::cpu, "[window] ui.monitor = {} (DISPLAY{}) {}", index, number,
                    result ? "applied" : "refused");
  }

  MarsroverSettings settings_;
  rex::ScopeGuard monitor_watch_;
};

REX_TITLE_APP(MarsroverApp)
