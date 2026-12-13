#include "core/detour.h"

#include <cstring>

#include "core/log.h"

namespace fixhop
{
    void detour::write()
    {
        BYTE jmp[5];
        jmp[0] = 0xE9;
        *(DWORD *)(jmp + 1) = (DWORD)((BYTE *)replacement - (target + 5));

        memcpy(target, jmp, 5);
        FlushInstructionCache(GetCurrentProcess(), target, 5);
    }

    void detour::restore()
    {
        memcpy(target, saved, 5);
        FlushInstructionCache(GetCurrentProcess(), target, 5);
    }

    bool attach_detour(detour &d, HMODULE mod, const char *name, void *replacement)
    {
        void *fn = (void *)GetProcAddress(mod, name);
        if (!fn)
        {
            log_line("[fixhop] client.dll has no %s export", name);
            return false;
        }

        DWORD old;
        if (!VirtualProtect(fn, 5, PAGE_EXECUTE_READWRITE, &old))
        {
            log_line("[fixhop] VirtualProtect on %s failed (%lu)", name, GetLastError());
            return false;
        }

        d.target = (BYTE *)fn;
        d.replacement = replacement;
        memcpy(d.saved, d.target, 5);
        d.write();
        d.active = true;

        log_line("[fixhop] hooked client.dll!%s at %p", name, fn);
        return true;
    }

    bool attach_detour_at(detour &d, void *fn, void *replacement)
    {
        if (!fn)
            return false;

        DWORD old;
        if (!VirtualProtect(fn, 5, PAGE_EXECUTE_READWRITE, &old))
            return false;

        d.target = (BYTE *)fn;
        d.replacement = replacement;
        memcpy(d.saved, d.target, 5);
        d.write();
        d.active = true;
        return true;
    }
}
