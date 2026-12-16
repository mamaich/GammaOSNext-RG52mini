/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging/android/media/AudioPortSys.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/AudioPortSys.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/AudioGainSys.h>
#include <android/media/AudioPortConfigFw.h>
#include <android/media/AudioPortExtSys.h>
#include <android/media/AudioPortRole.h>
#include <android/media/AudioPortType.h>
#include <android/media/AudioProfileSys.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <tuple>
#include <utils/String16.h>
#include <vector>

namespace android::media {
class AudioGainSys;
class AudioPortConfigFw;
class AudioProfileSys;
}  // namespace android::media
namespace android {
namespace media {
class AudioPortSys : public ::android::Parcelable {
public:
  ::android::media::AudioPortRole role = ::android::media::AudioPortRole(0);
  ::android::media::AudioPortType type = ::android::media::AudioPortType(0);
  ::std::vector<::android::media::AudioProfileSys> profiles;
  ::std::vector<::android::media::AudioGainSys> gains;
  ::android::media::AudioPortConfigFw activeConfig;
  ::android::media::AudioPortExtSys ext;
  inline bool operator==(const AudioPortSys& _rhs) const {
    return std::tie(role, type, profiles, gains, activeConfig, ext) == std::tie(_rhs.role, _rhs.type, _rhs.profiles, _rhs.gains, _rhs.activeConfig, _rhs.ext);
  }
  inline bool operator<(const AudioPortSys& _rhs) const {
    return std::tie(role, type, profiles, gains, activeConfig, ext) < std::tie(_rhs.role, _rhs.type, _rhs.profiles, _rhs.gains, _rhs.activeConfig, _rhs.ext);
  }
  inline bool operator!=(const AudioPortSys& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioPortSys& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioPortSys& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioPortSys& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.AudioPortSys");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioPortSys{";
    _aidl_os << "role: " << ::android::internal::ToString(role);
    _aidl_os << ", type: " << ::android::internal::ToString(type);
    _aidl_os << ", profiles: " << ::android::internal::ToString(profiles);
    _aidl_os << ", gains: " << ::android::internal::ToString(gains);
    _aidl_os << ", activeConfig: " << ::android::internal::ToString(activeConfig);
    _aidl_os << ", ext: " << ::android::internal::ToString(ext);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioPortSys
}  // namespace media
}  // namespace android
