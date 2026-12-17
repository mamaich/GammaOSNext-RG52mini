/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging/android/media/AudioPortRole.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/AudioPortRole.aidl
 */
#pragma once

#include <array>
#include <binder/Enums.h>
#include <cstdint>
#include <string>

namespace android {
namespace media {
enum class AudioPortRole : int32_t {
  NONE = 0,
  SOURCE = 1,
  SINK = 2,
};
}  // namespace media
}  // namespace android
namespace android {
namespace media {
[[nodiscard]] static inline std::string toString(AudioPortRole val) {
  switch(val) {
  case AudioPortRole::NONE:
    return "NONE";
  case AudioPortRole::SOURCE:
    return "SOURCE";
  case AudioPortRole::SINK:
    return "SINK";
  default:
    return std::to_string(static_cast<int32_t>(val));
  }
}
}  // namespace media
}  // namespace android
namespace android {
namespace internal {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc++17-extensions"
template <>
constexpr inline std::array<::android::media::AudioPortRole, 3> enum_values<::android::media::AudioPortRole> = {
  ::android::media::AudioPortRole::NONE,
  ::android::media::AudioPortRole::SOURCE,
  ::android::media::AudioPortRole::SINK,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
