// marsrover - counting probes on script natives (step 3.6 diagnostics).
#pragma once

#include <cstdint>

#include <rex/ppc/hook.h>
#include <rex/types.h>

#include "generated/default/marsrover_funcs.h"

void MarsroverProbeHit(unsigned index, const char* name, PPCContext& ctx, uint8_t* base);

// Counts every call, notes the first script bytecode bytes of its parameters
// (FFrame::Code at r4+24, a constant enum shows up as 0x24 <byte>), then runs
// the original.
#define MARSROVER_PROBE(index, addr, name)                  \
  REX_EXTERN(__imp__sub_##addr);                            \
  REX_HOOK_RAW(sub_##addr) {                                \
    MarsroverProbeHit(index, name, ctx, base);              \
    __imp__sub_##addr(ctx, base);                           \
  }
