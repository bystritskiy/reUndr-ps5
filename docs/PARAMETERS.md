# Switches added or used by the performance and graphics changes

All of these are opt-in except `RECOMP_FAST_TIME`, `RECOMP_VK_THREAD`, `NFSU2_FPS_CAP=120`, `NFSU1_HAPTICS`
and `NFSU1_TRIGGERS`, which the PS5 build turns on by default. With nothing set, every other switch keeps the original behaviour. Set them as `KEY=VALUE`
lines in `/data/reUndr/nfsu1_env.txt`; they are read once at start. Values outside the listed
range fall back to the default unless the row says otherwise.

Background: [PERFORMANCE.md](PERFORMANCE.md) (why the clock and TLS changes), [GRAPHICS.md](GRAPHICS.md)
(what the picture options do), [HD_PACK_WORKFLOW.md](HD_PACK_WORKFLOW.md) (making an HD pack).

## Timing

| Switch | Default | Values | What it does | Cost | When to change |
|---|---|---|---|---|---|
| `RECOMP_FAST_TIME` | **1 (proposed on)** | 0, 1 | Guest clocks (`QueryPerformanceCounter`, `GetTickCount64`, `GetSystemTimeAsFileTime`, so every guest time source) from the TSC, re-anchored to `CLOCK_MONOTONIC` every 2 ms, never going backwards. 0 = the original `clock_gettime` code. Boot line `[time] fast on/off`; when on, a self-check line every 10 s. | Saves ~1 ms of guest time per race frame on the PS5 (a `clock_gettime` system call is ~20 us). Error vs `clock_gettime` 2.7-4.5 us on the console. | Set 0 if anything time-related misbehaves, for example after rest mode (re-anchoring after a TSC jump is tested on a Linux host only). |

## Frame rate and output (PS5)

| Switch | Default | Values | What it does | Cost | When to change |
|---|---|---|---|---|---|
| `NFSU2_FPS_CAP` | 120 | 30, 60, 120 | Frame rate when `nfsu1x_options.txt` has none (the port menu's Frame Rate saves one). 120 only where the output runs at 119.88 Hz, 60 elsewhere. Log: `[fps] 120 fps on a 119.880 Hz output`. | At 120 the CPU and GPU work twice as often; see [PERFORMANCE.md](PERFORMANCE.md#120-fps). | 60 for the old default. |
| `NFSU1_VIDEO_HZ` | unset | 60 | 60: Mesa's own 119.88 Hz check decides alone, as before; on a VRR display it fails, so the output stays at 59.94 Hz. Log: `[video] ...`. | - | If the display misbehaves at 120 Hz. |
| `RECOMP_VK_THREAD` | **1 on the PS5** | 0, 1 | Vulkan commands are recorded on a thread of their own; the pushbuffer executor only decodes and queues. 0 records on the executor, as before. | One more busy thread. | 0 to rule it out when something draws wrong. |
| `RECOMP_VBLANK_HZ` | the output's | 20-500 | The guest vblank rate, fixed at start (the frame rate setting changes it otherwise). | - | Testing only. |

## Measuring (PS5)

| Switch | Default | Values | What it does |
|---|---|---|---|
| `RECOMP_PROF` | unset | `<start_s>[:<length_s>]` | From `start_s` after boot for `length_s` (default 60) the guest main thread, the executor and the recording thread are sampled every millisecond into `/data/reUndr/prof.bin`, to be matched against `llvm-pie.elf` on the computer. |
| `NFSU1_PAD_SCRIPT` | unset | `ms:buttons:hold_ms,...` | Presses pad 1's buttons at fixed times after start (`cross`, `options`, `r2`, `l2+sr`, ...), for the same run every time. |
| `NFSU1_CAR_TRACE` | unset | 1 | Logs player 1's car as `ps5/src/car_state_ps5.c` reads it for the haptics: once a second a `[car] ... v=1 ...` line (rpm/top, speed in m/s, gear, pedals, and for the wheels, 0,1 front and 2,3 rear, ground, surface id, slip and spin) or `valid=0 (<why>)`; at once each landing, impact and surface change. Also turns on the haptics' and the triggers' event lines. |

## Pad haptics (PS5)

The DualSense's two actuators play sound: an AudioOut2 port of type 6 ("Vibration Output") bound to the pad's user,
with its own context and thread, so the game's audio is not touched. While a pad plays haptics its motors get 0. If
the port cannot open, the pad refuses the vibration mode, or a push fails, the pad goes back to vibration mode 2 and
the title's last motor bytes (`[PS5 haptics] pad N rumble`).

**Port menu, Controller tab.** The tab shows 10 rows at a time and scrolls with the selection. All rows apply at once.

| Row | Values | Default | Kept in |
|---|---|---|---|
| Vibration | Off, 10%..100% | 100% | `nfsu1x_options.txt`, `vibration=` |
| Adaptive Triggers | Off, On | On | `nfsu1x_options.txt`, `triggers=` |
| Haptics | Classic (the motors), Haptic | Haptic | `nfsu1_haptics.txt`, `haptics=` |
| Haptics Strength | 50% 100% 150% 200% 300% 400% | 200% | `strength=` |
| Road (smooth), Road (rough), Road Bumps, Speed, Skid, Wheel Spin, Engine, Gear Shift, Drag Shift Cue, Landing, Impact, Nitrous, Title Rumble | 0%..200% in 10% steps, 0% silences it | 100% | `road_smooth=` `road_rough=` `road_bumps=` `speed=` `skid=` `spin=` `engine=` `shift=` `drag_cue=` `landing=` `impact=` `nitrous=` `rumble=` |
| Drag Shift Point | 85%..97% of top rpm | 91% | `drag_shift=` |
| L2 Resistance, R2 Resistance, R2 Buzz, R2 Shift Kick | 0..8, 0 is off | 4, 1, 0, 4 | `nfsu1_triggers.txt`, `l2=` `r2=` `buzz=` `kick=` |

The files are in `/data/reUndr`; a missing file or key means the default, unknown keys and values out of range are
skipped. An env switch below wins over the file, and a row is hidden while the env decides it (`NFSU1_HAPTICS`,
`NFSU1_HAPTICS_DRAG_SHIFT`, `NFSU1_TRIGGERS_TUNE`, `NFSU1_TRIGGERS=0`). The haptics rows show only while haptics can
play. `nfsu1_haptics.txt` is written to a `.tmp` and renamed over the old one, so a crash mid-save keeps the old file.

**Everything off:** Haptics Classic gives the title's rumble on the motors, Vibration Off silences the pad, Adaptive
Triggers Off frees the triggers.

**Pad 1 feels the car** while `car_state_ps5.c` finds player 1's car racing; the title's rumble is then not played on
it. Every level below is at 100% and is multiplied by Vibration, Haptics Strength, the effect's row and
`NFSU1_HAPTICS_GAIN`. The sum, without impacts and the normal gear clunk, goes through a soft knee (linear to 0.5,
bending towards 0.85); everything ends at a hard limit of 0.95, so turning impacts or the clunk far up makes them
longer rather than stronger.

- **Road:** a 45-60 Hz grain, finer and faster with speed, on the side whose wheels are on the ground. Smooth surfaces
  are low and nearly flat (0.05), rough ones grow to 0.18. No surface id is known to be rough yet, so Road (rough)
  changes nothing for now. Surface 25 is a 45 ms bump.
- **Speed:** a faint 200 Hz grain from 120 km/h, up to 0.08.
- **Skid:** an 80-140 Hz grain up to 0.45 from wheel slip and drift angle, on the side that slides.
- **Wheel Spin:** a buzz at 3x the wheel's turn rate, up to 0.35, also from the title's Burnout effect.
- **Engine:** a pulse per firing (20-120 Hz), 0.06 x throttle, 1.5x near the top rpm.
- **Gear Shift:** a 70 ms clunk, 130 to 80 Hz, 0.7; engine, road and speed drop to 25% for 50 ms with it (the
  clutch). Also the title's Gear Grind.
- **Landing:** a double hit over 250 ms, by the time in the air (1 s 0.25, 3 s 1; under 0.2 s nothing).
- **Impact:** a 100 Hz thud at full scale from its first sample, 60 ms at 0.7 m/s lost to 120 ms at 6 m/s and more,
  on the side that was hit; front and rear hits play in both hands. After one, only a 1.5x stronger one starts
  within 250 ms (500 ms after a big one), so a wall scrape does not saturate.
- **Nitrous:** a rising whoosh up to 0.2.
- **In the air** road, speed, skid and spin fade out and the engine stays at 0.6 of its level.

**Drag races:** the engine is a tone over the whole rpm range (40..220 Hz). From the Drag Shift Point up to 0.97 of
the top rpm crisp ticks say "shift now" until the gear changes; above it a rough buzz. The gear tick says how the
shift went: crisp in that window, duller and shorter when early, rough when late.

**The title's own effect calls** (Impact, Shock Bottom, Gear Grind, Burnout, Engine Heat) are used as events. They come
only while the title's own Vibration option is on, and count only with one player. **Two players** means the title
rumbled pad 2 in the last 30 s; pad 1 then has no gear tick.

**No car** (menus, loading, pause): pad 1 plays the title's rumble as two bands, 55 Hz for the large motor and 180 Hz
for the small one, at 0.6 of their weight. Pad 2 always plays it, at full weight. **Port menu open:** silence on pad 1.

**When something is wrong:** normal rumble means haptics are off or the port failed (see the log); nothing at all means
the port plays but the pad does not take it (try `NFSU1_HAPTICS_MODE=3`, then 2, or Classic); harsh grinding means the
wrong sample format (`NFSU1_HAPTICS_FMT=s16`). The setup and every failure are logged; the event lines
(`[PS5 haptics] event impact 7.3 m/s amp 0.95 side L -0.83 (src car)`, `event shift drag y gear 3->4 rpm 7950/8500
(0.94 in window) amp 0.85`, `surface 16 first seen (...)`) come only with `NFSU1_CAR_TRACE=1`, at most 10 a second.

| Switch | Default | Values | What it does | Cost | When to change |
|---|---|---|---|---|---|
| `NFSU1_HAPTICS` | unset (the menu row, Haptic) | 0, 1 | 1: haptics with rumble fallback; 0: rumble only. Wins over the menu row and hides it. | One thread, up to ~2.5k `sinf` per 5.3 ms. | 0 if the pad stays silent and the menu is out of reach. |
| `NFSU1_HAPTICS_FMT` | float | float, s16 | Port sample format (`data_format` 0x200 / 0x201). | - | `s16` if the pad grinds. |
| `NFSU1_HAPTICS_PORT` | 6 | 0-7 | AudioOut2 port type. | - | Testing only. |
| `NFSU1_HAPTICS_MODE` | 1 | 1, 2, 3 | `scePadSetVibrationMode` while the port plays; 2 comes back on fallback. | - | 3 if nothing is felt with 1. |
| `NFSU1_HAPTICS_SHIFT` | unset: the clunk, the drag tick in drag races | 0, 1, 2 | Gear tick: 0 none, 1 always the clunk, 2 always the drag tick. | - | 2 to feel the drag tick anywhere. |
| `NFSU1_HAPTICS_LAYERS` | all | road, speed, skid, spin, engine, landing, impact, nitrous, shift, rumble, title, drag | Comma list. Plain names: only those play (`skid,landing`). `-name`: all but those (`-engine,-speed`). `title` is the title's effect calls, `drag` the shift-now ticks and the buzz above them. An effect whose layer is off shows 0% in the menu; moving its row turns the layer on. | Off layers cost nothing. | To feel one layer alone. |
| `NFSU1_HAPTICS_GAIN` | 1 | 0-4 | One more multiplier on everything. | - | Beyond 400% in the menu. |
| `NFSU1_HAPTICS_DRAG_SHIFT` | unset (the menu row to 0.97: `0.91,0.97`) | lo,hi (0 < lo < hi <= 1.2) | The drag shift window in rpm / top rpm; its low end is also where R2 buzzes in drag. | - | When the logged grades do not match the game's own perfect shifts. |
| `NFSU1_HAPTICS_SWAP_LR` | 0 | 0, 1 | 1: swap left and right (road, skid, spin, bumps, impacts). The wheels' left/right order is unconfirmed. | - | If a left-hand slide is felt in the right hand. |
| `NFSU1_HAPTICS_IMPACT_FLIP` | 0 | 0, 1 | 1: swap the impact's side alone; its sign is unconfirmed too. | - | If only impacts are felt on the wrong side. |
| `NFSU1_HAPTICS_PROBE` | unset | 1, spk | 1: at the start 3 s of 150 Hz: both actuators, left, right; also turns haptics on unless `NFSU1_HAPTICS=0`. spk: a beep from the pad speaker instead, and the pad keeps rumble. | - | To check a pad. |

## Adaptive triggers (PS5)

Pad 1 in a race: L2 and R2 get light resistance, and every gear change but to or from gear 0 kicks R2 (70 ms of 20 Hz
vibration at amplitude 4 + row/2). With **R2 Buzz** above 0 (it is 0 by default) R2 also buzzes after the engine has
held its top rpm with the throttle down for 220 ms; in a drag race at once from the Drag Shift Point until the gear
changes. Both triggers are off when paused, in the port menu, outside a race, in the race states where the title mutes
its own car rumble, and with the Adaptive Triggers row Off. The game's own Vibration does not change them.

| Switch | Default | Values | What it does | Cost | When to change |
|---|---|---|---|---|---|
| `NFSU1_TRIGGERS` | 1 | 0 (any value starting with 0), 1 | 0: `scePadSetTriggerEffect` is never called and the trigger rows are hidden, whatever the options file says. A failing call is logged once, and again when its code changes. | none | 0 if a trigger effect ever stays on after the game. |
| `NFSU1_TRIGGERS_TUNE` | unset (the menu rows: `4,1,0,40,4`) | `l2,r2,buzz[,hz[,kick]]` | L2, R2, buzz and kick 0-8, the buzz frequency 1-255 Hz, all clamped. Missing fields keep the row's value. Wins over `nfsu1_triggers.txt` and hides the four rows. | none | To set the buzz frequency. |

## Light trails and glare (NFSU1 only)

The game draws light halos into a trail buffer that is decayed every frame, tuned for 30 fps. These
switches only act on that buffer, recognised by its decay pass; other titles are not affected unless
they draw that exact pass.

| Switch | Default | Values | What it does | Cost | When to change |
|---|---|---|---|---|---|
| `RECOMP_FLARE_FIX` | 0 (off) | 0, 1, 2, 3 | 1: the trail is updated every frame and its decay follows the real frame time, so trails last as long at 60 fps as on the Xbox at 30 fps, and the halo sits on the lamp. 3: the first version (trail updated at 30 Hz, for A/B; flickers with a short trail). 2: every second frame (slow hosts). | One register-copy per frame on the CPU; no extra GPU pass. | Turn on to stop oncoming headlights from smearing into large bright blobs at 60 fps. |
| `RECOMP_FLARE_TRAIL` | 0.10 | 0.05-4.0 | With `RECOMP_FLARE_FIX` on: trail length relative to the Xbox's (1 = the Xbox's length). | none | Raise towards 1 for the original long trails. |
| `RECOMP_FLARE_TRAIL_OPACITY` | 0.7 | 0-1 | With `RECOMP_FLARE_FIX` on: extra dimming of every older copy (1 = none). | none | Raise for more visible trails. |
| `RECOMP_FLARE_GLARE` | 0 (off) | 0, 1, 2 | 1: a soft warm glare (four short streaks and a small halo) around the brightest lights, from the trail buffer only, added onto the finished frame. 2: even frames only (A/B). | One full-screen pass at flip; not measured on its own (everything in GRAPHICS.md together: 3.2-5.2 ms GPU per frame at 4K). | Turn on if oncoming lights should dazzle a little. Independent of `RECOMP_FLARE_FIX`. |
| `RECOMP_FLARE_GLARE_THRESHOLD` | 0.2 | 0-1000 (below 0 or from 1000: default) | Trail brightness where glare starts (smoothstep from here to 1). | none | Lower (the test console used 0.08) for more lights to glare. |
| `RECOMP_FLARE_GLARE_STRENGTH` | 0.5 | same | Streak brightness; 0 = no streaks. | none | Taste. |
| `RECOMP_FLARE_GLARE_LENGTH` | 20 | same | Streak length in the game's own 640x480 pixels (the look does not change with the render scale). | none | Taste. |
| `RECOMP_FLARE_GLARE_HALO` | 0.3 | same | Halo brightness. | none | Taste. |
| `RECOMP_FLARE_GLARE_RADIUS` | 5 | same | Halo radius in the game's pixels. | none | Taste. |

## Image quality

| Switch | Default | Values | What it does | Cost | When to change |
|---|---|---|---|---|---|
| `RECOMP_VK_CUBE_UP` | 1 (off) | 1-4 (clamped) | The six faces of the car reflection cube map are rendered at m times the render scale instead of 1x: sharper reflections on the car bodies. The next frame after a cube is first seen rebuilds its faces. Boot line `[VK] reflection cube faces at ...`. | 1.5: ~+1 ms GPU at 4K (estimate); 2: ~+2.4 ms (estimate). Memory at 2: faces 42 MB + cube 75 MB. | 1.5 is what the test console used. |
| `RECOMP_VK_SSAA` | 1 (off) | 1-2 (clamped) | Every surface is rendered at k times the render scale and the present pass filters it down (4 bilinear taps; below 2:1 with FXAA on, FXAA per tap). | Estimated from pixel count at 4K: 1.5 -> ~7.4 ms GPU (peak ~10.4), 2 -> ~13 ms (peak ~18, over budget). Memory at 4K and 1.5: ~170 MB for the main colour + depth. | **Never run on a PS5**, only on a Linux host. Try 1.33-1.5 at 4K if the GPU has room; not needed for the look described in GRAPHICS.md. |
| `RECOMP_VK_LOD_BIAS` | -0.25 (existing) | any float | Mip bias of mipmapped textures; lower is sharper. | none | The test console used 0, which shimmered less on fine textures. |

## HD texture packs

| Switch | Default | Values | What it does | Cost | When to change |
|---|---|---|---|---|---|
| `NFSU1_HD_DIR` | `hd` beside the game folder (existing), e.g. `/data/reUndr/hd`; else `/app0/hd` | a folder | Where `manifest.bin` and the replacement files are read from. Only one pack is loaded. | - | Only if the pack is somewhere else. |
| `NFSU1_HD_PRELOAD` | 0 (off) | 0, 1 | Reads every NHD2 (`.dxtc`) file of the pack into RAM on a background thread at start, so a texture first seen in a race costs a memory copy instead of a disk read inside the frame. Log: `[HD] Preloaded N files, M MB`. | RAM equal to the pack's `.dxtc` files (533 MB for the full pack described in HD_PACK_WORKFLOW.md). | Turn on with any large pack. |
| `NFSU1_HD_P8` | 0 (off) | 0, 1 | Also looks up palettised P8 (0x0B) textures in the pack, keyed by the index bytes plus the palette in use; a changed palette (paint, blinking) never matches, so the game's own texture is used. | One hash of the indices and palette when a P8 texture's cache entry changes (cost on the console not measured). | Turn on when the pack has P8 entries (road surface, foliage, many props). |
| `NFSU1_HD_DUMP` | unset (existing) | a folder | Writes each texture of 128x128 or more that has no replacement once, to see what a screen is made of. With `NFSU1_HD_P8=1` P8 textures are dumped too. | Disk writes while on. | Only for making packs. |
| `NFSU1_HD` | 1 (existing) | 0, 1 | 0 turns all HD replacements off. | - | A/B against the original textures. |

## Configuration used on the test console

```
RECOMP_FLARE_FIX=1
RECOMP_FLARE_GLARE=1
RECOMP_FLARE_GLARE_THRESHOLD=0.08
RECOMP_VK_CUBE_UP=1.5
RECOMP_VK_LOD_BIAS=0
NFSU1_HD_DIR=/data/reUndr/hd
NFSU1_HD_PRELOAD=1
NFSU1_HD_P8=1
```

`RECOMP_FAST_TIME` is on by default with this PR; `RECOMP_VK_SSAA` was left off. Render scale 4.5
(4K) from the port menu.
