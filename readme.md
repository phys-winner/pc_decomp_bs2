# pc_decomp_bs2

**Version `0.2-dev`** · Experimental Android ARM64 port of BioShock™ 2 Classic.
The port recompiles the original Windows x86 code ahead of time and runs it with
an Android Win32 compatibility layer. Its native Direct3D 10 backend supports
OpenGL ES and Vulkan, with touch controls, gamepad, keyboard and mouse input.

## Compatible game edition

This port is compatible with **BioShock™ 2 Classic for Windows from GOG, version
1.5.0.019 (build 25143)**. GOG includes Classic with a purchase of
[BioShock™ 2 Remastered](https://www.gog.com/en/game/bioshock_2_remastered).

Install the **Classic** edition from your GOG library. The Remastered game files,
other stores and other versions are outside the supported input set. The build
inputs are identified by SHA-256 in [`config/inputs.json`](config/inputs.json) and
[`config/modules.json`](config/modules.json). `Bioshock2.exe` of the supported version:

```text
bd74ff9bbffc59f9e73e0035aca96f21acbce85c73a69c17f338228f49211c29
```

You need your own copy of the game. This repository contains no original
executables, game data or recompiled game code.

## Install and play

1. The APK requires ARM64, Android 8.0 (API 26) or newer, and OpenGL ES 3.2.
2. Copy the installed Classic game folder to the device. Keep `SP/Builds/Binaries/`,
   `SP/Content/` and `SP/ShaderCache/`. The default location is
   `/sdcard/BioShock2/game`.
3. Open the launcher and grant **All files access** (storage access on older Android
   versions) when prompted. Under **Game files**, select the game folder, a ZIP of the
   installed game, or the offline GOG installer: `setup_bioshock_2_1.5.0.019_(25143).exe`
   with its `.bin` files next to it. The game can be played directly from a ZIP whose
   files are stored without compression; a compressed ZIP has to be unpacked.
4. Choose a renderer and press **Play**.

Saves and settings stay beside the selected game folder.

| Renderer | Requirements |
| --- | --- |
| OpenGL ES (default) | OpenGL ES 3.2 |
| Vulkan | Vulkan 1.1, or 1.0 with `VK_KHR_maintenance1` |
| Vulkan (Turnip) | Adreno 6xx/7xx, Android 11 or newer |
| Vulkan (PanVK) | a compatible Mali GPU, Android 11 or newer |

The launcher can convert DXT textures to ASTC or ETC2 on GPUs that need it. The
converted files are a cache and can be deleted.

Russian text and voices come from your game data; the APK does not contain them.

The v2 game ZIP includes Russian movie voices. The launcher checks the
main ZIP once per archive and remembers the result by its content fingerprint.
With older game data, choose **Russian** for the voice language, or **Same
as text** with Russian game text. If the movie tracks are missing, use
**Russian movie voices → Choose voice ZIP** below Play and select
`bioshock2-movie-voices-ru.zip`. The selection persists across starts.
**Disconnect** leaves the ZIP and the game data untouched.

The game reads the selected ZIP directly. Each WAV must be uncompressed at
`SP/Content/BinkMovies/<movie>_rus.wav`. If both the intro and Lamb's speech
are present in the game data or in `userdata/BinkMovies/`, the launcher
hides the card and the game skips the optional ZIP. Otherwise missing tracks
in the optional ZIP fall back to those sources, then to the original
movie audio. The optional ZIP contains only movie soundtracks. The main
game data supplies the text and dialogue banks.

To prepare the optional ZIP from extracted PCM files, run the following
command.

```powershell
python tools/pack_movie_voices.py path/to/extracted-localization game-data.zip bioshock2-movie-voices-ru.zip
```

## Controls and settings

Touch layouts, aim assist, field of view, render scale, frame limit and the other
port options are on the **Port settings** pages of the game's own menu.

- **Helmet rim.** In **Port settings → Look**, choose **Off** (default),
  **As in 0.1.1** to follow the weapon FOV, or **Fixed** for a 75-degree
  projection independent of the weapon. Changes apply immediately.
- **Find ADAM bodies.** Hold the health bar or tap **More** to open the
  action wheel. Release your finger on **ADAM** to start a two-second
  hold of R. A quick tap works too. Selecting the sector again restarts
  the timer. The game decides when the trail is available.
- **Telekinesis shield.** Pick up an object with Telekinesis and keep the
  plasmid button down. Hold the shield icon with a second finger to bring
  the object in front of you (Alt). Release the shield to lower it.

See [the Russian touch guide](docs/touch-controls.md) for more details.

## Known limitations

This is a development build for sideloading. Device, driver and full-campaign
coverage is limited.

- On Vulkan, parts of an object can be missing for a moment while its shader is
  being compiled.
- The launcher offers texture conversion on every device, including those whose
  GPU reads the original DXT textures.

## Get the source

Third-party sources are Git submodules in `reference/`, pinned to exact revisions.
Do not use `--recursive`: only a few nested submodules are needed.

```powershell
git -c core.autocrlf=false clone https://github.com/phys-winner/pc_decomp_bs2.git
cd pc_decomp_bs2
git -c core.autocrlf=false submodule update --init
git -C reference/adrenotools -c core.autocrlf=false submodule update --init -- lib/linkernsbypass
git -C reference/dxvk -c core.autocrlf=false submodule update --init -- include/vulkan include/spirv
$boost = (Get-Content android/gog/dependencies.json -Raw | ConvertFrom-Json).boost.submodules
git -C reference/boost -c core.autocrlf=false submodule update --init --depth 1 -- $boost
```

| Path | Contents |
| --- | --- |
| `android/host` | Win32 compatibility host, input, audio and native replacements of hot game code |
| `android/render10` | Direct3D 10 renderer for OpenGL ES and Vulkan |
| `android/runtime` | runtime of the recompiled code |
| `android/app` | Android activities, resources and manifest |
| `android/gog`, `android/texconv` | GOG installer reader and texture converter |
| `launcher` | the shared port launcher |
| `tools`, `config` | recompiler, build scripts, pinned inputs and function catalogs |
| `tests` | host tests |

## Build

The build runs on Windows and uses:

- Python 3.12+ with the packages of `requirements.txt`, and a JDK (`JAVA_HOME`);
- Android SDK Platform 37.2, Build Tools `37.0.0`, NDK r30 (`30.0.16248370`) and SDK
  CMake `4.1.2`; set `ANDROID_NDK_HOME` to that NDK;
- NDK `27.2.12479018` for native audio and the GOG reader, and SDK CMake `3.22.1` for
  native audio, with binaries pinned in `dependencies-audio.json`;
- [zig](https://ziglang.org/) 0.16 for the offline shader translator;
- [JPEXS Free Flash Decompiler](https://github.com/jindrapetrik/jpexs-decompiler);
  set `PORT_FFDEC` to its `ffdec-cli.jar`.

Put your own files in these folders, which Git ignores:

| Path | Contents |
| --- | --- |
| `gamedata/gog/` | the installed game, with `SP/` at its root |
| `gamedata/dll/` | `msvcr80.dll`, `msvcp80.dll` and `d3dx9_33.dll` with the SHA-256 values of `config/modules.json` |
| `profile/files/SP/Content/System/SoundMixStates.ini` | the sound mix override pinned in `profile/fixes.json` |
| `build/render10/requests/` | `*.req` files that the port writes on a device for shaders the game compiles at run time |

APK signing reads a JSON file named by `BS2_SIGNING_CONFIG`, with a `signer` object:
`dir`, `cert`, `key` and `expected_cert_sha256`.

```powershell
# Third-party runtimes
python tools/build_native_audio.py
python tools/build_turnip.py
python tools/build_panvk_runtime.py
python tools/build_texconv.py
python tools/build_gog_reader.py

# Recompiled code, shader library and overlays from your game files
python tools/lift_bioshock2.py
python tools/shaderlib10/build_host.py
python tools/build_shaderlib10.py build
python tools/stage_overlays.py

# Native library and APK
python tools/build_android.py --shared --x87-locals --state-registers --jobs 8 --output build/android/libbioshock2.so
python tools/build_apk.py --library build/android/libbioshock2.so --output build/apk/bioshock2.apk
```

Release builds also pass a device-trained profile with `--pgo-use FILE.profdata`.
The profile is not part of the repository, so a build without it is slower. A clean
checkout by itself does not reproduce the release APK.

Local release copies are `pub/bioshock-2-v-<version>-<sha256-prefix>.apk`, with the
first eight characters of the APK's SHA-256 and a companion `.apk.sha256` file. They
stay outside Git.

## Release updates

The launcher checks `releases/latest/download/update.json` of this repository for a newer
version. The **Update manifest** workflow generates that file from the release APKs and
attaches it to the latest release. Drafts and pre-releases are not offered as updates.

## Credits and licenses

This is an unofficial port. BioShock and its original game content belong to their
respective rights holders. Original port code, the launcher and the adapted Win32 host
are licensed under [GPL-3.0-or-later](LICENSE). See the
[third-party notices](THIRD_PARTY_NOTICES.md) for component licenses and provenance.
