/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/av-types-aidl-cpp-source/gen/staging/android/media/MicrophoneInfoFw.cpp.d -h out/soong/.intermediates/frameworks/av/av-types-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/av-types-aidl-cpp-source/gen/staging -Nframeworks/av/aidl frameworks/av/aidl/android/media/MicrophoneInfoFw.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/audio/common/MicrophoneDynamicInfo.h>
#include <android/media/audio/common/MicrophoneInfo.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <tuple>
#include <utils/String16.h>

namespace android::media::audio::common {
class MicrophoneDynamicInfo;
class MicrophoneInfo;
}  // namespace android::media::audio::common
namespace android {
namespace media {
class MicrophoneInfoFw : public ::android::Parcelable {
public:
  ::android::media::audio::common::MicrophoneInfo info;
  ::android::media::audio::common::MicrophoneDynamicInfo dynamic;
  int32_t portId = 0;
  inline bool operator==(const MicrophoneInfoFw& _rhs) const {
    return std::tie(info, dynamic, portId) == std::tie(_rhs.info, _rhs.dynamic, _rhs.portId);
  }
  inline bool operator<(const MicrophoneInfoFw& _rhs) const {
    return std::tie(info, dynamic, portId) < std::tie(_rhs.info, _rhs.dynamic, _rhs.portId);
  }
  inline bool operator!=(const MicrophoneInfoFw& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const MicrophoneInfoFw& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const MicrophoneInfoFw& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const MicrophoneInfoFw& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.MicrophoneInfoFw");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "MicrophoneInfoFw{";
    _aidl_os << "info: " << ::android::internal::ToString(info);
    _aidl_os << ", dynamic: " << ::android::internal::ToString(dynamic);
    _aidl_os << ", portId: " << ::android::internal::ToString(portId);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class MicrophoneInfoFw
}  // namespace media
}  // namespace android
