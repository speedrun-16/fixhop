#include "fixes/avatars/avatars.h"

#include <cstdint>
#include <cstring>

#include "core/log.h"
#include "core/module.h"

namespace fixhop::avatars
{
    namespace
    {
        // CSteamID is a single uint64 passed by value, so on x86 the method
        // is __thiscall(this, lo, hi) and pops 8 bytes. a __fastcall with an
        // unused edx has the same shape and can stand in for it
        using steamid_t = std::uint64_t;
        static_assert(sizeof(steamid_t) == 8, "CSteamID is 8 bytes on the wire");

        using avatar_fn = int(__thiscall *)(void *self, steamid_t id);
        using friends_accessor_fn = void *(__cdecl *)();
        using request_info_fn = bool(__cdecl *)(void *self, steamid_t id, bool name_only);

        // the interface version client.dll asks SteamInternal_FindOrCreateUserInterface for.
        // steam_api.dll's flat exports are compiled against the same version, which is
        // what lets their code tell us the vtable layout
        constexpr char friends_version[] = "SteamFriends017";

        enum slot_kind { small_slot, medium_slot, large_slot, slot_count };

        const char *const flat_names[slot_count] = {
            "SteamAPI_ISteamFriends_GetSmallFriendAvatar",
            "SteamAPI_ISteamFriends_GetMediumFriendAvatar",
            "SteamAPI_ISteamFriends_GetLargeFriendAvatar",
        };

        struct slot
        {
            void **entry = nullptr;
            avatar_fn original = nullptr;
        };

        slot g_slots[slot_count];
        request_info_fn g_request = nullptr;

        volatile bool g_on = true;
        bool g_applied = false;
        bool g_given_up = false;
        DWORD g_next_try = 0;
        volatile LONG g_requests = 0;

        // a server holds 32 players; the table only has to outlast one server.
        // when it fills it is cleared, which at worst asks Steam once more
        constexpr DWORD retry_after_ms = 30 * 1000;
        constexpr int tracked_max = 128;
        constexpr LONG logged_max = 64;

        struct tracked
        {
            steamid_t id;
            DWORD last;
        };

        SRWLOCK g_lock = SRWLOCK_INIT;
        tracked g_tracked[tracked_max];
        int g_tracked_count = 0;

        bool is_individual(steamid_t id)
        {
            const DWORD account = (DWORD)id;
            const unsigned type = (unsigned)((id >> 52) & 0xF);
            const unsigned universe = (unsigned)(id >> 56);
            return account != 0 && type == 1 && universe != 0;
        }

        // true when id has not been asked about in the last retry_after_ms
        bool claim(steamid_t id)
        {
            const DWORD now = GetTickCount();

            AcquireSRWLockExclusive(&g_lock);

            bool due = true;
            int i = 0;
            for (; i < g_tracked_count; i++)
            {
                if (g_tracked[i].id != id)
                    continue;

                due = (now - g_tracked[i].last) >= retry_after_ms;
                if (due)
                    g_tracked[i].last = now;
                break;
            }

            if (i == g_tracked_count)
            {
                if (g_tracked_count == tracked_max)
                    g_tracked_count = 0;
                g_tracked[g_tracked_count++] = { id, now };
            }

            ReleaseSRWLockExclusive(&g_lock);
            return due;
        }

        // only "nothing cached" needs a request. a positive handle is an image
        // (Steam's placeholder while it downloads, then the real one) and -1
        // means Steam is already loading it
        int request_if_missing(void *self, steamid_t id, int handle)
        {
            if (handle != 0 || !g_on || !is_individual(id) || !claim(id))
                return handle;

            // false: the avatar as well as the name
            g_request(self, id, false);

            const LONG n = InterlockedIncrement(&g_requests);
            if (n <= logged_max)
                log_line("[fixhop] avatars: requested user info for %llu%s", id,
                         n == logged_max ? " (further requests not logged)" : "");
            return handle;
        }

        int __fastcall hooked_small(void *self, void *, steamid_t id)
        {
            return request_if_missing(self, id, g_slots[small_slot].original(self, id));
        }

        int __fastcall hooked_medium(void *self, void *, steamid_t id)
        {
            return request_if_missing(self, id, g_slots[medium_slot].original(self, id));
        }

        int __fastcall hooked_large(void *self, void *, steamid_t id)
        {
            return request_if_missing(self, id, g_slots[large_slot].original(self, id));
        }

        void *const replacements[slot_count] = {
            (void *)&hooked_small,
            (void *)&hooked_medium,
            (void *)&hooked_large,
        };

        // the vtable offset a flat export dispatches through, or -1
        //
        //   55                push ebp
        //   8B EC             mov  ebp, esp
        //   8B 4D 08          mov  ecx, [ebp+8]       ; self
        //   ...               pushes of the arguments
        //   8B 01             mov  eax, [ecx]         ; vtable
        //   FF 90 disp32      call [eax+disp32]
        //
        // or the same with mov eax, [eax+disp32] (8B 80) then call eax (FF D0)
        LONG flat_vtable_offset(const BYTE *fn)
        {
            constexpr BYTE prologue[] = { 0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08 };
            if (memcmp(fn, prologue, sizeof(prologue)) != 0)
                return -1;

            constexpr int window = 32;
            bool have_vtable = false;

            for (int i = sizeof(prologue); i + 6 <= window; i++)
            {
                const BYTE *p = fn + i;

                if (p[0] == 0x8B && p[1] == 0x01)
                {
                    have_vtable = true;
                    i++;
                    continue;
                }

                if (!have_vtable)
                    continue;

                const bool direct = (p[0] == 0xFF && p[1] == 0x90);
                const bool via_eax = (p[0] == 0x8B && p[1] == 0x80 && p[6] == 0xFF && p[7] == 0xD0);
                if (!direct && !via_eax)
                    continue;

                const LONG off = *(const LONG *)(p + 2);
                if (off < 0 || off > 0x400 || (off & 3) != 0)
                    return -1;
                return off;
            }

            return -1;
        }

        // finds and patches the slots. false means try again later; g_given_up
        // means this Steam does not have the shape we know
        bool install()
        {
            HMODULE api = GetModuleHandleA("steam_api.dll");
            code_range steam = module_range("steamclient.dll");
            if (!api || !steam.base)
                return false;

            auto accessor = (friends_accessor_fn)GetProcAddress(api, "SteamAPI_SteamFriends_v017");
            g_request = (request_info_fn)GetProcAddress(api, "SteamAPI_ISteamFriends_RequestUserInformation");
            if (!accessor || !g_request)
            {
                log_line("[fixhop] avatars: steam_api.dll lacks the SteamFriends017 flat API, fix not applied");
                g_given_up = true;
                return false;
            }

            // client.dll asking for another version would never go through these slots
            code_range cl = module_range("client.dll");
            if (cl.base && count_matches(cl, IMAGE_SCN_MEM_READ, friends_version, sizeof(friends_version), nullptr) == 0)
            {
                log_line("[fixhop] avatars: client.dll does not use %s, fix not applied", friends_version);
                g_given_up = true;
                return false;
            }

            LONG offsets[slot_count];
            for (int k = 0; k < slot_count; k++)
            {
                auto fn = (const BYTE *)GetProcAddress(api, flat_names[k]);
                offsets[k] = fn ? flat_vtable_offset(fn) : -1;
                if (offsets[k] < 0)
                {
                    log_line("[fixhop] avatars: %s has another shape, fix not applied", flat_names[k]);
                    g_given_up = true;
                    return false;
                }
            }

            // small, medium and large have sat next to each other in every SDK
            if (offsets[medium_slot] != offsets[small_slot] + 4 || offsets[large_slot] != offsets[medium_slot] + 4)
            {
                log_line("[fixhop] avatars: avatar getters not adjacent (+0x%lx +0x%lx +0x%lx), fix not applied",
                         offsets[small_slot], offsets[medium_slot], offsets[large_slot]);
                g_given_up = true;
                return false;
            }

            // null until Steam is up; not a reason to give up
            void *friends = accessor();
            if (!friends)
                return false;

            void **vtable = *(void ***)friends;
            if (!steam.contains(vtable))
            {
                log_line("[fixhop] avatars: %s vtable %p is outside steamclient.dll, fix not applied",
                         friends_version, (void *)vtable);
                g_given_up = true;
                return false;
            }

            for (int k = 0; k < slot_count; k++)
            {
                void **entry = vtable + offsets[k] / 4;
                if (!steam.contains(*entry) || *entry == replacements[k])
                {
                    log_line("[fixhop] avatars: slot +0x%lx points at %p, not into steamclient.dll, fix not applied",
                             offsets[k], *entry);
                    g_given_up = true;
                    return false;
                }
            }

            for (int k = 0; k < slot_count; k++)
            {
                void **entry = vtable + offsets[k] / 4;
                avatar_fn original = (avatar_fn)*entry;

                // the original has to be in place before the slot can reach the hook
                g_slots[k].entry = entry;
                g_slots[k].original = original;

                void *replacement = replacements[k];
                if (!write_code(entry, &replacement, sizeof(replacement)))
                {
                    log_line("[fixhop] avatars: VirtualProtect on the vtable failed (%lu)", GetLastError());
                    g_given_up = true;
                    return k > 0; // earlier slots are live and stay so
                }

                log_line("[fixhop] avatars: %s+0x%lx (%s) was steamclient.dll+0x%lx, now hooked",
                         friends_version, offsets[k], flat_names[k] + sizeof("SteamAPI_ISteamFriends_") - 1,
                         (unsigned long)((BYTE *)original - steam.base));
            }

            return true;
        }
    }

    void enable(bool on)
    {
        if (on != g_on)
        {
            g_on = on;
            if (g_applied)
                log_line(on ? "[fixhop] avatars: on, missing avatars are requested from Steam"
                            : "[fixhop] avatars: off, getters pass through untouched");
        }

        if (g_applied || g_given_up)
            return;

        // HUD_PlayerMove runs this every frame; Steam does not need asking that often
        const DWORD now = GetTickCount();
        if ((LONG)(now - g_next_try) < 0)
            return;
        g_next_try = now + 1000;

        g_applied = install();
        if (g_applied)
            log_line("[fixhop] avatars: %s", g_on ? "on, missing avatars are requested from Steam"
                                                  : "hooked, off until fixhop_avatars 1");
    }

    bool applied()
    {
        return g_applied;
    }

    unsigned requests()
    {
        return (unsigned)g_requests;
    }
}
