#include "core/module.h"

#include <cstring>

namespace fixhop
{
    namespace
    {
        IMAGE_NT_HEADERS *nt_headers(BYTE *base)
        {
            auto *dos = (IMAGE_DOS_HEADER *)base;
            if (dos->e_magic != IMAGE_DOS_SIGNATURE)
                return nullptr;

            auto *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE)
                return nullptr;

            return nt;
        }
    }

    code_range module_range(const char *name)
    {
        code_range r;
        HMODULE m = GetModuleHandleA(name);
        if (!m)
            return r;

        IMAGE_NT_HEADERS *nt = nt_headers((BYTE *)m);
        if (!nt)
            return r;

        r.base = (BYTE *)m;
        r.size = nt->OptionalHeader.SizeOfImage;
        return r;
    }

    void each_section(const code_range &mod, DWORD wanted, section_fn fn, void *ctx)
    {
        IMAGE_NT_HEADERS *nt = mod.base ? nt_headers(mod.base) : nullptr;
        if (!nt)
            return;

        IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);

        for (int i = 0; i < nt->FileHeader.NumberOfSections; i++)
        {
            if ((sec[i].Characteristics & IMAGE_SCN_MEM_DISCARDABLE) != 0)
                continue;
            if ((sec[i].Characteristics & wanted) != wanted)
                continue;

            section s;
            s.begin = mod.base + sec[i].VirtualAddress;
            s.end = s.begin + sec[i].Misc.VirtualSize;
            s.chars = sec[i].Characteristics;

            // a section header can claim more than the image maps
            if (s.end > mod.base + mod.size)
                s.end = mod.base + mod.size;

            fn(s, ctx);
        }
    }

    int count_matches(const code_range &mod, DWORD wanted, const void *pat, size_t n, BYTE **first)
    {
        int hits = 0;

        each_section(mod, wanted, [&](const section &s) {
            for (BYTE *p = s.begin; p + n <= s.end; p++)
            {
                if (memcmp(p, pat, n) != 0)
                    continue;

                if (hits++ == 0 && first)
                    *first = p;
            }
        });

        return hits;
    }

    bool write_code(void *dst, const void *src, size_t n)
    {
        DWORD old;
        if (!VirtualProtect(dst, n, PAGE_EXECUTE_READWRITE, &old))
            return false;

        memcpy(dst, src, n);
        VirtualProtect(dst, n, old, &old);
        FlushInstructionCache(GetCurrentProcess(), dst, n);
        return true;
    }
}
