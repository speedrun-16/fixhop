#pragma once

#include "core/sdk.h"

// FixhopBeam usermsg receiver + client-retained visualizer renderer.
//
// handles two things through the engine's public HookUserMsg, pEfxAPI, and
// pTriAPI interfaces (zero hw.dll signatures or engine memory patches):
//
//   1. one-shot beams (op 0..2): out-of-range TE_BEAMPOINTS replacements
//      (past +-4096) and stateless batched strips/markers via pEfxAPI->R_BeamPoints.
//   2. retained visualizer (op 3..8): server uploads the run path and landing
//      markers once over reliable MSG_ONE, and fixhop renders everything within
//      the cull radius (e.g. 8192 units, ahead and behind) every frame via
//      HUD_DrawTransparentTriangles + pTriAPI with zero refresh flicker and
//      zero ongoing bandwidth.
//
// retained buffers clear automatically on server VIS_CLEAR, map change
// (pfnGetLevelName + R_ClearBeams), disconnect, or client.dll reload.
//
// wire format ("FixhopBeam", variable length <= 192 B, little-endian):
//   coordinates use 1/8-unit signed fixed point (q = round(coord * 8)):
//     i24: 3 bytes, range [-1048576, +1048575.875] units
//     i16: 2 bytes, delta in 1/8 units ([-4096, +4095.875] per step)
//
//   op 0 - single beam (28 B):
//     [0]=0, start(3xi24), end(3xi24), sprite(u16), life(u8), width(u8),
//     r,g,b(3xu8), brightness(u8), scroll(u8)
//   op 1 - stateless polyline strip (19 + 6*N B, N 1..28):
//     [0]=1, sprite(u16), life(u8), width(u8), r,g,b(3xu8), brightness(u8),
//     N(u8), p0(3xi24), N x delta(3xi16)
//   op 2 - stateless landing markers (9 + 12*N B, N 1..15):
//     [0]=2, flags(u8, bit0=square), sprite(u16), life(u8), width(u8),
//     brightness(u8), extent(u8), N(u8), N x (foot(3xi24), r,g,b(3xu8))
//   op 3 - vis_clear (1 B):
//     [0]=3
//   op 4 - vis_begin (10 B):
//     [0]=4, gen(u8), sprite(u16), flags(u8, bit0=square), path_width(u8),
//     marker_width(u8), extent(u8), brightness(u8), cull_blocks(u8, *256 u)
//   op 5 - vis_strip (15 + 6*N B, N 1..29):
//     [0]=5, gen(u8), r,g,b(3xu8), N(u8), p0(3xi24), N x delta(3xi16)
//   op 6 - vis_markers (3 + 12*N B, N 1..15):
//     [0]=6, gen(u8), N(u8), N x (foot(3xi24), r,g,b(3xu8))
//   op 7 - vis_end (2 B):
//     [0]=7, gen(u8)
//   op 8 - vis_style (6 B):
//     [0]=8, flags(u8, bit0=square), path_width(u8), marker_width(u8),
//     extent(u8), cull_blocks(u8, *256 u)

namespace fixhop::beam_msg
{
    void attach(void **engfuncs);

    void enable(bool on);

    // called every frame from HUD_DrawTransparentTriangles
    void on_draw_triangles();

    // called on R_ClearBeams (map load / clear) so retained paths never carry over
    void on_map_clear();

    void overlay(const playermove_t *pm, int line);

    void reset();
}
