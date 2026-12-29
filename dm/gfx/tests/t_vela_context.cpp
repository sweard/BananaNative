// Exercise the actual QAIRT option layouts with a fake context creator.
#include "../vk_android/vela/htp_context.hpp"
#include <cassert>
#include <cstdio>

int main() {
    QnnHtpSystemContext_GraphBlobInfo_t blob{};
    blob.version=QNN_SYSTEM_CONTEXT_HTP_GRAPH_INFO_BLOB_VERSION_V1;
    blob.contextBinaryGraphBlobInfoV1.spillFillBufferSize=HtpGroup::default_bytes+4096;
    QnnSystemContext_GraphInfoV3_t graph{};
    assert(!HtpGroup::spill(graph));
    graph.graphBlobInfo=&blob;
    graph.graphBlobInfoSize=sizeof(blob)-1;
    assert(!HtpGroup::spill(graph));
    ++graph.graphBlobInfoSize;
    auto bytes=HtpGroup::spill(graph);
    assert(bytes==HtpGroup::default_bytes+4096);

    HtpGroup group;
    int handles[12]{};
    unsigned calls=0;
    bool concurrent=true, sequential=true;
    auto create=[&](const QnnContext_Config_t **options,Qnn_ContextHandle_t &out) {
        assert(!out);
        out=&handles[calls++];
        if(!options) return true;
        assert(options[0]->option==QNN_CONTEXT_CONFIG_OPTION_CUSTOM && !options[1]);
        auto &cfg=*static_cast<QnnHtpContext_CustomConfig_t *>(options[0]->customConfig);
        bool parallel=cfg.option==QNN_HTP_CONTEXT_CONFIG_OPTION_REGISTER_CONCURRENT_RESOURCE_SHARING;
        assert(parallel || cfg.option==QNN_HTP_CONTEXT_CONFIG_OPTION_REGISTER_MULTI_CONTEXTS);
        auto registration=parallel ? cfg.concurrentGroupRegistration : cfg.groupRegistration;
        assert(registration.firstGroupHandle==group.root);
        assert(registration.maxSpillFillBuffer==(group.root ? group.capacity : bytes));
        return parallel ? concurrent : sequential;
    };
    Qnn_ContextHandle_t sr{},fg{};
    assert(group.open(true,false,bytes,sr,create)==HtpGroup::Concurrent && group.root==sr);
    assert(group.open(true,true,0,fg,create)==HtpGroup::Concurrent && calls==2);
    group.released(fg);
    assert(group.root==sr);
    fg=nullptr;
    assert(group.open(true,true,bytes+1,fg,create)==HtpGroup::Independent && calls==3);
    group.released(sr);
    assert(!group.root && !group.capacity);

    concurrent=false;
    bytes=HtpGroup::default_bytes;
    sr=fg=nullptr;
    assert(group.open(true,false,0,sr,create)==HtpGroup::Sequential && calls==5);
    assert(group.open(true,true,0,fg,create)==HtpGroup::Independent && calls==6);
    fg=nullptr;
    assert(group.open(true,false,0,fg,create)==HtpGroup::Sequential && calls==7);
    group.released(sr);
    sequential=false;
    fg=nullptr;
    assert(group.open(true,false,0,fg,create)==HtpGroup::Independent && calls==10 && !group.root);
    fg=nullptr;
    assert(group.open(false,false,0,fg,create)==HtpGroup::Independent && calls==11 && !group.root);
    assert(HtpGroup::rebind(HtpGroup::Sequential,false,true));
    assert(HtpGroup::rebind(HtpGroup::Independent,true,false));
    assert(!HtpGroup::rebind(HtpGroup::Concurrent,false,true));
    assert(!HtpGroup::rebind(HtpGroup::Independent,true,true));
    fg=nullptr;
    try {
        group.open(true,true,0,fg,[](auto,Qnn_ContextHandle_t &) { return false; });
        assert(false);
    } catch(const std::runtime_error &) {
        assert(!group.root && !fg);
    }
    std::puts("Vela HTP registration, spill capacity, retirement and fallback PASS");
}
