/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audiopolicy-types-aidl-cpp-source/gen/staging/android/media/AudioVolumeGroup.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audiopolicy-types-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audiopolicy-types-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/AudioVolumeGroup.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/audio/common/AudioAttributes.h>
#include <android/media/audio/common/AudioStreamType.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <string>
#include <tuple>
#include <utils/String16.h>
#include <vector>

namespace android::media::audio::common {
class AudioAttributes;
}  // namespace android::media::audio::common
namespace android {
namespace media {
class AudioVolumeGroup : public ::android::Parcelable {
public:
  int32_t groupId = 0;
  ::std::string name;
  ::std::vector<::android::media::audio::common::AudioAttributes> audioAttributes;
  ::std::vector<::android::media::audio::common::AudioStreamType> streams;
  inline bool operator==(const AudioVolumeGroup& _rhs) const {
    return std::tie(groupId, name, audioAttributes, streams) == std::tie(_rhs.groupId, _rhs.name, _rhs.audioAttributes, _rhs.streams);
  }
  inline bool operator<(const AudioVolumeGroup& _rhs) const {
    return std::tie(groupId, name, audioAttributes, streams) < std::tie(_rhs.groupId, _rhs.name, _rhs.audioAttributes, _rhs.streams);
  }
  inline bool operator!=(const AudioVolumeGroup& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioVolumeGroup& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioVolumeGroup& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioVolumeGroup& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.AudioVolumeGroup");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioVolumeGroup{";
    _aidl_os << "groupId: " << ::android::internal::ToString(groupId);
    _aidl_os << ", name: " << ::android::internal::ToString(name);
    _aidl_os << ", audioAttributes: " << ::android::internal::ToString(audioAttributes);
    _aidl_os << ", streams: " << ::android::internal::ToString(streams);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioVolumeGroup
}  // namespace media
}  // namespace android
