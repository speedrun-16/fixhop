#pragma once

#include <windows.h>

// the stock client's sensitivity snap
//
// CHud::Redraw runs a settings block every two seconds that, on finding
// sensitivity below 0.2, issues "sensitivity 1". the same block then sees a
// change bigger than 0.2 inside its two second lock and reverts it, which sees
// a value below 0.2 again, and so on: the view alternates between the real
// speed and ten times it for as long as sensitivity stays under 0.2
//
// the fix turns the "sensitivity >= 0.2, skip" jbe into an unconditional jmp
// to the same target, so the branch that writes "sensitivity 1" is dead. the
// lock that guards against rapid changes is left as it is

namespace fixhop::sensfix
{
    // patches or restores the site. the search runs once per client image and
    // its result is remembered; a client without the guard in this shape is
    // logged once and left alone
    void enable(bool on);

    // the client image is gone, so forget the site and the saved bytes
    void reset();

    bool applied();
}
