/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging/android/media/AudioPatchFw.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/AudioPatchFw.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/AudioPortConfigFw.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <tuple>
#include <utils/String16.h>
#include <vector>

namespace android::media {
class AudioPortConfigFw;
}  // namespace android::media
namespace android {
namespace media {
class AudioPatchFw : public ::android::Parcelable {
public:
  int32_t id = 0;
  ::std::vector<::android::media::AudioPortConfigFw> sources;
  ::std::vector<::android::media::AudioPortConfigFw> sinks;
  inline bool operator==(const AudioPatchFw& _rhs) const {
    return std::tie(id, sources, sinks) == std::tie(_rhs.id, _rhs.sources, _rhs.sinks);
  }
  inline bool operator<(const AudioPatchFw& _rhs) const {
    return std::tie(id, sources, sinks) < std::tie(_rhs.id, _rhs.sources, _rhs.sinks);
  }
  inline bool operator!=(const AudioPatchFw& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioPatchFw& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioPatchFw& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioPatchFw& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.AudioPatchFw");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioPatchFw{";
    _aidl_os << "id: " << ::android::internal::ToString(id);
    _aidl_os << ", sources: " << ::android::internal::ToString(sources);
    _aidl_os << ", sinks: " << ::android::internal::ToString(sinks);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioPatchFw
}  // namespace media
}  // namespace android
