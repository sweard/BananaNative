#pragma once
#include <vulkan/vulkan.h>
#include "dispatch.h"
#include "schedule.h"

#define VELA_POWER_ENV "DM_VELA_POWER"
#define VELA_MULTI_CONTEXTS_ENV "DM_VELA_MULTI_CONTEXTS"

typedef VkCommandBuffer (*VelaFlush)(VkFence);
typedef VkResult (*VelaFgSubmit)(VkCommandBuffer, VkFence);
// Optional per-replay-part accumulators. A tiled upscale can execute several graphs.
typedef struct {
    uint64_t calls, graphs, setup_ns, input_ns, flush_ns, fence_ns, queue_ns, graph_ns;
    int incomplete;
} VelaSrTiming;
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
int vela_upscale_timed(const VelaScene *, VkCommandBuffer *, VelaFlush, VkImageView *, double *, VelaSrTiming *);
// A defined format reinterprets the crop's bytes in the window format before scaling.
// IDs 2 through 5 are legacy MLFI aliases.
enum { VELA_FG_OFF, VELA_FG_MLFI_FG2, VELA_FG_FAST_HARDWARE=6 };
// Separate symbol so a host never sends a midpoint after the real frame
// when paired with a bridge that only supports interpolation.
enum { VELA_FG_NO_PREDICTION = 3 };
int vela_extrapolate(int, const VelaFgInput *, VkFormat, VelaFgSubmit, VelaFgOutput *, VelaDispatchStats *, VelaSchedule *);
int vela_interpolate_dispatch(int, const VelaFgInput *, VkFormat, VelaFgSubmit, VelaFgOutput *, VelaDispatchStats *);
int vela_interpolate_scheduled(int, const VelaFgInput *, VkFormat, VelaFgSubmit, VelaFgOutput *, VelaDispatchStats *, VelaSchedule *);
#ifdef __cplusplus
}
#endif
