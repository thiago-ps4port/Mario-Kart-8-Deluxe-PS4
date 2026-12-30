#include "shown.h"

#include <stdio.h>

#include "../rt.h"

#define FIRST 300               // presents before the first one: nothing of the start is of interest
#define ROOM (768ull << 20)     // direct memory that must stay free when the ring is made, and while it is there: far
#define ROOM_KEPT (512ull << 20)   // from where the back end begins to throw images out (vk_backend.c tex_trim)
#define TIMED 16                // pictures whose cost is measured, for the log

uint64_t plat_direct_free(void);   // vk_backend.c

static struct {
    VkImage img;
    VkDeviceMemory mem;
    int srgb, failed, ready;    // ready: its layers have their layout
    uint64_t bytes, taken;      // taken: pictures since it was made
    uint64_t present, now;      // the picture to take next (present 0: none)
    ShownAt at[SHOWN_N];
    VkQueryPool q;              // two timestamps a measured picture
    int ntimed;
    uint64_t cpu_ns;
} R;

static int is_srgb(VkFormat f) {
    return f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_A8B8G8R8_SRGB_PACK32;
}

int shown_free(void) {
    if (!R.img) return 0;
    VkDevice dev = vk_ctx()->dev;
    vkQueueWaitIdle(vk_ctx()->queue);   // (a present may still write it)
    vkDestroyImage(dev, R.img, NULL);
    vkFreeMemory(dev, R.mem, NULL);
    R.img = VK_NULL_HANDLE, R.present = 0;
    return 1;
}

static int make(VkFormat like) {
    VkDevice dev = vk_ctx()->dev;
    R.srgb = is_srgb(like);
    VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = R.srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent = (VkExtent3D){SHOWN_W, SHOWN_H, 1};
    ici.mipLevels = 1, ici.arrayLayers = SHOWN_N;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkMemoryRequirements mr;
    if (vkCreateImage(dev, &ici, NULL, &R.img) != VK_SUCCESS) return R.img = VK_NULL_HANDLE, 0;
    vkGetImageMemoryRequirements(dev, R.img, &mr);
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, (uint32_t)__builtin_ctz(mr.memoryTypeBits)};
    const VkPhysicalDeviceMemoryProperties *m = &vk_ctx()->mem;
    for (uint32_t i = m->memoryTypeCount; i-- > 0;)
        if ((mr.memoryTypeBits >> i & 1) && (m->memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            mai.memoryTypeIndex = i;
    VkResult made = vkAllocateMemory(dev, &mai, NULL, &R.mem);
    if (made != VK_SUCCESS || vkBindImageMemory(dev, R.img, R.mem, 0) != VK_SUCCESS) {
        if (made == VK_SUCCESS) vkFreeMemory(dev, R.mem, NULL);
        vkDestroyImage(dev, R.img, NULL);
        return R.img = VK_NULL_HANDLE, 0;
    }
    if (!R.q && vk_ctx()->props.limits.timestampComputeAndGraphics) {
        VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, 2 * TIMED, 0};
        if (vkCreateQueryPool(dev, &qi, NULL, &R.q) != VK_SUCCESS) R.q = VK_NULL_HANDLE;
    }
    R.bytes = mr.size, R.taken = 0, R.ready = 0;
    return 1;
}

static void log_cost(int every) {   // once, when the measured pictures have long been shown
    uint64_t t[2 * TIMED], gpu = 0;
    int known = R.q && vkGetQueryPoolResults(vk_ctx()->dev, R.q, 0, 2 * TIMED, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
    for (int i = 0; known && i < TIMED; i++) gpu += t[2 * i + 1] - t[2 * i];
    char s[32] = "unknown";
    if (known) snprintf(s, sizeof s, "%.3f ms", (double)gpu * vk_ctx()->props.limits.timestampPeriod / 1e6 / TIMED);
    rt_log("shown: every %d. picture is kept for a capture, the last %d of them at %dx%d: %.0f MiB; one costs the GPU %s and the CPU "
           "%.3f ms", every, SHOWN_N, SHOWN_W, SHOWN_H, R.bytes / 1048576.0, s, R.cpu_ns / 1e6 / TIMED);
}

void shown_next(uint64_t present, uint64_t now_ns, int every) {
    R.present = 0;
    if (R.img && !every) shown_free();
    if (!every || R.failed || present < FIRST || present % (uint64_t)every) return;
    if (!R.img || present % 64 == 0) {
        uint64_t room = plat_direct_free();
        if (R.img && room < ROOM_KEPT) {
            shown_free();
            rt_log("shown: %.0f MiB given back: %llu MiB of direct memory are left", R.bytes / 1048576.0, (unsigned long long)(room >> 20));
        }
        if (!R.img && room < ROOM) return;
    }
    if (R.ntimed == TIMED && R.taken == SHOWN_N) log_cost(every), R.ntimed++;
    R.present = present, R.now = now_ns;
}

void shown_record(VkCommandBuffer cb, const OvSource *s) {
    if (!R.present) return;
    uint64_t t0 = plat_now_ns();
    if (!R.img && !make(s->fmt)) {
        R.failed = 1, R.present = 0;
        rt_log("shown: no memory for the last pictures: a capture has none");
        return;
    }
    if (is_srgb(s->fmt) != R.srgb) return;   // (a blit would change its brightness)
    uint32_t layer = (uint32_t)(R.taken % SHOWN_N);
    // the picture's own writes and what this layer held before; the first time all layers get their layout
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    VkImageMemoryBarrier ib = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                               VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, R.img,
                               {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, SHOWN_N}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, !R.ready, &ib);
    R.ready = 1;
    const int *c = s->crop;
    int all = c[2] <= 0 || c[3] <= 0 || c[0] < 0 || c[1] < 0 || c[0] + c[2] > (int)s->w || c[1] + c[3] > (int)s->h;
    VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{all ? 0 : c[0], all ? 0 : c[1], 0},
                                                             {all ? (int32_t)s->w : c[0] + c[2], all ? (int32_t)s->h : c[1] + c[3], 1}},
                      {VK_IMAGE_ASPECT_COLOR_BIT, 0, layer, 1}, {{0, 0, 0}, {SHOWN_W, SHOWN_H, 1}}};
    uint32_t q = 2 * (uint32_t)R.ntimed;
    int timed = R.q && R.ntimed < TIMED && R.taken >= TIMED;
    if (timed) vkCmdResetQueryPool(cb, R.q, q, 2), vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, R.q, q);
    vkCmdBlitImage(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, R.img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_LINEAR);
    if (timed) vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, R.q, q + 1);
    R.at[layer] = (ShownAt){R.present, R.now};
    R.taken++, R.present = 0;
    if (R.ntimed < TIMED && R.taken > TIMED) R.ntimed++, R.cpu_ns += plat_now_ns() - t0;
}

VkImage shown_image(int *n) {
    *n = R.img ? (int)(R.taken < SHOWN_N ? R.taken : SHOWN_N) : 0;
    return R.img;
}
uint32_t shown_layer(int i, ShownAt *at) {
    uint32_t l = (uint32_t)((R.taken < SHOWN_N ? (uint64_t)i : R.taken + (uint64_t)i) % SHOWN_N);
    *at = R.at[l];
    return l;
}
