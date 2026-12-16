/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/AudioPortConfig.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/AudioPortConfig.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/audio/common/AudioChannelLayout.h>
#include <android/media/audio/common/AudioFormatDescription.h>
#include <android/media/audio/common/AudioGainConfig.h>
#include <android/media/audio/common/AudioIoFlags.h>
#include <android/media/audio/common/AudioPortExt.h>
#include <android/media/audio/common/Int.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <optional>
#include <tuple>
#include <utils/String16.h>

namespace android::media::audio::common {
class AudioFormatDescription;
class AudioGainConfig;
class Int;
}  // namespace android::media::audio::common
namespace android {
namespace media {
namespace audio {
namespace common {
class AudioPortConfig : public ::android::Parcelable {
public:
  int32_t id = 0;
  int32_t portId = 0;
  ::std::optional<::android::media::audio::common::Int> sampleRate;
  ::std::optional<::android::media::audio::common::AudioChannelLayout> channelMask;
  ::std::optional<::android::media::audio::common::AudioFormatDescription> format;
  ::std::optional<::android::media::audio::common::AudioGainConfig> gain;
  ::std::optional<::android::media::audio::common::AudioIoFlags> flags;
  ::android::media::audio::common::AudioPortExt ext;
  inline bool operator==(const AudioPortConfig& _rhs) const {
    return std::tie(id, portId, sampleRate, channelMask, format, gain, flags, ext) == std::tie(_rhs.id, _rhs.portId, _rhs.sampleRate, _rhs.channelMask, _rhs.format, _rhs.gain, _rhs.flags, _rhs.ext);
  }
  inline bool operator<(const AudioPortConfig& _rhs) const {
    return std::tie(id, portId, sampleRate, channelMask, format, gain, flags, ext) < std::tie(_rhs.id, _rhs.portId, _rhs.sampleRate, _rhs.channelMask, _rhs.format, _rhs.gain, _rhs.flags, _rhs.ext);
  }
  inline bool operator!=(const AudioPortConfig& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioPortConfig& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioPortConfig& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioPortConfig& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.AudioPortConfig");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioPortConfig{";
    _aidl_os << "id: " << ::android::internal::ToString(id);
    _aidl_os << ", portId: " << ::android::internal::ToString(portId);
    _aidl_os << ", sampleRate: " << ::android::internal::ToString(sampleRate);
    _aidl_os << ", channelMask: " << ::android::internal::ToString(channelMask);
    _aidl_os << ", format: " << ::android::internal::ToString(format);
    _aidl_os << ", gain: " << ::android::internal::ToString(gain);
    _aidl_os << ", flags: " << ::android::internal::ToString(flags);
    _aidl_os << ", ext: " << ::android::internal::ToString(ext);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioPortConfig
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
