#include "../vk_android/vela/power_policy.hpp"
#include <cassert>
#include <cstdio>

int main() {
    using Policy=VelaPowerPolicy;
    using Vote=Policy::Vote;
    constexpr Vote low{Policy::Low,500}, mid{Policy::Balanced,4000};
    constexpr Vote high{Policy::Nominal,50000}, hot{Policy::Low,150};
    Policy power;
    auto sample=[&](unsigned busy,unsigned thermal) {
        power.enter(false,100);
        power.leave(100+busy);
        return power.finish(1000,thermal);
    };
    assert(sample(449,0)==low);
    assert(sample(450,0)==mid);
    assert(sample(580,0)==mid);
    assert(sample(581,0)==high);
    // 40% SR + 40% FG overlap for 30% of the window.
    power.enter(false,0);
    power.enter(true,100);
    power.leave(400);
    power.leave(500);
    assert(power.busy==500 && power.finish(1000,0)==mid);
    power.enter(true,0);
    power.leave(25);
    power.enter(false,100);
    power.leave(135);
    assert(power.busy==60 && power.finish(1000,1)==mid);
    assert(sample(100,2)==low);  // A thermal cap must never raise the requested corner.
    assert(sample(900,2)==(Vote{Policy::Balanced,500}));
    assert(sample(900,3)==hot);
    assert(sample(900,1)==hot);
    assert(sample(900,4)==hot);
    assert(sample(900,0)==hot);
    assert(sample(900,1)==high);
    assert(sample(10,0)==low);
    std::puts("Vela power policy OK");
}
