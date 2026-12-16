/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/AudioSource.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/AudioSource.aidl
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
enum class AudioSource : int32_t {
  SYS_RESERVED_INVALID = -1,
  DEFAULT = 0,
  MIC = 1,
  VOICE_UPLINK = 2,
  VOICE_DOWNLINK = 3,
  VOICE_CALL = 4,
  CAMCORDER = 5,
  VOICE_RECOGNITION = 6,
  VOICE_COMMUNICATION = 7,
  REMOTE_SUBMIX = 8,
  UNPROCESSED = 9,
  VOICE_PERFORMANCE = 10,
  ECHO_REFERENCE = 1997,
  FM_TUNER = 1998,
  HOTWORD = 1999,
  ULTRASOUND = 2000,
};
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
namespace android {
namespace media {
namespace audio {
namespace common {
[[nodiscard]] static inline std::string toString(AudioSource val) {
  switch(val) {
  case AudioSource::SYS_RESERVED_INVALID:
    return "SYS_RESERVED_INVALID";
  case AudioSource::DEFAULT:
    return "DEFAULT";
  case AudioSource::MIC:
    return "MIC";
  case AudioSource::VOICE_UPLINK:
    return "VOICE_UPLINK";
  case AudioSource::VOICE_DOWNLINK:
    return "VOICE_DOWNLINK";
  case AudioSource::VOICE_CALL:
    return "VOICE_CALL";
  case AudioSource::CAMCORDER:
    return "CAMCORDER";
  case AudioSource::VOICE_RECOGNITION:
    return "VOICE_RECOGNITION";
  case AudioSource::VOICE_COMMUNICATION:
    return "VOICE_COMMUNICATION";
  case AudioSource::REMOTE_SUBMIX:
    return "REMOTE_SUBMIX";
  case AudioSource::UNPROCESSED:
    return "UNPROCESSED";
  case AudioSource::VOICE_PERFORMANCE:
    return "VOICE_PERFORMANCE";
  case AudioSource::ECHO_REFERENCE:
    return "ECHO_REFERENCE";
  case AudioSource::FM_TUNER:
    return "FM_TUNER";
  case AudioSource::HOTWORD:
    return "HOTWORD";
  case AudioSource::ULTRASOUND:
    return "ULTRASOUND";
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
constexpr inline std::array<::android::media::audio::common::AudioSource, 16> enum_values<::android::media::audio::common::AudioSource> = {
  ::android::media::audio::common::AudioSource::SYS_RESERVED_INVALID,
  ::android::media::audio::common::AudioSource::DEFAULT,
  ::android::media::audio::common::AudioSource::MIC,
  ::android::media::audio::common::AudioSource::VOICE_UPLINK,
  ::android::media::audio::common::AudioSource::VOICE_DOWNLINK,
  ::android::media::audio::common::AudioSource::VOICE_CALL,
  ::android::media::audio::common::AudioSource::CAMCORDER,
  ::android::media::audio::common::AudioSource::VOICE_RECOGNITION,
  ::android::media::audio::common::AudioSource::VOICE_COMMUNICATION,
  ::android::media::audio::common::AudioSource::REMOTE_SUBMIX,
  ::android::media::audio::common::AudioSource::UNPROCESSED,
  ::android::media::audio::common::AudioSource::VOICE_PERFORMANCE,
  ::android::media::audio::common::AudioSource::ECHO_REFERENCE,
  ::android::media::audio::common::AudioSource::FM_TUNER,
  ::android::media::audio::common::AudioSource::HOTWORD,
  ::android::media::audio::common::AudioSource::ULTRASOUND,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
