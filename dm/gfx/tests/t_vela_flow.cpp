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
        {true,224,128,FgFlow::Native},
        {true,256,160,FgFlow::Native},
    };
    for(auto p:presets) {
        auto automatic=FgFlow::select(p.rife,p.w,p.h,true);
        assert(automatic.path==p.expected);
        assert(automatic.width==(p.expected==FgFlow::Native ? p.w : 480));
        assert(automatic.height==(p.expected==FgFlow::Native ? p.h : 270));
        auto legacy=FgFlow::select(p.rife,p.w,p.h,false);
        assert(legacy.path==FgFlow::Legacy && legacy.width==480 && legacy.height==270);
        std::printf("%s %dx%d -> %s %dx%d, forced legacy 480x270 PASS\n",
                    p.rife?"RIFE":"MLFI",p.w,p.h,automatic.name(),automatic.width,automatic.height);
    }
}
