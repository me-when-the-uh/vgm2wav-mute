# vgm2wav-mute

A small fork/companion of libvgm's `vgm2wav` that adds **per-instance channel
muting**. It lets you render a specific chip instance's channels (or a single
channel) to WAV — e.g. rip Game Boy square/wave channels (0-2) separately from
the noise channel (3), or mute one of two YM2612 instances.

Based on `vgm2wav.cpp` from libvgm.

## Repository layout

```
vgm2wav-mute/
├── CMakeLists.txt        # overlay build: consumes libvgm as a submodule
├── vgm2wav-mute.cpp      # the tool (modified vgm2wav)
├── build.ps1             # Windows build helper
├── libvgm/               # git submodule -> https://github.com/ValleyBell/libvgm.git
└── .gitignore
```

`libvgm` is a **git submodule**, pinned to commit
`867223e7c33d63de115d1ab955f784c44f19040a` (the libvgm version this
`vgm2wav-mute.cpp` was developed against, so it compiles cleanly).

> **SBOY core:** The Game Boy pipeline uses `--core 0x13=SBOY`. If your libvgm
> build does not include the SBOY core, bump the submodule to a SBOY-enabled
> libvgm commit:
> ```sh
> cd libvgm && git fetch origin && git checkout <sboy-enabled-commit> && cd ..
> git add libvgm && git commit -m "Bump libvgm to SBOY-enabled commit"
> ```

## Building

### Windows (Visual Studio)

```powershell
# from the repo root
git submodule update --init --recursive
.\build.ps1
```

`build.ps1` configures with CMake, builds the `Release` target, and copies the
resulting `vgm2wav-mute.exe` next to the script.

To use a different Visual Studio version, set the generator first:

```powershell
$env:CMAKE_GENERATOR = "Visual Studio 16 2019"
.\build.ps1
```

### Manual (any CMake generator)

```sh
git submodule update --init --recursive
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

## Usage

```text
vgm2wav-mute song.vgz
vgm2wav-mute --mute "YM2612#1=0x0F" --mute "SN76496#0.Ch3" input.vgz out.wav
vgm2wav-mute -c "YM2612#1.MuteCh0=True" -c "YM2612#1.MuteCh2=True" file.vgz
vgm2wav-mute --only "K054539#0.Ch3" --only "K054539#1.Disabled=True" dual.vgz
vgm2wav-mute --core 0x13=SBOY song.vgz        # force the SBOY core (Game Boy)
```

Linkage: `vgm-player vgm-emu vgm-utils` (plus zlib/iconv as needed by libvgm).
