#pragma once
#include <cstdint>

// One window for both producers. Count overlapping graph calls only once.
// Times are monotonic microseconds. The caller drains both producers before finish().
struct VelaPowerPolicy {
    enum Corner { Low, Balanced, Nominal };
    struct Vote {
        Corner core;
        uint32_t hmx_us;
        bool operator==(const Vote &) const = default;
    };
    unsigned running{}, clients{}, heat{}, cooler{};
    uint64_t start{}, busy{};

    void enter(bool fg,uint64_t now) {
        clients|=fg ? 2u : 1u;
        if(!running++) start=now;
    }
    void leave(uint64_t now) {
        if(!--running) busy+=now-start;
    }

    // Android status MODERATE and SEVERE. React immediately on the way up,
    // require two cooler windows before relaxing a limit.
    Vote finish(uint64_t window,unsigned status) {
        const unsigned level=status>=3 ? 2 : status>=2 ? 1 : 0;
        if(level>=heat || ++cooler>=2) {
            heat=level;
            cooler=0;
        }
        const bool dual=clients==3;
        const bool high=busy*100>window*58;
        const bool medium=dual || busy*100>=window*45;
        clients=0;
        busy=0;
        if(heat==2) return {Low,150};
        if(heat==1) return {medium ? Balanced : Low,dual ? 4000u : 500u};
        if(high) return {Nominal,50000};
        if(medium) return {Balanced,4000};
        return {Low,500};
    }
};
