// Vela v0.35.0 SDR optical flow at t=0.5. Shader bindings and push constants
// match npu-layer/npufg. Android owns queue submission, history and presentation.
struct VelaFgPasses {
    int width{}, height{};
    static constexpr auto general=VK_IMAGE_LAYOUT_GENERAL;
    static constexpr auto read=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    FgFlow flow;
    FgBlockMatch fast;
    FgLowMotion motion;
    FgPass pack, luma_pack, analyze, flow_decode, edge_snap[2], pan[8], mask_decode, warp, predict, gffe;
    Image flows[2]{}, hud[2]{}, luma[2]{}, mask{}, flow_mid{}, meta_sad{};
    Buffer unused_rgb_buffer{}, activity{}, pan_data{};
    unsigned slot{};
    bool has_prior{};

    void init_flow(Runtime &sr,const std::filesystem::path &path) {
        constexpr auto sample=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        constexpr auto buffer=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        constexpr auto store=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        flow=FgFlow::select(std::getenv("DM_VELA_FLOW"));
        if(flow.path==FgFlow::EdgeSnap) {
            try {
                for(int i=0;i<2;++i) {
                    edge_snap[i].group_height=8;
                    edge_snap[i].init(sr.dev,path/("edge_snap480_"+std::to_string(i+1)+".spv"),
                                      {store,sample,sample,buffer,store,store},16);
                }
                flow_mid=fsr4core::create_image(sr.pd,sr.dev,flow.width,flow.height,VK_FORMAT_R16G16B16A16_SFLOAT,
                                               VK_IMAGE_USAGE_STORAGE_BIT);
                meta_sad=fsr4core::create_image(sr.pd,sr.dev,flow.width,flow.height,VK_FORMAT_R32_UINT,
                                               VK_IMAGE_USAGE_STORAGE_BIT);
                pan_data=fsr4core::create_buffer(sr.pd,sr.dev,65536,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                          VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            } catch(const std::exception &error) {
                log((std::string("Vela FG: Edge Snap unavailable, using decoder only: ")+error.what()).c_str());
                destroy_flow(sr.dev);
                flow={};
            }
        }
        if(flow.path==FgFlow::EdgeSnap && fv::env_i("DM_VELA_PAN",1)) {
            VkPhysicalDeviceSubgroupProperties group{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
            VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&group};
            vkGetPhysicalDeviceProperties2(sr.pd,&props);
            constexpr auto ops=VK_SUBGROUP_FEATURE_ARITHMETIC_BIT|VK_SUBGROUP_FEATURE_BALLOT_BIT|VK_SUBGROUP_FEATURE_SHUFFLE_BIT;
            if((group.supportedStages&VK_SHADER_STAGE_COMPUTE_BIT) && group.subgroupSize>=4 &&
               (group.supportedOperations&ops)==ops) {
                try {
                    for(int i=0;i<8;++i)
                        pan[i].init(sr.dev,path/("pan_est_"+std::to_string(i)+".spv"),{sample,sample,buffer,buffer},16);
                } catch(const std::exception &error) {
                    log((std::string("Vela FG: pan estimation unavailable: ")+error.what()).c_str());
                    for(auto &stage:pan) stage.destroy(sr.dev);
                }
            }
        }
        flow_decode.init(sr.dev,path/"decode_mlfi_s1.spv",{buffer,store,sample,sample,sample},28);
    }

    void init(Runtime &sr,const std::filesystem::path &path,int input_w,int input_h,bool hardware) {
        width=input_w;
        height=input_h;
        constexpr auto sample=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        constexpr auto buffer=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        constexpr auto store=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        pack.group_height=luma_pack.group_height=analyze.group_height=mask_decode.group_height=warp.group_height=8;
        constexpr auto usage=VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
        for(auto &im:flows)
            im=fsr4core::create_image(sr.pd,sr.dev,flow.width,flow.height,VK_FORMAT_R16G16B16A16_SFLOAT,usage);
        warp.init(sr.dev,path/(hardware ? "warp_mlfi_bm.spv" : "warp_mlfi.spv"),
                  {sample,sample,sample,sample,store,sample,sample,store},28);
        if(hardware) {
            fast.init(sr,path);
            mask=fsr4core::create_image(sr.pd,sr.dev,flow.width,flow.height,VK_FORMAT_R8G8B8A8_UNORM,usage);
            return;
        }
        motion.mode=FgLowMotion::select(std::getenv("DM_VELA_LOW_MOTION"));
        if(motion.mode!=FgLowMotion::Off) {
            try {
                analyze.init(sr.dev,path.parent_path()/"activity_detail.spv",{sample,sample,buffer});
            } catch(const std::exception &error) {
                log((std::string("Vela FG: detail probe unavailable, using grid: ")+error.what()).c_str());
                analyze.destroy(sr.dev);
                analyze.group_height=8;
                motion.mode=FgLowMotion::Off;
            }
        }
        if(motion.mode==FgLowMotion::Off)
            analyze.init(sr.dev,path.parent_path()/"activity.spv",{sample,sample,buffer});
        luma_pack.init(sr.dev,path/"pack_mlfi_qrgb.spv",{sample,buffer,store},8);
        pack.init(sr.dev,path/"pack_mlfi_fused.spv",{sample,sample,buffer},16);
        mask_decode.init(sr.dev,path/"decode_mlfi_s3.spv",{buffer,store},12);
        init_flow(sr,path);
        mask=fsr4core::create_image(sr.pd,sr.dev,width,height,VK_FORMAT_R8G8B8A8_UNORM,usage);
        for(auto &im:luma) im=fsr4core::create_image(sr.pd,sr.dev,480,270,VK_FORMAT_R8G8B8A8_UNORM,usage);
        // The provider maps host-visible buffers during allocation.
        unused_rgb_buffer=fsr4core::create_buffer(sr.pd,sr.dev,16,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        activity=fsr4core::create_buffer(sr.pd,sr.dev,sizeof(FgActivity),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    }

    // Do not spend pipeline startup time on an unselected diagnostic mode.
    bool init_predict(Runtime &sr,const std::filesystem::path &path) {
        if(predict.pipeline) return true;
        constexpr auto sample=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        constexpr auto store=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        try {
            predict.group_height=8;
            predict.init(sr.dev,path/(fast.sampler ? "warp_predict_bm.spv" : "warp_predict.spv"),
                         {sample,sample,sample,sample,store,sample,sample,store},28);
        } catch(const std::exception &error) {
            log((std::string("Vela FG: prediction unavailable: ")+error.what()).c_str());
            predict.destroy(sr.dev);
            return false;
        }
        if(fv::env_i("DM_VELA_GFFE",1)) {
            try {
                gffe.group_height=8;
                gffe.init(sr.dev,path/(fast.sampler ? "warp_gffe_bm.spv" : "warp_gffe.spv"),
                          {sample,sample,sample,sample,store,sample,sample,store,sample,sample},28);
            } catch(const std::exception &error) {
                log((std::string("GFFE unavailable, using two-frame prediction: ")+error.what()).c_str());
                gffe.destroy(sr.dev);
            }
        }
        return true;
    }

    void destroy_flow(VkDevice device) {
        for(auto &stage:pan) stage.destroy(device);
        for(auto &stage:edge_snap) stage.destroy(device);
        fsr4core::destroy_image(device,flow_mid);
        fsr4core::destroy_image(device,meta_sad);
        fsr4core::destroy_buffer(device,pan_data);
    }

    void destroy(VkDevice device) {
        fast.destroy(device);
        destroy_flow(device);
        for(auto pass : {&pack,&luma_pack,&analyze,&flow_decode,&mask_decode,&warp,&predict,&gffe}) pass->destroy(device);
        for(auto im : {&flows[0],&flows[1],&hud[0],&hud[1],&luma[0],&luma[1],&mask})
            fsr4core::destroy_image(device,*im);
        fsr4core::destroy_buffer(device,unused_rgb_buffer);
        fsr4core::destroy_buffer(device,activity);
    }

    void resize(Runtime &sr,uint32_t w,uint32_t h) {
        if(fast.sampler) fast.resize(sr,w,h);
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
        const int pc[]{0,0};  // SDR luma, chroma and thin edges. Skip the separate QRGB buffer.
        FgResource unused_rgb{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,{}, {unused_rgb_buffer.buffer,0,16}};
        luma_pack.record(cb,480,270,{FgResource::sample(current,sampler),unused_rgb,FgResource::store(dst)},pc,sizeof(pc));
        sr.image_barrier(cb,dst.image,VK_IMAGE_ASPECT_COLOR_BIT,general,read);
    }

    void pack_pair(VkCommandBuffer cb,const Image &prev,const Image &cur,VkSampler sampler,
                   const Runtime::Shared &packed) {
        const int pc[]{0,width,height,1};  // SDR, quantized FG2 input
        pack.record(cb,width/2,height,{FgResource::sample(prev,sampler),FgResource::sample(cur,sampler),
                    FgResource::storage(packed)},pc,sizeof(pc));
        // The shader replaces every scanline. Reset only accumulating fields.
        auto *counters=static_cast<FgActivity *>(activity.mapped);
        counters->changed=counters->mlfi_diff=0;
        if(motion.mode!=FgLowMotion::Off) counters->detail={};
        FgResource probe{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,{}, {activity.buffer,0,sizeof(FgActivity)}};
        analyze.record(cb,480,270,{FgResource::sample(prev,sampler),FgResource::sample(cur,sampler),probe});
        VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,
                             0,1,&host,0,nullptr,0,nullptr);
    }

    bool is_static() {
        bool idle=motion.idle(*static_cast<const FgActivity *>(activity.mapped));
        auto &s=motion.counts;
        if(s.pairs==120) {
            log(("Vela FG2 low motion mode="+std::to_string(motion.mode)+" pairs=120 grid_idle="+
                 std::to_string(s.grid_idle)+" repeats="+std::to_string(s.repeats)+" noise="+
                 std::to_string(s.noise)+" saved="+std::to_string(s.saved)+" wake="+std::to_string(s.wake)).c_str());
            s={};
        }
        return idle;
    }
    bool scene_cut() const { return static_cast<const FgActivity *>(activity.mapped)->mlfi_cut(); }

    // Eight specialized 128-thread passes. Stage 5 can suppress stages 6 and 7.
    // PanBuf offsets and dispatch counts match pan_est.comp and recordPanAndEdgeSnap.
    void estimate_pan(VkCommandBuffer cb,FgResource prev,FgResource cur,FgResource raw,FgResource data) {
        constexpr auto cs=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        constexpr auto rw=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
        if(pan[0].pipeline) {
            vkCmdFillBuffer(cb,pan_data.buffer,32504,16,0); // scQCnt
            vkCmdFillBuffer(cb,pan_data.buffer,45472,16,0); // scQSumFix
        } else {
            // Edge Snap reads vGlobal even when pan correction is disabled.
            vkCmdFillBuffer(cb,pan_data.buffer,0,VK_WHOLE_SIZE,0);
        }
        VkMemoryBarrier fill{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,rw};
        vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,cs,0,1,&fill,0,nullptr,0,nullptr);
        if(!pan[0].pipeline) return;
        constexpr unsigned groups[]={1005,1,346,5,24,1};
        for(int i=0;i<8;++i) {
            const int pc[]{i,160,90,0};
            pan[i].bind(cb,{prev,cur,raw,data},pc,sizeof(pc));
            if(i<6) vkCmdDispatch(cb,groups[i],1,1);
            else vkCmdDispatchIndirect(cb,pan_data.buffer,i==6 ? 45488 : 45504);
            if(i==7) break;  // Edge Snap inserts its own compute barrier.
            VkMemoryBarrier next{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_SHADER_WRITE_BIT,rw};
            VkPipelineStageFlags dest=cs;
            if(i==5) {
                next.dstAccessMask|=VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
                dest|=VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
            }
            vkCmdPipelineBarrier(cb,cs,dest,0,1,&next,0,nullptr,0,nullptr);
        }
    }

    void decode(Runtime &sr,VkCommandBuffer cb,unsigned index,const Image &cur,VkSampler sampler,
                const Runtime::Shared &flow_words,const Runtime::Shared &mask_words) {
        const auto color=VK_IMAGE_ASPECT_COLOR_BIT;
        sr.image_barrier(cb,flows[slot].image,color,VK_IMAGE_LAYOUT_UNDEFINED,general);
        const auto prev_luma=FgResource::sample(luma[index^1],sampler);
        const auto cur_luma=FgResource::sample(luma[index],sampler);
        const auto field=FgResource::store(flows[slot]);
        const struct { int out_w,out_h,hdr,w,h,prior; float t; } params{
            int(cur.width),int(cur.height),0,160,90,int(has_prior),0.5f};
        flow_decode.record(cb,flow.width,flow.height,{FgResource::storage(flow_words),field,prev_luma,cur_luma,
            FgResource::sample(has_prior ? flows[slot^1] : cur,sampler)},&params,sizeof(params));
        sr.image_barrier(cb,mask.image,color,VK_IMAGE_LAYOUT_UNDEFINED,general);
        const int pc[]{width,height,1};
        mask_decode.record(cb,width/4,height,{FgResource::storage(mask_words),FgResource::store(mask)},pc,sizeof(pc));
        if(flow.path==FgFlow::EdgeSnap) {
            // The previous synthesis fence has retired both scratch images and PanBuf.
            for(auto *im:{&flow_mid,&meta_sad})
                sr.image_barrier(cb,im->image,color,VK_IMAGE_LAYOUT_UNDEFINED,general);
            FgResource data{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,{}, {pan_data.buffer,0,pan_data.size}};
            estimate_pan(cb,prev_luma,cur_luma,FgResource::storage(flow_words),data);
            const int edge_pc[]{int(cur.width),int(cur.height),pan[0].pipeline ? 0 : 1,0};
            for(auto &stage:edge_snap) {
                Runtime::compute_barrier(cb);
                stage.record(cb,flow.width,flow.height,{field,prev_luma,cur_luma,data,
                             FgResource::store(flow_mid),FgResource::store(meta_sad)},edge_pc,sizeof(edge_pc));
            }
        }
        sr.image_barrier(cb,flows[slot].image,color,general,read);
        sr.image_barrier(cb,mask.image,color,general,read);
    }

    void synthesize(Runtime &sr,VkCommandBuffer cb,const Image &prev,const Image &cur,VkSampler sampler,
                    const Image &out,bool cut,bool extrapolate,const Image *older) {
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
        // FG2 decodes flow at t=0.5 in both cases. Reproject only at warp,
        // as in Vela's zero-lag SDR path without game motion vectors.
        constexpr int hud_update=8|16, unbiased=64, reset_hud=32, advect_flow=2048;
        const struct { int w,h,swap,flags; float t; int mv_w,mv_h; } pc{
            int(out.width),int(out.height),0,hud_update | unbiased | int(cut) | (has_prior ? 0 : reset_hud)
                | (extrapolate ? advect_flow : 0),extrapolate ? 1.5f : 0.5f,flow.width,flow.height};
        const auto a=FgResource::sample(prev,sampler), b=FgResource::sample(cur,sampler);
        const auto field=FgResource::sample(cut ? cur : flows[slot],sampler);
        const auto weights=FgResource::sample(cut ? cur : mask,sampler);
        const auto occ=FgResource::sample(fast.sampler && !cut ? fast.occlusion : cur,sampler);
        const auto dst=FgResource::store(out), prior=FgResource::sample(hud[slot^1],sampler);
        const auto next=FgResource::store(hud[slot]);
        if(older) {
            // The previous decoded (and optionally Edge Snapped) field is
            // still sampled in slot^1. No copy or new flow dispatch is needed.
            gffe.record(cb,out.width,out.height,{a,b,field,weights,dst,occ,prior,next,
                FgResource::sample(*older,sampler),FgResource::sample(flows[slot^1],sampler)},&pc,sizeof(pc));
        } else {
            (extrapolate ? predict : warp).record(cb,out.width,out.height,
                {a,b,field,weights,dst,occ,prior,next},&pc,sizeof(pc));
        }
        sr.image_barrier(cb,hud[slot].image,color,general,read);
        slot^=1;
        has_prior=!cut;
    }
};
