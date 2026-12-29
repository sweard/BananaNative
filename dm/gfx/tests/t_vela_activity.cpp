// Exercise cut and pause decisions independently of Vulkan and the HTP runtime.
#include "../vk_android/vela/fg_activity.hpp"
#include <cassert>
#include <cstddef>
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

static void low_motion() {
    // The optional shader appends native counters after the unchanged grid.
    static_assert(offsetof(FgActivity,detail)==(2+16*480*2)*sizeof(uint32_t));
    static_assert(sizeof(FgActivity::Detail)==6*sizeof(uint32_t));
    using L=FgLowMotion;
    assert(L::select(nullptr)==L::Off && L::select("0")==L::Off && L::select("2x")==L::Off);
    assert(L::select("1")==L::Observe && L::select("2")==L::Pause);
    FgActivity a{};
    L off{}, audit{}, apply{};
    audit.mode=L::Observe;
    apply.mode=L::Pause;
    assert(off.idle(a) && audit.idle(a) && apply.idle(a));
    // Native RGB saw a HUD update outside the grid's filtering footprint.
    a.detail.veto=1;
    assert(off.idle(a) && audit.idle(a) && !apply.idle(a));
    a.changed=1;
    const FgActivity::Detail noise{0,765,1000,2000,65535,600};
    a.detail=noise;
    for(int i=0;i<4;++i) {
        assert(!off.idle(a) && !audit.idle(a));
        assert(apply.idle(a)==(i>=2));
    }
    assert(!off.counts.pairs && audit.counts.pairs==6 && audit.counts.grid_idle==2);
    assert(audit.counts.wake==1 && audit.counts.saved==2 && audit.counts.repeats==1);
    assert(apply.counts.noise==2 && apply.counts.saved==2 && apply.counts.wake==1);
    apply.counts={};  // Reporting must not rearm an already paused scene.
    assert(apply.idle(a));
    apply.reset();  // Lost ticket, resize, or history reset.
    assert(!apply.idle(a) && !apply.idle(a) && apply.idle(a));
    for(auto v : {FgActivity::Detail{1,765,1000,2000,65535,600}, // strong change
                  FgActivity::Detail{0,764,1000,2000,65535,600}, // local
                  FgActivity::Detail{0,765,1000,2001,65535,600}, // fade
                  FgActivity::Detail{0,765,1000,2000,65534,600}, // periodic
                  FgActivity::Detail{0,765,1000,2000,65535,59},  // isolated oblique drift
                  FgActivity::Detail{0,765,1000,2000,65535,601}}) { // edge
        a.detail=v;
        assert(!apply.idle(a));
        a.detail=noise;
        assert(!apply.idle(a) && !apply.idle(a) && apply.idle(a));
    }
    a.detail={};
    a.changed=0;
    assert(apply.idle(a) && apply.streak==0);
    std::puts("MLFI FG2 native repeats, low-motion audit, pause and immediate wake PASS");
}

int main() {
    // An odd half-size level samples ceil(w/2)*ceil(h/2) luma values.
    constexpr unsigned n=481*271;
    auto classify=[](FgBlockStats s) { return s.state(961,541); };
    assert(classify({})==FgBlockStats::Still);
    assert(classify({n*20,0,n*150,n/3})==FgBlockStats::Moving);
    assert(classify({n*50,0,n*55,0})==FgBlockStats::Moving);
    assert(classify({n*50,0,n*51,n/2})==FgBlockStats::Moving);
    assert(classify({n*40,0,n*41,0})==FgBlockStats::Moving);
    assert(classify({n*60,0,n*150,n/3})==FgBlockStats::Cut);
    assert(classify({n*15,n*150,n*50,n/2})==FgBlockStats::Cut);
    assert(classify({n*24,0,n*100,n*3/4})==FgBlockStats::Cut);
    low_motion();
    FgActivity activity{};
    assert(!activity.mlfi_cut());
    constexpr uint32_t full=255*FgActivity::width*FgActivity::height;
    // Same high difference, different motion. A pan must still generate, even
    // if a large shift pushes the independent MLFI sum over its threshold.
    activity.mlfi_diff=full/3;
    for(int shift : {-24,-4,4,24}) {
        for(int y=0;y<activity.rows;++y) for(int x=0;x<activity.width;++x)
            activity.samples[y][x]={color(2*x+shift,y),color(2*x-shift,y)};
        assert(!activity.mlfi_cut());
    }
    // A small region that happens to match a shift must not veto a real cut.
    for(int y=0;y<activity.rows/2;++y)
        for(auto &p:activity.samples[y]) p.current=0;
    assert(activity.mlfi_cut());
    for(auto &row:activity.samples) for(auto &p:row) p={0,0xffffff};
    activity.mlfi_diff=full;
    assert(activity.mlfi_cut());
    activity.mlfi_diff=full*22/100;
    assert(!activity.mlfi_cut());
    ++activity.mlfi_diff;
    assert(activity.mlfi_cut());
    activity.mlfi_diff=0;
    assert(!activity.mlfi_cut());
    std::puts("MLFI FG2 horizontal pans, local motion, threshold and genuine cuts PASS");
}
