/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/Int.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/Int.aidl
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
namespace audio {
namespace common {
class Int : public ::android::Parcelable {
public:
  int32_t value = 0;
  inline bool operator==(const Int& _rhs) const {
    return std::tie(value) == std::tie(_rhs.value);
  }
  inline bool operator<(const Int& _rhs) const {
    return std::tie(value) < std::tie(_rhs.value);
  }
  inline bool operator!=(const Int& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const Int& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const Int& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const Int& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.Int");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "Int{";
    _aidl_os << "value: " << ::android::internal::ToString(value);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class Int
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
