# Xenoblade Chronicles 2 – Nintendo Switch 2 Edition

Program `0400E95004038001`, version 3.0.1, SDK 21.4.4 (Ounce), Monolith's engine, NVN2 and Wwise audio.

### Frame limit for the December 12, 2026 device test

The test phone uses **30 FPS** for XC2 to reduce heat. Its per-title `env-0400E95004038001.txt` sets `DM_FPS_LIMIT=30`. The host waits before each present. The in-game `fps 30` target alone was ignored by this build. Earlier December 11 measurements used the game's own frame rate. Label new measurements with the cap used. To restore the game's own rate on the test phone, remove the `DM_FPS_LIMIT=30` line and restart XC2.

On Turnip, the host confirmed `frame limit 30 fps (DM_FPS_LIMIT)`. Two successive five-second samples measured 30.0 and 30.2 FPS. The game was stopped after the measurement.

### Resolution on the test phone

The title screen and King Crustip tutorial used a 1024×576 scene input and a 1536×864 GSR2 output. A startup transition used 1536×864 into 2048×1152. The guest allocated a 3840×2160 swapchain. Android presented the game on a 3168×1440 landscape surface. These are measurements at the observed stages of the frame, and the scene input can change during play.

## Android bring-up

The merged base package is selected as `v0`. Its Android survey found seven add-ons and 28,446 RomFS files. The four loaded modules match the [upstream 3.0.1 build](https://github.com/seedds/nxnative/tree/56cb4558b88e18bc01017b61d7f34996265ac768/dm/games/0400E95004038001). The host and the loaded modules supply the imports from the omitted DLSS and C runtime modules.

The engine reserves two 60 GiB virtual address ranges. The Android profile requests the 128 GiB alias layout used by the upstream Mac host. This is a virtual reservation. The NPDM declares 96 MiB of system resource.

### Shader coverage

The base and add-on scan indexed 22,561 shaders, including 33 compute programs, with 16,955 vertex/pixel pairs and three vertex/geometry pairs. All 392 shader keys requested in the first Turnip run are in the map. The six embedded stages in `main` were found through their SLCT records. The scanner reported 25 unreadable add-on effect or event files; their coverage remains open. The phone runs below used the on-demand layer. The updated test APK unpacked the full index on the phone. The game settings, shader map, compute facts and both pair tables matched the source files by SHA-256.

### First device runs

On a Snapdragon 8 Elite Gen 5 phone (Adreno 840), both Turnip 27.0.0-R3 (Vulkan 1.4.368) and the system driver (Vulkan 1.4.295) reached `nnMain` and drew the Chinese Switch 2 Edition information panel. The first run used a code-only Android pack and the on-demand shader layer. The host created a 3840×2160 game swapchain. These first runs exercised the main game. The separate Torna test is described below.

With the corrected profile and a 30 FPS limit, the system driver drew Rex, the King Crustip and the ship through the battle. Three consecutive five-second samples during the tutorial measured 30.2, 29.8 and 30.2 FPS. The battle ended, the game loaded the next scene, and Rex's subtitled cutscene played. Later areas and save/reload remain untested.

### Torna expansion (opening picture resolved)

The original DLC opening showed a flat blue background behind its logo and Chinese subtitles. The on-demand layer had published 457 of the 1,263 shaders requested by the end of the run. A prepared library built from those requests and the profile's vertex/pixel pairs supplied 5,066 shaders (5,069 validated Vulkan modules). The launcher's compiled profile and the library both used the full shader inputs digest `f727f06fee69`. This library is a tested subset of the 22,561-key map.

With the prepared library alone, the system driver still exited while switching to Torna, even with inline replay. After fixing recorded NVN2 program bindings, both drivers reached the expansion's title and opening sequence on separate test saves. On Turnip with the default replay worker, matching Chinese subtitles put the before and after frames at the same point in the narration. The opening map now renders under the logo where the old frame was flat blue. Consecutive five-second samples in the opening measured about 30 FPS with the 30 FPS cap.

The system driver with inline replay also drew the map and logo. Android subsequently reported a low-memory exit for that game process. Later DLC battles and events, including the 25 unreadable files, remain unverified.

### Found on this game

- [NVN2 program bindings read a guest object after the scene changes](../../../docs/reference/nvn-objects.md#nvn2-program-bindings-read-a-guest-object-after-the-scene-changes).

### Missing 3D behind the battle HUD

The initial code-only pack reached the King Crustip tutorial with a visible target and HUD over a black scene. Two independent checks isolated the fault.

- The game tests the current render size against the bounds returned by NVN2 before recording its DLSS evaluation. The default bounds admitted only 768×432 for the 1536×864 network. Setting `dlss_input_range 2 1` admitted the observed 1024×576 input. The Vulkan log then recorded GSR2 evaluations for this network and for 1536×864 into 2048×1152. The battle scene was still dark. The [upstream investigation of the same build](https://github.com/seedds/nxnative/blob/56cb4558b88e18bc01017b61d7f34996265ac768/docs/reference/rendering.md#nvn2s-dlss-on-metalfx) identifies the size check at `main+0x8ee0e0`.
- Without `shader_facts.tsv`, the on-demand build had translated each of the three observed NDSR compute programs with a 1×1×1 workgroup and zero shared bytes. The game's NVN2 control records specify 128×1×1 and 8,448 bytes for `f809de4b7aab2c96` and `fc2f8e5de188c665`, and 9,344 bytes for `9badd23a1111e0ce`. Rebuilding the layer with these facts and reading the published entries back on the phone confirmed all three values. Turnip then drew the animated clouds on the title screen and the enemy, ship and cloud sea in the battle. A cache built with the earlier experimental profile must be rebuilt to pick up these records.

For an explicit Android test build, include `0400E95004038001` in `-PnxGames` alongside the other requested games. The first run was packed with `scripts/pack_android.py <nup> --no-shaders`. The Android launcher builds missing shaders on the phone.
