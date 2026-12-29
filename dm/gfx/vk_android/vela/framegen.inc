// Android HTP v81 interpolation. MLFI FG2 uses the present thread's window history.
#include "fg_activity.hpp"
#include "fg_flow.hpp"
namespace {

constexpr VkFormat fg_format=VK_FORMAT_R8G8B8A8_UNORM;

struct FgResource {
    VkDescriptorType type;
    VkDescriptorImageInfo image{};
    VkDescriptorBufferInfo buffer{};

    static FgResource sample(const Image &image,VkSampler sampler) {
        return {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                {sampler,image.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    }
    static FgResource store(const Image &image) {
        return {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,{VK_NULL_HANDLE,image.view,VK_IMAGE_LAYOUT_GENERAL}};
    }
    static FgResource storage(const Runtime::Shared &buffer) {
        return {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,{}, {buffer.buffer,0,VK_WHOLE_SIZE}};
    }
};

struct FgPass {
    VkDescriptorSetLayout descriptors{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    uint32_t group_height=16;

    // GFFE keeps Vela's bindings 14 and 15 after the eight Android warp
    // descriptors. Slots 8..13 belong to desktop pan and BlindHUD resources.
    static constexpr uint32_t binding(uint32_t i) { return i<8 ? i : i+6; }

    void init(VkDevice device,const std::filesystem::path &path,
              std::initializer_list<VkDescriptorType> types,uint32_t constants=0) {
        VkDescriptorSetLayoutBinding bindings[10]{};
        if(types.size()>std::size(bindings)) throw std::runtime_error("too many FG bindings");
        uint32_t index=0;
        for(auto type:types) {
            bindings[index]={binding(index),type,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
            ++index;
        }
        VkDescriptorSetLayoutCreateInfo dsl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,
            VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR,index,bindings};
        check(vkCreateDescriptorSetLayout(device,&dsl,nullptr,&descriptors),"FG descriptor layout");
        VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT,0,constants};
        VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,
            1,&descriptors,constants ? 1u : 0u,constants ? &range : nullptr};
        check(vkCreatePipelineLayout(device,&info,nullptr,&layout),"FG pipeline layout");
        const auto spv=fsr4core::read_spirv(path);
        if(spv.size()<5 || spv[0]!=0x07230203u) throw std::runtime_error("invalid FG SPIR-V header");
        VkShaderModuleCreateInfo shader{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,nullptr,0,
            spv.size()*sizeof(uint32_t),spv.data()};
        VkShaderModule module{};
        check(vkCreateShaderModule(device,&shader,nullptr,&module),"FG shader module");
        VkComputePipelineCreateInfo p{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        p.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,
                 VK_SHADER_STAGE_COMPUTE_BIT,module,"main",nullptr};
        p.layout=layout;
        auto result=vkCreateComputePipelines(device,VK_NULL_HANDLE,1,&p,nullptr,&pipeline);
        vkDestroyShaderModule(device,module,nullptr);
        check(result,"FG compute pipeline");
    }

    void destroy(VkDevice device) {
        vkDestroyPipeline(device,pipeline,nullptr);
        vkDestroyPipelineLayout(device,layout,nullptr);
        vkDestroyDescriptorSetLayout(device,descriptors,nullptr);
        *this={};
    }

    void bind(VkCommandBuffer cb,std::initializer_list<FgResource> resources,
              const void *constants,uint32_t size) const {
        VkWriteDescriptorSet writes[10]{};
        if(resources.size()>std::size(writes)) throw std::runtime_error("too many FG resources");
        uint32_t index=0;
        for(const auto &r:resources) {
            writes[index]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,VK_NULL_HANDLE,binding(index),0,1,
                           r.type,&r.image,&r.buffer,nullptr};
            ++index;
        }
        vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
        vkCmdPushDescriptorSetKHR(cb,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,index,writes);
        if(size) vkCmdPushConstants(cb,layout,VK_SHADER_STAGE_COMPUTE_BIT,0,size,constants);
    }

    void record(VkCommandBuffer cb,uint32_t width,uint32_t height,
                std::initializer_list<FgResource> resources,
                const void *constants=nullptr,uint32_t size=0) const {
        bind(cb,resources,constants,size);
        vkCmdDispatch(cb,(width+15)/16,(height+group_height-1)/group_height,1);
    }
};

#include "fg_block_match.inc"
#include "fg_passes.inc"

struct Framegen {
    Runtime &sr;
    std::vector<uint8_t> model;
    QnnSystemContext_Handle_t metadata{};
    Qnn_ContextHandle_t context{};
    HtpGroup::Mode sharing{HtpGroup::Independent};
    Qnn_GraphHandle_t graph{};
    Qnn_Tensor_t input{}, outputs[3]{};
    Runtime::Shared packed, flow_words, weights_words, cut_value;
    Image history[3]{}, window_crop{};
    VkSampler sampler{};
    VkCommandPool pool{};
    VkCommandBuffer cb{};
    VkFence fence{};
    FgHistory sequence;
    static constexpr uint32_t input_width=192, input_height=112;
    static constexpr const char *graph_name="mlfi_fg2_192_s160_3lvl_u8";
    bool pending{};
    bool hardware{};
    VkImage last_midpoint{};
    int requested{-1};
    bool configured{};
    Qnn_MemHandle_t registered[4]{};
    unsigned registered_count{};
    VelaFgPasses passes;

    explicit Framegen(Runtime &runtime):sr(runtime) {}

    ~Framegen() {
        // The present thread waits for the final submission before replacing a model.
        vkDestroyCommandPool(sr.dev,pool,nullptr);
        vkDestroyFence(sr.dev,fence,nullptr);
        passes.destroy(sr.dev);
        for(auto &im:history) fsr4core::destroy_image(sr.dev,im);
        fsr4core::destroy_image(sr.dev,window_crop);
        vkDestroySampler(sr.dev,sampler,nullptr);
        std::lock_guard lock(sr.htp.gate);
        if(registered_count) sr.q.memDeRegister(registered,registered_count);
        if(context) sr.close_context(context);
        if(metadata) sr.system.systemContextFree(metadata);
        for(auto tensor : {&packed,&flow_words,&weights_words,&cut_value}) {
            vkDestroyBuffer(sr.dev,tensor->buffer,nullptr);
            vkFreeMemory(sr.dev,tensor->memory,nullptr);
            if(tensor->ptr) sr.free_rpc(tensor->ptr);
        }
    }

    void register_tensor(Qnn_Tensor_t &tensor,Runtime::Shared &shared,
                         const char *name,const std::array<uint32_t,4> &shape,
                         Qnn_DataType_t type=QNN_DATATYPE_FLOAT_16) {
        if(tensor.version!=QNN_TENSOR_VERSION_2 || !tensor.v2.name || std::strcmp(tensor.v2.name,name) ||
           tensor.v2.dataType!=type || tensor.v2.rank!=shape.size() ||
           std::memcmp(tensor.v2.dimensions,shape.data(),sizeof(shape)))
            throw std::runtime_error(std::string("unexpected FSR4 FG tensor ")+name);
        if(type==QNN_DATATYPE_UFIXED_POINT_8) {
            const auto &q=tensor.v2.quantizeParams;
            if(q.quantizationEncoding!=QNN_QUANTIZATION_ENCODING_SCALE_OFFSET ||
               q.scaleOffsetEncoding.offset!=0 || std::abs(q.scaleOffsetEncoding.scale-1.0f/255.0f)>1e-7f)
                throw std::runtime_error(std::string("unexpected FG quantization: ")+name);
        }
        uint32_t bytes=type==QNN_DATATYPE_FLOAT_16 ? 2 : 1;
        for(uint32_t dimension:shape) bytes*=dimension;
        const auto alloc_size=(bytes+65535u)&~65535u;
        shared.ptr=sr.alloc(25,1,alloc_size);
        int fd=shared.ptr ? sr.fd_of(shared.ptr) : -1;
        if(fd<0) throw std::runtime_error("FG rpcmem allocation");
        if(bytes>=4) sr.import(shared,fd,bytes);
        QnnMemHtp_Descriptor_t htp_mem{};
        htp_mem.type=QNN_HTP_MEM_SHARED_BUFFER;
        htp_mem.size=alloc_size;
        htp_mem.sharedBufferConfig.fd=fd;
        Qnn_MemDescriptor_t desc=QNN_MEM_DESCRIPTOR_INIT;
        desc.memShape={tensor.v2.rank,tensor.v2.dimensions,nullptr};
        desc.dataType=tensor.v2.dataType;
        desc.memType=QNN_MEM_TYPE_CUSTOM;
        desc.customInfo=&htp_mem;
        Qnn_MemHandle_t handle{};
        QCHECK(sr.q.memRegister(context,&desc,1,&handle));
        tensor.v2.memType=QNN_TENSORMEMTYPE_MEMHANDLE;
        tensor.v2.memHandle=handle;
        registered[registered_count++]=handle;
    }

    void open_graph(const std::filesystem::path &path,int plan) {
        const int threads=vela_fg_threads(plan);
        model=fsr4core::read_bytes(path);
        std::lock_guard lock(sr.htp.gate);
        QCHECK(sr.system.systemContextCreate(&metadata));
        const QnnSystemContext_BinaryInfo_t *info{};
        Qnn_ContextBinarySize_t metadata_size{};
        QCHECK(sr.system.systemContextGetBinaryInfo(metadata,model.data(),model.size(),&info,&metadata_size));
        if(!info || info->version!=QNN_SYSTEM_CONTEXT_BINARY_INFO_VERSION_3 ||
           info->contextBinaryInfoV3.numGraphs!=1) throw std::runtime_error("unexpected FSR4 FG context");
        const auto &g=info->contextBinaryInfoV3.graphs[0];
        if(g.version!=QNN_SYSTEM_CONTEXT_GRAPH_INFO_VERSION_3 || g.graphInfoV3.numGraphInputs!=1 ||
           g.graphInfoV3.numGraphOutputs!=3 || !g.graphInfoV3.graphName)
            throw std::runtime_error("unexpected FSR4 FG graph");
        if(std::strcmp(g.graphInfoV3.graphName,graph_name)) throw std::runtime_error("unexpected MLFI FG2 graph name");
        auto restore=[&] {
            sharing=sr.open_context(g.graphInfoV3,model,context,vela_concurrent(plan));
            QCHECK(sr.q.graphRetrieve(context,g.graphInfoV3.graphName,&graph));
        };
        restore();
        const auto rc=vela_set_fg_threads(sr.q.graphSetConfig,graph,threads);
        configured=rc==QNN_SUCCESS;
        if(!configured) {
            // Discard any partial configuration. The original binary requests four HVX threads.
            __android_log_print(ANDROID_LOG_WARN,"BananaNPU",
                "FG HVX %d unavailable (%llu), restoring serial HVX 4",threads,static_cast<unsigned long long>(rc));
            QCHECK(sr.close_context(context));
            context=nullptr;
            graph=nullptr;
            restore();
        }
        input=g.graphInfoV3.graphInputs[0];
        std::copy_n(g.graphInfoV3.graphOutputs,g.graphInfoV3.numGraphOutputs,outputs);
        register_tensor(input,packed,"img01",{1,input_height,input_width,6},QNN_DATATYPE_UFIXED_POINT_8);
        register_tensor(outputs[0],weights_words,"weights5",{1,input_height,input_width,5},QNN_DATATYPE_UFIXED_POINT_8);
        register_tensor(outputs[1],flow_words,"flow_px",{1,90,160,4});
        register_tensor(outputs[2],cut_value,"mean_dy",{1,1,1,1});
    }

    void init(int plan,bool use_hardware) {
        hardware=use_hardware;
        const auto directory=sr.capture_root/"fg/mlfi";
        if(!hardware) {
            sr.require_htp();
            open_graph(directory/(std::string(graph_name)+".bin"),plan);
        }
        passes.init(sr,directory,input_width,input_height,hardware);
        VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sampler_info.minFilter=sampler_info.magFilter=VK_FILTER_LINEAR;
        sampler_info.addressModeU=sampler_info.addressModeV=sampler_info.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(vkCreateSampler(sr.dev,&sampler_info,nullptr,&sampler),"FG sampler");
        VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,nullptr,
            VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,sr.family};
        check(vkCreateCommandPool(sr.dev,&pool_info,nullptr,&pool),"FG command pool");
        VkCommandBufferAllocateInfo cmd_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,
            pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
        check(vkAllocateCommandBuffers(sr.dev,&cmd_info,&cb),"FG command buffer");
        VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        check(vkCreateFence(sr.dev,&fence_info,nullptr,&fence),"FG fence");
        if(hardware) log("Vela Fast Hardware: QCOM block matching, 480x270 flow, no FG graph");
        else log((std::string("Vela HTP v81: loaded MLFI FG2 ") + std::to_string(input_width) +
             "x" + std::to_string(input_height) + " flow=" + passes.flow.name() + " " +
             std::to_string(passes.flow.width) + "x" + std::to_string(passes.flow.height) +
             " pan=" + (passes.pan[0].pipeline ? "on" : "off")).c_str());
    }

    void ownership(const Runtime::Shared &tensor,VkAccessFlags access,bool enter) {
        VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        barrier.srcAccessMask=enter ? 0 : access;
        barrier.dstAccessMask=enter ? access : 0;
        barrier.srcQueueFamilyIndex=enter ? VK_QUEUE_FAMILY_FOREIGN_EXT : sr.family;
        barrier.dstQueueFamilyIndex=enter ? sr.family : VK_QUEUE_FAMILY_FOREIGN_EXT;
        barrier.buffer=tensor.buffer;
        barrier.size=VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(cb,enter ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             enter ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                             0,0,nullptr,1,&barrier,0,nullptr);
    }

    void transition(const Image &image,VkImageLayout before,VkImageLayout after) {
        sr.image_barrier(cb,image.image,VK_IMAGE_ASPECT_COLOR_BIT,before,after);
    }

    void wait() {
        if(!pending) return;
        check(vkWaitForFences(sr.dev,1,&fence,VK_TRUE,1000000000ull),"FG GPU fence");
        pending=false;
    }

    void begin() {
        wait();
        check(vkResetCommandBuffer(cb,0),"FG reset command buffer");
        VkCommandBufferBeginInfo begin_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,
            VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        check(vkBeginCommandBuffer(cb,&begin_info),"FG begin");
    }

    void send(VelaFgSubmit submit) {
        check(vkEndCommandBuffer(cb),"FG end");
        check(vkResetFences(sr.dev,1,&fence),"FG reset fence");
        check(submit(cb,fence),"FG queue submit");
        pending=true;
    }

    void copy_window(const VelaFgInput &frame,VkFormat copy_format,const Image &current) {
        const VkImageSubresourceLayers color{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        VkImage src=frame.source;
        VkImageLayout layout=VK_IMAGE_LAYOUT_GENERAL;
        VkImageBlit blit{color,{frame.crop[0],frame.crop[1]},color,
                         {{0,0,0},{int32_t(current.width),int32_t(current.height),1}}};
        if(copy_format!=VK_FORMAT_UNDEFINED) {
            const uint32_t w=uint32_t(frame.crop[1].x-frame.crop[0].x);
            const uint32_t h=uint32_t(frame.crop[1].y-frame.crop[0].y);
            VkImageCopy copy{color,frame.crop[0],color,{0,0,0},{w,h,1}};
            // A blit decodes the backing format. Copy first so the bytes have the window's interpretation.
            if(copy_format==fg_format && w==current.width && h==current.height) {
                vkCmdCopyImage(cb,src,layout,current.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
                return;
            }
            if(window_crop.width!=w || window_crop.height!=h || window_crop.format!=copy_format) {
                fsr4core::destroy_image(sr.dev,window_crop);
                window_crop=fsr4core::create_image(sr.pd,sr.dev,w,h,copy_format,
                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT);
            }
            transition(window_crop,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            vkCmdCopyImage(cb,src,layout,window_crop.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
            layout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            transition(window_crop,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,layout);
            src=window_crop.image;
            blit.srcOffsets[0]={0,0,0};
            blit.srcOffsets[1]={int32_t(w),int32_t(h),1};
        }
        vkCmdBlitImage(cb,src,layout,current.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&blit,VK_FILTER_NEAREST);
    }

    void record(const VelaFgInput &frame,VkFormat copy_format,VelaFgSubmit submit,VelaFgOutput &out,
                HtpDispatch::Frame &status,HtpDispatch::Sample &timing,bool extrapolate) {
        const auto start=Clock::now();
        const uint32_t fg_width=frame.target.width, fg_height=frame.target.height;
        constexpr auto usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
        if(!history[1].image || history[0].width!=fg_width || history[0].height!=fg_height) {
            wait();
            for(auto &im:history) fsr4core::destroy_image(sr.dev,im);
            passes.resize(sr,fg_width,fg_height);
            for(unsigned i=0;i<2;++i)
                history[i]=fsr4core::create_image(sr.pd,sr.dev,fg_width,fg_height,fg_format,usage);
            sequence={};
            last_midpoint=VK_NULL_HANDLE;
        }
        begin();  // Retire the previous synthesis before releasing its third image.
        if(extrapolate && passes.gffe.pipeline && !history[2].image) {
            try {
                history[2]=fsr4core::create_image(sr.pd,sr.dev,fg_width,fg_height,fg_format,usage);
                log("Vela FG2 Instant: GFFE three-frame history enabled");
            } catch(const std::exception &error) {
                log((std::string("GFFE history unavailable, using two-frame prediction: ")+error.what()).c_str());
                passes.gffe.destroy(sr.dev);
            }
        } else if(!extrapolate && history[2].image) {
            fsr4core::destroy_image(sr.dev,history[2]);
        }
        Image midpoint{frame.midpoint,VK_NULL_HANDLE,frame.midpoint_view,fg_format,fg_width,fg_height};
        const auto colors=sequence.advance(frame.ticket,frame.interpolate,history[2].image!=VK_NULL_HANDLE,passes.has_prior);
        const bool pair=colors.pair;
        status.pair=pair;
        const auto &current=history[colors.current];
        const auto &previous=history[colors.previous];
        const auto c=VK_IMAGE_ASPECT_COLOR_BIT;
        constexpr auto general=VK_IMAGE_LAYOUT_GENERAL;
        constexpr auto read=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        sr.image_barrier(cb,frame.source,c,general,general);
        transition(current,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        copy_window(frame,copy_format,current);
        transition(current,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,read);
        if(hardware) passes.fast.pyramid(sr,cb,current,sampler,frame.ticket%2,pair);
        else passes.pack_luma(sr,cb,current,sampler,frame.ticket%2);
        if(pair && !hardware) {
            ownership(packed,VK_ACCESS_SHADER_WRITE_BIT,true);
            passes.pack_pair(cb,previous,current,sampler,packed);
            ownership(packed,VK_ACCESS_SHADER_WRITE_BIT,false);
        }
        send(submit);
        wait();   // The host may release the source image as soon as record returns.
        out.pack_ms=Runtime::elapsed(start);
        if(!pair) { passes.motion.reset(); passes.has_prior=false; return; }
        // Keep the new history image and luma for immediate wake-up, but never
        // reuse flow or HUD state from before the pause.
        const auto activity=hardware ? passes.fast.state() : FgBlockStats::Moving;
        if(hardware ? activity==FgBlockStats::Still : passes.is_static()) {
            status.idle=true;
            passes.has_prior=false;
            return;
        }
        // Keep mean_dy bound as a required QNN output without a CPU readback.
        const bool cut=hardware ? activity==FgBlockStats::Cut : passes.scene_cut();
        if(!cut && !hardware) {
            status.ran=sr.execute_graph(true,graph,&input,outputs,3,timing,true);
            out.htp_queue_ms=timing.queue_ms;
            out.htp_ms=timing.graph_ms;
            if(!status.ran) { passes.has_prior=false; out.busy=1; return; }
        }
        status.cut=cut;
        // The original is already queued. Never project across a cut or
        // enqueue another copy of the original in a predicted slot.
        if(extrapolate && cut) { passes.has_prior=false; return; }

        begin();
        transition(midpoint,last_midpoint==midpoint.image ? general : VK_IMAGE_LAYOUT_UNDEFINED,general);
        if(!cut && hardware) {
            passes.fast.estimate(sr,cb,frame.ticket%2,sampler,passes.flows[passes.slot],passes.mask);
        } else if(!cut) {
            ownership(flow_words,VK_ACCESS_SHADER_READ_BIT,true);
            ownership(weights_words,VK_ACCESS_SHADER_READ_BIT,true);
            passes.decode(sr,cb,frame.ticket%2,current,sampler,flow_words,weights_words);
            ownership(flow_words,VK_ACCESS_SHADER_READ_BIT,false);
            ownership(weights_words,VK_ACCESS_SHADER_READ_BIT,false);
        }
        passes.synthesize(sr,cb,previous,current,sampler,midpoint,cut,extrapolate,
                          colors.compensate ? &history[colors.older] : nullptr);
        transition(midpoint,general,general);
        send(submit);
        last_midpoint=midpoint.image;
        out.image=midpoint.image;
        out.view=midpoint.view;
    }
};

} // namespace

static int interpolate(bool extrapolate,int selected,const VelaFgInput *input,VkFormat copy_format,VelaFgSubmit submit,
                               VelaFgOutput *output,VelaDispatchStats *stats,VelaSchedule *schedule) {
    static Framegen *fg{};  // Lifetime of the game; replaced only on its present thread.
    Runtime *active=runtime.load();
    const bool hardware=selected==VELA_FG_FAST_HARDWARE;
    if(!active || (!hardware && selected!=VELA_FG_MLFI_FG2)) return 0;
    const int plan=hardware ? VELA_SERIAL_4 : vela_dispatch(input->dispatch);
    HtpDispatch::Frame status;
    HtpDispatch::Sample timing;
    if(schedule) {
        timing.schedule=schedule;
        timing.entry=HtpDispatch::Clock::now();
    }
    bool ok=false;
    try {
        // QNN cannot change HVX threads after first execution. Drain GPU users
        // of the old graph's buffers before freeing and restoring its context.
        if(fg && (fg->hardware!=hardware || vela_fg_threads(fg->requested)!=vela_fg_threads(plan) ||
                  (!hardware && active->share_contexts && HtpGroup::rebind(fg->sharing,vela_concurrent(fg->requested),
                                                              vela_concurrent(plan))))) {
            fg->wait();
            delete fg;
            fg=nullptr;
        }
        if(!fg) {
            auto candidate=std::make_unique<Framegen>(*active);
            candidate->init(plan,hardware);
            fg=candidate.release();
        }
        if(fg->requested!=plan || input->ticket==1) {
            fg->requested=plan;
            active->htp.select(plan,fg->configured);
            fg->sequence={};
        }
        if(extrapolate && !fg->passes.init_predict(*active,active->capture_root/"fg/mlfi"))
            return VELA_FG_NO_PREDICTION;
        fg->record(*input,copy_format,submit,*output,status,timing,extrapolate);
        ok=true;
    } catch(const std::exception &error) {
        if(fg) {
            fg->sequence={};
            fg->passes.has_prior=false;
            fg->passes.motion.reset();
        }
        log(error.what());
    }
    *stats=active->htp.finish(status,ok,output->busy,output->pack_ms,timing);
    output->htp_overlaps=stats->overlaps;
    return ok && status.idle ? VELA_FG_IDLE : int(ok);
}

extern "C" __attribute__((visibility("default")))
int vela_extrapolate(int selected,const VelaFgInput *input,VkFormat format,VelaFgSubmit submit,
                     VelaFgOutput *out,VelaDispatchStats *stats,VelaSchedule *schedule) {
    return interpolate(true,selected,input,format,submit,out,stats,schedule);
}

extern "C" __attribute__((visibility("default")))
int vela_interpolate_scheduled(int selected,const VelaFgInput *input,VkFormat format,VelaFgSubmit submit,
                               VelaFgOutput *out,VelaDispatchStats *stats,VelaSchedule *schedule) {
    return interpolate(false,selected,input,format,submit,out,stats,schedule);
}

extern "C" __attribute__((visibility("default")))
int vela_interpolate_dispatch(int selected,const VelaFgInput *input,VkFormat copy_format,VelaFgSubmit submit,
                              VelaFgOutput *output,VelaDispatchStats *stats) {
    return vela_interpolate_scheduled(selected,input,copy_format,submit,output,stats,nullptr);
}
