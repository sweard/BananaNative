#pragma once
#include <cstdint>
#include <cstdlib>

// Layout shared with fg_activity.comp. Each row covers the full window width.
struct FgActivity {
    static constexpr int width=480, height=270, rows=16;
    uint32_t changed, mlfi_diff;
    struct Pixel { uint32_t previous, current; };
    Pixel samples[rows][width];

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

    bool scene_cut(const uint32_t *s,int pixels) const {
        const float norm=1.0f/(255*pixels);
        const float dy=s[0]*norm, weber=s[1]*norm, luma=s[2]*norm, high=float(s[3])/pixels;
        const bool candidate=dy>0.22f*(luma<0.18f ? 0.55f+2.5f*luma : 1.0f) ||
            (weber>0.50f && dy>0.045f && high>0.40f) || (high>0.68f && dy>0.08f);
        return candidate && !horizontal_pan();
    }
};
