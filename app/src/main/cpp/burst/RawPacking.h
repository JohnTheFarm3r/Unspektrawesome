#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace raw_packing {

// Packed bytes of a row of width samples: 1 RAW10, 2 RAW12.
inline size_t packedRowBytes(int width, int format)
{
    return format == 1 ? size_t(width) / 4 * 5 : size_t(width) / 2 * 3;
}

// Packs rows of two-byte samples as RAW10 or RAW12. Codes above the format's range are clipped highlights and
// are stored as the largest code. width must be a multiple of 4 for RAW10 and of 2 for RAW12.
inline void packRows(const uint8_t* source, size_t stride, uint8_t* output, int width, int rows, int format)
{
    const size_t rowBytes = packedRowBytes(width, format);
    for (int y = 0; y < rows; ++y) {
        const uint8_t* line = source + size_t(y) * stride;
        uint8_t* out = output + size_t(y) * rowBytes;
        if (format == 1) {
            for (int x = 0; x < width; x += 4, out += 5) {
                uint16_t v[4];
                std::memcpy(v, line + size_t(x) * 2, sizeof(v));
                for (auto& value : v) value = std::min<uint16_t>(value, 1023);
                out[0] = uint8_t(v[0] >> 2);
                out[1] = uint8_t(v[1] >> 2);
                out[2] = uint8_t(v[2] >> 2);
                out[3] = uint8_t(v[3] >> 2);
                out[4] = uint8_t((v[0] & 3) | (v[1] & 3) << 2 | (v[2] & 3) << 4 | (v[3] & 3) << 6);
            }
        } else {
            for (int x = 0; x < width; x += 2, out += 3) {
                uint16_t v[2];
                std::memcpy(v, line + size_t(x) * 2, sizeof(v));
                for (auto& value : v) value = std::min<uint16_t>(value, 4095);
                out[0] = uint8_t(v[0] >> 4);
                out[1] = uint8_t(v[1] >> 4);
                out[2] = uint8_t((v[0] & 15) | (v[1] & 15) << 4);
            }
        }
    }
}

}  // namespace raw_packing
