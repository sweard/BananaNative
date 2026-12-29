// Vela 0.35 Mode A. The two luma pyramids alternate by real-frame ticket,
// independently of the color history ring and the successful warp slot.
struct FgBlockMatch {
    FgPass luma, motion;
    VkSampler sampler{};
    Image levels[2][4]{}, coarse[3]{}, occlusion{};
    Buffer counters{};
    static constexpr auto read=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    static constexpr auto general=VK_IMAGE_LAYOUT_GENERAL;

    void init(Runtime &sr,const std::filesystem::path &path) {
        constexpr auto sample=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        constexpr auto store=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        constexpr auto block=VK_DESCRIPTOR_TYPE_BLOCK_MATCH_IMAGE_QCOM;
        luma.group_height=motion.group_height=8;
        luma.init(sr.dev,path/"qcom_bm_luma.spv",{sample,sample,store,store,store,store,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER},16);
        motion.init(sr.dev,path/"qcom_bm_motion.spv",{block,block,sample,store,store,store,VK_DESCRIPTOR_TYPE_SAMPLER},32);
        VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        info.flags=VK_SAMPLER_CREATE_IMAGE_PROCESSING_BIT_QCOM;
        info.minFilter=info.magFilter=VK_FILTER_NEAREST;
        info.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;
        info.addressModeU=info.addressModeV=info.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        info.unnormalizedCoordinates=VK_TRUE;
        check(vkCreateSampler(sr.dev,&info,nullptr,&sampler),"Fast Hardware block sampler");
        counters=fsr4core::create_buffer(sr.pd,sr.dev,sizeof(FgBlockStats),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        occlusion=fsr4core::create_image(sr.pd,sr.dev,FgFlow::width,FgFlow::height,VK_FORMAT_R8G8_UNORM,
            VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT);
    }

    void release_levels(VkDevice dev) {
        for(auto &ring:levels) for(auto &im:ring) fsr4core::destroy_image(dev,im);
        for(auto &im:coarse) fsr4core::destroy_image(dev,im);
    }

    void destroy(VkDevice dev) {
        release_levels(dev);
        fsr4core::destroy_image(dev,occlusion);
        fsr4core::destroy_buffer(dev,counters);
        vkDestroySampler(dev,sampler,nullptr);
        motion.destroy(dev);
        luma.destroy(dev);
    }

    void resize(Runtime &sr,uint32_t w,uint32_t h) {
        if(w<128 || h<128) throw std::runtime_error("Fast Hardware needs a window of at least 128x128");
        release_levels(sr.dev);
        constexpr auto usage=VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
        for(int i=0;i<4;++i) {
            w=(w+1)/2;
            h=(h+1)/2;
            for(auto &ring:levels)
                ring[i]=fsr4core::create_image(sr.pd,sr.dev,w,h,VK_FORMAT_R8_UNORM,
                                               usage|VK_IMAGE_USAGE_SAMPLE_BLOCK_MATCH_BIT_QCOM);
            if(i) coarse[i-1]=fsr4core::create_image(sr.pd,sr.dev,w,h,VK_FORMAT_R16G16B16A16_SFLOAT,usage);
        }
    }

    // The previous synthesis fence has retired before either call.
    static void transition(Runtime &sr,VkCommandBuffer cb,const Image &image,bool writing) {
        sr.image_barrier(cb,image.image,VK_IMAGE_ASPECT_COLOR_BIT,writing ? VK_IMAGE_LAYOUT_UNDEFINED : general,
                         writing ? general : read);
    }

    void pyramid(Runtime &sr,VkCommandBuffer cb,const Image &cur,VkSampler linear,unsigned i,bool pair) {
        auto &dst=levels[i];
        for(auto &im:dst) transition(sr,cb,im,true);
        *static_cast<FgBlockStats *>(counters.mapped)={};
        FgResource stats{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,{}, {counters.buffer,0,sizeof(FgBlockStats)}};
        const int pc[]{int(dst[0].width),int(dst[0].height),0,int(pair)};
        luma.record(cb,dst[0].width,dst[0].height,{FgResource::sample(cur,linear),
            FgResource::sample(pair ? levels[i^1][0] : cur,linear),FgResource::store(dst[0]),
            FgResource::store(dst[1]),FgResource::store(dst[2]),FgResource::store(dst[3]),stats},pc,sizeof(pc));
        for(auto &im:dst) transition(sr,cb,im,false);
        VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,
                             0,1,&host,0,nullptr,0,nullptr);
    }

    FgBlockStats::State state() const {
        return static_cast<const FgBlockStats *>(counters.mapped)->state(levels[0][0].width,levels[0][0].height);
    }

    void estimate(Runtime &sr,VkCommandBuffer cb,unsigned i,VkSampler linear,const Image &field,const Image &weights) {
        transition(sr,cb,occlusion,true);
        transition(sr,cb,weights,true);
        const FgResource bm{VK_DESCRIPTOR_TYPE_SAMPLER,{sampler}};
        auto block=[](const Image &im) {
            return FgResource{VK_DESCRIPTOR_TYPE_BLOCK_MATCH_IMAGE_QCOM,{VK_NULL_HANDLE,im.view,read}};
        };
        for(int level=3;level>=0;--level) {
            const Image &src=levels[i][level];
            const Image &out=level ? coarse[level-1] : field;
            // The coarsest search ignores the seed. Supply a valid read-only view.
            const Image &seed=level==3 ? src : coarse[level];
            transition(sr,cb,out,true);
            const int pc[]{int(out.width),int(out.height),int(src.width),int(src.height),
                           level==3 ? 0 : level ? 1 : 2,level==3 ? 6 : 8,0,0};
            motion.record(cb,out.width,out.height,{block(levels[i^1][level]),block(src),FgResource::sample(seed,linear),
                FgResource::store(out),FgResource::store(occlusion),FgResource::store(weights),bm},pc,sizeof(pc));
            transition(sr,cb,out,false);
        }
        transition(sr,cb,occlusion,false);
        transition(sr,cb,weights,false);
    }
};
