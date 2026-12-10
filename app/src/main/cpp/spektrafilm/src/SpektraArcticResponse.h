#pragma once

// Film response for the arctic2026 reflectance recovery LUT.
// Method and data by Andrea Volpato, spektrafilm experimental branch:
// https://github.com/andreavolpato/spektrafilm (GPL-3.0, see assets/licenses/SPEKTRAFILM_LICENSE.txt).
// The LUT stores a reflectance per tc chromaticity, recovered under the scene illuminant.
// The film response relights it with the film's reference illuminant, integrates it against the
// film sensitivity and normalizes each channel so the scene white maps to (1, 1, 1).

#include "SpektraProfileCurves.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace spektrafilm {
namespace arctic {

inline float halfToFloat(uint16_t half) {
  const uint32_t sign = static_cast<uint32_t>(half & 0x8000u) << 16u;
  uint32_t exponent = (half >> 10u) & 0x1fu;
  uint32_t mantissa = half & 0x3ffu;
  uint32_t bits = 0u;
  if (exponent == 0u) {
    if (mantissa == 0u) {
      bits = sign;
    } else {
      exponent = 127u - 15u + 1u;
      while ((mantissa & 0x400u) == 0u) {
        mantissa <<= 1u;
        --exponent;
      }
      mantissa &= 0x3ffu;
      bits = sign | (exponent << 23u) | (mantissa << 13u);
    }
  } else if (exponent == 0x1fu) {
    bits = sign | 0x7f800000u | (mantissa << 13u);
  } else {
    bits = sign | ((exponent + 127u - 15u) << 23u) | (mantissa << 13u);
  }
  float value = 0.0f;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

inline std::vector<float> decodeHalfSpectra(
  const uint8_t *bytes,
  size_t byteSize,
  uint32_t expectedElementCount,
  std::string &error
) {
  if (!bytes || byteSize != static_cast<size_t>(expectedElementCount) * 2u) {
    error = "Embedded Spektra float resource has an unexpected byte size.";
    return {};
  }
  std::vector<float> data(expectedElementCount);
  for (uint32_t index = 0u; index < expectedElementCount; ++index) {
    const uint16_t half = static_cast<uint16_t>(bytes[index * 2u]) |
      static_cast<uint16_t>(static_cast<uint16_t>(bytes[index * 2u + 1u]) << 8u);
    data[index] = halfToFloat(half);
  }
  return data;
}

// Chromaticity xy to the LUT's square tc coordinates, both in [0, 1].
inline std::array<float, 2> xyToTc(std::array<float, 2> xy) {
  const float oneMinusX = std::max(1.0f - xy[0], 1.0e-10f);
  return {
    std::clamp((1.0f - xy[0]) * (1.0f - xy[0]), 0.0f, 1.0f),
    std::clamp(xy[1] / oneMinusX, 0.0f, 1.0f),
  };
}

inline double mitchellWeight(double t) {
  constexpr double B = 1.0 / 3.0;
  constexpr double C = 1.0 / 3.0;
  const double x = std::abs(t);
  if (x < 1.0) {
    return ((12.0 - 9.0 * B - 6.0 * C) * x * x * x + (-18.0 + 12.0 * B + 6.0 * C) * x * x + (6.0 - 2.0 * B)) / 6.0;
  }
  if (x < 2.0) {
    return ((-B - 6.0 * C) * x * x * x + (6.0 * B + 30.0 * C) * x * x + (-12.0 * B - 48.0 * C) * x +
            (8.0 * B + 24.0 * C)) / 6.0;
  }
  return 0.0;
}

inline uint32_t mirroredIndex(int32_t index, uint32_t size) {
  if (size <= 1u) {
    return 0u;
  }
  const int32_t period = static_cast<int32_t>(size) * 2 - 2;
  int32_t mirrored = index % period;
  if (mirrored < 0) {
    mirrored += period;
  }
  if (mirrored >= static_cast<int32_t>(size)) {
    mirrored = period - mirrored;
  }
  return static_cast<uint32_t>(mirrored);
}

// Same cubic sampler the shaders use for the response table, so the normalization neutral
// matches what a neutral pixel reads at runtime.
inline std::vector<double> sampleSpectrum(
  const std::vector<float> &spectra,
  const HanatosSpectraLutInfo &info,
  std::array<float, 2> tc
) {
  std::vector<double> spectrum(info.wavelengthCount, 0.0);
  const auto baseAndFraction = [](float coordinate, uint32_t size) -> std::pair<int32_t, double> {
    const double scaled = std::clamp(static_cast<double>(coordinate) * static_cast<double>(size - 1u),
      0.0, static_cast<double>(size - 1u));
    if (scaled >= static_cast<double>(size - 1u)) {
      return {static_cast<int32_t>(size) - 2, 1.0};
    }
    const double base = std::floor(scaled);
    return {static_cast<int32_t>(base), scaled - base};
  };
  const auto [xBase, xFrac] = baseAndFraction(tc[0], info.width);
  const auto [yBase, yFrac] = baseAndFraction(tc[1], info.height);
  const std::array<double, 4> wx = {
    mitchellWeight(xFrac + 1.0), mitchellWeight(xFrac), mitchellWeight(xFrac - 1.0), mitchellWeight(xFrac - 2.0)};
  const std::array<double, 4> wy = {
    mitchellWeight(yFrac + 1.0), mitchellWeight(yFrac), mitchellWeight(yFrac - 1.0), mitchellWeight(yFrac - 2.0)};
  double weightSum = 0.0;
  for (uint32_t i = 0u; i < 4u; ++i) {
    const uint32_t xi = mirroredIndex(xBase - 1 + static_cast<int32_t>(i), info.width);
    for (uint32_t j = 0u; j < 4u; ++j) {
      const uint32_t yj = mirroredIndex(yBase - 1 + static_cast<int32_t>(j), info.height);
      const double weight = wx[i] * wy[j];
      weightSum += weight;
      const size_t offset = (static_cast<size_t>(xi) * info.height + yj) * info.wavelengthCount;
      for (uint32_t wavelength = 0u; wavelength < info.wavelengthCount; ++wavelength) {
        spectrum[wavelength] += weight * static_cast<double>(spectra[offset + wavelength]);
      }
    }
  }
  if (weightSum != 0.0) {
    for (double &value : spectrum) {
      value /= weightSum;
    }
  }
  return spectrum;
}

// Returns width * height * 3 film raw values in the same layout as the Hanatos response.
inline std::vector<float> makeRawResponse(
  const std::vector<float> &spectra,
  const HanatosSpectraLutInfo &info,
  const std::vector<float> &linearSensitivity,
  const float *referenceIlluminantSpectrum,
  std::array<float, 2> sceneWhiteXy
) {
  const size_t cellCount = static_cast<size_t>(info.width) * info.height;
  std::vector<float> response(cellCount * 3u, 0.0f);
  if (info.width < 2u || info.height < 2u || info.wavelengthCount == 0u || !referenceIlluminantSpectrum ||
      spectra.size() < cellCount * info.wavelengthCount ||
      linearSensitivity.size() < static_cast<size_t>(info.wavelengthCount) * 3u) {
    return response;
  }
  // Relit sensitivity: illuminant times film sensitivity, per wavelength and channel.
  std::vector<double> weights(static_cast<size_t>(info.wavelengthCount) * 3u);
  for (uint32_t wavelength = 0u; wavelength < info.wavelengthCount; ++wavelength) {
    const double illuminant = std::isfinite(referenceIlluminantSpectrum[wavelength])
      ? static_cast<double>(referenceIlluminantSpectrum[wavelength]) : 0.0;
    for (uint32_t channel = 0u; channel < 3u; ++channel) {
      const float sensitivity = linearSensitivity[wavelength * 3u + channel];
      weights[wavelength * 3u + channel] = illuminant * (std::isfinite(sensitivity) ? sensitivity : 0.0f);
    }
  }
  const std::vector<double> neutral = sampleSpectrum(spectra, info, xyToTc(sceneWhiteXy));
  std::array<double, 3> neutralRaw = {0.0, 0.0, 0.0};
  for (uint32_t wavelength = 0u; wavelength < info.wavelengthCount; ++wavelength) {
    for (uint32_t channel = 0u; channel < 3u; ++channel) {
      neutralRaw[channel] += neutral[wavelength] * weights[wavelength * 3u + channel];
    }
  }
  // The neutral maps to gray (1,1,1) per channel. The input brightness is X+Y+Z, so a 0.184 gray
  // would land at 0.184/y instead of 1; scale it back so midgray exposes the film like the other methods.
  const double midgrayExposure = sceneWhiteXy[1] > 1.0e-6f ? static_cast<double>(sceneWhiteXy[1]) / 0.184 : 1.0;
  std::array<double, 3> scale{};
  for (uint32_t channel = 0u; channel < 3u; ++channel) {
    scale[channel] = std::abs(neutralRaw[channel]) > 1.0e-30 ? midgrayExposure / neutralRaw[channel] : 0.0;
  }
  for (size_t cell = 0u; cell < cellCount; ++cell) {
    const float *spectrum = spectra.data() + cell * info.wavelengthCount;
    double raw[3] = {0.0, 0.0, 0.0};
    for (uint32_t wavelength = 0u; wavelength < info.wavelengthCount; ++wavelength) {
      const double value = static_cast<double>(spectrum[wavelength]);
      raw[0] += value * weights[wavelength * 3u];
      raw[1] += value * weights[wavelength * 3u + 1u];
      raw[2] += value * weights[wavelength * 3u + 2u];
    }
    for (uint32_t channel = 0u; channel < 3u; ++channel) {
      response[cell * 3u + channel] = static_cast<float>(raw[channel] * scale[channel]);
    }
  }
  return response;
}

} // namespace arctic
} // namespace spektrafilm
