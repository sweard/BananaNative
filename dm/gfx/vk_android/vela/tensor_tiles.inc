// The neural grid is half the output size. X0 in the provider's scratch buffer
// has a one-cell border; K2 reads a dense grid. Only inference is tiled.
struct TileParams {
    VkDeviceAddress source, dest;
    uint32_t x,y,width,height,left,top,right,bottom,source_pitch,dest_pitch,unpack,tile_w,tile_h;
};
static_assert(offsetof(TileParams,unpack)==56);

void init_tiles() {
    if(tile_pipeline) return;
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(TileParams)};
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.pushConstantRangeCount=1; layout.pPushConstantRanges=&range;
    check(vkCreatePipelineLayout(dev,&layout,nullptr,&tile_layout),"FSR tile layout");
    auto code=fsr4core::read_spirv(capture_root/"tensor_tile.spv");
    VkShaderModuleCreateInfo shader{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,nullptr,0,
                                    code.size()*sizeof(uint32_t),code.data()};
    VkShaderModule module{};
    check(vkCreateShaderModule(dev,&shader,nullptr,&module),"FSR tile shader");
    VkComputePipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipeline.layout=tile_layout;
    pipeline.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,
                    VK_SHADER_STAGE_COMPUTE_BIT,module,"main",nullptr};
    auto result=vkCreateComputePipelines(dev,VK_NULL_HANDLE,1,&pipeline,nullptr,&tile_pipeline);
    vkDestroyShaderModule(dev,module,nullptr);
    check(result,"FSR tile pipeline");
}

struct Span { uint32_t origin,begin,end; };
static std::vector<Span> spans(uint32_t size,uint32_t tile) {
    if(size<=tile) return {{0,0,size}};
    // K1H has two stride-2 reductions. Align all windows to that phase and
    // discard at least 64 feature cells on either side of an interior seam.
    const uint32_t steps=(size-tile+tile-129)/(tile-128);
    std::vector<Span> result;
    uint32_t begin=0;
    for(uint32_t i=0;i<=steps;++i) {
        const auto origin=[&](uint32_t j) { return ((size-tile+3)/4*j/steps)*4; };
        uint32_t from=origin(i);
        uint32_t end=i==steps ? size : (from+tile+origin(i+1))/2;
        result.push_back({from,begin,end});
        begin=end;
    }
    return result;
}

static void compute_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,
                      VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0,1,&b,0,nullptr,0,nullptr);
}

void dispatch_tile(VkCommandBuffer cb,const TileParams &p) {
    vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,tile_pipeline);
    vkCmdPushConstants(cb,tile_layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(p),&p);
    vkCmdDispatch(cb,(p.tile_w+15)/16,(p.tile_h+15)/16,1);
}

VkCommandBuffer execute(VkCommandBuffer cb,VkDeviceAddress scratch) {
    if(direct) return run_graph(cb);
    const uint32_t width=out_w/2,height=out_h/2;
    const uint32_t scratch_pitch=(out_w>1920 || out_h>1080 ? 1920u : 960u)+2;
    if(single_window) {
        compute_barrier(cb);
        ownership(cb,0,true);
        TileParams full{scratch,active->io[0].address,0,0,width,height,0,0,width,height,
                        scratch_pitch,width,0,width,height};
        dispatch_tile(cb,full);
        return run_graph(cb);
    }
    const auto columns=spans(width,shape.width),rows=spans(height,shape.height);
    compute_barrier(cb);
    for(const auto &y:rows) for(const auto &x:columns) {
        ownership(cb,0,true);
        TileParams p{scratch,active->io[0].address,x.origin,y.origin,width,height,
                     x.begin,y.begin,x.end,y.end,scratch_pitch,shape.input_pitch,0,shape.width,shape.height};
        dispatch_tile(cb,p);
        cb=run_graph(cb);
        p.source=active->io[1].address; p.dest=assembled_address;
        p.source_pitch=shape.width; p.dest_pitch=width; p.unpack=1;
        dispatch_tile(cb,p);
        ownership(cb,1,false);
    }
    compute_barrier(cb);
    return cb;
}
