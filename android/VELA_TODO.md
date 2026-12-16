# Vela NPU TODO for Android

Updated 2026-12-16 · SM8850 / HTP v81 · Vela v0.28.0 · Baseline commit `a2a2acb5`

**Current status** — [Phase 3E](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-3e-image-quality) found stable fixed text and visible artifacts when labels, portraits or selection corners move or disappear. Model rankings varied by scene. Keep the [verified scheduling and decoder choices](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-3d-device-results) and [both pacing defaults](../dm/games/04007EF01F8AE000/README.md#vela-0280-cadence-follow-up). All five frame generation (FG) and six super-resolution (SR) graphs are unchanged.

**Next run** — Use Turnip v27.0.0-R3 as the primary driver on a virtual display with Fire Emblem Fortune's Weave. Keep Mainline v32 for comparison with 3B and the system driver for short compatibility checks. Keep the current five presets, 2× interpolation, Auto dispatch and serial fallback. Leave both new Ultra models on hold.

**Order** — Start 3F by validating the power source and confirming the live battlefield visually before each run. Use the sustained measurements for 5 (response modes) and 6A (scheduling). Defer low-motion policies, higher multipliers and system-driver tuning.

## 1. Upgrade and restore scheduling · Complete

- [x] **P0** Update the shared SDR 2× shaders, the existing 480×270 flow decoder and FSR 4 provider precision and reconstruction fixes. Track the two additional flow paths separately in phase 3B.
- [x] Compare Package 42 with Package 40. All 11 existing models have matching weights. Retain the four-thread compiled contexts and request two FG threads at runtime for plans B and C.
- [x] Restore concurrent SR and FG submission, serial fallback, live plan selection and timing counters. Cover the four plans with [host tests](../dm/gfx/tests/t_vela_dispatch.cpp).
- [x] Build the debug APK and record the offscreen baseline. All 75 standard FG cases and four FSR K2 cases passed. The high-contrast stress run passed 22 of 25 cases. Track the three failures in phase 3.

Host tests used simulated QNN calls and synthetic shader inputs. See the [build and scheduling notes](README.md#local-vela-npu-build-for-sm8850) for the configuration.

## 2. Compare the four plans · Short runs complete

Use the same Fire Emblem battle save and follow the [device test guide](TESTING.md) with `dev.nxnative.android`, isolated saves, the system driver and Turnip.

| Plan | `DM_VELA_DISPATCH` | Scheduling | SR / FG HVX threads | Comparison |
|---|---|---|---|---|
| Baseline | 0 | Serial | 4 / 4 | Reference |
| A | 1 | Concurrent | 4 / 4 | Compare with baseline to isolate scheduling |
| B | 2 | Concurrent | 4 / 2 | Compare with A to isolate the FG thread count |
| C | 3 | Serial | 4 / 2 | Compare with baseline for thread count and B for scheduling |

- [x] Run all four plans on both drivers with RIFE Ultra Fast and MLFI Fused. Confirm SR and FG activity, active plans, HVX overrides and any fallback. Host call overlap alone cannot establish parallel execution on the HTP.
- [x] Compare game and output FPS, presentation 1% lows, SR and FG queue and inference times, generated/eligible pairs, busy skips, cuts, errors, overlaps and rejections. Use 120-input summaries and separate per-frame diagnostics.
Track matched long runs and power in 3F. Track timing distributions in 3D.

## 3. Improve motion and idle behavior · Complete

- [x] **RIFE false cuts.** The 960×540 high-contrast 8 px pan triggered the high-difference test on Quality, Fast and Ultra Fast. Check for [consistent horizontal motion](../dm/gfx/vk_android/vela/fg_activity.hpp) before confirming a cut. The [regression test](../dm/gfx/tests/t_vela_activity.cpp) covers both directions. The original offscreen stress run improved from 22/25 to 25/25. Standard cases passed 75/75 and genuine cut copies passed 9/9.
- [x] **P1 static scenes.** Skip FG inference and synthesis on still pairs across all five presets. Offscreen sequences passed 345/345 checks at three sizes with simulated QNN calls. All 180 idle pairs avoided inference. Slow pans and HUD changes woke FG immediately.
- [x] Measure inference counts on the map, battle overlay, title, menu and continue dialog. Exercise exact holds, resumption, slow motion and small HUD changes on the HTP.
- [x] Compare the real [`mean_dy` output](../dm/gfx/vk_android/vela/framegen.inc) for FG2 and Fused on pans and cuts. The device result supersedes the offline luma proxy for these models.
Track longer pauses and visual artifacts in 3E, and idle energy in 3F.

## 3B. Select the optical flow path by model · First device comparison complete

- [x] **P0** Run `edge_snap480` after the 480×270 decode for MLFI FG2, MLFI Fused and RIFE Quality. The edge pass corrected an injected displacement and preserved uniform and zero motion.
- [x] **P0** Support `decode_rife_hires` at 224×128 for RIFE Ultra Fast and 256×160 for RIFE Fast. Pass the actual flow dimensions to the warp shader. The [selection tests](../dm/gfx/tests/t_vela_flow.cpp) cover all five models.
- [x] **P1** Retain the original 480×270 decoder. All 150 fallback checks passed across a forced override (`DM_VELA_FLOW=0`), either shader missing, invalid shader headers, pipeline creation failure and native image allocation failure.
- [x] **P1** Check the packaged shaders and all 11 model hashes. Standard cases passed 75/75, stress cases 100/100, direct flow checks 17/17 and idle, motion, cut and reset sequences 345/345. Host dispatch tests covered all four plans.
- [x] **P1** Diagnose the fast RIFE presets offscreen and retain both paths for device comparisons.
- [x] Compare all five presets against `DM_VELA_FLOW=0` on both drivers with plan B. Measure full-frame and edge error on identical inputs within each driver, and collect live frame rates, GPU busy time and available presentation latency samples.
- [ ] **P2** Evaluate the optional `splat_flow` pass separately for multi-frame generation.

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
- [x] **P1** Use Vela v0.28.0's 480×270 `decode_mlfi_s1` for Fast and Ultra Fast by default. Keep Edge Snap for the other three models. In [flow selection](../dm/gfx/vk_android/vela/fg_flow.hpp), `Legacy` refers to this 480×270 path. Every mode uses the updated `warp_mlfi`. Set `DM_VELA_FLOW=2` for upstream routing or `0` for the 480×270 path alone.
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
- [x] Compare the two controls separately in longer windows at measured 60, 90 and 120 Hz. Cross-check Vulkan against SurfaceFlinger, exclude clock transitions and allow the expected 1/2-refresh alternation at 90 Hz. Starting temperatures were similar in the controlled repeats. Keep temperature matching in 3F.

## 3E. Compare quality across scenes · Device comparison complete

- [x] Compare all three flow settings on withheld frames and edge masks for the battle map and battle information view.
- [x] [Measure fixed HUD text](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-3e-image-quality) over consecutive frames separately from full-frame and edge error. Inspect targeting brackets, occlusion, moving portraits and translucent HUD against uncompressed originals. Distinguish the rewind timeline from the live battlefield.
- [x] Check subtitles and resumption after a long dialogue hold. Distinguish animated waiting scenes from exact repeats.
- [x] Compare FG2 with Fused and Fast with Quality. Include reversals, pans and cuts. Keep the current defaults until visual inspection and timing support a change.
- [ ] **P2 follow-up** Isolate local transitions in a repeatable test. Measure disappearing text and portrait fragments below the bright-text threshold, and distinguish trailing corners already in the source from defects introduced by FG.

## 3F. Measure sustained performance and energy · P1

- [ ] Check a reliable power source before drawing energy conclusions. USB net current and zero-valued rail samples are unusable. Compare true stills, animated menus and play separately.
- [ ] Verify the minimap and bottom-right battle controls before measuring. Exclude the rewind timeline from battlefield windows. Match refresh, starting temperature, brightness, save and camera motion. Compare Fused A with serial 4/4, then FG2 and Ultra Fast A/B. Measure frame intervals, queue delays, power, energy per displayed frame and thermal throttling over repeated long runs.

## 4. Add RIFE Ultra · P1 · On hold

- [ ] Compile the Package 42 448×256 and 576×320 graphs for HTP v81. Adapt tensor allocation and flow decoding. Preserve the existing five presets.
- [ ] Compare both new presets with RIFE Quality for detail, ghosting, memory, frame time and power. Repeat the pan and cut tests before recommending either preset.

## 5. Evaluate latency modes · P1

- [x] Compare Vela v0.28.0 at `52c97e3` with Android. In `npu-layer/npufg/vela_mlfifg_layer.cpp`, `parseLatencyModeStr` maps Fast to microlag (0), Instant to zerolag (1), Max Smooth to buffered (2). Fast limits the lead of the first output and can flush a late real frame. Instant queues the real frame first, then extrapolates with a sample time above 1. Max Smooth allows more queue cushion. The displayed millisecond labels are upstream targets.
- [x] Android [queues the midpoint before the current frame](../dm/gfx/vk_android/vka_present.c) and [aligns desired times to the refresh grid](../dm/gfx/vk_android/vka_fgtime.h). Changing only a present deadline cannot implement Instant. It would also require real-first submission, extrapolation, safe image lifetimes and cut handling. Keep the current 2× path as the control.

- [ ] At 120 Hz, test whether a small, bounded increase in the lead of the generated image reduces long intervals without the full latency cost of disabling the first-image cap. Compare against both 3D controls. Retain the refresh grid.
- [ ] Evaluate Instant, Fast and Max Smooth at 2×. Compare input-to-display latency, missed presents and frame pacing at matched refresh rates. Keep latency selection independent of NPU scheduling.

## 6A. Evaluate adaptive scheduling · P1

- [ ] Use phase 2 profiles to locate GPU waits and SR/FG contention. Evaluate cross-frame overlap and FG deadlines against the best fixed plan.

## 6B. Evaluate low-motion policies · P2

- [ ] Preserve tiny HUD updates and slow camera motion. Measure the savings over exact-repeat detection before changing thresholds.
- [ ] Compare dynamic model selection against fixed presets under varying frame budgets and thermal load. Check for repeated switching, visual discontinuities and changes in power.

## 7. Evaluate 3× and 4× generation · P2

- [ ] Measure the time and memory needed for multiple intermediate frames. Check frame order, cuts, history resets, input latency and sustained performance against 2× before deciding which modes to offer.

## 8. System driver tuning · P3

- [ ] Keep a short compatibility run per round. If tuning resumes, separate input copy, pack dispatch and fence wait before attributing the driver difference to a shader or the NPU.
