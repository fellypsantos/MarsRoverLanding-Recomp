// marsrover - quick start: skip the startup movies.
//
// sub_82425FA8 is the Bink movie player's GameThreadInitiateStartupSequence
// (a virtual: vtables 0x821BF9C0 and 0x822C8918; the source path in the image
// is FullScreenMovieBink.inl). It plays the [FullScreenMovie] StartupMovies of
// the ini (MSLogo, SGILogo, NasaLogo, Legal, LegalLoop: about 20 s) unless
// ParseParam(GCmdLine at 0x842DBFD8, "nostartupmovies") is set. Returning
// without doing anything is exactly the -nostartupmovies path of UE3.
//
// The other half of the quick start (launching the mission from the menu) is
// in marsrover_skeleton.cpp, because it drives the menu hand.

#include <cstdlib>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>

#include "generated/default/marsrover_funcs.h"
#include "marsrover_options.h"

REX_EXTERN(__imp__sub_82425FA8);

REX_HOOK_RAW(sub_82425FA8) {
  if (!MarsroverQuickStart()) {
    __imp__sub_82425FA8(ctx, base);
    return;
  }
  REXLOG_CAT_INFO(::rex::log::cpu,
                  "[quick] startup movies skipped (marsrover.quick_start = false plays them)");
}
