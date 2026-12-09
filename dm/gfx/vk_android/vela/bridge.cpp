// Android HTP import and MLFI model adapter adapted from nx2android 84ec455f.
#define VK_NO_PROTOTYPES
#include "vela.h"
#include <android/log.h>
#include <dlfcn.h>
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
#include "QnnInterface.h"
#include "System/QnnSystemInterface.h"
#include "HTP/QnnHtpMem.h"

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
constexpr uint32_t out_w=1920, out_h=1080;
constexpr size_t tensor_size=8294400;
static void log(const char *s) { __android_log_print(ANDROID_LOG_INFO,"BananaNPU","%s",s); }

template <typename T> T sym(void *library, const char *name) {
    if (!library) throw std::runtime_error(dlerror());
    void *p=dlsym(library,name);
    if (!p) throw std::runtime_error(name);
    return reinterpret_cast<T>(p);
}
#define QCHECK(expr) do {auto rc=(expr); if(rc!=QNN_SUCCESS) throw std::runtime_error(std::string(#expr)+": "+std::to_string(rc));} while(0)

void init_vk(VkInstance instance,VkDevice device,PFN_vkGetInstanceProcAddr gipa,
             PFN_vkGetDeviceProcAddr gdpa) {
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
    Qnn_ContextHandle_t ctx{};
    Qnn_GraphHandle_t graph{};
    struct Shared { VkBuffer buffer{}; VkDeviceMemory memory{}; VkDeviceAddress address{}; void *ptr{}; };
    void *(*alloc)(int,uint32_t,int){};
    int (*fd_of)(void*){};
    // Shared access allows overlap while an exclusive job waits for in-flight calls to finish.
    std::shared_timed_mutex htp;
    std::atomic<bool> htp_concurrent{false};
    enum class HtpClient : unsigned { SuperResolution=1, FrameGeneration=2 };
    std::atomic<unsigned> htp_in_flight{0};
    std::atomic<uint64_t> htp_overlaps{0};
    struct Job {
        Qnn_Tensor_t tensors[2]{};
        Shared io[2];
        VkFence fence{};
        double fence_ms{}, htp_ms{};
    } jobs[1];
    unsigned submitting = 0;
    uint32_t last_width{}, last_height{};
    uint64_t last_frame{};
    std::unique_ptr<fsr4core::QualityContext> core;
    PFN_vkGetDeviceProcAddr get_device_proc_addr{};
    Image output{};
    std::filesystem::path capture_root;
    VelaFlush flush{};
    double htp_ms{};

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

    void open_htp(const std::filesystem::path &root) {
        Dl_info di{};
        if(!dladdr(reinterpret_cast<const void *>(&log),&di) || !di.dli_fname)
            throw std::runtime_error("QNN native library directory unavailable");
        const auto libs=std::filesystem::canonical(std::filesystem::path(di.dli_fname)).parent_path().string();
        setenv("ADSP_LIBRARY_PATH",libs.c_str(),1);
        auto *rpc=dlopen("libcdsprpc.so",RTLD_NOW|RTLD_GLOBAL);
        auto init=sym<void(*)()>(rpc,"rpcmem_init");
        alloc=sym<void*(*)(int,uint32_t,int)>(rpc,"rpcmem_alloc");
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
    }

    void open_sr() {
        model=fsr4core::read_bytes(capture_root/"nf4_k1h.bin");
        QnnSystemContext_Handle_t metadata{};
        QCHECK(system.systemContextCreate(&metadata));
        const QnnSystemContext_BinaryInfo_t *info{};
        Qnn_ContextBinarySize_t metadata_size{};
        QCHECK(system.systemContextGetBinaryInfo(metadata,model.data(),model.size(),&info,&metadata_size));
        if(info->version!=QNN_SYSTEM_CONTEXT_BINARY_INFO_VERSION_3 || info->contextBinaryInfoV3.numGraphs!=1)
            throw std::runtime_error("unexpected FSR4 context metadata");
        const auto &g=info->contextBinaryInfoV3.graphs[0];
        if(g.version!=QNN_SYSTEM_CONTEXT_GRAPH_INFO_VERSION_3 || g.graphInfoV3.numGraphInputs!=1 ||
           g.graphInfoV3.numGraphOutputs!=1) throw std::runtime_error("unexpected FSR4 tensor schema");
        QCHECK(q.contextCreateFromBinary(backend_handle,device_handle,nullptr,model.data(),model.size(),&ctx,nullptr));
        QCHECK(q.graphRetrieve(ctx,g.graphInfoV3.graphName,&graph));
        for(auto &job:jobs) {
            VkFenceCreateInfo f{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            check(vkCreateFence(dev,&f,nullptr,&job.fence),"create FSR slot fence");
            job.tensors[0]=g.graphInfoV3.graphInputs[0];
            job.tensors[1]=g.graphInfoV3.graphOutputs[0];
            for(int i=0;i<2;++i) {
                auto &tensor=job.tensors[i];
                const uint32_t shape[]={1,540,480,32};
                if(tensor.version!=QNN_TENSOR_VERSION_2 || tensor.v2.dataType!=QNN_DATATYPE_UFIXED_POINT_8 ||
                   tensor.v2.rank!=4 || std::memcmp(tensor.v2.dimensions,shape,sizeof(shape)))
                    throw std::runtime_error("unexpected FSR4 graph tensor dimensions");
                constexpr size_t alloc_size=(tensor_size+65535)&~size_t(65535);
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
                QCHECK(q.memRegister(ctx,&desc,1,&handle));
                tensor.v2.memType=QNN_TENSORMEMTYPE_MEMHANDLE;
                tensor.v2.memHandle=handle;
            }
        }
        // QNN metadata owns the dimension and name strings used by tensors.
        log("Registered FSR4.1.1 HTP DMA-BUF tensors");
    }

    std::vector<uint8_t> model;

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

    void ownership(VkCommandBuffer cb,int slot,int i,bool acquire) {
        VkBufferMemoryBarrier bar{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        bar.srcAccessMask=acquire?0:VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
        bar.dstAccessMask=acquire?VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT:0;
        bar.srcQueueFamilyIndex=acquire?VK_QUEUE_FAMILY_FOREIGN_EXT:family;
        bar.dstQueueFamilyIndex=acquire?family:VK_QUEUE_FAMILY_FOREIGN_EXT;
        bar.buffer=jobs[slot].io[i].buffer;
        bar.size=VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(cb,acquire?VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT:VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             acquire?VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT:VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                             0,0,nullptr,1,&bar,0,nullptr);
    }

    static double elapsed(Clock::time_point start) {
        return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    }

    void execute_graph(HtpClient client,Qnn_GraphHandle_t handle,const Qnn_Tensor_t *input,
                       Qnn_Tensor_t *outputs,uint32_t count) {
        const auto bit=static_cast<unsigned>(client);
        if(htp_in_flight.fetch_or(bit)&~bit) htp_overlaps.fetch_add(1);
        const auto result=q.graphExecute(handle,input,1,outputs,count,nullptr,nullptr);
        htp_in_flight.fetch_and(~bit);
        QCHECK(result);
    }

    void infer(Job &job) {
        auto start=Clock::now();
        check(vkWaitForFences(dev,1,&job.fence,VK_TRUE,5000000000ull),"FSR4 pre-pass fence");
        job.fence_ms=elapsed(start);
        start=Clock::now();
        {
            std::unique_lock serial_lock(htp,std::defer_lock);
            std::shared_lock concurrent_lock(htp,std::defer_lock);
            if(htp_concurrent.load()) concurrent_lock.lock();
            else serial_lock.lock();
            execute_graph(HtpClient::SuperResolution,graph,&job.tensors[0],&job.tensors[1],1);
        }
        job.htp_ms=elapsed(start);
    }

    VkCommandBuffer submit_head(VkCommandBuffer cb,int slot) {
        auto &job=jobs[slot];
        check(vkResetFences(dev,1,&job.fence),"reset FSR4 input fence");
        ownership(cb,slot,0,false);
        auto next=flush(job.fence);
        if(!next) throw std::runtime_error("could not split game submission for HTP");
        return next;
    }

    VkCommandBuffer execute(VkCommandBuffer cb) {
        auto next=submit_head(cb,submitting);
        auto &job=jobs[submitting];
        infer(job);
        htp_ms=job.htp_ms;

        ownership(next,submitting,1,true);
        return next;
    }

    void prepare_sr() {
        open_sr();
        const auto bundle=capture_root/"general"/"1080"/"performance";
        core=std::make_unique<fsr4core::QualityContext>(pd,dev,bundle,
            bundle/"initializers.bin",std::filesystem::path{},true,get_device_proc_addr,
            out_w,out_h,out_w,out_h,VK_API_VERSION_1_3,false,true,
            false,false,[](const std::string &s){ log(s.c_str()); },family);
        if(!core->android_htp_compatible()) throw std::runtime_error("incompatible FSR4 shader bundle");
        output=fsr4core::create_image(pd,dev,out_w,out_h,VK_FORMAT_R16G16B16A16_SFLOAT,
              VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    }

    VkImageView record(const VelaScene &s, VkCommandBuffer &cb);
};
std::atomic<Runtime *> runtime;
VkCommandBuffer execute_htp(VkCommandBuffer cb) { return runtime.load()->execute(cb); }
Image image(VelaImage i) { return {i.image,VK_NULL_HANDLE,i.view,i.format,i.width,i.height,0}; }

VkImageView Runtime::record(const VelaScene &s, VkCommandBuffer &cb) {
    if(!core) prepare_sr();
    const auto general=VK_IMAGE_LAYOUT_GENERAL, read=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const uint32_t w=s.color.width,h=s.color.height;
    fsr4core::OptimizedConstants c{};
    c.width=out_w; c.height=out_h; c.width_lr=w; c.height_lr=h;
    c.inv_size[0]=1.f/out_w; c.inv_size[1]=1.f/out_h;
    c.scale[0]=float(out_w)/w; c.scale[1]=float(out_h)/h;
    c.inv_scale[0]=1.f/c.scale[0]; c.inv_scale[1]=1.f/c.scale[1];
    c.tex_size[0]=c.max_render_size[0]=w; c.tex_size[1]=c.max_render_size[1]=h;
    std::copy_n(s.jitter,2,c.jitter);
    c.mv_scale[0]=s.mv[0]/w; c.mv_scale[1]=s.mv[1]/h;
    c.reset=s.reset || last_frame+1!=s.frame || last_width!=w || last_height!=h;
    c.pre_exposure=s.exposure>0 ? s.exposure : 1.f;
    image_barrier(cb,output.image,VK_IMAGE_ASPECT_COLOR_BIT,last_width?general:VK_IMAGE_LAYOUT_UNDEFINED,general);
    for(auto i:{s.color,s.depth,s.motion}) image_barrier(cb,i.image,i.aspect,general,read);
    ownership(cb,0,0,true);
    fsr4::AndroidHtpPass job{jobs[0].io[0].address,jobs[0].io[1].address,execute_htp,0};
    fsr4::android_htp=&job;
    try { core->record(cb,image(s.color),image(s.depth),image(s.motion),{},output,c); }
    catch(...) {
        fsr4::android_htp=nullptr;
        for(auto i:{s.color,s.depth,s.motion}) image_barrier(cb,i.image,i.aspect,read,general);
        throw;
    }
    fsr4::android_htp=nullptr;
    ownership(cb,0,1,false);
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
            state->open_htp(root);
            runtime.store(state.release());
            return true;
        } catch(const std::exception &e) { log(e.what()); return false; }
    }();
    return initialized;
}
extern "C" __attribute__((visibility("default")))
int vela_upscale(const VelaScene *s,VkCommandBuffer *cb,VelaFlush flush,VkImageView *view,double *ms) {
    auto *state=runtime.load();
    if(!state) return 0;
    try {
        state->flush=flush;
        *view=state->record(*s,*cb);
        *ms=state->htp_ms;
        return 1;
    } catch(const std::exception &error) { log(error.what()); return 0; }
}
#include "framegen.inc"
