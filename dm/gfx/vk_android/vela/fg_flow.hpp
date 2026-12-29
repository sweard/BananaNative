#pragma once
#include <cstdint>
#include <cstring>

// MLFI FG2 always decodes to a 480x270 field. Edge Snap is optional.
struct FgFlow {
    enum Path { Legacy, EdgeSnap } path{Legacy};
    static constexpr int width=480, height=270;

    static FgFlow select(const char *setting) {
        return {setting && std::strcmp(setting,"0")==0 ? Legacy : EdgeSnap};
    }

    const char *name() const { return path==EdgeSnap ? "edge_snap480" : "legacy"; }
};

// Color uses three slots only for Instant with GFFE. Luma, flow and HUD still
// alternate independently. A gap or ring change primes the new history.
struct FgHistory {
    uint64_t last{};
    unsigned slots{};
    struct Frame {
        unsigned current, previous, older;
        bool pair, compensate;
    };
    Frame advance(uint64_t ticket,bool interpolate,bool gffe,bool prior_flow) {
        const unsigned n=gffe ? 3 : 2;
        const bool pair=interpolate && last && ticket==last+1 && n==slots;
        last=ticket;
        slots=n;
        const unsigned i=ticket%n;
        return {i,(i+n-1)%n,(i+1)%n,pair,gffe && pair && prior_flow};
    }
};
