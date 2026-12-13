# fixhop

Client-side fixes for Counter-Strike 1.6 speedrunning.

Each fix validates its targets at runtime before touching anything and does
nothing on a build it does not recognise. Every fix has its own console toggle.

Tested against the current Steam client:

```
Protocol version 48
Exe version 1.1.2.7/Stdio (cstrike)
Exe build: 19:06:31 Oct  7 2024 (10210)
```

## Auto bunnyhop prediction

Auto bhop applied server-side from `PlayerPreThink` is invisible to the client,
which keeps predicting you grounded until the snapshot carrying the real hop
lands a round trip later, so every jump starts with a lag.

fixhop writes the same jump velocity on entry to `HUD_PlayerMove`, the point in
the client pipeline where `PlayerPreThink` sits on the server, so prediction
matches at any ping.

It also restores the `oldbuttons` bits (`IN_DUCK` and `IN_JUMP`) the server
never sends in `entity_state_t`, which fixes held-duck flickering and phantom
resimulation hops.

The write works because `pm_shared` is the same code on both sides and
`velocity[2]` on entry is the only thing that differs:

```c
PM_CategorizePosition();              // velocity[2] > 180 sets onground = -1
if (buttons & IN_JUMP) PM_Jump();     // airborne: no-op, grounded: jump not released, no-op
if (onground != -1) {
    velocity[2] = 0;                  // where an unpredicted hop dies
    PM_Friction();
}
```

## Sensitivity below 0.2

The stock client snaps `sensitivity` under `0.2` to `1` every couple of seconds
and then reverts it. fixhop locates that branch in `client.dll` by signature
and skips it.

## Beams beyond 4096 units & batched paths (`FixhopBeam`)

Temp entity coordinates travel as 16-bit signed values in eighths of a unit, so
a `TE_BEAMPOINTS` endpoint past ±4096 wraps by 8192 and draws on the far side
of the map.

fixhop hooks a custom usermsg (`FixhopBeam`) through the engine's public
`pfnHookUserMsg`, draws one-shot beams through `pEfxAPI->R_BeamPoints`, and
renders retained visualizer paths every frame through `pTriAPI` on
`HUD_DrawTransparentTriangles` (no engine signature scan or code patch
required). A fixhop-aware server can send:

- **Single beams (`op 0`)** with 24-bit fixed-point coordinates (±1,048,576
  units) when a beam leaves ±4096. In-range beams stay standard `TE_BEAMPOINTS`.
- **Stateless batched strips (`op 1`)** and **landing markers (`op 2`)** for
  high-density timed beams.
- **Retained visualizer paths (`op 3..8`)** uploaded once over reliable
  `MSG_ONE` and rendered locally every frame within the server-chosen radius
  (e.g. 8192 units ahead and behind) with zero refresh flicker and zero ongoing
  bandwidth. Retained data clears automatically on `vis_clear`, map change,
  disconnect, or server switch.

Stock servers never register `FixhopBeam`, so unrelated servers and map beams
are completely untouched. See [Server admins](#server-admins) for the wire
format.

## Beam flicker past 128 beams

The client engine draws beams from a fixed pool of 128 and silently drops the
129th. Server beams carry a life and are re-sent every redraw, so once more
than 128 are live the set that gets a slot changes frame to frame and the whole
lot flickers.

fixhop hooks `R_ClearBeams` (which rebuilds the beam free list on every map
clear) and prepends a block of 4096 extra beam slots to the free head. Purely
client-side.

## Build

Prebuilt archives are published to the rolling
[nightly release](https://github.com/speedrun-16/fixhop/releases/tag/nightly),
and tagged ones whenever `VERSION` in `CMakeLists.txt` changes. The same
artifacts hang off every successful GitHub Actions run:

| archive | contents |
|---|---|
| `fixhop-asi.zip` | `fixhop.asi`, the drop-in route |
| `fixhop-injector.zip` | `fixhop.dll`, `inject.exe` and `run.bat` |

To build it yourself you need the 32-bit MSVC toolset, since `hl.exe` is x86:

```
cmake -S . -B build -A Win32
cmake --build build --config Release
```

## Run

> **VAC warning:** fixhop hooks and patches the running game client. **Always
> launch Counter-Strike with `-insecure`** (Steam → Counter-Strike → Properties
> → Launch Options → `-insecure`), and remove `fixhop.asi` before joining
> VAC-secured servers.

Two ways to load it (pick one—do not use both at the same time):

1. **Drop-in (`.asi`):** Put `fixhop.asi` next to `hl.exe` (and add `-insecure`
   to your Steam launch options). Delete `fixhop.asi` to uninstall.
2. **Injector (`run.bat`):** Extract `fixhop-injector.zip` anywhere and run
   `run.bat`, which launches Counter-Strike through Steam with `-insecure` and
   injects `fixhop.dll`.

Console cvars:

| cvar | default | description |
|---|---|---|
| `fixhop_version` | build version | version string, also how servers detect fixhop |
| `fixhop_enabled` | `1` | live toggle for auto-bhop prediction (set `0` on non-autobhop servers) |
| `fixhop_sensfix` | `1` | live toggle for the sensitivity `< 0.2` fix |
| `fixhop_beamfix` | `1` | live toggle for the `FixhopBeam` usermsg receiver |
| `fixhop_beamcap` | `1` | toggle for the +4096 beam pool (turning off takes effect next map) |
| `fixhop_debug` | `0` | live toggle for the in-game `Con_NPrintf` status overlay |

Cvars register on the first engine frame (after `config.cfg` runs), so set them
from the console or a bind.

`fixhop.log`, written beside the module, always records what each fix found and
did.

## Server admins

### Jump velocity (`jz`)

fixhop assumes a jump velocity of `250`, which is what the speedrun mod uses.
If yours differs, publish it in `physinfo` under `jz` and connected clients
pick it up:

```c
engfunc(EngFunc_SetPhysicsKeyValue, id, "jz", "250.0")       // AMXX
g_engfuncs.pfnSetPhysicsKeyValue(edict, "jz", "250.0");      // Metamod
```

Set it on connect and whenever it changes. It is per player, so per-category or
per-mode jump heights work.

If your server uses ReGameDLL's `sv_autobunnyhopping` (`PM_Jump` with the stock
45-unit jump height), the jump velocity is `sqrt(2 * 800 * 45)` ≈ `268.33`.

### Client detection

Query `fixhop_version` with `pfnQueryClientCvarValue2`. A client without fixhop
answers `Bad CVAR request`.

### `FixhopBeam` usermsg

Register a variable-length usermsg named `"FixhopBeam"` (`size = -1`) once on
startup and send it **only** via `MSG_ONE_UNRELIABLE` to clients that answered
`fixhop_version`. Keep sending normal `TE_BEAMPOINTS` to stock clients (and for
in-range beams).

All multi-byte fields are little-endian. Coordinates use signed 1/8-unit fixed
point (`q = lroundf(c * 8.0f)`):

- `i24`: 3 bytes `[q & 0xFF, (q >> 8) & 0xFF, (q >> 16) & 0xFF]` (range ±1,048,576 units)
- `i16`: 2 bytes `[d & 0xFF, (d >> 8) & 0xFF]` (step delta ±4096 units)

| op | purpose | payload layout (max 192 B) |
|---|---|---|
| `0` | Single beam (`28 B`) | `op(u8)`, `start(3×i24)`, `end(3×i24)`, `sprite(u16)`, `life(u8)`, `width(u8)`, `r,g,b(3×u8)`, `brightness(u8)`, `scroll(u8)` |
| `1` | Polyline strip (`19 + 6·N B`, `N ≤ 28`) | `op(u8)`, `sprite(u16)`, `life(u8)`, `width(u8)`, `r,g,b(3×u8)`, `brightness(u8)`, `N(u8)`, `p0(3×i24)`, `N × delta(3×i16)` |
| `2` | Landing markers (`9 + 12·N B`, `N ≤ 15`) | `op(u8)`, `flags(u8, bit0=square)`, `sprite(u16)`, `life(u8)`, `width(u8)`, `brightness(u8)`, `extent(u8)`, `N(u8)`, `N × (foot(3×i24), r,g,b(3×u8))` |
| `3` | Retained `vis_clear` (`1 B`, reliable) | `op(u8)` |
| `4` | Retained `vis_begin` (`10 B`, reliable) | `op(u8)`, `gen(u8)`, `sprite(u16)`, `flags(u8, bit0=square)`, `path_width(u8)`, `marker_width(u8)`, `extent(u8)`, `brightness(u8)`, `cull_blocks(u8, ×256 u)` |
| `5` | Retained `vis_strip` (`15 + 6·N B`, `N ≤ 29`, reliable) | `op(u8)`, `gen(u8)`, `r,g,b(3×u8)`, `N(u8)`, `p0(3×i24)`, `N × delta(3×i16)` |
| `6` | Retained `vis_markers` (`3 + 12·N B`, `N ≤ 15`, reliable) | `op(u8)`, `gen(u8)`, `N(u8)`, `N × (foot(3×i24), r,g,b(3×u8))` |
| `7` | Retained `vis_end` (`2 B`, reliable) | `op(u8)`, `gen(u8)` |
| `8` | Retained `vis_style` (`6 B`, reliable) | `op(u8)`, `flags(u8, bit0=square)`, `path_width(u8)`, `marker_width(u8)`, `extent(u8)`, `cull_blocks(u8, ×256 u)` |

Units match `TE_BEAMPOINTS`: `life`, `width`, and `scroll` are tenths (`* 0.1`);
`r`, `g`, `b`, and `brightness` are `0..255`.

## Author

[PWNED](https://github.com/5z3f)
