// Exercise the cut decision independently of Vulkan and the device's HTP runtime.
#include "../vk_android/vela/fg_activity.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <initializer_list>

static uint32_t color(int x,int y) {
    uint32_t pixel=0;
    for(int c=0;c<3;++c) {
        auto value=std::lround(120+68*std::sin(x*0.153+c*1.35)+28*std::sin(y*0.09+c));
        pixel|=uint32_t(value)<<(8*c);
    }
    return pixel;
}

int main() {
    FgActivity activity{};
    // RIFE Quality, 960x540 with an 8 px pan. The high-difference fraction
    // alone (0.88485) triggered the cut despite a continuous horizontal shift.
    constexpr int pixels=288*160;
    const uint32_t pan[]={uint32_t(.16837*255*pixels),uint32_t(.30375*255*pixels),
                          uint32_t(.53653*255*pixels),uint32_t(.88485*pixels)};
    const uint32_t flash[]={255*pixels,255*pixels,255*pixels,pixels};
    const uint32_t unchanged[]={0,0,125*pixels,0};
    assert(!activity.scene_cut(unchanged,pixels));
    for(int shift : {-24,-4,4,24}) {
        for(int y=0;y<activity.rows;++y) for(int x=0;x<activity.width;++x)
            activity.samples[y][x]={color(2*x+shift,y),color(2*x-shift,y)};
        assert(!activity.scene_cut(pan,pixels));
    }
    // A small region that happens to match a shift must not veto a real cut.
    for(int y=0;y<activity.rows/2;++y)
        for(auto &p:activity.samples[y]) p.current=0;
    assert(activity.scene_cut(pan,pixels));
    for(auto &row:activity.samples) for(auto &p:row) p={0,0xffffff};
    assert(activity.scene_cut(flash,pixels));
    std::puts("RIFE horizontal pans, local motion and genuine cuts PASS");
}
