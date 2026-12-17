/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/AudioUsage.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/AudioUsage.aidl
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
enum class AudioUsage : int32_t {
  INVALID = -1,
  UNKNOWN = 0,
  MEDIA = 1,
  VOICE_COMMUNICATION = 2,
  VOICE_COMMUNICATION_SIGNALLING = 3,
  ALARM = 4,
  NOTIFICATION = 5,
  NOTIFICATION_TELEPHONY_RINGTONE = 6,
  SYS_RESERVED_NOTIFICATION_COMMUNICATION_REQUEST = 7,
  SYS_RESERVED_NOTIFICATION_COMMUNICATION_INSTANT = 8,
  SYS_RESERVED_NOTIFICATION_COMMUNICATION_DELAYED = 9,
  NOTIFICATION_EVENT = 10,
  ASSISTANCE_ACCESSIBILITY = 11,
  ASSISTANCE_NAVIGATION_GUIDANCE = 12,
  ASSISTANCE_SONIFICATION = 13,
  GAME = 14,
  VIRTUAL_SOURCE = 15,
  ASSISTANT = 16,
  CALL_ASSISTANT = 17,
  EMERGENCY = 1000,
  SAFETY = 1001,
  VEHICLE_STATUS = 1002,
  ANNOUNCEMENT = 1003,
};
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
namespace android {
namespace media {
namespace audio {
namespace common {
[[nodiscard]] static inline std::string toString(AudioUsage val) {
  switch(val) {
  case AudioUsage::INVALID:
    return "INVALID";
  case AudioUsage::UNKNOWN:
    return "UNKNOWN";
  case AudioUsage::MEDIA:
    return "MEDIA";
  case AudioUsage::VOICE_COMMUNICATION:
    return "VOICE_COMMUNICATION";
  case AudioUsage::VOICE_COMMUNICATION_SIGNALLING:
    return "VOICE_COMMUNICATION_SIGNALLING";
  case AudioUsage::ALARM:
    return "ALARM";
  case AudioUsage::NOTIFICATION:
    return "NOTIFICATION";
  case AudioUsage::NOTIFICATION_TELEPHONY_RINGTONE:
    return "NOTIFICATION_TELEPHONY_RINGTONE";
  case AudioUsage::SYS_RESERVED_NOTIFICATION_COMMUNICATION_REQUEST:
    return "SYS_RESERVED_NOTIFICATION_COMMUNICATION_REQUEST";
  case AudioUsage::SYS_RESERVED_NOTIFICATION_COMMUNICATION_INSTANT:
    return "SYS_RESERVED_NOTIFICATION_COMMUNICATION_INSTANT";
  case AudioUsage::SYS_RESERVED_NOTIFICATION_COMMUNICATION_DELAYED:
    return "SYS_RESERVED_NOTIFICATION_COMMUNICATION_DELAYED";
  case AudioUsage::NOTIFICATION_EVENT:
    return "NOTIFICATION_EVENT";
  case AudioUsage::ASSISTANCE_ACCESSIBILITY:
    return "ASSISTANCE_ACCESSIBILITY";
  case AudioUsage::ASSISTANCE_NAVIGATION_GUIDANCE:
    return "ASSISTANCE_NAVIGATION_GUIDANCE";
  case AudioUsage::ASSISTANCE_SONIFICATION:
    return "ASSISTANCE_SONIFICATION";
  case AudioUsage::GAME:
    return "GAME";
  case AudioUsage::VIRTUAL_SOURCE:
    return "VIRTUAL_SOURCE";
  case AudioUsage::ASSISTANT:
    return "ASSISTANT";
  case AudioUsage::CALL_ASSISTANT:
    return "CALL_ASSISTANT";
  case AudioUsage::EMERGENCY:
    return "EMERGENCY";
  case AudioUsage::SAFETY:
    return "SAFETY";
  case AudioUsage::VEHICLE_STATUS:
    return "VEHICLE_STATUS";
  case AudioUsage::ANNOUNCEMENT:
    return "ANNOUNCEMENT";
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
constexpr inline std::array<::android::media::audio::common::AudioUsage, 23> enum_values<::android::media::audio::common::AudioUsage> = {
  ::android::media::audio::common::AudioUsage::INVALID,
  ::android::media::audio::common::AudioUsage::UNKNOWN,
  ::android::media::audio::common::AudioUsage::MEDIA,
  ::android::media::audio::common::AudioUsage::VOICE_COMMUNICATION,
  ::android::media::audio::common::AudioUsage::VOICE_COMMUNICATION_SIGNALLING,
  ::android::media::audio::common::AudioUsage::ALARM,
  ::android::media::audio::common::AudioUsage::NOTIFICATION,
  ::android::media::audio::common::AudioUsage::NOTIFICATION_TELEPHONY_RINGTONE,
  ::android::media::audio::common::AudioUsage::SYS_RESERVED_NOTIFICATION_COMMUNICATION_REQUEST,
  ::android::media::audio::common::AudioUsage::SYS_RESERVED_NOTIFICATION_COMMUNICATION_INSTANT,
  ::android::media::audio::common::AudioUsage::SYS_RESERVED_NOTIFICATION_COMMUNICATION_DELAYED,
  ::android::media::audio::common::AudioUsage::NOTIFICATION_EVENT,
  ::android::media::audio::common::AudioUsage::ASSISTANCE_ACCESSIBILITY,
  ::android::media::audio::common::AudioUsage::ASSISTANCE_NAVIGATION_GUIDANCE,
  ::android::media::audio::common::AudioUsage::ASSISTANCE_SONIFICATION,
  ::android::media::audio::common::AudioUsage::GAME,
  ::android::media::audio::common::AudioUsage::VIRTUAL_SOURCE,
  ::android::media::audio::common::AudioUsage::ASSISTANT,
  ::android::media::audio::common::AudioUsage::CALL_ASSISTANT,
  ::android::media::audio::common::AudioUsage::EMERGENCY,
  ::android::media::audio::common::AudioUsage::SAFETY,
  ::android::media::audio::common::AudioUsage::VEHICLE_STATUS,
  ::android::media::audio::common::AudioUsage::ANNOUNCEMENT,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
