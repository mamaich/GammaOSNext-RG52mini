/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/AudioStreamType.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/AudioStreamType.aidl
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
enum class AudioStreamType : int32_t {
  INVALID = -2,
  SYS_RESERVED_DEFAULT = -1,
  VOICE_CALL = 0,
  SYSTEM = 1,
  RING = 2,
  MUSIC = 3,
  ALARM = 4,
  NOTIFICATION = 5,
  BLUETOOTH_SCO = 6,
  ENFORCED_AUDIBLE = 7,
  DTMF = 8,
  TTS = 9,
  ACCESSIBILITY = 10,
  ASSISTANT = 11,
  SYS_RESERVED_REROUTING = 12,
  SYS_RESERVED_PATCH = 13,
  CALL_ASSISTANT = 14,
};
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
namespace android {
namespace media {
namespace audio {
namespace common {
[[nodiscard]] static inline std::string toString(AudioStreamType val) {
  switch(val) {
  case AudioStreamType::INVALID:
    return "INVALID";
  case AudioStreamType::SYS_RESERVED_DEFAULT:
    return "SYS_RESERVED_DEFAULT";
  case AudioStreamType::VOICE_CALL:
    return "VOICE_CALL";
  case AudioStreamType::SYSTEM:
    return "SYSTEM";
  case AudioStreamType::RING:
    return "RING";
  case AudioStreamType::MUSIC:
    return "MUSIC";
  case AudioStreamType::ALARM:
    return "ALARM";
  case AudioStreamType::NOTIFICATION:
    return "NOTIFICATION";
  case AudioStreamType::BLUETOOTH_SCO:
    return "BLUETOOTH_SCO";
  case AudioStreamType::ENFORCED_AUDIBLE:
    return "ENFORCED_AUDIBLE";
  case AudioStreamType::DTMF:
    return "DTMF";
  case AudioStreamType::TTS:
    return "TTS";
  case AudioStreamType::ACCESSIBILITY:
    return "ACCESSIBILITY";
  case AudioStreamType::ASSISTANT:
    return "ASSISTANT";
  case AudioStreamType::SYS_RESERVED_REROUTING:
    return "SYS_RESERVED_REROUTING";
  case AudioStreamType::SYS_RESERVED_PATCH:
    return "SYS_RESERVED_PATCH";
  case AudioStreamType::CALL_ASSISTANT:
    return "CALL_ASSISTANT";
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
constexpr inline std::array<::android::media::audio::common::AudioStreamType, 17> enum_values<::android::media::audio::common::AudioStreamType> = {
  ::android::media::audio::common::AudioStreamType::INVALID,
  ::android::media::audio::common::AudioStreamType::SYS_RESERVED_DEFAULT,
  ::android::media::audio::common::AudioStreamType::VOICE_CALL,
  ::android::media::audio::common::AudioStreamType::SYSTEM,
  ::android::media::audio::common::AudioStreamType::RING,
  ::android::media::audio::common::AudioStreamType::MUSIC,
  ::android::media::audio::common::AudioStreamType::ALARM,
  ::android::media::audio::common::AudioStreamType::NOTIFICATION,
  ::android::media::audio::common::AudioStreamType::BLUETOOTH_SCO,
  ::android::media::audio::common::AudioStreamType::ENFORCED_AUDIBLE,
  ::android::media::audio::common::AudioStreamType::DTMF,
  ::android::media::audio::common::AudioStreamType::TTS,
  ::android::media::audio::common::AudioStreamType::ACCESSIBILITY,
  ::android::media::audio::common::AudioStreamType::ASSISTANT,
  ::android::media::audio::common::AudioStreamType::SYS_RESERVED_REROUTING,
  ::android::media::audio::common::AudioStreamType::SYS_RESERVED_PATCH,
  ::android::media::audio::common::AudioStreamType::CALL_ASSISTANT,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
