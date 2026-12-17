/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/AudioAttributes.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/AudioAttributes.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/audio/common/AudioContentType.h>
#include <android/media/audio/common/AudioFlag.h>
#include <android/media/audio/common/AudioSource.h>
#include <android/media/audio/common/AudioUsage.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <string>
#include <tuple>
#include <utils/String16.h>
#include <vector>

namespace android {
namespace media {
namespace audio {
namespace common {
class AudioAttributes : public ::android::Parcelable {
public:
  ::android::media::audio::common::AudioContentType contentType = ::android::media::audio::common::AudioContentType::UNKNOWN;
  ::android::media::audio::common::AudioUsage usage = ::android::media::audio::common::AudioUsage::UNKNOWN;
  ::android::media::audio::common::AudioSource source = ::android::media::audio::common::AudioSource::DEFAULT;
  int32_t flags = 0;
  ::std::vector<::std::string> tags;
  inline bool operator==(const AudioAttributes& _rhs) const {
    return std::tie(contentType, usage, source, flags, tags) == std::tie(_rhs.contentType, _rhs.usage, _rhs.source, _rhs.flags, _rhs.tags);
  }
  inline bool operator<(const AudioAttributes& _rhs) const {
    return std::tie(contentType, usage, source, flags, tags) < std::tie(_rhs.contentType, _rhs.usage, _rhs.source, _rhs.flags, _rhs.tags);
  }
  inline bool operator!=(const AudioAttributes& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioAttributes& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioAttributes& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioAttributes& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.AudioAttributes");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioAttributes{";
    _aidl_os << "contentType: " << ::android::internal::ToString(contentType);
    _aidl_os << ", usage: " << ::android::internal::ToString(usage);
    _aidl_os << ", source: " << ::android::internal::ToString(source);
    _aidl_os << ", flags: " << ::android::internal::ToString(flags);
    _aidl_os << ", tags: " << ::android::internal::ToString(tags);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioAttributes
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
