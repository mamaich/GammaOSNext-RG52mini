/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging/android/media/AudioProfileSys.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/AudioProfileSys.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <tuple>
#include <utils/String16.h>

namespace android {
namespace media {
class AudioProfileSys : public ::android::Parcelable {
public:
  bool isDynamicFormat = false;
  bool isDynamicChannels = false;
  bool isDynamicRate = false;
  inline bool operator==(const AudioProfileSys& _rhs) const {
    return std::tie(isDynamicFormat, isDynamicChannels, isDynamicRate) == std::tie(_rhs.isDynamicFormat, _rhs.isDynamicChannels, _rhs.isDynamicRate);
  }
  inline bool operator<(const AudioProfileSys& _rhs) const {
    return std::tie(isDynamicFormat, isDynamicChannels, isDynamicRate) < std::tie(_rhs.isDynamicFormat, _rhs.isDynamicChannels, _rhs.isDynamicRate);
  }
  inline bool operator!=(const AudioProfileSys& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioProfileSys& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioProfileSys& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioProfileSys& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.AudioProfileSys");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioProfileSys{";
    _aidl_os << "isDynamicFormat: " << ::android::internal::ToString(isDynamicFormat);
    _aidl_os << ", isDynamicChannels: " << ::android::internal::ToString(isDynamicChannels);
    _aidl_os << ", isDynamicRate: " << ::android::internal::ToString(isDynamicRate);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioProfileSys
}  // namespace media
}  // namespace android
