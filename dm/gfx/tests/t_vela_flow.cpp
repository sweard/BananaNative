#include "../vk_android/vela/fg_flow.hpp"
#include <cassert>
#include <cstdio>

int main() {
    static_assert(FgFlow::width==480 && FgFlow::height==270);
    assert(FgFlow::select(nullptr).path==FgFlow::EdgeSnap);
    assert(FgFlow::select("1").path==FgFlow::EdgeSnap);
    assert(FgFlow::select("2").path==FgFlow::EdgeSnap); // Old overrides keep FG2's default.
    assert(FgFlow::select("0").path==FgFlow::Legacy);
    assert(FgFlow{}.path==FgFlow::Legacy);
    std::puts("MLFI FG2 Edge Snap and legacy 480x270 flow PASS");
}
