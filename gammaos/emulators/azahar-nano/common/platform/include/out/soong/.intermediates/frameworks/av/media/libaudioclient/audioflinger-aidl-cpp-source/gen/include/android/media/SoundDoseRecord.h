/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/av-types-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/effect-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libshmem/shared-file-region-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioflinger-aidl-cpp-source/gen/staging/android/media/SoundDoseRecord.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioflinger-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioflinger-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/SoundDoseRecord.aidl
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
class SoundDoseRecord : public ::android::Parcelable {
public:
  int64_t timestamp = 0L;
  int32_t duration = 0;
  float value = 0.000000f;
  float averageMel = 0.000000f;
  inline bool operator==(const SoundDoseRecord& _rhs) const {
    return std::tie(timestamp, duration, value, averageMel) == std::tie(_rhs.timestamp, _rhs.duration, _rhs.value, _rhs.averageMel);
  }
  inline bool operator<(const SoundDoseRecord& _rhs) const {
    return std::tie(timestamp, duration, value, averageMel) < std::tie(_rhs.timestamp, _rhs.duration, _rhs.value, _rhs.averageMel);
  }
  inline bool operator!=(const SoundDoseRecord& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const SoundDoseRecord& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const SoundDoseRecord& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const SoundDoseRecord& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.SoundDoseRecord");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "SoundDoseRecord{";
    _aidl_os << "timestamp: " << ::android::internal::ToString(timestamp);
    _aidl_os << ", duration: " << ::android::internal::ToString(duration);
    _aidl_os << ", value: " << ::android::internal::ToString(value);
    _aidl_os << ", averageMel: " << ::android::internal::ToString(averageMel);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class SoundDoseRecord
}  // namespace media
}  // namespace android
