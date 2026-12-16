#pragma once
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
