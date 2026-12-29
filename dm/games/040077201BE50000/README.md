# Kirby Air Riders (`040077201BE50000`)

A Switch 2 game: update v458752 (display version 1.3.3), SDK 20.5.26 built for the Switch 2 (`Ounce`), NVN2. The engine's namespace is `phx`, its platform layer `Aurora` (`WindApplication`); PhysX 5.2 and NPLN for online play. Modules `main`, `subsdk0` (CUDA), `sdk`; `subsdk1` (NGX) is shipped but `main` imports nothing from it. **Plays on the Mac** (M4 Pro, 48 GB): title, attract mode, menus, a lesson and Air Ride races from start to the results screen, on Floria Fields and other courses (the course is random), with scripted input and sound on. It holds 57 to 60 fps in races after the first run, at about 10 GB resident. No IPA has been built, and a player has not yet played it through a window on this build.

**Android (current, 2026-12-28).** On an AYN Thor with 12 GB, PurpleVK T31v2, Strong RAM saver, synchronous pipelines, GPU floor 100% and a warm cache, Handheld Flower Time Attack finished all four laps both capped and uncapped. Both runs reported 57.61 s on the race clock. The main menu showed its desk, characters and video, and the course, riders and labels were visible in the sampled frames. Two capped windows measured 29.97 and 29.98 presented fps over 21.16 and 16.91 s. There was still a compile stall on lap two.

**Docked repeat tests (2026-12-28).** With segment timestamps, SGSR 1 and a 30 fps limit on T31v2, Strong RAM saver stopped preparation after 20.1 s at the 4 GiB reserve. Of 8,016 keys, workers requested 2,853 pipelines and dropped 58 records. Three consecutive five-second windows in the interactive Turning lesson measured 30.2, 29.6 and 29.6 fps after the transition. A four-rider Flower race finished with a window at 18.8 fps after four previously unseen compute keys took 1.55 s together. A repeat finished without further logged pipeline stalls, with windows at 30.2, 29.0 and 27.3 fps. Stable pacing remains open.

With the updated table and empty local history, Turnip accepted 8,031 profile records. The warm driver cache and Strong RAM saver produced 3,030 requests in 17.9 s before the memory reserve stopped work. The race still hit a 174 ms compute lookup for `c2da720829f5bb57`. Other frames took 123–162 ms with under 1 ms in pipeline creation and 20–26 major page faults. The host started trimming 2,687 live graphics handles down to 1,536 before the race. Repeat preparation now takes the live targets into account. On a repeat with 630 local records, the host scheduled 1,920 jobs and made 1,892 requests in 13.6 s, dropping 28. Five-second windows during the race measured 28.7–30.0 fps. A new graphics pipeline cost 35 ms. One 101.7 ms frame spent only 0.2 ms creating pipelines. Cache coverage and pacing remain open.

### Race clock

**Resolved for 1.3.3 on Android.** Time Attack used one 1/60 s simulation step per frame. The clock advanced from 16.21 to 20.21 in 8.00 s at 30 fps. PHX FrameManager at main+0xef56c0 returns the simulation step in s0 and elapsed seconds in s1. The fixed-mode check at +0xef5738 bypassed the measured path that the menu already uses. With Full game speed enabled, [phx_step.h](../../host/phx_step.h) sends the fixed case through the engine's frame history and limits at +0xef5774. Disabling it restores the fixed-rate choice. The build, code fingerprint and padding are checked before installation. On the Thor in Handheld with a 30 fps limit, the clock advanced from 3.42 to 34.57 in 31.07 s of uptime. SurfaceFlinger measured 29.98 fps over 25.38 s during that run (p99 50.1 ms, longest 66.8 ms).

### Four-rider races

**GPU timeout resolved on Turnip, pacing open.** Aurora's graphics thread waited three seconds for fence 2913 while the Vulkan queue had received only 2912. In another run, buffer 6 at byte 92 of dispatch `f2e64a9c477fd76d` changed from 1 at recording to `0x3f800000` in both guest RAM and a GPU copy immediately before dispatch. With the [flush fix](../../../docs/reference/nvn-objects.md#queue-flush-before-a-finite-fence-wait), two Handheld Flower races on T31v2 finished at 60.75 and 60.69 seconds on the race clock. No three-second fence timeout occurred even with 8.28 and 8.86 seconds of pipeline stalls in individual frames. These tests deliberately disabled prewarm to exercise first encounters. The 30 fps default is a cap. Frame times still vary, with one 20.9 s sample averaging 23.15 presented fps. Splitting at 100 draws did not eliminate stalls, so the split default is unchanged.

**System driver (open).** On the same Thor the Qualcomm driver reached Flower and ran into the first lap without losing the device. Preparing on demand took 55.48 s in a single loading frame. During the start, SurfaceFlinger counted eight presentation intervals in 25.99 s. The clock caught up in large jumps while the driver compiled effects. This run exercised cold compilation with prewarm disabled and was stopped before the finish.

**Before the queue flush fix.** On the same device, docked Flower with SGSR 1 and a 30 fps limit averaged 25.94 presented fps over 15.58 s including a 1.44 s gap. The driver lost the device on lap two. Several runs on T31v2 and Turnip R3 stopped after recording a batch of new particle pipelines. Breadcrumbs in separate runs last showed compute `c48322c515600cdd`, `2e6ce8d6452e7767` or `a79745a82bd692cd`. All use 64 invocations. Ordering all dispatches and changing shuffle implementations each failed to prevent a reset. The last visible breadcrumb does not identify a faulting instruction. Qualcomm 512.886.6 also lost the device in attract mode after passing the title.

**Android (earlier runs).** Update v458752 completed four-lap Top Ride races on Flower in Docked and Handheld on an AYN Thor with PurpleVK T30, Strong RAM saver, and a test Vulkan library with the mixed texture-handle arrays repaired. After the opening load, the measured race windows were about 8–11 fps docked and 11–20 fps handheld, with draws still waiting for background pipeline compiles. The Qualcomm system driver ran the opening at about 6 fps and Android killed later runs for memory pressure. Turnip v27.0.0-R3 ran the opening at about 19 fps and lost the device while loading the first lesson. The profile remains in bring-up.

**Android pipeline preparation (current, 2026-12-28).** The v458752 [table](vk_prewarm.tsv) has 8,037 exact recipes (3,699 compute and 4,338 graphics) for main build `9ede03836568bcd34434dfc29bc61e04`. The initial 1,984 compute and 1,821 graphics recipes from Asterwake were extended with 247 compute and 122 graphics stalls observed on Android (draw threshold 25 ms). The subsequent course sweep added 3,848 distinct recipes, including shorter compiles. Docked Turning and Flower added eight compute and seven graphics recipes early in the list after dynamic resolution was enabled. The capture uses the recorded graphics state and shader stages. Some draws require static vertex input.

On a 12 GB AYN Thor, PurpleVK T31v2 took 654 s to prepare an earlier 4,062 recipes including local history with four workers. A repeat with a warm driver cache took 29 s. The [automatic launch budget](../../../docs/reference/rendering.md#large-prewarm-lists-starved-synchronous-compute) can now reach the default history size of 16,384 for exact records. A recipe still needs bindable shaders. With an older pack, revisiting after the shader layer updated added draws that were missing on first entry.

**Offline capture coverage (current, 2026-12-28).** Handheld, 30 fps limit, prewarming off for the sweep, isolated save on Turnip T31v2. Race runs used one lap. Reaching results and sampling an event are listed separately.

- Completed Top Ride races on Flower, Flow, Air, Crystal, Mountain, Cyber, Cave and Steam. Sampled Free Run and Time Attack.
- Completed Air Ride races on Floria Fields, Waveflow Waters, Airtopia Ruins, Crystalline Fissure, Mount Amberfalls, Cyberion Highway, Cavernous Corners, Steamgust Forge, Celestial Valley and Sky Sands. Revisited all ten in Free Run and sampled Time Attack on Floria Fields.
- Completed a 16-rider City Trial on Skyah and High Jump. The lineup included Kirby, King Dedede, Meta Knight, Waddle Dee, Chef Kawasaki, Cappy, Lololo & Lalala and Susie. Skyah Free Run showed the roads and tunnels after the shader layer rebuilt. Bright patches appeared while shaders were still pending.
- Road Trip on Casual with Meta Knight reached the results on Floria Fields and Flow. Flow sampled 21–27 fps with GPU busy times above 33 ms. The route between events had black terrain with translations pending.
- Sampled the other 13 Stadium events (Kirby Melee, Dustup Derby, Big Battle, Single Race, Drag Race, Oval Circuit, Rail Panic, Beam Gauntlet, Air Glider, Target Flight, Gourmet Race, Skydive and Button Rush) and the Turning lesson. The Oval Circuit road was black on first load and visible after shader translation.

Locked courses, additional riders, later Road Trip stages, event variants and online play remain outside this capture. First visits can still compile new effects.

### Save prompt and black loading screen

**Resolved on the test device, 2026-12-28.** [Issue #1193](https://git.eden-emu.dev/Wick3dPhant0m/BananaNative/issues/1193) reports a stall on an Odin 2 MAX with 0.4.0-preview. No log was attached. On an AYN Thor with v1.3.3, both Qualcomm 512.676 and Turnip 27.0 R3 reached the opening with a new isolated save. Reloading a copy gave “Save data couldn't be read.” After A the loading icon continued at 60 fps for over 4,200 frames.

- The game accepted all 1,572,960 bytes of `wsave:/savedata.bin`. It enumerated the 27 entries in `BestTrack/Data` without reading them. Recreating the track files could mask the prompt while `Delivery/data.bin` still stayed empty.
- On main build `9ede03836568bcd34434dfc29bc61e04`, `main+0x4676910` reserves 0x8000 bytes from the journal. At `main+0x46781b8` the dirty ranges for `Delivery/data.bin` totalled 0x1e00040 bytes against a limit of 0xff8000. The game returned error 0x13 at `main+0x4676d08`. With a 64 MiB journal the same save reached the title and the file grew from zero to 31,457,344 bytes. A copy of the resulting save also reloaded. No track files need to be removed.
- With the updated host and no size override, both drivers wrote the full file on a copy of the failing save and reached the title and Lessons prompt. The Turnip run used Skip during preparation. See [Open](#open) for a separate system driver stall after the title.
- A separate Turnip crash during early graphics pipeline creation preceded bindless table initialization. With the [initialization order change](../../../docs/reference/rendering.md#early-prewarm-built-incomplete-pipeline-layouts-android), a fresh run progressed through 2,495 of 3,799 records in a 34.1 s hold with `DM_WATCH_STALL=25`, then reached the opening after Skip.

## What it needs

| Setting | Where | Why |
|---|---|---|
| `mem_alias 0x400000000`, `mem_reserve 0x550000000`, `mem_stack 0x10000000`, `app_pool 0x240000000` | [`game.tsv`](game.tsv) | the Switch 2's 9 GB. The alias region mapped up to +13.78 GB of its 16 GB, 5.0 GB at most at once, through a race; about 10 GB resident, 4.5 GB of it allocated on the GPU |
| `sys_resource 0x2000000` | `game.tsv` | the NPDM declares 32 MB, so virtual address memory is on |
| `modules main subsdk0 sdk` | `game.tsv` | `main` imports 49 `cu*` functions from `subsdk0` (CUDA), nothing from `subsdk1` (NGX) |
| `romfs_marker Asset/assets.cat` | `game.tsv` | the archives' catalog |
| `shader_groups /Asset/=shader /Bin/=shader` | `game.tsv` | where the shaders are |
| `tex_flush_upload`, `tex_dirty_upload` | `game.tsv` | textures the CPU fills while the game plays, without an NVN call over the texels: without them some props and panels are magenta (all-zero ASTC blocks). Binding `game`: no general rule tells a texture written this way from one a shader writes, whose content an upload would replace ([`tex_flush_upload`](../README.md)) |

There is no game-specific patch, and only v458752's build row: the base game, v0, has not been run. The binding of this bring-up is `build` only for that row.

## Files

- A NUP container of 41.8 GB: a base package (v0) and an update package (v458752), each a whole RomFS of 19.5 and 19.8 GB. Packing takes about 6 minutes.
- The RomFS: `Asset/assets_a000.dat` (16.6 GB) and `assets_b000.dat`, with their catalog `assets.cat`; `Asset.Streaming/` (`C93975A2MV.bin`, 4 GB, and 611 `.soundstream` files); `Bin/` (a schema, a config, the upscaler `Nvn2-upper_left.ndsr` and the NRO `Module/EffectScript.nro`); `startup.dat`.
- `assets_a000.dat` holds 194,045 zstd frames, 36.5 GB decoded, of flatbuffers tagged at +4 (`PMAP`, `PMTR`, `PANM`, `PMSH`, `PSND`, `PEFF`, ...).

## Shaders

27,568 in [`shader_map.tsv`](shader_map.tsv): 13,078 pixel, 8,092 compute, 6,322 vertex, 76 geometry. All of them translate. A build takes about 25 minutes on an M4 Pro and 33 GB. See PMAP records in phx's PDAT archives.

## The picture

- Dynamic resolution (2026-12-28). The same opening switched to `7665aaa980e1f4fc` and `11f4525fb6ccfdd0` from `/Bin/Nvn2-upper_left.ndsr`, both with RGB10A2 input and output. Missing input declarations sent both through the game network even with SGSR 1 selected. The system driver spent 8.9 and 6.3 seconds compiling them. At 1152×648 the larger network instead selected linear input because its workgroup and shared-memory size resembled an agl network. The profile now covers all 20 compute variants of the same file for the RGB10A2 pair. The two preprocessing shaders `3e5d688eeb9b8a5e` and `f2186b6fedd324ab` contain square roots. The original network remains selectable. With SGSR 1 selected, Turnip T31v2 confirmed square-root input at 640×360, 1152×648 and 1536×864, all targeting 1920×1080. Handheld uses a 1280×720 crop but can render 1920×1080 passes without a neural dispatch.
- Android profiling (current, 2026-12-21, AYN Thor, Turnip 27.0 R3, RT off). With graphics scale 1 in both runs, Docked gave 17.7–18.1 game FPS and Handheld settled at 60. The Docked NDSR dispatch `8e1f2bfeed153d12` took 50.38–52.56 ms (11 samples, median 51.38 ms, 864 workgroups). Both textures use `VK_FORMAT_A2B10G10R10_UNORM_PACK32`. Typed RGB10A2 SGSR 1 with the result squared matched the Lessons prompt and ran near 60 FPS on the title. Linear output washed out the background. FSR 1 with RCAS also rendered the prompt.
- Resolved (2026-12-22, AYN Thor, RT off). On the system driver (512.676) frame reports stopped at compute `cd8d33894e50ac08` while the compilation thread stayed busy, even with optimization disabled; Turnip 27.0 R3 compiled it and advanced to frame 1964. The shader has 6,283 if-blocks that each assign one value; flattening them into selects gets the game past it. On 512.886.6 the same load stalled after `e2e78554ef53fa55` for over 90 s. Applying the same rewrite there compiled `cd8d33894e50ac08` in 2.93 s and reached the title. This shader is separate from the neural upscaler.
- Turning lesson (earlier runs, same device). The network changes to `c57885ca6ff0327e` at 640×360 to 1920×1080. The first run with this network left native hung on Turnip. SGSR reached the moving demonstration at 35–37 FPS. The center panel went black near the end of the demonstration and stayed black across mode changes. The system driver rendered the first SGSR frames but stopped progressing on the loading screen. Later tests rendered the video and reached interactive play. Memory pressure on the system driver remains open.

The 3D renders at 1536x864, with the swap chain 2560x1440 and the window crop 1920x1080: shots of the swap chain hold the picture in their top-left three quarters. Lessons play a short movie of the real game, which is a reference for how a scene should look.

On Android the game consumes operation-mode and graphics-scale notifications and switches its visible crop between **Docked (1080p)** and **Handheld (720p)** while running. The two `graphics_scale` rows expose those modes in the launcher and the in-game Display panel. On PurpleVK T30 the title sequence held about 60 fps in Handheld before and after the switch. Docked ran at about 18 fps and dispatched the neural upscaler. The phone's Vulkan swapchain stays at the phone surface size.

Moving objects get their ambient light from eight values per object in a storage buffer (record size 128 bytes, the object's index at +460 of its 480-byte record), which the compute shader `f59db619b5c0be33` works out each frame from probe atlases named in c[4]; the vertex shader `c564233f7917accc` mixes them with a 12x12 RGBA32F cube. Before the table of handles, most objects' values were black: Kirby was dark red and black underneath, and the ground and props were darker across the course. The far shadow (`WFarShadow`, 4096, 2048 or 1024 square by scene, all three textures on one storage address) is drawn when a scene loads, then its mips by copies level to level; the map in the lesson is the same with render conditions evaluated or drawn unconditionally.

## Driving it on the Mac

`python3 scripts/build_ipa_from_nsp.py <folder> --platform mac` builds the Mac shaders and the host and prints the run command. Headless, through `DM_CTL`: the title is up about 40 s after boot. Attract mode takes over shortly after, so what a press does depends on when it lands: look at a shot before the next press. From a save that has seen the menu: `A` at the title, `A` for the main menu's Air Ride, `A` for Race, `Plus` on the character screen, `Plus` on the take-off screen; the race starts about 30 s later. The first boot opens on the Lessons popup, with `A`, `A` into Lessons, and `A`, `A` into the first one. The machine moves by itself, `LLeft` and `LRight` steer.

## Fast Prepare

The v458752 full scan on the AYN Thor matched the profile and found [2 shader source files](shader_files.tsv).

## Found on this game

- [Large compute pipelines](../../../docs/reference/rendering.md#large-compute-pipelines-exhausted-memory-below-the-cache-limit) (open, 2026-12-28). On Qualcomm 512.676.53 with preparation off, 43 compute builds showed a cumulative 3,326 MiB of positive KGSL allocation deltas before Android killed the process entering Turning. This is a process-wide estimate, not peak residency. Retiring large idle compute handles allowed interactive play in a follow-up run. Severe stalls remained. With segment timing and the revised retention window, seven new pipelines took 5.78 s in a 5.98 s frame. On a subsequent launch with Auto, the matching driver cache and 552 local records qualified for 64 graphics requests. One worker completed all 64 in 1.5 s. Interactive play measured 13.3–16.1 fps, with 34.7–39.7 ms median GPU busy time. Compute key `29fc845d9e6d9ee6` took 794 ms on demand. The profile includes it, but the older Qualcomm repeat worker selects only local graphics.

- [GPU timestamps per submission segment](../../../docs/reference/frame-rate.md#gpu-timestamps-per-submission-segment) (2026-12-28). The game issues pairs of bottom timestamps in one submission. Giving both the completion time hid GPU load. With segment timing, Docked Turning on T31v2 stayed at 640×360 input to SGSR 1 during sampled gameplay, with 18–19 ms median GPU busy time and two moving windows at 32.1 and 35.4 fps. The earlier profiled run rose to 1536×864 and measured 24.8–25.8 fps. The output was 1920×1080 in both runs. Handheld cropped to 1280×720 and used 1920×1080 scene attachments without SGSR in both graphics scale tests. Attachment dimensions alone do not measure the shaded viewport.

- [Large prewarm lists](../../../docs/reference/rendering.md#large-prewarm-lists-starved-synchronous-compute) (2026-12-28). The earlier 8,016 compatible entries left 176 slots at 8,192. The additional 15 recipes reduce that margin to 161 before new local history. Adding 256 distinct draws in a scheduler test excluded 80 recorded dispatches at that cutoff. Auto scheduled all 8,272 in the test, including 363 dispatches among the first 3,268 claims with no heavy jobs.

- [Queue flush before a finite fence wait](../../../docs/reference/nvn-objects.md#queue-flush-before-a-finite-fence-wait).

- [Raw global memory write logs exhausted in one submission](../../../docs/reference/rendering.md#raw-global-memory-write-logs-exhausted-in-one-submission) in Top Ride.
- [Pipeline preparation estimate stays low during cold compiles](../../../docs/reference/rendering.md#pipeline-preparation-estimate-stays-low-during-cold-compiles).
- [Missing texture builder view offsets and blend destination state](../../../docs/reference/nvn-objects.md#missing-texture-builder-view-offsets-and-blend-destination-state).

- [Empty video drains](../../../docs/reference/movies.md#empty-video-drains-marked-a-delayed-picture-as-the-end) (resolved on T31v2 and Qualcomm 512.676, 2026-12-28). The Turning lesson stopped after 261 pictures on Qualcomm hardware VP9. With the fix the second clip played and the lesson looped repeatedly, as with libvpx.
- [First-scene memory during preparation](../../../docs/reference/rendering.md#pipeline-preparation-left-too-little-memory-for-the-first-scene) (2026-12-28). On the 12 GB AYN Thor, T31v2 selected 8,016 recipes (7,479 local and 537 profile additions, six static-input draws excluded). A warm run before the reserve change made 7,955 requests, dropped 60 and deferred one possible upscaler in 57.7 s. Android killed the game at 7.3 GB RSS before the title. A 4,096-key diagnostic run reached Lessons in the same configuration. With the new Strong RAM saver reserve and cache save timing, a warm launch made 3,268 requests in 14.8 s, reached the main menu with its background and ran the interactive Turning lesson.

- [Save transaction rejected before WriteFile](../../../docs/reference/services.md#save-transaction-rejected-before-writefile)
- [The stall watchdog exits while Vulkan prepares the first frame](../../../docs/reference/services.md#the-stall-watchdog-exits-while-vulkan-prepares-the-first-frame) (resolved for test runs).
- [Android NDSR output formats and input encoding](../../../docs/reference/rendering.md#android-ndsr-output-formats-and-input-encoding)
- [Duplicate prewarm symbols in the Android catalog](../../../docs/reference/rendering.md#duplicate-prewarm-symbols-in-the-android-catalog) (resolved).
- [A compute shader with thousands of single-value selections stalls Qualcomm's compiler](../../../docs/reference/shaders.md#a-compute-shader-with-thousands-of-single-value-selections-stalls-qualcomms-compiler-android): the system driver stopped at compute `cd8d33894e50ac08`.
- [Two compute modules resident per shuffle kernel](../../../docs/reference/shaders.md#two-compute-modules-resident-per-shuffle-kernel). Of the compute recipes, 1,953 have both variants in library `43356091a6bc`. The uncompressed base modules alone total 996 MiB.
- [Slow native shuffles on older Qualcomm drivers](../../../docs/reference/shaders.md#slow-native-shuffles-on-older-qualcomm-drivers). On Qualcomm 512.676 the 16×16 lighting kernel `d8d294963dce6750` at 5,184 workgroups fell from 201.7 to 5.3 ms with shared shuffles. The full docked menu ran at 24–25 fps instead of 4.3.
- [Shader builds interrupted by Android memory pressure](../../../docs/reference/shaders.md#shader-builds-interrupted-by-android-memory-pressure) (2026-12-28). On a 12 GB AYN Thor, City Trial on Skyah requested over 400 shaders after the course sweep. Android killed the three-worker packer repeatedly during a 300-shader batch. The terrain was missing while the previous library was active. With the new scheduler, one small batch was also interrupted, then two 32-shader batches published in 29.1 and 46.5 seconds. The next 332 shaders published in 188.8 seconds with three workers.
- [Repairing oversized descriptor arrays during play](../../../docs/reference/shaders.md#repairing-oversized-descriptor-arrays-during-play) (resolved, 2026-12-28). On v1.3.3 with library `43356091a6bc`, replacing only the two lighting compute shaders still left the menu on black. On the AYN Thor, Turnip R3 rebuilt 15 shaders in 35.7 s after packer setup. The desk, characters, Lessons card and video preview appeared without a restart. Qualcomm 512.676 reused the layer and drew the complete menu.

- Compute dispatches that wait for each other: its particle systems.
- PMAP records in phx's PDAT archives: its shaders, and a loose NDSR file.
- A guard band cull in every vertex shader (0x80d).
- Ampere forms with a handle in a register: TMML (0xf69, 0x36a) in 4,776 pixel shaders.
- An array of uniform-buffer handles with its sampler word in c2: most of its lit materials.
- The topology table passed to a helper function: 26 geometry shaders.
- A table of handles longer than the array: characters with no ambient light, and the dark road and ground.
- [Uniform-buffer texture arrays with a sampler in c2](../../../docs/reference/shaders.md#arrays-of-8192-handles-in-a-uniform-buffer-android): Android skipped the ambient-light probe shader `f59db619b5c0be33` and compute shader `dc18d866b6690050`. Rewriting the 2,541 affected entries in the test library reduces the maximum set-0 descriptor count to 37. The two compute shaders use 13 descriptors apiece and compiled on Turnip v27.0.0-R3.
- A captured draw's vertex IDs far apart: the memory watchdog at 28.3 GB.
- [CPU writes with no flush, caught by page protection](../../../docs/reference/nvn-objects.md#cpu-writes-with-no-flush-caught-by-page-protection-tex_dirty_upload): magenta props and panels.
- One key for the two forms of the Opus decoder: a crash at the first decoder finalized.
- [Whether a vibration device is mounted](../../../docs/reference/services.md#whether-a-vibration-device-is-mounted): a crash soon after boot in a run with a window, not in the headless runs.
- `nfp`'s extended application area.
- [Comparing texture views](../../../docs/reference/nvn-objects.md#comparing-texture-views): loading a 3D scene generated over a thousand unimplemented-entry log lines before the host implemented the comparison.
- `nvnTextureBuilderGetViewOffset`, `nvnBlendStateSetAdvancedNormalizedDst`.

## Open

- **Qualcomm 512.676 memory pressure (2026-12-28).** On a 12 GB AYN Thor with prewarming off, Turning played both clips. One cold submission took 91.36 s. During the transition to interactive play the driver allocated 24,640 KiB for individual graphics pipelines. Available memory fell to 5 MiB and Android killed the game. A 64-handle compute target only delayed the kill. Retiring completed graphics handles within the current frame caused repeated rebuilds and did not prevent it. Neither experiment is enabled. See [large compute pipelines](../../../docs/reference/rendering.md#large-compute-pipelines-exhausted-memory-below-the-cache-limit) for the later fix. T31v2 completed the transition on the same device.

- AYN Thor, Qualcomm 512.676 (2026-12-28). On the way from the first-launch milestone to Lessons, one submission spent 14.7 seconds recording new compute pipelines and its GPU fence then stalled. Two repeat runs reached Lessons, one with the default submission settings. The cause of the fence stall is open. At the Lessons prompt, `DM_VK_GPUPROF` measured about 202 ms per frame in compute `d8d294963dce6750` alone (5,184 workgroups, 4.5 FPS overall). A diagnostic substitution of native 16-bit stores for the packed write loop still took about 197 ms and was discarded. Turnip R3 reached the prompt at about 53 FPS. The Qualcomm dispatch still took about 202 ms after the menu shaders were repaired.

- A crash seen once in dozens of runs, in a run slowed by another game on the same GPU: the game's own wait at `main+0x2ecff24` (`ldarb` on a thread object at +0x285, in a loop that sleeps between reads) read an alias page just unmapped, right after `[mem] alias region mapped` fell. Not caused by the host's page protection, which does not unmap; whether the host unmaps earlier than Horizon would is not known.
- The 12x12 cube the vertex shader mixes with the probe values holds 4 to 27 with `tex_flush_upload`, and read zeros without it.
- The guard band cull's real meaning, and the vertex output at `a[0x5c]` that 4,771 vertex shaders write and the translator drops (probably a shading rate, not checked).
- `nn::codec VP9: busy (result 3603), a packet refused with 12 pictures waiting for a released buffer` (4 lines at the first movie; since the decoder has its own thread the line also counts the packets still to decode, not seen on this game yet; a red line until a refusal was known to be no fault); the movies seen play.
- A `pso_manifest.tsv` has not been recorded, so the first race compiles pipelines as it goes.
- City Trial played by hand, Road Trip, online, the base game, iOS: not tested.
