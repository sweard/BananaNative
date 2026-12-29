# Vela NPU TODO for Android

## Vela v0.35.0 · Android bridge

The [SM8850 build](README.md#local-vela-npu-build-for-sm8850) keeps the six existing FSR 4.1.1 graphs and MLFI FG2. Compare group registration and peak HTP memory against `DM_VELA_MULTI_CONTEXTS=0`, including a live serial/concurrent plan change. Compare Instant against `DM_VELA_GFFE=0` on identical pans, disocclusions, cuts and HUD overlays. Device measurements remain open.

## Vela v0.32.1 · Android port and Turnip Gen8 V41

The [local debug build](README.md#local-vela-npu-build-for-sm8850) retains all six SR graphs and MLFI FG2. See the [V41 device comparison](../dm/games/04007EF01F8AE000/README.md#vela-0321-on-turnip-gen8-v41) for the test conditions and measurements. The v0.32.1 runs cover V41 only.

1. **P0** Direct and tiled FSR 4 ran on V41 with the [HTP pipeline fix](../docs/reference/rendering.md#unused-fsr-4-gpu-pipelines-at-htp-startup-android). The direct fused prepass can omit the intermediate X0 write. Still open are reset and history checks with identical HDR and SDR inputs, edge detail and isolated SR GPU timing.
2. **P1** Both Edge Snap pan settings and the Fast and Instant pacing options ran on V41. The tighter target increased the share of long display intervals in both modes. Keep it opt-in. Android retains its presentation queue and temporal HUD mask. Fine edges, HUD stability and cuts still need identical frame replays.
3. **P2** QNN accepted the experimental settings in the 90-second V41 comparison. Energy measurement and sustained thermal response remain open. Retain the OEM default until a longer comparison with usable power readings is available.

## Vela v0.28.0 · Previous baseline

2026-12-17 · SM8850 / HTP v81 · Baseline commit `a2a2acb5`

**Baseline status** — [6B device comparison](#6b-evaluate-low-motion-policies--device-comparison-complete) found no additional FG pauses in the tested game scenes. Keep the grid and midpoint mode as defaults. The [5D modes](README.md#fg2-response-modes) are available for FG2 globally and per game. Keep [NPU B](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-6a-5-device-results) under Auto and replay C as defaults. Keep automatic prewarm, the [Phase 5 midpoint allowance](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-5-device-results), the [verified scheduling and decoder choices](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-3d-device-results) and [both pacing defaults](../dm/games/04007EF01F8AE000/README.md#vela-0280-cadence-follow-up). MLFI FG2 is the only Vela frame generation (FG) model. Its graph and all six super-resolution (SR) graphs are unchanged. Earlier multi-model test results below describe previous builds.

**Low-motion follow-up** — No further pause policy runs are scheduled. Revisit the pause policy if a reproducible scene shows persistent one-code noise and the grid keeps invoking FG. Compare saved calls against new wakes, pack time and whole-device energy before considering a default change.

**Scope** — Skip the remaining 5D stress work, the Instant default decision and phase 7. Upgrade checks and switching to Native FG, LSFG and Off remain on hold. Phase 3 follow-ups are skipped, phase 4 is retired and system driver tuning is out of scope.

## Vulkan pipeline audit · 2026-12-17

The standalone P0 experiment was reverted. Keep the [existing automatic prewarm](../dm/gfx/vk_android/vka_pso.c). When the renderer opens the cache, `pw_load` reads the driver's recorded keys and compatible profile seeds. `pw_start` launches workers subject to the existing driver and memory limits. No manual preparation or export is needed for normal upgrades.

| Area | Existing behavior at `8d86bbb7` | Limits |
|---|---|---|
| Asynchronous compilation | The [launcher](app/src/main/java/dev/nxnative/android/Prefs.java) enables Background pipelines by default. [GameActivity](app/src/main/java/dev/nxnative/android/GameActivity.java) requests two workers. | The host [limits Turnip to one concurrent background compile](../dm/gfx/vk_android/vka_psogate.h) by default. Required draws can block. Mesh pipelines stay on the frame path and `DM_VK_CS_ASYNC` defaults to off. See the [Fire Emblem rendering notes](../dm/games/04007EF01F8AE000/README.md#rendering-fixes) before changing compute behavior. |
| Reuse after updates | The host checks the device and cache UUID. On a shader library change the [retention policy](../dm/gfx/vk_android/vka_pckeep.h) compares shader keys and content hashes. The default permits up to one stale entry per two unchanged entries, including stale entries from prior updates. | The host keeps or rejects the whole driver cache. Reuse requires a verifiable stamp and surviving entries. Changed pipelines may need to compile again. A different driver can require a fresh cache. |
| Compile stalls | [Long-frame logs](../dm/gfx/nvn/hle_nvn.c) report new pipelines and creation time. [Android timing](../dm/gfx/vk_android/vka_perf.c) adds prewarm waits and cache saves. The renderer also reports queue depth, skipped draws and waits. | [longframes.py](../dm/tools/longframes.py) classifies selected game frames. [fg_trace.py](../scripts/fg_trace.py) calculates display 1% lows separately. The logs alone do not establish how much pipeline work delayed a particular presentation. |

- [x] **Offline** — Fixed [pipeline waits without new pipelines](../docs/reference/frame-rate.md#pipeline-waits-without-new-pipelines). The 50 ms synthetic frame with a 30 ms prewarm wait now classifies as `pipelines` with either zero or one new pipeline. [Tests](../dm/tools/tests/test_longframes.py) cover the threshold and unrelated slow frames.

## 1. Upgrade and restore scheduling · Complete

- [x] **P0** Update the shared SDR 2× shaders, the existing 480×270 flow decoder and FSR 4 provider precision and reconstruction fixes. Track the two additional flow paths separately in phase 3B.
- [x] Compare Package 42 with Package 40. All 11 existing models have matching weights. Retain the four-thread compiled contexts and request two FG threads at runtime for plans B and C.
- [x] Restore concurrent SR and FG submission, serial fallback, live plan selection and timing counters. Cover the four plans with [host tests](../dm/gfx/tests/t_vela_dispatch.cpp).
- [x] Build the debug APK and record the offscreen baseline. All 75 standard FG cases and four FSR K2 cases passed. The high-contrast stress run passed 22 of 25 cases. Track the three failures in phase 3.

Host tests used simulated QNN calls and synthetic shader inputs. See the [build and scheduling notes](README.md#local-vela-npu-build-for-sm8850) for the configuration.

## 2. Compare the four plans · Short runs complete

The completed runs used the same Fire Emblem battle save and the [device test guide](TESTING.md) with `dev.nxnative.android`, isolated saves, the system driver and Turnip.

| Plan | `DM_VELA_DISPATCH` | Scheduling | SR / FG HVX threads | Comparison |
|---|---|---|---|---|
| Baseline | 0 | Serial | 4 / 4 | Reference |
| A | 1 | Concurrent | 4 / 4 | Compare with baseline to isolate scheduling |
| B | 2 | Concurrent | 4 / 2 | Compare with A to isolate the FG thread count |
| C | 3 | Serial | 4 / 2 | Compare with baseline for thread count and B for scheduling |

- [x] Run all four plans on both drivers with RIFE Ultra Fast and MLFI Fused. Confirm SR and FG activity, active plans, HVX overrides and any fallback. Host call overlap alone cannot establish parallel execution on the HTP.
- [x] Compare game and output FPS, presentation 1% lows, SR and FG queue and inference times, generated/eligible pairs, busy skips, cuts, errors, overlaps and rejections. Use 120-input summaries and separate per-frame diagnostics.

Phase 3D covers timing distributions. The short runs do not establish sustained performance or energy use.

## 3. Improve motion and idle behavior · Complete

- [x] **RIFE false cuts.** The 960×540 high-contrast 8 px pan triggered the high-difference test on Quality, Fast and Ultra Fast. Check for [consistent horizontal motion](../dm/gfx/vk_android/vela/fg_activity.hpp) before confirming a cut. The [regression test](../dm/gfx/tests/t_vela_activity.cpp) covers both directions. The original offscreen stress run improved from 22/25 to 25/25. Standard cases passed 75/75 and genuine cut copies passed 9/9.
- [x] **P1 static scenes.** Skip FG inference and synthesis on still pairs across all five presets. Offscreen sequences passed 345/345 checks at three sizes with simulated QNN calls. All 180 idle pairs avoided inference. Slow pans and HUD changes woke FG immediately.
- [x] Measure inference counts on the map, battle overlay, title, menu and continue dialog. Exercise exact holds, resumption, slow motion and small HUD changes on the HTP.
- [x] Compare the real [`mean_dy` output](../dm/gfx/vk_android/vela/framegen.inc) for FG2 and Fused on pans and cuts. The device result supersedes the offline luma proxy for these models.

Phase 3E covers longer pauses and visual artifacts. Idle energy remains unmeasured.

## 3B. Select the optical flow path by model · First device comparison complete

- [x] **P0** Run `edge_snap480` after the 480×270 decode for MLFI FG2, MLFI Fused and RIFE Quality. The edge pass corrected an injected displacement and preserved uniform and zero motion.
- [x] **P0** Support `decode_rife_hires` at 224×128 for RIFE Ultra Fast and 256×160 for RIFE Fast. Pass the actual flow dimensions to the warp shader. Selection tests covered the five models shipped at the time.
- [x] **P1** Retain the original 480×270 decoder. All 150 fallback checks passed across a forced override (`DM_VELA_FLOW=0`), either shader missing, invalid shader headers, pipeline creation failure and native image allocation failure.
- [x] **P1** Check the packaged shaders and all 11 model hashes. Standard cases passed 75/75, stress cases 100/100, direct flow checks 17/17 and idle, motion, cut and reset sequences 345/345. Host dispatch tests covered all four plans.
- [x] **P1** Diagnose the fast RIFE presets offscreen and retain both paths for device comparisons.
- [x] Compare all five presets against `DM_VELA_FLOW=0` on both drivers with plan B. Measure full-frame and edge error on identical inputs within each driver, and collect live frame rates, GPU busy time and available presentation latency samples.

**Skipped** — Separate evaluation of the optional `splat_flow` pass for multi-frame generation.

### RIFE Fast and Ultra Fast · Offscreen diagnosis

An independent Vulkan replay of Vela v0.28.0 (`52c97e3`) bypassed the Banana Native bridge. For each path, the flow fields and final RGBA frames matched the packaged shaders byte for byte across all 32 cases. This reproduces the difference in the upstream shaders with identical inputs.

At 960×540, four shapes moved 8 px horizontally at four positions per preset. Native flow had higher local RGB mean absolute error in all 32 comparisons with a constant mask. Lower values are better on the 0–255 scale.

| Decoder | Fast | Ultra Fast | Overall |
|---|---:|---:|---:|
| Legacy `decode_mlfi_s1` without Edge Snap | 2.1002 | 3.0165 | 2.5583 |
| Legacy with both spatial candidate searches disabled for diagnosis | 5.0354 | 5.5719 | 5.3036 |
| Native `decode_rife_hires` | 5.5521 | 5.7268 | 5.6394 |

Over 99.98% of the error fell within four pixels of an object or occluder boundary. Disabling the legacy decoder's 2×2 corner search and wider neighbor search closed 89.1% of the gap. The 4 px midpoint displacement spans only 1.07 Fast or 0.93 Ultra Fast grid cells, below the native decoder's two-cell threshold for neighbor averaging in this horizontal test.

The tests used synthetic flow and masks. With a mask derived from the known midpoint, native flow still had higher error in 31 of 32 cases. See the linked device comparison for real HTP output.

## 3C. Apply the device findings · Device regression passed

- [x] **P0** Measure MLFI frame differences in the activity shader before inference. Reuse the horizontal-pan check and keep the QNN scalar bound without reading it back. The 720p sequence passed 175/175 steps in each flow mode, including hard cuts, both pan directions, exact holds and a checkerboard pan. QNN calls were simulated. The shader made the cut decisions.
- [x] **P1** Resolve Auto (`DM_VELA_DISPATCH=-1` or unset) to A for Fused and B otherwise. Preserve manual plans, per-game inheritance and serial fallback.
- [x] **P1** Use Vela v0.28.0's 480×270 `decode_mlfi_s1` for Fast and Ultra Fast by default. Keep Edge Snap for the other three models. In [flow selection](../dm/gfx/vk_android/vela/fg_flow.hpp), `Legacy` refers to this 480×270 path. Every mode uses the updated `warp_mlfi`. These tests used `DM_VELA_FLOW=2` for upstream routing and `0` for the 480×270 path alone.
- [x] **P0** Repeat the 24 MLFI hard cuts across both 3B drivers and paths. Check current-frame copies without FG inference, the 56 MLFI pans, history invalidation and immediate recovery. Recheck RIFE, stills and small HUD changes.
- [x] Switch between Fused, FG2 and RIFE during play under Auto. Verify host overrides, serial fallback on injected rejection and recovery. Compare the fast RIFE presets with upstream using matched inputs.
- [x] Verify the launcher UI. With global A, a game with its own FG preset and no dispatch key inherited A. Baseline, C and B wrote only the game dispatch key. After changing global A to C and restarting, the game still showed B. Explicit Auto stored −1. Using the settings defaults removed the game override and the dialog showed C. The original preferences were restored byte for byte.

## 3D. Measure presentation cadence on Turnip · Short-run diagnosis complete

- [x] Add [optional presentation diagnostics](README.md#frame-presentation-diagnostics) for game submissions, host FG work, generated slots, original images, present GPU timestamps, requested and actual times. Preserve guest IDs and frame order. The Vulkan offscreen probe read 60/60 present query pairs on slot reuse.
- [x] [Analyze](../scripts/fg_trace.py) game and display intervals, p50/p95/p99, 1% lows, per-slot latency, missing observations and repeated refreshes. At 30 → 60 FPS the ideal 60/90/120 Hz timing model gives display 1% lows of 60/45/60 FPS. The 120 Hz model alone does not explain the device lows. Test delayed, missing and conflicting feedback [separately](../dm/tools/tests/test_fg_trace.py).
- [x] Capture trace-off and trace-on windows at the observed refresh for Fused A, FG2 B, Ultra Fast B and FG off. Cross-check Vulkan feedback against SurfaceFlinger. Starting temperatures varied. Presentation timestamps exclude physical input latency.
- [x] Compare original → generated and generated → original spacing, acquisition stalls, calibrated GPU completion where available, and requested versus actual display times.
- [x] Compare the refresh grid and first-image pacing limit separately. Log refresh changes and missing feedback. The mixed-rate run does not support changing defaults.
- [x] Use [`--cadence-30-to-60`](README.md#frame-presentation-diagnostics) to count long game intervals, requests beyond the expected slot and late display after an in-budget request. Check calibrated GPU end times for each group.
- [x] Compare the two controls separately in longer windows at measured 60, 90 and 120 Hz. Cross-check Vulkan against SurfaceFlinger, exclude clock transitions and allow the expected 1/2-refresh alternation at 90 Hz. Starting temperatures were similar in the controlled repeats.

## 3E. Compare quality across scenes · Device comparison complete

- [x] Compare all three flow settings on withheld frames and edge masks for the battle map and battle information view.
- [x] [Measure fixed HUD text](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-3e-image-quality) over consecutive frames separately from full-frame and edge error. Inspect targeting brackets, occlusion, moving portraits and translucent HUD against uncompressed originals. Distinguish the rewind timeline from the live battlefield.
- [x] Check subtitles and resumption after a long dialogue hold. Distinguish animated waiting scenes from exact repeats.
- [x] Compare FG2 with Fused and Fast with Quality. Include reversals, pans and cuts. Keep the current defaults until visual inspection and timing support a change.

**Skipped** — A dedicated regression test for disappearing text, portrait fragments and trailing selection corners. These artifacts remain open.

## 3F. Measure sustained performance and energy · Skipped

Power-source validation and matched long runs for Fused, FG2 and Ultra Fast were skipped. USB net current and zero-valued rail samples cannot establish energy per displayed frame. Sustained frame rates and thermal throttling remain unverified.

## 4. Additional Vela models · Retired

The FG2-only scope supersedes the RIFE Ultra evaluation and dynamic model selection. Keep Native FG, LSFG and their settings available.

## 5. Improve 120 Hz pacing and evaluate latency modes · P1

- [x] Compare Vela v0.28.0 at `52c97e3` with Android. In `npu-layer/npufg/vela_mlfifg_layer.cpp`, `parseLatencyModeStr` maps Fast to microlag (0), Instant to zerolag (1), Max Smooth to buffered (2). Fast limits the lead of the first output and can flush a late real frame. Instant queues the real frame first, then extrapolates with a sample time above 1. Max Smooth allows more queue cushion. The displayed millisecond labels are upstream targets.
- [x] Android [queues the midpoint before the current frame](../dm/gfx/vk_android/vka_present.c) and [aligns desired times to the refresh grid](../dm/gfx/vk_android/vka_fgtime.h). Changing only a present deadline cannot implement Instant. It would also require real-first submission, extrapolation, safe image lifetimes and cut handling. Keep the current 2× path as the control.

- [x] Allow half a refresh of slack before rounding the midpoint cap at 30 → 60 FPS on a 120 Hz grid. Cover jitter, backlog and bypass cases in the [host test](../dm/host/tests/t_android_fgtime.c). Replay the phase 3D traces and run the offscreen FG checks with the packaged shaders.
- [x] Alternate `DM_VK_FG_LEAD_120=0` and `1` in both orders with FG2 plan B and Turnip R3. Verify the 120 Hz clock in Vulkan and SurfaceFlinger. Compare cadence, 1% lows, missing feedback and p50/p99 original latency with the [phase 3D controls](../dm/games/04007EF01F8AE000/README.md#vela-0280-cadence-follow-up). Check 60 and 90 Hz separately and run a short system-driver compatibility check.
- [x] **5B** Bound the [increase in original frame handoff time](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-5b-submission-timing) using the Phase 5 NVN summaries. Add [per-ticket diagnostics](README.md#frame-presentation-diagnostics) for the FPS tick, game CPU, enqueue, replay, queue waits, SR and reporting.
- [x] Attach the SR input fence to its Vulkan part and publish ready tickets before performance reporting with Vela SR. Keep independent controls. Offscreen checks passed for 256 Vulkan readbacks, 18 failure cases, 4 ordinary splits, 48 reporting cases, 175 FG cases, 525 sequence cases, 4 K2 cases and 60 timestamp pairs. HTP execution was simulated.
- [x] **5B device** Compare all four combinations of `DM_VK_FSR4_DIRECT_FENCE` and `DM_VK_FG_POST_STATS` in both orders with and without per-image tracing. Keep FG2 plan B, Turnip R3 and `DM_VK_FG_LEAD_120=1` at verified 120 Hz. Compare both controls off with both on during longer stick holds. See the [device results](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-5b-device-results).
- [x] **FG2-only build** Remove the other four graphs, their shader paths and the preset controls. Verify the seven retained graph hashes, Auto and manual plans, prior Vela selections and [flow fallback](../dm/gfx/tests/t_vela_flow.cpp). The packaged shaders passed 35/35 grid cases and 5/5 missing-Edge-Snap cases. Both flow paths passed 175/175 sequence steps each with simulated HTP calls. Phase 5C verified Auto plan B on device. The upgrade and mode-switch matrix remains on hold.
- [x] **5C diagnostics** — [Join](README.md#frame-presentation-diagnostics) the slowest display intervals to NVN frames and presentation tickets. Record CPU and guest waits before the FPS tick, first and last replay parts, pipeline counters and scripted stick changes under `DM_VK_FG_TRACE`. [Offline tests](../dm/tools/tests/test_fg_trace.py) cover ticket reuse, reordered feedback, changes of clock and swapchain, missing samples, counter resets and turn windows.
- [x] **5C device** — [Compare short and long holds](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-5c-device-results) at 200–300, 250–350 and 300–400 ms. Check the slowest 1% against CPU, guest waits, replay and pipeline work. Use handoff growth when the absolute threshold flags every sample.
- [x] Compare 00 (both off) and 10 (direct fence only) twice with tracing off at closely matched temperatures within each pair. Cross-check 1% lows and long intervals against traced layer samples, and compare p99 handoff and original latency using traced tickets. Run order and temperature limit the trace overhead estimate. Keep both switches enabled by default.
- [x] **5D offline** — Implement [three FG2 response modes](README.md#fg2-response-modes) with the existing path as control. Check image order, history, idle, cuts, failed acquisition, serial fallback, presentation timing and source-to-display estimates. The [replay and image tests](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-5d-response-modes) do not establish a device 1% low gain.
- [x] **5D on device** — [Three passes and a separate motion capture](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-5d-response-modes) covered original and visible response, display feedback, trace-off cadence, the Fast late flush, pan misclassification and unplugged power. Keep the midpoint as the default.
- [x] **5D settings** — Offer Default (balanced), Fast, Instant and Max Smooth under MLFI FG2, with a per-game option to resume following the global mode. The in-game panel applies the choice live. JVM tests cover inheritance, explicit overrides and invalid values. The device comparison above used the host switch before these controls were added.
- **Skipped** — Additional Instant overload, reversal and cut tests and the decision on making Instant the default. Retain the existing midpoint default.

## 6A. Evaluate adaptive scheduling · P1

- [x] **6A-1 instrumentation** — Add [per-part worker timing](README.md#frame-presentation-diagnostics) under `DM_VK_FG_TRACE=2`. Export complete sequences once per ticket transition and compare wall and CPU time by position in the sequence. [Analyzer tests](../dm/tools/tests/test_fg_trace.py) cover reordered, incomplete and conflicting records.
- [x] **6A-2 instrumentation** — Separate SR setup, input recording, submission, input fence wait, dispatch queue and graph time. Keep the existing bridge entry point for ordinary runs. The offscreen check used a software Vulkan device, the packaged tensor shader, real fences and simulated graph calls. It verified direct and separate fence submissions, one and four graph calls per upscale and trace transitions. See 6A-3 for device timings.
- [x] **6A-3 build preparation** — Rebuild the 5B control from `8e6d2b13` and package 6A. Both local test APKs use the same 21 profiles, FG2 and six SR graphs. The control uses its historical host, bridge and activity shader with only FG2 staged. The original APK was unavailable. Keep each host paired with its own bridge.
- [x] **6A-3 device comparison** — [Rebuilt 5B → 6A → 6A → rebuilt 5B](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-6a-device-results) on Turnip v27.0.0-R3 with plan B, 4/2 HVX, a warmed cache and a verified 120 Hz layer clock. Compared 00 and 10 with tracing off and at level 1, then checked detailed replay at level 2 on 6A. Temperature and startup time varied. Keep the defaults.
- [x] **6A-4 offline** — [Resolve combined handles once](../docs/reference/rendering.md#repeated-uniform-reads-for-combined-texture-handles-android) and [trace command boundaries](README.md#frame-presentation-diagnostics), CPU time, waits and previous FG overlap. The baseline and updated walkers returned identical fields for 808,360 synthetic elements. Software Vulkan passed 124 full 640×360 readbacks. See the [previous run analysis](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-6a-device-results).
- [x] **6A-4 device** — [Compared 6A → 6A-4 → 6A-4 → 6A](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-6a-4-device-results) with both pacing defaults, FG2 plan B and Turnip v27.0.0-R3 at 120 Hz. All 16 windows passed the clock checks. Part 3 CPU time fell in both comparisons. Starting temperatures still varied.
- [x] **6A-4 replay follow-up offline** — Reuse the last compute layout, cache inactive dispatch filters and compare push descriptors in place. The [filter and layout](../dm/tools/tests/test_vk_dispatch.py) and [push state](../dm/gfx/tests/t_vka_push.c) tests cover invalidation and fallback. All 200,000 push decisions and 25,200 filter decisions agreed with the baseline. See the [offscreen workload](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-6a-4-device-results).
- [x] **6A-4 replay follow-up on device** — [Four launches, 16 windows](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-6a-4-replay-device-results) at a verified 120 Hz. Compute layout reuse reached 98.09%. The 1% low result reversed between launches. The largest untraced gap remains unexplained.
- [x] **6A-4 isolation offline** — [Three variants](README.md#frame-presentation-diagnostics) share one binary. Matched all 36 synthetic images and all 651 tensor dispatch readbacks. Recovered all nine prior long gaps of at least four refreshes in [timestamp replay](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-6a-4-isolation).
- [x] **6A-4 isolation on device** — [Six launches and 30 windows](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-6a-4-isolation-device-results) in one APK, with the launch order reversed on the second pass. Matched part 3 workloads and checked four in-window sparse events against the layer. The earlier 58 ms gap did not recur and remains unexplained.
- [x] **6A-5 offline** — Add an [adaptive policy](README.md#local-vela-npu-build-for-sm8850) on the existing 4/2 HVX context. Check concurrent submission, cutoff prediction, rejection, serial fallback and recovery. [Historical replay](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-6a-5-adaptive-scheduling) estimates slack. Timed waits can overrun their requested duration.
- [x] **6A-5 on device** — [Four launches and 20 windows](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-6a-5-device-results) on Turnip at 120 Hz. Checked host deadlines separately from layer timing and verified live B ↔ Adaptive history continuity. An ARM64 test with simulated graph calls covered waits, timeout and sticky serial retry. Gameplay did not trigger a wait or rejection. Hardware energy counters were unusable.

## 6B. Evaluate low-motion policies · Device comparison complete

- [x] **Offline** — Add [observer and opt-in pause modes](README.md#fg2-low-motion-diagnostics) and keep the default shader unchanged. Check the packaged SPIR-V on six sizes, including a non-aligned extent. Preserve all 840 tested small updates and motion pairs. The grid missed 337 in these deliberately difficult fixtures. Confirm 84 unchanged RGB pairs, 30 cut decisions and immediate wake with a bright HUD over noise.
- [x] **Inference opportunity** — In six 120-pair synthetic sequences, the grid would request 630 FG calls. The candidate would request 421, avoiding 209 (33.2%). Native-resolution sampling can also wake FG more often. These counts cannot predict device power or the mix of still frames in real play.
- [x] **Device** — Compare the [three policies on Turnip](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-6b-low-motion) at 120 Hz. The live battle, pan, Continue prompt, settings panel and separate dialogue clip showed no additional pauses or wakes. Keep the filtered grid. Power and 1% low varied across short runs.
- [x] **Controlled wake** — Run the 720p sequence on the same GPU and HTP. All 360 decisions matched offline. Pause ran FG on the first active pair after all 11 holds and on all three small HUD flashes.

## 7. Evaluate 3× and 4× generation · Skipped

- **Skipped** — No 3× or 4× evaluation. Retain 2× FG2.
