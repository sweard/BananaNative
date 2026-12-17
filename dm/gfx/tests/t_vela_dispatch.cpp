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

static void check_prediction() {
    VelaPredictor p{};
    constexpr uint64_t r=8000000, graph=11000000;
    for(int i=0;i<4;++i) {
        auto s=vela_schedule(&p,r,30000000);
        assert(!vela_allowance(&s,1000000));
        vela_observe(&p,graph,0);
    }
    assert(vela_schedule(&p,r+1000,30000000).cap_ns && p.good==4);
    auto s=vela_schedule(&p,r,24000000);
    assert(vela_allowance(&s,1000000)==2000000);
    assert(vela_allowance(&s,4000000)==500000);
    assert(!vela_allowance(&s,5000000) && !vela_allowance(&s,19000000));
    s.ready_ns=1000000;
    s.allowance_ns=vela_allowance(&s,s.ready_ns);
    s.waited_ns=s.allowance_ns+100000;
    assert(vela_overrun(&s));
    vela_complete(&p,&s,s.ready_ns+s.waited_ns+graph);
    assert(!p.good && p.cost_ns==graph);
    for(int i=0;i<4;++i) {
        assert(!vela_schedule(&p,r,30000000).cap_ns);
        vela_observe(&p,graph,0);
    }
    assert(vela_schedule(&p,r,30000000).cap_ns);
    s.waited_ns=0;
    vela_complete(&p,&s,s.budget_ns+1);
    assert(!p.good && p.cost_ns==s.budget_ns+1-s.ready_ns);
    p={graph,r,4};
    vela_observe(&p,graph+8000000,1);
    assert(!p.good && p.cost_ns==graph+8000000);
    vela_observe(&p,graph,0);
    assert(p.cost_ns==graph+7000000);
    for(int i=0;i<3;++i) vela_observe(&p,graph,0);
    assert(p.good==4 && !vela_schedule(&p,r*2,50000000).cap_ns && !p.good && !p.cost_ns);
    std::puts("FG budget, elapsed pack cost, bounded slack, cooldown and refresh reset PASS");
}

static void check_admission(bool adaptive, bool slack, bool reject) {
    HtpDispatch h;
    h.select(VELA_CONCURRENT_2,true);
    std::promise<void> entered,release;
    std::thread replay([&] {
        HtpDispatch::Sample sr;
        h.run(false,sr,[&](bool parallel) {
            assert(parallel);
            entered.set_value();
            release.get_future().wait();
            return true;
        });
    });
    entered.get_future().wait();
    VelaSchedule s{};
    s.adaptive=adaptive;
    s.cap_ns=2000000;
    s.budget_ns=slack ? 1000000000 : 1;
    s.reserve_ns=12000000;
    HtpDispatch::Sample fg;
    fg.schedule=&s;
    fg.entry=HtpDispatch::Clock::now();
    int calls=0;
    bool done=h.run(true,fg,[&](bool parallel) {
        if(++calls==1) {
            assert(parallel && h.in_flight==3);
            release.set_value();
            return !reject;
        }
        assert(!parallel && h.in_flight==2);
        return true;
    });
    replay.join();
    assert(s.pending && !!s.allowance_ns==slack && !!s.timed_out==(adaptive && slack));
    assert(!!s.waited_ns==!!s.timed_out);
    assert(done && calls==1+reject && h.active==(reject ? VELA_SERIAL_2 : VELA_CONCURRENT_2));
    auto stats=h.finish({true,false,true},done,!done,0,fg);
    assert(stats.generated==1 && stats.rejected==unsigned(reject) && stats.overlaps==1);
    if(reject) {
        VelaSchedule reset{};
        fg.schedule=&reset;
        h.run(true,fg,[](bool parallel) { assert(!parallel); return true; });
        assert(!reset.allowance_ns && !reset.waited_ns);
    }
}

int main() {
    check_prediction();
    check_admission(false,true,false);
    check_admission(true,false,false);
    check_admission(true,true,false);
    check_admission(true,true,true);
    std::puts("Adaptive and B contention, timeout without skipping, sticky serial fallback PASS");
    assert(vela_requested_plan(VELA_AUTO)==VELA_CONCURRENT_2);
    for(int plan=0;plan<VELA_DISPATCH_COUNT;++plan)
        assert(vela_requested_plan(plan)==plan);
    assert(vela_requested_plan(VELA_ADAPTIVE)==VELA_CONCURRENT_2);
    assert(vela_requested_plan(VELA_ADAPTIVE+1)==VELA_SERIAL_4);
    std::puts("Automatic FG2 plan B, explicit overrides and invalid plan fallback PASS");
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
    h.finish({true,true,false},true,false,1,{});  // FG2 cut before inference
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
