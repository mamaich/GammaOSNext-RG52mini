/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/AudioMMapPolicy.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/AudioMMapPolicy.aidl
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
enum class AudioMMapPolicy : int32_t {
  UNSPECIFIED = 0,
  NEVER = 1,
  AUTO = 2,
  ALWAYS = 3,
};
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
namespace android {
namespace media {
namespace audio {
namespace common {
[[nodiscard]] static inline std::string toString(AudioMMapPolicy val) {
  switch(val) {
  case AudioMMapPolicy::UNSPECIFIED:
    return "UNSPECIFIED";
  case AudioMMapPolicy::NEVER:
    return "NEVER";
  case AudioMMapPolicy::AUTO:
    return "AUTO";
  case AudioMMapPolicy::ALWAYS:
    return "ALWAYS";
  default:
    return std::to_string(static_cast<int32_t>(val));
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
constexpr inline std::array<::android::media::audio::common::AudioMMapPolicy, 4> enum_values<::android::media::audio::common::AudioMMapPolicy> = {
  ::android::media::audio::common::AudioMMapPolicy::UNSPECIFIED,
  ::android::media::audio::common::AudioMMapPolicy::NEVER,
  ::android::media::audio::common::AudioMMapPolicy::AUTO,
  ::android::media::audio::common::AudioMMapPolicy::ALWAYS,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
