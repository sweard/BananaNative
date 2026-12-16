# Vela NPU TODO for Android

Updated 2026-12-16 · SM8850 / HTP v81 · Vela v0.28.0 · Baseline commit `a2a2acb5`

**Current status** — Phase 3's RIFE pan fix and automatic pause passed offscreen tests. Keep the current five frame generation (FG) models and six super-resolution (SR) models for comparison.

**Device testing awaits user confirmation.** This applies to every phase. Combine the outstanding phase 3 checks with the phase 2 device comparisons. The two new Ultra models remain on hold.

## 1. Upgrade and restore scheduling · Complete

- [x] **P0** Update the FG shaders, optical flow decoding and FSR 4 provider precision and reconstruction fixes. Preserve Android NPU optimizations.
- [x] Compare Package 42 with Package 40. All 11 existing models have matching weights. Retain the four-thread compiled contexts and request two FG threads at runtime for plans B and C.
- [x] Restore concurrent SR and FG submission, serial fallback, live plan selection and timing counters. Cover the four plans with [host tests](../dm/gfx/tests/t_vela_dispatch.cpp).
- [x] Build the debug APK and record the offscreen baseline. All 75 standard FG cases and four FSR K2 cases passed. The high-contrast stress run passed 22 of 25 cases. Track the three failures in phase 3.

Host tests used simulated QNN calls and synthetic shader inputs. See the [build and scheduling notes](README.md#local-vela-npu-build-for-sm8850) for the configuration.

## 2. Compare the four plans · Awaiting confirmation

Use [XC2 NS2](../dm/games/0400E95004038001/README.md) as the primary workload and [Fire Emblem Fortune's Weave](../dm/games/04007EF01F8AE000/README.md) as a cross-check. Follow the [device test guide](TESTING.md) with `dev.nxnative.android`, isolated saves, the system driver and Turnip.

| Plan | `DM_VELA_DISPATCH` | Scheduling | SR / FG HVX threads | Comparison |
|---|---|---|---|---|
| Baseline | 0 | Serial | 4 / 4 | Reference |
| A | 1 | Concurrent | 4 / 4 | Compare with baseline to isolate scheduling |
| B (default) | 2 | Concurrent | 4 / 2 | Compare with A to isolate the FG thread count |
| C | 3 | Serial | 4 / 2 | Compare with baseline for thread count and B for scheduling |

- [ ] Hold the scene, resolution, models, FPS cap, refresh rate and starting temperature steady within each comparison. Confirm both SR and FG actually ran.
- [ ] Record requested and active plans, QNN override acceptance and fallback reasons. Separate fallback runs from the requested plan's results. Host call overlap alone cannot establish parallel execution on the HTP.
- [ ] Compare game and output FPS, 1% lows, SR and FG queue and inference times, generated/eligible pairs, busy skips, cuts, errors, overlaps and rejections. Use the 120-input summaries and enable `DM_FG_TIMINGS=1` for diagnosis.
- [ ] Compare power, temperature and sustained throttling. Review character trails, HUD flicker and reconstruction quality in matched scenes. Record unavailable measurements explicitly.
- [ ] Document the results per game and driver, then decide whether to retain B as the default.

## 3. Improve motion and idle behavior · Offscreen checks complete

- [x] **RIFE false cuts.** The 960×540 high-contrast 8 px pan triggered the high-difference test on Quality, Fast and Ultra Fast. Check for [consistent horizontal motion](../dm/gfx/vk_android/vela/fg_activity.hpp) before confirming a cut. The [regression test](../dm/gfx/tests/t_vela_activity.cpp) covers both directions. The original offscreen stress run improved from 22/25 to 25/25. Standard cases passed 75/75 and genuine cut copies passed 9/9.
- [x] **P1 static scenes.** Skip FG inference and synthesis on still pairs across all five presets. Offscreen sequences passed 345/345 checks at three sizes with simulated QNN calls. All 180 idle pairs avoided inference. Slow pans and HUD changes woke FG immediately.
- [ ] Measure idle power and inference counts on the device in menus, maps and dialogue. Check slow motion, small HUD animations and transitions into and out of pauses for stale frames or pacing changes.
- [ ] **MLFI verification.** Compare the real [`mean_dy` output](../dm/gfx/vk_android/vela/framegen.inc) for FG2 and Fused on pans and cuts. The 10/10 offline luma proxy result leaves actual NPU behavior open.
- [ ] Check moving silhouettes, subtitles, small objects and translucent HUD elements for trails, tearing and flicker. Keep repeatable examples for regressions.

## 4. Add RIFE Ultra · P1 · On hold

- [ ] Compile the Package 42 448×256 and 576×320 graphs for HTP v81. Adapt tensor allocation and flow decoding. Preserve the existing five presets.
- [ ] Compare both new presets with RIFE Quality for detail, ghosting, memory, frame time and power. Repeat the pan and cut tests before recommending either preset.

## 5. Evaluate latency modes · P2

- [ ] Evaluate Instant, Fast and Max Smooth at 2×. Compare input-to-display latency, missed presents and frame pacing at matched refresh rates. Keep latency selection independent of NPU scheduling.

## 6. Evaluate adaptive scheduling · P2

- [ ] Use phase 2 profiles to locate GPU waits and SR/FG contention. Evaluate cross-frame overlap and FG deadlines against the best fixed plan.
- [ ] Compare dynamic model selection against fixed presets under varying frame budgets and thermal load. Check for repeated switching, visual discontinuities and changes in power.

## 7. Evaluate 3× and 4× generation · P2

- [ ] Measure the time and memory needed for multiple intermediate frames. Check frame order, cuts, history resets, input latency and sustained performance against 2× before deciding which modes to offer.
