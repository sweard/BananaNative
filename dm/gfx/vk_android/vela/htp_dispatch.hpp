#pragma once
#include "dispatch.h"
#include "schedule.h"
#include <atomic>
#include <chrono>
#include <mutex>
#include <shared_mutex>

// One replay producer and one present producer. Only their graph executions
// may overlap. Context registration, teardown and mode changes are exclusive.
struct HtpDispatch {
    using Clock = std::chrono::steady_clock;
    std::shared_timed_mutex gate;
    std::atomic<int> active{VELA_SERIAL_4};
    std::atomic<unsigned> in_flight{0};
    std::atomic<uint64_t> overlaps{0};
    std::atomic<unsigned> rejected{0};

    struct Sample {
        double queue_ms{}, graph_ms{};
        VelaSchedule *schedule{};
        Clock::time_point entry{};
    };
    struct Frame {
        bool pair{}, cut{}, ran{}, idle{};
    };
    // Only the present thread accesses the FG window. SR publishes a completed
    // call after graphExecute, never while it waits for a GPU fence.
    VelaDispatchStats window{};
    std::mutex sr_mutex;
    unsigned sr_calls{};
    Sample sr_total{};

    void select(int requested, bool configured) {
        std::lock_guard lock(gate);
        active = configured ? vela_dispatch(requested) : VELA_SERIAL_4;
        window = {};
        overlaps = 0;
        rejected = 0;
        sr_calls = 0;
        sr_total = {};
    }

    static double elapsed(Clock::time_point begin) {
        return std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
    }

    // execute returns false only for a recoverable concurrent QNN rejection.
    // Drain both producers before retrying serially. Stay serial until reselected.
    template<class Execute>
    bool run(bool fg, Sample &sample, Execute execute, bool wait_for_sr=true) {
        auto start=Clock::now();
        if(fg && sample.schedule && active.load()==VELA_CONCURRENT_2) {
            auto &s=*sample.schedule;
            s.ready_ns=std::chrono::duration_cast<std::chrono::nanoseconds>(start-sample.entry).count();
            s.allowance_ns=vela_allowance(&s,s.ready_ns);
            s.pending=(in_flight.load() & 1u)!=0;
            if(wait_for_sr && s.adaptive && s.pending && s.allowance_ns) {
                // Give an already executing SR a bounded head start. Release
                // the exclusive gate before FG so later SR can still overlap.
                // A timeout goes straight to B. Recheck rejection under lock.
                std::unique_lock drain(gate,std::defer_lock);
                s.timed_out=!drain.try_lock_until(start+std::chrono::nanoseconds(s.allowance_ns));
                s.waited_ns=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count();
            }
        }
        auto invoke=[&](bool parallel) {
            sample.queue_ms+=elapsed(start);
            const unsigned bit=fg ? 2u : 1u;
            const auto begin=Clock::now();
            bool ok;
            {
                if(in_flight.fetch_or(bit)&~bit) ++overlaps;
                struct Clear {
                    std::atomic<unsigned> &mask;
                    unsigned bit;
                    ~Clear() { mask.fetch_and(~bit); }
                } clear{in_flight,bit};
                ok=execute(parallel);
            }
            sample.graph_ms+=elapsed(begin);
            if(!fg && ok) {
                std::lock_guard lock(sr_mutex);
                ++sr_calls;
                sr_total.queue_ms+=sample.queue_ms;
                sr_total.graph_ms+=sample.graph_ms;
            }
            return ok;
        };
        if(vela_concurrent(active.load())) {
            std::shared_lock lock(gate);
            const int plan=active.load();
            if(vela_concurrent(plan)) {
                if(invoke(true)) return true;
                ++rejected;
                active=plan==VELA_CONCURRENT_2 ? VELA_SERIAL_2 : VELA_SERIAL_4;
                start=Clock::now();
            }
        }
        std::unique_lock lock(gate,std::defer_lock);
        if(!fg) lock.lock();
        else if(!(wait_for_sr ? lock.try_lock_for(std::chrono::milliseconds(8)) : lock.try_lock())) {
            sample.queue_ms+=elapsed(start);
            return false;
        }
        return invoke(false);
    }

    VelaDispatchStats finish(const Frame &frame, bool success, bool busy, double pack_ms, const Sample &fg) {
        auto &w=window;
        // Never average a long run of concurrent timings into a fallback plan.
        const int plan=active.load();
        if(w.active!=plan) w={};
        w.active=plan;
        ++w.inputs;
        const bool eligible=frame.pair && !frame.idle;
        w.pairs+=eligible;
        w.generated+=eligible && success && !busy && !frame.cut;
        w.busy+=busy;
        w.cuts+=frame.cut;
        w.errors+=!success;
        w.fg_calls+=frame.ran;
        w.pack_ms+=pack_ms;
        w.fg_queue_ms+=fg.queue_ms;
        w.fg_ms+=fg.graph_ms;
        w.overlaps+=overlaps.exchange(0);
        w.rejected+=rejected.exchange(0);
        {
            std::lock_guard lock(sr_mutex);
            w.sr_calls+=sr_calls;
            w.sr_queue_ms+=sr_total.queue_ms;
            w.sr_ms+=sr_total.graph_ms;
            sr_calls=0;
            sr_total={};
        }
        const auto stats=w;
        if(w.inputs==120) window={};
        return stats;
    }
};
