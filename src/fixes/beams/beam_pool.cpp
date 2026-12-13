#include "fixes/beams/beam_pool.h"

#include <windows.h>
#include <cstring>

#include "core/detour.h"
#include "core/log.h"
#include "core/module.h"
#include "fixes/beams/beam_msg.h"

namespace fixhop::beam_pool
{
    namespace
    {
        // a BEAM is 124 bytes and its free-list link is the first field
        constexpr int beam_stride = 0x7C;

        // the overflow pool. generous: 4096 beams is 508 KB and past anything
        // a map will ever draw at once
        constexpr int extra_beams = 4096;

        using clear_beams_fn = void(__cdecl *)();

        // R_ClearBeams rebuilds the free list on every map clear. its body
        // carries the "lightning" pool memset and the free-head store:
        //
        //   68 00 3E 00 00        push 0x3E00            ; pool size, the anchor
        //   6A 00                 push 0
        //   C7 04 .. 00 00 00 00  mov  [..], 0
        //   A1 xx xx xx xx        mov  eax, [pool base]
        //   50                    push eax
        //   A3 yy yy yy yy        mov  [free head], eax  ; the global we need
        constexpr BYTE anchor[] = { 0x68, 0x00, 0x3E, 0x00, 0x00, 0x6A, 0x00 };

        detour g_clear;
        void ***g_freehead = nullptr; // &(engine's free-list head pointer)
        BYTE *g_block = nullptr;      // our extra nodes, extra_beams * beam_stride
        bool g_enabled = false;
        bool g_searched = false;
        bool g_spliced = false; // block is on the current free-list generation

        // link our block into a fresh chain and prepend it to the free head,
        // so the engine hands our nodes out before its own. safe only when no
        // block node is live, which holds right after a clear (active = 0) and
        // the first time we splice (nodes never handed out yet)
        void splice()
        {
            if (!g_freehead || !g_block)
                return;

            // match R_ClearBeams so stale fields from a prior map never linger
            memset(g_block, 0, (SIZE_T)extra_beams * beam_stride);

            for (int i = 0; i < extra_beams - 1; i++)
                *(void **)(g_block + i * beam_stride) = g_block + (i + 1) * beam_stride;

            // the tail chains to whatever the engine's head already was
            *(void **)(g_block + (extra_beams - 1) * beam_stride) = *g_freehead;
            *g_freehead = (void **)g_block;

            g_spliced = true;
        }

        void __cdecl hooked_clear_beams()
        {
            g_clear.restore();
            ((clear_beams_fn)g_clear.target)();
            g_clear.write();

            // map clear: drop any retained visualizer from the prior map
            beam_msg::on_map_clear();

            // the clear zeroed the active list and rebuilt the stock 128, so
            // no node of ours is live: a fresh splice is safe
            g_spliced = false;
            if (g_enabled)
                splice();
        }

        // scans back from the anchor for the int3-padded prologue
        // (push esi; mov esi, imm32)
        BYTE *clear_entry(const code_range &engine, BYTE *anchor_at)
        {
            for (BYTE *p = anchor_at; p > engine.base + 3 && p > anchor_at - 0x300; p--)
            {
                if (p[-1] == 0xCC && p[0] == 0x56 && p[1] == 0x8B && p[2] == 0x35)
                    return p;
            }
            return nullptr;
        }

        // false only when there is no engine to search yet
        bool locate()
        {
            code_range engine = module_range("hw.dll");
            const char *name = "hw.dll";
            if (!engine.base)
            {
                engine = module_range("sw.dll");
                name = "sw.dll";
            }
            if (!engine.base)
                return false;

            BYTE *anchor_at = nullptr;
            int hits = count_matches(engine, IMAGE_SCN_MEM_EXECUTE, anchor, sizeof(anchor), &anchor_at);
            if (hits != 1)
            {
                log_line("[fixhop] beamcap: pool memset anchor found %d times in %s, not this engine build",
                         hits, name);
                return true;
            }

            // A1 [base] 50 A3 [freehead] within a couple of instructions
            void ***freehead = nullptr;
            BYTE *scan_end = anchor_at + 24;
            if (scan_end + 11 > engine.base + engine.size)
                scan_end = engine.base + engine.size - 11;
            for (BYTE *p = anchor_at; p < scan_end; p++)
            {
                if (p[0] == 0xA1 && p[5] == 0x50 && p[6] == 0xA3)
                {
                    freehead = *(void ****)(p + 7);
                    break;
                }
            }
            if (!freehead || !engine.contains(freehead))
            {
                log_line("[fixhop] beamcap: could not read the free-head global in %s", name);
                return true;
            }

            BYTE *entry = clear_entry(engine, anchor_at);
            if (!entry)
            {
                log_line("[fixhop] beamcap: no R_ClearBeams prologue before the anchor in %s", name);
                return true;
            }

            g_freehead = freehead;
            g_block = (BYTE *)VirtualAlloc(nullptr, (SIZE_T)extra_beams * beam_stride,
                                           MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (!g_block)
            {
                log_line("[fixhop] beamcap: could not allocate the overflow pool");
                g_freehead = nullptr;
                return true;
            }

            if (!attach_detour_at(g_clear, entry, (void *)&hooked_clear_beams))
            {
                log_line("[fixhop] beamcap: could not hook R_ClearBeams at %s+0x%lx",
                         name, (unsigned long)(entry - engine.base));
                VirtualFree(g_block, 0, MEM_RELEASE);
                g_block = nullptr;
                g_freehead = nullptr;
                return true;
            }

            log_line("[fixhop] beamcap: R_ClearBeams at %s+0x%lx, free head +0x%lx, %d extra beams",
                     name, (unsigned long)(entry - engine.base),
                     (unsigned long)((BYTE *)freehead - engine.base), extra_beams);
            return true;
        }
    }

    void enable(bool on)
    {
        if (!g_searched)
            g_searched = locate();

        const bool was = g_enabled;
        g_enabled = on;

        // cover the current map, whose clear already ran before we hooked.
        // guarded so a cvar toggle never re-splices a generation that may
        // already have live nodes of ours
        if (on && g_freehead && !g_spliced)
        {
            splice();
            log_line("[fixhop] beamcap: on, %d extra beams spliced", extra_beams);
        }
        else if (was && !on && g_clear.active)
        {
            log_line("[fixhop] beamcap: off, pool returns to stock on the next map");
        }
    }

    unsigned extra()
    {
        return g_spliced ? extra_beams : 0;
    }

    void reset()
    {
        // nothing: the detour and the pool live in the engine, which stays
        // loaded across a client.dll reload. tearing them down here would
        // leave a jmp in R_ClearBeams pointing at a hook whose saved bytes
        // are gone. the next real map clear re-splices through the detour
    }
}
