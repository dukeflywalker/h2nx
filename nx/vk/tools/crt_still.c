/* h2nx: one CRT style over a still picture, on the PC (scripts/crt-check.sh).
 *
 *   crt_still <style> <hh|dk> <in.ppm> <W> <H> <frame> <out.ppm>
 *
 * Makes its own Vulkan device, uploads the picture (binary PPM), runs the
 * style's preset player for frames 0..frame into a W x H image, the whole
 * image its rectangle, as `librashader-cli render` does, and writes the last
 * frame as a PPM. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "../crt_chain.h"

static VkPhysicalDeviceMemoryProperties s_mp;

static void die(const char *what)
{
    fprintf(stderr, "crt_still: %s\n", what);
    exit(1);
}

static void check(VkResult r, const char *what)
{
    if (r != VK_SUCCESS) {
        fprintf(stderr, "crt_still: %s failed (%d)\n", what, (int)r);
        exit(1);
    }
}

static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    uint32_t i;
    for (i = 0; i < s_mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (s_mp.memoryTypes[i].propertyFlags & want) == want)
            return i;
    die("no memory type");
    return 0;
}

static unsigned char *read_ppm(const char *path, uint32_t *w, uint32_t *h)
{
    FILE *f = fopen(path, "rb");
    unsigned char *rgb, *rgba;
    unsigned mx, x, y;
    size_t i, n;
    if (!f || fscanf(f, "P6 %u %u %u", &x, &y, &mx) != 3 || mx != 255 || fgetc(f) == EOF)
        die("the input is not an 8-bit binary PPM");
    n = (size_t)x * y;
    rgb = malloc(n * 3);
    rgba = malloc(n * 4);
    if (!rgb || !rgba || fread(rgb, 3, n, f) != n)
        die("the input is short");
    fclose(f);
    for (i = 0; i < n; i++) {
        rgba[i * 4 + 0] = rgb[i * 3 + 0];
        rgba[i * 4 + 1] = rgb[i * 3 + 1];
        rgba[i * 4 + 2] = rgb[i * 3 + 2];
        rgba[i * 4 + 3] = 255;
    }
    free(rgb);
    *w = x;
    *h = y;
    return rgba;
}

static void layout(VkCommandBuffer cmd, VkImage img, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &di);
}

static void image(VkDevice dev, uint32_t w, uint32_t h, VkImageUsageFlags usage, VkImage *img, VkImageView *view)
{
    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkMemoryRequirements rq;
    VkDeviceMemory mem;
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_R8G8B8A8_UNORM;
    ii.extent.width = w;
    ii.extent.height = h;
    ii.extent.depth = 1;
    ii.mipLevels = ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.usage = usage;
    check(vkCreateImage(dev, &ii, NULL, img), "vkCreateImage");
    vkGetImageMemoryRequirements(dev, *img, &rq);
    ai.allocationSize = rq.size;
    ai.memoryTypeIndex = mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    check(vkAllocateMemory(dev, &ai, NULL, &mem), "vkAllocateMemory");
    check(vkBindImageMemory(dev, *img, mem, 0), "vkBindImageMemory");
    vi.image = *img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = VK_FORMAT_R8G8B8A8_UNORM;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = vi.subresourceRange.layerCount = 1;
    check(vkCreateImageView(dev, &vi, NULL, view), "vkCreateImageView");
}

static void *buffer(VkDevice dev, VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *b)
{
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkMemoryRequirements rq;
    VkDeviceMemory mem;
    void *map;
    bi.size = size;
    bi.usage = usage;
    check(vkCreateBuffer(dev, &bi, NULL, b), "vkCreateBuffer");
    vkGetBufferMemoryRequirements(dev, *b, &rq);
    ai.allocationSize = rq.size;
    ai.memoryTypeIndex =
        mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    check(vkAllocateMemory(dev, &ai, NULL, &mem), "vkAllocateMemory");
    check(vkBindBufferMemory(dev, *b, mem, 0), "vkBindBufferMemory");
    check(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &map), "vkMapMemory");
    return map;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    VkPhysicalDeviceVulkan14Features f14 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES};
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkInstance inst;
    VkPhysicalDevice phys[8], pd = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties pp;
    VkDevice dev;
    VkQueue q;
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkFence fence;
    VkImage in_img, out_img;
    VkImageView in_view, out_view;
    VkBuffer up, down;
    unsigned char *pix, *up_map, *down_map;
    uint32_t n = 8, i, iw, ih, W, H, frame, f, qfam = 0, nq = 16;
    VkQueueFamilyProperties qf[16];
    float prio = 1.0f, rect[4];
    int style, docked;
    CrtDevice cd;
    CrtChain *ch;
    FILE *o;

    if (argc != 8) {
        fprintf(stderr, "usage: crt_still <style> <hh|dk> <in.ppm> <W> <H> <frame> <out.ppm>\n");
        return 2;
    }
    if ((style = crt_style_find(argv[1])) < 0)
        die("no such style in this build's pack");
    docked = !strcmp(argv[2], "dk");
    W = (uint32_t)atoi(argv[4]);
    H = (uint32_t)atoi(argv[5]);
    frame = (uint32_t)atoi(argv[6]);
    if (!W || !H)
        die("bad size");
    pix = read_ppm(argv[3], &iw, &ih);

    app.apiVersion = VK_API_VERSION_1_4;
    ici.pApplicationInfo = &app;
    check(vkCreateInstance(&ici, NULL, &inst), "vkCreateInstance");
    check(vkEnumeratePhysicalDevices(inst, &n, phys) < 0 ? VK_ERROR_INITIALIZATION_FAILED : VK_SUCCESS,
          "vkEnumeratePhysicalDevices");
    for (i = 0; i < n && !pd; i++) {      /* a real GPU first, the CPU renderer only if nothing else */
        vkGetPhysicalDeviceProperties(phys[i], &pp);
        if (pp.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU && pp.apiVersion >= VK_API_VERSION_1_4)
            pd = phys[i];
    }
    if (!pd && n)
        pd = phys[0];
    if (!pd)
        die("no Vulkan device");
    vkGetPhysicalDeviceProperties(pd, &pp);
    vkGetPhysicalDeviceMemoryProperties(pd, &s_mp);
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
    for (i = 0; i < nq; i++)
        if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            qfam = i;
            break;
        }
    qci.queueFamilyIndex = qfam;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    f13.dynamicRendering = VK_TRUE;
    f13.synchronization2 = VK_TRUE;
    f14.pushDescriptor = VK_TRUE;
    f13.pNext = &f14;
    dci.pNext = &f13;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    check(vkCreateDevice(pd, &dci, NULL, &dev), "vkCreateDevice");
    vkGetDeviceQueue(dev, qfam, 0, &q);
    cpi.queueFamilyIndex = qfam;
    cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    check(vkCreateCommandPool(dev, &cpi, NULL, &pool), "vkCreateCommandPool");
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    check(vkAllocateCommandBuffers(dev, &cai, &cmd), "vkAllocateCommandBuffers");
    check(vkCreateFence(dev, &fci, NULL, &fence), "vkCreateFence");

    image(dev, iw, ih, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
          &in_img, &in_view);
    image(dev, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &out_img, &out_view);
    up_map = buffer(dev, (VkDeviceSize)iw * ih * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &up);
    down_map = buffer(dev, (VkDeviceSize)W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &down);
    memcpy(up_map, pix, (size_t)iw * ih * 4);

    cd.phys = pd;
    cd.dev = dev;
    cd.queue = q;
    cd.qfam = qfam;
    cd.cache = VK_NULL_HANDLE;
    cd.slots = 1;
    cd.ts_period = pp.limits.timestampPeriod;
    if (!(ch = crt_chain_create(&cd, style, docked)))
        die("the style's chain could not be made (see the log above)");
    rect[0] = rect[1] = 0.0f;
    rect[2] = (float)W;
    rect[3] = (float)H;

    for (f = 0; f <= frame; f++) {
        VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
        check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
        if (f == 0) {
            VkBufferImageCopy c;
            memset(&c, 0, sizeof c);
            c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            c.imageSubresource.layerCount = 1;
            c.imageExtent.width = iw;
            c.imageExtent.height = ih;
            c.imageExtent.depth = 1;
            layout(cmd, in_img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            vkCmdCopyBufferToImage(cmd, up, in_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
            layout(cmd, in_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            layout(cmd, out_img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        }
        if (!crt_chain_record(ch, cmd, 0, in_img, in_view, iw, ih, out_view, VK_FORMAT_R8G8B8A8_UNORM, W, H, rect, f))
            die("recording failed (see the log above)");
        if (f == 1)
            crt_chain_ms(ch);          /* frame 0's time, with the uploads: left out */
        if (f == frame) {
            VkBufferImageCopy c;
            memset(&c, 0, sizeof c);
            c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            c.imageSubresource.layerCount = 1;
            c.imageExtent.width = W;
            c.imageExtent.height = H;
            c.imageExtent.depth = 1;
            layout(cmd, out_img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            vkCmdCopyImageToBuffer(cmd, out_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, down, 1, &c);
        }
        check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        check(vkQueueSubmit(q, 1, &si, fence), "vkQueueSubmit");
        check(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
        check(vkResetFences(dev, 1, &fence), "vkResetFences");
    }
    if (!(o = fopen(argv[7], "wb")))
        die("cannot write the output");
    fprintf(o, "P6\n%u %u\n255\n", W, H);
    for (i = 0; i < W * H; i++)
        fwrite(down_map + (size_t)i * 4, 1, 3, o);
    fclose(o);
    fprintf(stderr, "crt_still: %s %s %ux%u -> %ux%u, %u passes, GPU %.3f ms a frame (frames 1 on) on %s, %llu KB\n", argv[1],
            docked ? "docked" : "handheld", iw, ih, W, H, crt_chain_passes(ch), crt_chain_ms(ch), pp.deviceName,
            (unsigned long long)(crt_chain_bytes(ch) >> 10));
    vkDeviceWaitIdle(dev);
    crt_chain_destroy(ch);
    return 0;
}
