/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/AudioProfile.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/AudioProfile.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/audio/common/AudioChannelLayout.h>
#include <android/media/audio/common/AudioEncapsulationType.h>
#include <android/media/audio/common/AudioFormatDescription.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <string>
#include <tuple>
#include <utils/String16.h>
#include <vector>

namespace android::media::audio::common {
class AudioFormatDescription;
}  // namespace android::media::audio::common
namespace android {
namespace media {
namespace audio {
namespace common {
class AudioProfile : public ::android::Parcelable {
public:
  ::std::string name;
  ::android::media::audio::common::AudioFormatDescription format;
  ::std::vector<::android::media::audio::common::AudioChannelLayout> channelMasks;
  ::std::vector<int32_t> sampleRates;
  ::android::media::audio::common::AudioEncapsulationType encapsulationType = ::android::media::audio::common::AudioEncapsulationType::NONE;
  inline bool operator==(const AudioProfile& _rhs) const {
    return std::tie(name, format, channelMasks, sampleRates, encapsulationType) == std::tie(_rhs.name, _rhs.format, _rhs.channelMasks, _rhs.sampleRates, _rhs.encapsulationType);
  }
  inline bool operator<(const AudioProfile& _rhs) const {
    return std::tie(name, format, channelMasks, sampleRates, encapsulationType) < std::tie(_rhs.name, _rhs.format, _rhs.channelMasks, _rhs.sampleRates, _rhs.encapsulationType);
  }
  inline bool operator!=(const AudioProfile& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioProfile& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioProfile& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioProfile& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.AudioProfile");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioProfile{";
    _aidl_os << "name: " << ::android::internal::ToString(name);
    _aidl_os << ", format: " << ::android::internal::ToString(format);
    _aidl_os << ", channelMasks: " << ::android::internal::ToString(channelMasks);
    _aidl_os << ", sampleRates: " << ::android::internal::ToString(sampleRates);
    _aidl_os << ", encapsulationType: " << ::android::internal::ToString(encapsulationType);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioProfile
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
