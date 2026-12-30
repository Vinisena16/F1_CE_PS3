<div align="center">

<img src="launcher/logo.png" alt="F1 Championship Edition Recompiled" width="192">

# F1 Championship Edition for PC

**A native PC port of Formula One Championship Edition (PS3, 2006), made by static recompilation. Windows, Linux and Steam Deck.**

<a href="https://github.com/mauricristiano95-hub/F1_CE_PS3/releases/latest"><img src="https://img.shields.io/github/v/release/mauricristiano95-hub/F1_CE_PS3?style=for-the-badge&label=Download&color=2b2b2b" alt="Download the latest release"></a>
<a href="https://github.com/mauricristiano95-hub/F1_CE_PS3/releases"><img src="https://img.shields.io/github/downloads/mauricristiano95-hub/F1_CE_PS3/total?style=for-the-badge&color=2b2b2b" alt="Downloads"></a>
<a href="https://discord.gg/e5p5KWhMS"><img src="https://img.shields.io/badge/Discord-Join-5865F2?style=for-the-badge&logo=discord&logoColor=white" alt="Discord"></a>

<a href="https://recomplauncher.com/game/f1-ce-ps3"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

</div>

![A McLaren leading a Honda, taken in Photo Mode](docs/images/race-mclaren-honda.jpg)

> [!NOTE]
> **Bug reports and help:** join the [Discord server](https://discord.gg/e5p5KWhMS). Please attach `f1ce_recomp.log`
> and say which track and mode you were playing (on Linux, also the distribution or device).

This is a PC version of Formula One Championship Edition, the 2006 PS3 launch title by SCE Studio Liverpool. It is not
an emulator. The game's PowerPC executable is translated into C++ ahead of time and compiled into a native x86-64
program. A runtime written for this port stands in for the PS3 underneath it: the LV2 kernel, the system libraries,
the Cell SPUs and the RSX GPU (OpenGL and Vulkan renderers). Tracks, cars, textures, sounds and menus are read at run
time from your own copy of the game. This repository contains no game data.

All modes are playable, on all 18 tracks in any weather, the original 30 fps or an optional 60 fps mode,
on gamepads, keyboards and steering wheels with force feedback.

**Highlights**
- **Native on Windows, Linux and Steam Deck**, up to 4K and ultrawide, with an optional 60 fps mode
- **[Photo Mode](#photo-mode)** and **[Environment Mode](#environment-mode)**: free camera, motion blur, filters and your
  own light
- **[Season packs and a Content Manager](#mods-and-the-content-manager)** to change teams, cars, helmets, sounds and tracks
- **[Steering wheels](#driving)** with the game's own force feedback
- **[Racing options](#racing)**: tyre wear, penalties, failures, dynamic weather, AI pace, races with classic cars
- **[Advanced replays and a TV timing tower](#replays-tv-and-extras)**

**Contents:** [What you need](#what-you-need) · [Installing](#installing) · [Playing](#playing) ·
[What the port adds](#what-the-port-adds) · [Mods](#mods-and-the-content-manager) · [Known issues](#known-issues) ·
[Building](#building-from-source) · [How it works](#how-it-works)

## What you need

- Your own copy of **Formula One Championship Edition, European release BCES00005, disc version 01.00**, as a
  `PS3_GAME` folder dumped from your disc. The game decrypts `USRDIR/EBOOT.BIN` itself and checks it is the 01.00
  executable, so you don't need a decrypted `EBOOT.elf`. Other releases and updates are not supported.
- **Windows 10 or 11 (64-bit)**, or **Linux x86-64** with glibc 2.28 or newer, including the **Steam Deck**.
- A CPU with **SSE4.2** (Intel Core 1st generation "Nehalem" / AMD FX "Bulldozer" or newer). Processors with **AVX2**
  (Intel Core 4th generation "Haswell" / AMD Ryzen or newer) run the main build; older ones get `f1ce_compat`, the same
  game built without AVX2, which is slower. The launcher picks the right one. The game is CPU-heavy, the 60 fps mode
  most of all: 4 cores / 8 threads or more are recommended.
- A GPU with **OpenGL 4.4** or **Vulkan 1.3**, with a current driver. Older ones, such as Intel HD 2000/2500/3000/4000
  (Sandy Bridge / Ivy Bridge), cannot run it: the game then shows a message instead of starting.

## Installing

Download the latest release from the [Releases page](https://github.com/mauricristiano95-hub/F1_CE_PS3/releases/latest).

**Windows:** extract `F1CE_launcher_<version>_windows.zip` into a folder, start `f1ce_launcher.exe`, select your
`PS3_GAME` folder (Triangle/Y on a gamepad, F2 on the keyboard, or click the folder line) and press START GAME (Start
on a gamepad, F5 on the keyboard). The first start prepares the shaders, which takes a few minutes; later starts
are quick.

**Linux / Steam Deck:** extract `F1CE_<version>_linux.zip` and start the AppImage (make it executable first if
needed). The first time, it looks for `PS3_GAME` next to the AppImage, in `~/Games/F1CE/` and on SD cards, or asks
for the folder. On a Steam Deck, set it up once in desktop mode, then add the AppImage to Steam as a Non-Steam Game
and play in game mode. It runs at a steady 30 fps there; the 60 fps mode measured about 60 fps in a dry race and 55 in
heavy rain (version 0.8, Silverstone). If the AppImage reports a FUSE problem, use the folder version
in the same zip (`F1CE-x86_64-folder.tar.gz`, start `F1CE/AppRun`). Settings and saves live in
`~/.local/share/f1ce-recomp/`.

**RecompLauncher:** install F1 CE from [RecompLauncher](https://recomplauncher.com/game/f1-ce-ps3), pick your
`PS3_GAME` folder in Easy Setup and press Play. The main video and game settings are on the game's page there. The
settings, saves, log and `MODS` are kept in the `recompdata` folder inside the game's folder, which RecompLauncher
keeps through updates (the launcher and the Content Manager use it too when you open them from that folder).

**Updating:** extract the new release into a new folder and copy `f1ce_launcher.ini`, `ps3_data/` (saves) and
`shader_cache/` from the old one, or extract it over your old folder. On Linux, replace the AppImage. RecompLauncher
updates the game by itself.

### Antivirus warnings

Some antivirus programs may flag the executables. These are false positives. The files are not code-signed, and a
launcher that starts another program is the kind of thing heuristic scanners watch for. All of the source is in this
repository, so you can read it or build it yourself.

## Playing

Any gamepad SDL recognises works as the PS3 controller. On the keyboard the default keys are: arrows = d-pad,
**Z** = ✕, **X** = ◯, **A** = □, **S** = △, **Q/W** = L1/R1, **1/2** = L2/R2, **Enter** = Start,
**Backspace** = Select, **I/J/K/L** = right stick. Both can be remapped in the launcher.
The button icons in the game and in the launcher follow the controller you are using; **Buttons Style** on the
launcher's General page sets them by hand.
**P** opens Photo Mode, in the pause menu and in replays.

| Key | |
|---|---|
| **F11** or **Alt+Enter** | full screen |
| **F2** | cockpit field of view (Shift: narrower, Ctrl: reset) |
| **F3** / **F4** / **F8** | FPS counter / fastest-lap overlay / timing tower |
| **F5** / **F6** / **F7** | next tyres / traction control / ABS, with the on-track MFD on |
| **F9** | sun exposure (Shift: the other way, Ctrl: reset) |
| **F10** | display gamma (Shift: down, Ctrl: reset) |

`f1ce_quick_launch` starts the game with the launcher's settings without opening the launcher window. If shaders ever
look wrong after a driver update, the launcher's General page has a Clean shader cache button.

## What the port adds

With the default settings you get the original game with a few improvements, such as the handling fixes and the onboard
TV camera. Everything below is set in the launcher or in the game's own menus, and *Original* restores the PS3 behaviour.

### Launcher

One window for every setting, by mouse, keyboard or gamepad, with a dark and a light theme. **START QUICK RACE** goes
straight to a Quick Race with the circuit, driver, weather and rules you picked there.

| Video | Mods | AI and race rules |
|---|---|---|
| ![Launcher, Video page: renderer, resolution, texture and detail settings](docs/images/launcher-video.png) | ![Launcher, Mods page: season pack, TV logo, classic cars, career start, environment](docs/images/launcher-mods.png) | ![Launcher, Enhancements page: AI pace, pit strategies, tyre wear](docs/images/launcher-ai.png) |

### Display and graphics

- Any resolution up to 4K and beyond, including ultrawide 21:9 and 32:9 (the 3D scene widens, the interface stays 16:9),
  window or full screen, v-sync on/off/adaptive.
- Vulkan (default) or OpenGL renderer, and a GPU choice for laptops with two GPUs.
- **60 fps mode** (experimental) with the game speed unchanged, plus a frame rate cap.
- MSAA off/2x/4x/8x, FXAA, anisotropic filtering, reflection quality and distance, texture and shadow resolution,
  car detail distance (up to full detail for every car), and switches for motion blur, bloom, depth of field, light
  rays, heat haze and the crowd.
- Sun exposure, display gamma and the cockpit field of view, adjustable while you drive.
- The video settings are in the game too: Options > Display Settings has the resolution, graphics preset,
  anti-aliasing and renderer, plus an Advanced Settings page with the rest. Most of them also work from the race pause
  menu.

### Photo Mode

Pause a race and choose Photo Mode, or press L3 (or P) in a replay or while watching an F1 TV race. The scene freezes and
you get:

- a free camera, an orbit camera, a tripod and the game's own cameras (chase, TV pod, cockpit, nose and so on) on any car;
- field of view, zoom and roll, and depth of field from f/1.4;
- motion blur with four panning modes: follow the car, pan shot, static and zoom burst;
- 12 filters with full exposure and colour controls;
- CAR DETAIL, which shows distant cars with their full model for the photo, and a switch for the water on the lens.

Photos are saved as PNG files in the `photos` folder, without the game's interface.

| | |
|---|---|
| ![A Ferrari in a panning shot with motion blur](docs/images/photo-ferrari.jpg) | ![A Toyota driving into the sunset, seen from beside the engine cover](docs/images/photo-sunset.jpg) |
| ![A McLaren in focus in front of a blurred background](docs/images/photo-focus.jpg) | ![A Renault from behind, close to the ground](docs/images/photo-renault.jpg) |

### Environment Mode

Pause a race and choose Environment Mode to make your own look for the game. Start from Early Afternoon, Golden Hour,
Sunset or a preset of yours, then change the sun (height, direction, colour, level), the sky, fog, reflections, bloom
and light rays, and add the filters of Photo Mode. You see it live through the game's own cameras. Rain drops on the
lens can be switched off; the weather itself never changes.

Save it for races or for Time Trial and it stays on while you drive. The launcher lists it as "Custom" under Race
environment and Time Trial environment, next to the built-in ones and your own presets in the `ENVIRONMENTS` folder.

### Driving

- **Steering wheels:** every wheel SDL sees (Logitech, Thrustmaster, Fanatec, MOZA, PXN and others) is presented to the
  game as a Logitech G25, so its own force feedback works. The launcher has a full setup page (rotation, pedal
  calibration, button mapping, force-feedback gains, separate pedal sets) and profiles for common wheels.
- **Button icons of your controller:** Xbox, PlayStation, Nintendo Switch, your keyboard's keys or your wheel's button
  numbers, in the menus, the Controls screen and the pit stop. They change as soon as you pick up another controller.
- Controller vibration, ported from the game's 02.00 update.
- Handling fixes: faster pad steering, and kerbs that no longer launch the car into the air. Both are on by default.
- Onboard TV camera, chase camera look-around with the right stick, and a switch for the TV pod camera shake.

### Racing

Single player only, all off by default.

- AI pace (90% to 110%) and balancing between circuits, AI wet pace, faster AI pit stops, varied AI pit strategies
  (including light-fuel "Q3 surprise" strategies for midfield cars that qualify well).
- Realistic tyre wear with grip loss, mild or strong Soft tyre grip, and a 2007 two-compound rule.
- A drive-through penalty system in place of the rev-limiter slowdown, mechanical failures based on the 2006 teams,
  dynamic weather, and oil stains that also affect the AI.
- An on-track MFD to pick your next tyres, brake bias, traction control and ABS while driving.
- A fix for the automatic gearbox shifting back and forth when a gear breaks.
- **Races with classic cars:** Quick Races in a classic car (Honda RA272, Lotus 72E and the others), a full grid of
  that car driven by the season's drivers, with your own driving aids.

### Career

- **Career start:** choose the offers a new career begins with, from every team's first seat (Living legend) to the
  original three trials, in the launcher or in Single Player > Career.
- Mid-race Save & Quit and Resume in Career mode (experimental).

### Replays, TV and extras

- **Advanced Replay Mode** (experimental): pause, 1/4x to 8x speed, pick any car, switch cameras, and seek on a time bar.
- A 22-car TV-style timing tower with live gaps: resize it, or click a driver in a replay or
  F1 TV to watch that car.
- A 2006 broadcaster's logo on screen (six included, or your own PNG), a digital speedometer, FPS and fastest-lap
  overlays, Discord Rich Presence.
- Several save profiles, through a recreation of the PS3 save data dialog.
- Skip the intro videos, a language choice, and unlocking the classic cars and Jerez in Time Trial.

### Multiplayer (experimental)

The game's **Play LAN** mode works over the internet through a virtual LAN room hosted by one of the players
(forward TCP port 51015). Online play needed PSN and the original servers, which are gone.

## Mods and the Content Manager

Season packs replace teams, drivers, cars, liveries, sounds and tracks. They load from the `MODS` folder without
touching your game files, and you choose one in the launcher. Player helmet packs work the same way.

| | |
|---|---|
| ![A 2007 Spyker from a season pack](docs/images/mod-2007-spyker.jpg) | ![A 2007 Honda from a season pack, in the rain](docs/images/mod-2007-honda-rain.jpg) |

*Cars of a 2007 season pack made with the Content Manager.*

The **Content Manager** (`f1ce_content_manager`, the CONTENT MANAGER button in the launcher) makes and edits these packs.
The Windows zip includes it, with a PDF guide that explains every tab. Packs made with it work on Linux and the Steam
Deck too.

| | |
|---|---|
| ![Content Manager: a team's livery, decals, reflection map and logo](docs/images/cm-team.png) | ![Content Manager: 3D view of a car with its driver, LOD and damage tabs](docs/images/cm-3d-car.png) |
| ![Content Manager: helmet livery editor with layers on a 3D helmet](docs/images/cm-helmet.png) | ![Content Manager: engine editor with the recordings by engine speed](docs/images/cm-engine.png) |

- **Teams and drivers:** names, line-ups, order, numbers, nationalities, driver ratings, team performance, points and
  the starting grid.
- **Cars:** liveries, sponsor decals, reflection maps and 3D models. Models go to Blender and back as glTF or OBJ, and
  Generate LODs makes the distant versions and the crash damage from your car.
- **3D view** of cars, helmets and tyres while you edit, including where the driver sits.
- **Rims and tyres:** rims for each team, tyre makers, treads and the wheel model.
- **Helmets:** the season's drivers, and a livery editor with layers for your own helmet.
- **Steering wheels, pit crews, garages, team logos, track map colours** and the drivers' menu pictures.
- **Audio:** music, commentary, and each team's engine sound, with an editor for the recordings.
- **Tracks:** imports track mods into a pack.
- **Export .zip:** a pack with only the files the game needs, ready to share.

## Known issues

- 60 fps mode is experimental (odd pit stop animations, occasional flashing shadows). The original 30 fps mode is
  the stable way to play.
- Rarely, the game slows to a crawl for 5 to 15 seconds and then recovers. The cause is not found yet; logs are welcome.
- Multiplayer is experimental. The port's runtime additions (handling options, mods) are not available in
  Multiplayer.
- Save data beyond profiles (career progress through the PS3 save callbacks) is not implemented yet.

## Building from source

You need Python 3, CMake, Ninja, [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) (Windows) and
[zig](https://ziglang.org/) (Linux cross build). Put the SDL3 3.4.18 sources in `third_party/SDL3-3.4.18` and the
decrypted executable of your copy in `input/EBOOT.elf`. The Vulkan renderer also needs `third_party/glslang`, and the
launcher needs Dear ImGui 1.93.0 and the Exo 2 fonts (see [README_TECHNICAL.md](README_TECHNICAL.md#launchers)).

```sh
python tools/recomp.py                     # translate EBOOT.elf -> generated/*.cpp
python tools/recomp.py online              # ONLINE.BIN (input/ONLINE.elf) -> generated_online/, for f1ce_online
cmake -S . -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/windows-llvm-mingw.cmake -DF1CE_VULKAN=ON
cmake --build build-win -j 6               # f1ce.exe, f1ce_online.exe and the launchers
# the build for processors without AVX2 (SSE4.2): f1ce_compat.exe, f1ce_online_compat.exe, next to the others
cmake -S . -B build-compat -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/windows-llvm-mingw.cmake -DF1CE_VULKAN=ON -DF1CE_ARCH=v2
cmake --build build-compat -j 6 --target f1ce f1ce_online
```

Linux is built from Windows with one command, `sh linux/build_from_windows.sh`, which runs the zig cross build (both
builds) and packages the AppImage. A native Linux build (`linux/build.sh` or `linux/Dockerfile`) adds Wayland and PipeWire.
An optimised Windows build with PGO and ThinLTO is described in the technical README.

The translated SPU code in `generated/spu/` stays in the repository, because it needs code paths recorded in play.
The PPU translation in `generated/` is rebuilt from your `EBOOT.elf`.

## How it works

| Part | What it does |
|---|---|
| `tools/recomp.py` (with `ps3elf.py`, `ppc.py`, `functions.py`) | loads the PS3 ELF, finds all ~19,000 functions and translates each PowerPC function into C++, including jump tables and AltiVec |
| `runtime/lv2.cpp`, `fs.cpp`, `hle_*.cpp` | the LV2 kernel (threads, sync, timers, memory, file system) and the 9 system libraries the game imports, reimplemented |
| `runtime/spu*.cpp`, `tools/spu_aot.py` | the Cell SPUs: an interpreter, ahead-of-time translated SPU code, a host SPURS kernel, and the hottest SPU jobs (geometry, job manager) rewritten natively |
| `runtime/hle_gcm.cpp`, `rsx_*.cpp` | the RSX: command FIFO, vertex and fragment programs translated to GLSL / SPIR-V, OpenGL and Vulkan renderers |
| `runtime/host_sdl.cpp` | window, input and audio through SDL3 |
| `launcher/` | the Dear ImGui launcher (Windows and Linux); `launcher/cm/` is the Content Manager |
| `tools/season_pack.py`, `cm_backend.py` | the Content Manager's work: reading the game's formats and building the packs |

Every option, environment variable and debugging aid is documented in [README_TECHNICAL.md](README_TECHNICAL.md),
the full developer reference. The progress log is in [PROGRESS.md](PROGRESS.md).

## Thanks

Formula One Championship Edition is the work of SCE Studio Liverpool and was published by Sony Computer Entertainment.
This project is not affiliated with, endorsed by or connected to Sony Interactive Entertainment, Formula One
Licensing BV or any team or driver. It contains none of the game's assets and does nothing without your own copy.

[RPCS3](https://rpcs3.net/) was the reference for how the game behaves and looks on a PS3. Thanks to its developers.
Thanks to Vinisena16 for the race options, the timing tower, the Track Manager and the Career mid-race save, and to
everyone who sent pull requests, logs and bug reports.

The port is built on [SDL3](https://www.libsdl.org/), [Dear ImGui](https://github.com/ocornut/imgui),
[glslang](https://github.com/KhronosGroup/glslang) and the [Exo 2](https://fonts.google.com/specimen/Exo+2) font
(SIL OFL). [Ghidra](https://ghidra-sre.org/) was used to analyse the executable.

## AI disclosure

AI coding tools were used in developing and debugging this port. The results are compared with the original game on
a PS3 and in RPCS3, and tested by playing it.
