# Engine Fixes and Tweaks

A [BLSE](https://github.com/bbnng/bloodlines-script-extender) plugin for *Vampire: The Masquerade – Bloodlines* that fixes bugs in the game's engine and game code, makes startup and loading faster, and adds a few optional tweaks for NPC movement and eyes. It changes no game data (models, maps, scripts or text), so it works alongside content mods.

## What it covers

**Fixes**

| Setting | Fix |
|---|---|
| `restart_crash` | The game no longer crashes when the engine restarts (console `_restart`, some video settings) after you have played |
| `orphan_particles` | Discipline effects that outlive their owner are removed, including Presence's halo staying on a vampire after it dies |
| `eye_target_interpolation` | NPC eyes no longer jump the wrong way for a frame whenever they look somewhere new |
| `idle_sequence_consistency` | Idle fidgets play to the end instead of being swapped mid-animation |
| `same_tick_walk_phase` | An NPC that stops and restarts in the same tick keeps its walk cycle |
| `npc_idle_pool` | NPCs no longer pick the player character's idle animations |
| `npc_move_yaw_blend` | Turns off a debug setting the game ships with, which snaps NPC legs to a new walking direction |
| `npc_pose_interpolation` | NPC leg movement is blended every frame instead of updating 10 times a second |
| `npc_anim_time_fix` | NPC animations no longer freeze or run ahead between the game's 10 updates a second |
| `npc_posture_blend` | Smoothly blends NPC posture transitions (standing, seated, low, lying) |
| `attached_parts` | Signs and other parts fixed to a turning door move exactly with it, such as the "Blood Bank" sign on the Santa Monica clinic |
| `water_clip_plane` | Fixes fixed-function water clip planes so water refraction passes do not corrupt non-bumped surfaces |
| `dsp_spatial_fix` | Fixes hollow/echoey Environmental Effects (`dsp_on 1`) audio by bypassing the buggy master-bus wall-delay (`dsp_spatial` preset 40) and guarding `MDY_Alloc`'s `+INF` rate overflow |
| `feeding_victim_animation` | Stops feeding victims (especially patrolling/walking NPCs) from snapping upright into standing idle mid-feed, and keeps mismatched attacker/victim animations in sync |
| `feeding_wall_culling` | Keeps nearby walls and props visible during feeding; only hides ceilings and walls/props that actually block the feeding camera |
| `feeding_visibility_fix` | Prevents the player and feeding victim from turning invisible when the feeding camera orbits into a wall or across an area portal |

**Performance** (`[Performance]`)

| Setting | What it optimizes |
|---|---|
| `fast_math`, `fast_memcpy`, `fast_stricmp` | SSE2 replacements for hot x87 math, memory copy and case-insensitive string compares |
| `fast_timer` | SSE2 `Plat_FloatTime` timer in `tier0.dll` |
| `fast_angle_math` | SSE2 vectorized `AngleMatrix` and `AngleVectors` |
| `fast_monitor_cast` | Vtable-cached dynamic casts in `CViewRender::DrawHighEndMonitors` |
| `fast_entity_flags` | Removes debug scope-trace overhead from hot entity flag helpers |
| `fast_richtext` | `O(log N)` binary search for console `RichText::GetCursorLine` |
| `fast_cvar_lookup` | `O(1)` hash cache for `CCvar::FindVar` |
| `fast_delta_bits`, `fast_prop_codec`, `fast_vstdlib` | Fast delta-bit, network property codec and `vstdlib.dll` string paths |
| `fast_models` | SSE2 for facial shapes, bone matrices, vector lengths and hanging cables |
| `fast_shader_constants` | SSE2 for comparing, copying and transposing shader constants |
| `fast_view` | SSE2 for the checks of what is in view, and earlier fetching of the level's data |
| `remember_traces` | A ray against the level that was sent before gets the same answer without the search |
| `fast_memory_checks` | The Unofficial Patch's repeated questions to Windows about the game's memory are asked once per clock tick |
| `fast_missing_materials` | A model's missing materials are searched once instead of about ten times (shorter hitch when a character first appears) |
| `pause_unseen_particles` | Rain, fire and similar effects that are out of sight stand still |

**Speed** (`[Startup]` and `[Loading]`)

| Setting | What it speeds up |
|---|---|
| `engine_fixes_intro.vtm` | Startup companion for the UP loader: the game starts loading at once instead of after the logo videos, behind a dark window (windowed mode; settings in `Bin/loader/engine_fixes_intro.ini`) |
| `startup_pack_prefix` | Indexes the game's packs once, so file look-ups at startup don't search every pack from start to end |
| `startup_sound_schemes`, `startup_sound_scheme_cache`, `startup_table_append` | Sound-scheme folders are listed once instead of twice; data tables are built without walking each list to its end |
| `server_sound_tables` | The first save load of a session builds the sound tables with the pack index (about 2 s faster) |
| `sound_precache_index`, `loose_stat_fast`, `model_name_cache` | Every load: faster sound, missing-file and model look-ups |
| `signon_fps_max` | The last part of a load, before you can play, is no longer held back by the game's frame limit |

`startup_trace` and `loading_trace` must stay on for these; they also write a few timing lines to `blse.log`.

**Tweaks** (on by default, each can be switched off)

| Setting | Tweak |
|---|---|
| `npc_steering_damping` | Smoother avoidance: no zig-zag, sidestep flicks or stalls when NPCs walk around each other or obstacles |
| `npc_move_yaw_smoothing` | Limits how fast the legs' walking-direction blend can change |
| `knox_relaxed_eyes` | Relaxes Knox Gorman's wide-open eyelids; how much is adjustable |
| `[EyeGlances]` | Calmer dialogue glances. The game's slow sweeps read as eye rolls; glances are now gentler, rarer and mostly sideways. All of it is adjustable, or glances can be switched off |

Every part checks the game files and the exact code it changes before changing anything. Newer Unofficial Patch releases that edit the game's DLLs in place should keep the fixes, tweaks and speedups working without an update. On an unknown game build, or if another mod already patched the same code, that part stays off and `blse.log` says why. The startup companion needs the game to run in windowed mode.

## Requirements

- *Bloodlines* with the Unofficial Patch (Basic or Plus)
- BLSE 0.6.1 or newer (0.6.3 or newer with Unofficial Patch 12.0 and later)

## Installing

Copy the `Bin` folder from the release archive into the game folder (next to `Vampire.exe`). Settings are in `Bin/loader/blse/mods/engine_fixes/engine_fixes.ini` (fixes, speed and tweaks) and `Bin/loader/engine_fixes_intro.ini` (startup companion). Changes made in GiltUI's mod menu apply while you play, except `[Startup]`, which needs a restart; `[Loading]` applies from the next load. The console command `ef_reload` reads `engine_fixes.ini` again. Settings files from 1.0 still work, but without `[Startup]` and `[Loading]` the speed settings stay off.

## Building

Requires Visual Studio with the C++ x86 tools. Run `build.cmd`; it builds `build/engine_fixes.dll` and `build/engine_fixes_intro.vtm`. `python tools/package_release.py` then writes the release archives (with the licence files) to `dist`.

## License

GPL-3.0-only, with an attribution term and a permission to combine it with the game; see [LICENSE](LICENSE) and [NOTICE](NOTICE). `include/blse_api.h` is the BLSE plugin header (MIT, see `include/BLSE-LICENSE.txt`).
