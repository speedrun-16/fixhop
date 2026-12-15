#include <windows.h>

#include <cstdio>
#include <cwchar>

#include "core/detour.h"
#include "core/engfuncs.h"
#include "core/log.h"
#include "core/module.h"
#include "core/sdk.h"
#include "core/version.h"
#include "fixes/avatars/avatars.h"
#include "fixes/beams/beam_msg.h"
#include "fixes/beams/beam_pool.h"
#include "fixes/bhop/bhop.h"
#include "fixes/sensitivity/sensfix.h"

// the host: hooks the client exports the fixes ride on, registers their
// cvars, and hands each fix what it asked for. the fixes themselves live in
// their own folders under src/fixes/
//
//   bhop       prediction of the server side auto bhop, on HUD_PlayerMove
//   sensfix    the client's sensitivity snap under 0.2, a code patch
//   beam_msg   FixhopBeam usermsg: beams past +-4096 and batched visualizer paths
//   beam_pool  the engine's 128 beam pool, enlarged so beams stop flickering
//   avatars    scoreboard avatars of non-friends, requested from Steam when missing

namespace fixhop
{
    void refuse_if_missing_insecure();

    namespace
    {
        using player_move_fn = void(__cdecl *)(playermove_t *pm, int server);
        using frame_fn = void(__cdecl *)(double time);
        using draw_tris_fn = void(__cdecl *)();

        // defaults until the console cvars are registered, which happens on the first engine frame
        volatile bool g_debug = false;

        void **g_engfuncs = nullptr;
        cvar_t *g_cv_enabled = nullptr;
        cvar_t *g_cv_mute_jumps = nullptr;
        cvar_t *g_cv_debug = nullptr;
        cvar_t *g_cv_sensfix = nullptr;
        cvar_t *g_cv_beamfix = nullptr;
        cvar_t *g_cv_beamcap = nullptr;
        cvar_t *g_cv_avatars = nullptr;
        cvar_t *g_cv_version = nullptr;
        int g_cvar_attempts = 0;
        bool g_bootstrapped = false;

        HMODULE g_client = nullptr;
        detour g_move;  // client.dll!HUD_PlayerMove, the fixes that need a command
        detour g_frame; // client.dll!HUD_Frame, one shot, runs at the menu too
        detour g_tris;  // client.dll!HUD_DrawTransparentTriangles, retained visualizer

        // the struct offsets are ours, the struct is the engine's, so nothing is touched until the engine has proved them right
        constexpr int layout_required = 10;
        int g_layout_good = 0;
        bool g_layout_ok = false;

        // CL_SetupPMove fills frametime from cmd.msec before calling us, and cmd
        // sits behind mb of physent arrays, so that identity cannot hold if any offset is wrong
        void validate_layout(const playermove_t *pm)
        {
            const bool sane = pm->player_index >= 0 && pm->player_index < 33
                           && pm->movetype >= 0 && pm->movetype <= 12
                           && (pm->runfuncs == 0 || pm->runfuncs == 1)
                           && pm->Con_NPrintf != nullptr
                           && pm->frametime == pm->cmd.msec / 1000.0f;

            if (!sane)
            {
                if (g_layout_good)
                    log_line("[fixhop] layout check reset (idx=%d mt=%d msec=%u ft=%.6f)",
                             pm->player_index, pm->movetype, pm->cmd.msec, pm->frametime);

                g_layout_good = 0;
                return;
            }

            // wait for non-zero msec samples so a zeroed struct cannot satisfy 0 == 0
            if (pm->cmd.msec == 0)
                return;

            if (++g_layout_good >= layout_required)
            {
                g_layout_ok = true;
                log_line("[fixhop] playermove_t layout validated, fix is live");
            }
        }

        // fixhop_version is detection probe
        // fixhop_enabled, fixhop_debug, fixhop_sensfix, fixhop_beamfix, fixhop_beamcap and fixhop_avatars are live toggles
        // registered from inside the hook, on the engine's own thread: cvar registration walks a global list
        constexpr int max_cvar_attempts = 20;

        void ensure_cvars()
        {
            if (g_engfuncs || g_cvar_attempts >= max_cvar_attempts)
                return;

            g_engfuncs = find_engfuncs(GetModuleHandleA("client.dll"));
            if (!g_engfuncs)
            {
                if (++g_cvar_attempts == max_cvar_attempts)
                    log_line("[fixhop] no cl_enginefunc_t, console cvars unavailable and the "
                             "server cannot detect this client (the movement fix still works)");
                return;
            }

            // the engine keeps the name and value pointers, so string literals
            auto reg = (register_variable_fn)g_engfuncs[register_variable_index];

            g_cv_version = reg("fixhop_version", build_version, 0);
            g_cv_enabled = reg("fixhop_enabled", "1", 0);
            g_cv_mute_jumps = reg("fixhop_mute_jumps", "0", 0);
            g_cv_debug = reg("fixhop_debug", "0", 0);
            g_cv_sensfix = reg("fixhop_sensfix", "1", 0);
            g_cv_beamfix = reg("fixhop_beamfix", "1", 0);
            g_cv_beamcap = reg("fixhop_beamcap", "1", 0);
            g_cv_avatars = reg("fixhop_avatars", "1", 0);

            log_line("[fixhop] registered fixhop_version=%s, fixhop_enabled, fixhop_mute_jumps, "
                     "fixhop_debug, fixhop_sensfix, fixhop_beamfix, fixhop_beamcap, fixhop_avatars (engfuncs at %p)",
                     build_version, (void *)g_engfuncs);

            beam_msg::attach(g_engfuncs);
        }

        // each fix is on until its cvar exists to say otherwise
        void read_cvars()
        {
            if (g_cv_debug)
                g_debug = (g_cv_debug->value != 0.0f);

            bhop::enable(!g_cv_enabled || g_cv_enabled->value != 0.0f);
            bhop::mute_jumps(g_cv_mute_jumps && g_cv_mute_jumps->value != 0.0f);
            sensfix::enable(!g_cv_sensfix || g_cv_sensfix->value != 0.0f);
            beam_msg::enable(!g_cv_beamfix || g_cv_beamfix->value != 0.0f);
            beam_pool::enable(!g_cv_beamcap || g_cv_beamcap->value != 0.0f);
            avatars::enable(!g_cv_avatars || g_cv_avatars->value != 0.0f);
        }

        // cvars and the console banner
        // driven from HUD_Frame, which the engine calls every frame from the main menu onward,
        // so both are up before the player joins anything
        void bootstrap()
        {
            if (g_bootstrapped)
                return;

            ensure_cvars();

            // the sensitivity guard runs at the menu too, and this is the
            // engine's thread, so the patch cannot land under CHud::Redraw
            read_cvars();

            if (!g_engfuncs)
            {
                // stop retrying HUD_Frame once engfuncs lookup has given up
                if (g_cvar_attempts >= max_cvar_attempts)
                    g_bootstrapped = true;
                return;
            }

            code_range engine = module_range("hw.dll");
            if (!engine.base)
                engine = module_range("sw.dll");

            if (engine.contains(g_engfuncs[con_printf_index]))
            {
                auto con_printf = (con_printf_fn)g_engfuncs[con_printf_index];
                con_printf("fixhop %s (%s) loaded\n", build_version, build_commit);
                con_printf("%s\n", repo_url);
            }

            g_bootstrapped = true;
        }

        void draw_overlay(const playermove_t *pm)
        {
            pm->Con_NPrintf(0, "fixhop %s   sensfix %s", build_version,
                            sensfix::applied() ? "on" : "off");
            bhop::overlay(pm, 1);
            beam_msg::overlay(pm, 3);
            const unsigned extra = beam_pool::extra();
            pm->Con_NPrintf(4, "beamcap %s   +%u extra", extra ? "on" : "off", extra);
            pm->Con_NPrintf(5, "avatars %s   %u requested", avatars::applied() ? "on" : "off", avatars::requests());
        }

        // one shot: the bootstrap is all this is for, so it unhooks itself once
        // that is done rather than costing a detour on every rendered frame
        void __cdecl hooked_frame(double time)
        {
            bootstrap();

            g_frame.restore();
            ((frame_fn)g_frame.target)(time);

            if (g_bootstrapped)
                g_frame.active = false;
            else
                g_frame.write();
        }

        void __cdecl hooked_draw_triangles()
        {
            g_tris.restore();
            ((draw_tris_fn)g_tris.target)();
            g_tris.write();

            beam_msg::on_draw_triangles();
        }

        void __cdecl hooked_player_move(playermove_t *pm, int server)
        {
            if (pm && !g_layout_ok)
            {
                validate_layout(pm);
            }
            else if (pm)
            {
                if (pm->runfuncs)
                {
                    bootstrap(); // in case HUD_Frame could not be hooked
                    read_cvars();
                }

                bhop::on_player_move(pm);
            }

            g_move.restore();
            ((player_move_fn)g_move.target)(pm, server);
            g_move.write();

            if (pm && g_layout_ok)
                bhop::on_player_move_post(pm);

            if (pm && g_layout_ok && g_debug && pm->Con_NPrintf && !pm->server)
                draw_overlay(pm);
        }

        bool install()
        {
            HMODULE cl = GetModuleHandleA("client.dll");
            if (!cl)
                return false;

            if (!attach_detour(g_move, cl, "HUD_PlayerMove", (void *)&hooked_player_move))
                return false;

            g_client = cl;
            g_layout_ok = false;
            g_layout_good = 0;
            bhop::reset();

            // the bootstrap rides HUD_Frame so the cvars and the banner are up
            // at the main menu. without it they wait for the first map, which
            // looks exactly like the injection having failed
            attach_detour(g_frame, cl, "HUD_Frame", (void *)&hooked_frame);
            attach_detour(g_tris, cl, "HUD_DrawTransparentTriangles", (void *)&hooked_draw_triangles);

            log_line("[fixhop] the fix goes live on the first PM_PlayerMove");
            return true;
        }

        // require -insecure as an exact command-line token so a user who left
        // fixhop.asi in the game directory cannot accidentally launch into VAC
        bool has_insecure_arg()
        {
            const wchar_t *p = GetCommandLineW();
            if (!p)
                return false;

            while (*p)
            {
                while (*p == L' ' || *p == L'\t')
                    ++p;
                if (!*p)
                    break;

                const bool quoted = (*p == L'"');
                if (quoted)
                    ++p;

                const wchar_t *start = p;
                while (*p && (quoted ? (*p != L'"') : (*p != L' ' && *p != L'\t')))
                    ++p;

                const size_t len = (size_t)(p - start);
                if (quoted && *p == L'"')
                    ++p;

                if (len == 9 && _wcsnicmp(start, L"-insecure", 9) == 0)
                    return true;
            }
            return false;
        }

        HINSTANCE g_inst = nullptr;
        bool g_missing_insecure = false;
        volatile LONG g_refuse_shown = 0;

        // runs off the loader lock if RIB_Main is never called (e.g. DLL injection)
        DWORD WINAPI refuse_without_insecure(LPVOID)
        {
            // give Miles a brief window to call RIB_Main synchronously on the main thread
            Sleep(150);
            refuse_if_missing_insecure();
            return 0;
        }

        DWORD WINAPI worker(LPVOID param)
        {
            auto inst = (HINSTANCE)param;
            log_init(inst);
            log_line("[fixhop] attached to pid %lu", GetCurrentProcessId());

            for (;;)
            {
                HMODULE cl = GetModuleHandleA("client.dll");

                // unloaded or reloaded, so the saved bytes and target are stale
                if (g_move.active && cl != g_client)
                {
                    log_line("[fixhop] client.dll changed (%p -> %p), re-hooking", g_client, cl);
                    g_move = detour{};
                    g_frame = detour{};
                    g_tris = detour{};
                    g_engfuncs = nullptr;
                    g_cv_version = g_cv_enabled = g_cv_mute_jumps = g_cv_debug = g_cv_sensfix = nullptr;
                    g_cv_beamfix = g_cv_beamcap = g_cv_avatars = nullptr;
                    g_cvar_attempts = 0;
                    g_bootstrapped = false;
                    sensfix::reset();
                    beam_msg::reset();
                    beam_pool::reset();
                }

                if (!g_move.active && cl)
                    install();

                Sleep(500);
            }
        }
    }

    BOOL CALLBACK hide_process_window(HWND hwnd, LPARAM pid)
    {
        DWORD win_pid = 0;
        const DWORD win_tid = GetWindowThreadProcessId(hwnd, &win_pid);
        if (win_pid == (DWORD)pid && IsWindowVisible(hwnd))
        {
            if (win_tid == GetCurrentThreadId())
                ShowWindow(hwnd, SW_HIDE);
            else
                ShowWindowAsync(hwnd, SW_HIDE);
        }
        return TRUE;
    }

    // called synchronously from RIB_Main on the main thread for .asi loads
    // (halting game startup before the menu), or from the fallback thread when
    // injected as a .dll
    void refuse_if_missing_insecure()
    {
        if (!g_missing_insecure)
            return;
        if (InterlockedExchange(&g_refuse_shown, 1) != 0)
            return;

        log_init(g_inst);
        log_line("[fixhop] refused to start: -insecure launch option is missing");

        // hide any game window and restore desktop display mode so the game
        // disappears immediately as the dialog opens
        EnumWindows(hide_process_window, (LPARAM)GetCurrentProcessId());
        ChangeDisplaySettingsW(nullptr, 0);

        MessageBoxA(
            nullptr,
            "fixhop requires Counter-Strike to be launched with -insecure.\n\n"
            "Add -insecure to your Steam Launch Options "
            "(Counter-Strike -> Properties -> Launch Options).",
            "fixhop",
            MB_OK | MB_ICONERROR | MB_SETFOREGROUND | MB_TOPMOST | MB_SYSTEMMODAL);

        ExitProcess(1);
    }

    void attach(HINSTANCE inst)
    {
        // prevent a second copy (e.g. fixhop.asi + fixhop.dll) from installing
        // conflicting detours on the same exports
        char mutex_name[64];
        snprintf(mutex_name, sizeof(mutex_name), "Local\\fixhop_%lu", GetCurrentProcessId());
        HANDLE guard = CreateMutexA(nullptr, FALSE, mutex_name);
        if (guard && GetLastError() == ERROR_ALREADY_EXISTS)
        {
            CloseHandle(guard);
            return;
        }

        // miles frees a .asi that registers no codec. pin the module before it
        // can happen (needed both for hooks and while refuse_if_missing_insecure
        // displays its dialog)
        HMODULE self = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                           (LPCSTR)inst, &self);

        g_inst = inst;
        if (!has_insecure_arg())
        {
            g_missing_insecure = true;
            if (HANDLE th = CreateThread(nullptr, 0, refuse_without_insecure, nullptr, 0, nullptr))
                CloseHandle(th);
            return;
        }

        if (HANDLE th = CreateThread(nullptr, 0, worker, inst, 0, nullptr))
            CloseHandle(th);
    }
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(inst);
        fixhop::attach(inst);
    }
    return TRUE;
}
