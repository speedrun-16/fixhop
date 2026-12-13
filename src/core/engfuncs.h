#pragma once

#include <windows.h>

#include "core/module.h"

// locating the client's engine function table so cvars and usermsgs can be registered
// the engine hands cl_enginefunc_t to client.dll's exported Initialize, which
// copies it into a private global. we do not race that call, we find the copy
// afterwards and refuse to use it until it has proved itself

namespace fixhop
{
    struct cvar_t
    {
        char *name;
        char *string;
        int flags;
        float value;
        cvar_t *next;
    };

    using register_variable_fn = cvar_t *(__cdecl *)(const char *name, const char *value, int flags);
    using get_cvar_pointer_fn = cvar_t *(__cdecl *)(const char *name);
    using con_printf_fn = void(__cdecl *)(const char *fmt, ...);
    using user_msg_hook_fn = int(__cdecl *)(const char *name, int size, void *buf);
    using hook_user_msg_fn = int(__cdecl *)(const char *name, user_msg_hook_fn fn);
    using beam_points_fn = void *(__cdecl *)(float *start, float *end, int model, float life,
                                             float width, float amplitude, float brightness,
                                             float speed, int start_frame, float frame_rate,
                                             float r, float g, float b);

    // member indices into cl_enginefunc_t (APIProxy.h), counted in declaration order.
    // index 72 is checked at runtime via pfnGetCvarPointer("cl_cmdrate"), which vouches
    // for the table alignment across every index below and immediately after it
    constexpr int register_variable_index = 14;
    constexpr int hook_user_msg_index = 18;
    constexpr int con_printf_index = 40;
    constexpr int get_cvar_pointer_index = 72;
    constexpr int efx_api_index = 83;

    // member index of R_BeamPoints inside efx_api_t (r_efx.h)
    constexpr int efx_beam_points_index = 62;

    // the table, or null. never returns an unvalidated candidate
    void **find_engfuncs(HMODULE client);
}
