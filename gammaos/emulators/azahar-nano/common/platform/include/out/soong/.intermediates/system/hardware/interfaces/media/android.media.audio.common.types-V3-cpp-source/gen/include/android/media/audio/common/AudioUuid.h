/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/AudioUuid.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/AudioUuid.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <tuple>
#include <utils/String16.h>
#include <vector>

namespace android {
namespace media {
namespace audio {
namespace common {
class AudioUuid : public ::android::Parcelable {
public:
  int32_t timeLow = 0;
  int32_t timeMid = 0;
  int32_t timeHiAndVersion = 0;
  int32_t clockSeq = 0;
  ::std::vector<uint8_t> node;
  inline bool operator==(const AudioUuid& _rhs) const {
    return std::tie(timeLow, timeMid, timeHiAndVersion, clockSeq, node) == std::tie(_rhs.timeLow, _rhs.timeMid, _rhs.timeHiAndVersion, _rhs.clockSeq, _rhs.node);
  }
  inline bool operator<(const AudioUuid& _rhs) const {
    return std::tie(timeLow, timeMid, timeHiAndVersion, clockSeq, node) < std::tie(_rhs.timeLow, _rhs.timeMid, _rhs.timeHiAndVersion, _rhs.clockSeq, _rhs.node);
  }
  inline bool operator!=(const AudioUuid& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioUuid& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioUuid& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioUuid& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.AudioUuid");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioUuid{";
    _aidl_os << "timeLow: " << ::android::internal::ToString(timeLow);
    _aidl_os << ", timeMid: " << ::android::internal::ToString(timeMid);
    _aidl_os << ", timeHiAndVersion: " << ::android::internal::ToString(timeHiAndVersion);
    _aidl_os << ", clockSeq: " << ::android::internal::ToString(clockSeq);
    _aidl_os << ", node: " << ::android::internal::ToString(node);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioUuid
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
