# Metroid Prime 4: Beyond (`010019A01E2F2000`)

Retro Studios' engine, SDK 19.3.15, NVN. The upstream 1.1.0 profile lists the
same main build that the Switch 2 Edition archive stores as its standalone base
snapshot. The exact build ID gates the profile. The upstream memory layout is
the 4 GiB reservation with a 3.25 GiB heap region.

## Shaders

The profile tables come from [nxnative](https://github.com/seedds/nxnative/tree/0adf5bbc6/dm/games/010019A01E2F2000).
The upstream set has 259,989 NVN shaders. The RFRM packs use 60-byte ADIR
entries and zstd MTRL resources. MaterialArchive.arc also carries an NVN2 chunk.
Check which format the Android run requests before making a selected library.

## Android bring-up

Android profile imported from branch commit `8d84fe869` with the upstream provenance above.
The Thor booted the exact Switch 2 Edition snapshot at about 60 fps on the system driver and Turnip with an existing compatible Vulkan library. A fresh full translation of the 259,989-shader library was outside this run.

- **Current:** The Switch 2 Edition base snapshot started on the system Vulkan
  driver and Turnip v27.0.0 R3 at about 60 fps. A longer Turnip run reached the
  opening narration and requested eight additional vertex and pixel shaders
  from `/Preload/DuplicateData.pak` and `/Preload/MPR4/PreloadMP4.pak`. Replaying
  that sequence with the expanded 3,549-shader library produced no missing
  shader requests.
- **Current:** The full 259,989-shader library (Vulkan chain `43356091a6bc`)
  reaches first-person play on the Thor from a Fury Green save. Turnip
  v27.0.0 R3 holds the selected 30 fps in the save room. The system driver
  also reaches the room without the multicoloured flashing.
  Coverage elsewhere remains open.
- **Clean split:** The rebuilt embedded Android packer read all 121 targeted
  archives of the Switch 2 Edition on the Thor. The output tables matched the
  profile byte for byte. An on-device sample translated and validated 111
  shaders, including every compute and geometry shader in the profile. The
  launcher also finished Finding shaders and started full translation with
  streamed checkpoints. The Prepare process used about 2,500 mappings during
  that split and stayed alive through the transition.

## Opening movies

**Resolved in the test build.** With the 30 fps gameplay limit on the Thor,
the 1080p60 AVC opening took 20.00 s per 10.00 s of steady playback on
the system driver. With the [limiter change](../../../docs/reference/frame-rate.md#a-host-frame-limit-slows-movie-playback)
and [RGBA conversion change](../../../docs/reference/movies.md#avc-conversion-falls-behind-at-1080p60-on-android),
the same measurement across the first two movies was 10.02–10.05 s on the
system driver and 10.04–10.07 s on Turnip v27.0.0 R3. Both delivered all
2,352 frames of the first movie. Exclude each decoder's first sample when
measuring steady playback. The game acquires the next movie's first pictures
while the previous one is playing, so that sample includes the wait.

## Arm cannon in Fury Green

**Resolved on Turnip R3 and the system driver.** Facing the door after loading Fury Green, the
arm cannon was black apart from its purple light. The 12,933-index draw
uses vertex shader `779ba0c9483cf863` and pixel shader `2012c9d70809fc27`.
The colour and reflection textures were populated. Binding 265 reads the
lighting buffer written by vertex shader `960f4924d83b55df`, which samples
five BC1 and one BC6H sparse volumes of 1408×256×1008 texels.

At (572, 99, 662) the mapped pages are 1819 in BC1 and 3638 in BC6H.
The old layout read pages 1988 and 3645. With the [volume layout fix](../../../docs/reference/rendering.md#sparse-volume-lighting-reads-unmapped-tiles)
the first RGB triple written during arrival changed from zero to
(5.34, 4.22, 2.01). In first-person play the barrel is green with metallic
highlights.

## Save station animation

**Resolved on Turnip R3 and the system driver.** The helmet and weapon drew separately while the
body disappeared. For the 49,971-index draw, the depth vertex shader
`b32a06605b79ab51` had input mask `0x61`. The colour vertex shader
`ab1c37d1ff059458` had only `0x1` despite reading weights at location 5
and integer bone indices at 6. With the indexed inputs expanded, the
torso, arms and legs render on entry and at the save prompt.

**Resolved on the system driver.** Room fragment shader `5eacc68f212024cc`
read an indexed array of 16 vectors from vertex shader `3c092225028cd4aa`,
which exports locations 0 through 8. Matching those locations removed the
flashing and the NaN scan no longer flagged the draw. Transform feedback
from geometry or tessellation stages remains unsupported.

## Fast Prepare

The v131072 full scan on the AYN Thor matched the profile and found [146 shader source files](shader_files.tsv).

## Found on this game

- [AVC conversion falls behind at 1080p60 on Android](../../../docs/reference/movies.md#avc-conversion-falls-behind-at-1080p60-on-android).
- [A host frame limit slows movie playback](../../../docs/reference/frame-rate.md#a-host-frame-limit-slows-movie-playback).
- [Indexed fragment varyings flash multicoloured on older Qualcomm](../../../docs/reference/rendering.md#indexed-fragment-varyings-flash-multicoloured-on-older-qualcomm).
- [Indexed vertex inputs leave a skinned mesh invisible](../../../docs/reference/rendering.md#indexed-vertex-inputs-leave-a-skinned-mesh-invisible).
- [Sparse volume lighting reads unmapped tiles](../../../docs/reference/rendering.md#sparse-volume-lighting-reads-unmapped-tiles).
- [Range reads for RFRM packs in packed dumps](../../../docs/reference/memory.md#trinity-shader-scans-materialized-the-entire-archive-android).
- [A large shader split exhausts Android's memory mappings](../../../docs/reference/packing.md#a-large-shader-split-exhausts-androids-memory-mappings) occurred during a cold scan of the Switch 2 Edition on the Thor. The process had 63,157 mappings against a limit of 65,530 while system RAM was still available. With the allocator change, the complete extraction used about 342 mappings during the scan.
