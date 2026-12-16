/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging/android/media/EffectDescriptor.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/EffectDescriptor.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/audio/common/AudioUuid.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <string>
#include <tuple>
#include <utils/String16.h>

namespace android::media::audio::common {
class AudioUuid;
}  // namespace android::media::audio::common
namespace android {
namespace media {
class EffectDescriptor : public ::android::Parcelable {
public:
  ::android::media::audio::common::AudioUuid type;
  ::android::media::audio::common::AudioUuid uuid;
  int32_t apiVersion = 0;
  int32_t flags = 0;
  int32_t cpuLoad = 0;
  int32_t memoryUsage = 0;
  ::std::string name;
  ::std::string implementor;
  inline bool operator==(const EffectDescriptor& _rhs) const {
    return std::tie(type, uuid, apiVersion, flags, cpuLoad, memoryUsage, name, implementor) == std::tie(_rhs.type, _rhs.uuid, _rhs.apiVersion, _rhs.flags, _rhs.cpuLoad, _rhs.memoryUsage, _rhs.name, _rhs.implementor);
  }
  inline bool operator<(const EffectDescriptor& _rhs) const {
    return std::tie(type, uuid, apiVersion, flags, cpuLoad, memoryUsage, name, implementor) < std::tie(_rhs.type, _rhs.uuid, _rhs.apiVersion, _rhs.flags, _rhs.cpuLoad, _rhs.memoryUsage, _rhs.name, _rhs.implementor);
  }
  inline bool operator!=(const EffectDescriptor& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const EffectDescriptor& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const EffectDescriptor& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const EffectDescriptor& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.EffectDescriptor");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "EffectDescriptor{";
    _aidl_os << "type: " << ::android::internal::ToString(type);
    _aidl_os << ", uuid: " << ::android::internal::ToString(uuid);
    _aidl_os << ", apiVersion: " << ::android::internal::ToString(apiVersion);
    _aidl_os << ", flags: " << ::android::internal::ToString(flags);
    _aidl_os << ", cpuLoad: " << ::android::internal::ToString(cpuLoad);
    _aidl_os << ", memoryUsage: " << ::android::internal::ToString(memoryUsage);
    _aidl_os << ", name: " << ::android::internal::ToString(name);
    _aidl_os << ", implementor: " << ::android::internal::ToString(implementor);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class EffectDescriptor
}  // namespace media
}  // namespace android
