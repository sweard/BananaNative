#pragma once

// Only the optical flow field changes size. Luma stays at 480x270 and
// the mask always follows the model's tensor dimensions.
struct FgFlow {
    enum Path { Legacy, EdgeSnap, Native } path{Legacy};
    int width{480}, height{270};

    static constexpr FgFlow select(bool rife, int w, int h, bool automatic) {
        if(!automatic) return {};
        // Vela v0.28.0 also uses the native decoder for the small RIFE tiers.
        if(rife && (w<=256 || (w>=448 && h>=256))) return {Native,w,h};
        return {EdgeSnap};
    }

    const char *name() const {
        return path==Native ? "decode_rife_hires" : path==EdgeSnap ? "edge_snap480" : "legacy";
    }
};
