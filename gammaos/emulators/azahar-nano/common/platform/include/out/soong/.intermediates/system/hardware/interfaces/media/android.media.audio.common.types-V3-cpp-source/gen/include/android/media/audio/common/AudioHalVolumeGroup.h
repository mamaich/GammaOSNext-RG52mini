/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/AudioHalVolumeGroup.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/AudioHalVolumeGroup.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/audio/common/AudioHalVolumeCurve.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <string>
#include <tuple>
#include <utils/String16.h>
#include <vector>

namespace android::media::audio::common {
class AudioHalVolumeCurve;
}  // namespace android::media::audio::common
namespace android {
namespace media {
namespace audio {
namespace common {
class AudioHalVolumeGroup : public ::android::Parcelable {
public:
  ::std::string name;
  int32_t minIndex = 0;
  int32_t maxIndex = 0;
  ::std::vector<::android::media::audio::common::AudioHalVolumeCurve> volumeCurves;
  inline bool operator==(const AudioHalVolumeGroup& _rhs) const {
    return std::tie(name, minIndex, maxIndex, volumeCurves) == std::tie(_rhs.name, _rhs.minIndex, _rhs.maxIndex, _rhs.volumeCurves);
  }
  inline bool operator<(const AudioHalVolumeGroup& _rhs) const {
    return std::tie(name, minIndex, maxIndex, volumeCurves) < std::tie(_rhs.name, _rhs.minIndex, _rhs.maxIndex, _rhs.volumeCurves);
  }
  inline bool operator!=(const AudioHalVolumeGroup& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioHalVolumeGroup& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioHalVolumeGroup& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioHalVolumeGroup& _rhs) const {
    return !(_rhs < *this);
  }

  enum : int32_t { INDEX_DEFERRED_TO_AUDIO_SERVICE = -1 };
  ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.AudioHalVolumeGroup");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioHalVolumeGroup{";
    _aidl_os << "name: " << ::android::internal::ToString(name);
    _aidl_os << ", minIndex: " << ::android::internal::ToString(minIndex);
    _aidl_os << ", maxIndex: " << ::android::internal::ToString(maxIndex);
    _aidl_os << ", volumeCurves: " << ::android::internal::ToString(volumeCurves);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioHalVolumeGroup
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
