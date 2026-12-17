/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging/android/media/AudioVibratorInfo.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/AudioVibratorInfo.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <tuple>
#include <utils/String16.h>

namespace android {
namespace media {
class AudioVibratorInfo : public ::android::Parcelable {
public:
  int32_t id = 0;
  float resonantFrequency = 0.000000f;
  float qFactor = 0.000000f;
  float maxAmplitude = 0.000000f;
  inline bool operator==(const AudioVibratorInfo& _rhs) const {
    return std::tie(id, resonantFrequency, qFactor, maxAmplitude) == std::tie(_rhs.id, _rhs.resonantFrequency, _rhs.qFactor, _rhs.maxAmplitude);
  }
  inline bool operator<(const AudioVibratorInfo& _rhs) const {
    return std::tie(id, resonantFrequency, qFactor, maxAmplitude) < std::tie(_rhs.id, _rhs.resonantFrequency, _rhs.qFactor, _rhs.maxAmplitude);
  }
  inline bool operator!=(const AudioVibratorInfo& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioVibratorInfo& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioVibratorInfo& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioVibratorInfo& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.AudioVibratorInfo");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioVibratorInfo{";
    _aidl_os << "id: " << ::android::internal::ToString(id);
    _aidl_os << ", resonantFrequency: " << ::android::internal::ToString(resonantFrequency);
    _aidl_os << ", qFactor: " << ::android::internal::ToString(qFactor);
    _aidl_os << ", maxAmplitude: " << ::android::internal::ToString(maxAmplitude);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioVibratorInfo
}  // namespace media
}  // namespace android
