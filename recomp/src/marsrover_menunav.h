// marsrover - menu navigation with the D-pad and A (step 3.8).
#pragma once

#include <rex/types.h>

// True while the D-pad drives the menu cursor: the skeleton keeps the right
// hand raised so the game has a cursor to place.
bool MenuNavHoldsRightHand();

// The sticks, shoulders or triggers moved: the hand cursor goes back to the
// player and the D-pad selection is dropped.
void MenuNavOnHandInput();

// Called after UFlintNuiCursorManager::UpdateCursorPositions: puts the active
// cursor on the button the D-pad selected.
void MenuNavPlaceCursor(rex::u8* base, rex::u32 cursor_manager);

// From marsrover_pad.cpp: the buttons of user 0 as the game last saw them,
// split into the physical pad and the MARSROVER_PADSCRIPT presses.
rex::u16 MarsroverPadPhysicalButtons();
rex::u16 MarsroverPadScriptButtons();

// From marsrover_skeleton.cpp: the game window has the focus (or
// MARSROVER_BG_INPUT=1).
bool MarsroverWindowFocused();
