// The small MLFI graph and the fast RIFE graphs must take different paths.
#include "../vk_android/vela/fg_flow.hpp"
#include <cassert>
#include <cstdio>

int main() {
    struct Case { bool rife; int w,h; FgFlow::Path expected; };
    constexpr Case presets[]={
        {false,192,112,FgFlow::EdgeSnap},
        {false,320,180,FgFlow::EdgeSnap},
        {true,288,160,FgFlow::EdgeSnap},
        {true,224,128,FgFlow::Legacy},
        {true,256,160,FgFlow::Legacy},
    };
    for(auto p:presets) {
        auto automatic=FgFlow::select(p.rife,p.w,p.h,FgFlow::Automatic);
        assert(automatic.path==p.expected);
        assert(automatic.width==480 && automatic.height==270);
        auto legacy=FgFlow::select(p.rife,p.w,p.h,FgFlow::ForceLegacy);
        assert(legacy.path==FgFlow::Legacy && legacy.width==480 && legacy.height==270);
        auto upstream=FgFlow::select(p.rife,p.w,p.h,FgFlow::Upstream);
        bool native=p.expected==FgFlow::Legacy;
        assert(upstream.path==(native ? FgFlow::Native : FgFlow::EdgeSnap));
        assert(upstream.width==(native ? p.w : 480) && upstream.height==(native ? p.h : 270));
        std::printf("%s %dx%d -> %s, forced legacy, upstream %s %dx%d PASS\n",
                    p.rife?"RIFE":"MLFI",p.w,p.h,automatic.name(),upstream.name(),upstream.width,upstream.height);
    }
}
