#pragma once

#include "core/sdk.h"

// client side prediction fix for auto bhop
//
// the game stamps the jump velocity from PlayerPreThink, which a vanilla
// client knows nothing about, so it predicts every hop a round trip late.
// we reproduce the same write at the same point of the client pipeline, on
// entry to HUD_PlayerMove

namespace fixhop::bhop
{
    void enable(bool on);
    void mute_jumps(bool on);

    // on entry to HUD_PlayerMove, with a playermove_t whose layout has been
    // validated. reads the server's jump velocity from physinfo and, when
    // enabled, writes the hop
    void on_player_move(playermove_t *pm);

    // right after HUD_PlayerMove returns: restores any per-move hooks and
    // clears spurious landing punch when Source-height jumps land below 350 u/s
    void on_player_move_post(playermove_t *pm);

    // debug overlay lines from `line` down
    void overlay(const playermove_t *pm, int line);

    // the client image is gone, so the counters start over
    void reset();
}
