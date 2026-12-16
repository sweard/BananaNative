#pragma once
#include <vulkan/vulkan.h>
#include "dispatch.h"

typedef VkCommandBuffer (*VelaFlush)(VkFence);
typedef VkResult (*VelaFgSubmit)(VkCommandBuffer, VkFence);
typedef struct {
    VkImage image;
    VkImageView view;
    VkFormat format;
    VkImageAspectFlags aspect;
    uint32_t width, height;
} VelaImage;
typedef struct {
    VelaImage color, depth, motion;
    VkExtent2D target;
    float jitter[2], mv[2], exposure;
    uint32_t reset;
    uint64_t frame;
} VelaScene;
typedef struct {
    VkImage source;
    VkOffset3D crop[2];
    uint64_t ticket;
    int interpolate, dispatch;  // VELA_* mode, values 0/1 retain the old concurrent flag layout
    VkExtent2D target;
    VkImage midpoint;
    VkImageView midpoint_view;
} VelaFgInput;
typedef struct {
    VkImage image;
    VkImageView view;
    double pack_ms, htp_queue_ms, htp_ms;
    uint64_t htp_overlaps;
    int busy;
} VelaFgOutput;
#ifdef __cplusplus
extern "C" {
#endif
int vela_init(VkInstance, VkPhysicalDevice, VkDevice, uint32_t, PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr, const char *);
int vela_upscale(const VelaScene *, VkCommandBuffer *, VelaFlush, VkImageView *, double *);
int vela_interpolate(const VelaFgInput *, VelaFgSubmit, VelaFgOutput *);
// A defined format reinterprets the crop's bytes in the window format before scaling.
enum { VELA_FG_OFF, VELA_FG_MLFI_FG2, VELA_FG_RIFE_QUALITY, VELA_FG_MLFI_FUSED,
       VELA_FG_RIFE_ULTRA_FAST, VELA_FG_RIFE_FAST, VELA_FG_COUNT };
int vela_interpolate_dispatch(int, const VelaFgInput *, VkFormat, VelaFgSubmit, VelaFgOutput *, VelaDispatchStats *);
int vela_interpolate_model(int, const VelaFgInput *, VkFormat, VelaFgSubmit, VelaFgOutput *);
int vela_interpolate_rife(const VelaFgInput *, VkFormat, VelaFgSubmit, VelaFgOutput *);
int vela_interpolate_format(const VelaFgInput *, VkFormat, VelaFgSubmit, VelaFgOutput *);
#ifdef __cplusplus
}
#endif
