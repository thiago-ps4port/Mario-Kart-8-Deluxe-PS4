// What a frame capture asks the GPU about a pass's targets (runtime/diag/shaders/dg_scan.comp), on images with NaN, Inf
// and depths put where this program knows them. tests/test_capture.py builds and runs it on the PC's Vulkan driver:
// "ok <name>" a case, "no Vulkan" without one.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vulkan/vulkan_core.h"

#include "diag/dg_scan3d_spv.h"
#include "diag/dg_scan_spv.h"

#define OK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { printf("FAIL %s: %d\n", #x, r_); exit(1); } } while (0)
static VkInstance inst;
static VkPhysicalDevice phys;
static VkDevice dev;
static VkQueue queue;
static VkCommandPool pool;
static uint32_t g_seed = 1;
static uint32_t rnd(void) { return g_seed = g_seed * 1664525u + 1013904223u, g_seed >> 8; }

static VkDeviceMemory memory(VkMemoryRequirements mr, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties m;
    vkGetPhysicalDeviceMemoryProperties(phys, &m);
    uint32_t t = 0;
    while (!(mr.memoryTypeBits >> t & 1) || (m.memoryTypes[t].propertyFlags & want) != want) t++;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, t};
    VkDeviceMemory mem;
    OK(vkAllocateMemory(dev, &ai, NULL, &mem));
    return mem;
}
static VkBuffer buffer(uint64_t size, void **map) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size,
                             VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0, 0, NULL};
    VkBuffer b;
    OK(vkCreateBuffer(dev, &bi, NULL, &b));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, b, &mr);
    VkDeviceMemory mem = memory(mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    OK(vkBindBufferMemory(dev, b, mem, 0));
    OK(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, map));
    return b;
}

typedef struct { int32_t area[4], size[2], thumb[2], slice; } Arg;   // (vk_diag.inc DgScanArg)
typedef struct { uint32_t n[4], first, lo, hi, pad; float small[]; } Out;

// The shader over one layer or slice of an image filled from `texels` (texel bytes each); its output
static const Out *scan(VkFormat f, int volume, uint32_t w, uint32_t h, uint32_t at, const void *texels, uint32_t texel, Arg a) {
    uint32_t n = at + 2;   // layers or slices; the others hold what must not be counted
    uint64_t one = (uint64_t)w * h * texel, out_bytes = sizeof(Out) + 4ull * (uint32_t)(a.thumb[0] * a.thumb[1]);
    void *up, *got;
    VkBuffer src = buffer(one * n, &up), out = buffer(out_bytes, &got);
    memset(up, 0xff, one * n), memcpy((uint8_t *)up + one * at, texels, one);
    memset(got, 0, out_bytes), ((Out *)got)->first = ((Out *)got)->lo = ~0u;
    int depth = f == VK_FORMAT_D32_SFLOAT;
    VkImageAspectFlags aspect = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, volume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D, f,
                            {w, h, volume ? n : 1}, 1, volume ? 1 : n, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
                            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    VkImage img;
    OK(vkCreateImage(dev, &ii, NULL, &img));
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(dev, img, &mr);
    OK(vkBindImageMemory(dev, img, memory(mr, 0), 0));
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, img,
                                volume ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D_ARRAY, f, {0}, {aspect, 0, 1, volume ? 0 : at, 1}};
    VkImageView view;
    OK(vkCreateImageView(dev, &vi, NULL, &view));
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    VkSampler sampler;
    OK(vkCreateSampler(dev, &si, NULL, &sampler));
    VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                         {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo di = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2, b};
    VkDescriptorSetLayout dsl;
    OK(vkCreateDescriptorSetLayout(dev, &di, NULL, &dsl));
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof a};
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &dsl, 1, &pr};
    VkPipelineLayout layout;
    OK(vkCreatePipelineLayout(dev, &li, NULL, &layout));
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0,
                                   volume ? sizeof dg_scan3d_spv : sizeof dg_scan_spv, volume ? dg_scan3d_spv : dg_scan_spv};
    VkShaderModule m;
    OK(vkCreateShaderModule(dev, &mi, NULL, &m));
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
                                      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", NULL},
                                      layout, VK_NULL_HANDLE, 0};
    VkPipeline pipe;
    OK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &pipe));
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 2, ps};
    VkDescriptorPool dp;
    OK(vkCreateDescriptorPool(dev, &pi, NULL, &dp));
    VkDescriptorSetAllocateInfo sa = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dp, 1, &dsl};
    VkDescriptorSet set;
    OK(vkAllocateDescriptorSets(dev, &sa, &set));
    VkDescriptorImageInfo di_ = {sampler, view, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo db = {out, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet wr[2] = {
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &di_, NULL, NULL},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &db, NULL}};
    vkUpdateDescriptorSets(dev, 2, wr, 0, NULL);
    VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer cb;
    OK(vkAllocateCommandBuffers(dev, &ca, &cb));
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(cb, &bi));
    VkImageMemoryBarrier ib = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                               VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img,
                               {aspect, 0, 1, 0, volume ? 1 : n}};
    VkPipelineStageFlags all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    vkCmdPipelineBarrier(cb, all, all, 0, 0, NULL, 0, NULL, 1, &ib);
    VkBufferImageCopy bic = {0, 0, 0, {aspect, 0, 0, volume ? 1 : n}, {0, 0, 0}, {w, h, volume ? n : 1}};
    vkCmdCopyBufferToImage(cb, src, img, VK_IMAGE_LAYOUT_GENERAL, 1, &bic);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT};
    vkCmdPipelineBarrier(cb, all, all, 0, 1, &mb, 0, NULL, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    a.size[0] = (int32_t)w, a.size[1] = (int32_t)h, a.slice = volume ? (int32_t)at : 0;
    vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof a, &a);
    vkCmdDispatch(cb, (w + 63) / 64, (h + 63) / 64, 1);
    vkCmdPipelineBarrier(cb, all, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    OK(vkEndCommandBuffer(cb));
    VkSubmitInfo su = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL};
    OK(vkQueueSubmit(queue, 1, &su, VK_NULL_HANDLE));
    OK(vkQueueWaitIdle(queue));
    return got;   // (the program ends soon: nothing is given back)
}

static void colour(const char *name, VkFormat f, int volume, uint32_t w, uint32_t h, uint32_t at, int channels) {
    float *px = malloc(4ull * w * h * (uint32_t)channels);
    Arg a = {{(int32_t)w / 5, (int32_t)h / 4, (int32_t)w - 3, (int32_t)h - 9}, {0}, {0}, 0};
    uint32_t want[4] = {0}, first = ~0u;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            float *q = px + ((uint64_t)y * w + x) * (uint32_t)channels;
            for (int c = 0; c < channels; c++) q[c] = (float)rnd() * (c & 1 ? 1e30f : 1e-30f);
            uint32_t what = rnd() % 40;   // 0 NaN, 1 Inf, 2 -Inf, 3 both
            int nan = what == 0 || (what == 3 && channels > 1), inf = what == 1 || what == 2 || what == 3;
            int in = (int)x >= a.area[0] && (int)x < a.area[2] && (int)y >= a.area[1] && (int)y < a.area[3];
            if (inf) q[channels - 1] = what == 2 ? -INFINITY : INFINITY;
            if (nan) q[0] = NAN;
            want[in ? 0 : 2] += (uint32_t)nan, want[in ? 1 : 3] += (uint32_t)inf;
            if (nan && in && first == ~0u) first = y << 16 | x;
        }
    const Out *o = scan(f, volume, w, h, at, px, 4 * (uint32_t)channels, a);
    if (memcmp(o->n, want, sizeof want) || o->first != first || !want[0] || !want[1] || !want[2] || !want[3])
        printf("FAIL %s: %u %u %u %u first %#x, not %u %u %u %u first %#x\n", name, o->n[0], o->n[1], o->n[2], o->n[3], o->first,
               want[0], want[1], want[2], want[3], first), exit(1);
    printf("ok %s\n", name);
}
static void depth(const char *name, uint32_t w, uint32_t h, uint32_t tw, uint32_t th) {
    float *px = malloc(4ull * w * h), lo = 2, hi = -1;
    for (uint64_t i = 0; i < (uint64_t)w * h; i++) {
        uint32_t r = rnd() % 10;
        px[i] = r < 2 ? (float)r : 0.2f + (float)(rnd() % 100000) * 7e-6f;
        if (r >= 2) lo = fminf(lo, px[i]), hi = fmaxf(hi, px[i]);
    }
    const Out *o = scan(VK_FORMAT_D32_SFLOAT, 0, w, h, 1, px, 4, (Arg){{0}, {0}, {(int32_t)tw, (int32_t)th}, 0});
    int bad = memcmp(&o->lo, &lo, 4) || memcmp(&o->hi, &hi, 4);
    for (uint32_t y = 0; y < th; y++)
        for (uint32_t x = 0; x < tw; x++) bad += o->small[y * tw + x] != px[(uint64_t)(y * h / th) * w + x * w / tw];
    if (bad) printf("FAIL %s: %d\n", name, bad), exit(1);
    printf("ok %s\n", name);
}

int main(void) {
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "test", 0, NULL, 0, VK_API_VERSION_1_1};
    VkInstanceCreateInfo ii = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL};
    uint32_t n = 1;
    if (vkCreateInstance(&ii, NULL, &inst) != VK_SUCCESS || vkEnumeratePhysicalDevices(inst, &n, &phys) < 0 || !n)
        return puts("no Vulkan"), 0;
    float one = 1;
    VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &one};
    VkDeviceCreateInfo di = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qi, 0, NULL, 0, NULL, NULL};
    OK(vkCreateDevice(phys, &di, NULL, &dev));
    vkGetDeviceQueue(dev, 0, 0, &queue);
    VkCommandPoolCreateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0};
    OK(vkCreateCommandPool(dev, &ci, NULL, &pool));
    colour("four", VK_FORMAT_R32G32B32A32_SFLOAT, 0, 333, 130, 2, 4), colour("two", VK_FORMAT_R32G32_SFLOAT, 0, 64, 64, 0, 2);
    colour("volume", VK_FORMAT_R32_SFLOAT, 1, 97, 65, 3, 1);
    depth("depth", 1024, 301, 480, 141), depth("same size", 200, 100, 200, 100), depth("tall", 70, 1000, 33, 480);
    return 0;
}
