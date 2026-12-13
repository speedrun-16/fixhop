#pragma once

#include "core/sdk.h"

// FixhopBeam usermsg receiver: handles out-of-range beams (past +-4096) and
// batched visualizer strips/markers through the engine's public HookUserMsg
// and pEfxAPI->R_BeamPoints interfaces. no hw.dll signature scan or engine
// memory patch is needed, and stock servers never send this message.
//
// wire format ("FixhopBeam", variable length <= 192 B, little-endian):
//   coordinates use 1/8-unit signed fixed point (q = round(coord * 8)):
//     i24: 3 bytes, range [-1048576, +1048575.875] units
//     i16: 2 bytes, delta in 1/8 units ([-4096, +4095.875] per step)
//
//   op 0 - single beam (28 bytes):
//     [0]     op = 0
//     [1..9]  start (3 x i24)
//     [10..18] end  (3 x i24)
//     [19..20] sprite (u16)
//     [21]    life (u8, tenths of a second)
//     [22]    width (u8, tenths of a unit)
//     [23..25] r, g, b (3 x u8)
//     [26]    brightness (u8)
//     [27]    scroll (u8, tenths)
//
//   op 1 - polyline strip (19 + 6*count bytes, count 1..28):
//     [0]     op = 1
//     [1..2]  sprite (u16)
//     [3]     life (u8)
//     [4]     width (u8)
//     [5..7]  r, g, b (3 x u8)
//     [8]     brightness (u8)
//     [9]     count (u8, number of segments)
//     [10..18] start vertex p0 (3 x i24)
//     [19..]  count x delta (3 x i16 each, accumulated in i32)
//
//   op 2 - landing markers (9 + 12*count bytes, count 1..15):
//     [0]     op = 2
//     [1]     flags (u8, bit 0: 0 = vertical tick, 1 = 4-edge ground square)
//     [2..3]  sprite (u16)
//     [4]     life (u8)
//     [5]     width (u8)
//     [6]     brightness (u8)
//     [7]     size (u8, whole units: tick height or square half-edge)
//     [8]     count (u8)
//     [9..]   count x (foot: 3 x i24, r/g/b: 3 x u8)

namespace fixhop::beam_msg
{
    // bind HookUserMsg("FixhopBeam") and pEfxAPI->R_BeamPoints from engfuncs.
    // safe to call again after a client.dll reload
    void attach(void **engfuncs);

    void enable(bool on);

    void overlay(const playermove_t *pm, int line);

    void reset();
}
