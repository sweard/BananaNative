# License of this folder: GPL-3.0-or-later

The LSFG 3.1 files here are a C port of the Lossless Scaling frame generation (LSFG) of [Eden](https://git.eden-emu.dev/eden-emu/eden)
(`src/video_core/frame_gen/{lossless_dll,lsfg_translate}.cpp`, `src/video_core/renderer_vulkan/present/{frame_gen_pacer,lsfg_*}.cpp`), which builds on
[lsfg-vk](https://github.com/PancakeTAS/lsfg-vk). Both are licensed GPL-3.0-or-later, and so is this folder: each file keeps its SPDX copyright lines
(Eden Emulator Project 2026, lsfg-vk 2025). The full license text is [COPYING](COPYING).

The LSFG 4.0 graph in `lsfg4.inc` adapts [LSFG4-Android, revision 96e093c4](https://github.com/snoozeGG/LSFG4-Android/blob/96e093c4d303dbb9634bbaca802ef9d0e1792471/LSFG-Android-Application/app/src/main/cpp/lsfg4/graph.cpp),
derived from [MAKO, revision 118f9a7](https://github.com/eugeniosegala/MAKO/tree/118f9a7) by Eugenio Segala and contributors (2025–2026, GPL-3.0-or-later).
The C port uses the existing Vulkan allocator and pacer, with immutable output descriptors for each multiplier.
`lsfg_dxbc.cpp` calls the [DXVK translator](https://github.com/snoozeGG/LSFG4-Android/tree/96e093c4d303dbb9634bbaca802ef9d0e1792471/lsfg-vk-android/thirdparty/dxbc)
from that same pinned source archive (zlib/libpng, see its LICENSE.md and VENDORED.md).

The rest of nxnative is MIT ([LICENSE](../../../../LICENSE)). The Android host links these files by default (`NX_LSFG`, `android/host/CMakeLists.txt`), and a
`libnxhost.so` or APK built with them is a combined work under GPL-3.0-or-later as a whole; see [android/NOTICE.md](../../../../android/NOTICE.md). Built with
`-DNX_LSFG=OFF` (Gradle `-PnxLsfg=false`), none of this folder is in it.

The shaders are not here and never are: they are read at run time from the user's own copy of `Lossless.dll` (Lossless Scaling, proprietary), which is not part of
this repository or of any APK.

| File | From Eden |
|---|---|
| `lsfg_dll.c` | `frame_gen/lossless_dll.cpp`, `frame_gen/lsfg_translate.cpp` (no translated-module cache) |
| `lsfg_pacer.c` | `present/frame_gen_pacer.cpp` |
| `lsfg_chain.c` | `present/lsfg_common.cpp`, `lsfg_chain.cpp`, `lsfg_mipmaps.cpp`, `lsfg_alpha.cpp`, `lsfg_beta.cpp`, `lsfg_gamma.cpp`, `lsfg_delta.cpp`, `lsfg_generate.cpp` |
| `lsfg.h` | the headers of those |
