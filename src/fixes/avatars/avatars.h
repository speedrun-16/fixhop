#pragma once

#include <windows.h>

// scoreboard avatars of players who are not on the friends list
//
// the scoreboard reads avatars with ISteamFriends::GetMediumFriendAvatar and
// never calls RequestUserInformation, so it only sees what Steam already has
// cached. Steam used to fill that cache for players on the same server; since
// about 18 Nov 2026 it no longer does, and non-friends stay blank
// (https://github.com/ValveSoftware/halflife/issues/4043)
//
// the fix swaps the avatar getters in the SteamFriends017 vtable, the version
// client.dll asks for, for pass-throughs that, when Steam answers 0 ("nothing
// cached"), also call RequestUserInformation(user, false) at most once per user
// every 30 seconds. Steam answers within about a second and the scoreboard
// draws the avatar on its next pass. the slot offsets are read out of
// steam_api.dll's flat exports, not hardcoded

namespace fixhop::avatars
{
    // the first call finds and patches the slots, on the engine's thread, and
    // retries until Steam hands out the interface. later calls only toggle
    // whether a missing avatar is requested; the slots stay patched
    void enable(bool on);

    bool applied();

    // RequestUserInformation calls made so far
    unsigned requests();
}
