#include "fixes/bhop/bhop.h"

#include <cmath>
#include <cstdlib>
#include <cstring>

#include "core/log.h"

namespace fixhop::bhop
{
    namespace
    {
        // core_feature's default path; a category can override it, and the server
        // publishes the real value per player in physinfo under "jz"
        constexpr float default_jump_z = 250.0f;

        volatile bool g_enabled = true;

        volatile float g_jump_z = default_jump_z;
        const char *g_jump_z_src = "default";
        bool g_from_physinfo = false;

        unsigned g_hops = 0;
        bool g_was_jumping = false;

        // not pm->onground: that field is seeded from entity_state_t,
        // which cstrike does not delta, so it arrives as 0 meaning "on entity 0", the world
        // flags is rewritten by PM_Move every command and is the field
        // CBasePlayer::Jump itself tests
        inline bool on_ground(const playermove_t *pm)
        {
            return (pm->flags & FL_ONGROUND) != 0;
        }

        // hand rolled rather than calling pmove->PM_Info_ValueForKey, so the hook
        // never calls back into the engine
        float infostring_float(const char *info, const char *key, float fallback)
        {
            const size_t klen = strlen(key);

            for (const char *p = info; *p == '\\'; )
            {
                const char *k = ++p;
                while (*p && *p != '\\')
                    p++;
                const size_t kl = (size_t)(p - k);
                if (*p != '\\')
                    break;

                const char *v = ++p;
                while (*p && *p != '\\')
                    p++;

                if (kl != klen || strncmp(k, key, klen) != 0)
                    continue;

                char buf[32];
                size_t vl = (size_t)(p - v);
                if (vl >= sizeof(buf))
                    vl = sizeof(buf) - 1;
                memcpy(buf, v, vl);
                buf[vl] = 0;

                const float f = (float)atof(buf);
                return f > 0.0f ? f : fallback;
            }

            return fallback;
        }

        void set_jump_z(float z, const char *src, bool physinfo)
        {
            if (z < 50.0f || z > 1000.0f)
                return;

            if (g_jump_z == z && g_from_physinfo == physinfo)
                return;

            g_jump_z = z;
            g_jump_z_src = src;
            g_from_physinfo = physinfo;
            log_line("[fixhop] server jump z = %.4f (%s)", z, src);
        }

        // prediction is seeded from entity_state_t, which does not carry oldbuttons,
        // so every resimulation pass starts believing nothing was held last command
        // a held duck then looks like a fresh press every render frame and PM_Duck restarts the duck ramp
        // we cannot know the real previous buttons, but we can infer these two:
        // both conditions are only reachable if the press already happened
        void fix_oldbuttons_seed(playermove_t *pm)
        {
            const int buttons = pm->cmd.buttons;

            if ((buttons & IN_DUCK) && (pm->bInDuck || (pm->flags & FL_DUCKING)))
                pm->oldbuttons |= IN_DUCK;

            // without this the seed pass grants a phantom hop the server never
            // gave, capped by PM_PreventMegaBunnyJumping
            if ((buttons & IN_JUMP) && !on_ground(pm))
                pm->oldbuttons |= IN_JUMP;
        }

        // mirror of the game dll's regame_api.cpp on_jump. it is reached only
        // when PlayerPreThink sees IN_JUMP, and does not check duck, so a ducked
        // player hops like a standing one
        void apply_prethink_jump(playermove_t *pm)
        {
            const bool jumping =
                   !pm->server // listenserver: the game dll already did it
                && !pm->dead && !pm->deadflag
                && !pm->spectator && pm->iuser1 <= 0
                && pm->movetype == MOVETYPE_WALK
                && (pm->cmd.buttons & IN_JUMP)
                && on_ground(pm)
                && !(pm->flags & FL_WATERJUMP)
                && pm->waterjumptime == 0.0f
                && pm->waterlevel < 2;

            if (jumping)
                pm->velocity[2] = g_jump_z;

            // runfuncs is true once per command, so this counts hops and not the
            // nine or so resimulation passes each command gets at 90 ping
            if (pm->runfuncs)
            {
                if (jumping && !g_was_jumping)
                    g_hops++;

                g_was_jumping = jumping;
            }
        }
    }

    void enable(bool on)
    {
        g_enabled = on;
    }

    void on_player_move(playermove_t *pm)
    {
        // physinfo is per player and networked, so it follows the player's
        // active category
        if (pm->runfuncs)
        {
            const float jz = infostring_float(pm->physinfo, "jz", 0.0f);
            if (jz > 0.0f)
                set_jump_z(jz, "physinfo", true);
            else if (g_from_physinfo)
                set_jump_z(default_jump_z, "default", false);
        }

        if (!g_enabled)
            return;

        fix_oldbuttons_seed(pm);
        apply_prethink_jump(pm);
    }

    void overlay(const playermove_t *pm, int line)
    {
        pm->Con_NPrintf(line, "bhop %s   jump z %.2f (%s)   hops %u",
                        g_enabled ? "ON" : "off", g_jump_z, g_jump_z_src, g_hops);

        pm->Con_NPrintf(line + 1, "ground %d  duck %d%d  vel %.0f  z %.0f",
                        on_ground(pm) ? 1 : 0,
                        pm->bInDuck ? 1 : 0,
                        (pm->flags & FL_DUCKING) ? 1 : 0,
                        (float)sqrt(pm->velocity[0] * pm->velocity[0] +
                                    pm->velocity[1] * pm->velocity[1]),
                        pm->velocity[2]);
    }

    void reset()
    {
        g_jump_z = default_jump_z;
        g_jump_z_src = "default";
        g_from_physinfo = false;
        g_hops = 0;
        g_was_jumping = false;
    }
}
