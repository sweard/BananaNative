# Xenoblade Chronicles 2 – Nintendo Switch 2 Edition

Program `0400E95004038001`, version 3.0.1, SDK 21.4.4 (Ounce), Monolith's engine, NVN2 and Wwise audio.

## Android profile

The merged base (`v0`) and update `v1114112` use the same four module build IDs and the same 22,561 shader keys. Both use the 3.0.1 display settings, the engine interval and the full shader facts including early fragment tests. The targeted scan includes the add-on sources in `shader_files.tsv`. Turnip and FSR 3.1 are the upstream recommendations. The phone output choices and Vela options remain available.

The upstream profile reached about 38–42 FPS at Argentum Bazaar on Adreno 830 with Turnip v27.0.0-R4-patched, compared with about 21 FPS on the system driver. The Turnip run used FSR 3.1 (960×540 to 1280×720), 22:9 Hor+ with centered UI, a 60 FPS cap and a 32 MiB pool threshold. The integrated profile keeps the local 30 FPS engine target and 256 MiB low-memory threshold measured below. It accepts DLSS inputs down to a quarter of the output size. The combined settings have not been measured on device.

## Aspect ratio

Game settings › **Aspect ratio** (`game.tsv` `aspect` rows: `21:9`, `4:3`, `10:9`, `1:1`, plus the launcher's automatic **Screen shape** option matching the device display via `DM_VK_PICTURE_ASPECT=<w>:<h>`) is implemented in `dm/host/android/xc2_wide.c` using 7 observation gates (`OBS_XC2_WIDE = 49`) in [`patches.py`](patches.py) for `main` `v1114112` (`8bef68ed1eebc24bf7278040e63b83f6`):

- **3D camera:** `ml::ScnRenderCam::update` (`main+0x7b8fec` stores freshly computed `aspect = w/h` to `[x19,#0x600]`, `main+0x7b94c0` stores freshly computed `fovy_rad` to `[x19,#0x604]`, before the `tanf` calls at `0x7b95d0` / `0x7b95f4`). Wider pictures use **Hor+** (vertical FOV kept); narrower pictures use **Vert+** (horizontal reach kept via `ws_vertplus_half`).
- **2D UI layer:** `ml::LayoutRenderer`'s five `SetViewport` call sites before `bl #0x8eb180` (`main+0x924de4`, `0x924e60`, `0x924eec` using `s0, s1` and `main+0x925104`, `0x9251ec` using `s1, s2`) center 16:9 screen targets (`>= 1279×719`) in the middle 16:9 of the picture, keeping 1:1 proportions and preserving 3D-to-HUD marker alignment with the unchanged 16:9 `fw::Camera`.
- Callback regression test: `dm/host/tests/t_xc2_wide.c` (7 shape cases covering opt-in, build check, `21:9`, `42:19`, `4:3`, `1:1`).

**Open in upstream testing**

- Daytime Argentum Bazaar shows a sharp bright rectangle that fades at dusk (`17:43`–`18:18`) and disappears at night (`19:44`). Verified independent of `xc2_wide.c` (`16:9` vs `22:9`), `DM_VK_DLSS` (FSR 3.1 vs bilinear), Turnip vs Qualcomm, `DM_VK_NDSR=4` vs `1`, compute (`stage 5`), and geometry (`stage 2`); exact fragment shader key bisect remains.

### Frame rate (3.0.1, Android)

**30 FPS by default** to reduce heat. Choose the game's own rate or 60 in the frame-rate panel to undo it. The December 12 test originally used a per-title `DM_FPS_LIMIT=30`. That wait alone slowed presentation while the game still advanced one 60 Hz tick per frame. Remove that override when upgrading and prepare the game again if the old main fixups lack `MONOLITH_INTERVAL`.

The game sets interval 1 at startup. The wait, elapsed-time reader and setter in this build match the reviewed NVN2 implementation in `monolith_fps.py`. The rewriter derives their shared interval at main+0xe95460 from relocations. The host sets it to 2 for `fps_target 30`, so each game frame advances two ticks. On Turnip, the first Torna battle tutorial switched live from 30 to 60 and back. The last two 60-frame samples took 16.66 and 33.32 ms per game frame, respectively. With frame generation on, the corresponding presentation rates were 120.0 and 59.9 FPS. The opening narration reached the same subtitle about 22 seconds after confirming difficulty under both limits. Narration alone does not measure gameplay speed.

### Resolution on the test phone

Phone optimized is the default when neither the game nor the global settings have a saved resolution. The mode picker in Game settings and Display applies at the next launch. At 3168×1440 the 16:9 picture fits 2560×1440. Phone fits that aspect ratio within the display, with a minimum of 1920×1080 and a maximum of 3840×2160. Handheld always allocates its 1920×1080 active picture. Scene sizes can change during play.

| Mode | Scene input → temporal output | Active picture | Guest window |
|---|---|---|---|
| Phone optimized | 1024×576 → 1536×864 | 2560×1440 | 2560×1440 |
| Docked (original) | 1024×576 → 1536×864 | 3072×1728 | 3840×2160 |
| Handheld | 792×444 → 1280×720 | 1920×1080 | 1920×1080 |

The 3.0.1 display table starts its maximum window at main+0xc346bc. Changing just that pair left a 3072×1728 crop and stretched the edges. Changing the console pair too gave 856×480 into 1280×720. Phone keeps the reference dimensions at the scene setup (main+0x7cfd30), scale rounding (main+0x85f0dc) and preset 7 checks (main+0x83f830). In the first ship tutorial on Turnip with FSR 4 NPU and 2× frame generation the picture, target and dialogue fit. The two format 0x25 window images went from 33,316,864 to 14,819,328 bytes each (35.3 MiB less for the pair). This comparison measures the image requirements, not process memory.

**Handheld window, verified on Turnip 27.0.0-R3.** At the title screen both the old 2560×1440 window and the fixed 1920×1080 window showed 30.1 game FPS and 60.2 presented. The two output images now require 8,392,704 bytes each, saving 12.3 MiB together. A separate game pool placed in full shrank from 1,368 to 933 MiB. With 261 images in both samples, the Vulkan allocation counter for placed pools, images and scratch fell from 3,495 to 3,048 MiB. Process RSS was not sampled at matching points. LSFG now creates only the 1920×1080 chain (24.1 MiB), avoiding the temporary 2560×1440 chain (41.6 MiB). SGSR 1 scales the result to the display.

**Open — Phone optimized in Torna.** With Turnip 27.0.0-R3, FSR 4 NPU and 2× frame generation, the title screen reached 30.1 game FPS and 60.2 presented. In the forest tutorial the target, characters and HUD fit. The first attacks measured 29.9 game FPS and 59.8 presented over 60 frames. Later five-second windows fell to 25.1–25.4 game FPS. The smaller window alone does not sustain 30 FPS here.

**Direct FSR 4 NPU output, measured on Turnip 27.0.0-R3.** A temporary test build matched the DLSS destination to the subsequent NDSR input by frame and texture serial. For 1024×576 scenes it wrote the reconstructed color and source alpha to the 2560×1440 output at that dispatch, omitting the 1536×864 intermediate and linear enlargement. With a 30 FPS target and 2× LSFG in the Torna forest tutorial, 60-frame samples measured 25.4–29.9 game FPS on the original path and 16.7–17.2 with direct output. Median logged HTP execution time for that input rose from 15.66 to 32.45 ms across the two runs. The captures came from separate playthroughs.

At exactly 2.5× on both axes, [the Vela bridge](../../gfx/vk_android/vela/bridge.cpp) selects Ultra Performance. Its 1280×720 feature grid needs four overlapping 800×452 tiles, with a GPU submission and HTP call for each. The original 1536×864 output uses one Performance graph. Keep the original path.

**Single-graph 1440p follow-up on the same device.** The second direct-output test changed only the model selection at the 2.5× boundary. The bridge logged `FSR4 target 2560x1440 performance network, native 1440p HTP` for 1024×576 input. The `nf4_k1h_720_1440p.bin` graph covers the entire 1280×720 feature grid in one call. Median HTP time fell to 24.43 ms (24.7% less than the tiled path). The title screen measured 22.5 game FPS. Torna forest tutorial samples measured 18.3–20.1 game FPS and 36.6–40.1 presented (50.1–51.2 ms per game frame). The latter run stopped at a battery temperature of 40.5 °C after two tutorial samples and one attack sample. These runs differ in timing and temperature. The single graph still missed the 33.3 ms frame budget. Both direct paths were temporary experiments.

**1080p FSR 4 with SGSR 1, initial experiment.** For 1024×576 input the same Performance graph used at 1536×864 covers 1920×1080 in one call with direct HTP buffers. A temporary build applied SGSR 1 while combining the reconstructed color with the source alpha, then ran 2× LSFG at 2560×1440. The median of 33 HTP samples was 15.69 ms (15.08–16.54 ms), close to the original 15.66 ms. Three 60-frame samples in the forest tutorial measured 25.7–27.0 game FPS and 51.4–53.0 presented (37.5–38.7 ms per game frame). This path reconstructs 56% more pixels before the final enlargement but still exceeds the 33.3 ms frame budget. The captures differ in camera position and timing, so the image quality gain remains unverified. The default path is unchanged.

### Optional 1080p + SGSR 1

In Game settings, select **Phone optimized** and **FSR 4 (NPU)**, then enable **1080p + SGSR 1** under Game upscaler. It defaults to off and applies at the next launch. At the tested display size the color path is 1024×576 → 1920×1080 → 2560×1440, with 2× LSFG at 2560×1440. The 1536×864 guest texture remains available to other readers and supplies alpha. Docked, Handheld and FSR 3.1 keep their existing paths.

**Open — 30 FPS in the Torna forest.** Before tuning submission size, on Turnip 27.0.0-R3 the title reached 30.1 game FPS and 60.3 presented. In separate tutorial runs the three 60-frame samples ranged from 26.4 to 28.8 game FPS at default quality and 25.6 to 28.7 with the option on. Median replay GPU time after frame 2550 rose from 10.30 to 11.62 ms (11 and 10 profiled frames). The final SGSR 1 dispatch took about 0.65 ms versus 0.15 ms for the linear blit. The 3840×2160 pass among the slowest steps during the transition was absent from the slowest steps in the fight.

With the option on, the median wall time inside the FSR 4 bridge was 21.34 ms, including 15.70 ms of HTP work. The remaining time includes waiting for preceding GPU work. Adding the entire GPU time to the bridge time would double count that work. Frame generation averaged about 1.9 ms of GPU time in the last sampling window. The two runs differed in temperature, timing and draw count.

**Earlier GPU submission, enabled with the option.** A live comparison held the first tutorial prompt at 1,391–1,393 draws per frame. Two 60-frame samples per setting took 38.31–38.60 ms with 600 draws per part, 36.01–36.22 ms with 128, 36.43–36.51 ms with 256 and 36.37–36.43 ms with 96. Switching back to 600 took 38.23–38.75 ms. With 128 the bridge time outside HTP fell from about 6.4 to 4.2 ms, while total GPU time stayed near 13 ms. In the subsequent battle at about 1,980 draws, changing from 600 to 128 reduced frame time from 41.39–41.46 to 39.57–39.81 ms. Individual samples reached 30 FPS, but the battle still missed that target. The profiler disables the separate command encoder on sampled frames.

### CPU draw replay in the first Torna battle

**Measured on Turnip 27.0.0-R3 with 1080p + SGSR 1.** A temporary build switched [single-level view reuse](../../../docs/reference/rendering.md#repeated-sampled-view-lookups-for-single-level-attachments) on and off at the same battle prompt. The scene held at 1,979–1,980 draws per frame with zero skipped. Only complete five-second windows within a setting count for CPU time. The frame times come from separate 60-frame samples.

| View reuse | View cache hits | CPU draw replay per frame | Descriptor binding per draw | Game frame time |
|---|---:|---:|---:|---:|
| Previous behavior | 75% | 13.5 ms (1 window) | 2.23 µs | 39.52–39.99 ms (2 samples) |
| Single-level attachments | 92% | 11.6–11.9 ms (2 windows) | 1.62–1.71 µs | 39.19–39.55 ms (3 samples) |

Keeping the cache across non-final image reference drops as well raised hits to about 98% but took 11.9–12.1 ms of draw replay. That experiment was left out. The separate command encoder ran concurrently for 12.5–12.9 ms per frame with single-level reuse. Frame times overlap across settings and remain above the 33.3 ms budget.

**Final build, live upscaler comparison.** Another run held a busier combat prompt at 2,243–2,244 draws per frame, zero skipped. Phone optimized, 1024×576 input, 2560×1440 output, 128 draws per part, a 30 FPS engine target and 2× LSFG stayed fixed. The sequence was 1080p + SGSR 1, GSR 2, standard FSR 4, GSR 2, then 1080p + SGSR 1 again.

| Upscaler | Game frame time (60-frame samples) | Game FPS (complete five-second windows) |
|---|---:|---:|
| GSR 2 | 33.23–33.25 ms | 30.1 |
| FSR 4 NPU | 39.56–40.09 ms | 25.1–25.3 |
| FSR 4 NPU with 1080p + SGSR 1 | 40.78–41.02 ms | 24.4–24.9 |

Both GSR 2 visits reached the target. The median span from the start of recording to GPU completion was about 15 ms on GSR 2 and 39–41 ms on FSR 4. This comparison includes synchronization and changes in CPU and GPU execution. The earlier 60 FPS tutorial sample used GSR 2 at 1,389 draws per frame with the engine set to 60. Sustained 60 FPS in the heavier battle remains untested.

### GSR 2 output on the test phone

Select **Phone optimized** and **GSR 2** in Game settings. Its Resolution row takes effect at the next launch. Original keeps the game's 1536×864 temporal image as the source of the final enlargement. **1080p + SGSR 1** is available above 1080p. **Phone 1440p** is offered for a 2560×1440 window and uses the 1440p result directly. All three paths used 1024×576 input in the tested battle. **Handheld** and **Phone optimized** store separate choices. Both default to Original. Docked and the separate FSR 4 option are unchanged.

For **Handheld**, select **GSR 2** and **Direct 1080p** in the upscaler's Resolution row. GSR 2 reconstructs the 792×444 scene at 1920×1080 and uses that image directly for the window. It keeps a 1280×720 copy for other game readers. The screen scaling setting still controls the final presentation on larger displays.

**Handheld on Turnip 27.0.0-R3.** The first Torna battle ran at 30.0 game FPS in complete five-second windows with 2× LSFG, switching from Direct 1080p to Original and back at the same prompt. Median GPU busy time was 8.7, 7.9 and 8.7 ms respectively. The 60-frame samples reported 1,768–1,769 draws per frame with none skipped. Grass blades and fern edges looked clearer at 1080p in the stationary captures. Motion stability and sustained heat remain untested.

**Turnip 27.0.0-R3, first Torna battle.** A temporary build cycled through the three paths twice in one run at 1,994–1,996 draws per frame, a 30 FPS target and 2× LSFG. The table uses complete five-second windows with 128 draws per part. Memory is the increase over Original in Android's GL mtrack counter, sampled after each capture.

| Reconstruction | Game FPS | Median GPU busy time | Extra graphics memory |
|---|---:|---:|---:|
| Original | 30.0 | 10.2 ms | — |
| 1080p + SGSR 1 | 30.0–30.1 | 11.2 ms | 23.3 MiB |
| 1440p direct | 30.0 | 11.7 ms | 72.3 MiB |

At the default 600 draws per part all three paths also reached 30.0 FPS. The 1440p median span from recording start to GPU completion fell from 21.7 to 15.0 ms at 128 draws per part in this short comparison. The default batch size was kept. Battery temperature ranged from 38.3 to 39.0 °C across the samples. The sequential run does not isolate sustained heat by setting. Later areas, motion artifacts and long sessions remain unverified.

**Final build.** Starting at 1440p, then switching to 1080p + SGSR 1, Original and back to 1440p at 600 draws per part gave 30.0–30.1 game FPS in complete five-second windows at 1,906–1,907 draws per frame. The 60-frame samples reported zero skipped draws. GPU busy medians were 12.6–12.7 ms at 1440p, 12.1 ms at 1080p and 11.2 ms at Original. The battery reached 40.2 °C by the end of the run. These were temporary environment overrides on the test app.

## Android bring-up

The merged base package is selected as `v0`. Its Android survey found seven add-ons and 28,446 RomFS files. The four loaded modules match the [upstream 3.0.1 build](https://github.com/seedds/nxnative/tree/56cb4558b88e18bc01017b61d7f34996265ac768/dm/games/0400E95004038001). The host and the loaded modules supply the imports from the omitted DLSS and C runtime modules.

The earlier Android profile reserved a 128 GiB alias region for two 60 GiB requests. On this main build, `nnMain` repeats the region initialization performed by `nninitStartup`. The upstream [build-specific patch](patches.py) skips that second request, so a 64 GiB alias region suffices. Re-prepare older packs to apply the cut and aspect-ratio gates together. The NPDM declares 96 MiB of system resource.

### Shader coverage

The base and add-on scan indexed 22,561 shaders, including 33 compute programs, with 16,955 vertex/pixel pairs and three vertex/geometry pairs. All 392 shader keys requested in the first Turnip run are in the map. The six embedded stages in `main` were found through their SLCT records. The scanner reported 25 unreadable add-on effect or event files; their coverage remains open. The phone runs below used the on-demand layer. The updated test APK unpacked the full index on the phone. The game settings, shader map, compute facts and both pair tables matched the source files by SHA-256.

### First device runs

On a Snapdragon 8 Elite Gen 5 phone (Adreno 840), both Turnip 27.0.0-R3 (Vulkan 1.4.368) and the system driver (Vulkan 1.4.295) reached `nnMain` and drew the Chinese Switch 2 Edition information panel. The first run used a code-only Android pack and the on-demand shader layer. The host created a 3840×2160 game swapchain. These first runs exercised the main game. The separate Torna test is described below.

With the corrected profile and a 30 FPS limit, the system driver drew Rex, the King Crustip and the ship through the battle. Three consecutive five-second samples during the tutorial measured 30.2, 29.8 and 30.2 FPS. The battle ended, the game loaded the next scene, and Rex's subtitled cutscene played. Later areas and save/reload remain untested.

### Torna expansion (opening picture resolved)

The original DLC opening showed a flat blue background behind its logo and Chinese subtitles. The on-demand layer had published 457 of the 1,263 shaders requested by the end of the run. A prepared library built from those requests and the profile's vertex/pixel pairs supplied 5,066 shaders (5,069 validated Vulkan modules). The launcher's compiled profile and the library both used the full shader inputs digest `f727f06fee69`. This library is a tested subset of the 22,561-key map.

With the prepared library alone, the system driver still exited while switching to Torna, even with inline replay. After fixing recorded NVN2 program bindings, both drivers reached the expansion's title and opening sequence on separate test saves. On Turnip with the default replay worker, matching Chinese subtitles put the before and after frames at the same point in the narration. The opening map now renders under the logo where the old frame was flat blue. Consecutive five-second samples in the opening measured about 30 FPS with the 30 FPS cap.

The system driver with inline replay also drew the map and logo. Android subsequently reported a low-memory exit for that game process. The first DLC battle on Turnip is described below. Coverage of later battles and events, including the 25 unreadable files, remains open.

### Torna opening memory on Turnip

On the Adreno 840 test phone, two cold starts used Turnip 27.0.0-R3, the prepared shader library, the default replay worker, a 30 FPS cap and 16 MiB pool granules. Only the pool size at which Vulkan starts placing touched granules (`DM_VK_PLACE_PART_MB`) differed. Both runs drew the parchment map and logo at the same Chinese subtitle. The table covers 12–42 seconds after confirming the difficulty, with nine process memory samples and five complete five-second frame-rate windows per run.

| Pool threshold | Process PSS, median / highest sample | Lowest system MemAvailable | Frame rate |
|---|---:|---:|---:|
| 1024 MiB | 6857 / 6867 MiB | 465 MiB | 29.4–30.0 FPS |
| 256 MiB | 6387 / 6435 MiB | 1043 MiB | 30.0 FPS |

The opening pool reports counted 105 whole pools at 1024 MiB. At 256 MiB they counted 101 whole pools and four placed by parts. This comparison covers one opening per setting on Turnip. The system driver's low-memory exit and memory use in later playable scenes still need separate measurements.

A separate 256 MiB run sampled the main title, Torna title and two points in the opening. Each of the four largest-image lists contained the same 13 GPU-written 3072×1728 images, about 316 MiB combined. Their recorded last use stayed at frame 10 or 11 through frame 4276. The two held 3840×2160 images were last used within two frames at every sample. The opening cache classified 747 MiB as retained because the GPU had written the contents.

Skipping the opening narration reached the first forest battle on Turnip. The player could draw a weapon and fight the level-two enemy. Across 19 samples from the battle, game-process RSS was 6065–6179 MiB and PSS was 5938–6050 MiB. The prepared shader subset still reported missing stages in this run.

With `DM_VK_BIGIMG_MB=20`, first-write records for the 13 images showed ten colour clears, one depth/stencil clear and two render-target bindings. For each image the game later created 1536×864 and 1024×576 textures over the same guest storage base, with separate Vulkan images. Through frame 4344 in the battle, the 13 originals' recorded last-use frames remained 10 or 11 and their combined sampled-draw count stayed at 12.

In a separate run, `DM_VK_IMG_SUPERSEDE=1` marked 119 images by the first battle. The automatic cache budget admitted all of them. Setting `DM_VK_IMG_LIMIT_MB=1024` live at frame 3206 triggered one 23.4 ms prune. The cache released 22 images (262.6 MiB), including 13 marked as superseded. The forest, characters, enemy and damage numbers were visible afterwards. Median process PSS was 6285 MiB in the 15 seconds before the change and 6262 MiB 10–30 seconds afterwards. Complete five-second frame-rate windows after the change ranged from 27.8 to 30.0 FPS. This short run does not establish a sustained process-memory saving or rendering correctness in later scenes.

A repeat held the first forest battle tutorial on screen and sampled Android graphics accounting alongside the allocator. The same live cache limit evicted 23 images (282.9 MiB) in 35.1 ms. Dedicated Vulkan image allocations fell from 780 to 499 MiB. The eight shared allocation blocks stayed at 512 MiB total. The table uses the last sample before setting the limit and two samples after it, all in MiB.

| Counter | Before | After 3 s | After 40 s |
|---|---:|---:|---:|
| Android graphics driver accounting (`dumpsys meminfo`, GL mtrack) | 1374.8 | 1093.5 | 1093.5 |
| Android GPU service, game PID (`dumpsys gpu --gpumem`) | 2909.5 | 2628.2 | 2628.2 |
| Process RSS (`smaps_rollup`) | 5979.9 | 5959.1 | 5964.4 |
| Process PSS (`smaps_rollup`) | 5845.5 | 5829.5 | 5834.8 |

Both graphics counters recorded the same 281 MiB decrease. They overlap and should be compared separately. The game's overlay reads process `VmRSS`, which captured only a small change at this point. The player resumed combat after the 40-second sample.

### Follow-up with the engine at 30 FPS

The profile lowers the pool threshold to 256 MiB on devices with at most 12 GiB of RAM. The 15,075 MiB test phone uses a per-title `DM_VK_PLACE_PART_MB=256` for the same setting. With inline replay, Handheld and FSR 3.1, the system driver reached the forest battle on the separate test save. The earlier low-memory exit did not recur on that route. The changes in graphics settings and timing prevent attributing the result to the threshold alone.

On Turnip in Docked, the forest tutorial with `DM_VK_IMG_SUPERSEDE=1` and a live 1024 MiB image limit repeated the eviction test with `DM_VK_PRUNE_MS=2`. The first slice took 3.8 ms (the budget is checked between evictions). Across 150 captured frames the longest took 34.51 ms, slightly over 33.33 ms. Dedicated image allocations fell from 809 to 534 MiB, the shared blocks stayed at 512 MiB and GL mtrack fell from 1417.3 to 1142.9 MiB. The party defeated the first enemy and reached the next group. GL mtrack was then about 1128 MiB. The cache limit and supersession remain test settings only.

### Phone mode memory in the first Torna battle

**Measured with the existing mode 1, before the per-candidate budget change.** Turnip 27.0.0-R3, Phone optimized, GSR 2 direct 1440p, 30 game FPS, 2× LSFG and 256 MiB pool threshold. At the combat prompt 15 of the top 16 images were 3072×1728 targets last used at frame 11 (356.3 MiB, 13 sampled draws in total with `DM_VK_BIGIMG_MB=16`). With `DM_VK_IMG_SUPERSEDE=1` and `DM_VK_PRUNE_MS=2`, setting `DM_VK_IMG_LIMIT_MB=1024` at frame 3723 evicted 23 images (308 MiB), 21 marked superseded. The first eight took 6.4 ms. The longest of 91 captured game frames starting at the switch was 33.72 ms. The 39.62 ms outlier in the capture preceded the switch.

| MiB | Before | After | Combat resumed |
|---|---:|---:|---:|
| GL mtrack | 1518.3 | 1216.7 | 1216.7 |
| GPU service, game PID | 5957.3 | 5655.7 | 5659.7 |
| Android dumpsys total PSS | 6594.5 | 6267.9 | 6281.7 |

These counters overlap. The forest, characters, enemy and damage numbers remained visible. Frame 5683 reported 30.0 game FPS and no skipped draws over 60 frames. This short run does not validate the new [targeted mode](../../../docs/reference/memory.md#one-frame-render-targets-retained-after-a-resolution-change) or later area changes.

**Pool census.** Both large pools had flags 0x0a4 and were placed whole on address queries. At present 300 the 1024 MiB pool had 27 textures covering 56.9 MiB, with a high-water mark of 86.9 MiB. The last logged high-water mark in combat was 118.8 MiB. The 1367.9 MiB pool had 516 textures covering 774 MiB and a high-water mark of 1331.1 MiB. Neither reported buffers or virtual mappings at present 300. Coverage measures registered ranges. Indirect access and later allocations remain open, so no pool size or placement policy was changed.

### Field lighting after loading a save

**Reproduced on Turnip 27.0.0-R3.** In the main story field, hard-edged dark patches covered the cliff and road before opening the save menu. Moving the camera kept the patches in world space. They persisted in Handheld and Phone optimized, with frame generation off, with linear scaling and with image retirement off.

The 512×288 RG32Uint pass in Phone optimized writes the probe list. Removing only `shd_lgt.wishp` var3.219 (`255a55e526fd8840`) exposed the cliff. Restoring it brought the patches back. Removing the whole group also removed much of the scene's lighting. The replay already used NVN and Vulkan logic operation 7 (OR), unlike the [original game's Metal issue](../../../docs/reference/rendering.md#logic-operations-through-a-library-of-its-own). The fragment module used `OpAtomicOr` without early tests. Enabling early tests in a diagnostic build restored the cliff with the probe draws in place.

The 3.0.1 SDK accessor at sdk+0x66c180 reads control +0xa3. The extracted pixel controls set it on 360 light shaders and three post-processing shaders. The [NVN2 early-test fix](../../../docs/reference/shaders.md#nvn2-early-fragment-tests-and-storage-image-writes) uses the shader's own control flag. Existing libraries need rebuilding.

**Resolved on the tested route.** All 22,586 modules of the rebuilt 22,561-shader Android library passed Vulkan 1.3 validation. All 363 flagged NVN2 pixel modules used early tests, none replaced depth, and all 360 light modules retained their atomic OR. In the earlier 5,066-shader subset only the 13 flagged base modules changed. With the normal replay, Handheld, GSR 2 direct 1080p, 2× LSFG and image retirement off, the Gormott cliff rendered correctly after loading, the confirmation and completion dialogs displayed, and the cliff remained lit on return. The last 60 frames after saving averaged 30.1 game FPS and 60.2 presented with zero skipped draws.

### Main story field after loading a save

**Measured on Turnip 27.0.0-R3.** Two cold launches of the same test build used fresh copies of the same save, the initial camera position, Phone optimized, GSR 2 direct 1440p, 30 game FPS, 2× LSFG, a 256 MiB pool threshold and automatic image budgets. The only change before measurement was [retirement of replaced targets](../../../docs/reference/memory.md#one-frame-render-targets-retained-after-a-resolution-change). Neither run reported memory pressure. The figures below are snapshots at frames 1039 and 1043. The Android counters overlap and must not be added.

| MiB | Mode 0 (default) | Mode 2 (experimental) |
|---|---:|---:|
| Image cache | 1287 | 744 |
| Working set | 456 | 454 |
| Dedicated image allocations | 781 | 238 |
| GL mtrack | 1590.1 | 1046.7 |
| GPU service, game PID | 6031.1 | 5502.3 |
| Android dumpsys total PSS | 7173.9 | 6533.5 |

Mode 2 retired 43 images (543 MiB) during startup, at most one per frame. The longest single release took 2.72 ms. After loading, both runs reported 30.1 game FPS, 60.2 presented and zero skipped draws. Separate 112-frame samples had median / maximum times of 33.24 / 33.57 ms and 33.25 / 33.90 ms, respectively. These samples exclude the releases. After a short walk in mode 2 the cache was still 744 MiB. A return trip and later battles remain untested.

**Separate pool census, present 1100.** With occlusion counting off for a rendering diagnostic, the 1024 MiB pool had 27 textures covering 56.9 MiB and a high-water mark of 86.9 MiB. The 1367.9 MiB pool had 536 textures covering 774.0 MiB and a high-water mark of 1331.1 MiB. Both still reported zero buffers and zero virtual mappings. Exclude the census stall from frame timings.

### Android adaptation TODO

Use the [Torna opening and first-battle measurements](#torna-opening-memory-on-turnip) as the baseline for these memory tests.

- [x] Compare modes 0 and 2 with automatic budgets at the [same field save](#main-story-field-after-loading-a-save) and capture a late pool census separately.
- [ ] Repeat both modes on a matching route with fast travel away and back. Check the scene on return and count any recreations of retired targets.
- [ ] Repeat the save menu round trip on the same camera. With the full library in Handheld, the first visit increased the image cache from 856 to 964 MiB and total PSS from 6310 to 6396 MiB. Check whether later visits reuse the allocations.
- [ ] Validate the 256 MiB pool threshold beyond the opening. Compare it with 1024 MiB along the same route through the first battle and the following scene on Turnip and the system driver. Keep 16 MiB granules and the 30 FPS cap. Compare peak process PSS, minimum system `MemAvailable` and frame times, and check whether the system driver still exits under memory pressure.
- [x] [Measure eviction across frames](#follow-up-with-the-engine-at-30-fps) in the same tutorial with a 2 ms budget.
- [ ] Compare frame-time tails with 0, 1 and 2 ms budgets at the same engine interval and frame-generation setting. Check overshoot from individual image releases.
- [ ] Check whether evicted textures are recreated or their contents needed again. Continue through later battles and scene transitions with eviction enabled and disabled. Compare matching frames for missing effects, log texture recreations and frame-time spikes, and sample Android graphics memory alongside process PSS to see how long the saving lasts before choosing a default.

### Found on this game

- [NVN2 early fragment tests and storage image writes](../../../docs/reference/shaders.md#nvn2-early-fragment-tests-and-storage-image-writes).
- [One-frame render targets retained after a resolution change](../../../docs/reference/memory.md#one-frame-render-targets-retained-after-a-resolution-change).
- [GSR 2 reconstruction above the guest resolution](../../../docs/reference/rendering.md#gsr-2-reconstruction-above-the-guest-resolution).
- [Repeated sampled view lookups for single-level attachments](../../../docs/reference/rendering.md#repeated-sampled-view-lookups-for-single-level-attachments).
- [FSR 4 followed by an RGBA8 spatial upscale](../../../docs/reference/rendering.md#fsr-4-followed-by-an-rgba8-spatial-upscale).

- [Android warns that native libraries lack 16 KB alignment](../../../docs/reference/packing.md#android-warns-that-native-libraries-lack-16-kb-alignment).
- [NVN2 program bindings read a guest object after the scene changes](../../../docs/reference/nvn-objects.md#nvn2-program-bindings-read-a-guest-object-after-the-scene-changes).
- [Monolith display table and scene size](../../../docs/reference/rendering.md#monolith-display-table-and-scene-size).
- [NDSR crops the scene in a larger output image](../../../docs/reference/rendering.md#ndsr-crops-the-scene-in-a-larger-output-image). In Handheld, the Torna tutorial showed trees and the edge of the enemy behind an intact HUD on both drivers. Switching to the native network restored both characters on Turnip. Program `9badd23a1111e0ce` dispatched 600 groups of 128 invocations with at most 30 image writes each. That covers at most 2,304,000 texels of the 3840×2160 image.

### Partial NDSR replacement (crop and frame-time regression resolved in the tested scenes)

The three reviewed compute modules use the same pushed bounds. `fc2f8e5de188c665` and `f809de4b7aab2c96` cover 96 × 36 texels per group, `9badd23a1111e0ce` covers 48 × 72. In Docked the active rectangle is 3072×1728 (32×48 or 64×24 groups). In Handheld it is 1920×1080 (20×30 or 40×15 groups). Both originally used a 3840×2160 allocation. The [fitted window](#resolution-on-the-test-phone) now reduces the allocation in Handheld and Phone only. Changing only the write rectangle to the panel resolution would leave later samples outside it. Handheld keeps the active rectangle below the 2560×1440 picture area on the 3168×1440 test display.

On Turnip 27.0.0-R3 the original network in Docked took the title screen to 15.6 game FPS with FSR 4 NPU, a 60 FPS target and 2× frame generation. Turning generation off gave 15.1. A linear blit to the active rectangle raised the same scene with generation on to 32.5 game FPS at a 60 FPS target, or 30.1 game and 60.1 presented at a 30 FPS target. These are 60-frame samples. The simulation uses the selected interval even when actual game FPS falls below target. Generated frames do not advance it.

Handheld with FSR 4 NPU and 2× frame generation used 792×444 into 1280×720, then a blit into 1920×1080. Turnip drew both characters and the enemy through the first attacks in the Torna forest. Consecutive five-second samples measured 30.0 game FPS at interval 2. The prepared subset still logged missing shaders at startup.

### Missing 3D behind the battle HUD

The initial code-only pack reached the King Crustip tutorial with a visible target and HUD over a black scene. Two independent checks isolated the fault.

- The game tests the current render size against the bounds returned by NVN2 before recording its DLSS evaluation. The default bounds admitted only 768×432 for the 1536×864 network. Setting `dlss_input_range 2 1` admitted the observed 1024×576 input. The Vulkan log then recorded GSR2 evaluations for this network and for 1536×864 into 2048×1152. The battle scene was still dark. The [upstream investigation of the same build](https://github.com/seedds/nxnative/blob/56cb4558b88e18bc01017b61d7f34996265ac768/docs/reference/rendering.md#nvn2s-dlss-on-metalfx) identifies the size check at `main+0x8ee0e0`.
- Without `shader_facts.tsv`, the on-demand build had translated each of the three observed NDSR compute programs with a 1×1×1 workgroup and zero shared bytes. The game's NVN2 control records specify 128×1×1 and 8,448 bytes for `f809de4b7aab2c96` and `fc2f8e5de188c665`, and 9,344 bytes for `9badd23a1111e0ce`. Rebuilding the layer with these facts and reading the published entries back on the phone confirmed all three values. Turnip then drew the animated clouds on the title screen and the enemy, ship and cloud sea in the battle. A cache built with the earlier experimental profile must be rebuilt to pick up these records.

For an explicit Android test build, include `0400E95004038001` in `-PnxGames` alongside the other requested games. The first run was packed with `scripts/pack_android.py <nup> --no-shaders`. The Android launcher builds missing shaders on the phone.
