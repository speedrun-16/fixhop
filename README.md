# fixhop

Client-side fixes for Counter-Strike 1.6 speedrunning.

| Fix | What it solves | Toggle | Server support |
|---|---|---|---|
| **Auto-bhop prediction** | Removes high-ping jump delay & held-duck flicker | `fixhop_enabled` | Optional (`jz` in `physinfo`) |
| **Sensitivity `< 0.2`** | Stops the client snapping low sensitivity to `1` | `fixhop_sensfix` | None |
| **Beam pool (`+4096`)** | Eliminates beam flicker past the engine's 128-beam cap | `fixhop_beamcap` | None |
| **`FixhopBeam`** | Beams past ±4096 units & flicker-free retained visualizer paths | `fixhop_beamfix` | Required (`FixhopBeam` usermsg) |
| **Scoreboard avatars** | Shows non-friends' Steam avatars again (temporary Steam client workaround) | `fixhop_avatars` | None |

Tested on the current Steam client:

```text
Protocol version 48
Exe version 1.1.2.7/Stdio (cstrike)
Exe build: 19:06:31 Oct  7 2024 (10210)
```

---

## Install & Run

> [!WARNING]
> **VAC safety:** fixhop hooks and patches the running game client and **refuses to start (showing an error dialog and exiting) unless Counter-Strike is launched with `-insecure`**. Add `-insecure` to your Steam Launch Options (`Steam -> Counter-Strike -> Properties -> Launch Options`), and remove `fixhop.asi` when you want to play on VAC-secured servers.

Download from the [latest release](https://github.com/speedrun-16/fixhop/releases/latest) or the rolling [nightly build](https://github.com/speedrun-16/fixhop/releases/tag/nightly).

| Archive | Route | How to use |
|---|---|---|
| `fixhop-asi.zip` | Drop-in (`.asi`) | Place `fixhop.asi` next to `hl.exe` and add `-insecure` to Steam launch options. Delete `fixhop.asi` to uninstall. |
| `fixhop-injector.zip` | Injector (`run.bat`) | Extract anywhere and run `run.bat`, which launches CS 1.6 with `-insecure` and injects `fixhop.dll`. |

### Console cvars

Cvars register on the first engine frame (after `config.cfg` runs), so set them from the console or a bind. `fixhop.log` is written beside the module and records what each fix found and did.

| Cvar | Default | Description |
|---|---|---|
| `fixhop_version` | build version | Version string (used by servers to detect fixhop) |
| `fixhop_enabled` | `1` | Auto-bhop prediction (`0` on non-autobhop servers) |
| `fixhop_mute_jumps` | `0` | Mute predicted jump sounds (`1` = silent jumps) |
| `fixhop_sensfix` | `1` | Sensitivity `< 0.2` snap fix |
| `fixhop_beamfix` | `1` | `FixhopBeam` usermsg receiver & retained visualizer |
| `fixhop_beamcap` | `1` | `+4096` beam pool (turning off takes effect next map) |
| `fixhop_avatars` | `1` | Request missing scoreboard avatars from Steam |
| `fixhop_debug` | `0` | In-game `Con_NPrintf` status overlay |

---

## Fixes

### Auto-bhop prediction

Server-side auto-bhop applied from `PlayerPreThink` is invisible to the stock client, which keeps predicting you grounded until the server snapshot arrives one round trip later, delaying every jump at higher ping.

fixhop writes the same jump velocity on entry to `HUD_PlayerMove` (the client equivalent of `PlayerPreThink`) and restores the `IN_DUCK`/`IN_JUMP` `oldbuttons` bits that `entity_state_t` omits, fixing held-duck flicker and phantom resimulation hops.

```c
PM_CategorizePosition();              // velocity[2] > 180 sets onground = -1
if (buttons & IN_JUMP) PM_Jump();     // airborne: no-op, grounded: jump not released, no-op
if (onground != -1) {
    velocity[2] = 0;                  // where an unpredicted hop dies
    PM_Friction();
}
```

### Sensitivity below 0.2

The stock client checks `sensitivity < 0.2` every ~2 seconds, snaps it to `1`, and then reverts it in a loop. fixhop locates that branch in `client.dll` by signature and skips it.

### Beam pool expansion (`fixhop_beamcap`)

GoldSrc allocates a fixed pool of **128** `BEAM` structs (`0x3E00` bytes) inside `hw.dll` and silently drops the 129th live beam. On maps with multiple 3D zone boxes (12 beams each), hook ropes, pings, trails, or server-redrawn visualizers, the live count easily passes 128; whichever beams happen to grab a free slot changes from frame to frame, making everything flicker.

Because the engine has no cvar or API to resize that pool in place, fixhop detours `R_ClearBeams` (the routine that zeroes `gBeams` and rebuilds the singly linked free list `gpFreeBeams` on every map clear) and prepends a zeroed block of **4096 extra beam slots** onto the free head. The engine's beam code cycles through the extra nodes transparently, so the pool grows to 4224 beams on every server with zero server-side changes.

Setting `fixhop_beamcap 0` disables splicing on subsequent map loads (already-spliced nodes stay safely on the current map's free list until the next map clear).

### Beams past ±4096 & retained visualizer (`FixhopBeam`)

Stock `TE_BEAMPOINTS` coordinates travel as 16-bit signed eighths of a unit (`[-4096, +4095.875]`), so anything farther out wraps by 8192 units across the map.

fixhop hooks a custom `"FixhopBeam"` usermsg through the engine's public `pfnHookUserMsg` (no `hw.dll` signature scan or engine patching):

- **Out-of-range single beams (`op 0`):** full 32-bit float coordinates drawn via `pEfxAPI->R_BeamPoints`.
- **Stateless batched beams (`op 1..2`):** packed polyline strips and landing markers via `pEfxAPI->R_BeamPoints`.
- **Retained visualizer (`op 3..8`):** uploaded once over reliable `MSG_ONE` and rendered every frame via `HUD_DrawTransparentTriangles` + `pTriAPI` within the server-chosen radius (e.g. 8192 u ahead and behind) with zero refresh flicker and zero ongoing bandwidth. Clears automatically on `vis_clear`, map change, disconnect, or server switch.

Stock servers never register `FixhopBeam`, so unrelated servers and map beams are completely untouched.

### Scoreboard avatars (`fixhop_avatars`)

Since about 18 Nov 2026 the Steam client no longer caches the persona data of other players on the same server, so the scoreboard only shows avatars of friends ([ValveSoftware/halflife#4043](https://github.com/ValveSoftware/halflife/issues/4043)). `client.dll` reads avatars with `ISteamFriends::GetMediumFriendAvatar` and never calls `RequestUserInformation`, so it relied on that cache.

fixhop swaps the avatar getters in the `SteamFriends017` vtable (the version `client.dll` asks for) for pass-throughs. When Steam answers `0` ("nothing cached") for an individual account, fixhop also calls `RequestUserInformation(user, false)`, at most once per player every 30 seconds; the scoreboard draws the avatar on its next pass. The slot offsets are read from `steam_api.dll`'s flat exports rather than hardcoded, and the fix stays off if anything does not match. Same approach as [NextClient's fix](https://github.com/hostsrc/NextClient/commit/5ae8239edc0e7e4c6e8da1f7ac6c522f3ee4211f). It becomes unnecessary once Valve fixes the client.

---

## Server Integration

### 1. Client detection & live toggle

Query `fixhop_version` once after connect with `pfnQueryClientCvarValue2` (clients without fixhop answer `Bad CVAR request`).

- `FixhopBeam` and the enlarged beam pool require **`fixhop_version >= 1.1.0`**.
- Query `fixhop_beamfix` once on connect and handle the `fixhop_beamfix 0`/`1` client command: fixhop pushes that command automatically whenever a player toggles `fixhop_beamfix` live, letting your server switch between `FixhopBeam` and stock `TE_BEAMPOINTS` instantly with zero polling.

### 2. Custom jump velocity (`jz`)

fixhop defaults to `250.0` (the speedrun mod default). Publish per-player overrides in `physinfo` under `jz` on connect and whenever the player's category/mode changes:

```c
engfunc(EngFunc_SetPhysicsKeyValue, id, "jz", "250.0")   // AMXX
g_engfuncs.pfnSetPhysicsKeyValue(edict, "jz", "250.0");  // Metamod
```

For ReGameDLL's `sv_autobunnyhopping` (stock 45-unit `PM_Jump`), use `sqrt(2 * 800 * 45)` ≈ `268.33`.

### 3. Sending `FixhopBeam`

Register `"FixhopBeam"` once on startup (`Meta_Attach` / `ServerActivate` / `plugin_precache`):

```c
int g_fixhop_beam_msg = g_engfuncs.pfnRegUserMsg("FixhopBeam", -1);    // Metamod
g_fixhop_beam_msg     = engfunc(EngFunc_RegUserMsg, "FixhopBeam", -1); // AMXX
```

Keep in-range beams (`[-4096, +4095.875]`) and stock clients on normal `TE_BEAMPOINTS`. Route out-of-range beams to `fixhop >= 1.1.0` clients (with `fixhop_beamfix != 0`) using `op 0`:

```c
// Matches GoldSrc's MSG_WriteCoord truncation: (int)(c * 8.0f) must fit in int16.
static bool in_stock_range(float c) {
    if (c < -4096.5f || c > 4096.5f) return false;
    int q = (int)(c * 8.0f);
    return q >= -32768 && q <= 32767;
}

static void write_f32(float f) {
    int bits;
    memcpy(&bits, &f, sizeof(bits));
    WRITE_LONG(bits);
}

static void send_fixhop_beam(edict_t *e, const float a[3], const float b[3],
                             int sprite, int r, int g, int bl,
                             int life, int width, int bright, int scroll) {
    MESSAGE_BEGIN(MSG_ONE_UNRELIABLE, g_fixhop_beam_msg, NULL, e);
    WRITE_BYTE(0); // op 0: single beam (34 B)
    write_f32(a[0]); write_f32(a[1]); write_f32(a[2]);
    write_f32(b[0]); write_f32(b[1]); write_f32(b[2]);
    WRITE_BYTE(sprite & 0xFF); WRITE_BYTE((sprite >> 8) & 0xFF);
    WRITE_BYTE(life);
    WRITE_BYTE(width);
    WRITE_BYTE(r); WRITE_BYTE(g); WRITE_BYTE(bl);
    WRITE_BYTE(bright);
    WRITE_BYTE(scroll);
    MESSAGE_END();
}
```

For **retained visualizer paths (`op 3..8`)**: send `vis_begin` (`op 4`) with an incremented `gen`, stream `vis_strip` (`op 5`) and `vis_markers` (`op 6`) chunks over reliable `MSG_ONE` paced at ~6 packets/tick (well below `MAX_MSGLEN`), then send `vis_end` (`op 7`) for an atomic swap on the client. Send `vis_style` (`op 8`) for instant width/marker changes without re-uploading, and `vis_clear` (`op 3`) when turning the visualizer off.

<details>
<summary><strong><code>FixhopBeam</code> wire format reference (op 0-8, max 192 B per message)</strong></summary>

All multi-byte fields are little-endian. Coordinates are raw IEEE-754 32-bit floats (`vec3` = 12 B, sent via `WRITE_LONG`).

Units match `TE_BEAMPOINTS`: `life`, `width`, and `scroll` are tenths (`* 0.1`); `r`, `g`, `b`, and `brightness` are `0..255`.

| op | Purpose | Channel | Payload layout |
|---|---|---|---|
| `0` | Single beam (`34 B`) | Unreliable | `op(u8)`, `start(vec3)`, `end(vec3)`, `sprite(u16)`, `life(u8)`, `width(u8)`, `r,g,b(3×u8)`, `brightness(u8)`, `scroll(u8)` |
| `1` | Polyline strip (`10 + 12·N B`, `N = 2..15` verts) | Unreliable | `op(u8)`, `sprite(u16)`, `life(u8)`, `width(u8)`, `r,g,b(3×u8)`, `brightness(u8)`, `N(u8)`, `points[N](vec3)` |
| `2` | Landing markers (`9 + 15·N B`, `N = 1..12`) | Unreliable | `op(u8)`, `flags(u8, bit0=square)`, `sprite(u16)`, `life(u8)`, `width(u8)`, `brightness(u8)`, `extent(u8)`, `N(u8)`, `N × (foot(vec3), r,g,b(3×u8))` |
| `3` | `vis_clear` (`1 B`) | Reliable | `op(u8)` |
| `4` | `vis_begin` (`10 B`) | Reliable | `op(u8)`, `gen(u8)`, `sprite(u16)`, `flags(u8, bit0=square)`, `path_width(u8)`, `marker_width(u8)`, `extent(u8)`, `brightness(u8)`, `cull_blocks(u8, ×256 u)` |
| `5` | `vis_strip` (`6 + 12·N B`, `N = 2..15` verts) | Reliable | `op(u8)`, `gen(u8)`, `r,g,b(3×u8)`, `N(u8)`, `points[N](vec3)` |
| `6` | `vis_markers` (`3 + 15·N B`, `N = 1..12`) | Reliable | `op(u8)`, `gen(u8)`, `N(u8)`, `N × (foot(vec3), r,g,b(3×u8))` |
| `7` | `vis_end` (`2 B`) | Reliable | `op(u8)`, `gen(u8)` |
| `8` | `vis_style` (`6 B`) | Reliable | `op(u8)`, `flags(u8, bit0=square)`, `path_width(u8)`, `marker_width(u8)`, `extent(u8)`, `cull_blocks(u8, ×256 u)` |

</details>

---

## Build from Source

Requires a 32-bit MSVC toolset (`hl.exe` is x86):

```sh
cmake -S . -B build -A Win32
cmake --build build --config Release
```

## Author

[PWNED](https://github.com/5z3f)
