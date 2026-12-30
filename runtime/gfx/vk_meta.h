// The driver's own shaders, made ahead (gfx_driver_ahead, FF_DRIVER_AHEAD, default on). Included by vk_backend.c only.
//
// RADV makes copies, clears and blits with shaders of its own, one for each operation, kind of image and kind of format,
// and builds each when a command first needs it: on the recording thread, in the middle of a frame. The PS4 takes 15 to
// 30 ms for one, and 2 to 3 s for the first ASTC texture of a block size. Here a background thread records every such
// command the back end uses, for every format NVN has, into a command buffer that nobody submits. The images are small
// and share one piece of memory: nothing ever reads or writes them.
//   - What was built is kept in a store on the disk (radv_builtin_shaders beside the pipeline cache). The package
//     carries one filled by the compile-only run (make_driver_cache.sh): the console then only reads it.
//   - The ASTC decoders are asked for only where they need no build: by the compile-only run and with that store.
#define META_W 16u
#define META_MEM (4ull << 20)

static VkImage meta_image(VkDeviceMemory mem, uint32_t types, VkFormat f, VkImageType type, VkImageUsageFlags use) {
    VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = type;
    ici.format = f;
    ici.extent = (VkExtent3D){META_W, META_W, type == VK_IMAGE_TYPE_3D ? 4 : 1};
    ici.mipLevels = ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = use;
    VkImage img = VK_NULL_HANDLE;
    if (vkCreateImage(g.dev, &ici, NULL, &img) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(g.dev, img, &mr);
    if (mr.size <= META_MEM && (mr.memoryTypeBits & types) && vkBindImageMemory(g.dev, img, mem, 0) == VK_SUCCESS) return img;
    vkDestroyImage(g.dev, img, NULL);
    return VK_NULL_HANDLE;
}

// Clears inside a pass, as the back end's: each colour target of a pass with n of them, or the depth and the stencil
static void meta_pass(VkCommandBuffer cb, VkImage img, VkFormat f, VkImageAspectFlags aspect, uint32_t n) {
    VkImageViewCreateInfo vci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = img, vci.viewType = VK_IMAGE_VIEW_TYPE_2D, vci.format = f;
    vci.subresourceRange = (VkImageSubresourceRange){aspect, 0, 1, 0, 1};
    VkImageView v;
    if (vkCreateImageView(g.dev, &vci, NULL, &v) != VK_SUCCESS) return;
    VkRenderingAttachmentInfo at[8];
    for (uint32_t i = 0; i < 8; i++) {
        at[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        at[i].imageView = v, at[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        at[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, at[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    }
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea.extent = (VkExtent2D){META_W, META_W};
    ri.layerCount = 1;
    if (aspect == VK_IMAGE_ASPECT_COLOR_BIT) ri.colorAttachmentCount = n, ri.pColorAttachments = at;
    if (aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ri.pDepthAttachment = at;
    if (aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ri.pStencilAttachment = at;
    vkCmdBeginRendering(cb, &ri);
    VkClearRect whole = {{{0, 0}, {META_W, META_W}}, 0, 1}, part = {{{1, 1}, {4, 4}}, 0, 1};
    if (aspect == VK_IMAGE_ASPECT_COLOR_BIT)
        for (uint32_t i = 0; i < n; i++) {
            VkClearAttachment a = {aspect, i, {{{0}}}};
            vkCmdClearAttachments(cb, 1, &a, 1, &whole);
        }
    else
        for (VkImageAspectFlags k = VK_IMAGE_ASPECT_DEPTH_BIT; k <= (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT); k += VK_IMAGE_ASPECT_DEPTH_BIT) {
            if ((k & aspect) != k) continue;
            for (int i = 0; i < 4; i++) {   // (far and near, whole and in part: the driver has quicker ways for some)
                VkClearAttachment a = {k, 0, {.depthStencil = {i & 1 ? 0.0f : 1.0f, 0}}};
                vkCmdClearAttachments(cb, 1, &a, 1, i & 2 ? &part : &whole);
            }
        }
    vkCmdEndRendering(cb);
    vkDestroyImageView(g.dev, v, NULL);   // (the command buffer is never submitted)
}

static void meta_format(VkCommandBuffer cb, VkDeviceMemory mem, uint32_t types, VkBuffer buf, const TexVkFormat *tf, VkImageType type) {
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g.phys, tf->vk, &fp);
    VkFormatFeatureFlags ff = fp.optimalTilingFeatures;
    VkImageAspectFlags aspect = tf->depth || tf->stencil ? (tf->depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (tf->stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0)
                                                         : VK_IMAGE_ASPECT_COLOR_BIT;
    int color = aspect == VK_IMAGE_ASPECT_COLOR_BIT, target = 0;
    if (!color && type == VK_IMAGE_TYPE_3D) return;
    VkImageUsageFlags use = 0;   // (as tex_make's)
    if (ff & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT) use |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (ff & VK_FORMAT_FEATURE_TRANSFER_DST_BIT) use |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (ff & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) use |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (color && (ff & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) use |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, target = 1;
    if (ff & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) use |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, target = 1;
    if (ff & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) use |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (!(use & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return;
    VkImage img[2] = {meta_image(mem, types, tf->vk, type, use), meta_image(mem, types, tf->vk, type, use)};
    if (img[0] && img[1]) {
        int block = tf->vk >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && tf->vk <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK;
        VkImageSubresourceRange all = {aspect, 0, 1, 0, 1};
        for (int i = 0; i < 2; i++) {
            VkImageMemoryBarrier ib = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                                       VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img[i], all};
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
        }
        if (color && !block) {
            VkClearColorValue cv = {{0}};
            vkCmdClearColorImage(cb, img[0], VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &all);
        }
        for (int i = 0; !color && i < 2; i++) {
            VkClearDepthStencilValue dv = {i ? 0.0f : 1.0f, 0};
            vkCmdClearDepthStencilImage(cb, img[0], VK_IMAGE_LAYOUT_GENERAL, &dv, 1, &all);
        }
        for (VkImageAspectFlags a = VK_IMAGE_ASPECT_COLOR_BIT; a <= VK_IMAGE_ASPECT_STENCIL_BIT; a <<= 1) {
            if (!(a & aspect)) continue;
            VkImageSubresourceLayers one = {a, 0, 0, 1};
            VkExtent3D ext = {META_W, META_W, type == VK_IMAGE_TYPE_3D ? 4 : 1};
            VkBufferImageCopy bic = {0, 0, 0, one, {0, 0, 0}, ext};
            vkCmdCopyBufferToImage(cb, buf, img[0], VK_IMAGE_LAYOUT_GENERAL, 1, &bic);
            vkCmdCopyImageToBuffer(cb, img[0], VK_IMAGE_LAYOUT_GENERAL, buf, 1, &bic);
            VkImageCopy ic = {one, {0, 0, 0}, one, {0, 0, 0}, ext};
            vkCmdCopyImage(cb, img[0], VK_IMAGE_LAYOUT_GENERAL, img[1], VK_IMAGE_LAYOUT_GENERAL, 1, &ic);
            if ((ff & VK_FORMAT_FEATURE_BLIT_SRC_BIT) && (ff & VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
                VkImageBlit bl = {one, {{0, 0, 0}, {META_W, META_W, 1}}, one, {{0, 0, 0}, {META_W / 2, META_W / 2, 1}}};
                vkCmdBlitImage(cb, img[0], VK_IMAGE_LAYOUT_GENERAL, img[1], VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_NEAREST);
            }
        }
        if (target && type == VK_IMAGE_TYPE_2D) {
            meta_pass(cb, img[0], tf->vk, aspect, 1);
            if (color) meta_pass(cb, img[0], tf->vk, aspect, 8);
        }
    }
    for (int i = 0; i < 2; i++) if (img[i]) vkDestroyImage(g.dev, img[i], NULL);
}

static void meta_ahead(int astc) {
    uint64_t start = plat_now_ns();
    VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, g.qfam};
    VkCommandPool pool;
    if (vkCreateCommandPool(g.dev, &pci, NULL, &pool) != VK_SUCCESS) return;
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer cb;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 256u << 10,
                              VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL};
    int type = pick_memory(~0u, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT), formats = 0;
    if (type >= 0 && vkAllocateCommandBuffers(g.dev, &cai, &cb) == VK_SUCCESS && vkCreateBuffer(g.dev, &bci, NULL, &buf) == VK_SUCCESS &&
        dev_alloc(META_MEM, (uint32_t)type, &mem) == VK_SUCCESS && vkBindBufferMemory(g.dev, buf, mem, 0) == VK_SUCCESS &&
        vkBeginCommandBuffer(cb, &bi) == VK_SUCCESS) {
        VkBufferCopy bc = {0, 128u << 10, 64u << 10};
        vkCmdFillBuffer(cb, buf, 0, 4, 0);
        vkCmdFillBuffer(cb, buf, 0, 64u << 10, 0);
        vkCmdCopyBuffer(cb, buf, buf, 1, &bc);
        VkFormat seen[160];
        for (int f = 1; f <= 0x9C; f++) {
            TexVkFormat tf;
            if (!tex_vk_format(f, &tf) || tf.astc_bw || (!astc && tf.vk >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && tf.vk <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK)) continue;
            int k = 0;
            while (k < formats && seen[k] != tf.vk) k++;
            if (k < formats) continue;
            seen[formats++] = tf.vk;
            meta_format(cb, mem, 1u << type, buf, &tf, VK_IMAGE_TYPE_2D);
            meta_format(cb, mem, 1u << type, buf, &tf, VK_IMAGE_TYPE_3D);
        }
    }
    vkDestroyCommandPool(g.dev, pool, NULL);
    if (buf) vkDestroyBuffer(g.dev, buf, NULL);
    dev_free(mem, META_MEM);
    rt_log("vk: the driver's own shaders for copies and clears made ahead in %.0f ms (%d formats, ASTC %s)", (plat_now_ns() - start) / 1e6,
           formats, astc ? "too" : "when used");
}

static int meta_packaged;   // the store on the disk is the package's (or that one with more in it)

static void meta_thread(void *arg) {
    (void)arg;
    plat_thread_background();
    stack_touch();
    meta_ahead(meta_packaged);
}
static void meta_start(void) {
#ifndef FF_PS4
    if (compile_only) return;   // (vk_compile_main does it itself)
#endif
    const char *e = plat_getenv("FF_DRIVER_AHEAD");
    if (e && *e ? strcmp(e, "0") != 0 : ff_cfg_on("gfx_driver_ahead", 1)) plat_thread_start(meta_thread, NULL, "driver-ahead", 64u << 20);
}

// Before the driver starts: the package's store (<from>.db and .idx) in place of the console's, unless that began as
// this one: a store's first 20 bytes hold a number drawn when it was made. The driver goes on adding to it.
static int meta_copy(const char *from, const char *to) {
    PlatFile *f = plat_open(from, 0), *o = f ? plat_open(to, 1) : NULL;
    int64_t n = o ? plat_file_size(f) : 0;
    uint8_t *p = n > 0 && n < 64 << 20 ? malloc((size_t)n) : NULL;
    int ok = p && plat_pread(f, p, (uint64_t)n, 0) == n && !plat_truncate(o, 0) && plat_pwrite(o, p, (uint64_t)n, 0) == n;
    free(p);
    if (f) plat_close(f);
    if (o) plat_close(o);
    return ok;
}
static int meta_same(const char *a, const char *b) {
    uint8_t h[2][20];
    const char *const name[2] = {a, b};
    for (int i = 0; i < 2; i++) {
        PlatFile *f = plat_open(name[i], 0);
        int ok = f && plat_pread(f, h[i], sizeof h[i], 0) == sizeof h[i];
        if (f) plat_close(f);
        if (!ok) return 0;
    }
    return !memcmp(h[0], h[1], sizeof h[0]);
}
static void meta_install(void) {
    const char *from = gfxp_driver_shaders(), *dir = plat_getenv("MESA_SHADER_CACHE_DIR");
    if (!from || !dir) return;
    static const char *const end[2][2] = {{".db", "mesa_cache.db"}, {".idx", "mesa_cache.idx"}};   // (the index last: it is what is compared)
    char src[2][512], dst[2][512], folder[512];
    snprintf(folder, sizeof folder, "%s/radv_builtin_shaders/part0", dir);
    for (int i = 0; i < 2; i++) {
        snprintf(src[i], sizeof src[i], "%s%s", from, end[i][0]);
        snprintf(dst[i], sizeof dst[i], "%s/%s", folder, end[i][1]);
        if (plat_exists(src[i]) != 1) return;
    }
    if (!(meta_packaged = meta_same(src[1], dst[1]))) {
        plat_mkdir_p(folder);
        meta_packaged = meta_copy(src[0], dst[0]) && meta_copy(src[1], dst[1]);
        rt_log("vk: the package's store of the driver's own shaders %s", meta_packaged ? "is in place" : "could not be copied: they are built when used");
    }
}
