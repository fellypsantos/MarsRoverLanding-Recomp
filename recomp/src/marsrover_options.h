// marsrover - the player's options, as the game code reads them.
//
// They live in the settings registry (scope "marsrover", saved in
// marsrover.toml next to the executable) and are edited in the game's own
// settings window (F1, or View/Back + Start on the pad); see
// marsrover_settings.cpp. These accessors are cheap (one atomic load) and safe
// on any thread; before the app registers the settings they return the
// defaults.
#pragma once

// Quick start: skip the startup movies (MS, SGI, NASA, legal) and launch the
// first mission from the main menu by itself. Off by default (the normal start,
// as on the Xbox); read once at start-up, so a change applies at the next start.
bool MarsroverQuickStart();

// Skip the mission's opening cinematic (the capsule reaching Mars) by itself
// (step 6.4). Off by default; A skips it either way. Applies at once.
bool MarsroverSkipIntro();

// Menus by D-pad + A/B (step 3.8).
bool MarsroverMenuDpad();

// Automatic hands/body switch by phase (step 3.7).
bool MarsroverAutoMode();

// Power applied to the stick deflection for the hand cursor (1 = linear).
float MarsroverStickCurve();

// Read the pad even while another window has the focus.
bool MarsroverBackgroundInput();

// Frame rate (step 6.7, marsrover_fps.cpp): applies marsrover.fps with the
// runtime's gpu.vsync (the settings bind it); the flips per second measured.
void MarsroverFpsApply(int target, bool vsync);
float MarsroverMeasuredFps();

// The settings window (marsrover_settings.cpp).
bool MarsroverSettingsOpen();
// Opens or closes it from any thread (the pad combo on the game thread).
void MarsroverSettingsToggle();

// MARSROVER_DEBUG_LOG=1: development diagnostics in the log (step 6.5). Off by
// default: the periodic counters ([probe], [skel] frame #N, [joint], [nui]
// stream frame) and the start-up chatter ([xmsg], [ob], [ldi], [pad] first
// calls). Defined in marsrover_probe.cpp.
bool MarsroverDebugLog();

// State shown in the settings window (marsrover_skeleton.cpp).
bool MarsroverSkeletonFromKinect();
bool MarsroverBodyMode();
