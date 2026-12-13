#include "fixes/sensitivity/sensfix.h"

#include <cstring>

#include "core/log.h"
#include "core/module.h"

namespace fixhop::sensfix
{
    namespace
    {
        // the site is the jbe. the instruction before it is the comisd against
        // 0.2 and the one after is the push of the string, which is how it is
        // found and proved
        //
        //   66 0F 2F E8           comisd xmm5, xmm0     ; 0.2 vs sensitivity
        //   0F 86 rel32           jbe    skip           ; the site
        //   68 imm32              push   "sensitivity 1\n"
        //   FF 15 disp32          call   [pfnClientCmd]
        constexpr BYTE prologue[] = { 0x66, 0x0F, 0x2F, 0xE8, 0x0F, 0x86 };
        constexpr int site_len = 6;

        constexpr char literal[] = "sensitivity 1\n";

        BYTE *g_site = nullptr;
        BYTE g_saved[site_len] = {};
        BYTE g_patch[site_len] = {};
        bool g_searched = false;
        bool g_applied = false;

        bool patch(const BYTE *bytes)
        {
            if (write_code(g_site, bytes, site_len))
                return true;

            log_line("[fixhop] sensfix: VirtualProtect at %p failed (%lu)", g_site, GetLastError());
            return false;
        }

        // finds and proves the site, or leaves g_site null. every occurrence
        // of the string and of the push is counted because a second one
        // means the shape is not the one we know, and that is a reason to do
        // nothing
        void locate()
        {
            code_range cl = module_range("client.dll");
            if (!cl.base)
                return;

            BYTE *str = nullptr;
            int n = count_matches(cl, IMAGE_SCN_MEM_READ, literal, sizeof(literal), &str);
            if (n != 1)
            {
                log_line("[fixhop] sensfix: \"sensitivity 1\" found %d times, guard not present in this client", n);
                return;
            }

            BYTE push[5];
            push[0] = 0x68;
            *(DWORD *)(push + 1) = (DWORD)(UINT_PTR)str;

            BYTE *ref = nullptr;
            n = count_matches(cl, IMAGE_SCN_MEM_EXECUTE, push, sizeof(push), &ref);
            if (n != 1)
            {
                log_line("[fixhop] sensfix: %d pushes of the string, guard not present in this client", n);
                return;
            }

            BYTE *site = ref - site_len;
            if (site - 4 < cl.base || memcmp(site - 4, prologue, sizeof(prologue)) != 0)
            {
                log_line("[fixhop] sensfix: no comisd/jbe before the push at client.dll+0x%lx, guard has another shape",
                    (unsigned long)(ref - cl.base));
                return;
            }

            const LONG rel = *(LONG *)(site + 2);
            BYTE *target = site + site_len + rel;
            if (!cl.contains(target))
            {
                log_line("[fixhop] sensfix: jbe target outside client.dll, guard has another shape");
                return;
            }

            // jmp rel32 is one byte shorter than jbe rel32, so the target moves
            // by one relative to the end of the instruction; the sixth byte is
            // a nop that is never reached
            g_patch[0] = 0xE9;
            *(LONG *)(g_patch + 1) = (LONG)(target - (site + 5));
            g_patch[5] = 0x90;

            memcpy(g_saved, site, site_len);
            g_site = site;

            log_line("[fixhop] sensfix: guard at client.dll+0x%lx, skip at +0x%lx",
                (unsigned long)(site - cl.base), (unsigned long)(target - cl.base));
        }
    }

    void enable(bool on)
    {
        if (!g_searched)
        {
            g_searched = true;
            locate();
        }

        if (!g_site || on == g_applied)
            return;

        if (!patch(on ? g_patch : g_saved))
            return;

        g_applied = on;
        log_line(on ? "[fixhop] sensfix: on, sensitivity below 0.2 no longer snaps"
                    : "[fixhop] sensfix: off, stock guard restored");
    }

    void reset()
    {
        g_site = nullptr;
        g_searched = false;
        g_applied = false;
    }

    bool applied()
    {
        return g_applied;
    }
}
