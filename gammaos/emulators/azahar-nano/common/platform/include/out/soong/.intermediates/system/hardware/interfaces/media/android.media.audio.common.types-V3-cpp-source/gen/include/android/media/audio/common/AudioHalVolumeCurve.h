/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/AudioHalVolumeCurve.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/AudioHalVolumeCurve.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/audio/common/AudioHalVolumeCurve.h>
#include <array>
#include <binder/Enums.h>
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
class AudioHalVolumeCurve : public ::android::Parcelable {
public:
  enum class DeviceCategory : int8_t {
    HEADSET = 0,
    SPEAKER = 1,
    EARPIECE = 2,
    EXT_MEDIA = 3,
    HEARING_AID = 4,
  };
  class CurvePoint : public ::android::Parcelable {
  public:
    int8_t index = 0;
    int32_t attenuationMb = 0;
    inline bool operator==(const CurvePoint& _rhs) const {
      return std::tie(index, attenuationMb) == std::tie(_rhs.index, _rhs.attenuationMb);
    }
    inline bool operator<(const CurvePoint& _rhs) const {
      return std::tie(index, attenuationMb) < std::tie(_rhs.index, _rhs.attenuationMb);
    }
    inline bool operator!=(const CurvePoint& _rhs) const {
      return !(*this == _rhs);
    }
    inline bool operator>(const CurvePoint& _rhs) const {
      return _rhs < *this;
    }
    inline bool operator>=(const CurvePoint& _rhs) const {
      return !(*this < _rhs);
    }
    inline bool operator<=(const CurvePoint& _rhs) const {
      return !(_rhs < *this);
    }

    enum : int8_t { MIN_INDEX = 0 };
    enum : int8_t { MAX_INDEX = 100 };
    ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
    ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
    ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
    static const ::android::String16& getParcelableDescriptor() {
      static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.AudioHalVolumeCurve.CurvePoint");
      return DESCRIPTOR;
    }
    inline std::string toString() const {
      std::ostringstream _aidl_os;
      _aidl_os << "CurvePoint{";
      _aidl_os << "index: " << ::android::internal::ToString(index);
      _aidl_os << ", attenuationMb: " << ::android::internal::ToString(attenuationMb);
      _aidl_os << "}";
      return _aidl_os.str();
    }
  };  // class CurvePoint
  ::android::media::audio::common::AudioHalVolumeCurve::DeviceCategory deviceCategory = ::android::media::audio::common::AudioHalVolumeCurve::DeviceCategory::SPEAKER;
  ::std::vector<::android::media::audio::common::AudioHalVolumeCurve::CurvePoint> curvePoints;
  inline bool operator==(const AudioHalVolumeCurve& _rhs) const {
    return std::tie(deviceCategory, curvePoints) == std::tie(_rhs.deviceCategory, _rhs.curvePoints);
  }
  inline bool operator<(const AudioHalVolumeCurve& _rhs) const {
    return std::tie(deviceCategory, curvePoints) < std::tie(_rhs.deviceCategory, _rhs.curvePoints);
  }
  inline bool operator!=(const AudioHalVolumeCurve& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioHalVolumeCurve& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioHalVolumeCurve& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioHalVolumeCurve& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.AudioHalVolumeCurve");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioHalVolumeCurve{";
    _aidl_os << "deviceCategory: " << ::android::internal::ToString(deviceCategory);
    _aidl_os << ", curvePoints: " << ::android::internal::ToString(curvePoints);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioHalVolumeCurve
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
namespace android {
namespace media {
namespace audio {
namespace common {
[[nodiscard]] static inline std::string toString(AudioHalVolumeCurve::DeviceCategory val) {
  switch(val) {
  case AudioHalVolumeCurve::DeviceCategory::HEADSET:
    return "HEADSET";
  case AudioHalVolumeCurve::DeviceCategory::SPEAKER:
    return "SPEAKER";
  case AudioHalVolumeCurve::DeviceCategory::EARPIECE:
    return "EARPIECE";
  case AudioHalVolumeCurve::DeviceCategory::EXT_MEDIA:
    return "EXT_MEDIA";
  case AudioHalVolumeCurve::DeviceCategory::HEARING_AID:
    return "HEARING_AID";
  default:
    return std::to_string(static_cast<int8_t>(val));
  }
}
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
namespace android {
namespace internal {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc++17-extensions"
template <>
constexpr inline std::array<::android::media::audio::common::AudioHalVolumeCurve::DeviceCategory, 5> enum_values<::android::media::audio::common::AudioHalVolumeCurve::DeviceCategory> = {
  ::android::media::audio::common::AudioHalVolumeCurve::DeviceCategory::HEADSET,
  ::android::media::audio::common::AudioHalVolumeCurve::DeviceCategory::SPEAKER,
  ::android::media::audio::common::AudioHalVolumeCurve::DeviceCategory::EARPIECE,
  ::android::media::audio::common::AudioHalVolumeCurve::DeviceCategory::EXT_MEDIA,
  ::android::media::audio::common::AudioHalVolumeCurve::DeviceCategory::HEARING_AID,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
