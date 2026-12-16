/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/PcmType.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/PcmType.aidl
 */
#pragma once

#include <array>
#include <binder/Enums.h>
#include <cstdint>
#include <string>

namespace android {
namespace media {
namespace audio {
namespace common {
enum class PcmType : int8_t {
  DEFAULT = 0,
  UINT_8_BIT = 0,
  INT_16_BIT = 1,
  INT_32_BIT = 2,
  FIXED_Q_8_24 = 3,
  FLOAT_32_BIT = 4,
  INT_24_BIT = 5,
};
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
namespace android {
namespace media {
namespace audio {
namespace common {
[[nodiscard]] static inline std::string toString(PcmType val) {
  switch(val) {
  case PcmType::DEFAULT:
    return "DEFAULT";
  case PcmType::INT_16_BIT:
    return "INT_16_BIT";
  case PcmType::INT_32_BIT:
    return "INT_32_BIT";
  case PcmType::FIXED_Q_8_24:
    return "FIXED_Q_8_24";
  case PcmType::FLOAT_32_BIT:
    return "FLOAT_32_BIT";
  case PcmType::INT_24_BIT:
    return "INT_24_BIT";
  default:
    return std::to_string(static_cast<int8_t>(val));
  }
}
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
namespace android {
namespace internal {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc++17-extensions"
template <>
constexpr inline std::array<::android::media::audio::common::PcmType, 7> enum_values<::android::media::audio::common::PcmType> = {
  ::android::media::audio::common::PcmType::DEFAULT,
  ::android::media::audio::common::PcmType::UINT_8_BIT,
  ::android::media::audio::common::PcmType::INT_16_BIT,
  ::android::media::audio::common::PcmType::INT_32_BIT,
  ::android::media::audio::common::PcmType::FIXED_Q_8_24,
  ::android::media::audio::common::PcmType::FLOAT_32_BIT,
  ::android::media::audio::common::PcmType::INT_24_BIT,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
