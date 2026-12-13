#include "fixes/beams/beam_msg.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "core/engfuncs.h"
#include "core/log.h"
#include "core/module.h"

namespace fixhop::beam_msg
{
    namespace
    {
        constexpr const char *msg_name = "FixhopBeam";

        constexpr BYTE op_single      = 0;
        constexpr BYTE op_strip       = 1;
        constexpr BYTE op_markers     = 2;
        constexpr BYTE op_vis_clear   = 3;
        constexpr BYTE op_vis_begin   = 4;
        constexpr BYTE op_vis_strip   = 5;
        constexpr BYTE op_vis_markers = 6;
        constexpr BYTE op_vis_end     = 7;
        constexpr BYTE op_vis_style   = 8;

        constexpr int single_size        = 28;
        constexpr int strip_hdr_size     = 19;
        constexpr int strip_max_segs     = 28;
        constexpr int marker_hdr_size    = 9;
        constexpr int marker_max_cnt     = 15;
        constexpr int vis_begin_size     = 10;
        constexpr int vis_strip_hdr      = 15;
        constexpr int vis_strip_max      = 29;
        constexpr int vis_marker_hdr     = 3;
        constexpr int vis_marker_max     = 15;
        constexpr int vis_end_size       = 2;
        constexpr int vis_style_size     = 6;

        // safety caps so a buggy/malicious server cannot blow client memory
        constexpr size_t max_retained_segs    = 65536;
        constexpr size_t max_retained_markers = 8192;

        // GoldSrc / OpenGL constants (common/const.h, common/triangleapi.h)
        constexpr int k_render_normal    = 0;
        constexpr int k_render_trans_add = 5;
        constexpr int tri_none           = 1;
        constexpr int tri_quads          = 2;
        constexpr int gl_modelview_mat   = 0x0BA6;

        struct vis_seg
        {
            float a[3];
            float b[3];
            float r, g, bl;
        };

        struct vis_marker
        {
            float foot[3];
            float r, g, bl;
        };

        struct vis_scene
        {
            int   sprite       = 0;
            bool  square       = false;
            float path_width   = 0.4f;
            float marker_width = 0.6f;
            float extent       = 22.0f;
            float brightness   = 200.0f / 255.0f;
            float cull_dist    = 8192.0f;
            std::vector<vis_seg>    segs;
            std::vector<vis_marker> markers;

            void clear()
            {
                sprite = 0;
                segs.clear();
                markers.clear();
            }
        };

        beam_points_fn        g_beam_points = nullptr;
        triangleapi_t        *g_tri         = nullptr;
        get_level_name_fn     g_level_name  = nullptr;
        get_model_by_index_fn g_get_model   = nullptr;
        server_cmd_fn         g_server_cmd  = nullptr;

        bool g_hooked       = false;
        bool g_enabled      = true;
        bool g_server_aware = false; // server sent at least one FixhopBeam on this map
        unsigned g_drawn    = 0;

        vis_scene g_active;
        vis_scene g_staging;
        bool      g_staging_open = false;
        BYTE      g_staging_gen  = 0;
        char      g_last_level[128] = {};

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

        void clear_retained()
        {
            g_active.clear();
            g_staging.clear();
            g_staging_open = false;
        }

        void clear_session()
        {
            clear_retained();
            g_server_aware = false;
        }

        // keep retained paths bound strictly to the current map session:
        // disconnect, server switch, or map change all invalidate immediately
        bool sync_level()
        {
            if (!g_level_name)
                return false;

            const char *lvl = g_level_name();
            if (!lvl || !lvl[0])
            {
                if (g_last_level[0] || g_server_aware || !g_active.segs.empty()
                    || !g_active.markers.empty() || g_staging_open)
                {
                    clear_session();
                    g_last_level[0] = 0;
                }
                return false;
            }

            if (strcmp(lvl, g_last_level) != 0)
            {
                if (g_last_level[0] != 0)
                    clear_session();
                strncpy(g_last_level, lvl, sizeof(g_last_level) - 1);
                g_last_level[sizeof(g_last_level) - 1] = 0;
            }
            return true;
        }

        inline void emit(float a[3], float b[3], int sprite, float life, float width,
                         float brightness, float speed, float r, float g, float bl)
        {
            g_beam_points(a, b, sprite, life, width, 0.0f, brightness, speed, 0, 0.0f, r, g, bl);
            g_drawn++;
        }

        void handle_single(const BYTE *p, int size)
        {
            if (size != single_size || !g_beam_points)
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
            if (size < strip_hdr_size || !g_beam_points)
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
            if (size < marker_hdr_size || !g_beam_points)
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

        void handle_vis_begin(const BYTE *p, int size)
        {
            if (size != vis_begin_size)
                return;

            sync_level();

            g_staging.clear();
            g_staging_gen          = p[1];
            g_staging.sprite       = read_u16(p + 2);
            g_staging.square       = (p[4] & 1) != 0;
            g_staging.path_width   = (float)p[5] * 0.1f;
            g_staging.marker_width = (float)p[6] * 0.1f;
            g_staging.extent       = (float)p[7];
            g_staging.brightness   = (float)p[8] / 255.0f;
            g_staging.cull_dist    = (float)(p[9] ? p[9] : 32) * 256.0f;
            g_staging_open         = (g_staging.sprite != 0);
        }

        void handle_vis_strip(const BYTE *p, int size)
        {
            if (!g_staging_open || size < vis_strip_hdr || p[1] != g_staging_gen)
                return;

            const int count = p[5];
            if (count < 1 || count > vis_strip_max || size != vis_strip_hdr + count * 6)
                return;

            const float r  = (float)p[2] / 255.0f;
            const float g  = (float)p[3] / 255.0f;
            const float bl = (float)p[4] / 255.0f;

            int32_t cur[3];
            read_vec_i24(p + 6, cur);

            const BYTE *dp = p + vis_strip_hdr;
            for (int i = 0; i < count; i++, dp += 6)
            {
                int32_t next[3] = {
                    cur[0] + read_i16(dp),
                    cur[1] + read_i16(dp + 2),
                    cur[2] + read_i16(dp + 4),
                };

                if (g_staging.segs.size() < max_retained_segs)
                {
                    vis_seg s;
                    to_world(cur, s.a);
                    to_world(next, s.b);
                    s.r = r; s.g = g; s.bl = bl;
                    g_staging.segs.push_back(s);
                }

                cur[0] = next[0];
                cur[1] = next[1];
                cur[2] = next[2];
            }
        }

        void handle_vis_markers(const BYTE *p, int size)
        {
            if (!g_staging_open || size < vis_marker_hdr || p[1] != g_staging_gen)
                return;

            const int count = p[2];
            if (count < 1 || count > vis_marker_max || size != vis_marker_hdr + count * 12)
                return;

            const BYTE *mp = p + vis_marker_hdr;
            for (int i = 0; i < count; i++, mp += 12)
            {
                if (g_staging.markers.size() >= max_retained_markers)
                    break;

                int32_t q[3];
                read_vec_i24(mp, q);

                vis_marker m;
                to_world(q, m.foot);
                m.r  = (float)mp[9] / 255.0f;
                m.g  = (float)mp[10] / 255.0f;
                m.bl = (float)mp[11] / 255.0f;
                g_staging.markers.push_back(m);
            }
        }

        void handle_vis_end(const BYTE *p, int size)
        {
            if (!g_staging_open || size != vis_end_size || p[1] != g_staging_gen)
                return;

            g_active = std::move(g_staging);
            g_staging.clear();
            g_staging_open = false;
        }

        void handle_vis_style(const BYTE *p, int size)
        {
            if (size != vis_style_size)
                return;

            auto apply = [&](vis_scene &sc) {
                sc.square       = (p[1] & 1) != 0;
                sc.path_width   = (float)p[2] * 0.1f;
                sc.marker_width = (float)p[3] * 0.1f;
                sc.extent       = (float)p[4];
                sc.cull_dist    = (float)(p[5] ? p[5] : 32) * 256.0f;
            };
            apply(g_active);
            if (g_staging_open)
                apply(g_staging);
        }

        int __cdecl on_beam_msg(const char *name, int size, void *buf)
        {
            if (name && strcmp(name, msg_name) != 0)
                return 0;

            if (!buf || size < 1)
                return 1;

            g_server_aware = true;
            const auto *p = (const BYTE *)buf;

            // always accept retained state updates even while fixhop_beamfix 0,
            // so toggling fixhop_beamfix back on shows the current run immediately
            switch (p[0])
            {
            case op_vis_clear:   clear_retained();            return 1;
            case op_vis_begin:   handle_vis_begin(p, size);   return 1;
            case op_vis_strip:   handle_vis_strip(p, size);   return 1;
            case op_vis_markers: handle_vis_markers(p, size); return 1;
            case op_vis_end:     handle_vis_end(p, size);     return 1;
            case op_vis_style:   handle_vis_style(p, size);   return 1;
            default: break;
            }

            if (!g_enabled)
                return 1;

            switch (p[0])
            {
            case op_single:  handle_single(p, size);  break;
            case op_strip:   handle_strip(p, size);   break;
            case op_markers: handle_markers(p, size); break;
            default: break;
            }
            return 1;
        }

        inline void draw_beam_quad(const float cam[3], const float a[3], const float b[3],
                                   float half_w, float r, float g, float bl, float bright)
        {
            const float dx = b[0] - a[0];
            const float dy = b[1] - a[1];
            const float dz = b[2] - a[2];

            const float vx = cam[0] - 0.5f * (a[0] + b[0]);
            const float vy = cam[1] - 0.5f * (a[1] + b[1]);
            const float vz = cam[2] - 0.5f * (a[2] + b[2]);

            float sx = dy * vz - dz * vy;
            float sy = dz * vx - dx * vz;
            float sz = dx * vy - dy * vx;

            const float len2 = sx * sx + sy * sy + sz * sz;
            if (len2 < 1e-6f)
                return;

            const float inv = half_w / sqrtf(len2);
            sx *= inv;
            sy *= inv;
            sz *= inv;

            g_tri->Color4f(r * bright, g * bright, bl * bright, bright);
            g_tri->TexCoord2f(0.0f, 0.0f);
            g_tri->Vertex3f(a[0] - sx, a[1] - sy, a[2] - sz);
            g_tri->TexCoord2f(1.0f, 0.0f);
            g_tri->Vertex3f(a[0] + sx, a[1] + sy, a[2] + sz);
            g_tri->TexCoord2f(1.0f, 1.0f);
            g_tri->Vertex3f(b[0] + sx, b[1] + sy, b[2] + sz);
            g_tri->TexCoord2f(0.0f, 1.0f);
            g_tri->Vertex3f(b[0] - sx, b[1] - sy, b[2] - sz);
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

        if (IsBadReadPtr(engfuncs, (get_model_by_index_index + 1) * sizeof(void *)))
            return;

        void *hook_fn = engfuncs[hook_user_msg_index];
        auto **efx    = (void **)engfuncs[efx_api_index];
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

        void *srv_fn = engfuncs[server_cmd_index];
        if (engine.contains(srv_fn))
            g_server_cmd = (server_cmd_fn)srv_fn;

        // pTriAPI + level/model helpers for retained visualizer rendering
        auto *tri = (triangleapi_t *)engfuncs[tri_api_index];
        void *lvl_fn = engfuncs[get_level_name_index];
        void *mdl_fn = engfuncs[get_model_by_index_index];
        if (engine.contains(tri) && !IsBadReadPtr(tri, sizeof(triangleapi_t))
            && tri->version == 1 && engine.contains((void *)tri->Begin)
            && engine.contains((void *)tri->GetMatrix)
            && engine.contains(lvl_fn) && engine.contains(mdl_fn))
        {
            g_tri        = tri;
            g_level_name = (get_level_name_fn)lvl_fn;
            g_get_model  = (get_model_by_index_fn)mdl_fn;
        }

        if (!g_hooked)
        {
            g_hooked = true;
            log_line("[fixhop] beamfix: hooked usermsg %s, R_BeamPoints at %s+0x%lx, triapi=%s",
                     msg_name, name, (unsigned long)((BYTE *)g_beam_points - engine.base),
                     g_tri ? "yes" : "no");
        }
    }

    void enable(bool on)
    {
        if (on == g_enabled)
            return;

        g_enabled = on;
        if (g_hooked)
            log_line(on ? "[fixhop] beamfix: on" : "[fixhop] beamfix: off");

        // tell a FixhopBeam-aware server immediately so it switches between
        // FixhopBeam and stock TE_BEAMPOINTS without polling
        if (g_server_aware && g_server_cmd)
            g_server_cmd(on ? "fixhop_beamfix 1" : "fixhop_beamfix 0");
    }

    void on_map_clear()
    {
        clear_session();
    }

    void on_draw_triangles()
    {
        if (!sync_level())
            return;

        if (!g_enabled || !g_tri || !g_get_model || g_active.sprite <= 0)
            return;

        if (g_active.segs.empty() && g_active.markers.empty())
            return;

        model_s *spr = g_get_model(g_active.sprite);
        if (!spr)
            return;

        float m[16];
        g_tri->GetMatrix(gl_modelview_mat, m);
        const float cam[3] = {
            -(m[0] * m[12] + m[1] * m[13] + m[2] * m[14]),
            -(m[4] * m[12] + m[5] * m[13] + m[6] * m[14]),
            -(m[8] * m[12] + m[9] * m[13] + m[10] * m[14]),
        };

        const float cull2 = g_active.cull_dist * g_active.cull_dist;
        const float bright = g_active.brightness;
        const float pwidth = g_active.path_width > 0.15f ? g_active.path_width : 0.15f;
        const float mwidth = g_active.marker_width > 0.15f ? g_active.marker_width : 0.15f;

        g_tri->RenderMode(k_render_trans_add);
        g_tri->CullFace(tri_none);
        g_tri->SpriteTexture(spr, 0);
        g_tri->Brightness(1.0f);
        g_tri->Begin(tri_quads);

        for (const vis_seg &s : g_active.segs)
        {
            const float mx = 0.5f * (s.a[0] + s.b[0]) - cam[0];
            const float my = 0.5f * (s.a[1] + s.b[1]) - cam[1];
            const float mz = 0.5f * (s.a[2] + s.b[2]) - cam[2];
            if (mx * mx + my * my + mz * mz > cull2)
                continue;

            draw_beam_quad(cam, s.a, s.b, pwidth, s.r, s.g, s.bl, bright);
        }

        const float ext = g_active.extent;
        for (const vis_marker &mk : g_active.markers)
        {
            const float dx = mk.foot[0] - cam[0];
            const float dy = mk.foot[1] - cam[1];
            const float dz = mk.foot[2] - cam[2];
            if (dx * dx + dy * dy + dz * dz > cull2)
                continue;

            if (!g_active.square)
            {
                const float top[3] = { mk.foot[0], mk.foot[1], mk.foot[2] + ext };
                draw_beam_quad(cam, mk.foot, top, mwidth, mk.r, mk.g, mk.bl, bright);
            }
            else
            {
                const float z = mk.foot[2] + 1.0f;
                const float c1[3] = { mk.foot[0] + ext, mk.foot[1] + ext, z };
                const float c2[3] = { mk.foot[0] - ext, mk.foot[1] + ext, z };
                const float c3[3] = { mk.foot[0] - ext, mk.foot[1] - ext, z };
                const float c4[3] = { mk.foot[0] + ext, mk.foot[1] - ext, z };
                draw_beam_quad(cam, c1, c2, mwidth, mk.r, mk.g, mk.bl, bright);
                draw_beam_quad(cam, c2, c3, mwidth, mk.r, mk.g, mk.bl, bright);
                draw_beam_quad(cam, c3, c4, mwidth, mk.r, mk.g, mk.bl, bright);
                draw_beam_quad(cam, c4, c1, mwidth, mk.r, mk.g, mk.bl, bright);
            }
        }

        g_tri->End();
        g_tri->RenderMode(k_render_normal);
    }

    void overlay(const playermove_t *pm, int line)
    {
        const bool active = g_hooked && g_enabled;
        pm->Con_NPrintf(line, "beamfix %s   vis %u/%u   beams %u",
                        active ? "on" : "off",
                        (unsigned)g_active.segs.size(),
                        (unsigned)g_active.markers.size(),
                        g_drawn);
    }

    void reset()
    {
        clear_session();
        g_last_level[0] = 0;
        g_drawn = 0;
    }
}
