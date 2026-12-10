#pragma once

#include <android/hardware_buffer.h>
#include <android/log.h>
#include <sys/system_properties.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <stdexcept>
#include <string>
#include <vector>

#include "../../hexagon/unspektra_mosaic_reference.h"

namespace hexagon {

// True when the DSP library is bundled and a DSP session can be opened. Opens it on first use.
bool available();
// Closes the session and opens a new one on a later call, after repeated failures.
void replaceSession();
// Ends a DSP call that never returned and replaces the session.
void endStuckSession();
// Turns the DSP off for this app run after a call could not be ended.
void markStuck();
// Changes whenever a new session opens; DSP-side state such as the level table must be sent again.
uint32_t generation();
// Uploads the per-channel sensor-code table used by buildCells.
int setLevels(const uint16_t* table, int length, int codes);
// Builds viewfinder colour cells on the DSP. See unspektra_dsp.idl for the layout and levels order.
// The hardware buffers behind the RAW plane and the output, when given, are shared without copies.
int buildCells(const uint8_t* raw, int rawLength, AHardwareBuffer* rawBuffer, const int32_t* layout,
               const float* levels, uint16_t* output, int outputLength, AHardwareBuffer* outputBuffer,
               int* computeMicroseconds, bool* zeroCopy);
// Memory the DSP reads without copies, or nullptr when the DSP is unavailable. releaseShared returns
// false for memory it did not allocate.
void* allocateShared(size_t bytes);
bool releaseShared(void* memory);
// Losslessly codes a burst frame into tiles on the DSP, identical to the CPU realtime tile codec. The DSP
// takes one frame at a time. layout: width, height, row stride, format, tile width, tile height, slot
// bytes. Returns 0 on success, kBurstBusy when the DSP is already coding a frame, kBurstTimedOut when the
// DSP did not answer in time (output may still be written later and must be abandoned), or another error.
// Exposure metering for the viewfinder; see unspektra_dsp_meter.c for the source, layout and values. A source
// in a hardware buffer is shared without copies; dspWritten skips cache maintenance for memory the DSP wrote.
int meter(const uint8_t* source, int sourceBytes, AHardwareBuffer* sourceBuffer, bool dspWritten, const int32_t* layout,
          int layoutLength, const float* values, int valuesLength, const float* lens, int lensLength, float* result,
          int resultLength, int* computeMicroseconds);
// Quad-Bayer remosaic of a camera RAW plane into 16-bit Bayer sites; see unspektra_dsp_remosaic.c for the
// layout and levels. The hardware buffers behind the plane and the output, when given, are shared without copies.
int remosaic(const uint8_t* raw, int rawLength, AHardwareBuffer* rawBuffer, const int32_t* layout, int layoutLength,
             const float* levels, int levelsLength, uint16_t* output, int outputValues, AHardwareBuffer* outputBuffer,
             uint8_t* scratch, int scratchBytes, int* computeMicroseconds);
constexpr int kBurstTimedOut = -3;
constexpr int kBurstBusy = -4;
// The number of values in a burst frame's layout; see unspektra_dsp_burst.c.
constexpr int kBurstLayoutLength = 10;
int burstEncode(const uint8_t* raw, int rawLength, const int32_t* layout, uint8_t* output, int outputLength,
                int32_t* sizes, int tiles, int* computeMicroseconds);
// Decodes the realtime tiles of a burst frame into 16-bit samples, identical to the CPU decoder, one frame at
// a time; see unspektra_dsp_burst.c for the layout. encoded has to be in memory from allocateShared and
// readable 128 bytes past the last tile. The samples are written straight to output when it is such memory
// too. Returns 0 on success and kDecodeDeclined when the caller has to decode the frame itself.
constexpr int kDecodeDeclined = -8;
int burstDecode(const uint8_t* encoded, int encodedLength, const int32_t* layout, int layoutLength, uint16_t* output,
                int outputValues, int* computeMicroseconds);
// Copies the rows of a camera RAW plane into closely packed rows of memory from allocateShared, one copy at
// a time, in a gap between the viewfinder's frame jobs. layout: row bytes, rows, source row stride. Returns 0
// on success and kCopyDeclined when the caller has to copy the rows itself: another copy is on the DSP, one
// of the buffers is not shared with it, or no gap comes. With whenIdle the copy does not wait for a gap and
// is declined while a viewfinder job runs.
constexpr int kCopyDeclined = -5;
// A layout of five values also gives a format and the samples of a row: rows of two-byte samples are then
// packed as RAW10 (1) or RAW12 (2), with the row bytes of the packed rows.
int copyRows(const uint8_t* source, int sourceLength, AHardwareBuffer* sourceBuffer, const int32_t* layout,
             uint8_t* output, int outputLength, bool whenIdle, int* computeMicroseconds, int layoutLength = 3);
// Copies a region of a camera RAW plane as 16-bit samples for the viewfinder's focus magnifier; see
// unspektra_dsp_copy.c for the layout. The plane is in a hardware buffer or in memory from allocateShared and
// the output in a hardware buffer, so neither is copied on the way. Returns 0 on success and kRegionDeclined
// when the caller has to copy the region itself.
constexpr int kRegionDeclined = -9;
constexpr int kRegionLayoutLength = 12;
int region(const uint8_t* raw, int rawLength, AHardwareBuffer* rawBuffer, const int32_t* layout, uint16_t* output,
           int outputValues, AHardwareBuffer* outputBuffer, int* computeMicroseconds);
// Pairs the feature descriptors of two panorama frames, 128 values of 0 to 1 each. nearest receives four
// values for every after descriptor and then for every before descriptor: the nearest descriptor of the other
// frame, the sum of the squared differences to it and to the second nearest, 1e20 when there is none, and 0.
// The DSP ranks the descriptors in steps of 1/16384 and the two it ranks first are then measured exactly, so
// only descriptors less than about 0.0001 apart in distance can change places. differing, when given,
// receives how many of the DSP's values differ from the same ranking made on the CPU. Returns 0 on success and
// kMatchDeclined when the caller has to pair the descriptors itself.
constexpr int kMatchDeclined = -10;
constexpr int kMatchFailed = -11;
int matchDescriptors(const float* before, int beforeCount, const float* after, int afterCount, float* nearest,
                     int* computeMicroseconds, int* differing);
// Renders the small sRGB preview of a saved RAW photo, one preview at a time, in the time the viewfinder's DSP
// work leaves free; see unspektra_dsp_preview.c for the layout and gamma. A plane in memory from
// allocateShared is read without a copy. Returns 0 on success and kPreviewDeclined when the caller has to
// render it: another preview is on the DSP, or copying the plane to the DSP would cost more than rendering.
constexpr int kPreviewDeclined = -6;
int preview(const uint8_t* raw, int rawLength, const int32_t* layout, int layoutLength, const uint8_t* gamma,
            int gammaLength, int32_t* output, int outputLength, int* computeMicroseconds);
// Matches frames for the multi-frame merge, one call at a time; see unspektra_dsp_align.c for the layout and
// what is reported. alignReference builds the gray pyramids of the reference frame, pyramidLength values of
// them, and keeps them for the alignFrame calls that match the other frames to them, until alignRelease.
// A frame is read without a copy and has to be in memory from allocateShared. Both return 0 on success and
// kAlignDeclined when the caller has to match the frames itself.
constexpr int kAlignDeclined = -7;
int alignReference(const uint8_t* raw, int rawLength, const int32_t* layout, int layoutLength, int pyramidLength,
                   int32_t* tiles, int tilesLength, int* computeMicroseconds);
int alignFrame(const uint8_t* raw, int rawLength, const int32_t* layout, int layoutLength, int32_t* matches,
               int matchesLength, int* computeMicroseconds);
void alignRelease();

}  // namespace hexagon

// Burst coding entry points handed from the renderer library to the burst archive library through Kotlin.
struct DspBurstCoder {
    uint32_t version;
    void* (*allocate)(size_t);
    void (*release)(void*);
    int (*encode)(const uint8_t*, int, const int32_t*, uint8_t*, int, int32_t*, int, int*);
    int (*decode)(const uint8_t*, int, const int32_t*, int, uint16_t*, int, int*);
};
constexpr uint32_t kDspBurstCoderVersion = 3;

// RAW preview rendering handed from the renderer library to the burst archive library through Kotlin.
struct DspPreviewRenderer {
    uint32_t version;
    int (*render)(const uint8_t*, int, const int32_t*, int, const uint8_t*, int, int32_t*, int, int*);
};
constexpr uint32_t kDspPreviewRendererVersion = 1;

// Frame matching for the multi-frame merge, handed from the renderer library to the burst archive library
// through Kotlin.
struct DspFrameAligner {
    uint32_t version;
    int (*reference)(const uint8_t*, int, const int32_t*, int, int, int32_t*, int, int*);
    int (*frame)(const uint8_t*, int, const int32_t*, int, int32_t*, int, int*);
    void (*finish)();
};
constexpr uint32_t kDspFrameAlignerVersion = 1;

// Feature pairing for panoramas, handed from the renderer library to the burst archive library through
// Kotlin. match is hexagon::matchDescriptors and declined what it returns when the caller has to pair.
struct DspFeatureMatcher {
    uint32_t version;
    int declined;
    int (*match)(const float*, int, const float*, int, float*, int*, int*);
};
constexpr uint32_t kDspFeatureMatcherVersion = 1;

// One long-lived thread that makes every background DSP call, so the RPC session always sees the
// same calling thread.
class DspWorker {
public:
    static DspWorker& shared()
    {
        static DspWorker worker;
        return worker;
    }

    // A second thread for work that must not queue ahead of the viewfinder cells.
    static DspWorker& background()
    {
        static DspWorker worker;
        return worker;
    }

    // A third thread for the copies of frames kept in memory.
    static DspWorker& copies()
    {
        static DspWorker worker;
        return worker;
    }

    // A fourth thread for the previews of saved RAW photos, which run for longer than a frame.
    static DspWorker& previews()
    {
        static DspWorker worker;
        return worker;
    }

    // A fifth thread for matching the frames of a multi-frame photo, which runs for longer still.
    static DspWorker& frames()
    {
        static DspWorker worker;
        return worker;
    }

    // A sixth thread for decoding saved burst frames.
    static DspWorker& decodes()
    {
        static DspWorker worker;
        return worker;
    }

    // A seventh thread for the region the viewfinder's focus magnifier shows.
    static DspWorker& regions()
    {
        static DspWorker worker;
        return worker;
    }

    // An eighth thread for pairing the features of panorama frames.
    static DspWorker& matches()
    {
        static DspWorker worker;
        return worker;
    }

    std::future<int> submit(std::function<int()> job)
    {
        std::packaged_task<int()> task(std::move(job));
        std::future<int> result = task.get_future();
        {
            std::lock_guard lock(mutex_);
            jobs_.push_back(std::move(task));
        }
        ready_.notify_one();
        return result;
    }

private:
    DspWorker() : thread_([this] { run(); }) { thread_.detach(); }

    void run()
    {
        for (;;) {
            std::packaged_task<int()> task;
            {
                std::unique_lock lock(mutex_);
                ready_.wait(lock, [this] { return !jobs_.empty(); });
                task = std::move(jobs_.front());
                jobs_.pop_front();
            }
            task();
        }
    }

    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<std::packaged_task<int()>> jobs_;
    std::thread thread_;
};

// Debug probe for testing the fallbacks: debug.unspektra.preview_dsp_fail=1 makes every DSP job report a
// failure, and debug.unspektra.preview_dsp_hang=1 makes every job run far past its time limit.
inline int dspDebugProbe()
{
#if !defined(NDEBUG)
    char fail[PROP_VALUE_MAX]{};
    __system_property_get("debug.unspektra.preview_dsp_fail", fail);
    if (fail[0] == '1') return -1;
    char hang[PROP_VALUE_MAX]{};
    __system_property_get("debug.unspektra.preview_dsp_hang", hang);
    if (hang[0] == '1') std::this_thread::sleep_for(std::chrono::milliseconds(400));
    // debug.unspektra.preview_dsp_delay=N adds N milliseconds to every job, to test frame pipelining.
    char delay[PROP_VALUE_MAX]{};
    __system_property_get("debug.unspektra.preview_dsp_delay", delay);
    if (delay[0]) std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(delay)));
#endif
    return 0;
}

// Every DSP call runs on the shared worker and is waited for here. A normal call takes a fraction of a
// frame; one that takes far longer is ended and the session replaced. If it cannot be ended, the DSP
// is turned off for this app run.
constexpr int kDspTimedOut = -2;

inline int waitForDsp(std::future<int>& pending, std::chrono::milliseconds limit = std::chrono::milliseconds(150))
{
    if (pending.wait_for(limit) != std::future_status::ready) {
        hexagon::endStuckSession();
        if (pending.wait_for(std::chrono::seconds(1)) != std::future_status::ready) {
            hexagon::markStuck();
            pending = {};
            return kDspTimedOut;
        }
        pending.get();
        return kDspTimedOut;
    }
    return pending.get();
}

inline int runOnDsp(std::function<int()> job, std::chrono::milliseconds limit = std::chrono::milliseconds(150),
                    DspWorker& worker = DspWorker::shared())
{
    // A stuck worker would never run the job.
    if (!hexagon::available()) return kDspTimedOut;
    std::future<int> pending = worker.submit(std::move(job));
    return waitForDsp(pending, limit);
}

class DspCellError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// A call turned down for its parameters or its memory, by the DSP or by the RPC layer before it, fails the
// same way on every frame. Its camera layout is given up; restarting the session would change nothing.
inline bool dspRefused(int error)
{
    const auto code = static_cast<uint32_t>(error);
    const uint32_t reason = (code & 0xFFFFFF00u) == 0x80000400u ? code & 0xFFu : code;
    // Bad parameter, unsupported, or memory the DSP may not map (older drivers report the last one).
    return reason == 14u || reason == 20u || reason == 78u;
}

// Viewfinder exposure metering on a background DSP thread, one reading at a time. The first DSP call copies
// what the reading needs from the frame; the caller must keep the source valid until waitGather() returns.
// The rest of the reading runs in the DSP's spare time.
class DspMeter {
public:
    static DspMeter& shared()
    {
        static DspMeter meter;
        return meter;
    }

    struct Source {
        const uint8_t* data = nullptr;
        size_t bytes = 0;
        // Shared with the DSP without copies when given.
        AHardwareBuffer* buffer = nullptr;
        // Written by the DSP itself, so no cache maintenance is needed.
        bool dspWritten = false;
        // Checked after the copy; a reading from a source that changed while it was copied is dropped.
        std::function<bool()> unchanged;
    };

    // Returns false while another reading is running. layout and values follow unspektra_dsp_meter.c.
    bool start(int64_t requestId, Source source, std::vector<int32_t> layout, std::vector<float> values,
               std::vector<float> lens)
    {
        if (!source.data || source.bytes > size_t(INT32_MAX) || !hexagon::available() || running_.exchange(true))
            return false;
        auto gathered = std::make_shared<std::promise<void>>();
        {
            std::lock_guard lock(mutex_);
            gather_ = gathered->get_future().share();
        }
        const auto submitted = std::chrono::steady_clock::now();
        DspWorker::background().submit([this, requestId, source = std::move(source), layout = std::move(layout),
                values = std::move(values), lens = std::move(lens), gathered, submitted]() mutable {
            enum { kPhase = 29 };
            const auto began = std::chrono::steady_clock::now();
            std::vector<float> result(2);
            int gatherMicroseconds = 0, computeMicroseconds = 0;
            layout[kPhase] = 0;
            int error = hexagon::meter(source.data, static_cast<int>(source.bytes), source.buffer, source.dspWritten,
                layout.data(), static_cast<int>(layout.size()), values.data(), static_cast<int>(values.size()),
                lens.data(), static_cast<int>(lens.size()), result.data(), static_cast<int>(result.size()),
                &gatherMicroseconds);
            const bool current = !source.unchanged || source.unchanged();
            const auto copied = std::chrono::steady_clock::now();
            // From here the frame is no longer read.
            gathered->set_value();
            if (error == 0 && current) {
                layout[kPhase] = 1;
                error = hexagon::meter(nullptr, 0, nullptr, false, layout.data(), static_cast<int>(layout.size()),
                    values.data(), static_cast<int>(values.size()), lens.data(), static_cast<int>(lens.size()),
                    result.data(), static_cast<int>(result.size()), &computeMicroseconds);
            }
            computeMicroseconds += gatherMicroseconds;
            if (error != 0 || !current) {
                static std::atomic<int> reported{0};
                if (reported.fetch_add(1) % 100 == 0)
                    __android_log_print(ANDROID_LOG_INFO, "UnspektraDsp",
                        "meter %s: source %d, error %d, %d ms, queued %.1f ms, copy call %.1f ms",
                        current ? "failed" : "outdated", layout[30], error, computeMicroseconds / 1000,
                        std::chrono::duration<double, std::milli>(began - submitted).count(),
                        std::chrono::duration<double, std::milli>(copied - began).count());
            } else {
                std::lock_guard lock(mutex_);
                readingId_ = requestId;
                readingEv_ = result[0];
                readingMs_ = computeMicroseconds / 1000.0;
                gatherMs_ = gatherMicroseconds / 1000.0;
            }
            running_ = false;
            return error;
        });
        return true;
    }

    // Waits until the running reading no longer reads its source.
    void waitGather() noexcept
    {
        std::shared_future<void> gather;
        {
            std::lock_guard lock(mutex_);
            gather = gather_;
        }
        if (!gather.valid()) return;
        // A DSP that stops answering holds one frame for at most this long; later frames do not wait for it, and
        // no new reading starts until it returns.
        const bool finished = gather.wait_for(std::chrono::milliseconds(500)) == std::future_status::ready;
        if (!finished) __android_log_print(ANDROID_LOG_WARN, "UnspektraDsp", "meter copy did not finish in time");
        std::lock_guard lock(mutex_);
        gather_ = {};
    }

    // Takes the newest finished reading, if one is waiting.
    bool take(int64_t& id, float& ev, double& computeMs, double& gatherMs)
    {
        std::lock_guard lock(mutex_);
        if (readingId_ == 0) return false;
        id = readingId_;
        ev = readingEv_;
        computeMs = readingMs_;
        gatherMs = gatherMs_;
        readingId_ = 0;
        return true;
    }

    bool busy() const { return running_; }

private:
    DspMeter() = default;

    std::atomic<bool> running_{false};
    std::mutex mutex_;
    std::shared_future<void> gather_;
    int64_t readingId_ = 0;
    float readingEv_ = 0.0f;
    double readingMs_ = 0.0;
    double gatherMs_ = 0.0;
};

// Builds the same RGBA16F colour cells as the GLES camera bridge, on the Hexagon DSP, from the
// CPU-visible RAW plane. The output buffer is imported by Vulkan in place of the bridge output.
class DspCellBuilder {
public:
    DspCellBuilder() = default;

    // Layouts the DSP builds within a frame's time: packed RAW10 or RAW12, or 16-bit RAW_SENSOR (which
    // carries 10- to 16-bit sensor codes), one cell per 2x2 quad,
    // without hot pixel removal. The DSP writes only the crop and a one-cell border, which is all
    // the readers use, since they stay inside the cells that touch the crop. Other layouts keep the
    // GPU input paths.
    static bool supports(int width, int height, int step, int format, const int32_t* bounds, bool hotPixels)
    {
        const bool whole = bounds[0] == 0 && bounds[1] == 0 && bounds[2] == width && bounds[3] == height;
        const bool quadCrop = ((bounds[0] | bounds[1] | bounds[2] | bounds[3]) & 1) == 0;
        return ((format == 1 && width % 4 == 0) || ((format == 0 || format == 2) && width % 2 == 0)) && step == 2 &&
            !hotPixels &&
            height % 2 == 0 && (whole || quadCrop);
    }

    DspCellBuilder(const DspCellBuilder&) = delete;
    DspCellBuilder& operator=(const DspCellBuilder&) = delete;
    ~DspCellBuilder()
    {
        wait();
        // A meter reading may still be copying these cells.
        DspMeter::shared().waitGather();
        releaseOutput();
    }

    // Starts building the cells and returns the output buffer. Until the layout has been validated
    // the work completes here; afterwards it runs in the background and finish() must be called
    // before the GPU reads the buffer and while the RAW plane is still valid.
    AHardwareBuffer* sample(const uint8_t* plane, size_t availableBytes, AHardwareBuffer* source,
                            int width, int height, int step,
                            int format, int rowStride, int cfa, const float* black, const float* white,
                            const int32_t* bounds, bool hotPixels, float noiseS, float noiseO)
    {
        check(plane != nullptr, "DSP cells need a readable RAW plane");
        check(format >= 0 && format <= 2 && width >= 2 && height >= 2 && step >= 1, "DSP cells layout");
        const size_t rowBytes = format == 1 ? (size_t(width) + 3) / 4 * 5 :
            format == 2 ? (size_t(width) + 1) / 2 * 3 : size_t(width) * 2;
        check(rowStride >= static_cast<int64_t>(rowBytes) &&
            size_t(rowStride) * (height - 1) + rowBytes <= availableBytes, "DSP cells RAW plane bounds");
        const size_t usedBytes = size_t(rowStride) * (height - 1) + rowBytes;
        check(usedBytes <= size_t(INT32_MAX), "DSP cells RAW plane size");

        const int outputWidth = (width + step - 1) / step, outputHeight = (height + step - 1) / step;
        ++*generation_;
        // A meter still copying the cells keeps the buffer alive until it has finished.
        if (outputWidth != width_ || outputHeight != height_) DspMeter::shared().waitGather();
        ensureOutput(outputWidth, outputHeight);
        updateLevels(format, black, white);

        const std::array<int32_t, 14> layout{width, height, rowStride, format, cfa, step,
            bounds[0], bounds[1], bounds[2], bounds[3], hotPixels ? 1 : 0, outputWidth, outputHeight, outputStride_};
        std::array<float, 14> levels{};
        for (int channel = 0; channel < 4; ++channel) {
            levels[channel] = black[channel];
            levels[4 + channel] = white[channel];
            levels[10 + channel] = 1.0f / std::max(white[channel] - black[channel], 1.0f);
        }
        levels[8] = noiseS;
        levels[9] = noiseO;
        const std::array<int, 16> key{width, height, rowStride, format, cfa, step,
            bounds[0], bounds[1], bounds[2], bounds[3], hotPixels ? 1 : 0, outputWidth, outputHeight, outputStride_, 0, 0};
        if (key != validatedKey_) validated_ = false;

        const int outputValues = outputStride_ * outputHeight * 4;
        const auto run = [this, plane, usedBytes, source, layout, levels, outputValues] {
            const auto started = std::chrono::steady_clock::now();
            const int error = hexagon::buildCells(plane, static_cast<int>(usedBytes), source, layout.data(),
                levels.data(), mapped_, outputValues, output_, &computeMicroseconds_, &zeroCopy_);
            dspMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
            if (const int probe = dspDebugProbe()) return probe;
            return error;
        };
        if (validated_) {
            lastRun_ = run;
            pending_ = DspWorker::shared().submit(run);
#if !defined(NDEBUG)
            char check[PROP_VALUE_MAX]{};
            __system_property_get("debug.unspektra.preview_dsp_check", check);
            if (check[0] == '1' && ++checkCounter_ % 30 == 0) {
                checkPlane_ = plane;
                checkLayout_ = {width, height, rowStride, format, cfa, bounds[0], bounds[1], bounds[2], bounds[3]};
            }
#endif
            return output_;
        }
        const int error = runOnDsp(run);
        // A session opened since the table was sent has no table yet and turns the call down for that alone.
        if (dspRefused(error) && tableGeneration_ == hexagon::generation())
            throw DspCellError("the DSP turned the cells down: " + std::to_string(error));
        if (error != 0) throw std::runtime_error("DSP cells failed: " + std::to_string(error));
        if (validate(plane, width, height, step, format, rowStride, cfa, black, white, bounds, hotPixels,
                     noiseS, noiseO, mapped_)) {
            validated_ = true;
            validatedKey_ = key;
        }
        return output_;
    }

    // Waits for background work started by sample(). Throws when the DSP reported an error.
    void finish()
    {
        if (!pending_.valid()) return;
        const auto started = std::chrono::steady_clock::now();
        int error = waitForDsp(pending_);
        waitMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        // An ordinary failure is retried once; a call that had to be ended is not, its session is being replaced.
        if (error != 0 && error != kDspTimedOut && lastRun_) error = runOnDsp(lastRun_);
        if (error != 0)
            throw std::runtime_error("DSP cells failed: " + std::to_string(error));
#if !defined(NDEBUG)
        if (checkPlane_) checkWholeFrame();
#endif
    }

    // Waits for background work without reporting errors, for cleanup paths.
    void wait() noexcept
    {
        if (pending_.valid()) pending_.wait_for(std::chrono::seconds(1));
    }

    // The finished cells as a meter source, with their size and row stride in cells. A reading is dropped when
    // the cells are rebuilt while it copies them.
    bool meterSource(DspMeter::Source& source, int& width, int& height, int& stride) const
    {
        if (!output_ || !mapped_) return false;
        source.data = reinterpret_cast<const uint8_t*>(mapped_);
        source.bytes = size_t(outputStride_) * size_t(height_) * 4u * sizeof(uint16_t);
        source.buffer = output_;
        source.dspWritten = true;
        const uint32_t generation = generation_->load();
        source.unchanged = [counter = generation_, generation] { return counter->load() == generation; };
        width = width_;
        height = height_;
        stride = outputStride_;
        return true;
    }

    double dspMs() const { return dspMs_; }
    double waitMs() const { return waitMs_; }
    double dspComputeMs() const { return computeMicroseconds_ / 1000.0; }
    bool zeroCopy() const { return zeroCopy_; }

private:
    static void check(bool success, const char* operation)
    {
        if (!success) throw std::runtime_error(operation);
    }

    static uint16_t half(float value)
    {
        const __fp16 converted = static_cast<__fp16>(value);
        uint16_t bits = 0;
        std::memcpy(&bits, &converted, sizeof(bits));
        return bits;
    }

    static float fromHalf(uint16_t bits)
    {
        __fp16 value;
        std::memcpy(&value, &bits, sizeof(bits));
        return static_cast<float>(value);
    }

    void releaseOutput()
    {
        if (output_ && mapped_) AHardwareBuffer_unlock(output_, nullptr);
        if (output_) AHardwareBuffer_release(output_);
        output_ = nullptr;
        mapped_ = nullptr;
    }

    // The output stays CPU-mapped for its lifetime: the DSP writes it through the mapping's dma-buf,
    // and the CPU only reads it for validation, so per-frame lock cache maintenance is not needed.
    void ensureOutput(int width, int height)
    {
        if (output_ && width == width_ && height == height_) return;
        wait();
        releaseOutput();
        AHardwareBuffer_Desc description{};
        description.width = static_cast<uint32_t>(width);
        description.height = static_cast<uint32_t>(height);
        description.layers = 1;
        description.format = AHARDWAREBUFFER_FORMAT_R16G16B16A16_FLOAT;
        description.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN |
            AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN;
        check(AHardwareBuffer_allocate(&description, &output_) == 0, "DSP cells output allocation");
        void* mapped = nullptr;
        if (AHardwareBuffer_lock(output_, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN,
                -1, nullptr, &mapped) != 0 || mapped == nullptr) {
            AHardwareBuffer_release(output_);
            output_ = nullptr;
            throw std::runtime_error("DSP cells output lock");
        }
        mapped_ = static_cast<uint16_t*>(mapped);
        AHardwareBuffer_Desc allocated{};
        AHardwareBuffer_describe(output_, &allocated);
        width_ = width;
        height_ = height;
        outputStride_ = static_cast<int>(allocated.stride);
        validated_ = false;
    }

    // Maps every sensor code to its black-subtracted, white-normalized half-float value per channel.
    void updateLevels(int format, const float* black, const float* white)
    {
        const int codes = format == 1 ? 1024 : format == 2 ? 4096 : 65536;
        std::array<float, 8> levels{};
        for (int channel = 0; channel < 4; ++channel) {
            levels[channel] = black[channel];
            levels[4 + channel] = white[channel];
        }
        // A new DSP session starts without the table, so it is sent again after a reconnect.
        if (codes == tableCodes_ && levels == tableLevels_ && tableGeneration_ == hexagon::generation()) return;
        std::vector<uint16_t> table(size_t(codes) * 4);
        for (int channel = 0; channel < 4; ++channel) {
            const float range = std::max(white[channel] - black[channel], 1.0f);
            for (int code = 0; code < codes; ++code)
                table[size_t(channel) * codes + code] = half(std::max(float(code) - black[channel], 0.0f) / range);
        }
        const int error = runOnDsp([&table, codes] {
            return hexagon::setLevels(table.data(), static_cast<int>(table.size()), codes);
        });
        if (error != 0) throw std::runtime_error("DSP cells levels failed: " + std::to_string(error));
        tableCodes_ = codes;
        tableGeneration_ = hexagon::generation();
        table_ = std::move(table);
        tableLevels_ = levels;
    }

#if !defined(NDEBUG)
    // Debug check: recomputes every cell of a supported layout on the CPU and reports rows that differ.
    void checkWholeFrame()
    {
        const uint8_t* plane = checkPlane_;
        checkPlane_ = nullptr;
        const auto [width, height, stride, format, cfa, boundX, boundY, boundWidth, boundHeight] = checkLayout_;
        // Re-lock so the CPU reads what the DSP wrote to memory rather than stale cache lines.
        AHardwareBuffer_unlock(output_, nullptr);
        void* mapped = nullptr;
        if (AHardwareBuffer_lock(output_, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN,
                -1, nullptr, &mapped) != 0 || mapped == nullptr) return;
        mapped_ = static_cast<uint16_t*>(mapped);
        const int redX = cfa & 1, redY = cfa >> 1;
        const int greenX = redY == 0 ? 1 - redX : redX;
        const std::array<int, 4> site{redY * 2 + redX, greenX, 2 + (greenX ^ 1), (redY ^ 1) * 2 + (redX ^ 1)};
        const auto read = [&](const uint8_t* row, int x) -> uint32_t {
            if (format == 1) {
                const uint8_t* group = row + x / 4 * 5;
                return uint32_t(group[x % 4]) * 4 + ((group[4] >> (x % 4 * 2)) & 3);
            }
            const uint8_t* group = row + x / 2 * 3;
            return uint32_t(group[x % 2]) * 16 + ((group[2] >> (x % 2 * 4)) & 15);
        };
        int badRows = 0, firstBad = -1, lastBad = -1;
        std::string sample;
        for (int row = boundY / 2; row < (boundY + boundHeight) / 2; ++row) {
            const uint8_t* top = plane + size_t(row * 2) * stride;
            const uint8_t* bottom = top + stride;
            int badCells = 0;
            for (int column = boundX / 2; column < (boundX + boundWidth) / 2; ++column) {
                const std::array<uint32_t, 4> quad{read(top, column * 2), read(top, column * 2 + 1),
                    read(bottom, column * 2), read(bottom, column * 2 + 1)};
                const uint16_t* cell = mapped_ + (size_t(row) * outputStride_ + column) * 4;
                for (int channel = 0; channel < 4; ++channel)
                    if (cell[channel] != table_[size_t(channel) * tableCodes_ + quad[site[channel]]]) ++badCells;
            }
            if (badCells) {
                if (firstBad < 0) firstBad = row;
                lastBad = row;
                if (badRows < 8) sample += " " + std::to_string(row) + ":" + std::to_string(badCells);
                ++badRows;
            }
        }
        __android_log_print(ANDROID_LOG_INFO, "UnspektraDsp", "frame check: %d of %d cell rows differ (first %d, last %d)%s",
            badRows, height / 2, firstBad, lastBad, sample.c_str());
    }
#endif

    // Recomputes a grid of cells on the CPU and compares them with the DSP output.
    bool validate(const uint8_t* plane, int width, int height, int step, int format, int stride, int cfa,
                  const float* black, const float* white, const int32_t* bounds, bool hotPixels,
                  float noiseS, float noiseO, const uint16_t* output)
    {
        const int redX = cfa & 1, redY = cfa >> 1;
        const int greenX = redY == 0 ? 1 - redX : redX;
        const std::array<int, 4> dx{redX, greenX, greenX ^ 1, redX ^ 1};
        const std::array<int, 4> dy{redY, 0, 1, redY ^ 1};
        const auto read = [&](int x, int y) -> float {
            const uint8_t* raw = plane + size_t(y) * stride;
            if (format == 1) {
                const int group = x / 4 * 5;
                return uint32_t(raw[group + x % 4]) * 4 + ((raw[group + 4] >> (x % 4 * 2)) & 3);
            }
            if (format == 2) {
                const int group = x / 2 * 3;
                return uint32_t(raw[group + x % 2]) * 16 + ((raw[group + 2] >> (x % 2 * 4)) & 15);
            }
            return uint32_t(raw[x * 2]) | (uint32_t(raw[x * 2 + 1]) << 8);
        };
        const auto bounded = [](int p, int start, int length) {
            const int parity = p & 1;
            const int low = start + ((start & 1) ^ parity);
            const int end = start + length - 1;
            return std::clamp(p, low, end - ((end & 1) ^ parity));
        };
        const auto mirror = [](int p, int offset, int start, int length) {
            const int low = start + ((start & 1) ^ (p & 1));
            const int end = start + length - 1;
            const int high = end - ((end & 1) ^ (p & 1));
            return std::clamp(high - std::abs(high - (low + std::abs(p + offset * 2 - low))), low, std::max(low, high));
        };
        std::array<float, 4> low{INFINITY, INFINITY, INFINITY, INFINITY};
        std::array<float, 4> high{};
        // Sample the cells that cover the crop; cells far outside it may be left unwritten.
        const int firstX = std::min(bounds[0] / step, width_ - 1), lastX = std::min((bounds[0] + bounds[2] - 1) / step, width_ - 1);
        const int firstY = std::min(bounds[1] / step, height_ - 1), lastY = std::min((bounds[1] + bounds[3] - 1) / step, height_ - 1);
        for (int iy = 0; iy < 5; ++iy) {
            const int y = firstY + (lastY - firstY) * iy / 4;
            for (int ix = 0; ix < 9; ++ix) {
                const int x = firstX + (lastX - firstX) * ix / 8;
                for (int channel = 0; channel < 4; ++channel) {
                    const int px = bounded(std::min(x * step, (width - 2) & ~1) + dx[channel], bounds[0], bounds[2]);
                    const int py = bounded(std::min(y * step, (height - 2) & ~1) + dy[channel], bounds[1], bounds[3]);
                    float value = read(px, py);
                    const float range = std::max(white[channel] - black[channel], 1.0f);
                    if (hotPixels) {
                        float maximum = 0, minimum = 65535, sum = 0;
                        for (int oy = -1; oy <= 1; ++oy) for (int ox = -1; ox <= 1; ++ox) {
                            if (ox == 0 && oy == 0) continue;
                            const float neighbor = read(mirror(px, ox, bounds[0], bounds[2]), mirror(py, oy, bounds[1], bounds[3]));
                            maximum = std::max(maximum, neighbor);
                            minimum = std::min(minimum, neighbor);
                            sum += neighbor;
                        }
                        const float replacement = (sum - maximum - minimum) / 6.0f;
                        const float signal = std::max(replacement - black[channel], 0.0f) / range;
                        const float margin = std::max(range * 0.002f, 6.0f * std::sqrt(std::max(noiseS * signal + noiseO, 0.0f)) * range);
                        if (value > maximum + margin && value - black[channel] > 2.0f * std::max(maximum - black[channel], 0.0f) + margin)
                            value = std::round(replacement);
                    }
                    const float expected = std::max(value - black[channel], 0.0f) / range;
                    const float actual = fromHalf(output[(size_t(y) * outputStride_ + x) * 4 + channel]);
                    low[channel] = std::min(low[channel], expected);
                    high[channel] = std::max(high[channel], expected);
                    const float tolerance = std::max(2.0f / range, std::abs(expected) * 0.002f);
                    if (!std::isfinite(actual) || std::abs(actual - expected) > tolerance)
                        throw DspCellError("DSP cells differ from RAW plane at " + std::to_string(px) + "," +
                            std::to_string(py) + " channel=" + std::to_string(channel) + " expected=" +
                            std::to_string(expected) + " actual=" + std::to_string(actual));
                }
            }
        }
        // A blank frame cannot establish that the layout is correct.
        for (int channel = 0; channel < 4; ++channel)
            if ((high[channel] - low[channel]) * std::max(white[channel] - black[channel], 1.0f) > 8.0f)
                return true;
        return false;
    }

    AHardwareBuffer* output_ = nullptr;
    uint16_t* mapped_ = nullptr;
    std::future<int> pending_;
    // Counts rebuilds; shared with meter readings, which may outlive the builder.
    std::shared_ptr<std::atomic<uint32_t>> generation_ = std::make_shared<std::atomic<uint32_t>>(0);
    std::function<int()> lastRun_;
    int width_ = 0, height_ = 0, outputStride_ = 0;
    // The DSP session holds one table, shared by every builder.
    static inline int tableCodes_ = 0;
    static inline std::array<float, 8> tableLevels_{};
    static inline std::vector<uint16_t> table_;
    static inline uint32_t tableGeneration_ = 0;
    bool validated_ = false;
    std::array<int, 16> validatedKey_{};
    double dspMs_ = 0.0;
    double waitMs_ = 0.0;
#if !defined(NDEBUG)
    // The frame the debug check recomputes next.
    int checkCounter_ = 0;
    const uint8_t* checkPlane_ = nullptr;
    std::array<int, 9> checkLayout_{};
#endif
    int computeMicroseconds_ = 0;
    bool zeroCopy_ = false;
};

// Quad-Bayer remosaic of a RAW plane on the DSP, for the viewfinder and for saved photos, written into a
// hardware buffer that Vulkan reads as its remosaic output. A saved photo that needs no remosaic can have its
// hot pixels removed the same way. The first frames of every viewfinder layout and every saved photo are
// checked against the CPU reference.
class DspRemosaic {
public:
    // unspektra_dsp_remosaic.c layout and levels.
    enum {
        kSrcW, kSrcH, kStride, kFormat, kCfa, kBlock, kBlockCfa, kPhaseX, kPhaseY, kIdentity, kMode, kOutW, kOutH,
        kBoundX, kBoundY, kBoundW, kBoundH, kCropX, kCropY, kCropW, kCropH, kHot, kBackground, kLayoutSize
    };
    enum { kModeFull = 1, kModePreview = 2, kModeReduced = 3, kModeClean = 4 };
    // The DSP's answer to a layout it cannot remosaic.
    enum { kUnsupported = 20 };
    using Layout = std::array<int32_t, kLayoutSize>;
    using Levels = std::array<float, 10>;

    DspRemosaic() = default;
    DspRemosaic(const DspRemosaic&) = delete;
    DspRemosaic& operator=(const DspRemosaic&) = delete;
    ~DspRemosaic()
    {
        wait();
        releaseOutput();
        if (scratch_) hexagon::releaseShared(scratch_);
    }

    // The output buffer, holding at least bytes. A larger size replaces the buffer.
    AHardwareBuffer* output(size_t bytes)
    {
        if (output_ && bytes <= outputBytes_) return output_;
        wait();
        releaseOutput();
        AHardwareBuffer_Desc description{};
        description.width = static_cast<uint32_t>(bytes);
        description.height = 1;
        description.layers = 1;
        description.format = AHARDWAREBUFFER_FORMAT_BLOB;
        description.usage = AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN |
            AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
        if (AHardwareBuffer_allocate(&description, &output_) != 0) {
            output_ = nullptr;
            throw std::runtime_error("DSP remosaic output allocation");
        }
        void* mapped = nullptr;
        // Kept mapped: the DSP writes through the buffer's memory and the CPU only reads it for checks.
        if (AHardwareBuffer_lock(output_, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN,
                -1, nullptr, &mapped) != 0 || !mapped) {
            AHardwareBuffer_release(output_);
            output_ = nullptr;
            throw std::runtime_error("DSP remosaic output lock");
        }
        mapped_ = static_cast<uint16_t*>(mapped);
        outputBytes_ = bytes;
        return output_;
    }

    // Starts the remosaic of the plane. Until a layout has been checked the work completes here; afterwards it
    // runs in the background and finish() must be called before the GPU reads the output and while the plane
    // is still valid. A layout with kBackground set, for a saved photo, always completes here and is checked:
    // it runs beside the viewfinder's calls instead of ahead of them, and may take as long as a large frame
    // needs. Throws DspCellError when the DSP output differs from the CPU reference.
    void start(const uint8_t* plane, size_t planeBytes, AHardwareBuffer* planeBuffer, const Layout& layout,
               const Levels& levels)
    {
        if (!output_) throw std::runtime_error("DSP remosaic has no output");
        const size_t outputValues = size_t(layout[kOutW]) * size_t(layout[kOutH]);
        if (outputValues * 2 > outputBytes_ || planeBytes > size_t(INT32_MAX)) throw std::runtime_error("DSP remosaic sizes");
        uint16_t* output = mapped_;
        AHardwareBuffer* buffer = output_;
        const auto run = [this, plane, planeBytes, planeBuffer, layout, levels, output, buffer, outputValues] {
            const auto started = std::chrono::steady_clock::now();
            const auto call = [&] {
                return hexagon::remosaic(plane, static_cast<int>(planeBytes), planeBuffer, layout.data(),
                    static_cast<int>(layout.size()), levels.data(), static_cast<int>(levels.size()), output,
                    static_cast<int>(outputValues), buffer, static_cast<uint8_t*>(scratch_),
                    static_cast<int>(scratchBytes_), &computeMicroseconds_);
            };
            int error = call();
            // Working memory comes from here, in memory the DSP can use; the DSP reports what it needs.
            if (error == 0 && computeMicroseconds_ < 0) {
                const size_t needed = size_t(-computeMicroseconds_);
                if (scratch_) hexagon::releaseShared(scratch_);
                scratch_ = hexagon::allocateShared(needed);
                scratchBytes_ = scratch_ ? needed : 0;
                error = scratch_ ? call() : -1;
                if (error == 0 && computeMicroseconds_ < 0) error = -1;
            }
            dspMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
            if (const int probe = dspDebugProbe()) return probe;
            return error;
        };
        const bool background = layout[kBackground] != 0;
        if (!background && std::find(checked_.begin(), checked_.end(), layout) != checked_.end()) {
            lastRun_ = run;
            pending_ = DspWorker::shared().submit(run);
            return;
        }
        // The first run of a layout also sizes the DSP's working memory and is checked, so it may take longer.
        const int error = background ? runOnDsp(run, std::chrono::milliseconds(5000), DspWorker::background())
                                     : runOnDsp(run, std::chrono::milliseconds(2000));
        if (error == kUnsupported) throw DspCellError("the DSP remosaic does not handle these levels");
        if (dspRefused(error)) throw DspCellError("the DSP turned the remosaic down: " + std::to_string(error));
        if (error != 0) throw std::runtime_error("DSP remosaic failed: " + std::to_string(error));
        if (!check(plane, layout, levels, output)) return;
        // Zooming changes the layout every frame; only the recent ones are worth remembering.
        if (checked_.size() >= 64) checked_.erase(checked_.begin());
        checked_.push_back(layout);
    }

    // Waits for the background remosaic. Returns false when it failed; the caller then remosaics on the GPU.
    bool finish() noexcept
    {
        if (!pending_.valid()) return true;
        const auto started = std::chrono::steady_clock::now();
        int error = waitForDsp(pending_);
        waitMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        if (error != 0 && error != kDspTimedOut && lastRun_) error = runOnDsp(lastRun_);
        return error == 0;
    }

    void wait() noexcept
    {
        if (pending_.valid()) pending_.wait_for(std::chrono::seconds(1));
    }

    double dspMs() const { return dspMs_; }
    double dspComputeMs() const { return computeMicroseconds_ / 1000.0; }
    double waitMs() const { return waitMs_; }
    // The finished output, for other DSP work that reads it.
    const uint16_t* data() const { return mapped_; }
    AHardwareBuffer* buffer() const { return output_; }

private:
    void releaseOutput()
    {
        if (output_ && mapped_) AHardwareBuffer_unlock(output_, nullptr);
        if (output_) AHardwareBuffer_release(output_);
        output_ = nullptr;
        mapped_ = nullptr;
        outputBytes_ = 0;
    }

    struct PlaneReader {
        const uint8_t* plane;
        int stride, format;
    };

    static int readPlane(const void* context, int x, int y)
    {
        const auto* reader = static_cast<const PlaneReader*>(context);
        const uint8_t* row = reader->plane + size_t(y) * size_t(reader->stride);
        if (reader->format == 1) {
            const uint8_t* group = row + x / 4 * 5;
            return group[x & 3] * 4 + ((group[4] >> ((x & 3) * 2)) & 3);
        }
        if (reader->format == 2) {
            const uint8_t* group = row + x / 2 * 3;
            return group[x & 1] * 16 + ((group[2] >> ((x & 1) * 4)) & 15);
        }
        return row[x * 2] | (row[x * 2 + 1] << 8);
    }

    static int readHot(const void* context, int x, int y)
    {
        return mosaicHotSite(static_cast<const MosaicHot*>(context), x, y);
    }

    // Recomputes a spread of output sites with the CPU reference. A blank frame cannot confirm the layout, so
    // the check is then repeated on a later frame.
    bool check(const uint8_t* plane, const Layout& l, const Levels& levels, const uint16_t* output) const
    {
        // Re-lock so the CPU reads what the DSP wrote to memory rather than stale cache lines.
        AHardwareBuffer_unlock(output_, nullptr);
        void* mapped = nullptr;
        if (AHardwareBuffer_lock(output_, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN,
                -1, nullptr, &mapped) != 0 || mapped != output)
            throw std::runtime_error("DSP remosaic output lock");
        PlaneReader reader{plane, l[kStride], l[kFormat]};
        MosaicHot hot{};
        hot.block = l[kBlock];
        hot.cfa = l[kCfa];
        hot.blockCfa = l[kBlockCfa];
        hot.phaseX = l[kPhaseX];
        hot.phaseY = l[kPhaseY];
        hot.boundX = l[kBoundX];
        hot.boundY = l[kBoundY];
        hot.boundWidth = l[kBoundW];
        hot.boundHeight = l[kBoundH];
        Mosaic mosaic{};
        mosaic.width = l[kSrcW];
        mosaic.height = l[kSrcH];
        mosaic.cfa = l[kCfa];
        mosaic.block = l[kBlock];
        mosaic.blockCfa = l[kBlockCfa];
        mosaic.phaseX = l[kPhaseX];
        mosaic.phaseY = l[kPhaseY];
        mosaic.identity = l[kIdentity];
        for (int i = 0; i < 4; ++i) {
            mosaic.black[i] = hot.black[i] = levels[i];
            mosaic.white[i] = hot.white[i] = levels[4 + i];
        }
        hot.noiseScale = levels[8];
        hot.noiseOffset = levels[9];
        hot.read = readPlane;
        hot.context = &reader;
        mosaic.read = (l[kHot] & 1) ? readHot : readPlane;
        mosaic.context = (l[kHot] & 1) ? static_cast<const void*>(&hot) : static_cast<const void*>(&reader);
        const int outW = l[kOutW], outH = l[kOutH];
        int low = 65535, high = 0;
        for (int iy = 0; iy < 17; ++iy) {
            for (int ix = 0; ix < 17; ++ix) {
                // Corners, edges and interior, with a neighbouring site each so both Bayer phases are covered.
                for (int odd = 0; odd < 2; ++odd) {
                    const int x = std::min(outW - 1, (outW - 1) * ix / 16 + odd);
                    const int y = std::min(outH - 1, (outH - 1) * iy / 16 + odd);
                    int expected;
                    if (l[kMode] == kModeClean) {
                        expected = (l[kHot] & 1) ? mosaicHotSite(&hot, x, y) : readPlane(&reader, x, y);
                    } else if (l[kMode] == kModeFull) {
                        expected = mosaicSite(&mosaic, x, y);
                    } else if (l[kMode] == kModePreview) {
                        expected = mosaicSite(&mosaic,
                            mosaicPreviewSite(x, l[kCropX], l[kCropW], outW, l[kBoundX], l[kBoundW]),
                            mosaicPreviewSite(y, l[kCropY], l[kCropH], outH, l[kBoundY], l[kBoundH]));
                    } else {
                        expected = int(mosaicEncode(&mosaic, std::min(mosaicReducedSite(x, l[kBlock]), l[kSrcW] - 1),
                            std::min(mosaicReducedSite(y, l[kBlock]), l[kSrcH] - 1), mosaicLevel(x & 1, y & 1, l[kCfa])));
                    }
                    const int actual = output[size_t(y) * size_t(outW) + size_t(x)];
                    if (actual != expected)
                        throw DspCellError("DSP remosaic differs from the reference at " + std::to_string(x) + "," +
                            std::to_string(y) + ": " + std::to_string(actual) + " instead of " + std::to_string(expected));
                    low = std::min(low, expected);
                    high = std::max(high, expected);
                }
            }
        }
        return high - low > 8;
    }

    AHardwareBuffer* output_ = nullptr;
    uint16_t* mapped_ = nullptr;
    size_t outputBytes_ = 0;
    void* scratch_ = nullptr;
    size_t scratchBytes_ = 0;
    std::future<int> pending_;
    std::function<int()> lastRun_;
    std::vector<Layout> checked_;
    int computeMicroseconds_ = 0;
    double dspMs_ = 0.0, waitMs_ = 0.0;
};

// Waits for a frame's DSP job when it leaves render() early, so the DSP never reads a RAW plane after
// the camera image has been returned.
struct DspCellJoin {
    DspCellBuilder* builder = nullptr;
    ~DspCellJoin()
    {
        if (builder) builder->wait();
    }
};
