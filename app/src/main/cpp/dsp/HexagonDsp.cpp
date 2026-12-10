#include "HexagonDsp.h"
#include "../NativeBindings.h"
#include "../NativeDiagnostics.h"
#include "../burst/RawPacking.h"

#include <android/hardware_buffer_jni.h>
#include <android/log.h>
#include <jni.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <atomic>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if UNSPEKTRA_HEXAGON_DSP
#include <dlfcn.h>
#include <unistd.h>
#include "unspektra_dsp.h"

namespace {

using HandleOpen = int (*)(const char*, remote_handle64*);
using HandleInvoke = int (*)(remote_handle64, uint32_t, remote_arg*);
using HandleClose = int (*)(remote_handle64);
using SessionControl = int (*)(uint32_t, void*, uint32_t);
using RegisterBuffer = void (*)(void*, int, int);
using RegisterBufferAttr = void (*)(void*, int, int, int);

struct RpcLibrary {
    HandleOpen open = nullptr;
    HandleInvoke invoke = nullptr;
    HandleClose close = nullptr;
    SessionControl control = nullptr;
    RegisterBuffer registerBuffer = nullptr;
    RegisterBufferAttr registerBufferAttr = nullptr;
    void* (*sharedAlloc)(int, uint32_t, int) = nullptr;
    void (*sharedFree)(void*) = nullptr;
    std::string error;
};

// Layout of the platform native_handle_t behind an AHardwareBuffer.
struct NativeHandle {
    int version;
    int numFds;
    int numInts;
    int data[1];
};
using GetNativeHandle = const NativeHandle* (*)(const AHardwareBuffer*);

// The dma-buf behind a hardware buffer, or -1 when the platform does not expose it.
int bufferFd(const AHardwareBuffer* buffer) {
    static const GetNativeHandle getHandle = [] {
        void* library = dlopen("libnativewindow.so", RTLD_NOW | RTLD_LOCAL);
        return library ? reinterpret_cast<GetNativeHandle>(dlsym(library, "AHardwareBuffer_getNativeHandle")) : nullptr;
    }();
    if (buffer == nullptr || getHandle == nullptr) return -1;
    const NativeHandle* handle = getHandle(buffer);
    return handle && handle->numFds > 0 ? handle->data[0] : -1;
}

std::mutex rpcMutex;
RpcLibrary rpc;
std::string libraryDirectory;

// A camera plane is shared with the DSP through its SMMU for the length of a call. Calls on different threads
// read one plane at the same time, and the RPC library matches a call's memory to the first registration that
// holds its start. So a plane keeps one registration, reaching to the end of its last page, until the last of
// its calls ends.
class SharedPlane {
public:
    SharedPlane(const uint8_t* memory, int bytes, int fd, int attributes = 0) {
        if (memory == nullptr || bytes <= 0 || fd < 0 || rpc.registerBuffer == nullptr) return;
        static const auto page = static_cast<uintptr_t>(sysconf(_SC_PAGESIZE));
        const auto start = reinterpret_cast<uintptr_t>(memory);
        const uintptr_t reach = (start + static_cast<uintptr_t>(bytes) + page - 1) / page * page - start;
        const int length = static_cast<int>(std::min<uintptr_t>(reach, INT32_MAX));
        std::unique_lock lock(mutex_);
        // A longer call waits for the shorter ones on its plane; lengths differ only by the last row's padding.
        const bool fits = changed_.wait_for(lock, std::chrono::milliseconds(50), [&] {
            const auto found = planes_.find(memory);
            return found == planes_.end() || found->second.length >= length;
        });
        if (!fits) return;
        Use& use = planes_[memory];
        if (use.calls++ == 0) {
            use.length = length;
            use.attributes = attributes != 0 && rpc.registerBufferAttr != nullptr;
            auto* address = const_cast<uint8_t*>(memory);
            if (use.attributes) rpc.registerBufferAttr(address, length, fd, attributes);
            else rpc.registerBuffer(address, length, fd);
        }
        memory_ = memory;
    }
    ~SharedPlane() {
        if (memory_ == nullptr) return;
        std::lock_guard lock(mutex_);
        const auto found = planes_.find(memory_);
        if (--found->second.calls > 0) return;
        auto* address = const_cast<uint8_t*>(memory_);
        if (found->second.attributes) rpc.registerBufferAttr(address, found->second.length, -1, 0);
        else rpc.registerBuffer(address, found->second.length, -1);
        planes_.erase(found);
        changed_.notify_all();
    }
    SharedPlane(const SharedPlane&) = delete;
    SharedPlane& operator=(const SharedPlane&) = delete;
    bool shared() const { return memory_ != nullptr; }

private:
    struct Use {
        int calls = 0;
        int length = 0;
        bool attributes = false;
    };
    static inline std::mutex mutex_;
    static inline std::condition_variable changed_;
    static inline std::unordered_map<const uint8_t*, Use> planes_;
    const uint8_t* memory_ = nullptr;
};
bool rpcLoaded = false;

// Session shared by the self test, the renderer and burst coding. Calls hold sessionMutex shared so they
// run side by side; opening or replacing the session holds it exclusively. The flags below are read
// without it so a busy or stuck DSP call never blocks the renderer's availability check.
std::shared_mutex sessionMutex;
remote_handle64 session = 0;
std::string sessionError;
std::atomic<bool> sessionReady{false};
// Set when a session must be replaced: after repeated failures or a stuck call.
std::atomic<bool> sessionLost{false};
// Set when a stuck call could not be ended; the DSP stays unused until the app restarts.
std::atomic<bool> sessionStuck{false};
std::atomic<uint32_t> sessionGeneration{0};
bool sessionOpened = false;
std::chrono::steady_clock::time_point lastOpenAttempt{};
// After this many failed opens in a row the DSP stays off until the app restarts.
constexpr int kMaxFailedOpens = 5;
int failedOpens = 0;

// The DSP reads its library through the app process, so the search path must be set
// before the RPC library initializes.
const RpcLibrary& loadRpc() {
    std::lock_guard lock(rpcMutex);
    if (rpcLoaded) return rpc;
    if (libraryDirectory.empty()) {
        rpc.error = "DSP library directory not configured";
        return rpc;
    }
    rpcLoaded = true;
    const std::string searchPath = libraryDirectory + ";/vendor/lib/rfsa/adsp;/vendor/dsp/cdsp;/vendor/dsp;/dsp";
    setenv("ADSP_LIBRARY_PATH", searchPath.c_str(), 1);
    void* library = dlopen("libcdsprpc.so", RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr) {
        const char* reason = dlerror();
        rpc.error = std::string("libcdsprpc.so unavailable: ") + (reason ? reason : "unknown");
        return rpc;
    }
    rpc.open = reinterpret_cast<HandleOpen>(dlsym(library, "remote_handle64_open"));
    rpc.invoke = reinterpret_cast<HandleInvoke>(dlsym(library, "remote_handle64_invoke"));
    rpc.close = reinterpret_cast<HandleClose>(dlsym(library, "remote_handle64_close"));
    rpc.control = reinterpret_cast<SessionControl>(dlsym(library, "remote_session_control"));
    rpc.registerBuffer = reinterpret_cast<RegisterBuffer>(dlsym(library, "remote_register_buf"));
    rpc.registerBufferAttr = reinterpret_cast<RegisterBufferAttr>(dlsym(library, "remote_register_buf_attr"));
    rpc.sharedAlloc = reinterpret_cast<void* (*)(int, uint32_t, int)>(dlsym(library, "rpcmem_alloc"));
    rpc.sharedFree = reinterpret_cast<void (*)(void*)>(dlsym(library, "rpcmem_free"));
    if (!rpc.open || !rpc.invoke || !rpc.close || !rpc.control) rpc.error = "libcdsprpc.so is missing RPC entry points";
    return rpc;
}

std::string hex(int value) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%x", static_cast<unsigned>(value));
    return text;
}

// Returns the open session, or 0 with sessionError set. Caller holds sessionMutex.
remote_handle64 openSession() {
    if (sessionLost.exchange(false) && session) {
        // The old session is closed before a new one is opened, as the RPC library requires.
        unspektra_dsp_close(session);
        session = 0;
        sessionReady = false;
    }
    if (session) return session;
    // A failed or replaced session is reopened at most every two seconds.
    const auto now = std::chrono::steady_clock::now();
    if (lastOpenAttempt != std::chrono::steady_clock::time_point{} && now - lastOpenAttempt < std::chrono::seconds(2))
        return 0;
    lastOpenAttempt = now;
    const RpcLibrary& library = loadRpc();
    if (!library.error.empty()) {
        sessionError = library.error;
        return 0;
    }
    remote_rpc_control_unsigned_module unsignedModule{CDSP_DOMAIN_ID, 1};
    int error = library.control(DSPRPC_CONTROL_UNSIGNED_MODULE, &unsignedModule, sizeof(unsignedModule));
    if (error != 0 && !sessionOpened) {
        sessionError = "unsigned session " + hex(error);
        return 0;
    }
    const std::string uri = std::string(unspektra_dsp_URI) + "&_dom=cdsp";
    remote_handle64 handle = 0;
    error = unspektra_dsp_open(uri.c_str(), &handle);
    if (error != 0) {
        sessionError = "open " + hex(error);
        if (++failedOpens >= kMaxFailedOpens) sessionStuck = true;
        return 0;
    }
    failedOpens = 0;
    session = handle;
    sessionOpened = true;
    ++sessionGeneration;
    sessionReady = true;
    return session;
}

std::string selfTest() {
    std::lock_guard lock(sessionMutex);
    const auto openStart = std::chrono::steady_clock::now();
    const bool wasOpen = session != 0;
    const remote_handle64 handle = openSession();
    if (handle == 0) return "unavailable: " + sessionError;
    const double openMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - openStart).count();

    int pong = 0;
    int error = unspektra_dsp_ping(handle, 41, &pong);
    if (error != 0 || pong != 124) return "failed: ping " + hex(error) + " result " + std::to_string(pong);

    constexpr int count = 1 << 20;
    std::vector<uint16_t> input(count), output(count);
    for (int index = 0; index < count; ++index) input[index] = static_cast<uint16_t>(index);
    const auto vectorStart = std::chrono::steady_clock::now();
    error = unspektra_dsp_double16(handle, input.data(), count, output.data(), count);
    const double vectorMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - vectorStart).count();
    if (error != 0) return "failed: vector " + hex(error);
    int mismatches = 0;
    for (int index = 0; index < count; ++index) {
        if (output[index] != static_cast<uint16_t>(input[index] * 2)) ++mismatches;
    }
    if (mismatches != 0) return "failed: vector mismatches " + std::to_string(mismatches);

    char summary[160];
    std::snprintf(summary, sizeof(summary), "ok open=%.1fms%s vector=%d samples in %.2fms", openMs,
        wasOpen ? " (already open)" : "", count, vectorMs);
    return summary;
}

}  // namespace

namespace hexagon {

bool available() {
    if (sessionStuck) return false;
    if (sessionReady && !sessionLost) return true;
    // Opening or replacing the session waits for no running call: a busy DSP just reports unavailable.
    std::unique_lock lock(sessionMutex, std::try_to_lock);
    return lock.owns_lock() && openSession() != 0;
}

void replaceSession() {
    sessionLost = true;
}

void endStuckSession() {
    // Ending the remote process makes a call that never returned come back with an error.
    if (rpc.control) {
        remote_rpc_process_clean_params params{CDSP_DOMAIN_ID};
        rpc.control(FASTRPC_REMOTE_PROCESS_KILL, &params, sizeof(params));
    }
    sessionLost = true;
}

void markStuck() {
    sessionStuck = true;
}

uint32_t generation() {
    return sessionGeneration;
}

}  // namespace hexagon

namespace {
int64_t steadyNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The viewfinder's frame jobs on the DSP right now, and when the last one ended. Frame copies run in the
// gaps between them.
std::atomic<int> viewfinderJobs{0};
std::atomic<int64_t> viewfinderJobEndedNs{0};
struct ViewfinderJob {
    ViewfinderJob() { ++viewfinderJobs; }
    ~ViewfinderJob() {
        viewfinderJobEndedNs = steadyNs();
        --viewfinderJobs;
    }
};

// Waits for a gap in the viewfinder's DSP work: the end of its job for the frame that just arrived, or a
// while without one. False when the DSP stays busy, which leaves the copy to the caller.
bool waitForViewfinderGap() {
    constexpr int64_t kQuietNs = 6'000'000, kLimitNs = 30'000'000;
    const int64_t started = steadyNs();
    for (;;) {
        const int64_t waited = steadyNs() - started;
        if (viewfinderJobs.load() == 0 && (viewfinderJobEndedNs.load() >= started || waited >= kQuietNs)) return true;
        if (waited >= kLimitNs) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

// Runs one call on the open session, opening it first when needed.
template <typename Call>
int withSession(Call call) {
    {
        std::shared_lock shared(sessionMutex);
        if (session && !sessionLost) return call(session);
    }
    std::unique_lock lock(sessionMutex);
    const remote_handle64 handle = openSession();
    return handle ? call(handle) : AEE_ENOSUCH;
}
}  // namespace

namespace hexagon {

int setLevels(const uint16_t* table, int length, int codes) {
    return withSession([&](remote_handle64 handle) { return unspektra_dsp_set_levels(handle, table, length, codes); });
}

int buildCells(const uint8_t* raw, int rawLength, AHardwareBuffer* rawBuffer, const int32_t* layout,
               const float* levels, uint16_t* output, int outputLength, AHardwareBuffer* outputBuffer,
               int* computeMicroseconds, bool* zeroCopy) {
    const ViewfinderJob job;
    return withSession([&](remote_handle64 handle) {
    // Registered buffers are shared with the DSP through its SMMU instead of being copied on every call.
    const SharedPlane plane(raw, rawLength, bufferFd(rawBuffer));
    const int outputFd = rpc.registerBuffer ? bufferFd(outputBuffer) : -1;
    const int outputBytes = outputLength * static_cast<int>(sizeof(uint16_t));
    if (outputFd >= 0) rpc.registerBuffer(output, outputBytes, outputFd);
    const int error = unspektra_dsp_cells(handle, raw, rawLength, layout, 14, levels, 14, output, outputLength,
                                          computeMicroseconds);
    if (outputFd >= 0) rpc.registerBuffer(output, outputBytes, -1);
    if (zeroCopy) *zeroCopy = plane.shared() && outputFd >= 0;
    return error;
    });
}

int meter(const uint8_t* source, int sourceBytes, AHardwareBuffer* sourceBuffer, bool dspWritten, const int32_t* layout,
          int layoutLength, const float* values, int valuesLength, const float* lens, int lensLength, float* result,
          int resultLength, int* computeMicroseconds) {
    return withSession([&](remote_handle64 handle) {
        // A hardware buffer is shared without copies. Memory the DSP wrote itself needs no cache maintenance.
        constexpr int kNoFlush = 32, kNoInvalidate = 64;
        const SharedPlane plane(dspWritten ? nullptr : source, sourceBytes, bufferFd(sourceBuffer));
        const int fd = source && dspWritten && rpc.registerBufferAttr ? bufferFd(sourceBuffer) : -1;
        auto* memory = const_cast<uint8_t*>(source);
        if (fd >= 0) rpc.registerBufferAttr(memory, sourceBytes, fd, kNoFlush | kNoInvalidate);
        const int error = unspektra_dsp_meter(handle, source, sourceBytes, layout, layoutLength, values, valuesLength,
                                              lens, lensLength, result, resultLength, computeMicroseconds);
        if (fd >= 0) rpc.registerBufferAttr(memory, sourceBytes, -1, 0);
        return error;
    });
}

namespace {
// Set while a burst frame is on the DSP. A call that never returns keeps it set, which leaves later
// frames to the CPU.
std::atomic<bool> burstBusy{false};
}  // namespace

int remosaic(const uint8_t* raw, int rawLength, AHardwareBuffer* rawBuffer, const int32_t* layout, int layoutLength,
             const float* levels, int levelsLength, uint16_t* output, int outputValues, AHardwareBuffer* outputBuffer,
             uint8_t* scratch, int scratchBytes, int* computeMicroseconds) {
    // A saved photo's remosaic runs below the viewfinder's priority and is not waited for by frame copies.
    const bool viewfinder = layoutLength <= DspRemosaic::kBackground || layout[DspRemosaic::kBackground] == 0;
    const std::optional<ViewfinderJob> job = viewfinder ? std::optional<ViewfinderJob>(std::in_place) : std::nullopt;
    return withSession([&](remote_handle64 handle) {
        // Both buffers are shared through the DSP's SMMU instead of being copied.
        const SharedPlane plane(raw, rawLength, bufferFd(rawBuffer));
        const int outputFd = rpc.registerBuffer ? bufferFd(outputBuffer) : -1;
        // The scratch memory comes from allocateShared, which the RPC layer passes without copies by itself.
        const int outputBytes = outputValues * static_cast<int>(sizeof(uint16_t));
        if (outputFd >= 0) rpc.registerBuffer(output, outputBytes, outputFd);
        const int error = unspektra_dsp_remosaic(handle, raw, rawLength, layout, layoutLength, levels, levelsLength,
                                                 output, outputValues, scratch, scratchBytes, computeMicroseconds);
        if (outputFd >= 0) rpc.registerBuffer(output, outputBytes, -1);
        return error;
    });
}

int burstEncode(const uint8_t* raw, int rawLength, const int32_t* layout, uint8_t* output, int outputLength,
                int32_t* sizes, int tiles, int* computeMicroseconds) {
    if (burstBusy.exchange(true)) return kBurstBusy;
    if (!available()) {
        burstBusy = false;
        return AEE_ENOSUCH;
    }
    // The call runs on its own thread so a DSP that never answers cannot hold the caller forever. It owns the
    // layout and the sizes, which the caller's are copied from and to.
    struct Call {
        std::mutex mutex;
        std::condition_variable finished;
        bool done = false;
        int error = 0;
        int compute = 0;
        std::array<int32_t, kBurstLayoutLength> layout{};
        std::vector<int32_t> sizes;
    };
    auto call = std::make_shared<Call>();
    std::copy(layout, layout + kBurstLayoutLength, call->layout.begin());
    call->sizes.assign(static_cast<size_t>(tiles), -1);
    std::thread([=] {
        int compute = 0;
        const int error = withSession([&](remote_handle64 handle) {
            return unspektra_dsp_burst_encode(handle, raw, rawLength, call->layout.data(), kBurstLayoutLength, output,
                                              outputLength, call->sizes.data(), tiles, &compute);
        });
        burstBusy = false;
        std::lock_guard lock(call->mutex);
        call->error = error;
        call->compute = compute;
        call->done = true;
        call->finished.notify_all();
    }).detach();
    std::unique_lock lock(call->mutex);
    if (!call->finished.wait_for(lock, std::chrono::seconds(3), [&] { return call->done; })) {
        endStuckSession();
        return kBurstTimedOut;
    }
    std::copy(call->sizes.begin(), call->sizes.end(), sizes);
    if (computeMicroseconds) *computeMicroseconds = call->compute;
    return call->error;
}


// DSP-shareable memory: buffers from the RPC allocator are passed to the DSP without copies.
std::mutex sharedMutex;
std::unordered_set<void*> sharedBuffers;

void* allocateShared(size_t bytes) {
    if (bytes == 0 || bytes > static_cast<size_t>(INT32_MAX) || !available() || !rpc.sharedAlloc || !rpc.sharedFree)
        return nullptr;
    constexpr int kSystemHeap = 25;
    constexpr uint32_t kCached = 1;
    void* memory = rpc.sharedAlloc(kSystemHeap, kCached, static_cast<int>(bytes));
    if (memory) {
        std::lock_guard lock(sharedMutex);
        sharedBuffers.insert(memory);
    }
    return memory;
}

bool releaseShared(void* memory) {
    {
        std::lock_guard lock(sharedMutex);
        if (sharedBuffers.erase(memory) == 0) return false;
    }
    rpc.sharedFree(memory);
    return true;
}

namespace {
// Set while a frame copy is on the DSP; copies arriving meanwhile are left to the caller.
std::atomic<bool> copyBusy{false};
}  // namespace

int copyRows(const uint8_t* source, int sourceLength, AHardwareBuffer* sourceBuffer, const int32_t* layout,
             uint8_t* output, int outputLength, bool whenIdle, int* computeMicroseconds, int layoutLength) {
    if (!available() || (whenIdle && viewfinderJobs.load() > 0) || (layoutLength != 3 && layoutLength != 5))
        return kCopyDeclined;
    {
        std::lock_guard lock(sharedMutex);
        if (!sharedBuffers.contains(output)) return kCopyDeclined;
    }
    // The camera plane is shared through the DSP's SMMU; the output is shared by its allocator.
    const int sourceFd = rpc.registerBuffer ? bufferFd(sourceBuffer) : -1;
    if (sourceFd < 0 || copyBusy.exchange(true)) return kCopyDeclined;
    if (!whenIdle && !waitForViewfinderGap()) {
        copyBusy = false;
        return kCopyDeclined;
    }
    // The job owns what it uses, so a call that never returns cannot touch the caller's stack.
    const std::array<int32_t, 5> rows{layout[0], layout[1], layout[2], layoutLength == 5 ? layout[3] : 0,
                                      layoutLength == 5 ? layout[4] : 0};
    const auto compute = std::make_shared<int>(0);
    const int error = runOnDsp([=] {
        if (const int probe = dspDebugProbe()) return probe;
        return withSession([&](remote_handle64 handle) {
            // The application never writes the camera plane, so none of it waits in the processor's cache to be
            // written out before the DSP reads it.
            constexpr int kNoFlush = 32;
            const SharedPlane plane(source, sourceLength, sourceFd, kNoFlush);
            return unspektra_dsp_copy_rows(handle, source, sourceLength, rows.data(), layoutLength, output, outputLength,
                                           compute.get());
        });
    }, std::chrono::seconds(3), DspWorker::copies());
    copyBusy = false;
    if (computeMicroseconds) *computeMicroseconds = *compute;
    return error;
}

int region(const uint8_t* raw, int rawLength, AHardwareBuffer* rawBuffer, const int32_t* layout, uint16_t* output,
           int outputValues, AHardwareBuffer* outputBuffer, int* computeMicroseconds) {
    if (!available() || rpc.registerBuffer == nullptr) return kRegionDeclined;
    const int rawFd = bufferFd(rawBuffer), outputFd = bufferFd(outputBuffer);
    bool shared;
    {
        std::lock_guard lock(sharedMutex);
        shared = sharedBuffers.contains(const_cast<uint8_t*>(raw));
    }
    if ((rawFd < 0 && !shared) || outputFd < 0) return kRegionDeclined;
    const ViewfinderJob job;
    return withSession([&](remote_handle64 handle) {
        // The application never writes the camera plane, so none of it waits in the processor's cache to be
        // written out before the DSP reads it. The output is shared through the DSP's SMMU.
        constexpr int kNoFlush = 32;
        const SharedPlane plane(rawFd >= 0 ? raw : nullptr, rawLength, rawFd, kNoFlush);
        const int outputBytes = outputValues * static_cast<int>(sizeof(uint16_t));
        rpc.registerBuffer(output, outputBytes, outputFd);
        const int error = unspektra_dsp_region(handle, raw, rawLength, layout, kRegionLayoutLength, output,
                                               outputValues, computeMicroseconds);
        rpc.registerBuffer(output, outputBytes, -1);
        return error;
    });
}

namespace {
// Set while a burst frame is decoded on the DSP; frames arriving meanwhile are left to the caller.
std::atomic<bool> decodeBusy{false};
}  // namespace

int burstDecode(const uint8_t* encoded, int encodedLength, const int32_t* layout, int layoutLength, uint16_t* output,
                int outputValues, int* computeMicroseconds) {
    if (!available()) return kDecodeDeclined;
    bool sharedInput, sharedOutput;
    {
        std::lock_guard lock(sharedMutex);
        sharedInput = sharedBuffers.contains(const_cast<uint8_t*>(encoded));
        sharedOutput = sharedBuffers.contains(output);
    }
    if (!sharedInput || decodeBusy.exchange(true)) return kDecodeDeclined;
    // The job owns what it uses but shared memory, so a call that never returns cannot touch the caller's
    // memory. Samples for memory the DSP does not share are decoded into memory it does and copied over.
    struct Call {
        std::vector<int32_t> layout;
        void* samples = nullptr;
        int compute = 0;
        ~Call() {
            if (samples) releaseShared(samples);
        }
    };
    const auto call = std::make_shared<Call>();
    const size_t bytes = static_cast<size_t>(outputValues) * sizeof(uint16_t);
    if (!sharedOutput) call->samples = allocateShared(bytes);
    if (!sharedOutput && call->samples == nullptr) {
        decodeBusy = false;
        return kDecodeDeclined;
    }
    uint16_t* const samples = sharedOutput ? output : static_cast<uint16_t*>(call->samples);
    call->layout.assign(layout, layout + layoutLength);
    const int error = runOnDsp([=] {
        if (const int probe = dspDebugProbe()) return probe;
        return withSession([&](remote_handle64 handle) {
            return unspektra_dsp_burst_decode(handle, encoded, encodedLength, call->layout.data(), layoutLength, samples,
                                              outputValues, &call->compute);
        });
    }, std::chrono::seconds(5), DspWorker::decodes());
    decodeBusy = false;
    if (error != 0) return error;
    if (!sharedOutput) std::memcpy(output, call->samples, bytes);
    if (computeMicroseconds) *computeMicroseconds = call->compute;
    return 0;
}

namespace {
// Set while panorama features are paired on the DSP; a pairing arriving meanwhile is left to the caller.
std::atomic<bool> matchBusy{false};
// kMatchResult: what the DSP returns for a descriptor, the nearest descriptor of the other frame, its distance,
// the second nearest distance and its descriptor.
constexpr int kMatchValues = 128, kMatchGroup = 256, kMatchBlock = 64, kMatchMost = 4096, kMatchResult = 4;
constexpr int32_t kMatchNone = INT32_MAX;
// Descriptor values of 0 to 1 go to the DSP as whole numbers of 0 to 16384.
constexpr float kMatchScale = 16384.0f;
// The most the squares of a descriptor's whole numbers may sum to. The DSP's sums then fit 32 bits.
constexpr int64_t kMatchEnergy = 282000000;

// A descriptor value as the DSP's whole number, or -1 for a value that is not within 0 to 1.
int matchValue(float value) {
    if (!(value >= 0.0f) || value > 1.001f) return -1;
    return static_cast<int>(value * kMatchScale + 0.5f);
}

// Where the DSP reads value k of before descriptor i: descriptors are in groups of 256, and a group holds each
// value of its descriptors together.
size_t matchPlace(int i, int k) {
    const int group = i / kMatchGroup, block = i % kMatchGroup / kMatchBlock, lane = i % kMatchBlock;
    return (static_cast<size_t>(group * kMatchValues + k) * (kMatchGroup / kMatchBlock) + block) * kMatchBlock + lane;
}

// The squared distance of two descriptors, summed four values at a time as the GPU pairing sums it.
float matchDistance(const float* one, const float* other) {
    float distance = 0.0f;
    for (int k = 0; k < kMatchValues; k += 4) {
        const float d0 = one[k] - other[k], d1 = one[k + 1] - other[k + 1];
        const float d2 = one[k + 2] - other[k + 2], d3 = one[k + 3] - other[k + 3];
        distance += d0 * d0 + d1 * d1 + d2 * d2 + d3 * d3;
    }
    return distance;
}

// How many of the DSP's values differ from the same ranking made here.
int matchDiffering(const int16_t* groups, int beforeCount, const int16_t* rows, int afterCount,
                   const int32_t* nearest) {
    std::vector<int16_t> before(static_cast<size_t>(beforeCount) * kMatchValues);
    for (int i = 0; i < beforeCount; ++i)
        for (int k = 0; k < kMatchValues; ++k) before[static_cast<size_t>(i) * kMatchValues + k] = groups[matchPlace(i, k)];
    struct Entry {
        int32_t winner = -1, best = kMatchNone, second = kMatchNone, runner = -1;
        void keep(int32_t distance, int index) {
            if (distance < best) {
                second = best;
                runner = winner;
                best = distance;
                winner = index;
            } else if (distance < second) {
                second = distance;
                runner = index;
            }
        }
    };
    std::vector<Entry> entries(static_cast<size_t>(afterCount) + beforeCount);
    for (int a = 0; a < afterCount; ++a) {
        const int16_t* one = rows + static_cast<size_t>(a) * kMatchValues;
        for (int b = 0; b < beforeCount; ++b) {
            const int16_t* other = before.data() + static_cast<size_t>(b) * kMatchValues;
            int32_t distance = 0;
            for (int k = 0; k < kMatchValues; ++k) distance += (one[k] - other[k]) * (one[k] - other[k]);
            entries[a].keep(distance, b);
            entries[static_cast<size_t>(afterCount) + b].keep(distance, a);
        }
    }
    int differing = 0;
    for (size_t i = 0; i < entries.size(); ++i) {
        const int32_t* from = nearest + i * kMatchResult;
        differing += entries[i].winner != from[0];
        differing += entries[i].best != from[1];
        differing += entries[i].second != from[2];
        differing += entries[i].runner != from[3];
    }
    return differing;
}
}  // namespace

int matchDescriptors(const float* before, int beforeCount, const float* after, int afterCount, float* nearest,
                     int* computeMicroseconds, int* differing) {
    if (!available() || beforeCount < 1 || afterCount < 1 || beforeCount > kMatchMost || afterCount > kMatchMost ||
        matchBusy.exchange(true))
        return kMatchDeclined;
    // The job owns what it uses, so a call that never returns cannot touch the caller's memory.
    struct Call {
        void* before = nullptr;
        void* after = nullptr;
        std::array<int32_t, 2> layout{};
        std::vector<int32_t> nearest;
        int compute = 0;
        ~Call() {
            if (before) releaseShared(before);
            if (after) releaseShared(after);
        }
    };
    const auto call = std::make_shared<Call>();
    const int groupCount = (beforeCount + kMatchGroup - 1) / kMatchGroup;
    const int beforeValues = groupCount * kMatchGroup * kMatchValues, afterValues = afterCount * kMatchValues;
    call->before = allocateShared(static_cast<size_t>(beforeValues) * sizeof(int16_t));
    call->after = allocateShared(static_cast<size_t>(afterValues) * sizeof(int16_t));
    call->layout = {beforeCount, afterCount};
    call->nearest.resize(static_cast<size_t>(beforeCount + afterCount) * kMatchResult);
    auto* const groups = static_cast<int16_t*>(call->before);
    auto* const rows = static_cast<int16_t*>(call->after);
    bool usable = groups != nullptr && rows != nullptr;
    if (usable) {
        std::memset(groups, 0, static_cast<size_t>(beforeValues) * sizeof(int16_t));
        for (int i = 0; i < beforeCount && usable; ++i) {
            int64_t energy = 0;
            for (int k = 0; k < kMatchValues; ++k) {
                const int value = matchValue(before[static_cast<size_t>(i) * kMatchValues + k]);
                usable = usable && value >= 0;
                groups[matchPlace(i, k)] = static_cast<int16_t>(value);
                energy += static_cast<int64_t>(value) * value;
            }
            usable = usable && energy <= kMatchEnergy;
        }
        for (int i = 0; i < afterCount && usable; ++i) {
            int64_t energy = 0;
            for (int k = 0; k < kMatchValues; ++k) {
                const int value = matchValue(after[static_cast<size_t>(i) * kMatchValues + k]);
                usable = usable && value >= 0;
                rows[static_cast<size_t>(i) * kMatchValues + k] = static_cast<int16_t>(value);
                energy += static_cast<int64_t>(value) * value;
            }
            usable = usable && energy <= kMatchEnergy;
        }
    }
    if (!usable) {
        matchBusy = false;
        return kMatchDeclined;
    }
    const int nearestValues = static_cast<int>(call->nearest.size());
    const int error = runOnDsp([=] {
        if (const int probe = dspDebugProbe()) return probe;
        return withSession([&](remote_handle64 handle) {
            return unspektra_dsp_match(handle, groups, beforeValues, rows, afterValues, call->layout.data(), 2,
                                       call->nearest.data(), nearestValues, &call->compute);
        });
    }, std::chrono::seconds(2), DspWorker::matches());
    matchBusy = false;
    if (error != 0) return error;
    // The DSP ranked whole numbers. The two it ranks first are measured here as the GPU pairing measures them.
    for (int entry = 0; entry < beforeCount + afterCount; ++entry) {
        const bool current = entry < afterCount;
        const float* one = (current ? after : before) + static_cast<size_t>(current ? entry : entry - afterCount) * kMatchValues;
        const float* others = current ? before : after;
        const int count = current ? beforeCount : afterCount;
        const int32_t* from = call->nearest.data() + static_cast<size_t>(entry) * kMatchResult;
        int winner = from[0];
        const int runner = from[3];
        if (winner < 0 || winner >= count || runner < -1 || runner >= count) return kMatchFailed;
        float best = matchDistance(one, others + static_cast<size_t>(winner) * kMatchValues);
        float second = runner < 0 ? 1e20f : matchDistance(one, others + static_cast<size_t>(runner) * kMatchValues);
        if (runner >= 0 && (second < best || (second == best && runner < winner))) {
            std::swap(best, second);
            winner = runner;
        }
        float* to = nearest + static_cast<size_t>(entry) * 4;
        to[0] = static_cast<float>(winner);
        to[1] = best;
        to[2] = second;
        to[3] = 0.0f;
    }
    if (computeMicroseconds) *computeMicroseconds = call->compute;
    if (differing) *differing = matchDiffering(groups, beforeCount, rows, afterCount, call->nearest.data());
    return 0;
}

namespace {
// Set while a RAW preview is on the DSP; previews arriving meanwhile are left to the caller.
std::atomic<bool> previewBusy{false};
// Previews in a row the DSP turned down for want of vector memory for its lookups. After a few it is no
// longer asked.
std::atomic<int> previewRefusals{0};
constexpr int kMaxPreviewRefusals = 3;
}  // namespace

int preview(const uint8_t* raw, int rawLength, const int32_t* layout, int layoutLength, const uint8_t* gamma,
            int gammaLength, int32_t* output, int outputLength, int* computeMicroseconds) {
    if (!available() || previewRefusals.load() >= kMaxPreviewRefusals) return kPreviewDeclined;
    bool shared;
    {
        std::lock_guard lock(sharedMutex);
        shared = sharedBuffers.contains(const_cast<uint8_t*>(raw));
    }
    // A plane the DSP does not share is copied to it, which costs more than rendering a thumbnail.
    constexpr int64_t kPlaneBytesPerPixel = 64;
    if (!shared && outputLength * kPlaneBytesPerPixel < rawLength) return kPreviewDeclined;
    if (previewBusy.exchange(true)) return kPreviewDeclined;
    // The job owns what it uses but a shared plane, so a call that never returns cannot touch the caller's
    // memory. The pixels, and a copy of a plane the DSP does not share, are in memory it does share: the RPC
    // layer's own copies of that much memory take longer than the preview.
    struct Call {
        std::vector<int32_t> layout;
        std::vector<uint8_t> gamma;
        void* plane = nullptr;
        void* output = nullptr;
        int compute = 0;
        ~Call() {
            if (plane) releaseShared(plane);
            if (output) releaseShared(output);
        }
    };
    const auto call = std::make_shared<Call>();
    const size_t outputBytes = static_cast<size_t>(outputLength) * sizeof(int32_t);
    call->output = allocateShared(outputBytes);
    if (!shared) call->plane = allocateShared(static_cast<size_t>(rawLength));
    if (call->output == nullptr || (!shared && call->plane == nullptr)) {
        previewBusy = false;
        return kPreviewDeclined;
    }
    if (call->plane) std::memcpy(call->plane, raw, static_cast<size_t>(rawLength));
    const uint8_t* plane = call->plane ? static_cast<const uint8_t*>(call->plane) : raw;
    call->layout.assign(layout, layout + layoutLength);
    call->gamma.assign(gamma, gamma + gammaLength);
    const int error = runOnDsp([=] {
        if (const int probe = dspDebugProbe()) return probe;
        return withSession([&](remote_handle64 handle) {
            return unspektra_dsp_preview(handle, plane, rawLength, call->layout.data(), layoutLength,
                                         call->gamma.data(), gammaLength, static_cast<int32_t*>(call->output),
                                         outputLength, &call->compute);
        });
    }, std::chrono::seconds(5), DspWorker::previews());
    previewBusy = false;
    if (error == AEE_EUNSUPPORTED || error == AEE_EITEMBUSY) {
        // The DSP has no vector memory to lend, or another program holds it.
        const int refusals = error == AEE_EUNSUPPORTED ? previewRefusals.exchange(kMaxPreviewRefusals) + kMaxPreviewRefusals
                                                       : ++previewRefusals;
        if (refusals >= kMaxPreviewRefusals)
            recordNativeDiagnostic(ANDROID_LOG_INFO, "HexagonDsp",
                                   "RAW previews stay on the CPU: the DSP lends no vector memory (%d)", error);
        return kPreviewDeclined;
    }
    if (error != 0) return error;
    previewRefusals = 0;
    std::memcpy(output, call->output, outputBytes);
    if (computeMicroseconds) *computeMicroseconds = call->compute;
    return 0;
}

namespace {
// What the frame matching calls of one merge keep between them, in memory the DSP shares: the reference
// frame's gray pyramids and the calls' working memory. A call that never returns keeps its own hold on it.
struct AlignMemory {
    void* pyramid = nullptr;
    int pyramidLength = 0;
    void* scratch = nullptr;
    int scratchBytes = 0;
    ~AlignMemory() {
        if (pyramid) releaseShared(pyramid);
        if (scratch) releaseShared(scratch);
    }
};
// What one call owns: its layout and what the DSP reports.
struct AlignCall {
    std::vector<int32_t> layout;
    void* output = nullptr;
    int outputLength = 0;
    int compute = 0;
    ~AlignCall() {
        if (output) releaseShared(output);
    }
};
std::mutex alignMutex;
std::shared_ptr<AlignMemory> alignMemory;
// Set while a frame matching call is on the DSP.
std::atomic<bool> alignBusy{false};
// A whole frame is matched in one call, at a lower priority than the viewfinder's work.
constexpr auto kAlignLimit = std::chrono::seconds(15);

bool sharedWithDsp(const uint8_t* memory) {
    std::lock_guard lock(sharedMutex);
    return sharedBuffers.contains(const_cast<uint8_t*>(memory));
}

std::shared_ptr<AlignCall> alignCall(const int32_t* layout, int layoutLength, int outputLength) {
    auto call = std::make_shared<AlignCall>();
    call->layout.assign(layout, layout + layoutLength);
    call->output = allocateShared(static_cast<size_t>(outputLength) * sizeof(int32_t));
    call->outputLength = outputLength;
    return call->output ? call : nullptr;
}

// Makes a frame matching call, a second time with more working memory when the DSP asks for it.
template <typename Invoke>
int alignOnDsp(const std::shared_ptr<AlignMemory>& memory, const std::shared_ptr<AlignCall>& call, Invoke invoke) {
    return runOnDsp([=] {
        if (const int probe = dspDebugProbe()) return probe;
        for (int attempt = 0; attempt < 2; ++attempt) {
            const int error = withSession([&](remote_handle64 handle) {
                return invoke(handle, static_cast<uint8_t*>(memory->scratch), memory->scratchBytes, &call->compute);
            });
            if (error != 0 || call->compute >= 0) return error;
            // The DSP reports the working memory it needs as a negative time.
            const auto needed = static_cast<size_t>(-static_cast<int64_t>(call->compute));
            if (memory->scratch) releaseShared(memory->scratch);
            memory->scratch = allocateShared(needed);
            memory->scratchBytes = memory->scratch ? static_cast<int>(needed) : 0;
            if (!memory->scratch) break;
        }
        return static_cast<int>(AEE_ENOMEMORY);
    }, kAlignLimit, DspWorker::frames());
}
}  // namespace

int alignReference(const uint8_t* raw, int rawLength, const int32_t* layout, int layoutLength, int pyramidLength,
                   int32_t* tiles, int tilesLength, int* computeMicroseconds) {
    if (!available() || rawLength <= 0 || layoutLength <= 0 || pyramidLength <= 0 || tilesLength <= 0 ||
        !sharedWithDsp(raw))
        return kAlignDeclined;
    if (alignBusy.exchange(true)) return kAlignDeclined;
    const auto memory = std::make_shared<AlignMemory>();
    memory->pyramid = allocateShared(static_cast<size_t>(pyramidLength) * sizeof(uint16_t));
    memory->pyramidLength = pyramidLength;
    const auto call = alignCall(layout, layoutLength, tilesLength);
    if (!memory->pyramid || !call) {
        alignBusy = false;
        return kAlignDeclined;
    }
    const int error = alignOnDsp(memory, call, [=](remote_handle64 handle, uint8_t* scratch, int scratchBytes, int* compute) {
        return unspektra_dsp_align_reference(handle, raw, rawLength, call->layout.data(), layoutLength,
                                             static_cast<uint16_t*>(memory->pyramid), pyramidLength,
                                             static_cast<int32_t*>(call->output), tilesLength, scratch, scratchBytes,
                                             compute);
    });
    alignBusy = false;
    if (error != 0) return error;
    std::memcpy(tiles, call->output, static_cast<size_t>(tilesLength) * sizeof(int32_t));
    if (computeMicroseconds) *computeMicroseconds = call->compute;
    std::lock_guard lock(alignMutex);
    alignMemory = memory;
    return 0;
}

int alignFrame(const uint8_t* raw, int rawLength, const int32_t* layout, int layoutLength, int32_t* matches,
               int matchesLength, int* computeMicroseconds) {
    if (!available() || rawLength <= 0 || layoutLength <= 0 || matchesLength <= 0 || !sharedWithDsp(raw))
        return kAlignDeclined;
    std::shared_ptr<AlignMemory> memory;
    {
        std::lock_guard lock(alignMutex);
        memory = alignMemory;
    }
    if (!memory || alignBusy.exchange(true)) return kAlignDeclined;
    const auto call = alignCall(layout, layoutLength, matchesLength);
    if (!call) {
        alignBusy = false;
        return kAlignDeclined;
    }
    const int error = alignOnDsp(memory, call, [=](remote_handle64 handle, uint8_t* scratch, int scratchBytes, int* compute) {
        return unspektra_dsp_align_frame(handle, raw, rawLength, call->layout.data(), layoutLength,
                                         static_cast<const uint16_t*>(memory->pyramid), memory->pyramidLength,
                                         static_cast<int32_t*>(call->output), matchesLength, scratch, scratchBytes,
                                         compute);
    });
    alignBusy = false;
    if (error != 0) return error;
    std::memcpy(matches, call->output, static_cast<size_t>(matchesLength) * sizeof(int32_t));
    if (computeMicroseconds) *computeMicroseconds = call->compute;
    return 0;
}

void alignRelease() {
    std::lock_guard lock(alignMutex);
    alignMemory.reset();
}
}  // namespace hexagon


// The generated stub calls these; they forward to the vendor RPC library loaded at runtime.
extern "C" int remote_handle64_open(const char* name, remote_handle64* handle) {
    return rpc.open ? rpc.open(name, handle) : AEE_ENOSUCH;
}
extern "C" int remote_handle64_invoke(remote_handle64 handle, uint32_t scalars, remote_arg* arguments) {
    return rpc.invoke ? rpc.invoke(handle, scalars, arguments) : AEE_ENOSUCH;
}
extern "C" int remote_handle64_close(remote_handle64 handle) {
    return rpc.close ? rpc.close(handle) : AEE_ENOSUCH;
}
#else
namespace {
std::string libraryDirectory;
std::string selfTest() { return "unavailable: built without the Hexagon SDK"; }
}  // namespace

namespace hexagon {
bool available() { return false; }
void replaceSession() {}
void endStuckSession() {}
void markStuck() {}
uint32_t generation() { return 0; }
int setLevels(const uint16_t*, int, int) { return -1; }
int buildCells(const uint8_t*, int, AHardwareBuffer*, const int32_t*, const float*, uint16_t*, int, AHardwareBuffer*,
               int*, bool*) { return -1; }
void* allocateShared(size_t) { return nullptr; }
bool releaseShared(void*) { return false; }
int burstEncode(const uint8_t*, int, const int32_t*, uint8_t*, int, int32_t*, int, int*) { return -1; }
int burstDecode(const uint8_t*, int, const int32_t*, int, uint16_t*, int, int*) { return kDecodeDeclined; }
int copyRows(const uint8_t*, int, AHardwareBuffer*, const int32_t*, uint8_t*, int, bool, int*, int) { return kCopyDeclined; }
int region(const uint8_t*, int, AHardwareBuffer*, const int32_t*, uint16_t*, int, AHardwareBuffer*, int*) {
    return kRegionDeclined;
}
int matchDescriptors(const float*, int, const float*, int, float*, int*, int*) { return kMatchDeclined; }
int preview(const uint8_t*, int, const int32_t*, int, const uint8_t*, int, int32_t*, int, int*) { return kPreviewDeclined; }
int alignReference(const uint8_t*, int, const int32_t*, int, int, int32_t*, int, int*) { return kAlignDeclined; }
int alignFrame(const uint8_t*, int, const int32_t*, int, int32_t*, int, int*) { return kAlignDeclined; }
void alignRelease() {}
int remosaic(const uint8_t*, int, AHardwareBuffer*, const int32_t*, int, const float*, int, uint16_t*, int, AHardwareBuffer*,
             uint8_t*, int, int*) { return -1; }
int meter(const uint8_t*, int, AHardwareBuffer*, bool, const int32_t*, int, const float*, int, const float*, int, float*,
          int, int*) { return -1; }
}  // namespace hexagon
#endif

namespace {

std::string javaString(JNIEnv* env, jstring value) {
    const char* text = value ? env->GetStringUTFChars(value, nullptr) : nullptr;
    std::string result = text ? text : "";
    if (text) env->ReleaseStringUTFChars(value, text);
    return result;
}

void Java_com_unspektrawesome_dsp_HexagonDsp_nativeConfigure(JNIEnv* env, jclass, jstring directory) {
#if UNSPEKTRA_HEXAGON_DSP
    std::lock_guard lock(rpcMutex);
    if (!rpcLoaded) libraryDirectory = javaString(env, directory);
#else
    libraryDirectory = javaString(env, directory);
#endif
}

jstring Java_com_unspektrawesome_dsp_HexagonDsp_nativeSelfTest(JNIEnv* env, jclass) {
    const std::string result = selfTest();
    __android_log_print(ANDROID_LOG_INFO, "UnspektraDsp", "self test %s", result.c_str());
    recordNativeDiagnostic(ANDROID_LOG_INFO, "HexagonDsp", "self test %s", result.c_str());
    return env->NewStringUTF(result.c_str());
}

}  // namespace

namespace {
const DspBurstCoder burstCoder{
    kDspBurstCoderVersion,
    [](size_t bytes) { return hexagon::allocateShared(bytes); },
    [](void* memory) { hexagon::releaseShared(memory); },
    [](const uint8_t* raw, int rawLength, const int32_t* layout, uint8_t* output, int outputLength, int32_t* sizes,
       int tiles, int* computeMicroseconds) {
        return hexagon::burstEncode(raw, rawLength, layout, output, outputLength, sizes, tiles, computeMicroseconds);
    },
    [](const uint8_t* encoded, int encodedLength, const int32_t* layout, int layoutLength, uint16_t* output,
       int outputValues, int* computeMicroseconds) {
        return hexagon::burstDecode(encoded, encodedLength, layout, layoutLength, output, outputValues,
                                    computeMicroseconds);
    },
};
}  // namespace

jobject Java_com_unspektrawesome_dsp_HexagonDsp_nativeAllocateShared(JNIEnv* env, jclass, jint bytes) {
    if (bytes <= 0) return nullptr;
    void* memory = hexagon::allocateShared(static_cast<size_t>(bytes));
    if (!memory) return nullptr;
    jobject buffer = env->NewDirectByteBuffer(memory, bytes);
    if (!buffer) hexagon::releaseShared(memory);
    return buffer;
}

void Java_com_unspektrawesome_dsp_HexagonDsp_nativeReleaseShared(JNIEnv* env, jclass, jobject buffer) {
    if (void* memory = buffer ? env->GetDirectBufferAddress(buffer) : nullptr) hexagon::releaseShared(memory);
}

jlong Java_com_unspektrawesome_dsp_HexagonDsp_nativeBurstCoder(JNIEnv*, jclass) {
    return static_cast<jlong>(reinterpret_cast<intptr_t>(&burstCoder));
}

namespace {
const DspPreviewRenderer previewRenderer{kDspPreviewRendererVersion, hexagon::preview};
}  // namespace

jlong Java_com_unspektrawesome_dsp_HexagonDsp_nativePreviewRenderer(JNIEnv*, jclass) {
    return static_cast<jlong>(reinterpret_cast<intptr_t>(&previewRenderer));
}

namespace {
const DspFrameAligner frameAligner{kDspFrameAlignerVersion, hexagon::alignReference, hexagon::alignFrame,
                                   hexagon::alignRelease};
}  // namespace

jlong Java_com_unspektrawesome_dsp_HexagonDsp_nativeFrameAligner(JNIEnv*, jclass) {
    return static_cast<jlong>(reinterpret_cast<intptr_t>(&frameAligner));
}

namespace {
const DspFeatureMatcher featureMatcher{kDspFeatureMatcherVersion, hexagon::kMatchDeclined, hexagon::matchDescriptors};
}  // namespace

jlong Java_com_unspektrawesome_dsp_HexagonDsp_nativeFeatureMatcher(JNIEnv*, jclass) {
    return static_cast<jlong>(reinterpret_cast<intptr_t>(&featureMatcher));
}

// Results of a copy or packing call, matching HexagonDsp.kt.
constexpr jint kRowsCopied = 0;
constexpr jint kRowsLeft = 1;
constexpr jint kRowsMemoryRefused = 2;

// Copies the rows of a camera plane on the DSP. Anything but kRowsCopied leaves the copy to the caller.
jint Java_com_unspektrawesome_dsp_HexagonDsp_nativeCopyRows(JNIEnv* env, jclass, jobject hardwareBuffer,
        jobject source, jobject destination, jint rowBytes, jint rows, jint stride, jboolean whenIdle) {
    if (!hardwareBuffer || !source || !destination || rowBytes <= 0 || rows <= 0 || stride < rowBytes) return kRowsLeft;
#if !defined(NDEBUG)
    char enabled[PROP_VALUE_MAX]{};
    __system_property_get("debug.unspektra.copy_dsp", enabled);
    if (enabled[0] == '0') return kRowsLeft;
#endif
    const auto* input = static_cast<const uint8_t*>(env->GetDirectBufferAddress(source));
    auto* output = static_cast<uint8_t*>(env->GetDirectBufferAddress(destination));
    const int64_t read = static_cast<int64_t>(stride) * (rows - 1) + rowBytes;
    const int64_t written = static_cast<int64_t>(rowBytes) * rows;
    if (!input || !output || read > env->GetDirectBufferCapacity(source) || read > INT32_MAX ||
        written > env->GetDirectBufferCapacity(destination))
        return kRowsLeft;
    const int32_t layout[3] = {rowBytes, rows, stride};
    int computeUs = 0;
    [[maybe_unused]] const auto started = std::chrono::steady_clock::now();
    const int error = hexagon::copyRows(input, static_cast<int>(read), AHardwareBuffer_fromHardwareBuffer(env, hardwareBuffer),
        layout, output, static_cast<int>(written), whenIdle == JNI_TRUE, &computeUs);
    if (error == hexagon::kCopyDeclined) return kRowsLeft;
    if (error != 0) {
        recordNativeDiagnostic(ANDROID_LOG_WARN, "HexagonDsp", "DSP frame copy failed (%d); copying on the CPU", error);
        return dspRefused(error) ? kRowsMemoryRefused : kRowsLeft;
    }
#if !defined(NDEBUG)
    char report[PROP_VALUE_MAX]{};
    __system_property_get("debug.unspektra.copy_perf", report);
    if (report[0] == '1' || report[0] == '2') {
        // debug.unspektra.copy_perf=1 reports every copy; 2 also compares it with the camera plane.
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        int differing = -1;
        for (int y = 0; report[0] == '2' && y < rows; ++y) {
            if (y == 0) differing = 0;
            if (std::memcmp(input + static_cast<size_t>(y) * stride, output + static_cast<size_t>(y) * rowBytes, rowBytes) != 0)
                ++differing;
        }
        recordNativeDiagnostic(ANDROID_LOG_INFO, "CopyDsp", "rows=%d row_bytes=%d stride=%d dsp_ms=%.2f compute_ms=%.2f differing_rows=%d",
            rows, rowBytes, stride, ms, computeUs / 1000.0, differing);
    }
#endif
    return kRowsCopied;
}

jint Java_com_unspektrawesome_dsp_HexagonDsp_nativePackRows(JNIEnv* env, jclass, jobject hardwareBuffer,
        jobject source, jobject destination, jint width, jint rows, jint stride, jint format, jboolean whenIdle) {
    if (!hardwareBuffer || !source || !destination || rows <= 0 || (format != 1 && format != 2) || width <= 0 ||
        width % (format == 1 ? 4 : 2) != 0 || stride < width * 2)
        return kRowsLeft;
#if !defined(NDEBUG)
    char enabled[PROP_VALUE_MAX]{};
    __system_property_get("debug.unspektra.copy_dsp", enabled);
    if (enabled[0] == '0') return kRowsLeft;
#endif
    const auto* input = static_cast<const uint8_t*>(env->GetDirectBufferAddress(source));
    auto* output = static_cast<uint8_t*>(env->GetDirectBufferAddress(destination));
    const int64_t rowBytes = static_cast<int64_t>(raw_packing::packedRowBytes(width, format));
    const int64_t read = static_cast<int64_t>(stride) * (rows - 1) + static_cast<int64_t>(width) * 2;
    const int64_t written = rowBytes * rows;
    if (!input || !output || read > env->GetDirectBufferCapacity(source) || read > INT32_MAX ||
        written > env->GetDirectBufferCapacity(destination) || written > INT32_MAX)
        return kRowsLeft;
    const int32_t layout[5] = {static_cast<int32_t>(rowBytes), rows, stride, format, width};
    int computeUs = 0;
    [[maybe_unused]] const auto started = std::chrono::steady_clock::now();
    const int error = hexagon::copyRows(input, static_cast<int>(read), AHardwareBuffer_fromHardwareBuffer(env, hardwareBuffer),
        layout, output, static_cast<int>(written), whenIdle == JNI_TRUE, &computeUs, 5);
    if (error == hexagon::kCopyDeclined) return kRowsLeft;
    if (error != 0) {
        recordNativeDiagnostic(ANDROID_LOG_WARN, "HexagonDsp", "DSP frame packing failed (%d); packing on the CPU", error);
        return dspRefused(error) ? kRowsMemoryRefused : kRowsLeft;
    }
#if !defined(NDEBUG)
    char report[PROP_VALUE_MAX]{};
    __system_property_get("debug.unspektra.copy_perf", report);
    if (report[0] == '1' || report[0] == '2') {
        // debug.unspektra.copy_perf=2 also compares the packed rows with the CPU packing.
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        int differing = -1;
        if (report[0] == '2') {
            differing = 0;
            std::vector<uint8_t> expected(static_cast<size_t>(rowBytes));
            // Every 61st row and the last one, which keeps the check quick on large frames.
            for (int y = 0; y < rows; y = y + 61 < rows || y == rows - 1 ? y + 61 : rows - 1) {
                raw_packing::packRows(input + static_cast<size_t>(y) * stride, static_cast<size_t>(stride),
                    expected.data(), width, 1, format);
                if (std::memcmp(expected.data(), output + static_cast<size_t>(y) * rowBytes, expected.size()) != 0)
                    ++differing;
            }
        }
        recordNativeDiagnostic(ANDROID_LOG_INFO, "CopyDsp", "pack rows=%d width=%d format=%d dsp_ms=%.2f compute_ms=%.2f differing_rows=%d",
            rows, width, format, ms, computeUs / 1000.0, differing);
    }
#endif
    return kRowsCopied;
}

bool registerHexagonDsp(JNIEnv* environment) {
    const JNINativeMethod methods[] = {
        {"nativeConfigure", "(Ljava/lang/String;)V", reinterpret_cast<void*>(Java_com_unspektrawesome_dsp_HexagonDsp_nativeConfigure)},
        {"nativeSelfTest", "()Ljava/lang/String;", reinterpret_cast<void*>(Java_com_unspektrawesome_dsp_HexagonDsp_nativeSelfTest)},
        {"nativeBurstCoder", "()J", reinterpret_cast<void*>(Java_com_unspektrawesome_dsp_HexagonDsp_nativeBurstCoder)},
        {"nativePreviewRenderer", "()J", reinterpret_cast<void*>(Java_com_unspektrawesome_dsp_HexagonDsp_nativePreviewRenderer)},
        {"nativeFrameAligner", "()J", reinterpret_cast<void*>(Java_com_unspektrawesome_dsp_HexagonDsp_nativeFrameAligner)},
        {"nativeFeatureMatcher", "()J", reinterpret_cast<void*>(Java_com_unspektrawesome_dsp_HexagonDsp_nativeFeatureMatcher)},
        {"nativeAllocateShared", "(I)Ljava/nio/ByteBuffer;", reinterpret_cast<void*>(Java_com_unspektrawesome_dsp_HexagonDsp_nativeAllocateShared)},
        {"nativeReleaseShared", "(Ljava/nio/ByteBuffer;)V", reinterpret_cast<void*>(Java_com_unspektrawesome_dsp_HexagonDsp_nativeReleaseShared)},
        {"nativeCopyRows", "(Landroid/hardware/HardwareBuffer;Ljava/nio/ByteBuffer;Ljava/nio/ByteBuffer;IIIZ)I", reinterpret_cast<void*>(Java_com_unspektrawesome_dsp_HexagonDsp_nativeCopyRows)},
        {"nativePackRows", "(Landroid/hardware/HardwareBuffer;Ljava/nio/ByteBuffer;Ljava/nio/ByteBuffer;IIIIZ)I", reinterpret_cast<void*>(Java_com_unspektrawesome_dsp_HexagonDsp_nativePackRows)},
    };
    return registerNativeMethods(environment, "com/unspektrawesome/dsp/HexagonDsp", methods);
}
