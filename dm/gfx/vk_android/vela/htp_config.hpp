#pragma once
#include "QnnInterface.h"
#include "HTP/QnnHtpGraph.h"

// All staged contexts were compiled for HVX 4. The backend accepts an override
// only before the first graph execution, including for a restored context.
inline Qnn_ErrorHandle_t vela_set_fg_threads(QnnGraph_SetConfigFn_t configure,
                                              Qnn_GraphHandle_t graph, int threads) {
    if(threads==4) return QNN_SUCCESS;
    if(!configure) return QNN_GRAPH_ERROR_UNSUPPORTED_FEATURE;
    QnnHtpGraph_CustomConfig_t hvx{};
    hvx.option=QNN_HTP_GRAPH_CONFIG_OPTION_NUM_HVX_THREADS;
    hvx.numHvxThreads=threads;
    QnnGraph_Config_t config=QNN_GRAPH_CONFIG_INIT;
    config.option=QNN_GRAPH_CONFIG_OPTION_CUSTOM;
    config.customConfig=&hvx;
    const QnnGraph_Config_t *options[]={&config,nullptr};
    return configure(graph,options);
}

inline bool vela_retry_serial(Qnn_ErrorHandle_t result) {
    const auto error=QNN_GET_ERROR_CODE(result);
    return error==QNN_COMMON_ERROR_RESOURCE_UNAVAILABLE ||
           error==QNN_GRAPH_ERROR_EXECUTION_ASYNC_FIFO_FULL ||
           error==QNN_GRAPH_ERROR_UNSUPPORTED_FEATURE;
}
