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
    FgHistory h;
    assert(!h.advance(1,false,true,false).pair);
    auto first=h.advance(2,true,true,false);
    assert(first.pair && !first.compensate);
    unsigned colors[3]={0,1,2};
    for(unsigned ticket=3;ticket<20;++ticket) {
        auto f=h.advance(ticket,true,true,true);
        assert(f.pair && f.compensate);
        colors[f.current]=ticket;
        assert(colors[f.previous]==ticket-1 && colors[f.older]==ticket-2);
    }
    // Static pairs, cuts and skipped HTP work invalidate the previous flow.
    assert(!h.advance(20,true,true,false).compensate);
    assert(h.advance(21,true,true,true).compensate);
    assert(!h.advance(23,true,true,true).compensate);
    assert(!h.advance(24,false,true,true).pair);
    assert(!h.advance(25,true,false,true).pair);
    auto mid=h.advance(26,true,false,true);
    assert(mid.pair && !mid.compensate && mid.current==0 && mid.previous==1);
    assert(!h.advance(27,true,true,true).pair);
    h={};
    assert(!h.advance(28,true,true,true).compensate);
    std::puts("MLFI FG2 Edge Snap, legacy flow and Instant history PASS");
}
