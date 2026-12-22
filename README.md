# s2fix: performance fixes for Total War: Shogun 2

Runtime fixes that make battles in Total War: Shogun 2 render faster, and its campaign map and end turns run faster, in both the Complete Edition and the original 2011 game. No game file is changed: a proxy DLL next to the game loads the fixes, and they patch the engine in memory only.

This is an unofficial project, not affiliated with or endorsed by SEGA or Creative Assembly.

## Install

1. Download the package for your game:

   | Game | Package | Unzip next to |
   |---|---|---|
   | Shogun 2 — Complete Edition (64-bit) | `s2fix_shogun2_complete-edition_<version>.zip` | `shogun2_complete_edition.exe` |
   | Shogun 2, the original game (32-bit) | `s2fix_shogun2_original_<version>.zip` | `Shogun2.exe` |

2. If you have an older s2fix, delete it first (see "Updating to v1.0.0").
3. Unzip the package into the game folder, next to the file in the last column.
4. Start the game as usual.

Every fix is on by default and there is nothing to set up. You need Windows 10 or 11, 64-bit. The original game must run in DirectX 11 mode: in DirectX 9 the fixes don't load and the game runs unchanged.

If your game's engine isn't the build s2fix was made for, or another mod has replaced it, a warning asks whether to launch. Any fix whose engine code was changed stays off.

To uninstall, delete `d3d11.dll`, `s2prof.dll`, `s2prof.ini`, `s2fix-README.md`, `s2fix-LICENSE.txt`, the `fixes\` folder and the `perf-logs\` folder.

### Updating to v1.0.0

Many settings have new names in v1.0.0, and the old names no longer work. So delete the old s2fix before you unzip the new one. In the game folder, delete:

- `d3d11.dll`, `s2prof.dll`, `s2prof.ini`, `s2fix-README.md` and `s2fix-LICENSE.txt`
- the whole `fixes\` folder

The `perf-logs\` folder can stay. If you had changed any settings, set them again in the new `s2prof.ini`; don't copy the old file back. Don't unzip over the old files and choose "Skip": old and new files mixed can crash the game. If you already did, delete the files above and unzip again.

### Linux with Proton

It should work out of the box.

Proton/Wine loads `s2prof.dll` automatically. It should also ordinarily load the mod's `d3d11.dll` over Proton/Wine's own builtin version.

However, in order to ensure that it does load the correct files, you may want to add `d3d11` to the `WINEDLLOVERRIDES` option in the game's launcher options just for peace of mind:

```sh
WINEDLLOVERRIDES="d3d11=n,b" %command%
```

### Borderless fullscreen (original game)

s2fix runs the original game in a borderless window that covers the monitor, whether the game's options say fullscreen or windowed.

To get the game's own fullscreen or framed window back, set `borderless=0` under `[window]` in `s2prof.ini` and restart the game.

### Land battles on a second thread (original game)

In land battles, s2fix draws each frame on a second thread while the game works on the next one. That gives higher frame rates when your CPU is the limit, and one more frame of input lag. If you prefer the lower input lag, set `battle_render_thread=0` under `[pipeline]` in `s2prof.ini` and restart the game.

### AMD FSR 3.1 (original game)

The original game's anti-aliasing options gain five AMD FSR 3.1 entries: FSR 3.1 (AA) at full resolution, and Quality, Balanced, Performance and Ultra Performance, which render below your resolution for more frames. Pick one like any anti-aliasing setting; the game keeps it for the next start.

FSR needs a graphics card with Direct3D feature level 11.1 (NVIDIA GeForce GTX 900 series, AMD Radeon HD 7700 series, Intel 4th-generation Core graphics, or newer). Its sharpening is `fsr_sharpness` under `[fsr]` in `s2prof.ini` (0 to 1, 0.5 by default).

### Frame rate cap

To cap the frame rate, set `battle_fps_limit` (battles and the menus, the main menu included) and `campaign_fps_limit` (the campaign map) under `[fps]` in `s2prof.ini` to the frames a second you want (for example 60) and restart the game. 0, the default, is no cap.

### Custom Unit Detail

Unit Detail, in the main menu's graphics options, has a new choice: Custom. It is Ultra, but soldiers stay 3D farther away, which can lower the frame rate. Set its distances under `[unit_detail]` in `s2prof.ini`. `corpse_despawn_time`, in the same place, sets how long dead soldiers stay at any Unit Detail. Restart the game after a change.

## Hotkeys

You don't need any hotkeys to play. Most are for comparing the game with the fixes off and on.

| Hotkey | Does |
|---|---|
| Ctrl+Shift+F10 | switches the fixes that speed up the game off and on (on at start); FSR, borderless, the flip model, the graphics memory limit, the frame rate caps, Unit Detail and how long dead soldiers stay don't change |
| Ctrl+Shift+F9 | 20-second A/B capture: the same fixes switch off and on every 2 s; the summary goes to the log |
| Ctrl+Shift+F8 | 20-second capture without switching anything |
| Ctrl+Shift+F6 | debug report (see "Reporting a problem") |
| Ctrl+Shift+F5 | a snapshot, then the game rebuilds its graphics (see "When the picture goes wrong") |

To compare fps, turn on an fps counter (the Steam overlay's, for example), keep the camera still in a busy battle, and press Ctrl+Shift+F10 a few times. The capture summaries average everything in the capture, so they are for bug reports, not benchmarks.

## Reporting a problem

1. In a battle, put the camera somewhere busy and keep it still.
2. Press Ctrl+Shift+F6. You hear a beep and a "Snapshot Running" banner appears. Don't touch the camera until it goes away and you hear a second beep, about 3 minutes later.
3. Attach `perf-logs\report_<date-time>.zip` from the game folder to your issue.

The report holds your system details, the game's settings, the fixes, the program modules loaded into the game, timings with the fixes on and off, and screenshots of the game (never your desktop). Your user name and computer name are replaced, and nothing is sent anywhere: you decide what to share. Each run also writes a log, `perf-logs\<date-time>_s2prof.log`.

## When the picture goes wrong

If textures, shadows or other graphics look broken and stay that way, press Ctrl+Shift+F5. s2fix saves `perf-logs\snapshot_<date-time>.zip`, then the game rebuilds its graphics: the loading screen shows for a moment and the game carries on. If the problem comes back, attach the snapshot to your issue. On the Complete Edition, several resets in a row can make shadows flicker as the camera moves.

## Privacy and safety

The fixes make no network connections and have no remote access. They read `s2prof.ini` and the game's own memory, and write only the `perf-logs` folder.

## More detail

The `docs` folder of [the source repository](https://github.com/DudeCmonMan/s2fix) has the details:

- [docs/shogun_ce.md](docs/shogun_ce.md): the Complete Edition's requirements, settings and every fix.
- [docs/shogun_og.md](docs/shogun_og.md): the same for the original game, with borderless fullscreen in full.
- [docs/building.md](docs/building.md): building s2fix yourself.

## License

GNU General Public License v3.0; see `LICENSE`.

The original game's `fixes\fsr\s2fsr.dll` includes AMD FidelityFX FSR 3.1 (MapleHinata's Direct3D 11 port of AMD's SDK), under the MIT licence in `fixes\fsr\FidelityFX-LICENSE.txt`. It also contains the RSA Data Security, Inc. MD5 Message-Digest Algorithm, from AMD's SDK.
