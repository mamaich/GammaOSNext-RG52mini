/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging/android/media/AudioHwModule.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/AudioHwModule.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/AudioRoute.h>
#include <android/media/audio/common/AudioPort.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <string>
#include <tuple>
#include <utils/String16.h>
#include <vector>

namespace android::media {
class AudioRoute;
}  // namespace android::media
namespace android::media::audio::common {
class AudioPort;
}  // namespace android::media::audio::common
namespace android {
namespace media {
class AudioHwModule : public ::android::Parcelable {
public:
  int32_t handle = 0;
  ::std::string name;
  ::std::vector<::android::media::audio::common::AudioPort> ports;
  ::std::vector<::android::media::AudioRoute> routes;
  inline bool operator==(const AudioHwModule& _rhs) const {
    return std::tie(handle, name, ports, routes) == std::tie(_rhs.handle, _rhs.name, _rhs.ports, _rhs.routes);
  }
  inline bool operator<(const AudioHwModule& _rhs) const {
    return std::tie(handle, name, ports, routes) < std::tie(_rhs.handle, _rhs.name, _rhs.ports, _rhs.routes);
  }
  inline bool operator!=(const AudioHwModule& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioHwModule& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioHwModule& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioHwModule& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.AudioHwModule");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioHwModule{";
    _aidl_os << "handle: " << ::android::internal::ToString(handle);
    _aidl_os << ", name: " << ::android::internal::ToString(name);
    _aidl_os << ", ports: " << ::android::internal::ToString(ports);
    _aidl_os << ", routes: " << ::android::internal::ToString(routes);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioHwModule
}  // namespace media
}  // namespace android
