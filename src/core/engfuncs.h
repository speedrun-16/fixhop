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

    struct model_s;

    // subset of triangleapi_t (common/triangleapi.h), exact HLSDK layout
    struct triangleapi_t
    {
        int version;
        void(__cdecl *RenderMode)(int mode);
        void(__cdecl *Begin)(int primitiveCode);
        void(__cdecl *End)();
        void(__cdecl *Color4f)(float r, float g, float b, float a);
        void(__cdecl *Color4ub)(unsigned char r, unsigned char g, unsigned char b, unsigned char a);
        void(__cdecl *TexCoord2f)(float u, float v);
        void(__cdecl *Vertex3fv)(float *worldPnt);
        void(__cdecl *Vertex3f)(float x, float y, float z);
        void(__cdecl *Brightness)(float brightness);
        void(__cdecl *CullFace)(int style);
        int(__cdecl *SpriteTexture)(model_s *pSpriteModel, int frame);
        int(__cdecl *WorldToScreen)(float *world, float *screen);
        void(__cdecl *Fog)(float flFogColor[3], float flStart, float flEnd, int bOn);
        void(__cdecl *ScreenToWorld)(float *screen, float *world);
        void(__cdecl *GetMatrix)(const int pname, float *matrix);
        int(__cdecl *BoxInPVS)(float *mins, float *maxs);
        void(__cdecl *LightAtPoint)(float *pos, float *value);
        void(__cdecl *Color4fRendermode)(float r, float g, float b, float a, int rendermode);
        void(__cdecl *FogParams)(float flDensity, int iFogSkybox);
    };

    using register_variable_fn = cvar_t *(__cdecl *)(const char *name, const char *value, int flags);
    using get_cvar_pointer_fn = cvar_t *(__cdecl *)(const char *name);
    using get_level_name_fn = const char *(__cdecl *)();
    using get_model_by_index_fn = model_s *(__cdecl *)(int index);
    using con_printf_fn = void(__cdecl *)(const char *fmt, ...);
    using user_msg_hook_fn = int(__cdecl *)(const char *name, int size, void *buf);
    using hook_user_msg_fn = int(__cdecl *)(const char *name, user_msg_hook_fn fn);
    using server_cmd_fn = int(__cdecl *)(const char *cmd);
    using beam_points_fn = void *(__cdecl *)(float *start, float *end, int model, float life,
                                             float width, float amplitude, float brightness,
                                             float speed, int start_frame, float frame_rate,
                                             float r, float g, float b);

    // member indices into cl_enginefunc_t (APIProxy.h), counted in declaration order.
    // index 72 is checked at runtime via pfnGetCvarPointer("cl_cmdrate"), which vouches
    // for the table alignment across every index below and immediately after it
    constexpr int register_variable_index = 14;
    constexpr int hook_user_msg_index = 18;
    constexpr int server_cmd_index = 19;
    constexpr int con_printf_index = 40;
    constexpr int get_cvar_pointer_index = 72;
    constexpr int get_level_name_index = 74;
    constexpr int tri_api_index = 82;
    constexpr int efx_api_index = 83;
    constexpr int get_model_by_index_index = 107;

    // member index of R_BeamPoints inside efx_api_t (r_efx.h)
    constexpr int efx_beam_points_index = 62;

    // the table, or null. never returns an unvalidated candidate
    void **find_engfuncs(HMODULE client);
}
