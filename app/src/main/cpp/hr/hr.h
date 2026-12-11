// Highlight recovery for Bayer raw data on Vulkan 1.1 compute.
//
// Rebuilds the channels that clipped in a highlight from the channels that
// did not, using the color of the surrounding unclipped highlight area. Works
// in place on the linear CFA image (black = 0, white = clip level, before lens
// shading gains and before the demosaic), so values above the clip level come
// out where a channel was clipped. No settings.
//
// Per frame: one read of the image, a small pyramid, and a pass that touches
// only the 64x64 tiles that contain clipped samples. Everything is recorded
// into the caller's command buffer; nothing waits and nothing runs on the CPU.
#pragma once

#include <cstdint>
#include <string>
#ifdef HR_USE_VOLK
#include <volk.h>
#else
#include <vulkan/vulkan.h>
#endif

namespace hr {

class HighlightRecovery {
public:
    // Sample formats of the CFA buffer. The 16 bit ones halve the memory
    // traffic, which bounds the speed on mobile GPUs; they need a width that
    // is a multiple of 4 and an offset that is a multiple of 16.
    enum class Format : uint8_t {
        Float32, // normalized: black 0, white 1
        Float16, // normalized, half float
        Raw16,   // sensor values with black and white below; rebuilt values
                 // above white are stored up to 65535 (16x headroom at 12 bit)
    };

    struct Frame {
        int width = 0, height = 0;   // CFA size in samples
        Format format = Format::Float32;
        // Raw16 only: sensor levels, black per sample of the 2x2 pattern in
        // the order (0,0), (1,0), (0,1), (1,1).
        float black[4] = {0, 0, 0, 0};
        float white = 1;
        uint8_t cfa[4] = {0, 1, 1, 2}; // colors (0 R, 1 G, 2 B) at (0,0), (1,0), (0,1), (1,1)
        float clip = 1.0f;           // level at which the sensor clips, normalized
        float wb[3] = {1, 1, 1};     // white balance multipliers of the frame
    };

    HighlightRecovery() = default;
    ~HighlightRecovery();
    HighlightRecovery(const HighlightRecovery&) = delete;
    HighlightRecovery& operator=(const HighlightRecovery&) = delete;

    // Uses a device owned by the caller. The queue is used once per prepare()
    // to initialize the working images.
    bool create(VkPhysicalDevice phys, VkDevice device, uint32_t queueFamily, VkQueue queue);
    void destroy();

    // Allocates the working memory for a frame size. Waits for the queue.
    bool prepare(int width, int height);

    // Records the recovery of one frame. cfa holds width * height samples of
    // the frame's format at offset (for Float32 a multiple of 16 bytes and a
    // width that is a multiple of 4 keep the fast load path), modified in
    // place. Nothing is recorded when the frame does not fit the rules above. The caller makes the writes to cfa visible to compute
    // shaders before, and synchronizes compute writes before reading it after.
    void record(VkCommandBuffer cmd, const Frame& f, VkBuffer cfa, VkDeviceSize offset);

    // Call before destroying a buffer that was passed to record(): descriptor
    // sets are cached per buffer, and Vulkan may reuse handle values.
    void forget(VkBuffer cfa);

    // Development: write timestamps into pool at first..first+3 (start, after
    // the first analysis, after the first stage, after the second stage) in
    // every record().
    void setProfiler(VkQueryPool pool, uint32_t first) { prof_ = pool; profFirst_ = first; }
    // Development: switches parts of the passes off for timing (bit 0 color
    // propagation, bit 1 writes).
    void setDebug(int flags) { debug_ = flags; }

    const std::string& error() const { return err_; }

private:
    struct Img {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkImageView all = VK_NULL_HANDLE;
        VkImageView level[16] = {};
        int levels = 0;
    };
    struct Buf {
        VkBuffer buf = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
    };
    struct SetEntry {
        VkBuffer cfa = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
        VkDeviceSize bytes = 0;
        VkDescriptorSet set = VK_NULL_HANDLE;
    };

    bool fail(const std::string& m) { err_ = m; return false; }
    int memType(uint32_t bits, VkMemoryPropertyFlags want) const;
    void release();
    VkDescriptorSet setFor(VkBuffer cfa, VkDeviceSize offset, VkDeviceSize bytes);
    void writePyramid(VkDescriptorSet set, int first);

    std::string err_;
    VkPhysicalDevice phys_ = VK_NULL_HANDLE;
    VkDevice dev_ = VK_NULL_HANDLE;
    uint32_t qf_ = 0;
    VkQueue queue_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memProps_{};

    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkPipeline analyze_ = VK_NULL_HANDLE, reduce_ = VK_NULL_HANDLE, pull_ = VK_NULL_HANDLE,
               chroma_ = VK_NULL_HANDLE, rebuild_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;

    int w_ = 0, h_ = 0;
    int gridW_ = 0, gridH_ = 0;  // level 0 of the pyramid, one texel per 8x8 samples
    int tilesX_ = 0, tilesY_ = 0;
    Img pyr_;
    Img color_; // chromaticity and depth per level 0 texel
    Buf tiles_;
    VkDescriptorSet reduceSet_ = VK_NULL_HANDLE;
    VkDescriptorSet pullSets_[4] = {};
    int pullCount_ = 0;
    SetEntry sets_[8] = {};
    int numSets_ = 0, nextSet_ = 0;
    VkQueryPool prof_ = VK_NULL_HANDLE;
    uint32_t profFirst_ = 0;
    int debug_ = 0;
};

} // namespace hr
