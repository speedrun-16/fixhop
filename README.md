# fixhop

Client-side fixes for Counter-Strike 1.6 speedrunning.

Every fix validates its targets at runtime before touching anything and does nothing on an unrecognised client build. Each one can be toggled live from the console.

| Fix | What it solves | Toggle | Server support |
|---|---|---|---|
| **Auto-bhop prediction** | Removes high-ping jump delay & held-duck flicker | `fixhop_enabled` | Optional (`jz` in `physinfo`) |
| **Sensitivity `< 0.2`** | Stops the client snapping low sensitivity to `1` | `fixhop_sensfix` | None |
| **Beam pool (`+4096`)** | Eliminates beam flicker past the engine's 128-beam cap | `fixhop_beamcap` | None |
| **`FixhopBeam`** | Beams past ±4096 units & flicker-free retained visualizer paths | `fixhop_beamfix` | Required (`FixhopBeam` usermsg) |

Tested on the current Steam client:

```text
Protocol version 48
Exe version 1.1.2.7/Stdio (cstrike)
Exe build: 19:06:31 Oct  7 2024 (10210)
```

---

## Install & Run

> [!WARNING]
> **VAC safety:** fixhop hooks and patches the running game client and **refuses to start unless Counter-Strike is launched with `-insecure`**. Add `-insecure` to your Steam Launch Options (`Steam → Counter-Strike → Properties → Launch Options`), and remove `fixhop.asi` when you want to play on VAC-secured servers.

Download from the [latest release](https://github.com/speedrun-16/fixhop/releases/latest) or the rolling [nightly build](https://github.com/speedrun-16/fixhop/releases/tag/nightly) (also attached to every GitHub Actions run). Pick **one** route (do not use both at the same time):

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
| `fixhop_sensfix` | `1` | Sensitivity `< 0.2` snap fix |
| `fixhop_beamfix` | `1` | `FixhopBeam` usermsg receiver & retained visualizer |
| `fixhop_beamcap` | `1` | `+4096` beam pool (turning off takes effect next map) |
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

### Beam flicker past 128 beams

The client engine draws beams from a fixed 128-slot pool and silently drops anything beyond it, causing server-redrawn beams to flicker. fixhop hooks `R_ClearBeams` (which rebuilds the free list on every map clear) and prepends 4096 extra beam slots. Purely client-side.

### Beams past ±4096 & retained visualizer (`FixhopBeam`)

Stock `TE_BEAMPOINTS` coordinates travel as 16-bit signed eighths of a unit (`[-4096, +4095.875]`), so anything farther out wraps by 8192 units across the map.

fixhop hooks a custom `"FixhopBeam"` usermsg through the engine's public `pfnHookUserMsg` (no `hw.dll` signature scan or engine patching):

- **Out-of-range single beams (`op 0`):** 24-bit fixed-point coordinates (±1,048,576 u) drawn via `pEfxAPI->R_BeamPoints`.
- **Stateless batched beams (`op 1..2`):** packed polyline strips and landing markers via `pEfxAPI->R_BeamPoints`.
- **Retained visualizer (`op 3..8`):** uploaded once over reliable `MSG_ONE` and rendered every frame via `HUD_DrawTransparentTriangles` + `pTriAPI` within the server-chosen radius (e.g. 8192 u ahead and behind) with zero refresh flicker and zero ongoing bandwidth. Clears automatically on `vis_clear`, map change, disconnect, or server switch.

Stock servers never register `FixhopBeam`, so unrelated servers and map beams are completely untouched.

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

// Packs a world coordinate into a signed 24-bit 1/8-unit integer (3 bytes LE).
static void write_i24(float c) {
    long q = lroundf(c * 8.0f);

    // Signed 24-bit integers hold [-2^23, 2^23 - 1] = [-8388608, 8388607]
    // (+-1,048,576 world units). Because only the low 3 bytes go on the wire
    // and the client sign-extends bit 23 back to int32, any value outside this
    // range would silently wrap modulo 2^24; clamping saturates it safely instead.
    if (q < -8388608L) q = -8388608L;
    if (q >  8388607L) q =  8388607L;

    // Cast to unsigned before shifting so right-shifting negative values is
    // standard-defined across compilers (no implementation-defined sign shift).
    unsigned int u = (unsigned int)q;
    WRITE_BYTE((int)(u & 0xFFu));
    WRITE_BYTE((int)((u >> 8) & 0xFFu));
    WRITE_BYTE((int)((u >> 16) & 0xFFu));
}

static void send_fixhop_beam(edict_t *e, const float a[3], const float b[3],
                             int sprite, int r, int g, int bl,
                             int life, int width, int bright, int scroll) {
    MESSAGE_BEGIN(MSG_ONE_UNRELIABLE, g_fixhop_beam_msg, NULL, e);
    WRITE_BYTE(0); // op 0: single beam (28 B)
    write_i24(a[0]); write_i24(a[1]); write_i24(a[2]);
    write_i24(b[0]); write_i24(b[1]); write_i24(b[2]);
    WRITE_BYTE(sprite & 0xFF); WRITE_BYTE((sprite >> 8) & 0xFF);
    WRITE_BYTE(life);
    WRITE_BYTE(width);
    WRITE_BYTE(r); WRITE_BYTE(g); WRITE_BYTE(bl);
    WRITE_BYTE(bright);
    WRITE_BYTE(scroll);
    MESSAGE_END();
}
```

For **retained visualizer paths (`op 3..8`)**: send `vis_begin` (`op 4`) with an incremented `gen`, stream `vis_strip` (`op 5`) and `vis_markers` (`op 6`) chunks over reliable `MSG_ONE` paced at ~4 packets/tick (well below `MAX_MSGLEN`), then send `vis_end` (`op 7`) for an atomic swap on the client. Send `vis_style` (`op 8`) for instant width/marker changes without re-uploading, and `vis_clear` (`op 3`) when turning the visualizer off.

<details>
<summary><strong><code>FixhopBeam</code> wire format reference (op 0–8, max 192 B per message)</strong></summary>

All multi-byte fields are little-endian. Coordinates use signed 1/8-unit fixed point (`q = lroundf(c * 8.0f)`):

- `i24`: 3 bytes `[q & 0xFF, (q >> 8) & 0xFF, (q >> 16) & 0xFF]` (range ±1,048,576 u)
- `i16`: 2 bytes `[d & 0xFF, (d >> 8) & 0xFF]` (step delta ±4096 u)

Units match `TE_BEAMPOINTS`: `life`, `width`, and `scroll` are tenths (`* 0.1`); `r`, `g`, `b`, and `brightness` are `0..255`.

| op | Purpose | Channel | Payload layout |
|---|---|---|---|
| `0` | Single beam (`28 B`) | Unreliable | `op(u8)`, `start(3×i24)`, `end(3×i24)`, `sprite(u16)`, `life(u8)`, `width(u8)`, `r,g,b(3×u8)`, `brightness(u8)`, `scroll(u8)` |
| `1` | Polyline strip (`19 + 6·N B`, `N ≤ 28`) | Unreliable | `op(u8)`, `sprite(u16)`, `life(u8)`, `width(u8)`, `r,g,b(3×u8)`, `brightness(u8)`, `N(u8)`, `p0(3×i24)`, `N × delta(3×i16)` |
| `2` | Landing markers (`9 + 12·N B`, `N ≤ 15`) | Unreliable | `op(u8)`, `flags(u8, bit0=square)`, `sprite(u16)`, `life(u8)`, `width(u8)`, `brightness(u8)`, `extent(u8)`, `N(u8)`, `N × (foot(3×i24), r,g,b(3×u8))` |
| `3` | `vis_clear` (`1 B`) | Reliable | `op(u8)` |
| `4` | `vis_begin` (`10 B`) | Reliable | `op(u8)`, `gen(u8)`, `sprite(u16)`, `flags(u8, bit0=square)`, `path_width(u8)`, `marker_width(u8)`, `extent(u8)`, `brightness(u8)`, `cull_blocks(u8, ×256 u)` |
| `5` | `vis_strip` (`15 + 6·N B`, `N ≤ 29`) | Reliable | `op(u8)`, `gen(u8)`, `r,g,b(3×u8)`, `N(u8)`, `p0(3×i24)`, `N × delta(3×i16)` |
| `6` | `vis_markers` (`3 + 12·N B`, `N ≤ 15`) | Reliable | `op(u8)`, `gen(u8)`, `N(u8)`, `N × (foot(3×i24), r,g,b(3×u8))` |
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

Outputs are written to `bin/` (`fixhop.dll`, `fixhop.asi`, `inject.exe`).

## Author

[PWNED](https://github.com/5z3f)
