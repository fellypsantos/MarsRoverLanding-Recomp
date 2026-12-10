// marsrover - UnrealScript bytecode dumps (diagnostics, MARSROVER_SCRIPT_DUMP=1).
#pragma once

#include <cstdint>
#include <string>

bool MarsroverScriptDumpEnabled();

// Logs the script frames (FFrame chain from `frame`) and the bytecode of each
// function, with the objects and names it references.
void MarsroverDumpScriptFrames(uint8_t* base, uint32_t frame);

// Called with any script frame of RovGameInfo.Tick: every time the game mode
// object (RovGameInfo.CurrentGameMode) has a class not seen before, logs the
// bytecode of every function of that class and of its GameMode* parents.
void MarsroverWatchGameMode(uint8_t* base, uint32_t frame);

// The class name of a guest UObject ("" when it cannot be read).
std::string MarsroverClassName(uint8_t* base, uint32_t object);
