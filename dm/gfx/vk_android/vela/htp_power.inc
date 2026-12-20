// Optional process-wide QNN votes. Keep the OEM policy if thermal status or
// performance infrastructure is unavailable. Never change OS thermal limits.
struct HtpPower {
    using Config=QnnHtpPerfInfrastructure_PowerConfig_t;
    using Vote=VelaPowerPolicy::Vote;
    QnnHtpDevice_PerfInfrastructure_t *perf{};
    AThermalManager *thermal{};
    uint32_t id{};
    VelaPowerPolicy policy;
    std::mutex samples;
    uint64_t window_start{};
    std::atomic<uint64_t> next{};
    Vote applied{};
    bool dcvs=true,hmx=true;

    static uint64_t now() {
        return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
    }
    bool open(const QNN_INTERFACE_VER_TYPE &q) {
        QnnDevice_Infrastructure_t infra{};
        if(!q.deviceGetInfrastructure || q.deviceGetInfrastructure(&infra)!=QNN_SUCCESS || !infra ||
           infra->infraType!=QNN_HTP_DEVICE_INFRASTRUCTURE_TYPE_PERF) return false;
        auto &p=infra->perfInfra;
        if(!p.createPowerConfigId || !p.destroyPowerConfigId || !p.setPowerConfig) return false;
        thermal=AThermal_acquireManager();
        if(!thermal || AThermal_getCurrentThermalStatus(thermal)<0 ||
           p.createPowerConfigId(0,0,&id)!=QNN_SUCCESS) return false;
        perf=&p;
        return true;
    }
    void release() {
        if(perf) perf->destroyPowerConfigId(id);
        perf=nullptr;
        if(thermal) AThermal_releaseManager(thermal);
        thermal=nullptr;
        next=UINT64_MAX;
    }
    ~HtpPower() { release(); }

    bool send(const Config &option) {
        const Config *options[]={&option,nullptr};
        const auto result=perf->setPowerConfig(id,options);
        if(result==QNN_SUCCESS) return true;
        __android_log_print(ANDROID_LOG_WARN,"BananaNPU","Power option %d rejected (%llu)",
                            int(option.option),static_cast<unsigned long long>(result));
        return false;
    }
    void update(std::shared_timed_mutex &gate) {
        if(now()<next.load()) return;
        std::unique_lock drain(gate,std::try_to_lock);
        if(!drain || now()<next.load()) return;
        if(!window_start) {
            // Exclude model loading and pipeline creation from the first window.
            window_start=now();
            next=window_start+1000000;
            return;
        }
        const int status=AThermal_getCurrentThermalStatus(thermal);
        if(status<0) {
            log("Thermal status unavailable, releasing HTP power votes");
            return release();
        }
        const auto end=now();
        const auto vote=policy.finish(end-window_start,status);
        window_start=end;
        next=end+1000000;
        if(vote==applied) return;
        // Probe independently. If a later update fails, release the old vote
        // rather than leaving an obsolete high performance request in force.
        const bool first=!applied.hmx_us;
        if(dcvs && (first || vote.core!=applied.core)) {
            Config config{};
            config.option=QNN_HTP_PERF_INFRASTRUCTURE_POWER_CONFIGOPTION_DCVS_V3;
            auto &v=config.dcvsV3Config;
            v.contextId=id;
            v.setDcvsEnable=v.dcvsEnable=v.setSleepDisable=v.setCoreParams=1;
            v.sleepDisable=0;
            v.powerMode=QNN_HTP_PERF_INFRASTRUCTURE_POWERMODE_ADJUST_UP_DOWN;
            constexpr auto low=DCVS_VOLTAGE_VCORNER_SVS2;
            v.coreVoltageCornerMin=low;
            v.coreVoltageCornerTarget=v.coreVoltageCornerMax=vote.core==VelaPowerPolicy::Nominal ?
                DCVS_VOLTAGE_VCORNER_NOM : vote.core==VelaPowerPolicy::Balanced ? DCVS_VOLTAGE_VCORNER_SVS : low;
            dcvs=send(config);
            if(!dcvs && !first) return release();
        }
        if(hmx && vote.hmx_us!=applied.hmx_us) {
            Config config{};
            config.option=QNN_HTP_PERF_INFRASTRUCTURE_POWER_CONFIGOPTION_HMX_TIMEOUT_INTERVAL_US;
            config.hmxTimeoutIntervalUsConfig=vote.hmx_us;
            hmx=send(config);
            if(!hmx && !first) return release();
        }
        if(!dcvs && !hmx) return release();
        applied=vote;
        __android_log_print(ANDROID_LOG_INFO,"BananaNPU","HTP power thermal=%d core=%d hmx_us=%u",
                            status,dcvs ? int(vote.core) : -1,hmx ? vote.hmx_us : 0);
    }
    void enter(bool fg) {
        if(!perf) return;
        std::lock_guard lock(samples);
        policy.enter(fg,now());
    }
    void leave() {
        if(!perf) return;
        std::lock_guard lock(samples);
        policy.leave(now());
    }
};
