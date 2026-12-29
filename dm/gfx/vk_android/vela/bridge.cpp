// Android HTP import and MLFI model adapter adapted from nx2android 84ec455f.
#define VK_NO_PROTOTYPES
#include "vela.h"
#include <android/log.h>
#include <android/thermal.h>
#include <dlfcn.h>
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <vector>
#include <cstring>
#include "htp_dispatch.hpp"
#include "htp_config.hpp"
#include "htp_context.hpp"
#include "power_policy.hpp"
#include "System/QnnSystemInterface.h"
#include "HTP/QnnHtpDevice.h"
#include "HTP/QnnHtpMem.h"

static PFN_vkGetMemoryFdPropertiesKHR vkGetMemoryFdPropertiesKHR; // DMA-BUF is only needed for HTP.
#define VKI(f) static PFN_##f f;
#define VKD(f) static PFN_##f f;
#include "vk_functions.inc"
#undef VKI
#undef VKD
#include "vendor/native/quality-context.hpp"

namespace {
using fsr4core::check;
using fsr4core::Image;
using fsr4core::Buffer;
using Clock=std::chrono::steady_clock;
struct GraphShape { const char *suffix; uint32_t width,height,input_pitch; };
constexpr GraphShape shapes[]={{".bin",960,540,960},{"_360.bin",640,360,960},
                               {"_452.bin",800,452,960},{"_720_1440p.bin",1280,720,1280}};
static void log(const char *s) { __android_log_print(ANDROID_LOG_INFO,"BananaNPU","%s",s); }
#include "htp_power.inc"

template <typename T> T sym(void *library, const char *name) {
    if (!library) throw std::runtime_error(dlerror());
    void *p=dlsym(library,name);
    if (!p) throw std::runtime_error(name);
    return reinterpret_cast<T>(p);
}
#define QCHECK(expr) do {auto rc=(expr); if(rc!=QNN_SUCCESS) throw std::runtime_error(std::string(#expr)+": "+std::to_string(rc));} while(0)

void init_vk(VkInstance instance,VkDevice device,PFN_vkGetInstanceProcAddr gipa,
             PFN_vkGetDeviceProcAddr gdpa) {
    vkGetMemoryFdPropertiesKHR=reinterpret_cast<PFN_vkGetMemoryFdPropertiesKHR>(gdpa(device,"vkGetMemoryFdPropertiesKHR"));
#define VKI(f) f=reinterpret_cast<PFN_##f>(gipa(instance,#f)); if (!f) throw std::runtime_error(#f);
#define VKD(f) f=reinterpret_cast<PFN_##f>(gdpa(device,#f)); if (!f) throw std::runtime_error(#f);
#include "vk_functions.inc"
#undef VKI
#undef VKD
}

struct Runtime {
    VkDevice dev{};
    VkPhysicalDevice pd{};
    uint32_t family{};
    QNN_INTERFACE_VER_TYPE q{};
    QNN_SYSTEM_INTERFACE_VER_TYPE system{};
    Qnn_BackendHandle_t backend_handle{};
    Qnn_DeviceHandle_t device_handle{};

    struct Shared { VkBuffer buffer{}; VkDeviceMemory memory{}; VkDeviceAddress address{}; void *ptr{}; };
    void *(*alloc)(int,uint32_t,int){};
    void (*free_rpc)(void*){};
    int (*fd_of)(void*){};
    HtpDispatch htp;
    HtpGroup group;
    const bool share_contexts=fv::env_i(VELA_MULTI_CONTEXTS_ENV,1)!=0;
    HtpPower *power{};
    struct Job {
        QnnSystemContext_Handle_t metadata{};
        Qnn_ContextHandle_t context{};
        Qnn_GraphHandle_t graph{};
        std::vector<uint8_t> binary;
        Qnn_Tensor_t tensors[2]{};
        Shared io[2];
        VkFence fence{};
        double fence_ms{}, htp_ms{};
    };
    std::unique_ptr<Job> models[2][std::size(shapes)];  // performance / ultra, then graph size
    Job *active{};
    uint32_t out_w{}, out_h{};
    bool direct{}, single_window{}, ready{}, sdr_history{};
    GraphShape shape{};
    Buffer assembled{};
    VkDeviceAddress assembled_address{};
    VkPipelineLayout tile_layout{};
    VkPipeline tile_pipeline{};
    uint32_t last_width{}, last_height{};
    uint64_t last_frame{};
    std::unique_ptr<fsr4core::QualityContext> core;
    PFN_vkGetDeviceProcAddr get_device_proc_addr{};
    Image output{};
    std::filesystem::path capture_root;
    VelaFlush flush{};
    double htp_ms{};
    VelaSrTiming *detail{};
    Clock::time_point input_start{};

    void import(Shared &s,int fd,VkDeviceSize bytes) {
        VkExternalMemoryBufferCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
        ext.handleTypes=VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,&ext};
        bi.size=bytes;
        bi.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        check(vkCreateBuffer(dev,&bi,nullptr,&s.buffer),"create DMA-BUF Vulkan buffer");
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(dev,s.buffer,&req);
        VkMemoryFdPropertiesKHR props{VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
        check(vkGetMemoryFdPropertiesKHR(dev,VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,fd,&props),"DMA-BUF properties");
        VkImportMemoryFdInfoKHR import{VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR};
        import.handleType=VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        import.fd=dup(fd);
        if(import.fd<0) throw std::runtime_error("dup DMA-BUF");
        VkMemoryAllocateFlagsInfo flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,&import};
        flags.flags=VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,&flags};
        ai.allocationSize=req.size;
        ai.memoryTypeIndex=fsr4core::memory_type(pd,props.memoryTypeBits&req.memoryTypeBits,0);
        VkResult result=vkAllocateMemory(dev,&ai,nullptr,&s.memory);
        if(result!=VK_SUCCESS) close(import.fd);
        check(result,"import DMA-BUF");
        check(vkBindBufferMemory(dev,s.buffer,s.memory,0),"bind DMA-BUF");
        VkBufferDeviceAddressInfo address{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
        address.buffer=s.buffer;
        s.address=vkGetBufferDeviceAddress(dev,&address);
        if(!s.address) throw std::runtime_error("DMA-BUF has no device address");
    }

    // Fast Hardware can run before either NPU client. Publish the backend
    // once, even when the replay and present threads first request it together.
    std::once_flag htp_once;
    bool htp_ready{};
    void require_htp() {
        std::call_once(htp_once,[&] {
            try {
                open_htp();
                htp_ready=true;
            } catch(const std::exception &error) { log(error.what()); }
        });
        if(!htp_ready) throw std::runtime_error("Vela HTP backend unavailable");
    }

    void open_htp() {
        if(!vkGetMemoryFdPropertiesKHR) throw std::runtime_error("HTP requires Vulkan DMA-BUF import");
        Dl_info di{};
        if(!dladdr(reinterpret_cast<const void *>(&log),&di) || !di.dli_fname)
            throw std::runtime_error("QNN native library directory unavailable");
        const auto libs=std::filesystem::canonical(std::filesystem::path(di.dli_fname)).parent_path().string();
        setenv("ADSP_LIBRARY_PATH",libs.c_str(),1);
        auto *rpc=dlopen("libcdsprpc.so",RTLD_NOW|RTLD_GLOBAL);
        auto init=sym<void(*)()>(rpc,"rpcmem_init");
        alloc=sym<void*(*)(int,uint32_t,int)>(rpc,"rpcmem_alloc");
        free_rpc=sym<void(*)(void*)>(rpc,"rpcmem_free");
        fd_of=sym<int(*)(void*)>(rpc,"rpcmem_to_fd");
        init();

        const QnnInterface_t **providers{};
        const QnnSystemInterface_t **systems{};
        uint32_t count{};
        auto *backend=dlopen("libQnnHtp.so",RTLD_NOW|RTLD_LOCAL);
        auto *libsys=dlopen("libQnnSystem.so",RTLD_NOW|RTLD_LOCAL);
        QCHECK(sym<decltype(&QnnInterface_getProviders)>(backend,"QnnInterface_getProviders")(&providers,&count));
        if(!count) throw std::runtime_error("no QNN HTP provider");
        q=providers[0]->QNN_INTERFACE_VER_NAME;
        QCHECK(sym<decltype(&QnnSystemInterface_getProviders)>(libsys,"QnnSystemInterface_getProviders")(&systems,&count));
        if(!count) throw std::runtime_error("no QNN system provider");
        system=systems[0]->QNN_SYSTEM_INTERFACE_VER_NAME;

        QCHECK(q.backendCreate(nullptr,nullptr,&backend_handle));
        QCHECK(q.deviceCreate(nullptr,nullptr,&device_handle));
        const char *setting=std::getenv(VELA_POWER_ENV);
        if(setting && !std::strcmp(setting,"1")) {
            static HtpPower controller;
            if(controller.open(q)) power=&controller;
            else {
                controller.release();
                log("HTP power control unavailable, keeping OEM policy");
            }
        }
    }

    // Both callers hold the exclusive dispatch gate until the graph and all
    // tensor handles are ready. Sharing applies only to HTP working storage.
    HtpGroup::Mode open_context(const QnnSystemContext_GraphInfoV3_t &g,
                                const std::vector<uint8_t> &binary,Qnn_ContextHandle_t &handle,
                                bool parallel_fg=false) {
        const auto bytes=HtpGroup::spill(g);
        const auto mode=group.open(share_contexts,parallel_fg,bytes,handle,
            [&](const QnnContext_Config_t **options,Qnn_ContextHandle_t &ctx) {
                auto result=q.contextCreateFromBinary(backend_handle,device_handle,options,
                                                       binary.data(),binary.size(),&ctx,nullptr);
                if(result==QNN_SUCCESS) return true;
                const auto *cfg=options ? static_cast<const QnnHtpContext_CustomConfig_t *>(options[0]->customConfig) : nullptr;
                __android_log_print(ANDROID_LOG_WARN,"BananaNPU",
                    "%s HTP context option %d rejected (%llu)",g.graphName,cfg ? int(cfg->option) : 0,
                    static_cast<unsigned long long>(result));
                return false;
            });
        __android_log_print(ANDROID_LOG_INFO,"BananaNPU",
            "%s HTP context=%s group=%s spill=%llu capacity=%llu",g.graphName,
            mode==HtpGroup::Concurrent ? "concurrent" : mode==HtpGroup::Sequential ? "sequential" : "independent",
            mode==HtpGroup::Independent ? "none" : handle==group.root ? "root" : "member",
            static_cast<unsigned long long>(bytes),
            static_cast<unsigned long long>(mode==HtpGroup::Independent ? 0 : group.capacity));
        return mode;
    }

    Qnn_ErrorHandle_t close_context(Qnn_ContextHandle_t handle) {
        group.released(handle);
        return q.contextFree(handle,nullptr);
    }

    Job &open_sr(bool ultra,unsigned kind) {
        auto &slot=models[ultra][kind];
        if(slot) return *slot;
        require_htp();
        const auto &spec=shapes[kind];
        std::string name=ultra ? "nf4up_k1h" : "nf4_k1h";
        auto binary=fsr4core::read_bytes(capture_root/(name+spec.suffix));
        std::lock_guard lock(htp.gate);
        // A failed graph or tensor import must not leave a half-loaded root.
        unsigned registered=0;
        auto discard=[&](Job *j) {
            for(unsigned i=0;i<registered;++i) q.memDeRegister(&j->tensors[i].v2.memHandle,1);
            if(j->context) close_context(j->context);
            if(j->metadata) system.systemContextFree(j->metadata);
            vkDestroyFence(dev,j->fence,nullptr);
            for(auto &s:j->io) {
                vkDestroyBuffer(dev,s.buffer,nullptr);
                vkFreeMemory(dev,s.memory,nullptr);
                if(s.ptr) free_rpc(s.ptr);
            }
            delete j;
        };
        std::unique_ptr<Job,decltype(discard)> candidate(new Job{},discard);
        auto &job=*candidate;
        job.binary=std::move(binary);
        auto &metadata=job.metadata;
        auto &model=job.binary;
        QCHECK(system.systemContextCreate(&metadata));
        const QnnSystemContext_BinaryInfo_t *info{};
        Qnn_ContextBinarySize_t metadata_size{};
        QCHECK(system.systemContextGetBinaryInfo(metadata,model.data(),model.size(),&info,&metadata_size));
        if(!info || info->version!=QNN_SYSTEM_CONTEXT_BINARY_INFO_VERSION_3 || info->contextBinaryInfoV3.numGraphs!=1)
            throw std::runtime_error("unexpected FSR4 context metadata");
        const auto &g=info->contextBinaryInfoV3.graphs[0];
        if(g.version!=QNN_SYSTEM_CONTEXT_GRAPH_INFO_VERSION_3 || g.graphInfoV3.numGraphInputs!=1 ||
           g.graphInfoV3.numGraphOutputs!=1 || !g.graphInfoV3.graphName) throw std::runtime_error("unexpected FSR4 tensor schema");
        open_context(g.graphInfoV3,model,job.context);
        QCHECK(q.graphRetrieve(job.context,g.graphInfoV3.graphName,&job.graph));
        {
            VkFenceCreateInfo f{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            check(vkCreateFence(dev,&f,nullptr,&job.fence),"create FSR slot fence");
            job.tensors[0]=g.graphInfoV3.graphInputs[0];
            job.tensors[1]=g.graphInfoV3.graphOutputs[0];
            for(int i=0;i<2;++i) {
                auto &tensor=job.tensors[i];
                const uint32_t shape[]={1,spec.height,(i==0 ? spec.input_pitch : spec.width)/2,32};
                const size_t tensor_size=size_t(shape[1])*shape[2]*shape[3];
                if(tensor.version!=QNN_TENSOR_VERSION_2 || tensor.v2.dataType!=QNN_DATATYPE_UFIXED_POINT_8 ||
                   tensor.v2.rank!=4 || std::memcmp(tensor.v2.dimensions,shape,sizeof(shape)))
                    throw std::runtime_error("unexpected FSR4 graph tensor dimensions");
                const size_t alloc_size=(tensor_size+65535)&~size_t(65535);
                auto &s=job.io[i];
                s.ptr=alloc(25,1,alloc_size);
                const int fd=s.ptr?fd_of(s.ptr):-1;
                if(fd<0) throw std::runtime_error("rpcmem_alloc");
                import(s,fd,tensor_size);
                QnnMemHtp_Descriptor_t mem{};
                mem.type=QNN_HTP_MEM_SHARED_BUFFER;
                mem.size=alloc_size;
                mem.sharedBufferConfig.fd=fd;
                Qnn_MemDescriptor_t desc=QNN_MEM_DESCRIPTOR_INIT;
                desc.memShape={tensor.v2.rank,tensor.v2.dimensions,nullptr};
                desc.dataType=tensor.v2.dataType;
                desc.memType=QNN_MEM_TYPE_CUSTOM;
                desc.customInfo=&mem;
                Qnn_MemHandle_t handle{};
                QCHECK(q.memRegister(job.context,&desc,1,&handle));
                tensor.v2.memType=QNN_TENSORMEMTYPE_MEMHANDLE;
                tensor.v2.memHandle=handle;
                ++registered;
            }
        }
        // QNN metadata owns the dimension and name strings used by tensors.
        slot.reset(candidate.release());
        return *slot;
    }



    void image_barrier(VkCommandBuffer cb,VkImage image,VkImageAspectFlags aspect,
                       VkImageLayout old_layout,VkImageLayout new_layout) {
        VkImageMemoryBarrier bar{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        bar.srcAccessMask=old_layout==VK_IMAGE_LAYOUT_UNDEFINED?0:VK_ACCESS_MEMORY_WRITE_BIT|VK_ACCESS_MEMORY_READ_BIT;
        bar.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
        bar.oldLayout=old_layout;
        bar.newLayout=new_layout;
        bar.srcQueueFamilyIndex=bar.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        bar.image=image;
        bar.subresourceRange={aspect,0,1,0,1};
        vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0,0,nullptr,0,nullptr,1,&bar);
    }

    void ownership(VkCommandBuffer cb,int i,bool acquire) {
        VkBufferMemoryBarrier bar{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        bar.srcAccessMask=acquire?0:VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
        bar.dstAccessMask=acquire?VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT:0;
        bar.srcQueueFamilyIndex=acquire?VK_QUEUE_FAMILY_FOREIGN_EXT:family;
        bar.dstQueueFamilyIndex=acquire?family:VK_QUEUE_FAMILY_FOREIGN_EXT;
        bar.buffer=active->io[i].buffer;
        bar.size=VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(cb,acquire?VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT:VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             acquire?VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT:VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                             0,0,nullptr,1,&bar,0,nullptr);
    }

    static double elapsed(Clock::time_point start) {
        return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    }

    bool execute_graph(bool fg,Qnn_GraphHandle_t handle,const Qnn_Tensor_t *input,
                       Qnn_Tensor_t *outputs,uint32_t count,HtpDispatch::Sample &timing,bool wait=true) {
        if(power) power->update(htp.gate);
        return htp.run(fg,timing,[&](bool parallel) {
            if(power) power->enter(fg);
            const auto result=q.graphExecute(handle,input,1,outputs,count,nullptr,nullptr);
            if(power) power->leave();
            if(parallel && vela_retry_serial(result)) {
                __android_log_print(ANDROID_LOG_WARN,"BananaNPU",
                    "%s QNN execution rejected (%llu), falling back to serial",fg?"FG":"SR",
                    static_cast<unsigned long long>(result));
                return false;
            }
            QCHECK(result);
            return true;
        },wait);
    }

    void infer(Job &job) {
        auto start=Clock::now();
        check(vkWaitForFences(dev,1,&job.fence,VK_TRUE,5000000000ull),"FSR4 pre-pass fence");
        job.fence_ms=elapsed(start);
        HtpDispatch::Sample timing;
        execute_graph(false,job.graph,&job.tensors[0],&job.tensors[1],1,timing);
        job.htp_ms=timing.graph_ms;
        if(detail) {
            ++detail->graphs;
            detail->fence_ns+=uint64_t(job.fence_ms*1e6);
            detail->queue_ns+=uint64_t(timing.queue_ms*1e6);
            detail->graph_ns+=uint64_t(job.htp_ms*1e6);
            input_start=Clock::now();
        }
    }

    VkCommandBuffer run_graph(VkCommandBuffer cb) {
        check(vkResetFences(dev,1,&active->fence),"reset FSR input fence");
        ownership(cb,0,false);
        if(detail) {
            detail->input_ns+=uint64_t(elapsed(input_start)*1e6);
            input_start=Clock::now();
        }
        auto next=flush(active->fence);
        if(detail) detail->flush_ns+=uint64_t(elapsed(input_start)*1e6);
        if(!next) throw std::runtime_error("could not split game submission for HTP");
        infer(*active);
        htp_ms+=active->htp_ms;
        ownership(next,1,true);
        return next;
    }

    #include "tensor_tiles.inc"

    void prepare_sr(const VelaScene &s,VkCommandBuffer &cb) {
        const bool small=s.target.width==1280 && s.target.height==720;
        const bool ultra=uint64_t(s.color.width)*5<=uint64_t(s.target.width)*2 &&
                         uint64_t(s.color.height)*5<=uint64_t(s.target.height)*2;
        const bool large=!ultra && s.target.width==2560 && s.target.height==1440;
        // Both 1152p axes fit two overlapping 640x360 windows. The ultra network has
        // no native 1440p graph; four overlapping 800x452 windows cover that output.
        const bool original=s.target.width==2048 && s.target.height==1152;
        unsigned kind=large ? 3 : (small || original) ? 1 :
                      (ultra && s.target.width==2560 && s.target.height==1440) ? 2 : 0;
        auto &selected=open_sr(ultra,kind);
        // Unlike the desktop provider we have no HDR flag. Do not infer SDR from
        // the display format: the game's linear input can contain highlights.
        const bool sdr=s.color.format==VK_FORMAT_R8G8B8A8_UNORM || s.color.format==VK_FORMAT_R8G8B8A8_SRGB ||
                       s.color.format==VK_FORMAT_B8G8R8A8_UNORM || s.color.format==VK_FORMAT_B8G8R8A8_SRGB;
        if(ready && out_w==s.target.width && out_h==s.target.height && active==&selected && sdr_history==sdr) return;
        ready=false;
        if(core) {
            // Previous evaluations may still be in the current game command buffer.
            check(vkResetFences(dev,1,&active->fence),"reset FSR resize fence");
            cb=flush(active->fence);
            if(!cb) throw std::runtime_error("could not flush previous FSR extent");
            check(vkWaitForFences(dev,1,&active->fence,VK_TRUE,5000000000ull),"retire previous FSR extent");
            core.reset();
            fsr4core::destroy_image(dev,output);
            if(assembled.buffer) fsr4core::destroy_buffer(dev,assembled);
            assembled={}; assembled_address=0;
        }
        active=&selected;
        out_w=s.target.width; out_h=s.target.height;
        shape=shapes[kind];
        single_window=out_w==shape.width*2 && out_h==shape.height*2;
        direct=small || (out_w==1920 && out_h==1080);
        const char *capacity=out_w>1920 || out_h>1080 ? "2160" : "1080";
        const auto bundle=capture_root/"general"/capacity/(ultra ? "ultraperf" : "performance");
        sdr_history=sdr;
        fv::g_hdr=!sdr;
        core=std::make_unique<fsr4core::QualityContext>(pd,dev,bundle,
            bundle/"initializers.bin",std::filesystem::path{},true,get_device_proc_addr,
            out_w,out_h,out_w,out_h,VK_API_VERSION_1_3,false,true,
            false,false,[](const std::string &message){ log(message.c_str()); },family);
        if(!core->android_htp_compatible(direct)) throw std::runtime_error("incompatible FSR4 shader bundle");
        output=fsr4core::create_image(pd,dev,out_w,out_h,VK_FORMAT_R16G16B16A16_SFLOAT,
              VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        if(!direct) {
            init_tiles();
        }
        if(!single_window) {
            assembled=fsr4core::create_buffer(pd,dev,VkDeviceSize(out_w/2)*(out_h/2)*16,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,true);
            VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,nullptr,assembled.buffer};
            assembled_address=vkGetBufferDeviceAddress(dev,&info);
            if(!assembled_address) throw std::runtime_error("missing FSR4 feature buffer address");
        }
        last_width=last_height=0;
        ready=true;
        log(("FSR4 target "+std::to_string(out_w)+"x"+std::to_string(out_h)+
            (ultra ? " ultra performance" : " performance network")+(direct ? ", direct HTP" : large ? ", native 1440p HTP" : ", tiled HTP")).c_str());
    }

    VkImageView record(const VelaScene &s, VkCommandBuffer &cb);
};
std::atomic<Runtime *> runtime;
VkCommandBuffer execute_htp(VkCommandBuffer cb,VkDeviceAddress scratch) { return runtime.load()->execute(cb,scratch); }
Image image(VelaImage i) { return {i.image,VK_NULL_HANDLE,i.view,i.format,i.width,i.height,0}; }

VkImageView Runtime::record(const VelaScene &s, VkCommandBuffer &cb) {
    if(detail) input_start=Clock::now();
    prepare_sr(s,cb);
    htp_ms=0;
    const auto general=VK_IMAGE_LAYOUT_GENERAL, read=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const uint32_t w=s.color.width,h=s.color.height;
    fsr4core::OptimizedConstants c{};
    c.width=out_w; c.height=out_h; c.width_lr=w; c.height_lr=h;
    c.inv_size[0]=1.f/out_w; c.inv_size[1]=1.f/out_h;
    c.scale[0]=float(out_w)/w; c.scale[1]=float(out_h)/h;
    c.inv_scale[0]=1.f/c.scale[0]; c.inv_scale[1]=1.f/c.scale[1];
    // Vela normalizes reprojected pixel positions by the history texture's extent.
    c.tex_size[0]=out_w; c.tex_size[1]=out_h;
    c.max_render_size[0]=w; c.max_render_size[1]=h;
    std::copy_n(s.jitter,2,c.jitter);
    c.mv_scale[0]=s.mv[0]/w; c.mv_scale[1]=s.mv[1]/h;
    c.reset=s.reset || last_frame+1!=s.frame || last_width!=w || last_height!=h;
    c.pre_exposure=s.exposure>0 ? s.exposure : 1.f;
    image_barrier(cb,output.image,VK_IMAGE_ASPECT_COLOR_BIT,last_width?general:VK_IMAGE_LAYOUT_UNDEFINED,general);
    for(auto i:{s.color,s.depth,s.motion}) image_barrier(cb,i.image,i.aspect,general,read);
    if(direct) ownership(cb,0,true);
    fsr4::AndroidHtpPass job{direct ? active->io[0].address : 0,
                             (single_window) ? active->io[1].address : assembled_address,execute_htp};
    fsr4::android_htp=&job;
    try { core->record(cb,image(s.color),image(s.depth),image(s.motion),{},output,c); }
    catch(...) {
        fsr4::android_htp=nullptr;
        for(auto i:{s.color,s.depth,s.motion}) image_barrier(cb,i.image,i.aspect,read,general);
        throw;
    }
    fsr4::android_htp=nullptr;
    if(single_window) ownership(cb,1,false);
    for(auto i:{s.color,s.depth,s.motion}) image_barrier(cb,i.image,i.aspect,read,general);
    image_barrier(cb,output.image,VK_IMAGE_ASPECT_COLOR_BIT,general,general);
    last_frame=s.frame; last_width=w; last_height=h;
    return output.view;
}
} // namespace

extern "C" __attribute__((visibility("default")))
int vela_init(VkInstance instance,VkPhysicalDevice pd,VkDevice dev,uint32_t family,
              PFN_vkGetInstanceProcAddr gipa,PFN_vkGetDeviceProcAddr gdpa,const char *root) {
    static const bool initialized=[&] {
        try {
            init_vk(instance,dev,gipa,gdpa);
            auto state=std::make_unique<Runtime>();
            state->dev=dev; state->pd=pd; state->family=family; state->capture_root=root;
            state->get_device_proc_addr=gdpa;
            setenv("VELA_PIPE_CACHE_DIR",(state->capture_root/"pipeline-cache").c_str(),0);
            runtime.store(state.release());
            return true;
        } catch(const std::exception &e) { log(e.what()); return false; }
    }();
    return initialized;
}
extern "C" __attribute__((visibility("default")))
int vela_upscale_timed(const VelaScene *s,VkCommandBuffer *cb,VelaFlush flush,VkImageView *view,double *ms,VelaSrTiming *detail) {
    auto *state=runtime.load();
    if(!state) return 0;
    state->detail=detail;
    try {
        state->flush=flush;
        *view=state->record(*s,*cb);
        state->detail=nullptr;
        *ms=state->htp_ms;
        return 1;
    } catch(const std::exception &error) { state->detail=nullptr; log(error.what()); return 0; }
}
extern "C" __attribute__((visibility("default")))
int vela_upscale(const VelaScene *s,VkCommandBuffer *cb,VelaFlush flush,VkImageView *view,double *ms) {
    return vela_upscale_timed(s,cb,flush,view,ms,nullptr);
}
#include "framegen.inc"
