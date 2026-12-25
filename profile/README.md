# BioShock 2 Classic GOG 1.5.0.019 Android default profile

Target: 2424x1080 landscape, 7.5 GB shared RAM. No language selection changes.
`fixes.json` is the ordered machine-readable list; N/A records have
`status: not_applicable` and are never applied. `manifest_item` links to the catalog recipe.

| Fix IDs / catalog items | Status | Decision |
| --- | --- | --- |
| audio-retail-mix | Enabled | Affable retail balance; DLC entries retained, no campaign swaps |
| audio-channels | Enabled | Retain shipped 128 channels; not an increase on GOG |
| af-biodrv, af-d3d10 | Enabled | 4 -> 16 anisotropy; renderer must honor/clamp sampler setting |
| vsync-biodrv, vsync-d3d10 | Enabled | Retain shipped True; presentation policy still belongs to port |
| skip-intros, no-gamma | Enabled | Emit -nointro and -nogamma for launcher forwarding |
| hold-duck | Optional, disabled | Hold crouch alias |
| hold-aim-default, hold-aim-gatherer | Optional, disabled | Hold zoom in both existing T binding contexts |
| eve-hypo | Optional, disabled | F9 manual EVE; command dispatch needs runtime validation |
| fov-keybind | Optional, disabled | F10 SetFOV 105; preference, resets at camera transitions |
| container-slot-0/1/2 | Optional, disabled | F6/F7/F8 slot selection in ContainerUIActive only |
| audio-balance | N/A | Noenko alternative conflicts with chosen Affable override |
| texture-streaming-memory | N/A | Exe key exists; shipped section/value not recovered; no guessed edit |
| persistent-horplus | N/A | No proven gameplay Hor+ INI key; editor FOV is not applicable |
| disable-autoaim, disable-vibration | N/A | No proven shipped section/default; preserve phone preferences |
| mouse-sensitivity | N/A | Conditional mouse calibration, not a touch default |
| force-dx9 | N/A | Port uses translated D3D10 |
| 4gb-patch, gfwl-title-updates, fake-xlive | N/A | Windows PE/GFWL changes unnecessary or outside port runtime |
| flawless-widescreen, widescreen-fixer, widescreen-fixer-plugin | N/A | Windows process injection/tools |
| nvidia-profile-inspector, windows7-dx10-update | N/A | Windows driver/OS changes |
| multiplayer-fov, multiplayer-mouse-buttons, disable-steam-overlay | N/A | Absent from GOG single-player target |
| mod-collection | N/A | Payload inaccessible; no verified recipe |
| save-recovery, low-graphics, plasmid-hand, little-sister-audio | N/A | Conditional manual remedies, not verified defaults |
| config-locations | N/A | Integration guidance below, not a configuration patch |

## Applying to an installed port copy

Before first boot, edit the loose seeds and install the single audio override:
`python -I tools/apply_profile.py --game-root <copy> --only-enabled`
Preview with `--dry-run`. Do not apply to the preserved GOG reference tree.
`user:Bioshock2SP.ini` maps to `SP/Builds/Binaries/Default.ini` in seed mode.
`user:User.ini` maps to DefUser.ini and all five DefUser_{int,deu,esp,fra,ita}.ini
seeds, covering the executable's localized seed selection without changing language settings.

After first boot, use the actual writable profile directory:
`python -I tools/apply_profile.py --game-root <copy> --user-dir <profile> --only-enabled`
This changes existing Bioshock2SP.ini/User.ini keys instead of their seeds; missing
user files are errors. Audio still targets SP/Content/System in the game copy.
Do not pass --user-dir before those files exist. The game must be stopped during edits.
For explicitly opting into ALL eight optional entries, omit `--only-enabled`;
to choose a subset, set their `enabled` flags in fixes.json and keep --only-enabled.

`profile-arguments.txt` in the game copy contains one enabled argument per CRLF line.
The launcher must append those tokens to the guest command line: the game does not
automatically read this helper file. No launcher/runtime integration is changed here.
The tool plans edits before writing; repeated application changes no bytes.
It preserves untargeted bytes, repeated keys (occurrence 0 unless specified), CRLF,
legacy ANSI bytes and UTF-8/UTF-16 BOMs; it never replaces whole user INIs.

## Evidence and remaining validation

The Windows config root is
AppData/Bioshock2Steam; Android must map it to its writable profile directory.
`python -I tools/apply_profile.py --verify gamedata/gog` checks shipped originals,
archive hashes/member bytes, executable arguments, encodings and idempotence in scratch copies.
Affable archive attribution/license notes remain in pub/community_fixes/retail-audio-mix/README.md.
Audio override precedence, sampler behavior, argument forwarding, touch commands,
FOV/HUD fit and first-boot seed precedence still need a port runtime test.
No persistent 20:9 Hor+ correction is claimed. At constant vertical FOV, 90 degrees
at 16:9 expands to about 103.3 degrees at 2424:1080; optional 105 is a tunable preference.
No streaming allocation is raised: if its section/default is proven later, start
at 1024 MiB, never above 2048 MiB, and measure total guest/renderer/decoded-texture RAM.
