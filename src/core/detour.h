#pragma once

#include <windows.h>

// five byte jmp detour on an exported function, restored around the call
// instead of trampolined, so no instruction length decoding is needed. only
// good for exports the engine calls from its own thread, which is all of
// client.dll's

namespace fixhop
{
    struct detour
    {
        BYTE *target = nullptr;
        void *replacement = nullptr;
        BYTE saved[5] = {};
        bool active = false;

        // write and restore run on every call of the hooked export, so the
        // page is left writable by attach rather than going through
        // write_code each time
        void write();
        void restore();
    };

    // hooks mod!name, logging what happened. the module stays hooked until
    // it is unloaded; the detour is then stale and has to be discarded
    bool attach_detour(detour &d, HMODULE mod, const char *name, void *replacement);

    // the same on an address found by scanning, for an internal engine
    // function with no export. the caller has already proved the site
    bool attach_detour_at(detour &d, void *fn, void *replacement);
}
