// SPDX-License-Identifier: GPL-3.0-or-later
// Only called for a recognized LSFG 4 shader set. Keep DXVK and its exceptions
// behind the C boundary. Ownership of a successful translation goes to lsfg_modules.
#include <dxbc_module.h>
#include <cstdlib>
#include <cstring>

extern "C" uint32_t *lsfg_dxbc_compile(const uint8_t *bytes, size_t size, uint32_t *nwords) {
    try {
        dxvk::DxbcReader reader(reinterpret_cast<const char *>(bytes), size);
        dxvk::DxbcModule module(reader);
        const auto code = module.compile(dxvk::DxbcModuleInfo{}, "CS");
        auto *words = static_cast<uint32_t *>(std::malloc(code.size()));
        if (!words) return nullptr;
        std::memcpy(words, code.data(), code.size());
        *nwords = code.dwords();
        return words;
    } catch (...) {
        return nullptr;
    }
}
