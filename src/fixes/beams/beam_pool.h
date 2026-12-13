#pragma once

// the client engine's beam limit
//
// the engine draws beams from a fixed pool of 128, allocated once and rebuilt
// into a free list on every map clear. R_BeamPoints pops a node per beam and
// silently drops the beam when the list is empty. server-side beams carry a
// life and are re-created every redraw, so past 128 live beams the set that
// gets a slot changes frame to frame, which is the flicker.
//
// we cannot enlarge the engine's pool in place (six baked constants rebuild
// the 128-node list each clear), so instead we detour R_ClearBeams and, after
// it has rebuilt the stock list, prepend a large block of our own nodes to
// the free head. the engine's list code is a plain singly linked list, so the
// extra nodes cycle through it transparently and the effective pool grows

namespace fixhop::beam_pool
{
    void enable(bool on);

    // how many extra free beams are currently spliced in (0 when off or not
    // located), for the debug overlay
    unsigned extra();

    // the engine image changed, so the located sites are stale
    void reset();
}
