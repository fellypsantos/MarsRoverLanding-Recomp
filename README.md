# Mars Rover Landing — PC Recomp

*Português: [README.pt-BR.md](README.pt-BR.md)*

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

A native Windows port of **Mars Rover Landing** (Xbox 360 + Kinect, 2012), made by **static
recompilation**: the game's PowerPC code is translated to C++ and compiled on your own PC. Play it
with a **Kinect**, just like on the console, or with a **gamepad**.

> **Unofficial project by a fan**, not affiliated with Microsoft, NASA or Smoking Gun Interactive.
> **This repository and its releases contain no game files.** You need your own copy of the game
> (the Games on Demand package `58480836`). The C++ generated from the game's code is built on your
> PC and is never shared.

## Screenshots

![Main menu](docs/screenshots/menu.png)

![In-game settings window (F1)](docs/screenshots/settings.png)

## Download and play

1. Go to **[Releases](../../releases/latest)** and download `MarsRoverLanding-PC-starter-<version>-Windows-x64.zip`.
2. Extract **all of it** to a folder you can write to (e.g. `C:\Games\MarsRover`).
3. Open **`Mars Rover Launcher.exe`** and **pick your copy of the game**: the GOD package folder
   (`58480836\...`), its `.zip`, or an extracted folder with `default.xex`. You can also drop it on the
   window.
4. Wait. The launcher does the rest by itself:
   - it extracts the game and checks its 339 files by SHA-256 (other releases are refused);
   - the first time only, it downloads a **portable build kit** (~740 MB, ~1.7 GB on disk) into `tools\`:
     LLVM/Clang, CMake, Ninja, the Visual C++ and Windows SDK libraries (straight from Microsoft's
     catalog) and the ReXGlue SDK, all pinned by version and SHA-256;
   - it builds the game (a few minutes).

   **Nothing is installed in Windows.** You need no admin rights and no Visual Studio, and deleting
   the folder removes everything. Picking the game accepts the Visual Studio Build Tools license, which
   covers Microsoft's libraries. If you close the launcher mid-setup, it resumes the next time.
5. Press **PLAY**. Settings (window or fullscreen, resolution, FPS, Kinect, pad and more) are in the
   launcher and in game (**F1**, or **View + Start** on the pad).

Shortcut that starts the game at once: `"Mars Rover Launcher.exe" --play`.

**With [RecompLauncher](https://recomplauncher.com):** install the game there and pick your copy on
its setup screen. RecompLauncher runs the same setup (check, build kit, build) and then starts the
game with PLAY; the settings below are on the game's page too.

### Requirements

- Windows 10/11, 64-bit.
- A GPU with Direct3D 12 (or Vulkan).
- About 4 GB free in the game folder (game, build kit and build).
- **Kinect (optional):** with a *Kinect for Windows* sensor, install the
  [Kinect for Windows Runtime 1.8](https://www.microsoft.com/download/details.aspx?id=40277). With an
  *Xbox 360 Kinect* (plus its USB/power adapter), install the
  [Kinect for Windows SDK 1.8](https://www.microsoft.com/download/details.aspx?id=40278): the runtime
  alone only accepts the Windows sensor. Without a Kinect, play with a gamepad.

## Controls

**Kinect:** as on the Xbox. Your body is the controller.

**Gamepad** (it drives a virtual skeleton):

| Input | Action |
|---|---|
| D-pad / A / B | Move between menu buttons / confirm / back |
| Left or right stick | Raise that hand and move it (menu cursor, pyro targets, engines) |
| LB / RB | Raise that hand without moving the stick |
| View (Back) | Body mode on/off: the left stick moves your whole body, the right stick leans, RT crouches (it switches by itself in each phase) |
| A during the opening cinematic | Skip it |
| F1, or View + Start | Settings window |

## Tips for playing with the Kinect

- **Room:** stand about 1.5–2.5 m from the sensor with nothing between you and it. Make sure you
  have room to step left, right, forward and back.
- **Sensor height:** anywhere from about 0.7 m to 1.5 m works (a desk or a cabinet), facing you.
- **Automatic tilt:** when you step in, the motor frames you once. After that it only moves if your
  head or hips are about to leave the picture, so walking during the entry phase does not
  re-tilt the sensor. You can turn it off or tilt by hand in the Kinect tab (F1).
- **Only one program can use the sensor.** Close the Kinect Studio / Developer Toolkit samples
  before playing.
- **The phases:**
  - *Atmospheric entry:* steer the capsule with your body. Step left or right to move it sideways,
    step toward the sensor to climb and away from it to sink.
  - *Parachute, heat shield and rover separation:* an energy pulse travels to each corner square.
    Point that arm at the square when the pulse gets inside it. Too soon shows **Early**, too late
    shows **Late**, and missing it burns a fuse.
  - *Powered descent and landing:* raise one arm to fire that side's engine, raise both to brake.
- **Frame rate:** 30 FPS is the original. 60–240 FPS work in every phase. The Kinect still sends 30
  skeletons a second, and the menu cursor glides between them.

### Known issues

- One player reported that the last pyro round (rover separation) felt much faster at 240 FPS. The
  game's own timers measured the same at 30 and 240 FPS, but if it happens to you, play that part at
  30 FPS (F1 → Graphics → Frame rate).

## Features

- The whole game playable from start to finish: menus, entry, parachute, heat shield, separation,
  powered descent and landing.
- **Real Kinect** through the PC runtime (`Kinect10.dll`, loaded at run time), with the depth image
  in the HUD's player box and the tilt motor.
- **Gamepad play**: a virtual skeleton driven by the sticks, an automatic body/hands mode per phase,
  and D-pad + A/B menus.
- Skip the opening cinematic (A, or a setting).
- **Settings window** (F1) and launcher settings: fullscreen or window (Alt+Enter), window size,
  internal resolution up to 3x, FXAA, anisotropic filtering, letterbox, **30/60/120/144/240 FPS**,
  vsync, monitor, Portuguese or English, Kinect and pad options.
- Clean shutdown and a quiet log.
- **Launcher** with a portable build kit: you pick the game once, then just press PLAY.

## How it was made

The game was never ported. Its `default.xex` is translated to C++ by the
[ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) and runs on ReXGlue's Xbox 360 runtime. The
port itself (`recomp\src\`) is the set of hooks and reimplementations that make a Kinect game work
on a PC. These were found by reverse engineering the recompiled code and the game's UnrealScript
(UE3):

- **Kinect services:** the console NUI system (`PsCamDeviceRequest`, `XamNui*`, camera streams, the
  tilt motor, identity) is answered by the port. The game's content packages (STFS, LZX) are
  mounted for its NUI initialisation.
- **Skeleton:** `NuiSkeletonGetNextFrame` is replaced. Each frame comes from the real Kinect (the
  PC SDK uses the same skeleton space and joints as the console, so only byte order and stride
  differ) or from the gamepad's virtual skeleton. The hand processor, which wants camera images,
  is fed the skeleton's hands, so the menu cursor works.
- **Phases:** probes on the script natives showed how each phase reads the player. The entry
  phase reads `GetJointPosition(HIP_CENTER)`, the pyro rounds read the hands' angles, and the
  descent reads the hands' heights. This drives the automatic body/hands mode.
- **Depth image:** the Kinect's depth frames are written into the game's own depth ring, so the
  HUD shows the real player.
- **Motor:** `XamNuiCameraElevation*` maps to the PC SDK, plus an automatic tilt, because the
  console's framing logic never runs on PC.
- **Menus by D-pad:** the game's Kinect hover buttons (`UFlintNuiButtonManager`) are driven
  directly.
- **More than 30 FPS:** the game paced its flips on 60 Hz vblanks (interval 2), and UE3 had its own
  62 FPS limiter. Both are rewritten; UE3's variable time step keeps the game speed right.
- **Shutdown:** the game and render threads are parked and the GPU ring is drained before exit.

The full notes live with the source comments.

## For developers

```
recomp\     the port: hooks and reimplementations (src\), CMake; generated\ and out\ are never committed
launcher\   the launcher (C++, Win32 + Direct3D 11 + Dear ImGui, zstd); launcher\build.ps1
scripts\    starter packaging, pinned lists (game and kit), test capture
```

- Launcher command line: `--setup <path>` (same as picking the game), `--import <path>`,
  `--accept-license`, `--install-tools`, `--build`, `--quit-when-done`, `--play` (with `--wait`: stay
  until the game closes and exit with its code).
- `--prepare [--game=<path>] [--accept-license]`: the whole setup with no window, for
  [RecompLauncher](https://recomplauncher.com) (`recomplauncher.json`). It prints
  `progress <0..1> <text>` lines and the log on stdout, `progress 1 Already built` when the build is
  current, and `wrong-input game <reason>` when the copy is wrong. The copy stays in `extracted\`, so
  a new release builds again without it. Every build records the port's sources by SHA-256
  (`recomp\out\build\win-amd64\sources.sha256`), so changed files are rebuilt even when an update
  unpacks them with older times.
- `scripts\make_starter.ps1` builds the starter zip and refuses anything that looks like game data.
- `launcher\src\game_files.inc` (names, sizes and SHA-256 of the supported copy) comes from
  `scripts\gen_game_files.py`. `launcher\src\toolchain.inc` (the kit) comes from
  `scripts\gen_toolchain.py`.
- To build by hand with the kit:
  1. Put `tools\toolchain\{llvm\bin,cmake\bin,ninja}` on `PATH`.
  2. Point `INCLUDE` and `LIB` at `tools\toolchain\{msvc,winsdk}` (see `KitEnvironment` in
     `launcher\src\tasks.cpp`).
  3. Run `cd recomp; cmake --preset win-amd64 -DCMAKE_PREFIX_PATH=<folder>/tools/rexglue-sdk/win-amd64 -DCMAKE_RC_COMPILER=llvm-rc -DCMAKE_MT=llvm-mt; cmake --build --preset win-amd64-release`.
- Diagnostics (environment variables, read by the game): `MARSROVER_DEBUG_LOG=1` (every
  diagnostic), `MARSROVER_FPS_LOG=1`, `MARSROVER_TICK_TRACE=a,b`, `MARSROVER_SCRIPT_DUMP=1` (the
  UnrealScript bytecode of the phases, plus their timers against the wall clock).

## License

MIT, see [LICENSE](LICENSE). Third-party software is listed in [THIRD_PARTY.md](THIRD_PARTY.md).
Mars Rover Landing and its content belong to their owners. None of it is included here.
