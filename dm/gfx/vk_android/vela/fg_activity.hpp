#pragma once
#include <cstdint>
#include <cstdlib>
#include <cstring>

// qcom_bm_luma.comp samples every other texel of the half-size level.
struct FgBlockStats {
    uint32_t difference, weber, luma, high;
    enum State { Moving, Still, Cut };
    State state(uint32_t width,uint32_t height) const {
        const float n=float((width+1)/2)*((height+1)/2);
        const float mean=difference/(n*255), light=luma/(n*255), fraction=high/n;
        const float limit=0.22f*(light<0.18f ? 0.55f+2.5f*light : 1.0f);
        if(mean>limit || (weber/(n*255)>0.50f && mean>0.045f && fraction>0.40f) ||
           (fraction>0.68f && mean>0.08f)) return Cut;
        return mean<0.0012f && fraction<0.005f ? Still : Moving;
    }
};
static_assert(sizeof(FgBlockStats)==16);

// Layout shared with fg_activity.comp. Each row covers the full window width.
struct FgActivity {
    static constexpr int width=480, height=270, rows=16;
    uint32_t changed, mlfi_diff;
    struct Pixel { uint32_t previous, current; };
    Pixel samples[rows][width];
    struct Detail {
        uint32_t veto, tiles, brighter, darker, phases, linked;

        bool noise() const {
            constexpr unsigned groups=((width+15)/16)*((height+7)/8);
            // Require some adjacent changes (isolated diagonal samples can
            // be a slow pan) but few enough to rule out connected contours.
            uint32_t changed=brighter+darker;
            return !veto && phases==0xffff && linked*50>=changed && linked*5<=changed &&
                   4*tiles>=3*groups && brighter && darker &&
                   brighter<=2*darker && darker<=2*brighter;
        }
    } detail;

    static int difference(uint32_t a, uint32_t b) {
        int error=0;
        for(int shift=0;shift<24;shift+=8)
            error+=std::abs(int((a>>shift)&255)-int((b>>shift)&255));
        return error;
    }

    bool horizontal_pan() const {
        // Search up to 5% of the window in both directions. Compare only the
        // common interior and stagger the samples to avoid periodic aliasing.
        constexpr int radius=width/20, stride=8, count=(width-2*radius)/stride;
        auto error=[&](int y,int dx) {
            int sum=0;
            const auto &row=samples[y];
            for(int x=radius+(y*3)%stride;x<width-radius;x+=stride)
                sum+=difference(row[x].previous,row[x+dx].current);
            return sum;
        };
        int base[rows], total=0;
        for(int y=0;y<rows;++y) {
            base[y]=error(y,0);
            total+=base[y];
        }
        // Require one common shift to explain most of the change across
        // at least 3/4 of the rows. Reject a local moving object or a fade.
        const int limit=12*3*count*rows; // mean residual <= 12 levels per RGB channel
        for(int step=1;step<=2*radius;++step) {
            const int dx=(step&1) ? (step+1)/2 : -step/2;
            int sum=0, improved=0;
            for(int y=0;y<rows;++y) {
                const int e=error(y,dx);
                sum+=e;
                improved+=2*e<base[y];
                if(sum>limit || 3*sum>=total) break;
            }
            if(improved>=3*rows/4 && sum<=limit && 3*sum<total) return true;
        }
        return false;
    }

    bool mlfi_cut() const {
        // The 480x270 grid contributes at most 33,048,000 to the sum.
        return mlfi_diff>0.22f*255*width*height && !horizontal_pan();
    }
};

struct FgLowMotion {
    enum Mode { Off, Observe, Pause };
    static Mode select(const char *value) {
        if(value && !std::strcmp(value,"1")) return Observe;
        if(value && !std::strcmp(value,"2")) return Pause;
        return Off;
    }

    Mode mode{};
    unsigned streak{};
    void reset() { streak=0; }

    enum Reason { Motion, Repeat, Noise };
    Reason classify(const FgActivity::Detail &d) {
        if(!d.noise()) {
            reset();
            return !d.veto && !d.tiles ? Repeat : Motion;
        }
        if(streak<3) ++streak;
        return streak==3 ? Noise : Motion;
    }

    struct Counts {
        unsigned pairs{}, grid_idle{}, repeats{}, noise{}, saved{}, wake{};
    } counts;

    bool idle(const FgActivity &activity) {
        bool grid=!activity.changed;
        if(mode==Off) return grid;
        auto why=classify(activity.detail);
        bool candidate=why!=Motion;
        ++counts.pairs;
        counts.grid_idle+=grid;
        counts.repeats+=why==Repeat;
        counts.noise+=why==Noise;
        counts.saved+=candidate && !grid;
        counts.wake+=!candidate && grid;
        return mode==Observe ? grid : candidate;
    }
};
