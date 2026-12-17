/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/AudioDevice.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/AudioDevice.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/audio/common/AudioDeviceAddress.h>
#include <android/media/audio/common/AudioDeviceDescription.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <tuple>
#include <utils/String16.h>

namespace android::media::audio::common {
class AudioDeviceDescription;
}  // namespace android::media::audio::common
namespace android {
namespace media {
namespace audio {
namespace common {
class AudioDevice : public ::android::Parcelable {
public:
  ::android::media::audio::common::AudioDeviceDescription type;
  ::android::media::audio::common::AudioDeviceAddress address;
  inline bool operator==(const AudioDevice& _rhs) const {
    return std::tie(type, address) == std::tie(_rhs.type, _rhs.address);
  }
  inline bool operator<(const AudioDevice& _rhs) const {
    return std::tie(type, address) < std::tie(_rhs.type, _rhs.address);
  }
  inline bool operator!=(const AudioDevice& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioDevice& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioDevice& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioDevice& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.AudioDevice");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioDevice{";
    _aidl_os << "type: " << ::android::internal::ToString(type);
    _aidl_os << ", address: " << ::android::internal::ToString(address);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioDevice
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
