/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/AudioMode.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/AudioMode.aidl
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
enum class AudioMode : int32_t {
  SYS_RESERVED_INVALID = -2,
  SYS_RESERVED_CURRENT = -1,
  NORMAL = 0,
  RINGTONE = 1,
  IN_CALL = 2,
  IN_COMMUNICATION = 3,
  CALL_SCREEN = 4,
  SYS_RESERVED_CALL_REDIRECT = 5,
  SYS_RESERVED_COMMUNICATION_REDIRECT = 6,
};
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
namespace android {
namespace media {
namespace audio {
namespace common {
[[nodiscard]] static inline std::string toString(AudioMode val) {
  switch(val) {
  case AudioMode::SYS_RESERVED_INVALID:
    return "SYS_RESERVED_INVALID";
  case AudioMode::SYS_RESERVED_CURRENT:
    return "SYS_RESERVED_CURRENT";
  case AudioMode::NORMAL:
    return "NORMAL";
  case AudioMode::RINGTONE:
    return "RINGTONE";
  case AudioMode::IN_CALL:
    return "IN_CALL";
  case AudioMode::IN_COMMUNICATION:
    return "IN_COMMUNICATION";
  case AudioMode::CALL_SCREEN:
    return "CALL_SCREEN";
  case AudioMode::SYS_RESERVED_CALL_REDIRECT:
    return "SYS_RESERVED_CALL_REDIRECT";
  case AudioMode::SYS_RESERVED_COMMUNICATION_REDIRECT:
    return "SYS_RESERVED_COMMUNICATION_REDIRECT";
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
constexpr inline std::array<::android::media::audio::common::AudioMode, 9> enum_values<::android::media::audio::common::AudioMode> = {
  ::android::media::audio::common::AudioMode::SYS_RESERVED_INVALID,
  ::android::media::audio::common::AudioMode::SYS_RESERVED_CURRENT,
  ::android::media::audio::common::AudioMode::NORMAL,
  ::android::media::audio::common::AudioMode::RINGTONE,
  ::android::media::audio::common::AudioMode::IN_CALL,
  ::android::media::audio::common::AudioMode::IN_COMMUNICATION,
  ::android::media::audio::common::AudioMode::CALL_SCREEN,
  ::android::media::audio::common::AudioMode::SYS_RESERVED_CALL_REDIRECT,
  ::android::media::audio::common::AudioMode::SYS_RESERVED_COMMUNICATION_REDIRECT,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
