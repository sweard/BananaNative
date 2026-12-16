// Vela v0.28.0 SDR optical flow at t=0.5. Shader bindings and push constants
// match npu-layer/npufg. Android owns queue submission, history and presentation.
struct VelaFgPasses {
    int width{}, height{};
    bool rife{}, fg2{};
    static constexpr auto general=VK_IMAGE_LAYOUT_GENERAL;
    static constexpr auto read=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    FgFlow flow;
    FgPass pack, luma_pack, analyze, flow_decode, edge_snap, mask_decode, warp;
    Image flows[2]{}, hud[2]{}, luma[2]{}, mask{};
    Buffer stats{}, activity{};
    unsigned slot{};
    bool has_prior{};

    void init_flow(Runtime &sr,const std::filesystem::path &path) {
        constexpr auto sample=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        constexpr auto buffer=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        constexpr auto store=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        const char *setting=std::getenv("DM_VELA_FLOW");
        const auto mode=setting && std::strcmp(setting,"0")==0 ? FgFlow::ForceLegacy :
                        setting && std::strcmp(setting,"2")==0 ? FgFlow::Upstream : FgFlow::Automatic;
        flow=FgFlow::select(rife,width,height,mode);
        auto allocate=[&] {
            for(auto &im:flows)
                im=fsr4core::create_image(sr.pd,sr.dev,flow.width,flow.height,VK_FORMAT_R16G16B16A16_SFLOAT,
                                          VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT);
        };
        // Only fall back during setup, before a command buffer can reference
        // the optional pipeline or an image with native tensor dimensions.
        try {
            if(flow.path==FgFlow::Native) {
                flow_decode.group_height=8;
                flow_decode.init(sr.dev,path/"decode_rife_hires.spv",{buffer,store,sample,sample},16);
                allocate();
                return;
            }
            if(flow.path==FgFlow::EdgeSnap)
                edge_snap.init(sr.dev,path.parent_path()/"edge_snap480.spv",{store,sample,sample});
        } catch(const std::exception &error) {
            log((std::string("Vela FG: ")+flow.name()+" unavailable, using legacy flow: "+error.what()).c_str());
            edge_snap.destroy(sr.dev);
            flow_decode.destroy(sr.dev);
            for(auto &im:flows) fsr4core::destroy_image(sr.dev,im);
            flow={};
        }
        flow_decode.init(sr.dev,path/"decode_mlfi_s1.spv",{buffer,store,sample,sample,sample},28);
        allocate();
    }

    void init(Runtime &sr,const std::filesystem::path &path,bool use_rife,bool use_fg2,int input_w,int input_h) {
        rife=use_rife;
        fg2=use_fg2;
        width=input_w;
        height=input_h;
        constexpr auto sample=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        constexpr auto buffer=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        constexpr auto store=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        pack.group_height=luma_pack.group_height=analyze.group_height=mask_decode.group_height=warp.group_height=8;
        analyze.init(sr.dev,path.parent_path()/"activity.spv",{sample,sample,buffer},4);
        luma_pack.init(sr.dev,path/"pack_mlfi_qrgb.spv",{sample,buffer,store},8);
        if(rife) {
            pack.init(sr.dev,path/"pack_rife.spv",{sample,sample,buffer,buffer,sample,store},20);
            mask_decode.init(sr.dev,path/"decode_rife.spv",{buffer,store,buffer},16);
        } else {
            pack.init(sr.dev,path/"pack_mlfi_fused.spv",{sample,sample,buffer},16);
            mask_decode.init(sr.dev,path/"decode_mlfi_s3.spv",{buffer,store},12);
        }
        init_flow(sr,path);
        warp.init(sr.dev,path/"warp_mlfi.spv",{sample,sample,sample,sample,store,sample,sample,store},28);
        constexpr auto usage=VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
        mask=fsr4core::create_image(sr.pd,sr.dev,width,height,VK_FORMAT_R8G8B8A8_UNORM,usage);
        for(auto &im:luma) im=fsr4core::create_image(sr.pd,sr.dev,480,270,VK_FORMAT_R8_UNORM,usage);
        // The provider maps host-visible buffers during allocation.
        stats=fsr4core::create_buffer(sr.pd,sr.dev,16,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        activity=fsr4core::create_buffer(sr.pd,sr.dev,sizeof(FgActivity),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    }

    void destroy(VkDevice device) {
        for(auto pass : {&pack,&luma_pack,&analyze,&flow_decode,&edge_snap,&mask_decode,&warp}) pass->destroy(device);
        for(auto im : {&flows[0],&flows[1],&hud[0],&hud[1],&luma[0],&luma[1],&mask})
            fsr4core::destroy_image(device,*im);
        fsr4core::destroy_buffer(device,stats);
        fsr4core::destroy_buffer(device,activity);
    }

    void resize(Runtime &sr,uint32_t w,uint32_t h) {
        for(auto &im:hud) {
            if(im.image) fsr4core::destroy_image(sr.dev,im);
            im=fsr4core::create_image(sr.pd,sr.dev,(w+1)/2,(h+1)/2,VK_FORMAT_R8G8_UNORM,
                VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        }
        has_prior=false;
    }

    void pack_luma(Runtime &sr,VkCommandBuffer cb,const Image &current,VkSampler sampler,unsigned index) {
        auto &dst=luma[index];
        sr.image_barrier(cb,dst.image,VK_IMAGE_ASPECT_COLOR_BIT,VK_IMAGE_LAYOUT_UNDEFINED,general);
        const int pc[]{0,0};  // SDR luma only. With writeQrgb disabled the shader leaves binding 1 untouched.
        FgResource unused_rgb{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,{}, {stats.buffer,0,16}};
        luma_pack.record(cb,480,270,{FgResource::sample(current,sampler),unused_rgb,FgResource::store(dst)},pc,sizeof(pc));
        sr.image_barrier(cb,dst.image,VK_IMAGE_ASPECT_COLOR_BIT,general,read);
    }

    void pack_pair(Runtime &sr,VkCommandBuffer cb,const Image &prev,const Image &cur,VkSampler sampler,
                   const Runtime::Shared &packed) {
        if(!rife) {
            const int pc[]{0,width,height,int(fg2)};
            pack.record(cb,fg2 ? width/2 : width,height,{FgResource::sample(prev,sampler),FgResource::sample(cur,sampler),
                        FgResource::storage(packed)},pc,sizeof(pc));
        } else {
            std::memset(stats.mapped,0,16);
            // The shader declares a storage image even with the small-history cache disabled.
            sr.image_barrier(cb,mask.image,VK_IMAGE_ASPECT_COLOR_BIT,VK_IMAGE_LAYOUT_UNDEFINED,general);
            const struct { int hdr,w,h; float t; int flags; } pc{0,width,height,0.5f,0};
            FgResource counts{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,{}, {stats.buffer,0,16}};
            pack.record(cb,width/4,height,{FgResource::sample(prev,sampler),FgResource::sample(cur,sampler),
                FgResource::storage(packed),counts,FgResource::sample(prev,sampler),FgResource::store(mask)},&pc,sizeof(pc));
        }
        // The shader replaces every scanline. Only the two counters accumulate.
        auto *counters=static_cast<FgActivity *>(activity.mapped);
        counters->changed=counters->mlfi_diff=0;
        FgResource probe{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,{}, {activity.buffer,0,sizeof(FgActivity)}};
        const uint32_t use_rife=rife;
        analyze.record(cb,480,270,{FgResource::sample(prev,sampler),FgResource::sample(cur,sampler),probe},
                       &use_rife,sizeof(use_rife));
        VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,
                             0,1,&host,0,nullptr,0,nullptr);
    }

    bool is_static() const {
        if(static_cast<const FgActivity *>(activity.mapped)->changed) return false;
        if(!rife) return true;
        // Keep Vela's additional luma and high-change checks on the RIFE input grid.
        const auto *s=static_cast<const uint32_t *>(stats.mapped);
        return s[0]<0.0004f*255*width*height && s[3]==0;
    }

    bool scene_cut() const {
        const auto *sample=static_cast<const FgActivity *>(activity.mapped);
        return rife ? sample->scene_cut(static_cast<const uint32_t *>(stats.mapped),width*height)
                    : sample->mlfi_cut();
    }

    void decode(Runtime &sr,VkCommandBuffer cb,unsigned index,const Image &cur,VkSampler sampler,
                const Runtime::Shared &flow_words,const Runtime::Shared &mask_words) {
        const auto color=VK_IMAGE_ASPECT_COLOR_BIT;
        sr.image_barrier(cb,flows[slot].image,color,VK_IMAGE_LAYOUT_UNDEFINED,general);
        const auto prev_luma=FgResource::sample(luma[index^1],sampler);
        const auto cur_luma=FgResource::sample(luma[index],sampler);
        const auto field=FgResource::store(flows[slot]);
        if(flow.path==FgFlow::Native) {
            const struct { int w,h; float inv_w,inv_h; } params{width,height,1.f/width,1.f/height};
            flow_decode.record(cb,flow.width,flow.height,{FgResource::storage(flow_words),field,prev_luma,cur_luma},
                               &params,sizeof(params));
        } else {
            const struct { int out_w,out_h,hdr,w,h,prior; float t; } params{
                int(cur.width),int(cur.height),0,rife ? width : (fg2 ? 160 : 240),rife ? height : (fg2 ? 90 : 135),int(has_prior),0.5f};
            flow_decode.record(cb,flow.width,flow.height,{FgResource::storage(flow_words),field,prev_luma,cur_luma,
                FgResource::sample(has_prior ? flows[slot^1] : cur,sampler)},&params,sizeof(params));
        }
        if(rife) {
            const struct { int w,h,u8; float k; } weights{width,height,1,1.733f};
            mask_decode.record(cb,width/4,height,{FgResource::storage(mask_words),FgResource::store(mask),
                FgResource::storage(flow_words)},&weights,sizeof(weights));
        } else {
            sr.image_barrier(cb,mask.image,color,VK_IMAGE_LAYOUT_UNDEFINED,general);
            const int pc[]{width,height,int(fg2)};
            mask_decode.record(cb,fg2 ? width/4 : width/2,height,{FgResource::storage(mask_words),FgResource::store(mask)},pc,sizeof(pc));
        }
        if(flow.path==FgFlow::EdgeSnap) {
            // Edge Snap reads and modifies the decoded field in place.
            VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,
                                    VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
            vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 0,1,&barrier,0,nullptr,0,nullptr);
            edge_snap.record(cb,flow.width,flow.height,{field,prev_luma,cur_luma});
        }
        sr.image_barrier(cb,flows[slot].image,color,general,read);
        sr.image_barrier(cb,mask.image,color,general,read);
    }

    void synthesize(Runtime &sr,VkCommandBuffer cb,const Image &prev,const Image &cur,VkSampler sampler,
                    const Image &out,bool cut) {
        const auto color=VK_IMAGE_ASPECT_COLOR_BIT;
        if(!has_prior) {
            auto image=hud[slot^1].image;
            sr.image_barrier(cb,image,color,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkImageSubresourceRange range{color,0,1,0,1};
            VkClearColorValue zero{};
            vkCmdClearColorImage(cb,image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&zero,1,&range);
            sr.image_barrier(cb,image,color,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,read);
        }
        sr.image_barrier(cb,hud[slot].image,color,VK_IMAGE_LAYOUT_UNDEFINED,general);
        // Vela's SDR 2x specialization uses HUD history and the mask inferred at native t=0.5.
        constexpr int hud_update=8|16, unbiased=64, rife_native_t=128|256, reset_hud=32;
        const struct { int w,h,swap,flags; float t; int mv_w,mv_h; } pc{
            int(out.width),int(out.height),0,hud_update | ((fg2 || rife) ? unbiased : 0) | (rife ? rife_native_t : 0) | int(cut) | (has_prior ? 0 : reset_hud),0.5f,flow.width,flow.height};
        warp.record(cb,out.width,out.height,{FgResource::sample(prev,sampler),FgResource::sample(cur,sampler),
            FgResource::sample(cut ? cur : flows[slot],sampler),FgResource::sample(cut ? cur : mask,sampler),
            FgResource::store(out),FgResource::sample(cur,sampler),FgResource::sample(hud[slot^1],sampler),
            FgResource::store(hud[slot])},&pc,sizeof(pc));
        sr.image_barrier(cb,hud[slot].image,color,general,read);
        slot^=1;
        has_prior=!cut;
    }
};
