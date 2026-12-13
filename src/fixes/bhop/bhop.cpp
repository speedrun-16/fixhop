#include "fixes/bhop/bhop.h"

#include <cmath>
#include <cstdio>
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
        // Source-height jump threshold: anything above stock GoldSrc jump (~268)
        // lands past GoldSrc's 250 u/s PM_CheckFalling punch threshold even on
        // flat ground, so raise the effective threshold to Source's 350 u/s
        constexpr float source_jump_z_threshold    = 270.0f;
        constexpr float goldsrc_fall_punch_thresh  = 250.0f;
        constexpr float source_fall_punch_thresh   = 350.0f;

        volatile bool g_enabled = true;
        volatile bool g_mute_jumps = false;

        volatile float g_jump_z = default_jump_z;
        const char *g_jump_z_src = "default";
        bool g_from_physinfo = false;

        unsigned g_hops = 0;
        bool g_was_jumping = false;
        bool g_prev_jump_btn = false;

        using pm_play_sound_fn = void (*)(int, const char *, float, float, int, int);
        struct soft_landing_guard
        {
            bool             active = false;
            playermove_t    *pm = nullptr;
            pm_play_sound_fn orig_play_sound = nullptr;
            float            saved_punch_z = 0.0f;
            int              saved_step_time = 0;
        };
        soft_landing_guard g_soft_landing{};

        void __cdecl filtered_pm_play_sound(int channel, const char *sample, float volume,
                                            float attenuation, int flags, int pitch)
        {
            playermove_t *pm = g_soft_landing.pm;
            if (pm && pm->onground != -1 && pm->waterlevel == 0)
                return;
            if (g_soft_landing.orig_play_sound)
                g_soft_landing.orig_play_sound(channel, sample, volume, attenuation, flags, pitch);
        }

        void begin_suppress_soft_landing(playermove_t *pm)
        {
            g_soft_landing = soft_landing_guard{};
            if (!pm || pm->server || g_jump_z <= source_jump_z_threshold)
                return;

            const float fall_vel = -pm->velocity[2];
            if ((pm->flags & FL_ONGROUND) != 0
                || pm->movetype != MOVETYPE_WALK
                || pm->waterlevel > 0
                || fall_vel < goldsrc_fall_punch_thresh
                || fall_vel >= source_fall_punch_thresh)
            {
                return;
            }

            g_soft_landing.active          = true;
            g_soft_landing.pm              = pm;
            g_soft_landing.orig_play_sound = pm->PM_PlaySound;
            g_soft_landing.saved_punch_z   = pm->punchangle[2];
            g_soft_landing.saved_step_time = pm->flTimeStepSound;
            if (pm->PM_PlaySound)
                pm->PM_PlaySound = &filtered_pm_play_sound;
        }

        void end_suppress_soft_landing(playermove_t *pm)
        {
            if (!g_soft_landing.active)
                return;

            playermove_t *target = pm ? pm : g_soft_landing.pm;
            if (target)
            {
                if (g_soft_landing.orig_play_sound)
                    target->PM_PlaySound = g_soft_landing.orig_play_sound;
                if (target->onground != -1)
                {
                    target->punchangle[2]   = g_soft_landing.saved_punch_z;
                    target->flTimeStepSound = g_soft_landing.saved_step_time;
                }
            }
            g_soft_landing.active = false;
            g_soft_landing.pm = nullptr;
        }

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

        // mirror of PM_Jump (fresh press: fvol 1.0) and PM_UpdateStepSound (held
        // auto-bhop: fvol 0.5, 0.55 dirt, 0.7 vent, *0.35 ducking). stamping
        // velocity[2] = g_jump_z before HUD_PlayerMove causes PM_CategorizePosition
        // to clear onground (> 180), so both stock functions early-return
        void play_jump_sound(playermove_t *pm, bool held_jump)
        {
            if (g_mute_jumps || !pm->runfuncs || !pm->PM_PlaySound)
                return;
            if (pm->multiplayer && pm->movevars && !pm->movevars->footsteps)
                return;

            const float speed_sq = pm->velocity[0] * pm->velocity[0]
                                 + pm->velocity[1] * pm->velocity[1]
                                 + pm->velocity[2] * pm->velocity[2];
            if (speed_sq < 150.0f * 150.0f)
                return;

            float fvol = 1.0f;
            if (held_jump)
            {
                if (pm->flTimeStepSound > 0)
                    return;

                switch (pm->chtexturetype)
                {
                case 'D': fvol = 0.55f; break;
                case 'V': fvol = 0.70f; break;
                default:  fvol = 0.50f; break;
                }

                const bool ducking = (pm->flags & FL_DUCKING) != 0;
                pm->flTimeStepSound = ducking ? 400 : 300;
                if (ducking && pm->flDuckTime < 950.0f)
                    fvol *= 0.35f;
            }

            pm->iStepLeft = !pm->iStepLeft;
            const int r = pm->RandomLong ? pm->RandomLong(0, 1) : 0;
            // PM_PlayStepSound maps right foot -> 1/3, left foot -> 2/4
            int idx = pm->iStepLeft ? (r ? 4 : 2) : (r ? 3 : 1);

            const char *prefix = "step";
            switch (pm->chtexturetype)
            {
            case 'M': prefix = "metal"; break;
            case 'D': prefix = "dirt";  break;
            case 'V': prefix = "duct";  break;
            case 'G': prefix = "grate"; break;
            case 'T':
                prefix = "tile";
                if (pm->RandomLong && !pm->RandomLong(0, 4))
                    idx = 5;
                break;
            case 'S': prefix = "slosh"; break;
            case 'N': prefix = "snow";  break;
            default:  break;
            }

            char sample[32];
            snprintf(sample, sizeof(sample), "player/pl_%s%d.wav", prefix, idx);
            // CHAN_BODY = 4, ATTN_NORM = 0.8f, PITCH_NORM = 100
            pm->PM_PlaySound(4, sample, fvol, 0.8f, 0, 100);
        }

        // mirror of the game dll's regame_api.cpp on_jump. it is reached only
        // when PlayerPreThink sees IN_JUMP, and does not check duck, so a ducked
        // player hops like a standing one
        void apply_prethink_jump(playermove_t *pm)
        {
            const bool jump_btn = (pm->cmd.buttons & IN_JUMP) != 0;
            const bool jumping =
                   !pm->server // listenserver: the game dll already did it
                && !pm->dead && !pm->deadflag
                && !pm->spectator && pm->iuser1 <= 0
                && pm->movetype == MOVETYPE_WALK
                && jump_btn
                && on_ground(pm)
                && !(pm->flags & FL_WATERJUMP)
                && pm->waterjumptime == 0.0f
                && pm->waterlevel < 2;

            if (jumping)
            {
                const bool held_jump = g_prev_jump_btn || ((pm->oldbuttons & IN_JUMP) != 0);
                play_jump_sound(pm, held_jump);

                float vz = g_jump_z;
                // Source duck-jumps overwrite StartGravity (-4) instead of adding to it
                if (vz > source_jump_z_threshold && (pm->bInDuck || (pm->flags & FL_DUCKING)))
                    vz += 4.0f;
                pm->velocity[2] = vz;
            }

            // runfuncs is true once per command, so this counts hops and not the
            // nine or so resimulation passes each command gets at 90 ping
            if (pm->runfuncs)
            {
                if (jumping && !g_was_jumping)
                    g_hops++;

                g_was_jumping = jumping;
                if (!pm->server)
                    g_prev_jump_btn = jump_btn;
            }
        }
    }

    void enable(bool on)
    {
        g_enabled = on;
    }

    void mute_jumps(bool on)
    {
        g_mute_jumps = on;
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
        begin_suppress_soft_landing(pm);
    }

    void on_player_move_post(playermove_t *pm)
    {
        end_suppress_soft_landing(pm);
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
        g_prev_jump_btn = false;
    }
}
