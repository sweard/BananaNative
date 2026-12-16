# Vela NPU TODO for Android

Updated 2026-12-16 · SM8850 / HTP v81 · Vela v0.28.0 · Baseline commit `a2a2acb5`

**Current status** — [Phase 5B on device](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-5b-device-results) confirmed one fewer queue submission per SR frame with the direct fence. Neither switch gave a repeatable 1% low gain. Keep the [Phase 5 midpoint allowance](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-5-device-results), the [verified scheduling and decoder choices](../dm/games/04007EF01F8AE000/README.md#vela-0280-phase-3d-device-results) and [both pacing defaults](../dm/games/04007EF01F8AE000/README.md#vela-0280-cadence-follow-up). MLFI FG2 is now the only Vela frame generation (FG) model. Its graph and all six super-resolution (SR) graphs are unchanged. Earlier multi-model test results below describe previous builds.

**Next run** — Use Turnip v27.0.0-R3 as the primary driver on a virtual display with Fire Emblem Fortune's Weave. Keep Mainline v32 for comparison with 3B and the system driver for short compatibility checks. Use MLFI FG2 at 2× with Auto (plan B) and serial fallback. Check upgrades from prior Vela selections and switching to Native FG, LSFG and Off.

**Order** — Skip all remaining phase 3 work. Phase 4 is retired. In phase 5, isolate the game-thread and replay spikes around turns before comparing latency modes at 2×. Follow with phase 6A using the phase 2 scheduling profiles. Defer low-motion policies, higher multipliers and system-driver tuning.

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
- [x] **FG2-only build** Remove the other four graphs, their shader paths and the preset controls. Verify the seven retained graph hashes, Auto and manual plans, prior Vela selections and [flow fallback](../dm/gfx/tests/t_vela_flow.cpp). The packaged shaders passed 35/35 grid cases and 5/5 missing-Edge-Snap cases. Both flow paths passed 175/175 sequence steps each with simulated HTP calls. Device verification is pending.
- [ ] **5C** Trace game-thread CPU and guest waits before the FPS tick, then the first and last replay submissions for the same ticket. Check the 250–350 ms interval after direction changes against longer holds and vary the sampling offset. Distinguish delayed game work from replay backlog before tuning either.
- [ ] Use 00 (both off) as the timing reference and 10 (direct fence only) as the first candidate for repeated trace-off comparisons at matched temperatures. Recheck 1% lows, three- and four-or-more-refresh gaps, p99 handoff and original latency before choosing defaults. The Phase 5B test build starts with both switches on.
- [ ] Evaluate Instant, Fast and Max Smooth at 2×. Compare input-to-display latency, missed presents and frame pacing at matched refresh rates. Keep latency selection independent of NPU scheduling.

## 6A. Evaluate adaptive scheduling · P1

- [ ] Use phase 2 profiles to locate GPU waits and SR/FG contention. Evaluate cross-frame overlap and FG deadlines against the best fixed plan.

## 6B. Evaluate low-motion policies · P2

- [ ] Preserve tiny HUD updates and slow camera motion. Measure the savings over exact-repeat detection before changing thresholds.

## 7. Evaluate 3× and 4× generation · P2

- [ ] Measure the time and memory needed for multiple intermediate frames. Check frame order, cuts, history resets, input latency and sustained performance against 2× before deciding which modes to offer.

## 8. System driver tuning · P3

- [ ] Keep a short compatibility run per round. If tuning resumes, separate input copy, pack dispatch and fence wait before attributing the driver difference to a shader or the NPU.
