// Android HTP v81 interpolation. Both model families use the present thread's window history.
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

    void init(VkDevice device,const std::filesystem::path &path,
              std::initializer_list<VkDescriptorType> types,uint32_t constants=0) {
        VkDescriptorSetLayoutBinding bindings[8]{};
        uint32_t index=0;
        for(auto type:types) {
            bindings[index]={index,type,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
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

    void record(VkCommandBuffer cb,uint32_t width,uint32_t height,
                std::initializer_list<FgResource> resources,
                const void *constants=nullptr,uint32_t size=0) const {
        VkWriteDescriptorSet writes[8]{};
        uint32_t index=0;
        for(const auto &r:resources) {
            writes[index]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,VK_NULL_HANDLE,index,0,1,
                           r.type,&r.image,&r.buffer,nullptr};
            ++index;
        }
        vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
        vkCmdPushDescriptorSetKHR(cb,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,index,writes);
        if(size) vkCmdPushConstants(cb,layout,VK_SHADER_STAGE_COMPUTE_BIT,0,size,constants);
        vkCmdDispatch(cb,(width+15)/16,(height+group_height-1)/group_height,1);
    }
};

#include "fg_passes.inc"

struct FgModel { const char *graph, *directory, *label; uint32_t width,height; };
static constexpr FgModel fg_models[VELA_FG_COUNT]={
    {}, {"mlfi_fg2_192_s160_3lvl_u8","mlfi","MLFI FG2",192,112},
    {"rife415_lite_288x160_pyr_gs16_b23","rife","RIFE Quality",288,160},
    {"mlfi_fused_320_w8a8","mlfi_fused","MLFI Fused",320,180},
    {"rife415_lite_224x128_pyr_gs16_b23","rife","RIFE Ultra Fast",224,128},
    {"rife415_lite_256x160_pyr_gs16_b23","rife","RIFE Fast",256,160}
};

struct Framegen {
    Runtime &sr;
    std::vector<uint8_t> model;
    QnnSystemContext_Handle_t metadata{};
    Qnn_ContextHandle_t context{};
    Qnn_GraphHandle_t graph{};
    Qnn_Tensor_t input{}, outputs[3]{};
    Runtime::Shared packed, flow_words, weights_words, cut_value;
    Image history[2]{}, flow{}, weights{}, window_crop{};
    FgPass pack, decode_flow, decode_weights, warp;
    VkSampler sampler{};
    VkCommandPool pool{};
    VkCommandBuffer cb{};
    VkFence fence{};
    uint64_t previous_ticket{};
    uint32_t input_width{},input_height{};
    bool pending{};
    VkImage last_midpoint{};
    int selected;
    int requested{-1};
    bool configured{};
    bool rife;
    Qnn_MemHandle_t registered[4]{};
    unsigned registered_count{};
    bool modern{};
    VelaFgPasses passes;

    Framegen(Runtime &runtime, int id):sr(runtime),selected(id),
        rife(id!=VELA_FG_MLFI_FG2 && id!=VELA_FG_MLFI_FUSED) {}

    ~Framegen() {
        // The present thread waits for the final submission before replacing a model.
        vkDestroyCommandPool(sr.dev,pool,nullptr);
        vkDestroyFence(sr.dev,fence,nullptr);
        passes.destroy(sr.dev);
        for(auto pass : {&pack,&decode_flow,&decode_weights,&warp}) pass->destroy(sr.dev);
        for(auto im : {&history[0],&history[1],&flow,&weights,&window_crop}) fsr4core::destroy_image(sr.dev,*im);
        vkDestroySampler(sr.dev,sampler,nullptr);
        std::lock_guard lock(sr.htp.gate);
        if(registered_count) sr.q.memDeRegister(registered,registered_count);
        if(context) sr.q.contextFree(context,nullptr);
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

    void open_graph(const std::filesystem::path &path,int threads) {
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
           g.graphInfoV3.numGraphOutputs!=(rife ? 2u : 3u) || !g.graphInfoV3.graphName)
            throw std::runtime_error("unexpected FSR4 FG graph");
        const std::string_view name=g.graphInfoV3.graphName;
        uint32_t weights_height=0;
        if(modern) {
            const auto &spec=fg_models[selected];
            if(name!=spec.graph) throw std::runtime_error("unexpected Package 40 FG graph name");
            input_width=spec.width;
            input_height=weights_height=spec.height;
        } else if(name=="mlfi_fused_320_w8a8") {
            input_width=320;
            input_height=weights_height=180;
        } else if(name=="mlfi_fused_w8a16") {
            input_width=480;
            input_height=270;
            weights_height=272;
        } else throw std::runtime_error("unsupported FSR4 FG graph name");
        auto restore=[&] {
            QCHECK(sr.q.contextCreateFromBinary(sr.backend_handle,sr.device_handle,nullptr,
                                               model.data(),model.size(),&context,nullptr));
            QCHECK(sr.q.graphRetrieve(context,g.graphInfoV3.graphName,&graph));
        };
        restore();
        const auto rc=vela_set_fg_threads(sr.q.graphSetConfig,graph,threads);
        configured=rc==QNN_SUCCESS;
        if(!configured) {
            // Discard any partial configuration. The original binary requests four HVX threads.
            __android_log_print(ANDROID_LOG_WARN,"BananaNPU",
                "FG HVX %d unavailable (%llu), restoring serial HVX 4",threads,static_cast<unsigned long long>(rc));
            QCHECK(sr.q.contextFree(context,nullptr));
            context=nullptr;
            graph=nullptr;
            restore();
        }
        input=g.graphInfoV3.graphInputs[0];
        std::copy_n(g.graphInfoV3.graphOutputs,g.graphInfoV3.numGraphOutputs,outputs);
        if(rife) {
            register_tensor(input,packed,"img01t",{1,input_height,input_width,7},QNN_DATATYPE_UFIXED_POINT_8);
            register_tensor(outputs[0],weights_words,"mask_u8",{1,input_height,input_width,1},QNN_DATATYPE_UFIXED_POINT_8);
            register_tensor(outputs[1],flow_words,"flow_px",{1,input_height,input_width,4});
            return;
        }
        if(modern && selected==VELA_FG_MLFI_FG2) {
            register_tensor(input,packed,"img01",{1,input_height,input_width,6},QNN_DATATYPE_UFIXED_POINT_8);
            register_tensor(outputs[0],weights_words,"weights5",{1,input_height,input_width,5},QNN_DATATYPE_UFIXED_POINT_8);
            register_tensor(outputs[1],flow_words,"flow_px",{1,90,160,4});
            register_tensor(outputs[2],cut_value,"mean_dy",{1,1,1,1});
            return;
        }
        register_tensor(input,packed,"img01",{1,input_height,input_width,6});
        register_tensor(outputs[0],flow_words,"flow_px",{1,135,240,4});
        register_tensor(outputs[1],cut_value,"mean_dy",{1,1,1,1});
        register_tensor(outputs[2],weights_words,"weights5",{1,weights_height,input_width,5});
    }

    void init(int threads) {
        const auto path=sr.capture_root/"fg";
        const auto &spec=fg_models[selected];
        const auto directory=path/spec.directory;
        modern=selected!=VELA_FG_MLFI_FG2 || std::filesystem::is_directory(directory);
        open_graph(modern ? directory/(std::string(spec.graph)+".bin") : path/"mlfi_fused.bin",threads);
        constexpr auto sample=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        constexpr auto buffer=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        constexpr auto store=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        if(modern) passes.init(sr,directory,rife,selected==VELA_FG_MLFI_FG2,input_width,input_height);
        else {
            pack.init(sr.dev,path/"pack_mlfi_fused.spv",{sample,sample,buffer},2*sizeof(uint32_t));
            decode_flow.init(sr.dev,path/"decode_mlfi_s1.spv",{buffer,store});
            decode_weights.init(sr.dev,path/"decode_mlfi_s3.spv",{buffer,store},2*sizeof(int32_t));
            warp.init(sr.dev,path/"warp_mlfi.spv",{sample,sample,sample,sample,store,sample},5*sizeof(uint32_t));
        }
        VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sampler_info.minFilter=sampler_info.magFilter=VK_FILTER_LINEAR;
        sampler_info.addressModeU=sampler_info.addressModeV=sampler_info.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(vkCreateSampler(sr.dev,&sampler_info,nullptr,&sampler),"FG sampler");
        if(!modern) {
            flow=fsr4core::create_image(sr.pd,sr.dev,240,135,VK_FORMAT_R16G16B16A16_SFLOAT,
                                       VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT);
            weights=fsr4core::create_image(sr.pd,sr.dev,input_width,input_height,VK_FORMAT_R16G16B16A16_SFLOAT,
                                          VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT);
        }
        VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,nullptr,
            VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,sr.family};
        check(vkCreateCommandPool(sr.dev,&pool_info,nullptr,&pool),"FG command pool");
        VkCommandBufferAllocateInfo cmd_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,
            pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
        check(vkAllocateCommandBuffers(sr.dev,&cmd_info,&cb),"FG command buffer");
        VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        check(vkCreateFence(sr.dev,&fence_info,nullptr,&fence),"FG fence");
        log((std::string("Vela HTP v81: loaded ") + (modern ? spec.label : "MLFI") + " " + std::to_string(input_width) +
             "x" + std::to_string(input_height) + " flow=" + passes.flow.name() + " " +
             std::to_string(passes.flow.width) + "x" + std::to_string(passes.flow.height)).c_str());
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
                HtpDispatch::Frame &status,HtpDispatch::Sample &timing) {
        const auto start=Clock::now();
        const uint32_t fg_width=frame.target.width, fg_height=frame.target.height;
        if(history[0].width!=fg_width || history[0].height!=fg_height) {
            wait();
            for(auto &im:history) {
                if(im.image) fsr4core::destroy_image(sr.dev,im);
                im=fsr4core::create_image(sr.pd,sr.dev,fg_width,fg_height,fg_format,
                                          VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT);
            }
            if(modern) passes.resize(sr,fg_width,fg_height);
            previous_ticket=0;
            last_midpoint=VK_NULL_HANDLE;
        }
        Image midpoint{frame.midpoint,VK_NULL_HANDLE,frame.midpoint_view,fg_format,fg_width,fg_height};
        const bool pair=frame.interpolate && previous_ticket && frame.ticket==previous_ticket+1;
        status.pair=pair;
        const auto &current=history[frame.ticket%2];
        const auto &previous=history[(frame.ticket+1)%2];
        const auto c=VK_IMAGE_ASPECT_COLOR_BIT;
        constexpr auto general=VK_IMAGE_LAYOUT_GENERAL;
        constexpr auto read=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        begin();
        sr.image_barrier(cb,frame.source,c,general,general);
        transition(current,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        copy_window(frame,copy_format,current);
        transition(current,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,read);
        if(modern) passes.pack_luma(sr,cb,current,sampler,frame.ticket%2);
        if(pair) {
            const uint32_t extent[]{input_width,input_height};
            ownership(packed,VK_ACCESS_SHADER_WRITE_BIT,true);
            if(modern) passes.pack_pair(sr,cb,previous,current,sampler,packed);
            else pack.record(cb,input_width,input_height,{FgResource::sample(previous,sampler),FgResource::sample(current,sampler),
                        FgResource::storage(packed)},extent,sizeof(extent));
            ownership(packed,VK_ACCESS_SHADER_WRITE_BIT,false);
        }
        send(submit);
        previous_ticket=frame.ticket;
        wait();   // The host may release the source image as soon as record returns.
        out.pack_ms=Runtime::elapsed(start);
        if(!pair) { passes.has_prior=false; return; }
        // Keep the new history image and luma for immediate wake-up, but never
        // reuse flow or HUD state from before the pause.
        if(modern && passes.is_static()) {
            status.idle=true;
            passes.has_prior=false;
            return;
        }
        bool cut=rife && passes.scene_cut();
        if(!cut) {
            status.ran=sr.execute_graph(true,graph,&input,outputs,rife ? 2 : 3,timing,modern || input_width==320);
            out.htp_queue_ms=timing.queue_ms;
            out.htp_ms=timing.graph_ms;
            if(!status.ran) { passes.has_prior=false; out.busy=1; return; }
            if(modern && !rife) {
                // mean_dy is a separate scalar DMA-BUF written by the NPU.
                const int fd=sr.fd_of(cut_value.ptr);
                dma_buf_sync sync{DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
                if(ioctl(fd,DMA_BUF_IOCTL_SYNC,&sync)!=0) throw std::runtime_error("MLFI cut acquire");
                __fp16 dy;
                std::memcpy(&dy,cut_value.ptr,sizeof(dy));
                sync.flags=DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
                if(ioctl(fd,DMA_BUF_IOCTL_SYNC,&sync)!=0) throw std::runtime_error("MLFI cut release");
                cut=std::isfinite(float(dy)) && float(dy)>0.22f;
            }
        }
        status.cut=cut;

        begin();
        transition(midpoint,last_midpoint==midpoint.image ? general : VK_IMAGE_LAYOUT_UNDEFINED,general);
        if(modern) {
            if(!cut) {
                ownership(flow_words,VK_ACCESS_SHADER_READ_BIT,true);
                ownership(weights_words,VK_ACCESS_SHADER_READ_BIT,true);
                passes.decode(sr,cb,frame.ticket%2,current,sampler,flow_words,weights_words);
                ownership(flow_words,VK_ACCESS_SHADER_READ_BIT,false);
                ownership(weights_words,VK_ACCESS_SHADER_READ_BIT,false);
            }
            passes.synthesize(sr,cb,previous,current,sampler,midpoint,cut);
        } else {
            ownership(flow_words,VK_ACCESS_SHADER_READ_BIT,true);
            ownership(weights_words,VK_ACCESS_SHADER_READ_BIT,true);
            transition(flow,VK_IMAGE_LAYOUT_UNDEFINED,general);
            transition(weights,VK_IMAGE_LAYOUT_UNDEFINED,general);
            decode_flow.record(cb,240,135,{FgResource::storage(flow_words),FgResource::store(flow)});
            const uint32_t weight_size[]{input_width,input_height};
            decode_weights.record(cb,input_width/2,input_height,{FgResource::storage(weights_words),FgResource::store(weights)},
                                  weight_size,sizeof(weight_size));
            ownership(flow_words,VK_ACCESS_SHADER_READ_BIT,false);
            ownership(weights_words,VK_ACCESS_SHADER_READ_BIT,false);
            transition(flow,general,read);
            transition(weights,general,read);
            const struct { int32_t width,height,swap_rb,flags; float t; } params{int32_t(fg_width),int32_t(fg_height),0,0,0.5f};
            warp.record(cb,fg_width,fg_height,{FgResource::sample(previous,sampler),FgResource::sample(current,sampler),
                        FgResource::sample(flow,sampler),FgResource::sample(weights,sampler),FgResource::store(midpoint),
                        FgResource::sample(weights,sampler)},&params,sizeof(params));
        }
        transition(midpoint,general,general);
        send(submit);
        last_midpoint=midpoint.image;
        out.image=midpoint.image;
        out.view=midpoint.view;
    }
};

} // namespace

extern "C" __attribute__((visibility("default")))
int vela_interpolate_dispatch(int selected,const VelaFgInput *input,VkFormat copy_format,VelaFgSubmit submit,
                              VelaFgOutput *output,VelaDispatchStats *stats) {
    static Framegen *fg{};  // Lifetime of the game; replaced only on its present thread.
    Runtime *active=runtime.load();
    if(!active || selected<=0 || selected>=VELA_FG_COUNT) return 0;
    const int plan=vela_dispatch(input->dispatch);
    HtpDispatch::Frame status;
    HtpDispatch::Sample timing;
    bool ok=false;
    try {
        // QNN cannot change HVX threads after first execution. Drain GPU users
        // of the old graph's buffers before freeing and restoring its context.
        if(fg && (fg->selected!=selected || vela_fg_threads(fg->requested)!=vela_fg_threads(plan))) {
            fg->wait();
            delete fg;
            fg=nullptr;
        }
        if(!fg) {
            auto candidate=std::make_unique<Framegen>(*active,selected);
            candidate->init(vela_fg_threads(plan));
            fg=candidate.release();
        }
        if(fg->requested!=plan || input->ticket==1) {
            fg->requested=plan;
            active->htp.select(plan,fg->configured);
            fg->previous_ticket=0;
        }
        fg->record(*input,copy_format,submit,*output,status,timing);
        ok=true;
    } catch(const std::exception &error) {
        log(error.what());
    }
    *stats=active->htp.finish(status,ok,output->busy,output->pack_ms,timing);
    output->htp_overlaps=stats->overlaps;
    return ok && status.idle ? VELA_FG_IDLE : int(ok);
}

extern "C" __attribute__((visibility("default")))
int vela_interpolate_model(int selected,const VelaFgInput *input,VkFormat copy_format,VelaFgSubmit submit,VelaFgOutput *output) {
    VelaDispatchStats stats{};
    return vela_interpolate_dispatch(selected,input,copy_format,submit,output,&stats)!=0;
}

extern "C" __attribute__((visibility("default")))
int vela_interpolate_rife(const VelaFgInput *input,VkFormat format,VelaFgSubmit submit,VelaFgOutput *output) {
    return vela_interpolate_model(VELA_FG_RIFE_QUALITY,input,format,submit,output);
}

extern "C" __attribute__((visibility("default")))
int vela_interpolate_format(const VelaFgInput *input,VkFormat format,VelaFgSubmit submit,VelaFgOutput *output) {
    return vela_interpolate_model(VELA_FG_MLFI_FG2,input,format,submit,output);
}

extern "C" __attribute__((visibility("default")))
int vela_interpolate(const VelaFgInput *input,VelaFgSubmit submit,VelaFgOutput *output) {
    return vela_interpolate_format(input,VK_FORMAT_UNDEFINED,submit,output);
}
