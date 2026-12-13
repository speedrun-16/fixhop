#include "fixes/beams/beam_msg.h"

#include <cstdint>
#include <cstring>

#include "core/engfuncs.h"
#include "core/log.h"
#include "core/module.h"

namespace fixhop::beam_msg
{
    namespace
    {
        constexpr const char *msg_name = "FixhopBeam";

        constexpr BYTE op_single  = 0;
        constexpr BYTE op_strip   = 1;
        constexpr BYTE op_markers = 2;

        constexpr int single_size     = 28;
        constexpr int strip_hdr_size  = 19;
        constexpr int strip_max_segs  = 28;
        constexpr int marker_hdr_size = 9;
        constexpr int marker_max_cnt  = 15;

        beam_points_fn g_beam_points = nullptr;
        bool g_hooked = false;
        bool g_enabled = true;
        unsigned g_drawn = 0;

        inline uint16_t read_u16(const BYTE *p)
        {
            return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
        }

        inline int16_t read_i16(const BYTE *p)
        {
            return (int16_t)read_u16(p);
        }

        inline int32_t read_i24(const BYTE *p)
        {
            uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
            if (u & 0x800000u)
                u |= 0xFF000000u;
            return (int32_t)u;
        }

        inline void read_vec_i24(const BYTE *p, int32_t out[3])
        {
            out[0] = read_i24(p);
            out[1] = read_i24(p + 3);
            out[2] = read_i24(p + 6);
        }

        inline void to_world(const int32_t q[3], float out[3])
        {
            out[0] = (float)q[0] * 0.125f;
            out[1] = (float)q[1] * 0.125f;
            out[2] = (float)q[2] * 0.125f;
        }

        inline void emit(float a[3], float b[3], int sprite, float life, float width,
                         float brightness, float speed, float r, float g, float bl)
        {
            g_beam_points(a, b, sprite, life, width, 0.0f, brightness, speed, 0, 0.0f, r, g, bl);
            g_drawn++;
        }

        void handle_single(const BYTE *p, int size)
        {
            if (size != single_size)
                return;

            int32_t qa[3], qb[3];
            read_vec_i24(p + 1, qa);
            read_vec_i24(p + 10, qb);

            const int sprite = read_u16(p + 19);
            if (!sprite)
                return;

            float a[3], b[3];
            to_world(qa, a);
            to_world(qb, b);

            const float life   = (float)p[21] * 0.1f;
            const float width  = (float)p[22] * 0.1f;
            const float r      = (float)p[23] / 255.0f;
            const float g      = (float)p[24] / 255.0f;
            const float bl     = (float)p[25] / 255.0f;
            const float bright = (float)p[26] / 255.0f;
            const float speed  = (float)p[27] * 0.1f;

            emit(a, b, sprite, life, width, bright, speed, r, g, bl);
        }

        void handle_strip(const BYTE *p, int size)
        {
            if (size < strip_hdr_size)
                return;

            const int sprite = read_u16(p + 1);
            const int count  = p[9];
            if (!sprite || count < 1 || count > strip_max_segs)
                return;
            if (size != strip_hdr_size + count * 6)
                return;

            const float life   = (float)p[3] * 0.1f;
            const float width  = (float)p[4] * 0.1f;
            const float r      = (float)p[5] / 255.0f;
            const float g      = (float)p[6] / 255.0f;
            const float bl     = (float)p[7] / 255.0f;
            const float bright = (float)p[8] / 255.0f;

            int32_t cur[3];
            read_vec_i24(p + 10, cur);

            const BYTE *dp = p + strip_hdr_size;
            for (int i = 0; i < count; i++, dp += 6)
            {
                int32_t next[3] = {
                    cur[0] + read_i16(dp),
                    cur[1] + read_i16(dp + 2),
                    cur[2] + read_i16(dp + 4),
                };

                float a[3], b[3];
                to_world(cur, a);
                to_world(next, b);
                emit(a, b, sprite, life, width, bright, 0.0f, r, g, bl);

                cur[0] = next[0];
                cur[1] = next[1];
                cur[2] = next[2];
            }
        }

        void handle_markers(const BYTE *p, int size)
        {
            if (size < marker_hdr_size)
                return;

            const bool square = (p[1] & 1) != 0;
            const int sprite  = read_u16(p + 2);
            const int count   = p[8];
            if (!sprite || count < 1 || count > marker_max_cnt)
                return;
            if (size != marker_hdr_size + count * 12)
                return;

            const float life   = (float)p[4] * 0.1f;
            const float width  = (float)p[5] * 0.1f;
            const float bright = (float)p[6] / 255.0f;
            const float extent = (float)p[7];

            const BYTE *mp = p + marker_hdr_size;
            for (int i = 0; i < count; i++, mp += 12)
            {
                int32_t q[3];
                read_vec_i24(mp, q);

                float foot[3];
                to_world(q, foot);

                const float r  = (float)mp[9] / 255.0f;
                const float g  = (float)mp[10] / 255.0f;
                const float bl = (float)mp[11] / 255.0f;

                if (!square)
                {
                    float top[3] = { foot[0], foot[1], foot[2] + extent };
                    emit(foot, top, sprite, life, width, bright, 0.0f, r, g, bl);
                }
                else
                {
                    const float z = foot[2] + 1.0f;
                    float c1[3] = { foot[0] + extent, foot[1] + extent, z };
                    float c2[3] = { foot[0] - extent, foot[1] + extent, z };
                    float c3[3] = { foot[0] - extent, foot[1] - extent, z };
                    float c4[3] = { foot[0] + extent, foot[1] - extent, z };
                    emit(c1, c2, sprite, life, width, bright, 0.0f, r, g, bl);
                    emit(c2, c3, sprite, life, width, bright, 0.0f, r, g, bl);
                    emit(c3, c4, sprite, life, width, bright, 0.0f, r, g, bl);
                    emit(c4, c1, sprite, life, width, bright, 0.0f, r, g, bl);
                }
            }
        }

        int __cdecl on_beam_msg(const char *name, int size, void *buf)
        {
            if (name && strcmp(name, msg_name) != 0)
                return 0;

            if (!g_enabled || !g_beam_points || !buf || size < 1)
                return 1;

            const auto *p = (const BYTE *)buf;
            switch (p[0])
            {
            case op_single:  handle_single(p, size);  break;
            case op_strip:   handle_strip(p, size);   break;
            case op_markers: handle_markers(p, size); break;
            default: break;
            }
            return 1;
        }
    }

    void attach(void **engfuncs)
    {
        if (!engfuncs)
            return;

        code_range engine = module_range("hw.dll");
        const char *name = "hw.dll";
        if (!engine.base)
        {
            engine = module_range("sw.dll");
            name = "sw.dll";
        }
        if (!engine.base)
            return;

        if (IsBadReadPtr(engfuncs, (efx_api_index + 1) * sizeof(void *)))
            return;

        void *hook_fn = engfuncs[hook_user_msg_index];
        auto **efx = (void **)engfuncs[efx_api_index];
        if (!engine.contains(hook_fn) || !engine.contains(efx))
        {
            log_line("[fixhop] beamfix: HookUserMsg or pEfxAPI outside %s", name);
            return;
        }

        if (IsBadReadPtr(efx, (efx_beam_points_index + 1) * sizeof(void *))
            || !engine.contains(efx[efx_beam_points_index]))
        {
            log_line("[fixhop] beamfix: pEfxAPI->R_BeamPoints invalid in %s", name);
            return;
        }

        g_beam_points = (beam_points_fn)efx[efx_beam_points_index];
        ((hook_user_msg_fn)hook_fn)(msg_name, &on_beam_msg);

        if (!g_hooked)
        {
            g_hooked = true;
            log_line("[fixhop] beamfix: hooked usermsg %s, R_BeamPoints at %s+0x%lx",
                     msg_name, name, (unsigned long)((BYTE *)g_beam_points - engine.base));
        }
    }

    void enable(bool on)
    {
        if (on == g_enabled)
            return;

        g_enabled = on;
        if (g_hooked)
            log_line(on ? "[fixhop] beamfix: on" : "[fixhop] beamfix: off");
    }

    void overlay(const playermove_t *pm, int line)
    {
        const bool active = g_hooked && g_enabled;
        pm->Con_NPrintf(line, "beamfix %s   drawn %u", active ? "on" : "off", g_drawn);
    }

    void reset()
    {
        g_drawn = 0;
    }
}
