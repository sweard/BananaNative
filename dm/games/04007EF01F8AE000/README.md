# Fire Emblem Fortune's Weave (`04007EF01F8AE000`)

A Switch 2 game: v131072, SDK 22.2.0 built for the Switch 2 (`Ounce`), NVN2 API 231.40. Intelligent Systems' engine on NintendoWare (G3d, Ui2d, Vfx, Atk), PhysX 5.6, a deferred renderer. Modules `main`, `subsdk2` (movies) and `sdk`; `subsdk0` (DLSS) and `subsdk1` (CUDA) are not loaded. **Plays on the Mac**: the opening movie, the dialogue and the first battle map, whose first turn matches published footage, and its battle scenes in the user's playtest. No IPA has been built.

**Android prewarm (v131072, 2026-12-24, open).** Turnip captures supplied 4 additional [draw recipes](vk_prewarm.tsv). The frame-path log recorded a link of at least 16 ms for each pair. Each pair matched only one state in its capture. Startup and gameplay impact remain unmeasured.

## What it needs

| Setting | Where | Why |
|---|---|---|
| `mem_alias 0x400000000`, `mem_reserve 0x550000000`, `mem_stack 0x10000000`, `app_pool 0x240000000` | [`game.tsv`](game.tsv) | Splatoon Raiders' split as a starting point; the Switch 2's 9 GB |
| `sys_resource 0x4000000` | `game.tsv` | the NPDM declares 64 MB, so virtual address memory is on |
| `pad_layout full` | `game.tsv` | the game asks for most of the controller at once |
| `zip_store .zst:.mp4:.webm:.metallib` | `game.tsv` | the RomFS's files are compressed already |
| `fps_target 60` | `game.tsv` | the host writes 60 into the game's target frame rate, which the rewriter finds by its readers in any build; see [Frame rate](#frame-rate) |
| `fps_max 120` | `game.tsv` | **Frame rate** offers 120 on the Mac: speed measured below; see [Frame rate](#frame-rate) |
| `depth_mode zero` | `game.tsv` | the game selects near-zero NVN depth; offline pipeline bases must use the matching vertex entry. Without it the app's bundled archive (661.6 MB on an M1 Pro) was refused at every start and the Mac built 872 MB of bases of its own in the background |
| `romfs_check Fs.bin.zst key:ReleaseName 002` | `game.tsv` | `Fs.bin.zst` (the `romfs_marker`) is the game's own index of its files, a zstd-compressed MessagePack map; its `ReleaseName` is `"002"` in 131072's RomFS (`ReleaseVersions` `[2, 0]`). A base RomFS under 131072's code has the marker too, so only this tells them apart: the Android launcher's Prepare, card and Play refuse a RomFS that does not name release 002 ([Profile keys](../README.md#keys)). Forgejo #417: a pack made on a PC from a folder whose `base/` held 131072's code ran with `base/romfs` ("version 0") and stopped at the first game frame with a null read (`main+0x13e5d8`: a resource whose data pointer is null); that its `base/romfs` was the base's data is likely, not proven (no base RomFS here to compare) |

No `render_cond`: not tried, and nothing has called for it so far.

## Files

- A dump folder holding only `exefs/` and `romfs/`, with no `base/` layout: a RomFS of 28 GB. The NSOs are ZBIC-compressed, so tools that read them need the `zbic` package in the work folder's venv.
- Shaders: 16,888 in [`shader_map.tsv`](shader_map.tsv), from `Shaders/*.bfsha.zst` and the effect and layout packages.
- Movies: 82, AV1 in WebM at 2560x1440 (AV1 movies through SDK 22's decoder). A Mac without a hardware AV1 decoder (before M3) decodes them with dav1d.

## Shaders

All 16,888 translate (current). One shader has 10 texture handles the translator cannot resolve (`Failed to find handle source for bindless access of type "texture2D"`) and one logs `Invalid reduction type: F32FtzRn`; neither has been traced to anything visible (open).

## Rendering

- The battle map renders at 1024x576 and DLSS, on MetalFX here, takes it to 2048x1152 (NVN2's DLSS on MetalFX), which is scaled to the 3840x2160 window. The network's size follows the display (The display's largest buffer).
- Auto exposure does not meter the scene. `5372c7e7cb7bbda2` writes one luminance into a 16x16 RGBA16F target (134.4 on the first map, log2 7.07), `6d0f6db3f0d396a3` makes a 256-bin histogram of it (the single bin 218), and `a0c632d8b5fa925b` averages its 10th to 90th percentile with a 64-bit division, takes the average through two 256x4 curves and moves a 3x1 R16F image towards the result. The tonemap reads `2^-(image[0] + 3) × 1.44`. On the first map `image` holds 8.96, 18.89, 9.46 with neither of the translator fixes below, and 5.555, 15.195, 6.055 with them, when the picture matches the footage. At a scene change the game clears the image to 1 and dispatches these shaders (Pending clears land before a compute dispatch).
- Ambient occlusion is interleaved: depth into a 4-layer 512x288 array, four triangles picking the layer by primitive ID, then back together at 1024x576 (`[[primitive_id]]` in a specialized Metal 4 pipeline).
- The enemy's checkered look and the pale squares over the ground are in the published footage too: both are the game's.
- Frame time: 33 ms with the window on screen at the game's own 30 fps (16.7 ms at `fps_target 60`, [Frame rate](#frame-rate)), and GPU about 12 ms. A covered window reads 80-180 ms, the host's display-link fallback (`front end: window covered`), which measures nothing.
- Resolved: at Alcineus Bridge on an M1 Pro (macOS 27.2, 1080p output) the scene ran at 4.24 fps, the lighting pass 196.7 ms of a 236 ms frame, while its reads of a uniform buffer's handle table were marked through a null address (Reads of a handle table marked through a null address). PR #1738's host bitmap measured 56.1 fps and 2.35 ms there (on `bd979ce`, chain `3ee52af3ca18`); the chain change that replaced it was not run on an M1 Pro.

## Frame rate

- **Current:** 60 fps (30 in gameplay as shipped). The game's graphics object, a global at `[main+0x21e60d8]`, holds the display rate at +0x1d8 (60), the target frame rate at +0x1dc and the longest present interval at +0x1e0 (5). The present (`main+0x648da0`, through `gxc::NvnDevice`'s present, its vtable's slot 3 at `main+0x5d170`) asks for interval min(+0x1e0, +0x1d8 / min(+0x1d8, +0x1dc)).
- The game sets the target to 60 at `main+0x652960` and `main+0x66af3c` (the title and menus run at 60) and to 30 at `main+0x7bf1c0`, where gameplay starts, which makes it interval 2. 59 readers step the game by 60.0 / target (`main+0x770d5c`, `main+0x11e6310`, `main+0x13a6c94`): 2.0 a frame at 30, 1.0 at 60.
- The rewriter finds the field by those readers and the store of 30, with no build ID (A target frame rate the game steps by; `dm/tools/fps_target.py`: 55 of the 59 readers have the pattern it matches, `FPS_TARGET_PTR 0x21e60d8`, `FPS_TARGET_FIELD 0x1dc` in main's fixups), and the host writes the profile's `fps_target` there on every present where it differs (`hle_fpslock.c`, "target frame rate"). The game then asks for interval 1 itself. On an M4 Pro the battle map holds frame time p50 16.7 ms, p95 17.1 ms, about 2 frames of 300 dropped, in a window. Headless with the found field (2026-11-03, M4 Pro, A every 0.8 s from the title into gameplay): the game sets interval 1 → 2, the host writes 30 → 60, the game sets interval 2 → 1 (`main+0x5d1c8`), p50 16.6-16.7 ms through frame 7200.
- `DM_FPS_TARGET=30` (the settings window's Frame rate) writes 30, menus included, where the game itself chose 60.
- Not measured: game speed at 60 against 30 over the same route (the player saw battles at 60 with nothing reported fast).
- **Current: 120 fps on the Mac when chosen** (120 fps follows the frame step). The present (`main+0x649920`) still asks for interval 1, as 60 / min(60, 120) = 1, and all 60 reads of the target found through the global are floats, so the step takes 0.5. Nothing ties this to a build: the rewriter finds the field in any main, and `fps_max` is not gated. v131072 is the only version tested. The target follows what fits, so frames at 60 step by 1.0 and the game keeps its speed; before that, the same field at a fixed 120 would have run a 70 fps scene at 58%.
  - Speed: from one save on a battle map, the same timed cursor holds (0.3, 0.5 and 1 s, then back) at 120 and 60 stop at the same place on all eight shots: the best match between each pair is a shift of zero pixels (2026-11-04, M6, headless). The user played at 120 and saw the speed as right. The holds are in whole tiles and the rest was judged by eye, so a difference of a few percent would not show.
  - Frame rate: on the map, headless, 107-119 fps with 96-100% of frames at 120 per 1,800 frames (frame time p50 8.3 ms, GPU 5.5 ms, about 840 draws). In the window on the prototype, without the fallback, most of the user's session held 106-117 fps at 600-990 draws, and 65-72 fps where the GPU took 12-13 ms; that stretch would now run at 60. Added lag of 12 ms a frame holds a steady 60 with the target at 60. In a window the host picks the 120 Hz display link by itself (open: the frame rate of this build in a window; the one short run had two other games running on the Mac and measured nothing).
  - Known: `game::telop::ListResultMenuItemBase` (`main+0x17885f8`) adds max(int(step), 1) to a timer each update, 8 times that while an input flag is set, so its In / Out timer runs at double speed at 120. It is a results list's menu item, a matter of looks, and is left as it is (a cut would tie this to the build). Systems that ignore the step altogether would also run fast; none has been seen so far.

- **Current, Android 1.1.1 battle map:** On Adreno 840 with Turnip Gen8 V41,
  FSR 4 HTP (1132×638 to 1920×1080) and a 120 Hz virtual display, four 20 s
  cursor pans from the same corner in A/B/B/A order gave 28.22 game / 56.44
  displayed fps with LSFG 4.0 (2×, 50% flow) and 27.69 / 55.40 with MLFI FG2
  (2×, midpoint B). Median original frame entry to display was 91.2 / 104.6 ms.
  In a matched transition the selection corners faded with LSFG and broke
  into streaks with MLFI. Both [energy sources](../../../android/TESTING.md#soc-power-during-frame-generation)
  returned constant zero for both CPU clusters, GPU and NSP, leaving SoC power unknown.

## Driving it on the Mac

Keyboard in a window: J K U I are A B X Y, WASD the left stick, Shift + arrows the right stick, Z and C are ZL (threat range) and ZR (settings). The work folder has `win.sh` (a window with Metal's HUD, `run/ctl.txt` as `DM_CTL`), `mash.sh <secs> [dir]` (A every 0.8 s, with shots), `rebuild.sh` (a host copy, `build/fewhost`), `shaders.sh`, and `scripts/shdump.py <key> [ops]` for a shader's raw instructions. Pressing A from boot goes through the movie and the dialogue to the first battle map in about 80 s. Serials shift between runs, so read them from a pass dump; `DM_NVN_PASSDUMP_ALL=1` lists every dispatch's bindings.

## Open

- **Android: aborts at start in `sndSetup` (open, [#303](https://git.eden-emu.dev/moceure/BananaNative/issues/303); 0.3.24, Turnip and PurpleVK alike).** `nn::diag abort: Result 0, call site main+0x2b3730` is the game's own: a file wrapper (`main+0x2b36e0`) calls `nn::fs::GetFileSize(&size, [this+8])` (GOT `0x2176560`; the abort is `nn::diag::detail::AbortImpl`, GOT `0x2176520`) on a file the same setup opened with `nn::fs::OpenFile` (`main+0x2b3590`, read mode) a moment before, and aborts when it returns nonzero. Not an audio service. The open did succeed (a failed open leaves through the error path, not the abort), and the host's `GetFileSize` logs every failure except a null handle, so the answer was a null handle (the guest's handle is `fd << 4`, so descriptor 0, or the game's own copy of it, is 0). Why is not proven offline. The host now logs `[RED] fs GetFileSize: null file handle` and `[RED] fs open ... returned descriptor 0`; ask the player for a log of 0.3.40 or later, with `DM_FS=1` (Advanced switches) for the `fs open` lines before the abort. Not phone-checked.
- Nothing past the first map has been played on this build.
- `stage 1 cb4 has no uniform buffer bound`, once a run, with no effect seen.
- MetalFX's jitter sign and DLSS's bias mask are unchecked; the bias mask is only logged. No ghosting has been seen so far.
- An IPA: the 16 GB alias region is over iOS's limit, as for [Splatoon Raiders](../0400380020056000/README.md).
- `dm/games/profile_guess.py` does not recognise the SDK's `Generic` version name.

## Found on this game

- [Android builds omit the FSR depth conversion shader](../../../docs/reference/rendering.md#android-builds-omit-the-fsr-depth-conversion-shader) (resolved, 2026-12-21). On AYN Thor with Turnip 27.0 R3, the opening used reversed depth and upscaled 960×540 to 1920×1080 without a flip. A separate diagnostic run with `DM_VK_FSR3_DEPTH=forward` executed the conversion and the FSR passes. This tests the pipeline, not the image quality of a game with forward depth.
- [Unused FSR 4 GPU pipelines at HTP startup](../../../docs/reference/rendering.md#unused-fsr-4-gpu-pipelines-at-htp-startup-android) during [Vela testing](#vela-0321-on-turnip-gen8-v41).

- [Android code cache after a Monolith frame rate update](../../../docs/reference/packing.md#unrelated-games-rewrite-their-code-after-a-monolith-frame-rate-update) (resolved). Both detectors returned no interval for the 1.1.1 main in its original, 4:3 and 21:9 forms. The packer and launcher accepted the existing keys for all three modules and both variants.

- [FSR 4 NPU history sampling on Android](../../../docs/reference/rendering.md#fsr-4-npu-history-sampling-android) (resolved). See the [title-screen test](#local-android-npu-test).

- [Window formats in NPU-generated frames on Android](../../../docs/reference/rendering.md#window-formats-in-npu-generated-frames-on-android).
- [Frame generation's pacing fed on its own present backlog](../../../docs/reference/frame-rate.md#frame-generations-pacing-fed-on-its-own-present-backlog-android) with fixed 2× NPU interpolation during a camera pan.
- [Uneven midpoint timing at 120 Hz](../../../docs/reference/frame-rate.md#uneven-midpoint-timing-at-120-hz-android) with FG2 at 2×. See the [device comparison](#vela-0280-phase-5-device-results) for the latency cost.
- [Pipeline waits without new pipelines](../../../docs/reference/frame-rate.md#pipeline-waits-without-new-pipelines) during the [phase 5B timing investigation](#vela-0280-phase-5b-device-results). See the [phase 5C measurements](#vela-0280-phase-5c-device-results) for the warmed battle scene.
- [Late original frame handoff with Vela SR](../../../docs/reference/frame-rate.md#late-original-frame-handoff-with-vela-sr-android) in the same battle pan. See the [device results](#vela-0280-phase-5b-device-results) for the remaining turn-related delays.
- [Adaptive NPU scheduling for FG2](../../../docs/reference/frame-rate.md#adaptive-npu-scheduling-for-fg2-android) under [offline evaluation](#vela-0280-phase-6a-5-adaptive-scheduling).
- [FG2 original and prediction order](../../../docs/reference/frame-rate.md#fg2-original-and-prediction-order-android) in the [5D comparison](#vela-0280-phase-5d-response-modes).
- [FG2 low-motion detection](../../../docs/reference/frame-rate.md#fg2-low-motion-detection-android) in the [6B device comparison](#vela-0280-phase-6b-low-motion).

- [Prepare retains Python tool globals between steps](../../../docs/reference/packing.md#prepare-retains-python-tool-globals-between-steps-android). After the full shader build on a Thor, Android reported about 2.3 GiB of swap for the idle packer. How much belonged to Python cycles remains open.

- [The Switch 2's order inside a GOB](../../../docs/reference/nvn-objects.md#the-switch-2s-order-inside-a-gob): its native SDK 22.2.0 driver confirms the owning-device layout flag; its main initializes device flags `0x400` (offline evidence, not a gameplay retest).
- [Scaled shared memory addresses](../../../docs/reference/shaders.md#scaled-shared-memory-addresses) and IMAD.HI adds a register pair, and IMAD.X its carry: the dark map.
- Pending clears land before a compute dispatch: battles and scene changes blown white.
- NVN2 compute reads its workgroup counts at c0 + 4.
- Texture handles of SDK 22's Ampere code: white units.
- A table of handles past the array's length: black characters.
- Reads of a handle table marked through a null address: 4 fps at Alcineus Bridge on an M1 Pro.
- `[[primitive_id]]` in a specialized Metal 4 pipeline: the dot lattice over the ground.
- NVN2's DLSS on MetalFX.
- Bindless shaders taken as depth readers: the battle maps' decals split the G-buffer pass about 31 times a frame.
- [System applets opened by `Show…` calls](../../../docs/reference/services.md#system-applets-opened-by-show-calls): a null read in `nn::applet::CreateLibraryApplet` at the title about 100 s in, the strap guide overload with a `StrapGuideArg`.
- A target frame rate the game steps by: gameplay at 60 fps.
- 120 fps follows the frame step.
- AV1 movies through SDK 22's decoder.
- [The Joy-Con mouse pointer](../../../docs/reference/services.md#the-joy-con-mouse-pointer) and The display's largest buffer.
- The output device notification under its SDK 21 and 22 name: an abort at start without it.
- [The app closes at launch with an OutOfMemoryError in `Nx.open`](../../../docs/reference/packing.md#the-app-closes-at-launch-with-an-outofmemoryerror-in-nxopen-android-nx-games): its `.nx` holds the largest Manifest here, 30 MB (resolved).
- [An SDK 21 Switch 2 game with a 4.5 GB alias region](../../../docs/reference/memory.md#an-sdk-21-switch-2-game-with-a-45-gb-alias-region): SDK 22's node area.
- The title screen's hand-over to the opening demo finalizes a program its queue still has bound: Finalized programs leave every queue's bindings (resolved).
- [The present's scaling of the window to the screen](../../../docs/reference/frame-rate.md#the-presents-scaling-of-the-window-to-the-screen-one-pass-or-the-displays-own-scaler): FSR 1 at the present on every image, generated frames included; the Screen scaling row (Bicubic, SGSR 1, Device).
- [An update's code beside another release's RomFS](../../../docs/reference/packing.md#an-updates-code-beside-another-releases-romfs-a-null-read-at-the-first-game-frame-forgejo-417): #417, `base/romfs` under 131072's code at the first game frame; the profile's `romfs_check` on `Fs.bin.zst` now refuses another release (likely cause, not proven).
- [A skipped compute dispatch of work the game does once stays undone](../../../docs/reference/rendering.md#a-skipped-compute-dispatch-of-work-the-game-does-once-stays-undone-android): a black sky in the first dialogue after the opening on a cold start (Thor, Turnip T30), right after a restart.
- [A code update of a pack with an older library forced the whole shader build](../../../docs/reference/shaders.md#a-code-update-of-a-pack-with-an-older-library-forced-the-whole-shader-build-android): the launcher offered only 16,888 shaders for a code update (resolved, not run on a phone yet).
- [Pending-write lookups on every uniform-word read in Vulkan replay](../../../docs/reference/rendering.md#pending-write-lookups-on-every-uniform-word-read-in-vulkan-replay-android): 2,235 draws spent 5.2-5.4 us a draw in `sets: walk` scanning `g_gw` under `g_tmu`; the sorted pending-write interval set cuts `sets: walk` to 2.1 us a draw and replay recording from 35-36 ms to 29.8 ms on Adreno 840.
- [Repeated uniform reads for combined texture handles](../../../docs/reference/rendering.md#repeated-uniform-reads-for-combined-texture-handles-android) in the binding test for the uniform cube-map array.
- [Repeated work in dispatch and push descriptor recording](../../../docs/reference/rendering.md#repeated-work-in-dispatch-and-push-descriptor-recording-android) in the [battle pan](#vela-0280-phase-6a-4-replay-device-results).

## Android

- **Playable** (`readiness.tsv`): on the OnePlus Pad 3 the game was played from the intro through many battles to the hub area Dagsion with no significant issue, on Turnip Gen8 V39 and on the stock driver. On the AYN Thor (Adreno 740) pick Turnip (below). The profile is the Mac's, with `fps_target 30` (the game's own gameplay rate, menus included; the in-game panel's cap picks 60) and no `fps_max`, plus three Android keys: `dlss_standin 1`, `subgroup_one_lane 35d12d6f98fa05e2` and `av1_decoder dav1d` ([`dm/games/README.md`](../README.md)).
- The display's largest buffer answers the 1080p screen in handheld mode (`hle_vi.c`), so the game picks its 1080p output. Docked it renders 1024x576 and DLSS takes it to 2048x1152; handheld (`DM_OPMODE=0`) 960x540 to 1920x1080. The game takes its render size from its own resolution tables, not from DLSS's optimal settings: an answer of 1366x768 left it at 1024x576. Its window textures are 3840x2160 in both modes; it presents a crop of them (`WindowCrop 0,0 2048x1152` docked, `1920x1080` handheld).
- **Resolution, upscaling and graphics quality** (profile keys `render_cfg` and `render_quality`, `hle_render.c`; in the launcher's Game settings and in-game panel, three rows instead of Game resolution: **Resolution** 1440p (heavy), 1152p (original docked), 1080p (the default) and 720p; **Upscaling quality** Native (heavy) 100 %, Quality 67 %, Balanced 59 %, Performance 50 % (the default) and Ultra performance 33 %; **Graphics quality** Quality or Performance (the default). An older Game resolution of Docked (1152p) or Original reads as 1152p, Performance upscaling and Quality graphics, and an older 540p or 480p as 720p. All three change while the game runs (the game makes its render targets again for the other family at the next notification 31). One line, "This change will apply on game restart.", shows only when a pick needs another render target pool than the game loaded (below)): the game builds six render configurations (slots main `+0x223e0b0`; output +0, render +8; C0 2560x1440 / 1280x720 to C5 1280x720 / 640x360) and picks one by the performance mode (Boost: the docked family, its shadows and level of detail; Normal: the handheld one), the graphics scale and the display's largest buffer, at start and on each notification 31 (main `+0x1818600`). The host writes the output (`DM_WINDOW_SIZE`: 1280x720 and up, `original` = 2048x1152, unset 1920x1080) and the render size (`DM_RENDER_PCT` 33 / 50 / 59 / 67 / 100 %, unset 50; 100 is the output itself, which the game takes as DLAA, method 2) into all six in `oe::GetPerformanceMode`, answers Boost for `DM_GFX_QUALITY=quality` and Normal for `performance` (the default), and answers the largest buffer that holds the output (the game cuts a larger output, `+0x6498ac`), at least 2560x1440 under quality and 1920x1080 under performance. The operation mode stays handheld (`op_mode handheld`: the game reads it only for its controller check and its sound mix) and the graphics scale 0. Render sizes above C0's 1280x720 are scaled down to it (`max_render`) while the game's render target pool keeps its own 1008 MiB (`DM_NVN_POOLS=1` logs each pool's high-water mark; 2560x1440 / 1706x960 quality reached 1002.9 MiB in a light scene). The loader sizes the pool at start for the setting the game starts with (profile key `rt_pool`: the size is one `movz` at main `+0x646f88`, checked against `52a7e009` before the write): 1008 MiB while the render size is at most 1280x720 and the output below 1440 lines; 1536 MiB, with render sizes up to 1920x1080, for a 1440 output or a larger render size; 2048 MiB, with render sizes up to 2560x1440, above 1920x1080 (1440p or 1152p at 100 %). A device of more than 12 GB gets 1536 MiB at least. `DM_RT_POOL_MB=<MiB>` sets the pool on any device (0 the game's own), and the cap follows the size written. One `[res] render-target pool …` line at start. A change while the game runs that needs a larger pool than the start's is clamped to the start's cap until the next start (one `[res] … applies in full at the next start` line). With no switch set it is the game's own handheld configuration, 960x540 to 1920x1080. One `[res] …` line per applied setting. The in-game panel (`Native.renderSet`, `hle_render.c` `nxhost_render_set`) and the `DM_OE_SCRIPT` keys `outh` / `rscale` / `quality` change it while the game runs (written at the next notification 31); the DLSS stand-in makes its images again at the new size (`vka_dlss.c` `wimg_get`, its history starts again).
- **Low-RAM mode**: on devices with 12 GB of RAM or less, the game uses less memory (smaller caches). To turn this off, or to turn it on with more RAM, put `DM_VK_LOW_RAM=0` or `=1` in Extra environment (a game's ⋯ Manage › Game settings).

### Tested devices

| Device | GPU | Driver | Status |
|---|---|---|---|
| OnePlus Pad 3 | Adreno 830 | Qualcomm 512.800.77 (stock) | **Plays.** Dungeon at 30 fps: 1 frame dropped in 14,400, 4 in 49,200 with the Upscaler switched live; GPU about 14.5 ms. Characters correct. Movies below |
| OnePlus Pad 3 | Adreno 830 | Turnip Gen8 V39 | **Plays.** Played from the intro through many battles to Dagsion. Battle map at 30 fps, GPU about 15 ms. Characters correct |
| AYN Thor | Adreno 740 | **Turnip "T30" (purple-turnip, Mesa 26.3.0-devel)**, recommended | **Plays.** Dungeon at 29-30 fps: 0 dropped in 900 frames in each of two runs, GPU 19.3 ms docked, footprint 3.73-3.76 GB, MemAvailable at least 3.3 GB. Characters lit correctly. Movies: MV00_00 at 30 fps, 0 dropped in 3,300 frames; NR14_00 at about 30 fps, 0 dropped in 1,800 |
| AYN Thor | Adreno 740 | Turnip Gen8 V39 (an A8xx build that runs on the 740) | **Plays.** Dungeon at 30 fps: 0 dropped in 900 frames, GPU 28.8 ms docked, 24.2 ms handheld. Characters correct |
| AYN Thor | Adreno 740 | Qualcomm 512.676.53 (stock) | Runs, with faults: characters and some foliage are lit dark, the dungeon runs at about 25 fps (GPU 36 ms, command recording 26.6 ms). Movies on dav1d: MV00_00 at 30 fps, 1 dropped in 3,300; NR14_00 at 30 fps, 0 dropped in 1,500 |
| AYN Thor | Adreno 740 | Qualcomm v863.1 (Vulkan 1.3.295) | Not recommended: characters correct, but full-screen tile corruption from time to time, and the footprint grows from 3.4 to 5.5 GB. Dungeon 28.2 fps |

- Memory: on the Pad 3 the dungeon takes PSS 3.72-3.78 GB, and MemAvailable falls by 5.25 GB from launch. On the Thor on Turnip Gen8 V39: a footprint of 3.75 GB with MemAvailable at least 3.3 GB; PSS 3.94-3.97 GB on the stock driver, where the driver's own memory (below) is not counted in it.
- Memory on a device of 12 GB or less (MemTotal up to 12 GiB; the AYN Thor has 11 GiB): the profile's low-RAM keys place memory pools of 256 MiB or more by parts (`low_ram_place_part_mb 256`; 1024 elsewhere) and hold the texture cache at 1024 MiB at most, on top of the limit it measures (`low_ram_img_cache_max_mb 1024`). On the Thor on Turnip "T30" the same values as switches (`DM_VK_PLACE_PART_MB=256`, `DM_VK_IMG_LIMIT_MB=1024`) took placed memory from 887 to 553 MiB, and the cache held at 1024 MiB with 6 prunes at 30 fps. The log line `low-RAM profile keys apply` (or `do not apply`) says which; `DM_VK_LOW_RAM=0` turns them off, `=1` applies them on any device. The Pad 3 (16 GB) does not take them.
- The same devices are also told a smaller memory total: GetInfo TotalMemorySize reports 5632 MiB instead of the 9216 MiB pool (`low_ram_app_pool_mb 5632`), and the pool, the map limit and SetHeapSize stay 9216 MiB. The game's SDK sizes its cache of freed pages from the total it reads at startup, and it otherwise keeps those pages mapped (no unmaps in a whole session). On the Thor, after the long title sequence and a Continue into a battle, the alias region held about 4.65 GB against 5.54-6.26 GB, at 30 fps; the low-memory killer stopped the game in 0 of 4 such runs against 3 of 3 with the full total. The log line `[mem] reported total 5.50 GB, application pool 9.00 GB` says it applies; a memory read with used memory within 64 MiB of the reported total lifts it to the pool (`[mem] reported total lifted`).
- The Pad 3's panel ran at 50 Hz in some 30 fps sessions, holding frames for 20 or 40 ms (on-screen p99 39.94 ms), and at 60 Hz in others (33.33 ms); what picks 50 Hz is not known. At 60 fps (`DM_FPS_TARGET=60`) the Pad 3 runs the game (GPU busy p50 14.4 ms with GSR 2, 13.7 ms with FSR 1) but reached 93-96 °C on the GPU within 3 minutes, and a 50 Hz panel shows only about 40 frames a second, so 30 stays the profile's rate.
- Recommended settings (current, 2026-11-12): from the table above and [Rendering fixes](#rendering-fixes) (the stock driver before 512.800 stays not recommended for play), the profile's `recommend` row ([Recommended settings](../README.md#recommended-settings)) recommends an installed Turnip (driver ID 18) when the phone's own driver is Qualcomm's before 512.800 (driver ID 8, `driverVersion` 512.x below 800: the host's own `qcom_old` rule in `vka_dev.c`). A Turnip counts once the readiness check has seen it (one start with it, or the Readiness check screen while it is picked); not yet checked on a phone. A second row recommends FSR 3.1 as the Upscaler on every phone (`any`), for its picture against GSR 2, measured in #151 (see [DLSS on a stand-in](#dlss-on-a-stand-in), with its cost); a player's own Upscaler choice is kept.
- Native FG and the battle cursor: the cursor (diamond and glow) is an additive 3D draw without depth or motion vectors, so with the camera following it in a fast pan the engine warped it with the floor and generated frames lost the diamond or showed two half glows. The profile's `fg_feature stfix` keeps it (the static pass's screen-fixed overlay rule, [the reference](../../../docs/reference/frame-generation.md#the-battle-cursor-vanishes-or-doubles-in-generated-frames)). Open: the cursor over a wall or a rock.
- Native FG and an upscaler change while it runs (open): after a switch of the Upscaler in the in-game panel (FSR 3.1 to SGSR, or back) with Native FG on, the battle's frame time stays unstable until the game restarts; the cause is not found, and the menu then shows "Restart the game for the best frame generation stability." ([the reference](../../../docs/reference/frame-generation.md#limits)).
- Known on the stock 512.676 (open): the cause of the dark characters and foliage is not found. Ruled out by A/B: the light grid's compute shader and the integer view of its 3D image (`DM_VK_TEX_RETYPE=0`, `DM_VK_IMG_RETYPE=0`).

### Native FG with FSR 4 on X9U

**Verified 2026-12-16.** Version 1.1.1 ran on the SM8850 with a 1920×1080 virtual display and a separate copy of the battle save per run. The [Android build](../../../android/README.md#build-the-apk) included both shader sets. On Turnip v27.0.0-R3 and in a short system Adreno driver check, Native FG passed the image atomic self-test, received the 640×360 depth and motion vectors, and captured the 1280×720 pre-UI picture and UI layer. GPU timings showed the cut guard, splat, fill, UI flow and resolve passes. FSR 4 upscaled 640×360 to 1280×720 on the HTP. Neither run fell back to LSFG.

On Turnip, the first 900 frame pairs sent 874 through motion interpolation and repeated 26 for missing motion data. The cut guard separately requested 74 repeats in its first 900 checks. Those counters cover different sets of pairs. In the 20 seconds from the first scripted stick movement, Vulkan reported 600 original slots and 600 intermediate slots with distinct presentation timestamps. An intermediate slot can repeat a game frame. This measures presentation cadence, not the number of unique pictures.

### DLSS on a stand-in

NVN2's DLSS is recorded as `OP_DLSS` (`hle_nvn.c`, "NVN2's DLSS"). Vulkan has no counterpart of the network, so the replay writes the evaluation's output texture with an upscaler of its own (`dm/gfx/vk_android/vka_dlss.c`, picked in `vka_exec.c` `dlss_eval`). Without one the evaluation was dropped, the output never written, and the 3D picture black.

- **GSR 2** (`DM_VK_DLSS=3`, the default): Snapdragon Game Super Resolution 2, the 3-pass version (convert, activate, upscale; Qualcomm's shaders under the BSD 3-Clause licence in [`dm/gfx/vk_android/gsr2/LICENSE`](../../gfx/vk_android/gsr2/LICENSE)), then RCAS. Its history accumulation does the temporal anti-aliasing DLSS did. The default tune, m2, cuts the ghosting of the earlier one: each output pixel takes the motion of its nearest render texel instead of a bilinear one, history is rejected where the motion changes from the last frame (velocity rejection at half strength), the history box shrinks further on moving pixels, and the box of still pixels is capped at 4 (20 upstream). On the Pad 3 it costs 1.76 ms of GPU a frame (m1 1.75 ms, c4 1.79 ms).
- **FSR 1** (`DM_VK_DLSS=2`): EASU and RCAS on the tonemapped input. The game jitters every frame (Halton(2,3), ±0.5 input pixels), which a spatial upscaler shows as crawling edges, so EASU's sampling moves with the frame's jitter (`DM_VK_DLSS_UNJITTER`, default 1); this cuts still-edge crawl by 15-30 %, not to zero. 1.30 ms on the Pad 3. RCAS strength `DM_VK_DLSS_SHARP` (0..100, default 15).
- **Bilinear** (`DM_VK_DLSS=1`): a blit. 0.08 ms.
- **FSR 3.1** (`DM_VK_DLSS=4`, `vka_fsr3.c`): recommended for this game (the profile's `recommend any upscaler=fsr3` row). Against GSR 2 (c2), per #151: it keeps finer detail (the planks and railing in Dagsion, the same scene), and it has about 30-40 % less unexplained flicker in camera pans and dashes; still-edge flicker equals GSR 2's at the default sharpness 0.5. The cost is more GPU time: about 2 ms on Turnip, and about 34 against 26 ms on an older stock driver (#151); about 3 ms on the Pad 3's stock 512.800. It runs on Turnip and on Qualcomm's own driver (the Pad 3 on Turnip Gen8 V39 and on the stock 512.800; the Thor on Turnip T30), switches live from the in-game panel, and with frame generation on its frames are clean wherever GSR 2's are (the Thor on T30, 30 to 60 fps; the Pad 3 on the stock driver).
- **GSR 2 black after dialogue scenes (fixed in the tree, 2026-12-12):** returning from dialogue close-ups to the exploration field left the whole 3D picture black (UI and minimap intact) on GSR 2 only, until the game restarted; Bilinear, FSR 1 and FSR 3.1 of the same frames were correct. Cause: one NaN texel in a dialogue frame poisoned GSR 2's history permanently ([the reference](../../../docs/reference/rendering.md#gsr-2s-history-stayed-black-after-one-nan-texel-android)). The 0.3.54 host on the phone predates the fix; FSR 3.1 or Bilinear avoids it there.

The stand-in reads the colour and writes the output by their textures' own formats, sRGB decoded and encoded ([The DLSS stand-in ignored sRGB textures](../../../docs/reference/rendering.md#the-dlss-stand-in-ignored-srgb-textures-android), found on Star Fox). Every mode drew this game right before that change, which with sRGB on either side could not have been, so its colour and output are not sRGB and its picture stays as it was (the new `DLSS stand-in: colour NVN format` log line will show it).

With `dlss_standin 1` the launcher's Upscaler row (a game's ⋯ Manage › Game settings, and live in the in-game panel's Performance tab) offers the stand-in's modes in place of the generic choices, with its sliders beside it (`DlssTune.java`, `GameUpscaler.java`, `GameSettings.java`):

| Row | Choices | Default | Lever |
|---|---|---|---|
| Upscaler | GSR 2 (smooth images) / FSR 1 (sharp, fast) / Bilinear (fastest, softest) / FSR 3.1 (sharp, steady) | FSR 3.1, recommended by the profile (GSR 2 without the row) | `DM_VK_DLSS` 3 / 2 / 1 / 4 |
| Motion clarity (GSR 2 only) | Steadiest / Steady / Balanced / Clear / Clearest (may flicker in combat): steps c0..c4, more history on the left (steadier, more ghosting), less ghosting on the right | Balanced (c2 = tune m2) | `DM_VK_GSR2_CLARITY` 0..4; `DM_VK_GSR2_TUNE` forces a row (0 = m1) |
| Temporal sharpness (GSR 2) / FSR sharpness (FSR 1) | Off, 5, 10 … 30 | 15 | `DM_VK_DLSS_SHARP` (the host takes 0..100) |

The stand-in's output then reaches the screen through the present's own scaling, which the game's **Screen scaling** row picks (Nearest neighbor, Bilinear, Bicubic, FSR 1, SGSR 1, Device: `DM_VK_PRESENT_SCALE`, [the present's scaling](../../../docs/reference/frame-rate.md#the-presents-scaling-of-the-window-to-the-screen-one-pass-or-the-displays-own-scaler)); unset, it follows the main screen's (or an earlier per-game) Upscaler choice: SGSR 1 (the default) gives SGSR 1 (`DM_VK_PRESENT_SCALE=sgsr1`; FSR 1 until the present had an SGSR 1 pass), FSR 1 FSR 1 (`DM_VK_FSR=1`), Bilinear and Native bilinear, Nearest neighbor nearest (`DM_VK_PRESENT_NEAREST=1`); no `DM_VK_NDSR` line is sent for the game. On the OnePlus Pad 3 the present scales 2048x1152 to 3392x1908 on every image, generated frames included; FSR 1 there costs about 21 M operations and 94 MB per image against about 6.5 M and 26 MB for Bicubic or SGSR 1 and a 2048x1152 copy for Device (estimates); measured with frame generation on, Device saves 3.1 ± 0.4 W against FSR 1, and SGSR 1 a few watts too. Every one is read live (the stand-in's at every evaluation, the screen's at every present), so the panel changes the picture at once. The tune's other fields have diagnostic levers (`DM_VK_GSR2_VREJ`, `_VLO`, `_VK`, `_SFCAP`, `_MVNEAR`, `_BOXMOTW`, `_BSMOV`; `docs/env_switches.tsv`).

### Local Android NPU test

The optional SM8850 / HTP v81 test build offers FSR 4 for this game's `dlss_standin 1` and marks MLFI 2× as tested for its `vela_fg 1` profile. Enabling interpolation is a player setting. On an OPPO PMA110 with Turnip v27.0.0-R3, the 960×540 to 1920×1080 FSR 4 path reached the 30 fps game target in the hub, with a median HTP graph time of 11.9 ms.

**Resolved (NPU presentation timing).** In the original camera pan the panel ran at 60.3 Hz for FSR 3.1 + MLFI (16–17 game fps) and 120.6 Hz for FSR 4 + MLFI (30 fps). FSR 3.1 + LSFG also reached 30 game / 60 submitted fps at 120.6 Hz. Repeating the 34-second pan from the same save, FSR 3.1 + MLFI on the old build also reached 30 game fps at 120.6 Hz. At 60.3 Hz, alternating the NPU presentation policy within the same process took FSR 3.1 from 30.1 to 19.9 and back to 30.0 game fps. MLFI inference stayed at 9.7 ms.

In six consecutive runs (the test build still logged each generated presentation) at 60.3 Hz with the fixed policy, FSR 3.1 + MLFI averaged 29.3–29.5 game fps per run and FSR 4 + MLFI 27.8–28.1. At a median GPU busy time of 21–22 ms, SurfaceFlinger showed 49–52 distinct presentations per second for the former and about 28 for the latter. The compositor assigned multiple submitted images the same presentation timestamp. Game and submission rates alone therefore overstate screen delivery in these conditions.

Four 1080p runs with per-frame diagnostics removed started below 38 °C skin and 40 °C battery temperature. During the pan, FSR 3.1 + MLFI reached 30.0 game fps and 60.0 distinct presentations per second. FSR 4 + MLFI reached 30.0 and 59.8–59.9 respectively.

**Resolved (NPU 2× frame colors).** On an OPPO PMA110 with Turnip v32 and the 1.1.1 hub save, the window used RGBA8 pixels in A2B10G10R10 storage. In an eight-second recording at 1280×720 with FSR 4, disabling the window-format read reproduced purple noise on 240 of 480 frames. The corrected path had zero purple frames out of 482 and LSFG 2× had zero out of 479. Over three unrecorded 20-second pans per mode at a fixed orientation, NPU 2× averaged 29.97–30.07 game frames and 60.07–60.18 distinct presentations per second per run. LSFG 2× averaged 30.00–30.03 and 60.00–60.01 respectively. In a fourth NPU run the surface rotated during the pan and the swapchain was rebuilt. Actual presentations dipped to 51 in one second and averaged 59.30 over the sample. See [window formats in NPU-generated frames](../../../docs/reference/rendering.md#window-formats-in-npu-generated-frames-on-android).

**Package 40 interpolation on Android.** On the PMA110 with Mainline Turnip v32, Fire Emblem 1.1.1 used the existing FSR 4 path from 640×360 to 1280×720. The original right-stick script reached a dialogue that held the map still. For the moving-map comparison, each launch loaded a copy of the same save, advanced the dialogue and swept the map cursor horizontally in alternating directions for 20 seconds. The local build offered MLFI FG2 Fast (192×112), RIFE 4.15 Lite Quality (288×160) and LSFG 2×. The older 320×180 MLFI graph and its matching shaders were loaded separately for comparison. Across two unrecorded sweeps per engine, the game averaged 29.97–30.03 fps and SurfaceFlinger recorded 60.01–60.12 distinct presentations per second. The p99 presentation interval was 16.59 ms in each run, with occasional longer intervals. In one sweep per engine, median HTP graph execution took 8.98 ms for FG2, 11.14 ms for RIFE and 13.13 ms for the older MLFI. LSFG's timestamped GPU pass took 0.70 ms. Skin temperature rose 0.30–0.46 °C during each 20-second sweep on USB power. The NPU build uses Vela's 480×270 perceptual luma images for flow refinement. In the map recordings FG2 and RIFE weakened the moving white selection corners on some frames. LSFG showed a translucent second outline.

**Five-model local build (Package 40).** Each run used the same 1.1.1 save copy, alternating map sweep, Turnip v32 and FSR 4 at 640×360 to 1280×720. The launcher remembers a model per engine in both the defaults and game settings. MLFI defaults to FG2 Fast and RIFE to 4.15 Lite Quality. Each midpoint uses the selected output size.

| Engine and inference input | Median graph or GPU pass (ms) | Game fps | Distinct presentations/s | p99 present interval (ms) |
|---|---:|---:|---:|---:|
| MLFI FG2 Fast, 192×112 | 8.95 | 30.00 | 60.04 | 16.59 |
| MLFI Fused, 320×180 | 27.01 | 29.60 | 59.19 | 33.17 |
| RIFE Ultra Fast, 224×128 | 6.69 | 30.03 | 60.10 | 16.59 |
| RIFE Fast, 256×160 | 9.26 | 30.03 | 59.97 | 16.59 |
| RIFE Quality, 288×160 | 11.14 | 30.03 | 60.03 | 16.59 |
| LSFG 2×, 50% motion estimation | 0.70 (GPU) | 30.03 | 60.10 | 16.59 |

With the native libraries and model assets used in the final APK, a single session switched from LSFG through all five models and back through LSFG, RIFE Fast and LSFG. Loading each NPU graph took 67–195 ms from application of the control. All engines resumed generating frames. No black or predominantly purple map center appeared in 2,075 captured frames during switching.

The first eight seconds of each 20-second sweep were recorded. In a repeat without recording, Fused reached 29.50/58.95 with a 27.04 ms median graph and a 33.18 ms p99 presentation interval. Terrain colors held across the recordings. The moving targeting brackets lost detail in some NPU midpoints and showed a doubled edge with LSFG. Skin temperature increased by 0.04–0.28 °C during the recorded sweeps. The runs began at different temperatures and are too short to rank sustained heat.

**Output and quality presets.** The optional Vela build takes the same four output sizes and five render percentages as FSR 3.1. Native, Quality, Balanced and Performance share FSR 4.1.1's standard network. Ultra performance uses its own weights. At 720p and 1080p the matching HTP graphs run directly. At 1440p the standard network runs the v81 1440p graph. The original 1152p output and 1440p Ultra performance use overlapping neural feature tiles. Motion vectors, temporal history and final reconstruction cover the whole output. MLFI keeps its motion model's input size and synthesizes the midpoint at the selected output size. A resolution change starts a new interpolation pair.

**Package 40 FSR 4 on SM8850.** On Turnip v32, the same 20-second map sweep on 1.1.1 ran at 640×360 to 1280×720 with RIFE Ultra Fast 2×. Replacing the previous Vulkan provider and Package 37 HTP graphs with the v0.25.1 provider and Package 40 graphs gave the following results. Each graph median uses five samples taken during the sweep.

| FSR 4 build | SR graph median (ms) | Game FPS | Presented FPS | Present p99 (ms) |
|---|---:|---:|---:|---:|
| Previous | 3.87 | 30.07 | 60.09 | 16.59 |
| Package 40 | 4.05 | 30.03 | 60.16 | 16.59 |

The updated run started the sweep with a warmer battery (36.7 °C versus 36.2 °C). Both clips retained normal terrain colors. The thin selection brackets still showed breaks in some intermediate frames with RIFE Ultra Fast.

With frame generation off, Turnip ran the HTP graph at all five render scales for each of the 720p, 1080p, original 1152p and 1440p outputs. The system Adreno driver also ran the 640×360 to 1280×720 graph in a separate launch.

**Title-screen stair shimmer (resolved).** On the X9U with Turnip v32, the 1.1.1 title screen ran at 640×360 to 1280×720 with frame generation off. Recordings started at game frame 165. On the same stair crop, the mean absolute grayscale change between consecutive frames (0–255) was 16.86 with the original FSR 4 constants, 4.61 with only the history texture extent corrected, and 4.35 with FSR 3.1.

With Android FSR 4's mild vertical current-frame filter (K2 Y tap spacing ×0.70, adaptive history), two Turnip v32 runs measured 0.067 vertical high-frequency RMS pixels on the recorded stairs, down from 0.082 with the corrected history extent alone. FSR 3.1 measured 0.048–0.054 on the same 96-frame crop. Across horizontal step edges the mean absolute luma gradient was 13.90 for FSR 4 and 13.40 for FSR 3.1 (8-bit recording). During the alternating battle-map pan, the tracked market's vertical residual was 0.109–0.122 pixels with FSR 4 and 0.145–0.175 with FSR 3.1. Against a native 720p reference at matched camera positions and speeds, the market edges showed no repeatable increase in trailing versus leading image residue with FSR 4. These measurements cover the low-resolution inputs and scenes above.

**Character disocclusion (1.1.1).** On the X9U with Turnip v32 and frame generation off, each upscaler replayed the same save and battle inputs three times at 640×360 to 1280×720. Ten matched overhead poses showed the ground emerging behind a moving unit. For each pose, the 90th percentile of residual darkening on newly visible ground was measured against a native 720p replay, corrected for nearby visible ground and expressed as a percentage of the previous character-to-ground contrast. On the first, second and third exposed frames, the medians across poses and runs were 8.6%, 8.3% and 8.6% for FSR 3.1, and 7.4%, 7.3% and 7.7% for FSR 4. Two native replays measured 9.1%, 7.9% and 6.9% by the same method.

The close-up dodge animation varied between replays. One FSR 3.1 / FSR 4 pair followed the same animation throughout the sampled attack. On the first exposed frame, the median paired difference favored FSR 4 by 0.14 percentage points on the floor (39 poses) and 0.42 points within 2–8 recording pixels of the dark silhouette (33 poses). The clips show a small measured difference on this action, with no clear visible reduction in character trails.

### Vela 0.28.0 device comparison

**Phase 3B, 2026-12-16.** On SM8850 / HTP v81, the Phase 3B debug build ran 1.1.1 on a 1280×720 virtual display with FSR 4 from 640×360 and 2× frame generation capped at 30 game FPS and 60 output FPS. Each launch used a fresh copy of one battle save. Alternate full left and right stick holds every 1.5 s. The [four plans](../../../android/VELA_TODO.md) ran with both RIFE Ultra Fast and MLFI Fused. Rates below are game FPS / SurfaceFlinger presentations per second for the game layer.

| Driver and preset | Serial 4/4 | A, concurrent 4/4 | B, concurrent 4/2 | C, serial 4/2 |
|---|---:|---:|---:|---:|
| Turnip v32, Ultra Fast | 30.0 / 60.0 | 30.0 / 60.1 | 30.1 / 60.0 | 30.0 / 60.1 |
| System, Ultra Fast | 29.9 / 60.1 | 30.0 / 60.0 | 29.9 / 59.8 | 30.1 / 60.1 |
| Turnip v32, Fused | 30.0 / 60.0 | 30.0 / 60.0 | 26.4 / 52.8 | 25.5 / 51.0 |
| System, Fused | 27.7 / 55.4 | 27.8 / 55.5 | 20.4 / 41.0 | 20.4 / 40.7 |

Fused took 19.4–20.6 ms per FG graph with four HVX threads and 31.6–32.7 ms with two. Across 34 complete sweeps including repeats and forced legacy runs, all requested plans took effect. Complete 120-input summaries generated 12,480 of 12,480 eligible pairs without a busy skip, cut, execution rejection or FG error. One display disconnect and two temperature stops interrupted other sweeps. Their incomplete windows were excluded. An audio stream restarted during the system Fused run. Reported panel rates varied between 60, 90 and 120 Hz across sessions. Initial temperatures differed. USB power and zero GPU and NSP rail counters precluded an energy comparison.

**Flow quality.** A separate diagnostic build captured 41 consecutive game frames in device memory per driver. With B, each path and preset reconstructed the same 20 held-out odd frames from the even frames on that driver. This tests 15 to 30 FPS motion on 30 FPS input. Compared with the legacy decoder, native flow raised full-frame RGB mean absolute error by 2.21% on Turnip and 2.20% on the system driver for Fast, and by 2.95% and 2.48% for Ultra Fast. Legacy had lower error on 76 of those 80 comparisons. Edge Snap changed the other presets by less than 0.16%. Both paths showed occasional split targeting brackets on the recording.

**Idle and cuts.** In the same diagnostic runs, 120/120 exact repeats skipped inference, 100/100 resumptions, slow moves and small HUD changes generated a midpoint, and 140/140 high-contrast horizontal pans avoided false cuts. In live play, the map, battle overlay, title, main menu and continue dialog kept animating without input.

**Phase 3B cut failure.** For texture to white, white to black and black to checkerboard, RIFE detected 36/36 hard cuts and MLFI detected 0/24 across both drivers and paths. Fast pans and hard cuts produced the same peak `mean_dy` before flow decoding, 0.0927124 on FG2 and 0.0932007 on Fused. Both fall below 0.22. The 140 readings per MLFI preset fit an 8-bit grid after FP16 rounding, consistent with saturation. The internal encoding remains unverified.

### Vela 0.28.0 Phase 3D device results

**Current, 2026-12-16.** The 3D build repeated the 1.1.1 battle test above. Turnip v27.0.0-R3 (Mesa `c5ef4bdfab`) was the original driver. Mainline v32 (`9c7e022677`) provided the 3B comparison. The system driver ran the short replay only. The virtual display reported approximately 120.57 Hz in the Turnip traces. The following rates use SurfaceFlinger with tracing off. Original latency is the median from the last game submission to presentation of that original image in a separate traced window.

| R3 preset | Active plan | Display FPS | Display 1% low | FG graph (ms) | Original latency (ms) |
|---|---|---:|---:|---:|---:|
| Off | — | 30.01 | 24.11 | — | 44.00 |
| MLFI Fused | A | 59.97 | 34.45 | 19.40 | 53.14 |
| MLFI FG2 | B | 60.05 | 37.09 | 11.20 | 44.14 |
| RIFE Ultra Fast | B | 59.97 | 37.09 | 8.47 | 42.50 |

**Scheduling.** Auto selected A for Fused and B for the other four presets on R3. The two Turnip sweeps generated 5,040/5,040 eligible pairs in complete 120-input summaries after discarding the first summary of each window. No busy skip, FG error or rejection occurred. In a separate diagnostic build, two simulated concurrent rejections exercised B → C and A → serial 4/4. Reselecting Auto on FG2 restored B. These checks used live host controls.

**MLFI cuts resolved.** The activity pass measured the difference before inference. All 24 previously failing cases on v32 and the system driver copied the current RGB values, skipped FG inference and cleared history. All 56 corresponding MLFI pans generated a midpoint. The expanded replay used five presets and three flow settings on the R3 map and battle information view, plus the v32 and system maps. Across 2,580 checks, all 72 MLFI and 108 RIFE cuts passed, 420 pans avoided false cuts, 360 exact holds skipped inference and all 300 wake, slow-motion and small HUD changes generated an image. The remaining checks covered 120 resets and 1,200 game pairs.

**Flow quality.** Each replay used plan B and the same 20 withheld frames per preset across the three settings. On R3, native flow raised mean absolute RGB error over v0.28.0's 480×270 decoder by 2.60% on the map and 2.27% on the battle information view for Fast, and by 2.61% and 2.54% for Ultra Fast. Edge Snap reduced Quality error by 0.13% and 0.12%. This measures reconstruction at 15 → 30 FPS. Fixed-text stability during 30 → 60 FPS play needs a separate test.

**Presentation timing open.** In six R3 windows with FG enabled, all 4,400 images had presentation feedback and calibrated present GPU end times. Of 228 intervals over 2.5 refreshes, 211 ran from an original to a generated image. In 59 the requested interval already exceeded 2.5 refreshes. In 158 the image appeared at least one refresh after the request. Six met both conditions. GPU work for all 211 ended before the request time, with a median lead of 5.13 ms versus 9.99 ms for shorter intervals in the same direction. v32 supplied GPU durations without calibrated end times. These short windows do not establish a compositor fault, input latency, sustained speed or energy use.

**Mixed refresh rates.** A separate R3 FG2 run alternated the default settings with one window each disabling the grid and the first-image pacing limit. The host estimate moved between about 60 and 90 Hz. With the grid off, 66/740 images lacked display feedback and SurfaceFlinger measured 54.83 FPS. With the pacing limit off, it measured 59.73 FPS. The three default windows ranged from 52.24 to 59.74 FPS. The final 90 Hz window had 336 intervals near 11.1 ms and 336 near 22.2 ms, consistent with the expected alternation, plus longer gaps. Repeat at stable refresh rates before attributing a change to either switch.

### Vela 0.28.0 cadence follow-up

**Request timing.** The [30 → 60 diagnostic](../../../android/README.md#frame-presentation-diagnostics) splits the 211 long original → generated intervals above into disjoint groups. In 59 cases the request fell beyond the second refresh after the original. In 36 of these, game submissions were also more than 33.33 ms plus half a refresh apart. In the other 152 cases the request was within budget, and only seven had a long game interval.

For requests within budget, measure the lead from the start of the present call to the requested time. At 120 Hz on R3, 152 of 395 transitions with less than one refresh of lead were long, compared with 0 of 1,740 with at least one refresh. The corresponding v32 counts were 92/225 and 0/979. The one-refresh boundary describes these observations. It cannot guarantee an on-time presentation.

**R3 repeat, 2026-12-16.** In three new 120 Hz default windows with FG2 B, 207 of 1,797 original → generated intervals exceeded 2.5 refreshes. In 47 of them the app already requested a later slot. Of the remaining 160, only 12 had a long game interval and 159 had completed the present GPU work by the requested time. They all came from the 413 requests with less than one refresh of lead. None came from the 1,337 requests with more lead. This narrows the investigation to presentation timing for most long intervals. It does not establish which part of the display pipeline missed a deadline.

The same 1.1.1 battle and alternating camera motion ran in 18–21 s windows. Compare the per-image Vulkan refresh with the SurfaceFlinger layer period and actual display intervals. The virtual display advertised 60 Hz throughout the first two sweeps. The layer clock ran at 60, 90 or 120 Hz. A temporary 120 Hz request still produced one 60 Hz window and one mixed window before the phone reached the test temperature limit. The interrupted sample was discarded. A cooler repeat held 120 Hz for all three settings.

At 120 Hz, disabling `DM_LSFG_PACE_GAME` reduced long original → generated intervals from 67/539 to 24/539 in the repeat. Median last-submission-to-original latency rose from 43.90 to 50.08 ms. SurfaceFlinger 1% lows were 40.18 and 40.19 FPS respectively. In a separate default/off/default sequence, the lows were 35.61/40.18/34.82 FPS and latencies 44.64/54.93/43.41 ms. Increased latency repeated, but the gain in 1% lows varied.

With `DM_VK_FG_GRID=0`, 434/532 observed original → generated intervals were long at 120 Hz. Of the observed intervals in both directions, 425 took one refresh and 434 took three. At 90 Hz, disabling the grid lowered the layer 1% low from 45.00 to 30.84 FPS and 12 generated images lacked feedback. Disabling only the pacing limit gave 44.99 FPS with higher original latency.

The 60 Hz request also allowed rate changes. For this comparison use the last 17 s of adjacent windows in the earlier natural-rate sweep, after the host and layer periods agreed. With the grid off, SurfaceFlinger measured 50.10 FPS and a 21.70 FPS low, with feedback missing for 169/1,020 submissions, all generated. With the grid restored, it measured 59.98 and 41.44 FPS with complete feedback. A separate stable 60 Hz pair measured 59.99 FPS and a 41.44 FPS low with and without the pacing limit. Keep both defaults.

### Vela 0.28.0 Phase 3E image quality

**2026-12-16, 1.1.1, SM8850 / HTP v81.** A temporary diagnostic build replayed 41 uncompressed 1280×720 game images per capture, before Android overlays. Each preset used the same images within a capture, the default decoder, and the plan Auto would choose (A for Fused, B for the others). Each pass started with cleared history. The first pass reconstructed the 20 odd frames from the even frames. The second generated 40 midpoints between consecutive originals. These passes answer different questions. Only the first has ground truth for the midpoint. Graph times exclude readback and presentation.

**Scene selection.** The repeated A input from the battle save reached the rewind timeline. ZR left that view open. Count the two R3 captures as repeats of the same scene. A short system-driver replay also showed the timeline. Backing out twice with B reached the live battlefield. The table uses one left pan and reversal there, and the mean of the two timeline runs on Turnip v27.0.0-R3.

| Preset | Battlefield RGB MAE | Edge MAE | Fixed text IoU | Worst 8 outputs | FG graph (ms) | Timeline RGB MAE | Timeline edge MAE |
|---|---:|---:|---:|---:|---:|---:|---:|
| FG2 | 3.68 | 11.63 | 99.94% | 99.68% | 11.04 | 6.07 | 14.22 |
| Fused | 4.85 | 14.77 | 99.94% | 99.68% | 19.37 | 6.04 | 13.90 |
| Fast | 5.51 | 15.07 | 99.43% | 98.15% | 11.54 | 6.31 | 14.19 |
| Quality | 5.56 | 15.20 | 99.78% | 99.48% | 13.19 | 6.28 | 14.16 |
| Ultra Fast | 6.36 | 16.38 | 99.55% | 98.69% | 8.30 | 6.38 | 14.24 |

**Measurement.** Errors are in 8-bit RGB levels, excluding a one-pixel border. The edge mask selects reference pixels where the sum of absolute horizontal and vertical green differences between opposite neighbors exceeds 35. Copying the later original scored 16.21 on the battlefield. Measure the two bottom-right text labels at (1068,700) 86×18 and (1212,700) 61×18 together, excluding the button icons. Threshold unrounded luma (0.299 R + 0.587 G + 0.114 B) at 160. The first original had 312 selected pixels. At 215 neither label had any. Mean intersection over union with the first original was 99.91% for the other originals. The text column averages the generated frames alone. The last stability measure takes the lowest rolling eight-frame mean over 40 alternating midpoint/original pairs. Thresholds 145 and 180 also put both MLFI presets above 99.9% on these labels.

**Visual review.** The stationary rewind prompt stayed at 100% overlap in both R3 clips at threshold 160. Even so, inserting between adjacent originals broke up newly revealed portraits and text on the translucent event list. On the battlefield the selection corners sometimes split or faded over furniture and moving units. Faint trailing corners were already present in some source images. Fused had slightly lower timeline error, including on the portrait strip. FG2 had the lowest battlefield error and used less graph time than Fused. Fast and Quality traded places between scenes. Keep the existing presets and routing. These short clips cannot establish a general ranking.

**Battle settings.** Pressing ZR on the live battlefield opened the panel. In a separate R3 capture, moving the selection, closing the panel and panning gave RGB MAE of 3.15 for FG2, 3.94 for Fused, 3.25 for Fast, 3.26 for Quality and 3.33 for Ultra Fast. The original frames already contained a partial fade. When the panel cleared, the newly exposed portrait briefly softened in the generated image. The effect was most visible on the fast RIFE presets.

**Dialogue.** In the prologue on R3, the text waited for input while the 3D character kept moving. Ultra Fast generated all 480 pairs across four consecutive 120-input windows immediately before capture. Advancing the dialogue changed the line and the portrait. All five presets generated all 40 adjacent midpoints. The first 11 preserved the initial subtitle mask exactly (1,041 pixels at luma ≥215 in the 287×89 region at 405,550). A faint broken line remained in the midpoint between originals 11 and 12 as the text disappeared. At most one pixel still met the threshold. The departing portrait also left fragments between originals 13 and 14. Fixed-text overlap alone misses these transition artifacts. On this clip RGB MAE was 1.707 for Fast and 1.709 for Quality, versus 1.929 for FG2 and 1.831 for Fused.

**Pause and cuts.** Across the six captures and five presets, 600/600 withheld-frame pairs and 1,200/1,200 adjacent pairs ran inference. In a separate control after each pass, repeating its last original for 90 inputs (about three seconds) skipped inference and cleared flow history on 2,700/2,700 inputs. All 30 first changes resumed inference. Switching to white and then black produced 60/60 exact current-frame RGB copies with no inference. These are controlled full-screen changes. Portrait and label replacements affect only part of the image and still show artifacts.

### Vela 0.28.0 Phase 5 timing replay

**Offline estimate, 2026-12-16.** Replay the three [120 Hz R3 repeats](#vela-0280-cadence-follow-up) with FG2 plan B through [the timing code](../../gfx/vk_android/vka_fgtime.h). Seed the first target in each window, reconstruct the grid phase from the recorded requests and use the present call as the time of the decision. The original cap reproduced all remaining requests. With the [midpoint allowance](../../../docs/reference/frame-rate.md#uneven-midpoint-timing-at-120-hz-android), requests with less than one refresh of lead fell from 422 to 154 across 1,797 original → generated transitions, including requests outside the original two-refresh budget.

Estimate each display slot from the target, the recorded earliest opportunity and FIFO spacing of at least one refresh. The control disagreed with 14 of 3,600 recorded display slots and predicted 194 long original → generated intervals against 207 observed on the device. Both sides below are estimates with `DM_VK_FG_LEAD_120=0` → `1`. Long intervals exceed 2.5 refreshes. The 1% low uses both directions. Original latency starts at the game's last queue submission.

| Window | Long original → generated | 1% low (FPS) | Original p50 (ms) | Original p99 (ms) |
|---|---:|---:|---:|---:|
| First repeat | 63 → 33 | 40.00 → 40.02 | 43.98 → 45.83 | 49.60 → 53.59 |
| Reverse order, first control | 42 → 14 | 35.62 → 39.18 | 44.64 → 48.33 | 49.76 → 53.69 |
| Reverse order, second control | 89 → 33 | 35.49 → 35.49 | 43.42 → 47.53 | 49.40 → 53.50 |

The middle window had five intervals over 3.5 refreshes across both directions with the old cap and one with the new cap. The other windows kept their counts of zero and one. The replay holds CPU timing and display opportunities fixed. Queue backpressure, compositor decisions and physical input latency require device measurements.

### Vela 0.28.0 Phase 5 device results

**120 Hz, 2026-12-16.** The same Phase 5 test APK ran Fire Emblem 1.1.1 on the SM8850 virtual display with Turnip v27.0.0-R3, FG2 2×, Auto plan B, SR/FG HVX 4/2 and automatic flow. Replay the same battle pan with the grid and pacing cap enabled. Toggle only `DM_VK_FG_LEAD_120` in two runs of four 21 s windows each, first 0/1/1/0 and then 1/0/0/1. Vulkan and the SurfaceFlinger layer agreed on the 120 Hz clock even though the virtual display advertised 60 Hz.

| Pooled metric | Original cap (0) | Midpoint allowance (1) |
|---|---:|---:|
| Game / layer FPS | 30.003 / 59.992 | 29.999 / 60.005 |
| Layer 1% low (FPS) | 38.183 | 38.668 |
| Layer intervals of two refreshes | 4,483/5,041 (88.93%) | 4,926/5,034 (97.85%) |
| Long original → generated intervals | 280/2,517 (11.12%) | 55/2,516 (2.19%) |
| Long generated → original intervals | 18 | 19 |
| Original submission to display p50 / p99 (ms) | 44.35 / 49.76 | 47.39 / 53.78 |
| Mean FG / SR graph call (ms) | 11.169 / 3.436 | 11.169 / 3.431 |

Pool intervals within windows only. Exclude eight boundaries between disjoint layer samples. All 10,081 Vulkan presentations had feedback and both Vulkan 1% lows matched the layer to three decimals. In complete 120-input summaries each setting generated 2,040/2,040 eligible pairs without a busy skip, error or plan rejection.

The [midpoint allowance](../../../docs/reference/frame-rate.md#uneven-midpoint-timing-at-120-hz-android) reduced long gaps with an in-budget request and less than one refresh of lead from 230 to 15. Requests already past the two-refresh budget accounted for 50 → 40 long gaps. The improvement in 1% lows varied by window. All 14 four-refresh gaps (8 → 6) coincided with a long game submission interval and a late request. Present GPU work finished by the requested time in all 14. With the allowance on, these six game intervals took 43.03–51.73 ms. Trace the game submission path before attributing the remaining tail to inference. Submission-to-display latency excludes physical input.

**Cross-checks.** With per-image tracing off at 120 Hz, a further pair of 21 s windows gave 59 → 28 long intervals across both directions and layer 1% lows of 34.07 → 35.62 FPS. The short system-driver run with tracing and the allowance on returned all 810 presentations at 60.02 FPS with a 27.11 FPS low. Keep Turnip R3 as the primary test driver.

At 60 Hz the first pair favored the old cap (41.44 vs 36.83 FPS low) and the reverse order favored the new setting (39.00 vs 44.20). Pooled lows were 40.18 FPS for both, with 11 two-refresh intervals each. At 90 Hz the lows were 45.00 and 44.99 FPS. Replaying both switch values through the timing code gave identical targets and fractional remainders for all 4,316 decisions at 60 Hz and 2,160 at 90 Hz. The allowance is inactive at those rates.

### Vela 0.28.0 Phase 5B submission timing

**Historical bounds.** Reanalysis of the eight Phase 5 windows found 13 of the 14 four-refresh gaps inside complete 300-frame NVN summaries. At all 22 available summary boundaries the last logged send was for the preceding ticket. NVN samples the game thread after frame limiting and before reserving the ticket. The old trace records `filled` when replay publishes the ticket. Subtracting the window's maximum NVN interval from the observed `filled` interval gives a lower bound on the **increase** in handoff time from the preceding ticket. Allow 0.005 ms for rounding the printed maximum.

The bounds ranged from 5.028 to 17.683 ms. For example, ticket 2628 followed a 51.729 ms fill interval in a window with a 34.04 ms maximum NVN interval. The final window containing ticket 3605 lacked a full summary. Nine gaps fell roughly 280–320 ms after a scripted pan input, estimated from log timestamps and the fill-to-return duration. Check both scripted and steady movement before attributing this cluster to the input.

With the current allowance, the slowest 51 of 5,035 Vulkan display intervals included six four-refresh gaps and 45 three-refresh gaps. Of the 37 original → generated gaps, 36 had complete NVN summaries. Handoff time grew by at least half a refresh in 15 of those 36. The other 14 intervals went from generated to original within one ticket. Check both directions before drawing conclusions about 1% lows.

### Vela 0.28.0 Phase 5B device results

**Measured 2026-12-16.** Fire Emblem 1.1.1 on SM8850 used the same test APK, virtual display, isolated battle save, Turnip v27.0.0-R3, FSR 4 at 640×360 → 1280×720, FG2 at 2×, Auto plan B, 4/2 HVX, automatic flow and the Phase 5 midpoint allowance. The main display was temporarily fixed at 120 Hz. The virtual mode advertised 60 Hz while the layer and Vulkan clock followed the main display.

The [two switches](../../../android/README.md#frame-presentation-diagnostics) are shown in the order direct fence, post-publication reporting. The control is 00. The test build defaults to 11. The left stick alternated full travel every 1.5 s. Each row pools two 21 s windows per trace state, excluding transitions. Traced sweeps used 00 → 10 → 11 → 01 and the reverse. The later untraced sweep used 00 → 11 → 01 → 10 and the reverse. The untraced sweep uses SurfaceFlinger layer times only. Original latency starts at the post-limiter NVN timestamp, so the comparison holds the start point fixed as publication moves.

| Direct / post | Traced 1% low | Untraced 1% low | Long intervals, traced / untraced | Handoff p50 / p99 (ms) | NVN ready to display p50 / p99 (ms) |
|---|---:|---:|---:|---:|---:|
| 0 / 0 | 40.183 | 40.182 | 1.59% / 2.06% | 0.055 / 7.062 | 48.36 / 54.09 |
| 1 / 0 | 36.871 | 40.183 | 2.03% / 1.31% | 0.048 / 6.194 | 47.45 / 54.36 |
| 0 / 1 | 37.314 | 38.694 | 2.02% / 1.70% | 0.040 / 7.232 | 48.30 / 54.49 |
| 1 / 1 | 38.222 | 39.672 | 1.63% / 1.90% | 0.046 / 10.456 | 48.88 / 54.37 |

Direct fencing reduced mean queue submissions per ticket from 10 to 9. The traced 10 control had the shortest p99 handoff and the lowest median NVN-to-display latency, but the worst traced 1% low. Its untraced long-interval share fell with essentially unchanged 1% low. Two windows per condition and the changes in ordering between sweeps do not establish a repeatable improvement. Keep the Phase 5 timing allowance. Use 00 as the reference for further work and retain 10 as a candidate. The test APK still defaults to 11.

**Open timing issue.** All 10,092 traced Turnip pan images matched the layer. Eleven original → generated intervals lasted at least four refreshes. All had late requests, longer handoff times and calibrated present GPU completions by the requested time. Median NVN-ready to worker-fill entry was 17.32 ms versus 0.037 ms at two refreshes. The enqueue call took at most 0.003 ms on these eleven tickets. Reporting took under 0.010 ms. Median SR graph time was 3.41 ms versus 3.40 ms. Nine of eleven used at least 24 ms of game-thread CPU and ten spent under 1 ms in the FPS tick. One 57.35 ms NVN interval included 50.2 ms of guest waits and just 5.56 ms of thread CPU. The CPU, waits and replay measurements overlap.

Eight of eleven fell 250–350 ms after a scripted stick command. With the same stick held for 5.25 s between direction changes, 12/48 handoffs in this bin exceeded 4.15 ms versus 24/2,467 outside it. Longer holds gave 39.673 FPS for 00 and 40.182 FPS for 11 in pooled 1% lows across two traced windows each. Command timing uses the source log timestamp, so this is a correlation. Track work before the FPS tick, guest waits and the start and finish of earlier replay jobs on the same ticket before changing scheduling.

Complete 120-input summaries across the 20 Turnip windows generated 10,200/10,200 eligible pairs with no busy skips, errors or rejections. There were no missing display observations or gaps in the rolling layer samples. The 13.5 s system-driver check with both options on returned 810/810 displays, 59.98 FPS and a 27.12 FPS 1% low. Use it as a compatibility check only. The test stayed on USB, so it does not establish power savings.

### Vela 0.28.0 Phase 5C device results

**Measured 2026-12-17.** Fire Emblem 1.1.1 on SM8850 used an isolated battle save, the existing pipeline cache, Turnip v27.0.0-R3, FSR 4 HTP at 640×360 → 1280×720 and MLFI FG2 at 2×. Auto selected concurrent plan B with 4/2 HVX threads. Both Vulkan and SurfaceFlinger reported a 120 Hz clock on the 1920×1080 virtual display. Only the Turnip path was tested. The phone stayed on USB.

**Presentation timing.** Each traced window covers 21 s from the first scripted left-stick command. Short holds alternated every 1.5 s in the order 00 → 10 → 10 → 00, then 00 → 10 after the long holds. The [switch order](../../../android/README.md#frame-presentation-diagnostics) is direct fence followed by post-publication reporting. Each row pools intervals within windows only. The 1% low is the reciprocal of the mean duration of the slowest 1%, rounded up to a whole number of intervals. All eight windows averaged 60.00 FPS together.

| Hold | Switches | Intervals | 1% low (FPS) | 3 / ≥4 refreshes | Handoff p99 (ms) | Original ready to display p99 (ms) |
|---|---|---:|---:|---:|---:|---:|
| 1.5 s | 00 | 3,778 | 38.495 | 172 / 2 | 20.47 | 73.70 |
| 1.5 s | 10 | 3,776 | 39.491 | 217 / 2 | 20.14 | 73.39 |
| 5.25 s | 00 | 1,259 | 40.185 | 64 / 0 | 19.50 | 72.70 |
| 5.25 s | 10 | 1,259 | 40.187 | 55 / 0 | 19.26 | 72.60 |

**Slow frames.** Vulkan returned all 10,080 presentations. In 5,035 adjacent ticket transitions, the frame path recorded zero new pipelines, zero creation time and zero prewarm wait time. This result applies to the warmed battle scene. First visits and cache rebuilds remain unmeasured.

Of the 101 slowest intervals, 97 crossed to a new ticket. Compared with the 4,540 transitions under 2.5 refreshes, median handoff rose from 15.82 to 17.62 ms, replay CPU from 8.15 to 9.89 ms, pre-tick game CPU from 9.47 to 10.30 ms and guest waits from 3.86 to 4.16 ms. Median SR graph time was 4.19 vs 4.20 ms. These measurements overlap. Every handoff exceeded half a refresh, so compare **growth** above half a refresh relative to the preceding ticket. It occurred in 12/97 tail transitions and 56/4,540 of the shorter transitions.

All four gaps of at least four refreshes went from an original to a generated image. Present GPU work finished by its request in each case. The largest gap was 58.06 ms at 287.49 ms after a stick change. Handoff grew from 18.12 to 60.03 ms. Submission replay took 60.74 ms including 43.72 ms of CPU. The first and last of six parts lasted 0.36 and 0.06 ms. The four middle parts were not timed individually. The other three gaps were 33.17–33.18 ms, with 36.40–43.46 ms between NVN ready timestamps and replay CPU of 7.90–12.92 ms. These observations do not identify a common cause for all four.

**Turn sensitivity.** For short holds, handoff grew by over half a refresh in 4/251, 3/252 and 3/250 transitions in the overlapping 200–300, 250–350 and 300–400 ms bins. It did so in 68/2,886 transitions at least 350 ms into a hold. For long holds these counts were 1/24, 1/24, 2/24 and 20/1,174. Only one of the four largest gaps fell in the central bin. The Phase 5B cluster did not recur consistently. The median handoff was much higher than in Phase 5B even for short gaps. The runs lack a matched old-build control, so the difference cannot be attributed to a code change.

**Layer cross-check.** Early rolling polls matched only 4,766/5,040 traced images. Keep those windows for Vulkan diagnostics only. Denser polls matched all 5,040 images in the other four traced windows. For the short-hold trace comparison, take seconds 2–21 from the first layer timestamp in each capture. All adjacent polls overlapped by at least nine timestamps. Both trace-off pairs ran 10 then 00. The first pair ran at 38.1 °C and the second at 39.3–39.4 °C battery temperature. The traced pair ran 00 then 10 at 38.8–39.3 °C.

| Switches | Trace-off lows, first / second (FPS) | Pooled off low (FPS) | Off 3 / ≥4 refreshes | Traced low (FPS) | Traced 3 / ≥4 refreshes |
|---|---:|---:|---:|---:|---:|
| 00 | 40.184 / 40.185 | 40.184 | 121 / 0 | 39.098 | 48 / 1 |
| 10 | 40.182 / 39.100 | 39.609 | 111 / 1 | 39.097 | 75 / 1 |

Direct fencing reduced queue submissions from ten to nine per ticket. The traced advantage in pooled short-hold lows did not repeat with tracing off. The matched layer windows averaged 59.99–60.02 FPS. A single four-refresh gap affected each traced low and the second untraced 10 low. Temperature and run order limit any estimate of trace overhead. Keep the current defaults.

**Next measurement.** Across 34 complete 120-input summaries inside traced windows, FG2 generated 4,080/4,080 eligible pairs with no busy skips, errors or rejections. The host counted 41 overlapping SR and FG calls. This counter cannot measure HTP utilization. Time each replay part and separate SR synchronization from graph execution before evaluating an adaptive schedule against plan B.

### Vela 0.28.0 Phase 6A device results

**Measured 2026-12-17.** On SM8850 we repeated the [Phase 5C](#vela-0280-phase-5c-device-results) Fire Emblem 1.1.1 battle pan on a 1920×1080 virtual display with Turnip v27.0.0-R3. All four launches used the same isolated save copy and existing cache (618/618 pipeline keys taken), FSR 4 HTP at 640×360 → 1280×720, MLFI FG2 2×, Auto plan B with 4/2 HVX and the 120 Hz midpoint allowance. The original 5B APK was unavailable. We rebuilt `8e6d2b13` with its own host, bridge and activity shader, staging the same FG2 and six SR graphs as 6A.

**Method.** Each launch included both [switch settings](../../../android/README.md#frame-presentation-diagnostics), 00 and 10, at trace levels 0 and 1. Level 2 added two more windows per 6A launch. Alternate full stick travel every 1.5 s for 21 s. Keep seconds 2–21 relative to the first layer timestamp, pooling intervals only within windows. The 20 accepted windows contain 22,774 intervals. All 66 layer polls per window reported 8,333,333 ns, with at least nine common timestamps between adjacent polls. All 13,677 traced Vulkan presentations matched the layer. Exclude a preliminary run with a changing clock. Compute 1% low from the mean of the slowest 1% of intervals rounded up in count.

| Launch order | Battery (°C) | Trace off, 3 / ≥4 refreshes | Trace off, 1% low (FPS) | Level 1 handoff p50 / p99 (ms) | Level 1 replay CPU p50 (ms) |
|---|---:|---:|---:|---:|---:|
| 5B first | 33.9–34.5 | 28 / 0 | 40.189 | 13.86 / 16.65 | 5.53 |
| 6A first | 35.1–36.6 | 120 / 1 | 39.611 | 16.29 / 20.55 | 8.59 |
| 6A restart | 37.1–37.8 | 110 / 0 | 40.188 | 16.18 / 21.10 | 8.43 |
| 5B last | 38.4–39.2 | 123 / 0 | 40.186 | 16.33 / 20.28 | 8.54 |

Each trace-off row covers 2,277–2,278 intervals at 59.99–60.01 FPS. Only one gap reached four refreshes (33.18 ms, first 6A, 10, tracing off). Its cause is unknown. Neither 5B run reproduced the [earlier](#vela-0280-phase-5b-device-results) roughly 0.05 ms median handoff. The last 5B run resembled both 6A runs. Battery temperatures rose throughout, the first launch spent longer in the scene during clock setup and the runs were on USB. Reversing build order did not match temperatures. This comparison cannot isolate a version effect, thermal throttling or power use.

| Build / switches | Level 1 intervals | 1% low (FPS) | 3 / ≥4 refreshes | Handoff p50 / p99 (ms) | Original ready to display p50 / p99 (ms) | SR graph p50 (ms) | Trace off low (FPS), 3 / ≥4 |
|---|---:|---:|---:|---:|---:|---:|---:|
| 5B 00 | 2,277 | 40.187 | 77 / 0 | 14.53 / 19.85 | 65.38 / 72.54 | 4.16 | 40.187, 75 / 0 |
| 5B 10 | 2,277 | 40.187 | 86 / 0 | 14.97 / 19.97 | 65.76 / 72.57 | 4.17 | 40.186, 76 / 0 |
| 6A 00 | 2,278 | 40.186 | 117 / 0 | 16.30 / 21.27 | 65.99 / 74.48 | 4.19 | 40.187, 119 / 0 |
| 6A 10 | 2,278 | 40.186 | 122 / 0 | 16.18 / 20.18 | 65.79 / 73.69 | 4.18 | 39.611, 111 / 1 |

Direct fencing reduced queue submissions per ticket from ten to nine. The 1% lows give no repeatable reason to change either default. Original latency starts at NVN ready and excludes physical input. AAudio disconnected and reopened during the second 6A level 1 run with 00. Excluding that window changes pooled 6A level 1 handoff p99 from 20.88 to 20.42 ms and the low from 40.186 to 40.185 FPS. The audio interruptions did not overlap the detailed windows.

**Detailed replay.** At level 2 the pooled 6A low was 40.186 FPS with 214 three-refresh intervals and none longer in 4,555 intervals. Handoff p50 / p99 was 16.20 / 20.75 ms versus 16.22 / 20.88 at level 1. This bounds the observed difference in this sample. All 2,277 ticket transitions had six complete parts, with one SR graph in part 4. Of the slowest 46 intervals, 43 crossed to a new ticket and three stayed on the same ticket. Compare those 43 with the 2,076 transitions under 2.5 refreshes.

| Median (ms) | Shorter transitions | Slowest 1% crossing tickets |
|---|---:|---:|
| NVN ready interval | 33.170 | 34.833 |
| Handoff | 16.082 | 18.325 |
| Replay CPU | 8.375 | 10.129 |
| Part 2 wall / CPU | 2.259 / 2.103 | 3.154 / 2.690 |
| Part 3 wall / CPU | 4.399 / 3.962 | 5.159 / 4.654 |
| Part 5 wall / CPU | 1.182 / 1.149 | 1.601 / 1.476 |
| SR input fence / dispatch queue / graph | 3.642 / 0.001 / 4.179 | 3.591 / 0.001 / 4.172 |
| FG host time | 17.005 | 17.133 |

Both 6A launches showed higher CPU time in parts 2, 3 and 5 on three-refresh transitions. These indices describe the order in this scene. Identify the commands and waits in those parts before changing scheduling. The 58 ms gap from Phase 5C did not recur. The 4,556 traced 6A transitions recorded no new frame-path pipelines, creation time or prewarm waits. This says nothing about first visits.

In 45 complete 120-input summaries inside traced windows, FG2 generated 5,400/5,400 eligible pairs with zero skips, cuts, errors or rejections. The 69 overlapping host calls do not measure HTP utilization. Keep automatic prewarm, plan B and serial fallback pending evidence of contention.

**6A-4 follow-up (offline).** Intersect each part with the preceding ticket's host FG call. Of the 201 three-refresh transitions to a new ticket, 55 overlapped part 2, seven overlapped part 3 and none overlapped part 4, which contained SR. On 2,076 shorter transitions the corresponding counts were 1,230, 661 and 193. These intervals bound possible host overlap. They do not measure HTP occupancy. The old traces lack draw counts and command boundaries, so the share of replay CPU spent on binding is unknown.

### Vela 0.28.0 Phase 6A-4 device results

**Measured 2026-12-17.** The [binding change](../../../docs/reference/rendering.md#repeated-uniform-reads-for-combined-texture-handles-android) reduced measured replay CPU time in both comparisons. The rate of long display intervals stayed at 7.27%. Keep the binding change for CPU savings. An improvement in 1% low remains unproven.

We repeated the [6A battle pan](#vela-0280-phase-6a-device-results) on SM8850 with the same isolated save, Fire Emblem 1.1.1, Turnip v27.0.0-R3, 1920×1080 virtual display, 640×360 → 1280×720 FSR 4 HTP and MLFI FG2 2×. Auto selected plan B with 4/2 HVX. Direct fencing, post-publication stats and the 120 Hz midpoint allowance stayed on. Each launch used all 618 recorded pipeline keys. One pipeline reached the frame path during each startup (14.3–18.6 ms). During the 4,553 traced battle transitions we recorded no pipeline creations or prewarm waits. No audio restart appeared in the four logs.

**Method.** After the main display stopped requesting 90 Hz, restart the baseline and use the same scripted startup delay on each launch. Run four 21 s pans per launch, reversing the trace order between matched pairs (0, 1, 2, 0 and 0, 2, 1, 0). Use the same 19 s analysis window as in 6A. All 1,056 layer polls reported 8,333,333 ns. Adjacent polls shared at least nine timestamps. All 9,116 traced Vulkan presentations matched the layer. The 16 windows contain 18,215 intervals. Pool intervals within each build and trace level without bridging windows.

| Launch order | Battery (°C) | Trace off, 3 / ≥4 refreshes | Trace off, 1% low (FPS) | Level 1 replay CPU p50 (ms) | Level 2 part 3 CPU p50 (ms) |
|---|---:|---:|---:|---:|---:|
| 6A first | 35.9–37.0 | 145 / 0 | 40.178 | 8.531 | 4.088 |
| 6A-4 first | 37.5–38.0 | 159 / 1 | 39.605 | 7.545 | 3.404 |
| 6A-4 restart | 38.1–38.6 | 171 / 0 | 40.180 | 8.083 | 3.538 |
| 6A last | 38.7–39.2 | 186 / 0 | 40.178 | 8.855 | 4.168 |

**Trace off.** 6A averaged 59.986 FPS with a 40.178 FPS low and 331 long intervals in 4,554. 6A-4 averaged 60.002 FPS with a 39.890 FPS low and 331 long intervals in 4,553. The single 33.181 ms gap in the first 6A-4 launch is included. As a sensitivity check, omitting the longest interval from each build gives 40.178 and 40.179 FPS. The gap occurred without tracing and its cause is unknown. The count of long intervals rose with run order. Idle breaks did not match starting temperatures. Sampled CPU frequencies also varied. These USB runs cannot establish a thermal cause, power savings or a repeatable pacing regression.

| Build / trace | Replay CPU p50 (ms) | Replay wall p50 (ms) | Handoff p50 / p99 (ms) | Original ready to display p50 / p99 (ms) | 1% low (FPS) |
|---|---:|---:|---:|---:|---:|
| 6A / 1 | 8.683 | 16.125 | 15.447 / 20.425 | 61.293 / 68.765 | 40.178 |
| 6A-4 / 1 | 7.835 | 15.381 | 14.681 / 18.872 | 61.125 / 68.218 | 40.179 |
| 6A / 2 | 8.559 | 16.112 | 15.418 / 20.039 | 61.601 / 68.362 | 40.178 |
| 6A-4 / 2 | 7.997 | 15.588 | 14.891 / 19.146 | 61.020 / 68.662 | 40.179 |

The original latency starts at NVN ready and excludes physical input. All 1,138 transitions per build at level 2 had complete detail. Median CPU time in parts 2, 3 and 5 changed from 2.212 / 4.130 / 1.144 ms to 2.379 / 3.472 / 1.197 ms. The largest repeatable reduction was in part 3. Part 2 took longer in both comparisons.

**Where the time went.** The 6A-4 transitions had six parts on NVN queues 1, 2, 1, 2, 1 and 1 with consecutive fences. No part was parked or resumed. Part 2 issued 366 dispatches, part 3 had a median of 452 draws and one dispatch, part 4 ran SR and part 5 had a median of 279 draws. Part 3 accounted for all 1,976,687 pending-write probes. None scanned the write list. The probes include readers other than texture bindings. The 6A host lacks these counters.

Of 182 long display intervals in the detailed 6A-4 windows, 179 crossed to the next ticket and three stayed on the same ticket. All 23 intervals in the slowest 1% crossed tickets. The following medians compare like transitions and exclude the three same-ticket intervals.

| Median (ms) | Shorter (959) | ≥3 refreshes (179) | Slowest 1% (23) |
|---|---:|---:|---:|
| NVN ready interval | 33.132 | 34.845 | 34.774 |
| Handoff | 14.742 | 16.084 | 15.500 |
| Replay CPU | 7.756 | 9.395 | 9.084 |
| Command loop CPU, sum per ticket | 6.683 | 8.030 | 7.785 |
| Part 2 command CPU | 2.147 | 2.711 | 2.341 |
| Part 3 command CPU | 3.198 | 3.738 | 3.568 |
| Part 5 command CPU | 0.872 | 1.114 | 1.114 |
| SR input fence / queue / graph | 3.617 / 0.001 / 3.400 | 3.553 / 0.001 / 3.433 | 3.485 / 0.001 / 3.404 |

Both launches showed more CPU time in the command loops of parts 2, 3 and 5 on long transitions. Total dispatches stayed at 367 and median draw counts differed by at most one within each launch. Slot, join and encoder waits had medians at or below 0.002 ms per ticket in both groups. The maximum summed encoder wait was 1.46 ms.

The preceding host FG call overlapped parts 2 / 3 / 4 on 140 / 55 / 7 transitions in 6A and 120 / 40 / 6 in 6A-4. No long transition in either build overlapped the SR part. Across 32 complete 120-input summaries inside traced windows, FG2 generated 3,840/3,840 eligible pairs with zero skips, cuts, errors or rejections and one reported host overlap. Neither overlap measure establishes HTP occupancy.

**Follow-up (offline).** The [dispatch and descriptor changes](../../../docs/reference/rendering.md#repeated-work-in-dispatch-and-push-descriptor-recording-android) passed a synthetic workload with 366 compute dispatches and 452 draws per image. All 24 software Vulkan readbacks matched the CPU reference. The workload uses the measured call counts with synthetic shaders and descriptors. It cannot predict the game's cache hit rates or frame times.

### Vela 0.28.0 Phase 6A-4 replay device results

**Measured 2026-12-17.** The [replay update](../../../docs/reference/rendering.md#repeated-work-in-dispatch-and-push-descriptor-recording-android) lowered part 2 command CPU time in both runs. The trace-off count of long intervals fell by 20.8%, but 1% low did not improve consistently. The combined change has no demonstrated end-to-end latency gain.

**Method.** Repeat the [previous battle pan](#vela-0280-phase-6a-4-device-results) on SM8850 with the same isolated save, Turnip v27.0.0-R3, 1080p virtual display, 640×360 → 1280×720 FSR 4 HTP, FG2 2×, plan B (4/2 HVX), direct fence, post-publication stats and midpoint allowance. The reference is 6A-4 at `c9f9673d`. Restart the game between runs with a minute idle and the same startup script. Use the same 19 s windows and alternate the trace order as shown below. All 1,056 layer polls reported 8,333,333 ns with at least eight shared timestamps between adjacent polls. All 9,116 traced presentations matched the layer. The 16 windows contained 18,220 display intervals.

| Launch | Trace order | Battery (°C) | Trace off, 3 / ≥4 refreshes | Trace off, 1% low (FPS) | Level 1 replay CPU p50 (ms) | Level 2 part 2 / 3 command CPU p50 (ms) |
|---|---|---:|---:|---:|---:|---:|
| 6A-4 first | 0, 1, 2, 0 | 33.4–34.5 | 225 / 3 | 37.983 | 8.060 | 2.165 / 3.247 |
| Update first | 0, 2, 1, 0 | 35.4–35.9 | 194 / 0 | 40.181 | 7.448 | 1.401 / 3.460 |
| Update restart | 0, 1, 2, 0 | 36.7–37.4 | 172 / 4 | 36.007 | 10.357 | 1.939 / 5.057 |
| 6A-4 last | 0, 2, 1, 0 | 37.7–38.4 | 237 / 2 | 39.050 | 8.263 | 2.232 / 3.361 |

**Trace off.** Pool only within-window intervals. Both builds contributed 4,556 intervals each. The reference averaged 60.001 FPS, with a 38.509 FPS low and 467 intervals of at least three refreshes (10.25%). The update averaged 60.010 FPS, with a 37.980 FPS low and 370 long intervals (8.12%). The longest gaps were 41.463 and 58.058 ms. The update's 41.471 and 58.058 ms gaps ended 75 ms apart in the first pan after restart. Their cause is unknown. Excluding just the longest gap per build as a sensitivity check gives 39.051 and 39.049 FPS. Keep all gaps in the primary comparison.

**Light trace.** Median / p99 values in ms. The update's first launch improved median replay and handoff, while its restart was slower than either reference run. At this trace level the reference had 157 long intervals and the update had 211. Compare pacing with tracing off.

| Build | Replay CPU | Replay wall | Handoff | Original ready to display |
|---|---:|---:|---:|---:|
| 6A-4 | 8.148 / 11.986 | 15.632 / 20.545 | 14.957 / 19.620 | 61.244 / 68.479 |
| Update | 9.113 / 12.137 | 16.389 / 20.665 | 15.620 / 19.723 | 61.034 / 70.619 |

Of the update's 211 long intervals, 203 advanced to another game ticket. On these transitions the median time between ready signals rose from 33.114 to 34.707 ms compared with shorter intervals. Time between publications rose from 32.865 to 35.338 ms. The median time left between host present and the requested presentation fell from 12.488 to 5.952 ms. Host FG time changed from 12.596 to 12.723 ms. These observations cannot identify the cause of an untraced spike.

**Detailed trace.** Each build had 1,138 complete six-part transitions. Part 2 issued 366 dispatches each time. Command CPU p50 fell from 2.191 to 1.738 ms. The update reused 408,542 of 416,508 compute layout lookups (98.09%). Part 3 had a median of 452 draws. Command CPU p50 rose from 3.291 to 4.269 ms. Matching by draws, dispatches, skips, uniform reads and scans gave 69 shared part 3 groups. Weighting each group's median by the smaller sample count gave 3.239 and 4.285 ms. Only the update has the extra stage clocks at level 2.

| Updated part | Resource walk | Descriptor preparation | Push decision | Set 0 recording | Pipeline lookup | Emitted / offered writes |
|---|---:|---:|---:|---:|---:|---:|
| 2 | 0.175 | 0.851 | 0.081 | 0.139 | 0.085 | 3,585,838 / 4,153,700 |
| 3 | 0.617 | 1.000 | 0.066 | 0.283 | 0.202 | 1,697,405 / 3,483,752 |

The [stage measurements](../../../android/README.md#frame-presentation-diagnostics) are elapsed medians in ms. Descriptor preparation was the largest measured stage. The push decision alone was small. After matching part 3 workloads within each launch, command CPU on short versus long transitions was 3.381 versus 4.041 ms in the first update run and 5.317 versus 5.326 ms in the second. That difference did not repeat.

**Limits.** Starting temperatures did not match. The worker started and ended parts 2 and 3 on CPUs 0–5 in every update sample. Mean policy 0 frequency samples during level 1 were 1,152, 1,142, 897 and 1,103 MHz in launch order. At level 2 they were 1,169, 1,099, 872 and 1,077 MHz. Polls cannot attribute a frequency to a specific command. The slower restart also affected part 5. Neither the probes nor clock variation can be isolated from these runs.

**Checks.** Each launch took all 618 prewarm keys and made one pipeline on the frame path at startup (15.7–27.8 ms). All 4,553 traced battle transitions had zero pipeline creation and prewarm wait deltas. Across 32 complete 120-input summaries FG2 generated 3,840/3,840 eligible pairs with no cuts, skips, rejections or errors. No audio restart or red diagnostic appeared.

### Vela 0.28.0 Phase 6A-4 isolation

**Offline, 2026-12-17.** The [three replay variants](../../../android/README.md#frame-presentation-diagnostics) share one binary. On software Vulkan the same 12 workloads per variant produced 36 matching 640×360 images and 13,176 matching compute results. The CPU fixtures matched the pre-optimization decisions on 200,000 push updates and 25,200 dispatch filters per variant. The 366-dispatch fixture uses seven synthetic shader runs, so the 359 layout hits in each cached variant are by construction.

**Part 3.** The [device capture](#vela-0280-phase-6a-4-replay-device-results) contains 1,138 detailed transitions from the two updated runs. Both have a median of 452 draws and 3,081 offered writes. Median push decision time went from 0.051 to 0.077 ms between runs. Descriptor preparation went from 0.799 to 1.229 ms and the command loop from 3.655 to 5.495 ms elapsed. The decision time is too small to explain that spread by itself. The two runs also differ in CPU frequency.

Feed each transition's draw count, offered and emitted totals into a synthetic mixed descriptor stream. All three variants emitted 1,697,405 of 3,483,752 offered writes with the same decision fingerprint. Median Mac thread CPU time per simulated part was 9.56 µs for the reference, 9.59 µs with compute caching and 7.19 µs with in-place comparison. Each sample averages a pass over all 1,138 transitions. The ordering, resources and change patterns are synthetic. This test excludes resource preparation, GPU work and the game's single compute dispatch in part 3.

**Rare gaps.** Replaying all 18,220 recorded intervals through the sparse detector recovered the nine gaps of at least four refreshes, including 58.058 ms, with identical results on reordered and duplicate feedback. The old trace-off windows have only display timestamps. The cause of the spike remains open.

### Vela 0.28.0 Phase 6A-4 isolation device results

**Measured 2026-12-17.** Compute caching reduced part 2 command CPU time in both orders. The extra in-place comparison saved about 11 µs in part 3 at matched workloads. Neither change established a 1% low gain. Retain the current default C for the scheduling comparison.

**Method.** Repeat the [battle pan](#vela-0280-phase-6a-4-replay-device-results) on SM8850, Android 17, game 1.1.1, Turnip v27.0.0-R3 and a 1080p virtual display at 120 Hz. Keep FSR 4 HTP at 640×360 → 1280×720, MLFI FG2 2×, concurrent plan B (4/2 HVX), direct fence, post-publication stats and midpoint allowance. Restart the same APK in [replay variants](../../../android/README.md#frame-presentation-diagnostics) A (0, full snapshot), B (1, add compute caching) and C (2, also compare in place), then reverse the order. A uses preallocated scratch space. The NPU plan stays fixed across all three variants.

Each launch had five 19 s windows. Start and end with tracing off. Alternate the order of levels 1 and 2 between launches with sparse feedback alone in the middle. Pool only intervals inside the trace-off windows for FPS, 1% low and interval counts. Use the reciprocal of the mean of the slowest 1%, rounded up to 46 intervals per variant. Level 1 measures replay CPU and handoff from ready to publication. Level 2 measures command CPU and supplies the frequency samples below.

| Variant | Intervals | FPS | 1% low | 3 / ≥4 refreshes | ≥3 share | Max (ms) | Handoff p50 / p99 (ms) | Part 2 / 3 CPU p50 (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| A | 4555 | 60.011 | 40.173 | 474 / 0 | 10.406% | 24.969 | 15.096 / 19.16 | 2.24 / 3.329 |
| B | 4552 | 59.997 | 39.889 | 434 / 1 | 9.556% | 33.178 | 14.225 / 18.428 | 1.385 / 3.414 |
| C | 4554 | 60.002 | 39.888 | 435 / 1 | 9.574% | 33.177 | 14.191 / 17.989 | 1.411 / 3.49 |

| Launch | Battery (°C) | 3 / ≥4 refreshes | 1% low | Replay CPU p50 (ms) | Part 2 / 3 CPU p50 (ms) | Policy 0 mean / median (MHz) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| A1 | 32.8–34.0 | 222 / 0 | 40.171 | 8.035 | 2.24 / 3.338 | 1182 / 1114 |
| B1 | 34.6–35.7 | 220 / 0 | 40.176 | 7.47 | 1.34 / 3.356 | 1258 / 998 |
| C1 | 36.2–37.3 | 200 / 0 | 40.175 | 7.291 | 1.389 / 3.432 | 1045 / 883 |
| C2 | 37.0–37.6 | 235 / 1 | 39.608 | 7.407 | 1.43 / 3.537 | 1071 / 998 |
| B2 | 37.9–38.8 | 214 / 1 | 39.61 | 7.271 | 1.408 / 3.443 | 1153 / 1114 |
| A2 | 37.8–38.5 | 252 / 0 | 40.18 | 8.18 | 2.242 / 3.314 | 1192 / 998 |

**Pacing.** The share of intervals lasting at least three refreshes fell by 0.85 percentage points from A to B. B and C each had one four-refresh gap in the reverse pass. As a sensitivity check only, omitting each variant's single longest interval gives 40.176 / 40.177 / 40.177 FPS. The two trace-off four-refresh gaps have display timestamps alone. The previous 58.058 ms gap did not recur. Temperatures and clocks varied despite cooldowns before C2 and A2. The CPU policy readings sample a cluster every few hundred milliseconds and cannot identify the clock of a specific draw.

**Part 2.** Every detailed transition had 366 dispatches. Both cached variants hit 359 times per transition (98.09%). Median command CPU time fell by 0.855 ms from A to B. Level 1 median replay CPU time was 8.105 / 7.405 / 7.332 ms in A / B / C.

**Part 3.** Times in ms. The final column measures original frames at level 1. The other columns give level 2 medians. Driver buffer preparation is nested in stage timing.

| Variant | CPU | Elapsed | Descriptor prep | Vertex | Fragment | Driver buffer | Compare | Ready to display p50 / p99 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| A | 3.329 | 3.504 | 0.772 | 0.187 | 0.569 | 0.108 | 0.061 | 60.817 / 68.388 |
| B | 3.414 | 3.613 | 0.798 | 0.195 | 0.588 | 0.112 | 0.062 | 60.026 / 68.108 |
| C | 3.49 | 3.683 | 0.819 | 0.201 | 0.599 | 0.114 | 0.051 | 59.733 / 68.08 |

All three variants had a median of 452 draws and one dispatch in part 3. Fragment preparation dominated descriptor work at 4,258 writes per transition versus 2,392–2,393 vertex writes. We matched dispatches, draws, the skipped counter, pending-write probes, scans, offered writes and vertex, fragment and driver counts. We weighted each group's medians by the smaller sample count. Across 74 common groups with weight 1,136, B → C comparison time fell from 62.0 to 51.1 µs. Fragment preparation rose from 0.566 to 0.583 ms and command CPU time went from 3.329 to 3.402 ms. Mean sampled policy 0 frequency was 1,205 MHz in B and 1,058 MHz in C. The data cannot attribute the difference in whole-part time to the descriptor change.

**Long intervals.** Of 1,369 long intervals in continuous traces, 1,337 went from an original to the next ticket's generated image. In level 1, comparing two-refresh with three-refresh crossings, median ready spacing rose from 33.16 to 34.45 ms, publication spacing from 32.82 to 35.63 ms and replay CPU from 7.46 to 8.84 ms. Host generation took 12.72 versus 12.87 ms. At host present the remaining time to target fell from 12.28 to 5.83 ms. Of 689 three-refresh crossings, 575 had a two-refresh target step plus one extra refresh of display delay. The other 114 had a three-refresh target step. In level 2 the corresponding part 3 command CPU medians were 3.30 and 4.04 ms, with 0.57 and 0.69 ms spent on fragment preparation.

**Four-refresh events.** Sparse logging recovered all four in-window gaps (A1, B1, C2, B2) by matching both endpoints to adjacent layer timestamps. One more C1 event ended outside the window. All four crossed tickets, with 41.82–49.54 ms between publications and 12.42–12.81 ms in generation. Three had a three-refresh target step plus one extra refresh of delay. B1 requested a four-refresh step. The three separate level 2 gaps in A showed 35.41–43.86 ms between ready signals and 3.96–6.04 ms of additional handoff time. These examples implicate both source timing and handoff variability. They cannot establish the cause of the untraced gaps.

**Checks.** All 1,980 layer polls reported 8,333,333 ns with at least nine shared timestamps between adjacent polls. The 30 windows contained 34,160 intervals. All 13,678 traced presentations matched the layer. Each launch took 618/618 prewarm keys and made one startup pipeline (10.7–29.4 ms). Across 6,833 traced transitions, pipeline creation and prewarm wait deltas stayed zero. In 47 complete 120-input summaries FG2 generated 5,640/5,640 eligible pairs with zero skips, cuts, errors or rejections. After the test the installed APK, display settings, app preferences, grants and both save trees matched the pre-test checks.

### Vela 0.28.0 Phase 6A-5 adaptive scheduling

**Offline, 2026-12-17.** The [isolation run](#vela-0280-phase-6a-4-isolation-device-results) recorded only two overlapping host calls in 47 complete FG2 summaries covering 5,640 eligible pairs. A long display interval alone cannot establish NPU contention. Keep replay variant 2 and Auto on fixed B. Test [Adaptive](../../../docs/reference/frame-rate.md#adaptive-npu-scheduling-for-fg2-android) separately.

Replay each original → generated transition using the previous requested timestamp plus half a refresh to reconstruct the prior target. Assume two refreshes per output, zero fractional carry and the prior target's grid phase. The recordings lack the exact post-pack graph entry time. Use the full recorded host generation span as the estimated cost and decide at its start. These are opportunities with simulated contention. The traces cannot tell which calls actually found SR executing.

| 120 Hz capture | Transitions | ≥3 refreshes | Spare time with full guard | Of which ≥3 refreshes | Host returns after projected cutoff |
|---|---:|---:|---:|---:|---:|
| [Isolation](#vela-0280-phase-6a-4-isolation-device-results) | 6,833 | 1,337 | 2,345 | 0 | 151 |
| [Replay](#vela-0280-phase-6a-4-replay-device-results) | 4,553 | 807 | 1,559 | 1 | 111 |
| [Initial 6A-4](#vela-0280-phase-6a-4-device-results) | 4,553 | 696 | 1,584 | 0 | 130 |

With the same refresh drift tolerance, a quarter-refresh guard classified 339 long crossings in the isolation data as having spare time. A full refresh brought this to zero. The two earlier captures were checked separately. Adding 0.5, 1 or 2 ms capped by each allowance produced no additional modeled submit misses at unchanged cost. This calculation excludes scheduler wake latency and changes to subsequent frames. It does not establish an FPS, power or image quality gain.

### Vela 0.28.0 Phase 6A-5 device results

**Measured 2026-12-17.** Retain Auto on fixed B. [Adaptive](../../../docs/reference/frame-rate.md#adaptive-npu-scheduling-for-fg2-android) had no opportunity to wait for SR in the sampled game workload. Neither FPS nor 1% low establishes an advantage.

**Method.** Repeat the [6A-4 isolation pan](#vela-0280-phase-6a-4-isolation-device-results) on SM8850, Android 17, game 1.1.1 and Turnip v27.0.0-R3. Use the same APK, save, 1080p virtual display at 120 Hz, FSR 4 HTP from 640×360 to 1280×720 and MLFI FG2 2×. Keep replay C (variant 2), direct fence, post-publication stats and the midpoint allowance. Launch explicit NPU B → Adaptive → Adaptive → B, all on concurrent 4/2 HVX. Each launch has two trace-off windows around levels 1, 2 and sparse feedback. Alternate levels 1 and 2 in opposite orders on successive launches. Use 19 seconds per window.

**Display.** All 1,320 layer polls reported 120 Hz. The eight trace-off windows use the [same 1% low calculation](#vela-0280-phase-6a-4-isolation-device-results) as 6A-4. Temperatures span each launch's five measurement windows. Clock means cover the trace-off sweeps.

| NPU policy | Battery (°C) | Intervals | FPS | 1% low | 3 / ≥4 refreshes | ≥3 share | CPU policy 0 / 6 (MHz) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| B1 | 33.7–35.2 | 2,277 | 59.999 | 40.187 | 138 / 0 | 6.061% | 1141 / 891 |
| Adaptive 1 | 35.9–37.3 | 2,277 | 59.998 | 40.186 | 127 / 0 | 5.578% | 1229 / 883 |
| Adaptive 2 | 37.8–38.7 | 2,276 | 59.985 | 40.186 | 136 / 0 | 5.975% | 1245 / 904 |
| B2 | 38.2–38.9 | 2,277 | 59.996 | 39.611 | 119 / 1 | 5.270% | 1245 / 904 |

Pooled B / Adaptive ran at 59.998 / 59.991 FPS with 1% lows of 39.897 / 40.186. Omitting just the longest interval in each pool gives 40.186 for both. B2's 33.178 ms gap had no trace. The ≥3 share changed direction between passes. Temperatures and clocks varied. USB power was connected at full charge. All 14 energy channels returned zero. Power remains unmeasured.

**Dispatch.** Count complete 120-input blocks within each sweep, dropping the first report after each trace change to avoid boundary mixing. These include sweep margins outside the 19 s display windows. A host miss means the bridge returned after its predicted submission cutoff.

| NPU policy | Generated / eligible pairs | Positive allowance | SR active at FG admission | Waits | Host overlaps | Host misses | SR / FG graph (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| B | 6,240 / 6,240 | 1,866 | 0 | 0 | 77 | 165 (2.64%) | 4.203 / 15.537 |
| Adaptive | 6,240 / 6,240 | 1,770 | 0 | 0 | 58 | 187 (3.00%) | 4.205 / 15.534 |

There were no timeouts, wait overruns, rejections, fallback inputs, busy skips, idle skips, cuts or errors in those blocks. Overlap counts both arrival orders. SR may start after FG checks for pending work. The counters cannot establish simultaneous execution on HTP.

**Timing.** All 9,119 traced images matched the layer. Of 542 intervals lasting at least three refreshes, 520 crossed to a new source ticket. At level 1, comparing two versus three refreshes across tickets, median source publication gaps were 33.01 / 36.75 ms, FG host spans 16.99 / 16.95 ms and presentation lead 11.08 / 6.05 ms. No new pipelines were recorded in traced transitions. Separate sparse windows caught three long gaps of 33.174 / 49.754 / 33.177 ms after publication gaps of 45.285 / 62.532 / 45.998 ms. The longest one was on Adaptive. FG started 0.046 ms after publication. The source of the delay before publication remains open.

**Switching and fallback.** A separate live run interleaved five policy changes with six 39-input pans. All three switches between B and Adaptive preserved FG history. Switching into manual NPU C (serial 4/2) and back to Adaptive each primed one input and then generated 38 of 38 pairs. Replay stayed on variant 2 throughout.

On the same device, ARM64 tests with simulated graph callbacks exercised the actual gate. With SR already running, Adaptive waited on 120/120 pairs with spare time and 0/120 with a tight budget. Under forced timeout, all 120 waits expired and submission continued. The p99 wait was 2.873 ms. Both producers passed rejection, latched serial retry and reselection checks. Real QNN rejection and any benefit under sustained contention remain unverified.

### Vela 0.28.0 Phase 5D response modes

**Offline, 2026-12-17.** Use the [6A-5 capture](#vela-0280-phase-6a-5-device-results) to compare [FG2 presentation order](../../../docs/reference/frame-rate.md#fg2-original-and-prediction-order-android). Keep the existing control as default. The following values are model outputs for 9,052 intervals in the traced 120 Hz windows.

| Mode | Original ready to display p50 / p99 (ms) | ≥3 refreshes | 1% low (FPS) |
| --- | ---: | ---: | ---: |
| Control | 64.16 / 72.43 | 5.86% | 40.19 |
| Fast | 64.16 / 72.43 | 5.86% | 40.19 |
| Instant | 33.15 / 42.54 | 3.58% | 40.19 |
| Max Smooth | 69.74 / 80.53 | 1.48% | 40.19 |

Use complete pairs, omit the first three per window, hold publication and measured host costs fixed and reconstruct the grid from recorded display times. Assume at least 10.65 ms between presentation and latch, based on the shortest observed generated interval from present to display. Control matched 99.59% of recorded slots. Three older 6A-4 captures matched 98.51–99.53%. The model ignores changes to producer backpressure, GPU execution and acquisition. Adding 3 ms per prediction raised Instant's ≥3 share to 7.13%. Fast's late flush did not change the modeled display slots.

**Quality risk.** On software Vulkan with a known uniform motion field, a 16 px horizontal step placed the midpoint exactly. Extrapolation left the object's center 4 px short. Runtime specialization of the Vela shader matched the staged shaders byte for byte across 27 readbacks. This exercise used synthetic masks and flow. It cannot establish FG2 image quality in play.

**Device, 2026-12-17.** On SM8850 / Android 17, repeat the 1.1.1 battle pan on Turnip v27.0.0-R3, a 1080p virtual display and a 120 Hz clock. Keep replay C, direct fence, post-publication stats, midpoint allowance and FSR 4 from 640×360 to 1280×720 with concurrent FG2 B (4/2 HVX). Run Control → Fast → Instant → Max Smooth, reverse, then forward again without tracing. Every one of 1,156 layer polls reported 8,333,333 ns. In the first two runs all 6,237 traced presentations matched the layer. Pool 13,664 intervals separately across the three trace-off passes. Calculate 1% low from the mean duration of the longest ceil(N/100) intervals.

| Mode | Original ready to display p50 / p99 (ms) | Publication to display p50 (ms) | Visible movement p50 (ms) | ≥3 refreshes | ≥4 count | 1% low (FPS) | Device W |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Control | 65.82 / 74.64 | 49.14 | 63.06 | 7.32% | 9 | 34.87 | 5.50 |
| Fast | 65.73 / 73.48 | 49.01 | 61.61 | 7.64% | 2 | 39.43 | 5.53 |
| Instant | 34.34 / 44.34 | 18.17 | 42.18 | 4.77% | 4 | 38.36 | 5.37 |
| Max Smooth | 70.55 / 81.54 | 54.73 | 77.43 | 1.41% | 0 | 40.19 | 5.42 |

- All four averaged close to 60 FPS. Max Smooth had the fewest long intervals in every pass, adding 4.72 ms to median original latency. Eight of Control's nine ≥4-refresh gaps came from the first sweep. In the last pass Control's 1% low reached 40.18 FPS and Instant's fell to 36.17. Treat the relative tail gains as workload dependent.
- Instant reduced publication to original present call from 18.32 to 0.39 ms. Across 779 traced transitions, the previous prediction returned at least 3.79 ms before the next publication. No overloaded prediction was observed. Fast advanced a late original once in 779 complete pairs. The next midpoint followed 33.17 ms later.
- Separately record 2,564 virtual-screen images with encoder timestamps. From five initially stationary starts per mode, measure stick injection to the first sustained horizontal shift in the battle area. Exclude immediate reversals. This includes capture latency and excludes touch hardware and physical scanout. The fixed lower-right labels stayed legible in the inspected crops. Prediction occasionally advanced in uneven steps. These samples do not establish moving-edge accuracy.
- The three passes reported 14,645 generated pairs from 14,645 eligible pairs in completed FG2 blocks including boundaries. No false cuts on these pans. The menu transition did not establish a true cut. Test a known hard cut and overloaded prediction before changing the default.
- Disconnect charging and sample over wireless ADB. Use only the reverse and repeated forward trace-off runs with active battery refresh (286 samples). The first run had cached readings. Whole-device power includes wireless and display overhead. The 0.16 W spread is too small to rank modes given the variation across runs. Original package, permissions, preferences, saves and display settings were verified after restoration.

### Vela 0.28.0 Phase 6B low motion

**Offline, 2026-12-17.** At the battle configuration's 1280×720 output, the default grid detected 18 of 32 synthetic single-pixel bright changes and none of 32 one-code changes. The [native probe](../../../docs/reference/frame-rate.md#fg2-low-motion-detection-android) detected all 64. A 120-pair sequence with exact holds, small fluctuations, HUD changes and horizontal motion changed the estimated FG calls from 105 to 70. These were generated fixtures, independent of any real game capture. Previous [animated scenes](#vela-0280-phase-3e-image-quality) kept the graph active.

**Device, 2026-12-17.** Test 1.1.1 on SM8850 / Android 17 with Turnip v27.0.0-R3, a 1080p virtual display and a 120 Hz clock. Keep replay C, direct fence, post-publication statistics, midpoint response, FSR 4 from 640×360 to 1280×720 and concurrent FG2 B (4/2 HVX). Compare the filtered grid, native RGB observation with grid decisions, and native pause. Run forward then reverse, tracing off. Each launch covers the animated Continue prompt, the live battle with no input, eight left/right stick cycles at 55% with the unit overlay changing, and the battle settings panel.

| Mode | FG calls / inputs | Pack (ms) | FG graph (ms) | Layer FPS | 1% low | ≥3 refreshes | ≥4 count | Device W |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Grid | 2,880 / 2,880 | 1.541 | 15.71 | 59.99 | 37.79 | 6.63% | 6 | 5.57 |
| Observe | 2,880 / 2,880 | 1.571 | 15.72 | 60.00 | 37.98 | 6.90% | 6 | 5.41 |
| Pause | 2,880 / 2,880 | 1.599 | 15.71 | 60.00 | 38.75 | 6.36% | 4 | 5.60 |

- Use three complete 120-input blocks per scene. There were no idle pairs, cuts, errors or busy skips in these blocks. Observation added about 0.03 ms to mean packing including waits. Neither native mode found a new hold or wake. No additional inference saving was available.
- Pool 18,686 display intervals from 24 separate 13-second windows, with all 1,032 layer polls at 8,333,333 ns. Compute 1% low from the mean of the longest ceil(N/100) intervals per mode. Sample whole-device discharge over wireless ADB with no charging source (586 readings). Grid averaged 5.83 then 5.31 W, Pause 5.83 then 5.37 W. The handset cooled before the second Grid run. The small aggregate power and tail differences do not establish an improvement.
- Separately sample one automatic demonstration with dialogue and cuts per mode. Of 360 inputs each, Grid / Observe / Pause idled on 18 / 19 / 18, skipped three cuts each and made 339 / 338 / 339 FG calls. Across 14,160 logged probe pairs including starts and transitions, all 552 native repeats matched grid holds. There were no qualified noise holds, additional pauses or extra wakes. The one-pair difference between runs does not indicate a policy change.
- Separately, replay the same 120-pair 720p synthetic sequence per mode on the device with the packaged bridge, Turnip and real FG2 inference, without SR. All 360 decisions matched the offline fixture. Both grid-based policies made 105 calls and native pause made 70. In Pause all 11 idle-to-active transitions ran inference on the first active pair. All three 2×2 HUD flashes triggered inference, two immediately after a pause. Keep the filtered grid as default.

### Vela 0.32.1 on Turnip Gen8 V41

**Current, 1.1.1 on SM8850 / HTP v81.** Each test used a fresh copy of the same battle save, Performance at 50%, FSR 4, MLFI FG2 plan B and a 30 FPS game cap. The virtual display was 1920×1080 at 60 Hz. Vulkan reported a 120 Hz timing grid. Each sweep alternated left and right every 1.5 seconds for 21 seconds after warm-up. [fg_trace.py](../../../scripts/fg_trace.py) uses adjacent display timestamps for FPS and the slowest 1% of intervals for the low. These are layer timings. The mode and recorded video do not measure physical panel scanout.

**P0, resolved startup stall.** On v0.28.0, the first 1152p run took 4.30 s to compile pass 19 on V41. The same pass took 40.94 s on the system driver in a separate diagnostic run. The [HTP startup fix](../../../docs/reference/rendering.md#unused-fsr-4-gpu-pipelines-at-htp-startup-android) reduced the 29 pipeline jobs to four on V41 at both sizes. The system driver was excluded from the new build's tests. Pipeline caches differed across launches, so these numbers cannot predict total launch time savings.

| Vela | FSR 4 output | Pan | Game FPS | Display FPS | 1% low | SR mean (ms) | SR graph mean (ms) |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: |
| 0.28.0 | 720p direct | — | 30.01 | 59.98 | 40.19 | 7.57 | 3.46 |
| 0.32.1 | 720p direct | On | 30.00 | 60.00 | 41.25 | 7.46 | 3.45 |
| 0.32.1 | 720p direct | Off | 30.01 | 59.98 | 40.19 | 7.37 | 3.47 |
| 0.28.0 | 1152p tiled | — | 29.18 | 58.36 | 40.19 | 24.23 | 13.43 |
| 0.32.1 | 1152p tiled | On | 28.25 | 56.52 | 39.10 | 23.58 | 13.48 |
| 0.32.1 | 1152p tiled | Off | 28.18 | 56.38 | 39.09 | 23.59 | 13.45 |
| 0.32.1 | 1152p tiled | On, repeat | 29.10 | 58.19 | 39.18 | 23.66 | 13.46 |

SR and graph times measure host intervals per replay ticket, including backend and synchronization costs. The graph column sums all tiles. The 720p runs reached the cap. At 1152p, differences across repeats were large compared with the effect of pan estimation. The first 0.28.0 sweep with verbose tracing also ran at about 56.6 FPS, but its log dropped many records. The table uses only low-volume traces. Temperatures rose from 33.6 to 37.1 °C across these runs with thermal status 0. The sweeps do not establish a sustained FPS gain or a change in image quality.

**P1, pacing trade-off.** At 720p with pan estimation, change `DM_VELA_PACING` live from 0 to 1 and allow three seconds to settle. Each mode used a separate launch. Entry measures the time from the game's frame entry to display of that original. Stick measures a scripted stick change to the first displayed original whose frame entry follows it. Neither includes touch sampling or physical scanout.

| Mode | Pacing | Display FPS | 1% low | ≥3 refreshes | Entry p50 / p95 (ms) | Originals | Stick p50 (ms) | Changes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Fast | 0 | 59.98 | 40.19 | 1.82% | 65.61 / 73.01 | 631 | 75.11 | 13 |
| Fast | 1 | 60.01 | 40.19 | 18.51% | 61.24 / 67.91 | 630 | 82.41 | 14 |
| Instant | 0 | 59.98 | 40.19 | 1.03% | 43.51 / 48.22 | 631 | 64.21 | 13 |
| Instant | 1 | 60.00 | 40.18 | 17.46% | 35.20 / 40.51 | 631 | 46.72 | 14 |

The tighter target brought the original forward by about one refresh in Instant. It also produced many more three-refresh intervals in both modes. The small stick samples and fixed test order limit conclusions about input latency. Keep the tighter target opt-in.

**P2, power measurements open.** Two 90-second 720p sweeps used midpoint response, pan estimation and the default pacing. Both returned 5,401 display timestamps from 5,404 submissions, 60.00 display FPS and 39.94 FPS for the 1% low. Android thermal status stayed at 0.

| Power policy | SR mean (ms) | SR graph mean (ms) | Battery temperature (°C) |
| --- | ---: | ---: | ---: |
| OEM | 7.34 | 3.45 | 38.5 → 38.8 |
| Experimental | 7.58 | 3.71 | 38.9 → 39.3 |

QNN accepted DCVS and HMX requests. The startup log moved from Low with a 500 µs timeout to Balanced with 4,000 µs. The experimental run started warmer. USB charging was active and all 179 samples from each GPU and NSP energy counter were zero in each Perfetto trace. Power savings remain unmeasured. Keep the OEM policy as the default.

### AV1 movies on dav1d

The 82 movies are AV1 at 2560x1440. Android's default sends AV1 to the phone's hardware decoder ([Movie pictures late: decoding on the player's thread, AV1 on the CPU](../../../docs/reference/movies.md#movie-pictures-late-decoding-on-the-players-thread-av1-on-the-cpu-android)), and other games keep it. This game's profile has `av1_decoder dav1d`: dav1d frame-parallel (8 task threads and 5 frames in flight on an 8-core phone), its arm64 assembly built into the Android host, each picture converted to RGBA on the decode thread and written into the image pool's tracked pages in one go (`hle_movie_av1.c`, `hle_codec_video.c`). Measured on the same Thor:

| Decoder | Driver | MV00_00 (opening) | NR14_00 |
|---|---|---|---|
| Hardware (`c2.qti.av1.decoder`) | Turnip | 23 fps for about 30 s, 290 dropped in the first 900 frames, then 30 fps | 22.5-23 fps, 521 dropped in 1,200 |
| Hardware (`c2.qti.av1.decoder`) | stock 512.676 | 24-25 fps, 409 dropped in 1,200 | not measured |
| dav1d frame-parallel | stock 512.676 and purple-turnip T30 | 30 fps, 0-1 dropped in 3,300 | 30 fps, 0 dropped in 1,500-1,800 |

- The hardware decoder's drops come from the game's thread: each long frame took 3,600-7,200 write-protection faults (about 50 ms of CPU) as the picture was copied page by page into the pool's tracked pages.
- Pad 3 (stock 512.800.77, dav1d): MV00_00 went from 16-23 fps to 30 fps with 0 dropped (video lag −9 to +64 ms); NR14_00 from 12.7-20.8 fps to 26.8-30 fps, with 12-22 frames in 300 still dropped in its heaviest stretches. The hardware decoder was not measured on the Pad 3.
- Levers: `DM_AV1_DAV1D_FP=1` / `0` overrides the profile; `DM_DAV1D_THREADS` and `DM_DAV1D_FRAME_DELAY` set the threads and frames in flight; `DM_AV1_RGBA_EARLY=0` converts on the game's thread instead; `DM_MOVIE_RGBA_NEON=0` keeps the scalar RGBA loop.
- Sound: the movies' music, sound effects and voices are separate game streams (`Sound/stream/`), cued by the video's time. With the pictures' own timestamps carried through the decoder, the sound effects and voices play with the movie (fitted against the reference streams on the Pad 3, and present on the Thor on both decoders). Not re-checked by an audio capture since.

### Rendering fixes

- The window textures (3840x2160 RGBA8 sRGB) share one image with an A2B10G10R10 target. The present read them in the image's format whenever the target made the image first: black turned blue and the rest purple or cyan, scene by scene. The present now reads a window texture in its own format (`DM_VK_PRESENT_OWNFMT`).
- An array of texture or sampler handles in a uniform buffer takes element k from base + 8k (2,792 such arrays in 1,097 of the game's shaders; `DM_VK_TEXU_ELEM`).
- A vertex attribute state bind replaces the whole attribute state, as the Metal backend does, so a vertex shader input past the bound count reads the zero buffer instead of an earlier mesh's attribute at the current stream's offset; that drew dark streaks across the class showcase (`DM_VK_VATTR_CLEAR`).
- On a cold start (no pipeline cache for the driver yet) the first dialogue's sky, with the far hills and trees, was black until a restart: the scene's load dispatches compute work once, and the dispatches were skipped while their pipelines were made in the background. A dispatch now waits up to 150 ms for its compute pipeline (`DM_VK_CS_WAIT_MS`); this game's took 2-71 ms on the Thor, and with the wait the cold start drew the sky (resolved 2026-11-18, Turnip T30). The skipped work is `Shaders/Lighting.bfsha`'s `35d12d6f98fa05e2` (the light grid) or `ef245f9e98d27313`: with those two alone skipped the sky was black (which of the two was not split).
- The light grid's compute shader `35d12d6f98fa05e2` lost the device at its first dispatch, at the title, on the Pad 3's stock driver; on Qualcomm's driver its subgroup operations run as one invocation (`subgroup_one_lane`, `DM_VK_ONE_LANE`); Turnip runs it as built.
- Qualcomm's own driver before 512.800 (the Thor's 512.676): no per-draw vertex input (`VK_EXT_vertex_input_dynamic_state`), which drew skinned characters as long spikes; the vertex input goes into the pipeline instead (`vka_dev.c`, `DM_VK_VIN_DYN`). And no pipeline prewarm by default: each pipeline there appears to hold about 6 MB of driver memory outside the process (MemAvailable against the pipeline count, with the prewarm list's about 650 pipelines in the class showcase against about 320 without it), so it is off there (`DM_VK_PREWARM`). The static vertex input adds pipelines of its own.
- On that driver per-draw vertex input also draws rigid pieces drawn with a skinning shader (bone inputs fed by the zero buffer) as flat blue shapes, and map pieces with an attribute past its stream's stride as black shards. Keeping it for every other draw fixes the picture but saves only about a tenth of the pipelines (about 510 instead of 550 by the dungeon load). So the vertex input stays in the pipeline for every draw on that driver (`DM_VK_VIN_DYN` unset), and the stock driver stays not recommended for play.

## Native 4:3 (Game settings › Aspect ratio)

`patches.py` `VARIANT_CUTS['43']` and the `game.tsv` row `variant 43 main 4:3` make a native 4:3 version (see [Native aspect variants](../README.md#native-aspect-variants)). Prepare rewrites `main` a second time into `<pack>/43/`; choosing 4:3 loads it (`DM_PATCH_VARIANT=43`) and shows the picture at 4:3 (`DM_VK_PICTURE_ASPECT=4:3`): it fills a 4:3 screen and gets side bars on a 16:9 one. 16:9 stays the default.

The game keeps its 1920x1080 window and scene; its cameras take a 4:3 aspect and its UI is laid out for a 1920x1440 screen squeezed into the frame. The words started as a `.pchtxt` for Eden-family emulators and were extended here:

| Group in `patches.py` | What it does |
|---|---|
| `_V11` | Camera aspect 4:3; UI projection squeezed; panes at the top and bottom moved to the 4:3 edges (the edge rule); the minimap's rotating centre left to the game; full-screen overlays stretched (the overlay rule); sliding menu containers anchored |
| `_SCISSOR43` | Clip rectangles (the minimap) squeezed like the rest of the UI |
| `_UI_V12` | Base Menu cursor (the `L_List` container is not scaled), dialog text in its box (`A_Contents` children not moved), tall half-screen dimmers (the shop's `Fade01`) cover the full height |
| `_UI_V13` | The Armorer's Buy/Sell and help panels keep their 4:3 heights while their empty parent panes slide |
| `_UI_V14` | Combat: the smoky bands behind the names (`Player_Fade` / `Target_Fade`) move with them |
| `_UI_V15` | The EXP panel no longer pops into place (its 422x4 sliding parent anchored); the army flag and smoke stay level with the names and battle report while `N_Player_Bg` / `N_Target_Bg` sit at y -80 (forecast, Blaze Arts) |
| `_UI_V16` | Level-up window: the unit's name stays in the panel header (`N_Status` children not moved) |
| `_UI_V17` | Unit details (X on a unit): the stat windows stay below the header (`L_UnitIn*` children not moved inside the stretched `L_UnitInfo`) |
| `_UI_V18` | Obelisks: the darkening `Fade` (1920x856) covers the whole 4:3 screen (overlay stretch); the Flame Lord art `UnitPub` is no longer stretched 4/3 tall |
| `_UI_V20` | Choice boxes: the choices stay together (`MenuItem*` children not moved) |
| `_UI_V21` | The talk window's key help (Text Log / Hide UI / Auto-Advance) no longer jumps up while it slides in or out (a parent within 4 of y 0 counts as at 0) |
| `_UI_V22` | World map spot info: not stretched, its backdrop sized to the 4:3 top edge, so the text and the ore list sit inside it |
| `_UI_V23` | Quest panels (quest offer, Quest List, Tutorials: `L_Info`): real proportions, top level with the list beside them |
| `_UI_V24` | Item and gift lists, Quest Complete / class mastered / ability learned, dialogue choices and history, Character Info when recruiting: not stretched; Character Info's left column moves up with the panel beside it. The result telops' `N_Pos` is told by its layout height (1200, no other pane is that tall), not its name, so a telop laid out before the game names it is not stretched either |
| `_UI_V25` | The lens flare pass's copy of the world-to-screen math takes the 4:3 half-height (meant for the battle unit icons, which `_UI_V37` places) |
| `_UI_V27` | Quest window: its contents stay in place in `L_Info` |
| `_UI_V28` | Quest window (offer / turn-in): window and frame keep their 16:9 place, right above the Report buttons; only an `L_Info` under a `Right` anchor (Quest List, Tutorials) moves to the top |
| `_UI_V30` | Checks by pane type and size, not name: a Parts pane is never stretched, and nothing inside a big panel part (>= 1080 tall, under 1896 wide: the quest window, Quest List, Tutorials) gets a layout rule, so the quest window's contents are never stretched or moved, also when the game lays them out before naming the part |
| `_UI_V36` | Storing an item when the inventory is full (`Common_SendUnitItem`): the unit header `L_UnitInfo` moves up to the top edge with the item list below it, so the list's top rows no longer slide under the header (every other `L_UnitIn*` pane keeps v11's exemption) |
| `_UI_V37` | UI placed on 3D positions follows its unit or spot: the game's world-to-screen helper (battle map unit icons, travel map spot names and its other callers) takes the 4:3 half-height, and the battle map's and the spot names' on-screen tests cover the 4:3 screen |
| `_UI_V38` | More UI on world points: travel map spot names, army status markers and army command menu, Dagsion NPC name tags and the World Map overlay (cursor, pins, status and impassable icons) keep their place near the top and bottom instead of jumping 180 toward the edge; the NPC tags take the 4:3 half-height; the travel map's spot effects, route arrows, roads, destination marker and encounter telop count the 4:3 bands as on screen; the travel map plates fade toward the 4:3 edges as at 16:9; the name tests (also v23's and v27's L_Info) read a pane name only up to its end, never the stale bytes after it |
| `_UI_V39` | The World Map's roads and road spots are not ui2d panes: the game draws them as sprites in 1920 x 1080 pixels through the engine's 2D sprite pass, whose viewport (main+0x19ce450) covered the whole frame. The viewport is now squeezed like the UI projection (on y at 4:3; the wide variant squeezes x), so the roads lie on the map instead of 4/3 as far from the centre. Only the World Map's batches are squeezed (sprite mode 3 with +0x20 0, as ProcGmapMap sets them): the load fades go through the same pass and keep the full frame (a squeezed fade left the map showing in the outer bands for a frame after every load) |

Movies: the game draws its movies over the whole 16:9 frame, which the 4:3 picture would show stretched tall, so the host hands their pictures over letterboxed (16:9 with black bars above and below: `hle_codec_video.c` `pool_native_write`, the image pools this game's AV1 movies come through; `DM_MOVIE_LETTERBOX=0` turns it off).

Checked screens: map HUD and minimap, world map, quest offer and Quest List, result telops after arena training, dungeon battles, movie subtitles, command menu, forecast, combat and Blaze Arts, EXP and level-up, unit details, items, quick settings, obelisks, Base Menu, shops, dialogue. Not yet checked: the end-of-chapter battle report. Cave torches miss some of their light pools at a distance in both aspects (likely the game's own light culling; open).

**Screen shape** (Aspect ratio › Screen shape): the same variant laid out for the game window's own shape from 1:1 to 16:9. The values that depend on the 4:3 shape (the camera's height over width, the UI's squeeze into the 16:9 frame, the 180 edge move, the full-screen stretch, the travel map's top edge, the obelisk darkening) are read from seven words of main that hold the 4:3 values (`patches.py` `_SHAPE_WORDS`); the host writes them for the window's shape at load (`game.tsv` `shape_table`, `loader.c` `shape_apply`). A window narrower than 1:1 gets 1:1, one of 16:9 plays as shipped, and one wider than 16:9 gets the 21:9 variant below, laid out for its shape (its own `shape_table` row). With the words at their 4:3 values the variant is word for word the 4:3 mod checked on a PC emulator. Checked on a PC emulator (Eden-family, the same words as a .pchtxt, the picture reshaped to each shape) at 1:1, 4:3, 7:5, 3:2 and 16:10: title, world map, World Map menu, tutorials and inventory, and at 1:1 a map battle (action menu, weapon choice, forecast, combat). Not yet checked on a phone, nor in dialogue at shapes other than 4:3.

**21:9 and wider** (Aspect ratio › 21:9, or Screen shape on a window wider than 16:9; `VARIANT_CUTS['219']`, `game.tsv` `variant 219`): the 4:3 mod turned on its side. The 3D camera takes the wider shape, so more of the field shows at the sides. The 2D layer is laid out 1080 x shape wide: the UI projection's squeeze goes on its x row, the scissor scales x, and the overlay rule and the obelisk Fade stretch on x. What sits in a side band at 16:9 (240 or more from the centre) moves (1080 x shape - 1920) / 2 outwards (300 at 21:9), so corners stay in the picture's corners and the middle stays in the middle; the y edge rule is off. Extra rules (`_WIDE_CAVES`, see `patches.py`; generated from the symbolic listing `wide.prog` by `genwide.py`, whose `--check` regenerates them from the game's main and compares every word): full-width leaf panes (bar backdrops) are stretched on x from the centre; a pane right under a top-level parent that lies in the opposite side band (the header's Gold / Renown block inside the left `N_Root` of `Common_Header`) moves to its own side; the battle minimap's `N_Map`, under a layout root the game places itself, moves to its side. The seven shape words hold the 21:9 values (shift = the side move, no y move, the travel map's top at 540); `shape_apply` tells a wide row from a tall one by those values and writes them for any shape from 16:9 to 4:1. Checked on a PC emulator (Eden-family, the same words as a .pchtxt, its 21:9 aspect) against the unmodded game at 16:9 on the same saves and keys: title, main menu, a map battle (unit panel, minimap and its clip, Avo/terrain bar, unit icons, ranges), dialogue, tutorial window, unit details, battle settings, Dagsion (HUD, date wheel, quest bar, minimap, buttons), Adventure Guide and Foresight, Base Map, Base Menu and the World Map. `shape_apply`'s values checked for 20:9, 21:9, 32:9 and 3.99:1. UI on world points (`_UI_V37` / `_UI_V38` lay it out for taller shapes through the world-to-screen helper's y): at a wide shape the helper keeps its 16:9 pixels, so the game's own on-screen tests stay right, and the UI it places from them is widened where its layout x is made: the travel map's spot names, army markers and command menu, Dagsion's name tags, and the battle map's unit info and hold icon on each unit sit on their point. The World Map: the map picture (`L_Img`, a part laid out 1474 x 1066 at x 220) moves with the side move to the right edge as at 16:9, and the pin layer and roads follow it (the game places them from it); the unit details' left column (`Battle_UnitInfoDetail` `Left`) moves to the left edge as one block. Known: between the menu and the map the map picture's own left edge (dark smoke, behind the menu at 16:9) shows as a faint step; the picture is 1474 wide and cannot cover both that gap and the right edge without scaling the map. Movies keep their 16:9 shape in the middle with black bars at the sides (`hle_movie.c` `md_pb_factor`, `hle_codec_video.c` `pool_lb_write`; `DM_MOVIE_LETTERBOX=0` turns it off); the writer was checked on its own, the movies themselves need the host (a phone). Checked on a phone (Retroid Pocket Nova, 4:3 panel, the picture letterboxed to each shape) at 16:9, 4:3, 16:10, 3:2, 20:9, 21:9 and 32:9: Dagsion, Base Map, World Map, Base Menu, inventory, Adventure Guide. The travel map's camera keeps its target a wider inset from the spots' box on both axes (x (3k - 2), depth (2k - 1), k = shape x 9/16), so the wider view never reaches past the map's slanted outer edge; checked on the phone at the four ends of the map at 20:9 and 21:9. Known: at 32:9 the travel map's terrain tiles in the lower corners are not drawn (the game picks the tiles to draw for a 16:9 view), so sky shows there. Load and menu transitions were captured in bursts (8 frames a second) next to 16:9: fades cover the whole picture at 4:3 and 21:9. Checked on the phone also: the travel map (spot names, army markers, roads) at 16:9, 4:3 and 21:9, and a map battle (unit icons on their units, terrain panel, item menu) at 16:9, 4:3 and 21:9. Not yet checked: combat scenes.


## Cheats

Current (2026-11-14, not phone-checked yet). [`cheats/DB93B0125F485060.txt`](cheats/DB93B0125F485060.txt), the profile's `cheats` row: an Atmosphère-format file for main build `db93b0125f4850601d61c3edde012f8e` (the file name is the build gate, as on a Switch), run by the host's cheat engine (`dm/host/hle_cheats.c`, [docs/reference/cheats.md](../../../docs/reference/cheats.md)) and offered under Game settings › Game options › **Cheats** like Ocarina of Time's ([dm/games/README.md](../README.md) `cheats`). All four cheats together are 272 words (the largest 101), under the 0x400 words a Switch runs when every cheat of a file is on (and each under its 0x100). The layout comes from a read-only study of the build's code (disassembly of `main`; [code] = shown by an instruction, [guess] = not):

- **Units [code]:** `[main+0x220A350]` is the UnitPool (made once at boot by `main+0x669520`), `[pool+0x38]` its current block of 250 `game::Unit` of 0x8B0 bytes. A unit's force is the byte at `[Unit+0x1B8]+0x10`; the game's own test (`main+0x1197f50`) counts forces 0, 4, 5, 6 and 7 as the player's, 1 to 3 are other sides, 9 the free list. The army and the enemies share the block, and slots are not fixed per character (a load fills them in force order), so every party cheat loops over the 250 slots and writes only units of a player force: a null descriptor, or one that cannot be read, is skipped (the id is read into a register that starts at 0xFF). The pool not made yet: the loop is skipped.
- **Gold 9,999,999 [code]:** `[main+0x220AB10]` (the `GameUserData` object) `+0x48`, s32, which the game itself clamps to 0..9,999,999 (`GainGold`, `main+0x10f9f20`). Written each pass while on (a set, not "infinite"). That it is the value saved with the run is a [guess] (the only gold field the natives touch).
- **Party: all stats at cap [code]:** a stat is `min(base + gained + terms, cap)` (`main+0x6def30`: base PersonData `+0x1C2+2k`, gained Unit `+0x1D4+2k` (s16, k = 0 HP, Str, Mag, Dex, Spd, Lck, Def, Res, Cha), a class and level-row term, cap PersonData `+0x232+2k`, with a class its cap lowered to the class's and its bonus added). The cheat writes each gained value = the person's own cap from its PersonData (`[Unit+0x188]`), so base + gained reaches the cap and the game's own clamp shows the stat at its cap, with a class too; nothing above a value from the game's data is written. Max HP rises with it, current HP does not.
- **Party: max level and EXP (experimental), open:** Unit `+0x1F8` is the total EXP (u32) and `+0x1F2` (u8) the level derived from it through the level table, the vector at `main+0x2219A18` (`main+0x8b4a00` sets EXP, clamped to `table[min(count, 99) - 1]`, and looks the level up; `main+0x6d7664` sets a level, capped at 99, and its EXP `table[level - 1]`). The cheat writes level n = min(count, 99) and EXP `table[n - 1]`, read from the table at run time. A level set this way skips the level-ups' stat gains (stats are not recomputed). Open: class level caps or promotion rules elsewhere (not traced).
- **Party: max weapon/class EXP (experimental), open:** 13 slots, u16 EXP at Unit `+0x202+2j` and a u8 rank at `+0x21C+j` (j = 0..12), raised by `main+0x6d52c0` only for the slots whose bit is set in the PersonData's u16 mask `+0x262`, clamped to `table[min(count, 12) - 1]` of the vector at `main+0x2219A58`, the rank looked up in it. The cheat writes, for the mask's slots only, that EXP and rank min(count, 12). Open: which weapon or unit type each slot is (the community table's names are not shown by code), and what a rank changes beyond weapon use.
- **Not made: current HP refilled.** Max HP is not stored: each read computes it (`main+0x6dec50` → `0x6def30`) with a class picked by the game's mode (`Unit+0x198`, `+0x190` and the user data's `+0x38`), which the cheat VM cannot follow safely, and the game does not clamp current HP when it reads it (`GetHp` is a plain load; only `SetHp` and the battle write-back at `main+0x7a29dc` clamp). A value above the true maximum would stay on screen and in battle, so there is no HP cheat.
- **Open, all party cheats:** which of forces 0, 4-7 is deployed, reserve or dead (all are the player's; a phone read of the force byte would name them); during `ProcSaveRestore` (`main+0x881540`) `[pool+0x38]` is a temporary block, which the cheats then write instead (whether it is kept is not traced); the convoy, renown and Karma shards have no simple chain (not made).
- **Build-specific:** `main+0x220A350` (UnitPool), `main+0x220AB10` (GameUserData), `main+0x2219A18` and `main+0x2219A58` (the EXP tables), and `main+0x2231828` (the Transporter, convoy; not used yet) hold only for build `db93b012…`, and the Unit, PersonData and pool offsets may move in another. For a new build, `scripts/cheat_anchor.py` can anchor the singletons to the code that reaches them (both are loaded by adrp + ldr from hundreds of sites) and `dm/tools/nso_fnmap.py` carry the functions; recheck the offsets by disassembly, then name the new file after the new build.
- **Tests:** `dm/tools/tests/test_cheats.py` (the file is Atmosphère-strict; every program spelled out opcode by opcode from the offsets above; the values) and `dm/host/tests/t_cheats.c` (the file itself run on a fixture of the table: only units of player forces change, enemies, the free list, a unit without PersonData or with an unreadable descriptor do not; empty tables write nothing).
