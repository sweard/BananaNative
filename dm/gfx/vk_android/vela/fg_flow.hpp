#pragma once

// Only the optical flow field changes size. Luma stays at 480x270 and
// the mask always follows the model's tensor dimensions.
struct FgFlow {
    enum Path { Legacy, EdgeSnap, Native } path{Legacy};
    enum Mode { ForceLegacy, Automatic, Upstream };
    int width{480}, height{270};

    static constexpr FgFlow select(bool rife, int w, int h, Mode mode) {
        if(mode==ForceLegacy) return {};
        // The 480x270 decoder's spatial search improves the two fast presets.
        // Keep Vela's native path available for matched comparisons.
        if(rife && w<=256) return mode==Upstream ? FgFlow{Native,w,h} : FgFlow{};
        if(rife && w>=448 && h>=256) return {Native,w,h};
        return {EdgeSnap};
    }

    const char *name() const {
        return path==Native ? "decode_rife_hires" : path==EdgeSnap ? "edge_snap480" : "legacy";
    }
};
