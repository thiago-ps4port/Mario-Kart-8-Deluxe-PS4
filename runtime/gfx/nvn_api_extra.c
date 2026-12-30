// The less used NVN procs, beside nvn_api_*.c and nvn_ext.c: builder and object getters, pool queries, debug and
// checkpoint setters that have no effect here, and the multisample state's coverage fields. Objects: nvn_obj.h.
#include <stdint.h>
#include <string.h>

#include "gfx.h"
#include "gfx_gap.h"
#include "host.h"
#include "nvn_api.h"
#include "nvn_tex.h"

// ---------- device
NVN_API(nvnDeviceBuilderGetFlags) { ret_x(c, ((const dev_builder_t *)arg_p(c, 0))->flags); }
NVN_API(nvnDeviceGetDepthMode) { ret_x(c, ((const dev_t_ *)arg_p(c, 0))->depth_mode); }
NVN_API(nvnDeviceGetWindowOriginMode) { ret_x(c, ((const dev_t_ *)arg_p(c, 0))->origin); }
NVN_API(nvnDeviceGenerateDebugDomainId) {
    static int n;
    ret_x(c, (uint64_t)__atomic_add_fetch(&n, 1, __ATOMIC_RELAXED));
}
NVN_API(nvnDeviceSetAutomaticCheckpointsByDebugGroup) { (void)c; }
NVN_API(nvnDeviceSetAutomaticCheckpointsEnable) { (void)c; }
NVN_API(nvnDeviceSetAutomaticCheckpointsSamplingInterval) { (void)c; }
NVN_API(nvnDeviceSetCheckpointCallStacksEnable) { (void)c; }
NVN_API(nvnDeviceSetCheckpointMaxCallStacksDepth) { (void)c; }
NVN_API(nvnDeviceSetIntermediateShaderCache) { (void)c; }
NVN_API(nvnDeviceWalkDebugDatabase) { (void)c; }

// ---------- memory pool, buffer, event builders
NVN_API(nvnMemoryPoolBuilderGetDevice) { ret_x(c, (uintptr_t)((const pool_builder_t *)arg_p(c, 0))->dev); }
NVN_API(nvnMemoryPoolBuilderGetFlags) { ret_x(c, ((const pool_builder_t *)arg_p(c, 0))->flags); }
NVN_API(nvnMemoryPoolBuilderGetMemory) { ret_x(c, (uintptr_t)((const pool_builder_t *)arg_p(c, 0))->mem); }
NVN_API(nvnMemoryPoolBuilderGetSize) { ret_x(c, ((const pool_builder_t *)arg_p(c, 0))->size); }
NVN_API(nvnBufferBuilderGetDevice) { ret_x(c, (uintptr_t)((const buf_builder_t *)arg_p(c, 0))->dev); }
NVN_API(nvnBufferBuilderGetMemoryPool) { ret_x(c, (uintptr_t)((const buf_builder_t *)arg_p(c, 0))->pool); }
NVN_API(nvnBufferBuilderGetMemoryOffset) { ret_x(c, (uint64_t)((const buf_builder_t *)arg_p(c, 0))->off); }
NVN_API(nvnBufferBuilderGetSize) { ret_x(c, ((const buf_builder_t *)arg_p(c, 0))->size); }
NVN_API(nvnBufferGetDebugID) { ret_x(c, 0); }
NVN_API(nvnEventBuilderGetMemoryPool) { ret_x(c, (uintptr_t)((const ev_builder_t *)arg_p(c, 0))->pool); }
NVN_API(nvnEventBuilderGetMemoryOffset) { ret_x(c, (uint64_t)((const ev_builder_t *)arg_p(c, 0))->off); }
// const NVNmemoryPool *nvnEventBuilderGetStorage(const NVNeventBuilder *b, int64_t *offset)
NVN_API(nvnEventBuilderGetStorage) {
    const ev_builder_t *b = arg_p(c, 0);
    int64_t *off = arg_p(c, 1);
    if (off) *off = b->off;
    ret_x(c, (uintptr_t)b->pool);
}
// The event keeps only its value pointer; the pool is found again from it.
NVN_API(nvnEventGetMemoryPool) {
    const ev_t *e = arg_p(c, 0);
    ret_x(c, (uintptr_t)nvn_pool_find((uintptr_t)e->val, 4));
}
NVN_API(nvnEventGetMemoryOffset) {
    const ev_t *e = arg_p(c, 0);
    const pool_t *p = nvn_pool_find((uintptr_t)e->val, 4);
    ret_x(c, p ? (uint64_t)((const uint8_t *)e->val - p->mem) : 0);
}

// ---------- descriptor pools
NVN_API(nvnTexturePoolGetSize) { ret_x(c, (uint64_t)(int64_t)((const dpool_t *)arg_p(c, 0))->n); }
NVN_API(nvnTexturePoolGetMemoryPool) { ret_x(c, (uintptr_t)((const dpool_t *)arg_p(c, 0))->pool); }
NVN_API(nvnTexturePoolGetMemoryOffset) { ret_x(c, (uint64_t)((const dpool_t *)arg_p(c, 0))->off); }
NVN_API(nvnSamplerPoolGetSize) { ret_x(c, (uint64_t)(int64_t)((const dpool_t *)arg_p(c, 0))->n); }
NVN_API(nvnSamplerPoolGetMemoryPool) { ret_x(c, (uintptr_t)((const dpool_t *)arg_p(c, 0))->pool); }
NVN_API(nvnSamplerPoolGetMemoryOffset) { ret_x(c, (uint64_t)((const dpool_t *)arg_p(c, 0))->off); }
// void nvnTexturePoolRegisterImage(const NVNtexturePool *tp, int id, const NVNtexture *t, const NVNtextureView *v):
// image (storage texture) descriptors share the texture id space in this back end
NVN_API(nvnTexturePoolRegisterImage) {
    nvn_one_pool(0, arg_p(c, 0));
    gfx_backend()->texture_register((int)arg_x(c, 1), arg_p(c, 2), arg_p(c, 3));
}
// void nvnSamplerPoolRegisterSamplerBuilder(const NVNsamplerPool *sp, int id, const NVNsamplerBuilder *b)
NVN_API(nvnSamplerPoolRegisterSamplerBuilder) {
    nvn_one_pool(1, arg_p(c, 0));
    gfx_backend()->sampler_register((int)arg_x(c, 1), &((const samp_builder_t *)arg_p(c, 2))->p);
}

// ---------- queue
NVN_API(nvnQueueBuilderGetDevice) { ret_x(c, (uintptr_t)((const queue_builder_t *)arg_p(c, 0))->dev); }
NVN_API(nvnQueueBuilderGetFlags) { ret_x(c, ((const queue_builder_t *)arg_p(c, 0))->flags); }
// NVNboolean nvnQueueBuilderGet{Command,Compute,Control}MemorySize / GetCommandFlushThreshold(const NVNqueueBuilder *b,
// int *out): whether the program has set it, *out 0 when not (both drivers' code)
static void queue_size(Cpu *c, int32_t v, int i) {
    int given = ((const queue_builder_t *)arg_p(c, 0))->given[i];
    *(int32_t *)arg_p(c, 1) = given ? v : 0;
    ret_x(c, given);
}
NVN_API(nvnQueueBuilderGetCommandMemorySize) { queue_size(c, ((const queue_builder_t *)arg_p(c, 0))->cmd_sz, 0); }
NVN_API(nvnQueueBuilderGetComputeMemorySize) { queue_size(c, ((const queue_builder_t *)arg_p(c, 0))->comp_sz, 1); }
NVN_API(nvnQueueBuilderGetControlMemorySize) { queue_size(c, ((const queue_builder_t *)arg_p(c, 0))->ctl_sz, 2); }
NVN_API(nvnQueueBuilderGetCommandFlushThreshold) { queue_size(c, ((const queue_builder_t *)arg_p(c, 0))->flush, 3); }
NVN_API(nvnQueueBuilderGetMemory) { ret_x(c, (uintptr_t)((const queue_builder_t *)arg_p(c, 0))->mem); }
NVN_API(nvnQueueBuilderGetMemorySize) { ret_x(c, ((const queue_builder_t *)arg_p(c, 0))->mem_sz); }
NVN_API(nvnQueueBuilderSetQueuePriority) { ((queue_builder_t *)arg_p(c, 0))->priority = (int32_t)arg_x(c, 1); }
NVN_API(nvnQueueBuilderGetQueuePriority) { ret_x(c, (uint32_t)((const queue_builder_t *)arg_p(c, 0))->priority); }
NVN_API(nvnQueueGetTotalCommandMemoryUsed) { ret_x(c, 0); }
NVN_API(nvnQueueGetTotalComputeMemoryUsed) { ret_x(c, 0); }
NVN_API(nvnQueueGetTotalControlMemoryUsed) { ret_x(c, 0); }
NVN_API(nvnQueueResetMemoryUsageCounts) { (void)c; }
// NVNboolean nvnQueueWaitSync(NVNqueue *q, const NVNsync *s): the GPU waits for the sync. The back ends replay
// submissions in order on one queue and a sync is fenced by a submission of the same queue, so it is already met in
// queue order.
NVN_API(nvnQueueWaitSync) { ret_x(c, 1); }

// ---------- programs, multisample state
// void nvnProgramSetSampleShading(NVNprogram *p, NVNboolean enable)
NVN_API(nvnProgramSetSampleShading) { if (nvn_arg_bool(c, 1)) gfx_gap(GAP_RASTER, "sample shading is not on"); }
NVN_API(nvnProgramSetSubroutineLinkage) { ret_x(c, 1); }
#define MS(c) ((ms_st *)arg_p(c, 0))
#define CMS(c) ((const ms_st *)arg_p(c, 0))
NVN_API(nvnMultisampleStateGetAlphaToCoverageDither) { ret_x(c, CMS(c)->a2c_dither); }
NVN_API(nvnMultisampleStateSetCoverageModulationMode) { MS(c)->cov_mod = (uint8_t)arg_x(c, 1); }
NVN_API(nvnMultisampleStateGetCoverageModulationMode) { ret_x(c, CMS(c)->cov_mod); }
NVN_API(nvnMultisampleStateSetCoverageToColorEnable) { MS(c)->cov2color_en = nvn_arg_bool(c, 1) != 0; }
NVN_API(nvnMultisampleStateGetCoverageToColorEnable) { ret_x(c, CMS(c)->cov2color_en); }
NVN_API(nvnMultisampleStateSetCoverageToColorOutput) { MS(c)->cov2color_out = (uint8_t)arg_x(c, 1); }
NVN_API(nvnMultisampleStateGetCoverageToColorOutput) { ret_x(c, CMS(c)->cov2color_out); }
NVN_API(nvnMultisampleStateGetSampleLocationsEnable) { ret_x(c, CMS(c)->sl_en); }
NVN_API(nvnMultisampleStateSetSampleLocationsGridEnable) { MS(c)->sl_grid = nvn_arg_bool(c, 1) != 0; }
NVN_API(nvnMultisampleStateGetSampleLocationsGridEnable) { ret_x(c, CMS(c)->sl_grid); }
// void nvnMultisampleStateGetSampleLocationsGrid(NVNmultisampleState *s, int *w, int *h)
NVN_API(nvnMultisampleStateGetSampleLocationsGrid) {
    int *w = arg_p(c, 1), *h = arg_p(c, 2);
    if (w) *w = 4;
    if (h) *h = 4;
}
