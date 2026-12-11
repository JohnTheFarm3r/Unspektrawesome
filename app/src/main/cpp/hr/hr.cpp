#include "hr.h"
#include "hr_spirv.h"

#include <algorithm>
#include <cstring>

namespace hr {

namespace {

struct PushConstants {
    int32_t size[2];
    int32_t grid[2];
    int32_t pos[4];
    float level[4];
    float neutral[4];
    int32_t misc[4];
    float black[4];
    float range[4];
    float conv[4];
};
static_assert(sizeof(PushConstants) == 128, "push constant layout");

// Where clipping starts to count and where a sample is fully clipped,
// relative to the clip level.
constexpr float kRampStart = 0.94f;
constexpr float kRampEnd = 0.985f;
// Rebuilt values are limited to this multiple of the clip level.
constexpr float kMaxGain = 16.0f;

constexpr int kGridAlign = 128; // level 0 size multiple, keeps levels 0..7 exact halves

VkMemoryBarrier memBarrier(VkAccessFlags src, VkAccessFlags dst) {
    VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    b.srcAccessMask = src;
    b.dstAccessMask = dst;
    return b;
}

} // namespace

HighlightRecovery::~HighlightRecovery() { destroy(); }

int HighlightRecovery::memType(uint32_t bits, VkMemoryPropertyFlags want) const {
    for (uint32_t i = 0; i < memProps_.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (memProps_.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}

bool HighlightRecovery::create(VkPhysicalDevice phys, VkDevice device, uint32_t queueFamily, VkQueue queue) {
    destroy();
    phys_ = phys;
    dev_ = device;
    qf_ = queueFamily;
    queue_ = queue;
    vkGetPhysicalDeviceMemoryProperties(phys_, &memProps_);

    // 0 CFA (written), 1 tile list, 2..6 pyramid levels, 7 pyramid sampler,
    // 8 CFA as vec4 (read), 9 CFA (read), 10 CFA as vec4 (written),
    // 11 CFA as 16 bit quads (read), 12 the same (written), 13 color image
    // (written), 14 color sampler.
    constexpr int kBindings = 15;
    VkDescriptorSetLayoutBinding b[kBindings]{};
    for (int i = 0; i < kBindings; ++i) {
        b[i].binding = (uint32_t)i;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        b[i].descriptorType = ((i >= 2 && i <= 6) || i == 13) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                              : (i == 7 || i == 14)          ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                                             : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    }
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount = kBindings;
    dl.pBindings = b;
    if (vkCreateDescriptorSetLayout(dev_, &dl, nullptr, &setLayout_) != VK_SUCCESS) return fail("descriptor set layout");
    VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PushConstants)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &setLayout_;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev_, &pl, nullptr, &layout_) != VK_SUCCESS) return fail("pipeline layout");

    const int maxSets = 8 + 5;
    VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 7 * maxSets},
                                  {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 6 * maxSets},
                                  {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * maxSets}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = maxSets;
    dp.poolSizeCount = 3;
    dp.pPoolSizes = ps;
    if (vkCreateDescriptorPool(dev_, &dp, nullptr, &pool_) != VK_SUCCESS) return fail("descriptor pool");

    auto pipe = [&](const uint32_t* code, size_t size, VkPipeline& p) {
        VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        sm.codeSize = size;
        sm.pCode = code;
        VkShaderModule mod;
        if (vkCreateShaderModule(dev_, &sm, nullptr, &mod) != VK_SUCCESS) return false;
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = mod;
        ci.stage.pName = "main";
        ci.layout = layout_;
        VkResult r = vkCreateComputePipelines(dev_, VK_NULL_HANDLE, 1, &ci, nullptr, &p);
        vkDestroyShaderModule(dev_, mod, nullptr);
        return r == VK_SUCCESS;
    };
    if (!pipe(spv_hr_analyze, sizeof(spv_hr_analyze), analyze_) || !pipe(spv_hr_pull, sizeof(spv_hr_pull), pull_) ||
        !pipe(spv_hr_reduce, sizeof(spv_hr_reduce), reduce_) || !pipe(spv_hr_chroma, sizeof(spv_hr_chroma), chroma_) ||
        !pipe(spv_hr_rebuild, sizeof(spv_hr_rebuild), rebuild_))
        return fail("could not create the highlight recovery pipelines");

    VkSamplerCreateInfo sc{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sc.magFilter = sc.minFilter = VK_FILTER_LINEAR;
    sc.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sc.maxLod = 16.0f;
    if (vkCreateSampler(dev_, &sc, nullptr, &sampler_) != VK_SUCCESS) return fail("sampler");
    return true;
}

void HighlightRecovery::release() {
    if (!dev_) return;
    if (pool_) vkResetDescriptorPool(dev_, pool_, 0);
    numSets_ = nextSet_ = 0;
    pullCount_ = 0;
    reduceSet_ = VK_NULL_HANDLE;
    for (Img* im : {&pyr_, &color_}) {
        for (VkImageView& v : im->level)
            if (v) vkDestroyImageView(dev_, v, nullptr);
        if (im->all) vkDestroyImageView(dev_, im->all, nullptr);
        if (im->image) vkDestroyImage(dev_, im->image, nullptr);
        if (im->mem) vkFreeMemory(dev_, im->mem, nullptr);
        *im = Img{};
    }
    if (tiles_.buf) vkDestroyBuffer(dev_, tiles_.buf, nullptr);
    if (tiles_.mem) vkFreeMemory(dev_, tiles_.mem, nullptr);
    tiles_ = Buf{};
    w_ = h_ = 0;
}

void HighlightRecovery::destroy() {
    if (!dev_) return;
    release();
    if (sampler_) vkDestroySampler(dev_, sampler_, nullptr);
    for (VkPipeline p : {analyze_, reduce_, pull_, chroma_, rebuild_})
        if (p) vkDestroyPipeline(dev_, p, nullptr);
    if (pool_) vkDestroyDescriptorPool(dev_, pool_, nullptr);
    if (layout_) vkDestroyPipelineLayout(dev_, layout_, nullptr);
    if (setLayout_) vkDestroyDescriptorSetLayout(dev_, setLayout_, nullptr);
    sampler_ = VK_NULL_HANDLE;
    analyze_ = reduce_ = pull_ = chroma_ = rebuild_ = VK_NULL_HANDLE;
    pool_ = VK_NULL_HANDLE;
    layout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
    dev_ = VK_NULL_HANDLE;
}

// Pyramid bindings: 2 = level first, 3..6 = the four levels above it; and
// the color image.
void HighlightRecovery::writePyramid(VkDescriptorSet set, int first) {
    VkDescriptorImageInfo ii[8]{};
    VkWriteDescriptorSet w[8]{};
    for (int k = 0; k < 5; ++k) {
        ii[k] = {VK_NULL_HANDLE, pyr_.level[std::min(first + k, pyr_.levels - 1)], VK_IMAGE_LAYOUT_GENERAL};
        w[k] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[k].dstSet = set;
        w[k].dstBinding = (uint32_t)(2 + k);
        w[k].descriptorCount = 1;
        w[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        w[k].pImageInfo = &ii[k];
    }
    ii[5] = {sampler_, pyr_.all, VK_IMAGE_LAYOUT_GENERAL};
    w[5] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w[5].dstSet = set;
    w[5].dstBinding = 7;
    w[5].descriptorCount = 1;
    w[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w[5].pImageInfo = &ii[5];
    ii[6] = {VK_NULL_HANDLE, color_.all, VK_IMAGE_LAYOUT_GENERAL};
    ii[7] = {sampler_, color_.all, VK_IMAGE_LAYOUT_GENERAL};
    for (int k = 6; k < 8; ++k) {
        w[k] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[k].dstSet = set;
        w[k].dstBinding = k == 6 ? 13u : 14u;
        w[k].descriptorCount = 1;
        w[k].descriptorType = k == 6 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[k].pImageInfo = &ii[k];
    }
    vkUpdateDescriptorSets(dev_, 8, w, 0, nullptr);
}

bool HighlightRecovery::prepare(int width, int height) {
    if (!dev_) return fail("not created");
    if (width == w_ && height == h_ && pyr_.image) return true;
    vkQueueWaitIdle(queue_);
    release();
    if (width < 4 || height < 4) return fail("image too small");

    gridW_ = ((width + 7) / 8 + kGridAlign - 1) / kGridAlign * kGridAlign;
    gridH_ = ((height + 7) / 8 + kGridAlign - 1) / kGridAlign * kGridAlign;
    int levels = 1;
    while ((std::max(gridW_, gridH_) >> levels) > 0) ++levels;
    levels = std::min(levels, 16);
    tilesX_ = gridW_ / 8;
    tilesY_ = gridH_ / 8;

    VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ic.imageType = VK_IMAGE_TYPE_2D;
    ic.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    ic.extent = {(uint32_t)gridW_, (uint32_t)gridH_, 1};
    ic.mipLevels = (uint32_t)levels;
    ic.arrayLayers = 1;
    ic.samples = VK_SAMPLE_COUNT_1_BIT;
    ic.tiling = VK_IMAGE_TILING_OPTIMAL;
    ic.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ic.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(dev_, &ic, nullptr, &pyr_.image) != VK_SUCCESS) return fail("pyramid image");
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(dev_, pyr_.image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    int type = memType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0) return fail("no memory for the pyramid");
    ai.memoryTypeIndex = (uint32_t)type;
    if (vkAllocateMemory(dev_, &ai, nullptr, &pyr_.mem) != VK_SUCCESS) return fail("pyramid memory");
    vkBindImageMemory(dev_, pyr_.image, pyr_.mem, 0);
    pyr_.levels = levels;
    VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vc.image = pyr_.image;
    vc.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vc.format = ic.format;
    vc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, (uint32_t)levels, 0, 1};
    if (vkCreateImageView(dev_, &vc, nullptr, &pyr_.all) != VK_SUCCESS) return fail("pyramid view");
    for (int k = 0; k < levels; ++k) {
        vc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)k, 1, 0, 1};
        if (vkCreateImageView(dev_, &vc, nullptr, &pyr_.level[k]) != VK_SUCCESS) return fail("pyramid level view");
    }

    // Color image: one texel per level 0 texel.
    {
        VkImageCreateInfo cc = ic;
        cc.mipLevels = 1;
        if (vkCreateImage(dev_, &cc, nullptr, &color_.image) != VK_SUCCESS) return fail("color image");
        vkGetImageMemoryRequirements(dev_, color_.image, &req);
        ai.allocationSize = req.size;
        type = memType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type < 0) return fail("no memory for the color image");
        ai.memoryTypeIndex = (uint32_t)type;
        if (vkAllocateMemory(dev_, &ai, nullptr, &color_.mem) != VK_SUCCESS) return fail("color memory");
        vkBindImageMemory(dev_, color_.image, color_.mem, 0);
        color_.levels = 1;
        VkImageViewCreateInfo cv = vc;
        cv.image = color_.image;
        cv.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vkCreateImageView(dev_, &cv, nullptr, &color_.all) != VK_SUCCESS) return fail("color view");
    }

    // Tile list: dispatch arguments (x, y, z, unused) followed by tile ids.
    tiles_.size = 16 + 4 * (VkDeviceSize)tilesX_ * tilesY_;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = tiles_.size;
    bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vkCreateBuffer(dev_, &bi, nullptr, &tiles_.buf) != VK_SUCCESS) return fail("tile buffer");
    vkGetBufferMemoryRequirements(dev_, tiles_.buf, &req);
    type = memType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0) return fail("no memory for the tile list");
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = (uint32_t)type;
    if (vkAllocateMemory(dev_, &ai, nullptr, &tiles_.mem) != VK_SUCCESS) return fail("tile memory");
    vkBindBufferMemory(dev_, tiles_.buf, tiles_.mem, 0);

    // The pyramid stays in GENERAL layout for good.
    {
        VkCommandPool cp;
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.queueFamilyIndex = qf_;
        pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        if (vkCreateCommandPool(dev_, &pci, nullptr, &cp) != VK_SUCCESS) return fail("command pool");
        VkCommandBuffer cb;
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = cp;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        vkAllocateCommandBuffers(dev_, &cai, &cb);
        VkCommandBufferBeginInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cb, &cbi);
        VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ib.image = pyr_.image;
        ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, (uint32_t)levels, 0, 1};
        ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        VkImageMemoryBarrier ibs[2] = {ib, ib};
        ibs[1].image = color_.image;
        ibs[1].subresourceRange.levelCount = 1;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr,
                             0, nullptr, 2, ibs);
        vkEndCommandBuffer(cb);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cb;
        VkResult r = vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE);
        vkQueueWaitIdle(queue_);
        vkDestroyCommandPool(dev_, cp, nullptr);
        if (r != VK_SUCCESS) return fail("pyramid initialization");
    }

    // Sets of the pyramid passes, which use no CFA: their buffer bindings
    // still get a valid buffer.
    auto pyramidSet = [&](int first, VkDescriptorSet& set) {
        VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        da.descriptorPool = pool_;
        da.descriptorSetCount = 1;
        da.pSetLayouts = &setLayout_;
        if (vkAllocateDescriptorSets(dev_, &da, &set) != VK_SUCCESS) return false;
        writePyramid(set, first);
        VkDescriptorBufferInfo tb{tiles_.buf, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w[7]{};
        const uint32_t bufBindings[7] = {0, 1, 8, 9, 10, 11, 12};
        for (int k = 0; k < 7; ++k) {
            w[k] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w[k].dstSet = set;
            w[k].dstBinding = bufBindings[k];
            w[k].descriptorCount = 1;
            w[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w[k].pBufferInfo = &tb;
        }
        vkUpdateDescriptorSets(dev_, 7, w, 0, nullptr);
        return true;
    };
    // Levels 1 and 2 come from level 0 with the frame's set; 3 and 4 from 2.
    if (!pyramidSet(2, reduceSet_)) return fail("descriptor sets");
    // Pull sets: from level 4 upward, four levels per dispatch.
    for (int src = 4; src + 1 < levels && pullCount_ < 4; src += 4) {
        if (!pyramidSet(src, pullSets_[pullCount_])) return fail("descriptor sets");
        ++pullCount_;
    }
    w_ = width;
    h_ = height;
    return true;
}

VkDescriptorSet HighlightRecovery::setFor(VkBuffer cfa, VkDeviceSize offset, VkDeviceSize bytes) {
    for (int i = 0; i < numSets_; ++i)
        if (sets_[i].cfa == cfa && sets_[i].offset == offset && sets_[i].bytes == bytes) return sets_[i].set;
    SetEntry* e;
    if (numSets_ < 8) {
        e = &sets_[numSets_++];
        VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        da.descriptorPool = pool_;
        da.descriptorSetCount = 1;
        da.pSetLayouts = &setLayout_;
        if (vkAllocateDescriptorSets(dev_, &da, &e->set) != VK_SUCCESS) {
            --numSets_;
            return VK_NULL_HANDLE;
        }
    } else {
        e = &sets_[nextSet_];
        nextSet_ = (nextSet_ + 1) % 8;
    }
    e->cfa = cfa;
    e->offset = offset;
    e->bytes = bytes;
    writePyramid(e->set, 0);
    VkDescriptorBufferInfo cb{cfa, offset, bytes};
    VkDescriptorBufferInfo tb{tiles_.buf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[7]{};
    const uint32_t bufBindings[7] = {0, 1, 8, 9, 10, 11, 12};
    for (int k = 0; k < 7; ++k) {
        w[k] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[k].dstSet = e->set;
        w[k].dstBinding = bufBindings[k];
        w[k].descriptorCount = 1;
        w[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w[k].pBufferInfo = k == 1 ? &tb : &cb;
    }
    vkUpdateDescriptorSets(dev_, 7, w, 0, nullptr);
    return e->set;
}

void HighlightRecovery::forget(VkBuffer cfa) {
    for (int i = 0; i < numSets_; ++i)
        if (sets_[i].cfa == cfa) sets_[i].cfa = VK_NULL_HANDLE;
}

void HighlightRecovery::record(VkCommandBuffer cmd, const Frame& f, VkBuffer cfa, VkDeviceSize offset) {
    if (!pyr_.image || f.width != w_ || f.height != h_) return;
    const bool half = f.format != Format::Float32;
    if (half && (w_ % 4 != 0 || offset % 16 != 0)) {
        fail("16 bit formats need a width that is a multiple of 4 and an offset that is a multiple of 16");
        return;
    }
    VkDescriptorSet set = setFor(cfa, offset, (VkDeviceSize)w_ * h_ * (half ? 2 : 4));
    if (!set) return;

    PushConstants pc{};
    pc.size[0] = w_;
    pc.size[1] = h_;
    pc.grid[0] = gridW_;
    pc.grid[1] = gridH_;
    int g = 0;
    for (int k = 0; k < 4; ++k) {
        if (f.cfa[k] == 0) pc.pos[0] = k;
        else if (f.cfa[k] == 2) pc.pos[3] = k;
        else pc.pos[1 + std::min(g++, 1)] = k;
    }
    pc.level[0] = f.clip;
    pc.level[1] = f.clip * kRampStart;
    pc.level[2] = f.clip * kRampEnd;
    pc.level[3] = f.clip * kMaxGain;
    if (f.format == Format::Raw16) // what 16 bits can hold
        for (float b : f.black) pc.level[3] = std::min(pc.level[3], (65535.0f - b) / std::max(f.white - b, 1e-6f));
    // White in camera space has channel ratios 1 / multiplier.
    float n[3], sum = 0;
    for (int c = 0; c < 3; ++c) sum += n[c] = 1.0f / std::max(f.wb[c], 1e-6f);
    for (int c = 0; c < 3; ++c) pc.neutral[c] = n[c] / sum;
    pc.neutral[3] = (float)pyr_.levels;
    pc.misc[0] = f.format == Format::Float16 ? 2
                 : f.format == Format::Raw16 ? 3
                 : (w_ % 4 == 0 && offset % 16 == 0) ? 1
                                                     : 0;
    for (int k = 0; k < 4; ++k) {
        pc.black[k] = f.black[k];
        pc.range[k] = std::max(f.white - f.black[k], 1e-6f);
    }
    pc.conv[0] = 1.0f / std::max(f.clip, 1e-6f);
    pc.misc[3] = debug_;

    // Previous frame's reads and writes of the working memory are done.
    VkMemoryBarrier mb = memBarrier(VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
                                    VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0,
                         nullptr);
    const uint32_t args[4] = {0, 2, 1, 0}; // rebuild: two workgroups per listed tile
    vkCmdUpdateBuffer(cmd, tiles_.buf, 0, sizeof(args), args);
    mb = memBarrier(VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr,
                         0, nullptr);

    auto stamp = [&](uint32_t i) {
        if (prof_) vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, prof_, profFirst_ + i);
    };
    auto computeBarrier = [&](VkAccessFlags dst, VkPipelineStageFlags dstStage) {
        VkMemoryBarrier b = memBarrier(VK_ACCESS_SHADER_WRITE_BIT, dst);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, dstStage, 0, 1, &b, 0, nullptr, 0, nullptr);
    };
    const VkAccessFlags readWrite = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;

    // Two stages: the first rebuilds quads with one clipped channel, the
    // second the rest, from colors that include what the first rebuilt.
    stamp(0);
    for (int stage = 1; stage <= 2; ++stage) {
        pc.misc[2] = stage;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, analyze_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        if (stage == 1) {
            vkCmdDispatch(cmd, (uint32_t)tilesX_, (uint32_t)tilesY_, 1);
            computeBarrier(readWrite | VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT);
            stamp(1);
        } else {
            // Only the listed tiles changed; the other level 0 texels stay.
            vkCmdDispatchIndirect(cmd, tiles_.buf, 0);
            computeBarrier(readWrite, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        }

        // Levels 1, 2 from level 0, then 3, 4 from level 2.
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, reduce_);
        for (int i = 0; i < 2; ++i) {
            const int src = 2 * i;
            pc.misc[1] = src;
            const int dw = std::max(1, gridW_ >> (src + 2)), dh = std::max(1, gridH_ >> (src + 2));
            if (i == 1) vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &reduceSet_, 0, nullptr);
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdDispatch(cmd, (uint32_t)(dw + 7) / 8, (uint32_t)(dh + 7) / 8, 1);
            computeBarrier(readWrite, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        }
        if (pullCount_ > 0) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pull_);
        for (int i = 0; i < pullCount_; ++i) {
            const int src = 4 + 4 * i;
            pc.misc[1] = src;
            pc.misc[2] = std::min(4, pyr_.levels - 1 - src);
            const int sw = std::max(1, gridW_ >> src), sh = std::max(1, gridH_ >> src);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &pullSets_[i], 0, nullptr);
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdDispatch(cmd, (uint32_t)(sw + 15) / 16, (uint32_t)(sh + 15) / 16, 1);
            computeBarrier(readWrite, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        }
        pc.misc[2] = stage;

        // Color of every level 0 texel.
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, chroma_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, (uint32_t)(gridW_ + 7) / 8, (uint32_t)(gridH_ + 7) / 8, 1);
        computeBarrier(readWrite, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rebuild_);
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatchIndirect(cmd, tiles_.buf, 0);
        if (stage == 1) {
            computeBarrier(readWrite, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            stamp(2);
        }
    }
    stamp(3);
}

} // namespace hr
