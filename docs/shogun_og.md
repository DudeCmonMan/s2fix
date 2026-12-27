# s2fix for Shogun 2, the original game

## Requirements

- Windows 10 or 11, 64-bit.
- The Steam version with the May 2023 update: `empire.retail.dll` with PE timestamp `0x645e92bb` (SHA-256 starting `022fae2e2da92b59`). If `empire.retail.dll` is a different build, or another mod's copy of it, a warning asks whether to launch. Either way, each fix checks the engine code it depends on and stays off if it was changed; the log lists which.
- DirectX 11 mode. The fixes are for DirectX 11 only: in DirectX 9 mode they don't load, and the game runs unchanged. If the game falls back to DirectX 9 on its own, a message says so and the fixes stay off.
- Tested with an NVIDIA driver.
- AMD FSR 3.1 needs a graphics card with Direct3D feature level 11.1 (NVIDIA GeForce GTX 900 series, AMD Radeon HD 7700 series, Intel 4th-generation Core graphics, or newer). Without one, the FSR entries don't appear and everything else works as before.

## Files

```
d3d11.dll        loads s2prof.dll and passes everything else to Windows' own d3d11.dll
s2prof.dll       loads the fixes and provides the hotkeys and the log
s2prof.ini       settings
fixes\           the fixes' DLLs (some fixes have several)
fixes\fsr\       AMD FSR 3.1 (s2fsr.dll) for the fsr fix, with AMD's FidelityFX licence
```

The game loads `d3d11.dll` only in DirectX 11 mode, as it creates its device. It loads `s2prof.dll`, which holds the game's device creation until the fixes are installed. If s2fix is loaded later (injected while the game runs), a message says that some fixes are off for that session.

## Borderless fullscreen

The game itself only has a framed window or exclusive fullscreen, and exclusive fullscreen can't use the flip-model swap chain s2fix gives the game. So s2fix runs it borderless, covering the whole monitor, whether the game's options say fullscreen or windowed. The game renders at the resolution set in its options and is scaled to fill the screen, and a resolution change applies at once. A resolution with another aspect ratio than the monitor's is stretched. The game's own fullscreen setting is left as it is, so its options may still show fullscreen.

To turn it off, set `borderless=0` under `[window]` in `s2prof.ini` and restart the game.

The cursor stays on the game's monitor while the game has focus, so edge scrolling works with several monitors. Alt+Tab releases it. To let it move freely, set `keep_mouse_on_monitor=0`.

## Land battles on a second thread

The game works out a frame and then draws it, one after the other. In land battles, s2fix draws each frame on a second thread while the game already works on the next one. That gives higher frame rates when the CPU is the limit, and it adds one more frame of input lag.

Sea battles, exclusive fullscreen (`borderless=0` with the game set to fullscreen), the campaign map and the menus are drawn as before. So is a battle with more trees, markers or particle effects than the fix has room for. The log says when a battle can't use the second thread, and why.

If you prefer the lower input lag, set `battle_render_thread=0` under `[pipeline]` in `s2prof.ini` and restart the game. That can also be the better choice with a frame rate cap your PC holds easily: the second thread then adds its frame of lag and no frames.

## AMD FSR 3.1

s2fix adds AMD FSR 3.1 to the game's own anti-aliasing options, after the game's entries:

| Entry | Renders at | Use |
|---|---|---|
| FSR 3.1 (AA) | the full resolution | anti-aliasing |
| FSR 3.1 (Quality) | 67% of the resolution, each side | upscaling: more frames, close to the full picture |
| FSR 3.1 (Balanced) | 59% | upscaling |
| FSR 3.1 (Performance) | 50% | upscaling |
| FSR 3.1 (Ultra Performance) | 33% | upscaling: the most frames, the softest picture |

Pick one like any anti-aliasing setting and apply. The game keeps your choice for the next start. Switching back to the game's own anti-aliasing works the same way, at any time.

FSR builds each frame from several earlier ones, so it needs to know how everything on screen moved. s2fix gives it the camera's motion and each moving object's own: soldiers (near and far, the far ones drawn as flat imposters too), characters, traders, trains, bombardment shells and moving buildings on the campaign map, guns, ships with their sails, wrecks and torpedoes, severed limbs, banners, flags, the markers that show where a unit will stand while you place it, vegetation in the wind, and projectiles. Smoke, fire, other particles, projectile trails, rain and snow are marked as see-through effects, so FSR doesn't smear them. Like FSR in other games, fast motion can leave a little softness or ghosting.

If FSR can't start (for example after a driver problem), a message says so and the game's own anti-aliasing is used for the rest of that session.

FSR follows up to 5000 soldiers in a battle, dead ones that still lie there included. Any past that may ghost. For bigger battles, raise `fsr_soldier_limit` under `[fsr]`, up to 20000; a higher number takes more of the game's memory.

To remove the FSR entries, set `enable_fsr=0` under `[fsr]` in `s2prof.ini` and restart the game; that's only needed if FSR causes a problem.

Without s2fix, or with the entries removed, a saved FSR choice falls back to the game's highest MSAA level; there is nothing to change.

FSR's sharpening is `fsr_sharpness` under `[fsr]`, from 0 (off) to 1; the default is 0.5.

## Custom Unit Detail

Unit Detail, in the main menu's graphics options, has a new choice after Ultra: Custom. It is Ultra with your own distances. By default, soldiers stay 3D twice as far as at Ultra, which can lower the frame rate. Set the distances under `[unit_detail]` in `s2prof.ini`. When the camera's view is narrow, the game makes the sprite and face distances longer, also at Ultra.

Custom only shows up if the game offers Ultra. The game keeps your choice for the next start. Without s2fix, a saved Custom goes back to the game's default.

## Settings (`s2prof.ini`)

The game reads these when it starts: restart it after a change.

Ctrl+Shift+F10 (and the A/B capture, Ctrl+Shift+F9) switches the fixes off and on while the game runs, except `fsr`, `borderless`, `vram`, `fpslimit`, `unitdetail`, `corpses` and `soundfilter`, which stay as they are. The multithreaded device and the flip model stay too; only the flip model's `max_queued_frames` follows the hotkey. Fixes that work while the game starts or loads show no difference until the next load.

| Key | Default | Meaning |
|---|---|---|
| `[device] multithreaded_rendering` | 1 | creates the D3D11 device without the single-thread flag; the worker threads of `overhaul` and the second thread of `pipeline` need it |
| `[cpu] cpu_core_group` | auto | which CPUs the game's threads use: `auto` gives the main thread the best core of the CPU's largest cache group (the 3D V-Cache CCD of an X3D chip, the P-cores of an Intel chip) and keeps the other threads on that group when it leaves them 10 CPUs, else on every CPU; a number picks a cache group (0 holds CPU 0); `off` leaves the other threads to Windows, and the main thread still gets its core |
| `[workerthreads] soldier_worker_threads` | auto | threads that help draw groups of soldiers, 1 to 6; see "Worker threads" below |
| `[workerthreads] unit_list_worker_threads` | auto | threads that help list the units to draw, 1 to 4 |
| `[workerthreads] sort_key_worker_threads` | auto | threads that help prepare the units for sorting, 1 to 3 |
| `[workerthreads] sorting_worker_threads` | auto | threads that help sort the units, 1 to 3 |
| `[workerthreads] draw_call_worker_threads` | auto | threads that help send the frame to the graphics card, 1 to 3 |
| `[workerthreads] battle_loading_worker_threads` | auto | threads that help load battles, 1 to 7 |
| `[flipmodel] use_flip_model` | 1 | creates the swap chain with the flip model instead of the 2011 blt model; 0 keeps the game's |
| `[flipmodel] flip_model_buffers` | 3 | flip-model back buffers, 2 to 4 |
| `[flipmodel] allow_screen_tearing` | 1 | allows tearing (an uncapped frame rate, variable refresh in a window) when Windows supports it |
| `[flipmodel] max_queued_frames` | 2 | at most this many frames queued, 1 to 16, waiting for room after each Present instead of blocking inside it; 0 keeps Windows' 3 |
| `[pipeline] battle_render_thread` | 1 | draws land battles on a second thread while the game works on the next frame: higher frame rates, one more frame of input lag; 0 draws them as the game does |
| `[fps] battle_fps_limit` | 0 | caps the frame rate in battles and the menus, the main menu included, at this many frames a second, a whole number; 0 is no cap. The debug report runs uncapped |
| `[fps] campaign_fps_limit` | 0 | the same on the campaign map |
| `[window] borderless` | 1 | runs the game in a borderless window that covers its monitor whatever its fullscreen setting, at the resolution set in the game's options, scaled to fit; 0 gives the game its own fullscreen and framed window back |
| `[window] keep_mouse_on_monitor` | 1 | with borderless: keeps the cursor on the game's monitor while the game has focus, so edge scrolling works with several monitors |
| `[fsr] enable_fsr` | 1 | adds AMD FSR 3.1 to the game's anti-aliasing options (needs Direct3D feature level 11.1); 0 leaves them out, only if FSR causes a problem |
| `[fsr] fsr_sharpness` | 0.5 | FSR's sharpening, from 0 (off) to 1 |
| `[fsr] fsr_soldier_limit` | 5000 | how many soldiers FSR follows in a battle, up to 20000, dead ones included; any past this may ghost. A higher number takes more of the game's memory |
| `[vram] max_game_vram` | 1 | gives the game the graphics card's video memory, up to the 4095 MB it can count, instead of the 2.9 GB a 32-bit game is told; 0 keeps the game's figure |
| `[unit_detail] custom_shared_pose_distance` | 50 | for Custom: soldiers move on their own up to this many metres, then share animations (Ultra: 50) |
| `[unit_detail] custom_variant_model_distance` | 100 | for Custom: soldiers have their own look (variant) up to this many metres (Ultra: 100) |
| `[unit_detail] custom_sprite_distance` | 200 | for Custom: soldiers are flat sprites past this many metres; some turn sooner (Ultra: 100) |
| `[unit_detail] custom_large_sprite_distance` | 300 | for Custom: the same for large models (Ultra: 150) |
| `[unit_detail] custom_facial_animation_distance` | 10 | for Custom: faces move up to this many metres (Ultra: 10) |
| `[unit_detail] corpse_despawn_time` | auto | how many seconds dead soldiers stay, at any Unit Detail; 0 is all battle, `auto` is the game's own time (30 at Low, 60 at Medium, all battle at High, Ultra and Custom) |
| `[settlements] settlement_build_checks_per_second` | 30 | how many times a second each of your settlements on the campaign map checks whether it can build something; a whole number, 1 or more (anything else keeps 30). Lower gives more frames on a large empire, and the answer can be up to that fraction of a second old. 0 turns this off and checks every frame, as the game does |
| `[settlements] settlement_rebellion_checks_per_second` | 30 | how many times a second the label of each of your settlements on the campaign map checks whether a rebellion is imminent while the camera moves; a whole number, 1 or more (anything else keeps 30), and the answer can be up to that fraction of a second old. 0 checks every time, as the game does. Other factions' labels skip the check either way, since the game discards its answer for them |
| `[s2prof] show_log_window` | 0 | 1 opens a window that shows the log live |
| `[s2prof] skip_game_version_warning` | 0 | 1 skips the warning shown when `empire.retail.dll` is a different build or another mod's copy of it; each fix still checks the engine code it depends on |

### Worker threads

s2fix shares its work between several threads. **Keep every `[workerthreads]` setting on `auto` unless you have a good reason to change one.** `auto` picks the number for your CPU: the most each setting allows on a CPU with 8 or more threads, and fewer below that, down to about half on 4. A wrong number can lower the frame rate.

Each setting takes `auto` or a whole number. 1 is the least; a number past the most counts as the most, and anything else counts as `auto`. The log lists each number you set.

## The fixes

Fixes that depend on each other count as one fix, under one name, in the log's summary and the debug report. Such a fix lists its DLLs below; any other fix is one DLL of the same name in `fixes\`.

| Fix | What it does |
|---|---|
| `pipeline` | in land battles, draws each frame on a second thread while the game works on the next one (see "Land battles on a second thread" above) |
| `unitdraw` | draws armies faster: the game went through every soldier on one thread several times a frame, and that work is now split over helper threads or made cheaper. DLLs: `batchsplit` prepares each batch of soldiers on helper threads, both the loop before the batch and the batch itself, and keeps the game's order; `keysplit` works out the lists' sort keys on helper threads while the drawing thread fills the instance textures, and sorts up to two of the lists there too; `itemsort` replaces the three render-item sorts with stable ones that split a long list over helper threads and leave an already sorted list alone, and orders bloodied soldiers so that they share draws; `walksplit` filters the soldiers, picks their level of detail and prepares their draws on helper threads; `itemcopy` copies 312-byte render items whole; `listkeep` keeps the render lists' per-thread buffers between frames instead of regrowing them every frame; `listflag` stops the parallel list append from rewriting a shared flag on every call. The log lists the second part of two DLLs under its own name: `soldierloop` in `batchsplit`, `rigidsplit` in `walksplit` |
| `overhaul` | spreads the draw submission of the shadow cascades, the water reflection and the G-buffer view over worker threads (D3D11 deferred contexts, replayed in order). DLLs: `overhaul` does that, and its workers write their data into one shared buffer, so the graphics driver holds fewer old copies (too many of them slowed big battles to a crawl); `contention` stops idle helper threads from crowding out its workers when the game's threads share one CCD: the workers run above normal priority, and the helpers spin only briefly before sleeping (fewer stutters in heavy scenes such as sieges) |
| `instancecopy` | copies per-draw instance records with 16-byte moves instead of a memcpy call each |
| `extrasrecord` | records per-object extras in bulk instead of one call per index |
| `imposterreuse` | reuses imposter uploads already in the geometry buffer this frame |
| `portraitprep` | for the general's portrait, prepares only the portrait's own items and texture rows, not the whole battle again |
| `buildingblock` | skips work the building draw throws away every frame: a loop over each building piece's neighbours, and the value that decided it (most noticeable in sieges and towns). One DLL, `buildingblock`; the log calls the second part `buildingratio` |
| `entrysort` | replaces a per-entry sort whose comparator recomputed distances on every comparison |
| `texturecache` | caches the HUD's per-quad texture-name lookups |
| `uiprefetch` | prefetches the UI tree's next nodes during its update |
| `powcache` | caches gamma-to-linear colour conversions (`powf(x, 2.2)`) |
| `luagc` | steps the shared Lua heap's collector once per frame instead of once per Lua state |
| `focuscache` | asks Windows for the foreground window once per frame instead of on every key query |
| `scenelock` | spins longer on the unit emission lock instead of sleeping in the kernel |
| `flipmodel` | replaces the game's 2011 swap chain, which copies every frame through the desktop compositor and stalls now and then, with a flip-model one: no stalls, tearing allowed (an uncapped frame rate, variable refresh in a window), and at most two frames queued for lower input lag |
| `vram` | By default, Windows tells Shogun 2 to use a maximum of 3GB (which Shogun 2 uses 95% of), this patch pushes it to as much as your GPU can give (up to 4GB, engine limitation). |
| `borderless` | borderless fullscreen (`[window] borderless`, on by default): the game in a borderless window over its monitor whatever its fullscreen setting, at the resolution set in its options, scaled to the monitor, with the mouse scaled to match (the game itself has only a framed window or exclusive fullscreen, which can't use the flip model) |
| `cpuplace` | gives the main thread the best CPU core, keeps the game's other threads off it, and keeps them on the main thread's CCD or P-cores, as `[cpu] cpu_core_group` sets. One DLL, `cpuplace`; the log calls the main thread's part `maincore` |
| `timerperiod` | holds Windows' 1 ms timer period, which the game otherwise switches on and off around every timestamp |
| `fpslimit` | a frame rate cap, off by default (`[fps] battle_fps_limit` for battles and the menus, `campaign_fps_limit` for the campaign map): after each frame the game waits for the end of that frame's time slot, and a frame more than one slot late doesn't make the next ones hurry; loading screens aren't held |
| `unitdetail` | adds Custom to the game's Unit Detail (see "Custom Unit Detail" above) |
| `corpses` | part of `unitdetail.dll`: sets how long dead soldiers stay (`corpse_despawn_time`); off by default |
| `fsr` | AMD FSR 3.1 as anti-aliasing or upscaling, picked in the game's anti-aliasing options (see "AMD FSR 3.1" above); uses AMD's FidelityFX SDK, MIT licence. DLLs: `fsr`, and AMD's library `s2fsr.dll` in `fixes\fsr\` |

On the campaign map:

| Fix | What it does |
|---|---|
| `camprelations` | remembers where each faction's record is: every character on the map searched the whole faction list for it several times a frame |
| `campappearance` | remembers which appearance entry each character's model uses instead of searching the character's appearance set again every frame |
| `settlements` | makes your settlements on the campaign map, with their markers and labels, cheaper to draw. DLLs: `campeffects` keeps each region's list of effects between frames, instead of rebuilding it for every building slot, marker and label, and reuses it only while everything it is made from is unchanged, byte for byte; `campthrottle` lets each building slot ask whether it can build something at most `settlement_build_checks_per_second` times a second (30 by default) instead of every frame; `camplabels` does the same while the camera moves for the labels, which ask whether a rebellion is imminent (`settlement_rebellion_checks_per_second`), and skips the question for other factions' labels, since the game discards their answer; `camphonour` reads one value of the daimyo's honour from the faction's lists of effects instead of copying them all (the result is the same). The answers of `campthrottle` and `camplabels` can be up to that fraction of a second old |
| `cailookup` | in the end turn, remembers where the AI finds each faction's value for another faction: rating how two factions stand, it averages over every other faction and searched two faction tables for each, so the end turn's cost grew with the cube of the faction count (the result is the same) |
| `textequal` | in the end turn, compares the AI's names with fixed text in place, instead of copying the text through the engine's locked memory pool for every comparison (the answer is the same) |

When loading:

| Fix | What it does |
|---|---|
| `texdirect` | creates the game's compressed textures straight from their files instead of having D3DX decompress and recompress every block, which took most of a load; the textures show the artwork's own blocks |
| `packcache` | keeps the game's pack files and loose data files in Windows' file cache between starts: the game opened them in a way that bypasses the cache, so every start read all its data from disk again |
| `packindex` | gives each pack's list of files its full size from the start: the game started every list small and enlarged it only once it was completely full, so the big packs took longer and longer to list (the files found are the same) |
| `randseed` | starts the game's 2009 network encryption library without its slowest step: to gather randomness it read through every block of memory the game had allocated, twice during start-up, which took seconds and longer with mods; it keeps every other source, Windows' own random generator included |
| `soundprobe` | lets the sound system test which speaker layouts work on a helper thread while the game goes on loading, instead of the game waiting for twelve audio device tests at start-up; the game still opens the audio device itself, as before |
| `lookupcache` | remembers, for the rest of the session, each loose file in `data\` or a mod's folder that Windows said is not there, so the game's repeated checks for it, in loads and end turns, are answered from memory; loose files that exist (mods) are always found |
| `pathsplit` | builds a battle's pathfinding map on several threads: its searches over the map's triangles are split across helper threads, and the game's second and third tries run alongside the first (the result is the same) |

Crashes in the game's own code:

| Fix | What it does |
|---|---|
| `soundfilter` | stops the crash at `mss32.dll+0x16eb9`, in the game's sound library: asked to filter a block with no samples while a sound's filter is changing, the library runs off the end of its buffer. That empty block is now skipped; it has nothing to filter, so the sound is the same |
