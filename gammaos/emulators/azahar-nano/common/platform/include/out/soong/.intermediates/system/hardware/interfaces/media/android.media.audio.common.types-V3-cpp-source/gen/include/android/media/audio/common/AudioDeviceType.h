/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/AudioDeviceType.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/AudioDeviceType.aidl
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
enum class AudioDeviceType : int32_t {
  NONE = 0,
  IN_DEFAULT = 1,
  IN_ACCESSORY = 2,
  IN_AFE_PROXY = 3,
  IN_DEVICE = 4,
  IN_ECHO_REFERENCE = 5,
  IN_FM_TUNER = 6,
  IN_HEADSET = 7,
  IN_LOOPBACK = 8,
  IN_MICROPHONE = 9,
  IN_MICROPHONE_BACK = 10,
  IN_SUBMIX = 11,
  IN_TELEPHONY_RX = 12,
  IN_TV_TUNER = 13,
  IN_DOCK = 14,
  IN_BUS = 4,
  OUT_DEFAULT = 129,
  OUT_ACCESSORY = 130,
  OUT_AFE_PROXY = 131,
  OUT_CARKIT = 132,
  OUT_DEVICE = 133,
  OUT_ECHO_CANCELLER = 134,
  OUT_FM = 135,
  OUT_HEADPHONE = 136,
  OUT_HEADSET = 137,
  OUT_HEARING_AID = 138,
  OUT_LINE_AUX = 139,
  OUT_SPEAKER = 140,
  OUT_SPEAKER_EARPIECE = 141,
  OUT_SPEAKER_SAFE = 142,
  OUT_SUBMIX = 143,
  OUT_TELEPHONY_TX = 144,
  OUT_DOCK = 145,
  OUT_BROADCAST = 146,
  OUT_BUS = 133,
};
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
namespace android {
namespace media {
namespace audio {
namespace common {
[[nodiscard]] static inline std::string toString(AudioDeviceType val) {
  switch(val) {
  case AudioDeviceType::NONE:
    return "NONE";
  case AudioDeviceType::IN_DEFAULT:
    return "IN_DEFAULT";
  case AudioDeviceType::IN_ACCESSORY:
    return "IN_ACCESSORY";
  case AudioDeviceType::IN_AFE_PROXY:
    return "IN_AFE_PROXY";
  case AudioDeviceType::IN_DEVICE:
    return "IN_DEVICE";
  case AudioDeviceType::IN_ECHO_REFERENCE:
    return "IN_ECHO_REFERENCE";
  case AudioDeviceType::IN_FM_TUNER:
    return "IN_FM_TUNER";
  case AudioDeviceType::IN_HEADSET:
    return "IN_HEADSET";
  case AudioDeviceType::IN_LOOPBACK:
    return "IN_LOOPBACK";
  case AudioDeviceType::IN_MICROPHONE:
    return "IN_MICROPHONE";
  case AudioDeviceType::IN_MICROPHONE_BACK:
    return "IN_MICROPHONE_BACK";
  case AudioDeviceType::IN_SUBMIX:
    return "IN_SUBMIX";
  case AudioDeviceType::IN_TELEPHONY_RX:
    return "IN_TELEPHONY_RX";
  case AudioDeviceType::IN_TV_TUNER:
    return "IN_TV_TUNER";
  case AudioDeviceType::IN_DOCK:
    return "IN_DOCK";
  case AudioDeviceType::OUT_DEFAULT:
    return "OUT_DEFAULT";
  case AudioDeviceType::OUT_ACCESSORY:
    return "OUT_ACCESSORY";
  case AudioDeviceType::OUT_AFE_PROXY:
    return "OUT_AFE_PROXY";
  case AudioDeviceType::OUT_CARKIT:
    return "OUT_CARKIT";
  case AudioDeviceType::OUT_DEVICE:
    return "OUT_DEVICE";
  case AudioDeviceType::OUT_ECHO_CANCELLER:
    return "OUT_ECHO_CANCELLER";
  case AudioDeviceType::OUT_FM:
    return "OUT_FM";
  case AudioDeviceType::OUT_HEADPHONE:
    return "OUT_HEADPHONE";
  case AudioDeviceType::OUT_HEADSET:
    return "OUT_HEADSET";
  case AudioDeviceType::OUT_HEARING_AID:
    return "OUT_HEARING_AID";
  case AudioDeviceType::OUT_LINE_AUX:
    return "OUT_LINE_AUX";
  case AudioDeviceType::OUT_SPEAKER:
    return "OUT_SPEAKER";
  case AudioDeviceType::OUT_SPEAKER_EARPIECE:
    return "OUT_SPEAKER_EARPIECE";
  case AudioDeviceType::OUT_SPEAKER_SAFE:
    return "OUT_SPEAKER_SAFE";
  case AudioDeviceType::OUT_SUBMIX:
    return "OUT_SUBMIX";
  case AudioDeviceType::OUT_TELEPHONY_TX:
    return "OUT_TELEPHONY_TX";
  case AudioDeviceType::OUT_DOCK:
    return "OUT_DOCK";
  case AudioDeviceType::OUT_BROADCAST:
    return "OUT_BROADCAST";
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
constexpr inline std::array<::android::media::audio::common::AudioDeviceType, 35> enum_values<::android::media::audio::common::AudioDeviceType> = {
  ::android::media::audio::common::AudioDeviceType::NONE,
  ::android::media::audio::common::AudioDeviceType::IN_DEFAULT,
  ::android::media::audio::common::AudioDeviceType::IN_ACCESSORY,
  ::android::media::audio::common::AudioDeviceType::IN_AFE_PROXY,
  ::android::media::audio::common::AudioDeviceType::IN_DEVICE,
  ::android::media::audio::common::AudioDeviceType::IN_ECHO_REFERENCE,
  ::android::media::audio::common::AudioDeviceType::IN_FM_TUNER,
  ::android::media::audio::common::AudioDeviceType::IN_HEADSET,
  ::android::media::audio::common::AudioDeviceType::IN_LOOPBACK,
  ::android::media::audio::common::AudioDeviceType::IN_MICROPHONE,
  ::android::media::audio::common::AudioDeviceType::IN_MICROPHONE_BACK,
  ::android::media::audio::common::AudioDeviceType::IN_SUBMIX,
  ::android::media::audio::common::AudioDeviceType::IN_TELEPHONY_RX,
  ::android::media::audio::common::AudioDeviceType::IN_TV_TUNER,
  ::android::media::audio::common::AudioDeviceType::IN_DOCK,
  ::android::media::audio::common::AudioDeviceType::IN_BUS,
  ::android::media::audio::common::AudioDeviceType::OUT_DEFAULT,
  ::android::media::audio::common::AudioDeviceType::OUT_ACCESSORY,
  ::android::media::audio::common::AudioDeviceType::OUT_AFE_PROXY,
  ::android::media::audio::common::AudioDeviceType::OUT_CARKIT,
  ::android::media::audio::common::AudioDeviceType::OUT_DEVICE,
  ::android::media::audio::common::AudioDeviceType::OUT_ECHO_CANCELLER,
  ::android::media::audio::common::AudioDeviceType::OUT_FM,
  ::android::media::audio::common::AudioDeviceType::OUT_HEADPHONE,
  ::android::media::audio::common::AudioDeviceType::OUT_HEADSET,
  ::android::media::audio::common::AudioDeviceType::OUT_HEARING_AID,
  ::android::media::audio::common::AudioDeviceType::OUT_LINE_AUX,
  ::android::media::audio::common::AudioDeviceType::OUT_SPEAKER,
  ::android::media::audio::common::AudioDeviceType::OUT_SPEAKER_EARPIECE,
  ::android::media::audio::common::AudioDeviceType::OUT_SPEAKER_SAFE,
  ::android::media::audio::common::AudioDeviceType::OUT_SUBMIX,
  ::android::media::audio::common::AudioDeviceType::OUT_TELEPHONY_TX,
  ::android::media::audio::common::AudioDeviceType::OUT_DOCK,
  ::android::media::audio::common::AudioDeviceType::OUT_BROADCAST,
  ::android::media::audio::common::AudioDeviceType::OUT_BUS,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
