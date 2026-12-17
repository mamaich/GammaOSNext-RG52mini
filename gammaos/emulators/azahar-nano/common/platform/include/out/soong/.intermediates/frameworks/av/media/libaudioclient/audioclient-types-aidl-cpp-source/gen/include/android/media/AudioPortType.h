/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging/android/media/AudioPortType.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/AudioPortType.aidl
 */
#pragma once

#include <array>
#include <binder/Enums.h>
#include <cstdint>
#include <string>

namespace android {
namespace media {
enum class AudioPortType : int32_t {
  NONE = 0,
  DEVICE = 1,
  MIX = 2,
  SESSION = 3,
};
}  // namespace media
}  // namespace android
namespace android {
namespace media {
[[nodiscard]] static inline std::string toString(AudioPortType val) {
  switch(val) {
  case AudioPortType::NONE:
    return "NONE";
  case AudioPortType::DEVICE:
    return "DEVICE";
  case AudioPortType::MIX:
    return "MIX";
  case AudioPortType::SESSION:
    return "SESSION";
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
constexpr inline std::array<::android::media::AudioPortType, 4> enum_values<::android::media::AudioPortType> = {
  ::android::media::AudioPortType::NONE,
  ::android::media::AudioPortType::DEVICE,
  ::android::media::AudioPortType::MIX,
  ::android::media::AudioPortType::SESSION,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
