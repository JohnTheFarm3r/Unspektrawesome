// Renders the small sRGB previews stored inside saved DNG files and shown in the processing queue.
// Matches the CPU reference in DeferredCaptureWriter, which stays in use for remosaiced sensors.
#include "../NativeBindings.h"
#include "../NativeDiagnostics.h"
#include <android/log.h>
#include <jni.h>
#include <sys/system_properties.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <thread>
#include <vector>

namespace {

constexpr int kGammaSize = 65536;

const std::vector<int>& gammaTable() {
    static const std::vector<int> table = [] {
        std::vector<int> values(kGammaSize);
        for (int i = 0; i < kGammaSize; ++i) values[size_t(i)] = int(std::pow(i / 65535.0, 1.0 / 2.2) * 255.0);
        return values;
    }();
    return table;
}

struct HueSatTable {
    const float* values = nullptr;
    int hue = 0;
    int saturation = 0;
    int value = 0;
    bool encoded = false;
};

constexpr double kToProPhoto[9] = {.529337205, .330188454, .140581572, .098361944, .873425969, .028168661, .016873187, .117644399, .865354738};
constexpr double kFromProPhoto[9] = {2.034149267, -.727666256, -.306771900, -.228802244, 1.231806991, -.002927093, -.008557507, -.153274881, 1.161975004};

void applyHueSat(const HueSatTable& table, float* rgb) {
    float pro[3];
    for (int row = 0; row < 3; ++row) {
        pro[row] = std::max(0.f, float(kToProPhoto[row * 3] * rgb[0] + kToProPhoto[row * 3 + 1] * rgb[1] + kToProPhoto[row * 3 + 2] * rgb[2]));
    }
    const float red = pro[0], green = pro[1], blue = pro[2];
    const float v = std::max({red, green, blue});
    const float delta = v - std::min({red, green, blue});
    float h = 0.f;
    if (delta >= 1e-7f) {
        if (v == red) h = (green - blue) / delta;
        else if (v == green) h = 2.f + (blue - red) / delta;
        else h = 4.f + (red - green) / delta;
        h /= 6.f;
    }
    h -= std::floor(h);
    const float s = v > 0.f ? delta / v : 0.f;
    float brightness = table.encoded ? (v <= .0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.f / 2.4f) - .055f) : v;
    const float hp = h * float(table.hue);
    const float sp = std::clamp(s, 0.f, 1.f) * float(table.saturation - 1);
    const float vp = std::clamp(brightness, 0.f, 1.f) * float(table.value - 1);
    const int hl = int(hp), sl = int(sp), vl = int(vp);
    const float hf = hp - float(hl), sf = sp - float(sl), vf = vp - float(vl);
    float hueShift = 0.f, saturationScale = 0.f, valueScale = 0.f;
    for (int corner = 0; corner < 8; ++corner) {
        const bool upperH = corner & 1, upperS = corner & 2, upperV = corner & 4;
        const float contribution = (upperH ? hf : 1.f - hf) * (upperS ? sf : 1.f - sf) * (upperV ? vf : 1.f - vf);
        const int hc = upperH ? (hl + 1) % table.hue : hl;
        const int sc = upperS ? std::min(sl + 1, table.saturation - 1) : sl;
        const int vc = upperV ? std::min(vl + 1, table.value - 1) : vl;
        const size_t entry = size_t(((vc * table.hue + hc) * table.saturation + sc) * 3);
        hueShift += table.values[entry] * contribution;
        saturationScale += table.values[entry + 1] * contribution;
        valueScale += table.values[entry + 2] * contribution;
    }
    h = h + hueShift / 360.f;
    h -= std::floor(h);
    const float saturation = std::clamp(s * saturationScale, 0.f, 1.f);
    brightness *= valueScale;
    if (table.encoded) brightness = brightness <= .04045f ? brightness / 12.92f : std::pow((brightness + .055f) / 1.055f, 2.4f);
    const float chroma = brightness * saturation;
    const float section = h * 6.f;
    const float x = chroma * (1.f - std::fabs(std::fmod(section, 2.f) - 1.f));
    const float offset = brightness - chroma;
    float r, g, b;
    switch (int(section)) {
        case 0: r = chroma; g = x; b = 0.f; break;
        case 1: r = x; g = chroma; b = 0.f; break;
        case 2: r = 0.f; g = chroma; b = x; break;
        case 3: r = 0.f; g = x; b = chroma; break;
        case 4: r = x; g = 0.f; b = chroma; break;
        default: r = chroma; g = 0.f; b = x; break;
    }
    for (int row = 0; row < 3; ++row) {
        rgb[row] = float(kFromProPhoto[row * 3] * (r + offset) + kFromProPhoto[row * 3 + 1] * (g + offset) + kFromProPhoto[row * 3 + 2] * (b + offset));
    }
}

struct Layout {
    const uint8_t* pixels;
    int stride;
    int format;
};

inline int sample(const Layout& layout, int x, int y) {
    const uint8_t* row = layout.pixels + size_t(y) * size_t(layout.stride);
    switch (layout.format) {
        case 1: {
            const uint8_t* base = row + size_t(x / 4) * 5;
            return (base[x % 4] << 2) | ((base[4] >> (x % 4 * 2)) & 3);
        }
        case 2: {
            const uint8_t* base = row + size_t(x / 2) * 3;
            return (base[x % 2] << 4) | ((base[2] >> (x % 2 * 4)) & 15);
        }
        default:
            return row[size_t(x) * 2] | (row[size_t(x) * 2 + 1] << 8);
    }
}

// RAW preview rendering on the DSP, handed from the renderer library through Kotlin.
struct DspPreviewRenderer {
    uint32_t version;
    int (*render)(const uint8_t*, int, const int32_t*, int, const uint8_t*, int, int32_t*, int, int*);
};
constexpr uint32_t kDspPreviewRendererVersion = 1;
constexpr int kDspPreviewDeclined = -6;

struct Preview {
    Layout layout;
    int width;
    int height;
    int left;
    int top;
    jint channels[4];
    // black[4], range[4], gains[3], clip, matrix[9]
    jfloat params[21];
    std::vector<jint> columns;
    std::vector<jint> rows;
    HueSatTable dcp;
};

void renderOnCpu(const Preview& preview, jint* output) {
    const int w = int(preview.columns.size()), h = int(preview.rows.size());
    const float* black = preview.params;
    const float* range = preview.params + 4;
    const float* gains = preview.params + 8;
    const float clip = preview.params[11];
    const float* matrix = preview.params + 12;
    const auto& gamma = gammaTable();
    auto encode = [&gamma](float linear) {
        return gamma[size_t(std::clamp(linear, 0.f, 1.f) * float(kGammaSize - 1) + .5f)];
    };
    auto renderRows = [&](int first, int step) {
        for (int y = first; y < h; y += step) {
            const int sy = preview.top + preview.rows[size_t(y)];
            jint* destination = output + size_t(y) * size_t(w);
            for (int x = 0; x < w; ++x) {
                const int sx = preview.left + preview.columns[size_t(x)];
                float bayer[4];
                for (int index = 0; index < 4; ++index) {
                    const int channel = preview.channels[index];
                    const int value = sample(preview.layout, sx + (index & 1), sy + (index >> 1));
                    bayer[channel] = std::clamp((float(value) - black[channel]) / range[channel], 0.f, 1.f);
                }
                const float rgb[3] = {
                    std::min(bayer[0] * gains[0], clip),
                    std::min((bayer[1] + bayer[2]) * .5f * gains[1], clip),
                    std::min(bayer[3] * gains[2], clip),
                };
                float color[3];
                for (int row = 0; row < 3; ++row) {
                    color[row] = rgb[0] * matrix[row * 3] + rgb[1] * matrix[row * 3 + 1] + rgb[2] * matrix[row * 3 + 2];
                }
                if (preview.dcp.values) applyHueSat(preview.dcp, color);
                destination[x] = jint(0xff000000u | uint32_t(encode(color[0])) << 16 | uint32_t(encode(color[1])) << 8 |
                    uint32_t(encode(color[2])));
            }
        }
    };
    const int threads = std::min(int(std::clamp(std::thread::hardware_concurrency(), 1u, 8u)), h);
    std::vector<std::thread> workers;
    for (int i = 1; i < threads; ++i) workers.emplace_back(renderRows, i, threads);
    renderRows(0, threads);
    for (auto& worker : workers) worker.join();
}

// Renders on the DSP in whole-number arithmetic, within one output level of renderOnCpu. False leaves the
// preview to the CPU: the DSP declined or failed, the profile has a hue and saturation table, which needs
// floating point, or a value is outside what the DSP's arithmetic holds.
bool renderOnDsp(const DspPreviewRenderer& dsp, const Preview& preview, jlong rawBytes, jint* output, int* computeUs) {
    const int w = int(preview.columns.size()), h = int(preview.rows.size());
    if (preview.dcp.values || rawBytes > INT32_MAX || jlong(w) * h > INT32_MAX) return false;
    for (float value : preview.params) if (!std::isfinite(value)) return false;
    const float* black = preview.params;
    const float* range = preview.params + 4;
    const float* gains = preview.params + 8;
    const double clip = preview.params[11];
    const float* matrix = preview.params + 12;
    if (!(clip > 0.0)) return false;
    // Levels are scaled so that 65535 is the clip level.
    const double scale[4] = {gains[0] / clip, 1.0, 1.0, gains[2] / clip};
    const double green = gains[1] / clip;
    if (scale[0] < 1.0 || scale[3] < 1.0 || green < 1.0 || green >= 2048.0) return false;
    std::vector<int32_t> layout{preview.width, preview.height, preview.layout.stride, preview.layout.format, w, h,
        preview.channels[0], preview.channels[1], preview.channels[2], preview.channels[3]};
    layout.reserve(layout.size() + 18 + size_t(w) + size_t(h));
    for (int channel = 0; channel < 4; ++channel) {
        if (!(range[channel] > 0.f)) return false;
        const double gain = 65535.0 * scale[channel] / range[channel];
        const double offset = black[channel] * gain * 16.0;
        if (gain < 1.0 / 16 || gain >= 2048.0 || std::fabs(offset) >= double(1 << 30)) return false;
        layout.push_back(int32_t(std::llround(gain * double(1 << 20))));
        layout.push_back(int32_t(std::llround(offset)));
    }
    layout.push_back(int32_t(std::llround(green * double(1 << 20))));
    for (int row = 0; row < 3; ++row) {
        double sum = 0.0;
        for (int column = 0; column < 3; ++column) sum += std::fabs(matrix[row * 3 + column] * clip);
        if (!(sum <= 7.99)) return false;
        for (int column = 0; column < 3; ++column)
            layout.push_back(int32_t(std::llround(matrix[row * 3 + column] * clip * double(1 << 28))));
    }
    for (jint x : preview.columns) layout.push_back(preview.left + x);
    for (jint y : preview.rows) layout.push_back(preview.top + y);
    // The DSP reads each level's byte as the low half of a halfword, so the table has spare bytes after it.
    static const std::vector<uint8_t> gamma = [] {
        std::vector<uint8_t> bytes(gammaTable().begin(), gammaTable().end());
        bytes.resize(bytes.size() + 64);
        return bytes;
    }();
    const int error = dsp.render(preview.layout.pixels, int(rawBytes), layout.data(), int(layout.size()), gamma.data(),
        int(gamma.size()), output, w * h, computeUs);
    if (error != 0 && error != kDspPreviewDeclined)
        recordNativeDiagnostic(ANDROID_LOG_WARN, "DngPreview", "DSP preview failed (%d); rendering on the CPU", error);
    return error == 0;
}

#if !defined(NDEBUG)
bool debugProperty(const char* name, char expected) {
    char value[PROP_VALUE_MAX]{};
    __system_property_get(name, value);
    return value[0] == expected;
}
#endif

// params: black[4], range[4], gains[3], clip, matrix[9]. dsp: the DSP's preview renderer, or 0.
jboolean Java_com_unspektrawesome_gallery_DngPreviewNative_render(JNIEnv* env, jobject, jobject buffer, jint width, jint height,
    jint stride, jint format, jint left, jint top, jintArray channelArray, jfloatArray paramArray, jintArray columnArray,
    jintArray rowArray, jfloatArray dcpArray, jintArray dcpDimensions, jintArray outputArray, jlong dsp) {
    if (!buffer || !channelArray || !paramArray || !columnArray || !rowArray || !outputArray) return JNI_FALSE;
    if (width <= 0 || height <= 0 || format < 0 || format > 2 || left < 0 || top < 0) return JNI_FALSE;
    const auto* pixels = static_cast<const uint8_t*>(env->GetDirectBufferAddress(buffer));
    const jlong capacity = env->GetDirectBufferCapacity(buffer);
    const jlong rowBytes = format == 1 ? jlong((width + 3) / 4) * 5 : format == 2 ? jlong((width + 1) / 2) * 3 : jlong(width) * 2;
    const jlong rawBytes = jlong(height - 1) * stride + rowBytes;
    if (!pixels || stride < rowBytes || capacity < rawBytes) return JNI_FALSE;
    if (env->GetArrayLength(channelArray) != 4 || env->GetArrayLength(paramArray) != 21) return JNI_FALSE;
    const jsize w = env->GetArrayLength(columnArray);
    const jsize h = env->GetArrayLength(rowArray);
    if (w <= 0 || h <= 0 || env->GetArrayLength(outputArray) != w * h) return JNI_FALSE;

    Preview preview{{pixels, stride, format}, width, height, left, top};
    env->GetIntArrayRegion(channelArray, 0, 4, preview.channels);
    env->GetFloatArrayRegion(paramArray, 0, 21, preview.params);
    preview.columns.resize(static_cast<size_t>(w));
    preview.rows.resize(static_cast<size_t>(h));
    env->GetIntArrayRegion(columnArray, 0, w, preview.columns.data());
    env->GetIntArrayRegion(rowArray, 0, h, preview.rows.data());
    for (int channel : preview.channels) if (channel < 0 || channel > 3) return JNI_FALSE;
    for (jint x : preview.columns) if (x < 0 || left + x + 1 >= width) return JNI_FALSE;
    for (jint y : preview.rows) if (y < 0 || top + y + 1 >= height) return JNI_FALSE;

    std::vector<float> dcpValues;
    if (dcpArray && dcpDimensions) {
        if (env->GetArrayLength(dcpDimensions) != 4) return JNI_FALSE;
        jint dims[4];
        env->GetIntArrayRegion(dcpDimensions, 0, 4, dims);
        if (dims[0] < 1 || dims[1] < 2 || dims[2] < 1) return JNI_FALSE;
        const jlong entries = jlong(dims[0]) * dims[1] * dims[2] * 3;
        if (env->GetArrayLength(dcpArray) != entries) return JNI_FALSE;
        dcpValues.resize(size_t(entries));
        env->GetFloatArrayRegion(dcpArray, 0, jsize(entries), dcpValues.data());
        preview.dcp = {dcpValues.data(), dims[0], dims[1], dims[2], dims[3] != 0};
    }
    if (env->ExceptionCheck()) return JNI_FALSE;

    std::vector<jint> output(size_t(w) * size_t(h));
    const auto* renderer = reinterpret_cast<const DspPreviewRenderer*>(static_cast<intptr_t>(dsp));
    bool onDsp = renderer && renderer->version == kDspPreviewRendererVersion && renderer->render;
#if !defined(NDEBUG)
    // debug.unspektra.dng_preview_dsp=0 keeps previews on the CPU. debug.unspektra.dng_preview_check=1 also
    // renders every DSP preview on the CPU and reports how they differ.
    if (debugProperty("debug.unspektra.dng_preview_dsp", '0')) onDsp = false;
    const auto started = std::chrono::steady_clock::now();
    const auto elapsedMs = [](std::chrono::steady_clock::time_point from) {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
    };
#endif
    int computeUs = 0;
    if (onDsp) onDsp = renderOnDsp(*renderer, preview, rawBytes, output.data(), &computeUs);
    if (!onDsp) renderOnCpu(preview, output.data());
#if !defined(NDEBUG)
    if (onDsp && debugProperty("debug.unspektra.dng_preview_check", '1')) {
        const double dspMs = elapsedMs(started);
        std::vector<jint> reference(output.size());
        const auto cpuStarted = std::chrono::steady_clock::now();
        renderOnCpu(preview, reference.data());
        const double cpuMs = elapsedMs(cpuStarted);
        size_t differing = 0;
        int largest = 0;
        for (size_t i = 0; i < output.size(); ++i) {
            if (output[i] == reference[i]) continue;
            ++differing;
            for (int shift = 0; shift < 24; shift += 8)
                largest = std::max(largest, std::abs(int(output[i] >> shift & 255) - int(reference[i] >> shift & 255)));
        }
        recordNativeDiagnostic(ANDROID_LOG_INFO, "DngPreview",
            "check %dx%d format=%d table=%d: %zu of %zu pixels differ, largest difference %d, dsp_ms=%.1f compute_ms=%.1f cpu_ms=%.1f",
            int(w), int(h), format, preview.dcp.values ? 1 : 0, differing, output.size(), largest, dspMs,
            computeUs / 1000.0, cpuMs);
    }
#endif
    env->SetIntArrayRegion(outputArray, 0, w * h, output.data());
    return env->ExceptionCheck() ? JNI_FALSE : JNI_TRUE;
}

}  // namespace

bool registerDngPreview(JNIEnv* env) {
    const JNINativeMethod methods[] = {
        {"render", "(Ljava/nio/ByteBuffer;IIIIII[I[F[I[I[F[I[IJ)Z", reinterpret_cast<void*>(Java_com_unspektrawesome_gallery_DngPreviewNative_render)},
    };
    return registerNativeMethods(env, "com/unspektrawesome/gallery/DngPreviewNative", methods);
}
