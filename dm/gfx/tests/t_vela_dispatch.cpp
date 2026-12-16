// Hold the replay thread inside a simulated graph call. The present thread must
// enter concurrently or time out, according to the selected plan. No QNN SDK needed.
#include "../vk_android/vela/htp_dispatch.hpp"
#include <cassert>
#include <cstdio>
#include <future>
#include <thread>

static void check_plan(int plan, bool concurrent, int threads) {
    HtpDispatch h;
    h.select(plan,true);
    assert(h.active==plan && vela_fg_threads(plan)==threads);
    std::promise<void> entered, release;
    std::thread replay([&] {
        HtpDispatch::Sample sr;
        bool done=h.run(false,sr,[&](bool parallel) {
            assert(parallel==concurrent);
            entered.set_value();
            release.get_future().wait();
            return true;
        });
        assert(done);
    });
    entered.get_future().wait();
    HtpDispatch::Sample fg;
    bool ran=h.run(true,fg,[&](bool parallel) {
        assert(concurrent && parallel && h.in_flight==3);
        return true;
    });
    release.set_value();
    replay.join();
    assert(ran==concurrent && h.in_flight==0);
    auto s=h.finish({true,false,ran},true,!ran,1.25,fg);
    assert(s.inputs==1 && s.pairs==1 && s.sr_calls==1 && s.pack_ms==1.25);
    assert(s.fg_calls==ran && s.generated==ran && s.busy==!ran && s.overlaps==concurrent);
    assert(concurrent || s.fg_queue_ms>=7.0);
    std::printf("plan %d %s 4/%d: overlap=%llu busy=%u PASS\n",plan,concurrent?"concurrent":"serial",
                threads,(unsigned long long)s.overlaps,s.busy);
}

static void check_fallback(int plan, int serial, bool fg) {
    HtpDispatch h;
    h.select(plan,true);
    int calls=0;
    HtpDispatch::Sample sample;
    bool ran=h.run(fg,sample,[&](bool parallel) {
        ++calls;
        assert(parallel==(calls==1));
        return !parallel;
    });
    assert(ran && calls==2 && h.active==serial);
    HtpDispatch::Sample next;
    ran=h.run(!fg,next,[](bool parallel) { assert(!parallel); return true; });
    auto s=h.finish({true,false,true},ran,false,0,fg?sample:next);
    assert(s.active==serial && s.rejected==1 && s.sr_calls==1 && s.fg_calls==1 && s.generated==1);
    h.select(plan,true);
    assert(h.active==plan && h.window.inputs==0);
    std::printf("%s rejected: plan %d -> %d, serial retry and reselect PASS\n",fg?"FG":"SR",plan,serial);
}

int main() {
    assert(vela_requested_plan(VELA_AUTO,true)==VELA_CONCURRENT_4);
    assert(vela_requested_plan(VELA_AUTO,false)==VELA_CONCURRENT_2);
    for(bool fused : {false,true}) {
        for(int plan=0;plan<VELA_DISPATCH_COUNT;++plan)
            assert(vela_requested_plan(plan,fused)==plan);
        assert(vela_requested_plan(VELA_DISPATCH_COUNT,fused)==VELA_SERIAL_4);
    }
    std::puts("Automatic Fused A, other presets B, explicit overrides and invalid plan fallback PASS");
    check_plan(0,false,4);
    check_plan(1,true,4);
    check_plan(2,true,2);
    check_plan(3,false,2);
    for(bool fg : {false,true}) {
        check_fallback(1,0,fg);
        check_fallback(2,3,fg);
    }
    HtpDispatch h;
    for(int id : {-1,2,3,4}) {
        h.select(id,id<0 || id>=4);
        assert(h.active==VELA_SERIAL_4);
    }
    h.finish({},true,false,1,{});
    h.finish({true,true,false},true,false,1,{});  // RIFE cut before inference
    h.finish({true,true,false},true,false,1,{}); // MLFI cut before inference
    h.finish({true,false,false},false,false,1,{});
    VelaDispatchStats s{};
    for(int i=4;i<120;++i) s=h.finish({true,false,true},true,false,1,{1,2});
    assert(s.inputs==120 && s.pairs==119 && s.generated==116 && s.errors==1 && s.cuts==2);
    assert(s.fg_calls==116 && s.fg_queue_ms==116 && s.fg_ms==232 && s.pack_ms==120);
    s=h.finish({},true,false,0,{});
    assert(s.inputs==1 && !s.pairs && !s.fg_calls && !s.generated && !s.errors && !s.cuts);
    for(int i=0;i<8;++i) s=h.finish({true,false,false,true},true,false,1,{});
    assert(s.inputs==9 && !s.pairs && !s.fg_calls && !s.generated && !s.cuts && !s.busy);
    s=h.finish({true,false,true},true,false,1,{1,2});
    assert(s.inputs==10 && s.pairs==1 && s.generated==1 && s.fg_calls==1);
    std::puts("Idle inputs excluded from eligible pairs and immediate resume PASS");
    std::puts("HVX override rejection, invalid plan, cuts, errors and window rollover PASS");
}
