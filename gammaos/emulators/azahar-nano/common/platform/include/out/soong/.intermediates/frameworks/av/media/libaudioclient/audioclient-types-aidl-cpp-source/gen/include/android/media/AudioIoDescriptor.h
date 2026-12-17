/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging/android/media/AudioIoDescriptor.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/AudioIoDescriptor.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/AudioPatchFw.h>
#include <android/media/audio/common/AudioChannelLayout.h>
#include <android/media/audio/common/AudioFormatDescription.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <tuple>
#include <utils/String16.h>

namespace android::media {
class AudioPatchFw;
}  // namespace android::media
namespace android::media::audio::common {
class AudioFormatDescription;
}  // namespace android::media::audio::common
namespace android {
namespace media {
class AudioIoDescriptor : public ::android::Parcelable {
public:
  int32_t ioHandle = 0;
  ::android::media::AudioPatchFw patch;
  bool isInput = false;
  int32_t samplingRate = 0;
  ::android::media::audio::common::AudioFormatDescription format;
  ::android::media::audio::common::AudioChannelLayout channelMask;
  int64_t frameCount = 0L;
  int64_t frameCountHAL = 0L;
  int32_t latency = 0;
  int32_t portId = 0;
  inline bool operator==(const AudioIoDescriptor& _rhs) const {
    return std::tie(ioHandle, patch, isInput, samplingRate, format, channelMask, frameCount, frameCountHAL, latency, portId) == std::tie(_rhs.ioHandle, _rhs.patch, _rhs.isInput, _rhs.samplingRate, _rhs.format, _rhs.channelMask, _rhs.frameCount, _rhs.frameCountHAL, _rhs.latency, _rhs.portId);
  }
  inline bool operator<(const AudioIoDescriptor& _rhs) const {
    return std::tie(ioHandle, patch, isInput, samplingRate, format, channelMask, frameCount, frameCountHAL, latency, portId) < std::tie(_rhs.ioHandle, _rhs.patch, _rhs.isInput, _rhs.samplingRate, _rhs.format, _rhs.channelMask, _rhs.frameCount, _rhs.frameCountHAL, _rhs.latency, _rhs.portId);
  }
  inline bool operator!=(const AudioIoDescriptor& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioIoDescriptor& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioIoDescriptor& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioIoDescriptor& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.AudioIoDescriptor");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioIoDescriptor{";
    _aidl_os << "ioHandle: " << ::android::internal::ToString(ioHandle);
    _aidl_os << ", patch: " << ::android::internal::ToString(patch);
    _aidl_os << ", isInput: " << ::android::internal::ToString(isInput);
    _aidl_os << ", samplingRate: " << ::android::internal::ToString(samplingRate);
    _aidl_os << ", format: " << ::android::internal::ToString(format);
    _aidl_os << ", channelMask: " << ::android::internal::ToString(channelMask);
    _aidl_os << ", frameCount: " << ::android::internal::ToString(frameCount);
    _aidl_os << ", frameCountHAL: " << ::android::internal::ToString(frameCountHAL);
    _aidl_os << ", latency: " << ::android::internal::ToString(latency);
    _aidl_os << ", portId: " << ::android::internal::ToString(portId);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioIoDescriptor
}  // namespace media
}  // namespace android
