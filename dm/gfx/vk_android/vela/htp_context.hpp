#pragma once
#include "QnnInterface.h"
#include "System/QnnSystemContext.h"
#include "HTP/QnnHtpContext.h"
#include "HTP/QnnHtpSystemContext.h"
#include <algorithm>
#include <cstring>
#include <stdexcept>

// Protected by HtpDispatch::gate, exclusively. SR graphs never overlap each
// other. A parallel FG graph must not use a sequential spill-fill allocation.
struct HtpGroup {
    enum Mode { Independent, Sequential, Concurrent };
    Mode mode{Independent};
    Qnn_ContextHandle_t root{};
    uint64_t capacity{};
    static constexpr uint64_t default_bytes=32ull*1024*1024;  // Vela Package 49

    static uint64_t spill(const QnnSystemContext_GraphInfoV3_t &g) {
        QnnHtpSystemContext_GraphBlobInfo_t blob{};
        if(!g.graphBlobInfo || g.graphBlobInfoSize<sizeof(blob)) return 0;
        std::memcpy(&blob,g.graphBlobInfo,sizeof(blob));
        return blob.version==QNN_SYSTEM_CONTEXT_HTP_GRAPH_INFO_BLOB_VERSION_V1
            ? blob.contextBinaryGraphBlobInfoV1.spillFillBufferSize : 0;
    }

    // The first registration fixes the capacity. Never submit a stale root
    // after FG teardown or HVX reconfiguration, or mix registration types.
    void released(Qnn_ContextHandle_t handle) {
        if(handle==root) *this={};
    }

    // A serial-only group cannot follow FG into a parallel plan. On the
    // reverse transition an independent FG can join the serial SR group.
    static bool rebind(Mode fg,bool was_parallel,bool parallel) {
        return was_parallel!=parallel && (parallel ? fg==Sequential : fg==Independent);
    }

    template<class Create>
    Mode open(bool enabled,bool parallel_fg,uint64_t bytes,Qnn_ContextHandle_t &out,Create create) {
        if(enabled && (!root || bytes<=capacity)) {
            for(Mode kind:{Concurrent,Sequential}) {
                if((root && mode!=kind) || (parallel_fg && kind==Sequential)) continue;
                QnnHtpContext_GroupRegistration_t group{root,root ? capacity : std::max(bytes,default_bytes)};
                QnnHtpContext_CustomConfig_t htp{};
                if(kind==Concurrent) {
                    htp.option=QNN_HTP_CONTEXT_CONFIG_OPTION_REGISTER_CONCURRENT_RESOURCE_SHARING;
                    htp.concurrentGroupRegistration=group;
                } else {
                    htp.option=QNN_HTP_CONTEXT_CONFIG_OPTION_REGISTER_MULTI_CONTEXTS;
                    htp.groupRegistration=group;
                }
                QnnContext_Config_t config=QNN_CONTEXT_CONFIG_INIT;
                config.option=QNN_CONTEXT_CONFIG_OPTION_CUSTOM;
                config.customConfig=&htp;
                const QnnContext_Config_t *options[]{&config,nullptr};
                Qnn_ContextHandle_t candidate{};
                if(!create(options,candidate)) continue;
                out=candidate;
                if(!root) *this={kind,out,group.maxSpillFillBuffer};
                return kind;
            }
        }
        Qnn_ContextHandle_t standalone{};
        if(!create(nullptr,standalone)) throw std::runtime_error("standalone HTP context creation failed");
        out=standalone;
        return Independent;
    }
};
