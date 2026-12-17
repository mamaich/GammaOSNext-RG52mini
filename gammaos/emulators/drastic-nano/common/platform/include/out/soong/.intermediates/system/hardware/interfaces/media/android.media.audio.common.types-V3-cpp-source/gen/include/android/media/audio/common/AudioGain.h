/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/AudioGain.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/AudioGain.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/audio/common/AudioChannelLayout.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <tuple>
#include <utils/String16.h>

namespace android {
namespace media {
namespace audio {
namespace common {
class AudioGain : public ::android::Parcelable {
public:
  int32_t mode = 0;
  ::android::media::audio::common::AudioChannelLayout channelMask;
  int32_t minValue = 0;
  int32_t maxValue = 0;
  int32_t defaultValue = 0;
  int32_t stepValue = 0;
  int32_t minRampMs = 0;
  int32_t maxRampMs = 0;
  bool useForVolume = false;
  inline bool operator==(const AudioGain& _rhs) const {
    return std::tie(mode, channelMask, minValue, maxValue, defaultValue, stepValue, minRampMs, maxRampMs, useForVolume) == std::tie(_rhs.mode, _rhs.channelMask, _rhs.minValue, _rhs.maxValue, _rhs.defaultValue, _rhs.stepValue, _rhs.minRampMs, _rhs.maxRampMs, _rhs.useForVolume);
  }
  inline bool operator<(const AudioGain& _rhs) const {
    return std::tie(mode, channelMask, minValue, maxValue, defaultValue, stepValue, minRampMs, maxRampMs, useForVolume) < std::tie(_rhs.mode, _rhs.channelMask, _rhs.minValue, _rhs.maxValue, _rhs.defaultValue, _rhs.stepValue, _rhs.minRampMs, _rhs.maxRampMs, _rhs.useForVolume);
  }
  inline bool operator!=(const AudioGain& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioGain& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioGain& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioGain& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.AudioGain");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioGain{";
    _aidl_os << "mode: " << ::android::internal::ToString(mode);
    _aidl_os << ", channelMask: " << ::android::internal::ToString(channelMask);
    _aidl_os << ", minValue: " << ::android::internal::ToString(minValue);
    _aidl_os << ", maxValue: " << ::android::internal::ToString(maxValue);
    _aidl_os << ", defaultValue: " << ::android::internal::ToString(defaultValue);
    _aidl_os << ", stepValue: " << ::android::internal::ToString(stepValue);
    _aidl_os << ", minRampMs: " << ::android::internal::ToString(minRampMs);
    _aidl_os << ", maxRampMs: " << ::android::internal::ToString(maxRampMs);
    _aidl_os << ", useForVolume: " << ::android::internal::ToString(useForVolume);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioGain
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
