// marsrover - the player's settings (step 6.2), scope "marsrover".
//
// The app owns one MarsroverSettings and registers it in OnConfigure; the
// values then come, lowest to highest, from the defaults below, marsrover.toml,
// REX_MARSROVER_* (or the old MARSROVER_* names) environment variables, the
// command line (--marsrover.quick_start=true) and the settings window.
#pragma once

#include <string>

#include <rex/setting.h>
#include <rex/settings_registry.h>

namespace rex::ui {
class IUISystem;
}

class MarsroverSettings final : public rex::SettingOwner {
 public:
  MarsroverSettings();
  ~MarsroverSettings();

  // Start
  REX_SETTING(bool, quick_start, false,
              "Skip the startup movies and launch the mission from the menu by itself",
              rex::kRequiresRestart);
  REX_SETTING(bool, skip_intro, false,
              "Skip the cinematic of the capsule reaching Mars (A skips it at any time)");
  REX_SETTING(i32, monitor, 2, "Open on \\\\.\\DISPLAY<n> when connected, 0 = the runtime's choice",
              rex::Range{0, 16});
  REX_SETTING(std::string, language, "auto", "Language of the settings window",
              rex::Allowed("auto", "pt", "en"));

  // Graphics (the rest are the runtime's ui.* and gpu.* settings)
  REX_SETTING(i32, fps, 30, "Frame rate: 30 (the original), 60, 120, 144 or 240",
              rex::Range{30, 240});

  // Kinect
  REX_SETTING(bool, kinect, true, "Use the Kinect sensor (off: gamepad only, sensor released)");
  REX_SETTING(bool, kinect_smooth, true, "Smooth the Kinect skeleton (NuiTransformSmooth)");
  REX_SETTING(bool, kinect_depth, true, "Show the depth image in the HUD's User frame");
  REX_SETTING(bool, kinect_tilt, true, "Let the game and the auto tilt move the sensor's motor");
  REX_SETTING(bool, kinect_autotilt, true, "Tilt the sensor to frame the player automatically");

  // Gamepad
  REX_SETTING(bool, menu_dpad, true, "Menus by D-pad + A/B");
  REX_SETTING(bool, auto_mode, true, "Switch hands/body mode by itself at each phase");
  REX_SETTING(f64, stick_curve, 2.0, "Stick response for the hand cursor, 1 = linear",
              rex::Range{1.0, 4.0});
  REX_SETTING(bool, background_input, false, "Read the gamepad when the window is not focused");
};

// Called by the app (main.cpp).
// OnConfigure: registers the settings and maps the old MARSROVER_* variables.
rex::Result<void> MarsroverSettingsConfigure(MarsroverSettings& settings,
                                             rex::SettingsRegistry& registry);
// OnInit: adds the window (F1) and its font, and binds the Kinect options.
void MarsroverSettingsInit(MarsroverSettings& settings, rex::ui::IUISystem& ui);
// In window mode, centers the window on its monitor's work area (queued on the
// UI thread, after the window moves already queued).
void MarsroverCenterWindow();
// OnStop / destructor: drops the bindings.
void MarsroverSettingsRelease();
