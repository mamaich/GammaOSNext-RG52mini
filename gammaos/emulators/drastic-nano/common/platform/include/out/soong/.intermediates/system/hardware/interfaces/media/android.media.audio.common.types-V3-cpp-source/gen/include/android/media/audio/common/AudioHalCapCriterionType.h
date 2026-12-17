/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/AudioHalCapCriterionType.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/AudioHalCapCriterionType.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <string>
#include <tuple>
#include <utils/String16.h>
#include <vector>

namespace android {
namespace media {
namespace audio {
namespace common {
class AudioHalCapCriterionType : public ::android::Parcelable {
public:
  ::std::string name;
  bool isInclusive = false;
  ::std::vector<::std::string> values;
  inline bool operator==(const AudioHalCapCriterionType& _rhs) const {
    return std::tie(name, isInclusive, values) == std::tie(_rhs.name, _rhs.isInclusive, _rhs.values);
  }
  inline bool operator<(const AudioHalCapCriterionType& _rhs) const {
    return std::tie(name, isInclusive, values) < std::tie(_rhs.name, _rhs.isInclusive, _rhs.values);
  }
  inline bool operator!=(const AudioHalCapCriterionType& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioHalCapCriterionType& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioHalCapCriterionType& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioHalCapCriterionType& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.AudioHalCapCriterionType");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioHalCapCriterionType{";
    _aidl_os << "name: " << ::android::internal::ToString(name);
    _aidl_os << ", isInclusive: " << ::android::internal::ToString(isInclusive);
    _aidl_os << ", values: " << ::android::internal::ToString(values);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioHalCapCriterionType
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
