/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/MicrophoneInfo.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/MicrophoneInfo.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/audio/common/AudioDevice.h>
#include <android/media/audio/common/MicrophoneInfo.h>
#include <array>
#include <binder/Enums.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <utils/String16.h>
#include <vector>

namespace android::media::audio::common {
class AudioDevice;
}  // namespace android::media::audio::common
namespace android {
namespace media {
namespace audio {
namespace common {
class MicrophoneInfo : public ::android::Parcelable {
public:
  enum class Location : int32_t {
    UNKNOWN = 0,
    MAINBODY = 1,
    MAINBODY_MOVABLE = 2,
    PERIPHERAL = 3,
  };
  class Sensitivity : public ::android::Parcelable {
  public:
    float leveldBFS = 0.000000f;
    float maxSpldB = 0.000000f;
    float minSpldB = 0.000000f;
    inline bool operator==(const Sensitivity& _rhs) const {
      return std::tie(leveldBFS, maxSpldB, minSpldB) == std::tie(_rhs.leveldBFS, _rhs.maxSpldB, _rhs.minSpldB);
    }
    inline bool operator<(const Sensitivity& _rhs) const {
      return std::tie(leveldBFS, maxSpldB, minSpldB) < std::tie(_rhs.leveldBFS, _rhs.maxSpldB, _rhs.minSpldB);
    }
    inline bool operator!=(const Sensitivity& _rhs) const {
      return !(*this == _rhs);
    }
    inline bool operator>(const Sensitivity& _rhs) const {
      return _rhs < *this;
    }
    inline bool operator>=(const Sensitivity& _rhs) const {
      return !(*this < _rhs);
    }
    inline bool operator<=(const Sensitivity& _rhs) const {
      return !(_rhs < *this);
    }

    ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
    ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
    ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
    static const ::android::String16& getParcelableDescriptor() {
      static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.MicrophoneInfo.Sensitivity");
      return DESCRIPTOR;
    }
    inline std::string toString() const {
      std::ostringstream _aidl_os;
      _aidl_os << "Sensitivity{";
      _aidl_os << "leveldBFS: " << ::android::internal::ToString(leveldBFS);
      _aidl_os << ", maxSpldB: " << ::android::internal::ToString(maxSpldB);
      _aidl_os << ", minSpldB: " << ::android::internal::ToString(minSpldB);
      _aidl_os << "}";
      return _aidl_os.str();
    }
  };  // class Sensitivity
  enum class Directionality : int32_t {
    UNKNOWN = 0,
    OMNI = 1,
    BI_DIRECTIONAL = 2,
    CARDIOID = 3,
    HYPER_CARDIOID = 4,
    SUPER_CARDIOID = 5,
  };
  class FrequencyResponsePoint : public ::android::Parcelable {
  public:
    float frequencyHz = 0.000000f;
    float leveldB = 0.000000f;
    inline bool operator==(const FrequencyResponsePoint& _rhs) const {
      return std::tie(frequencyHz, leveldB) == std::tie(_rhs.frequencyHz, _rhs.leveldB);
    }
    inline bool operator<(const FrequencyResponsePoint& _rhs) const {
      return std::tie(frequencyHz, leveldB) < std::tie(_rhs.frequencyHz, _rhs.leveldB);
    }
    inline bool operator!=(const FrequencyResponsePoint& _rhs) const {
      return !(*this == _rhs);
    }
    inline bool operator>(const FrequencyResponsePoint& _rhs) const {
      return _rhs < *this;
    }
    inline bool operator>=(const FrequencyResponsePoint& _rhs) const {
      return !(*this < _rhs);
    }
    inline bool operator<=(const FrequencyResponsePoint& _rhs) const {
      return !(_rhs < *this);
    }

    ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
    ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
    ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
    static const ::android::String16& getParcelableDescriptor() {
      static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.MicrophoneInfo.FrequencyResponsePoint");
      return DESCRIPTOR;
    }
    inline std::string toString() const {
      std::ostringstream _aidl_os;
      _aidl_os << "FrequencyResponsePoint{";
      _aidl_os << "frequencyHz: " << ::android::internal::ToString(frequencyHz);
      _aidl_os << ", leveldB: " << ::android::internal::ToString(leveldB);
      _aidl_os << "}";
      return _aidl_os.str();
    }
  };  // class FrequencyResponsePoint
  class Coordinate : public ::android::Parcelable {
  public:
    float x = 0.000000f;
    float y = 0.000000f;
    float z = 0.000000f;
    inline bool operator==(const Coordinate& _rhs) const {
      return std::tie(x, y, z) == std::tie(_rhs.x, _rhs.y, _rhs.z);
    }
    inline bool operator<(const Coordinate& _rhs) const {
      return std::tie(x, y, z) < std::tie(_rhs.x, _rhs.y, _rhs.z);
    }
    inline bool operator!=(const Coordinate& _rhs) const {
      return !(*this == _rhs);
    }
    inline bool operator>(const Coordinate& _rhs) const {
      return _rhs < *this;
    }
    inline bool operator>=(const Coordinate& _rhs) const {
      return !(*this < _rhs);
    }
    inline bool operator<=(const Coordinate& _rhs) const {
      return !(_rhs < *this);
    }

    ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
    ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
    ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
    static const ::android::String16& getParcelableDescriptor() {
      static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.MicrophoneInfo.Coordinate");
      return DESCRIPTOR;
    }
    inline std::string toString() const {
      std::ostringstream _aidl_os;
      _aidl_os << "Coordinate{";
      _aidl_os << "x: " << ::android::internal::ToString(x);
      _aidl_os << ", y: " << ::android::internal::ToString(y);
      _aidl_os << ", z: " << ::android::internal::ToString(z);
      _aidl_os << "}";
      return _aidl_os.str();
    }
  };  // class Coordinate
  ::std::string id;
  ::android::media::audio::common::AudioDevice device;
  ::android::media::audio::common::MicrophoneInfo::Location location = ::android::media::audio::common::MicrophoneInfo::Location::UNKNOWN;
  int32_t group = -1;
  int32_t indexInTheGroup = -1;
  ::std::optional<::android::media::audio::common::MicrophoneInfo::Sensitivity> sensitivity;
  ::android::media::audio::common::MicrophoneInfo::Directionality directionality = ::android::media::audio::common::MicrophoneInfo::Directionality::UNKNOWN;
  ::std::vector<::android::media::audio::common::MicrophoneInfo::FrequencyResponsePoint> frequencyResponse;
  ::std::optional<::android::media::audio::common::MicrophoneInfo::Coordinate> position;
  ::std::optional<::android::media::audio::common::MicrophoneInfo::Coordinate> orientation;
  inline bool operator==(const MicrophoneInfo& _rhs) const {
    return std::tie(id, device, location, group, indexInTheGroup, sensitivity, directionality, frequencyResponse, position, orientation) == std::tie(_rhs.id, _rhs.device, _rhs.location, _rhs.group, _rhs.indexInTheGroup, _rhs.sensitivity, _rhs.directionality, _rhs.frequencyResponse, _rhs.position, _rhs.orientation);
  }
  inline bool operator<(const MicrophoneInfo& _rhs) const {
    return std::tie(id, device, location, group, indexInTheGroup, sensitivity, directionality, frequencyResponse, position, orientation) < std::tie(_rhs.id, _rhs.device, _rhs.location, _rhs.group, _rhs.indexInTheGroup, _rhs.sensitivity, _rhs.directionality, _rhs.frequencyResponse, _rhs.position, _rhs.orientation);
  }
  inline bool operator!=(const MicrophoneInfo& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const MicrophoneInfo& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const MicrophoneInfo& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const MicrophoneInfo& _rhs) const {
    return !(_rhs < *this);
  }

  enum : int32_t { GROUP_UNKNOWN = -1 };
  enum : int32_t { INDEX_IN_THE_GROUP_UNKNOWN = -1 };
  ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.MicrophoneInfo");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "MicrophoneInfo{";
    _aidl_os << "id: " << ::android::internal::ToString(id);
    _aidl_os << ", device: " << ::android::internal::ToString(device);
    _aidl_os << ", location: " << ::android::internal::ToString(location);
    _aidl_os << ", group: " << ::android::internal::ToString(group);
    _aidl_os << ", indexInTheGroup: " << ::android::internal::ToString(indexInTheGroup);
    _aidl_os << ", sensitivity: " << ::android::internal::ToString(sensitivity);
    _aidl_os << ", directionality: " << ::android::internal::ToString(directionality);
    _aidl_os << ", frequencyResponse: " << ::android::internal::ToString(frequencyResponse);
    _aidl_os << ", position: " << ::android::internal::ToString(position);
    _aidl_os << ", orientation: " << ::android::internal::ToString(orientation);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class MicrophoneInfo
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
namespace android {
namespace media {
namespace audio {
namespace common {
[[nodiscard]] static inline std::string toString(MicrophoneInfo::Location val) {
  switch(val) {
  case MicrophoneInfo::Location::UNKNOWN:
    return "UNKNOWN";
  case MicrophoneInfo::Location::MAINBODY:
    return "MAINBODY";
  case MicrophoneInfo::Location::MAINBODY_MOVABLE:
    return "MAINBODY_MOVABLE";
  case MicrophoneInfo::Location::PERIPHERAL:
    return "PERIPHERAL";
  default:
    return std::to_string(static_cast<int32_t>(val));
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
constexpr inline std::array<::android::media::audio::common::MicrophoneInfo::Location, 4> enum_values<::android::media::audio::common::MicrophoneInfo::Location> = {
  ::android::media::audio::common::MicrophoneInfo::Location::UNKNOWN,
  ::android::media::audio::common::MicrophoneInfo::Location::MAINBODY,
  ::android::media::audio::common::MicrophoneInfo::Location::MAINBODY_MOVABLE,
  ::android::media::audio::common::MicrophoneInfo::Location::PERIPHERAL,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
namespace android {
namespace media {
namespace audio {
namespace common {
[[nodiscard]] static inline std::string toString(MicrophoneInfo::Directionality val) {
  switch(val) {
  case MicrophoneInfo::Directionality::UNKNOWN:
    return "UNKNOWN";
  case MicrophoneInfo::Directionality::OMNI:
    return "OMNI";
  case MicrophoneInfo::Directionality::BI_DIRECTIONAL:
    return "BI_DIRECTIONAL";
  case MicrophoneInfo::Directionality::CARDIOID:
    return "CARDIOID";
  case MicrophoneInfo::Directionality::HYPER_CARDIOID:
    return "HYPER_CARDIOID";
  case MicrophoneInfo::Directionality::SUPER_CARDIOID:
    return "SUPER_CARDIOID";
  default:
    return std::to_string(static_cast<int32_t>(val));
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
constexpr inline std::array<::android::media::audio::common::MicrophoneInfo::Directionality, 6> enum_values<::android::media::audio::common::MicrophoneInfo::Directionality> = {
  ::android::media::audio::common::MicrophoneInfo::Directionality::UNKNOWN,
  ::android::media::audio::common::MicrophoneInfo::Directionality::OMNI,
  ::android::media::audio::common::MicrophoneInfo::Directionality::BI_DIRECTIONAL,
  ::android::media::audio::common::MicrophoneInfo::Directionality::CARDIOID,
  ::android::media::audio::common::MicrophoneInfo::Directionality::HYPER_CARDIOID,
  ::android::media::audio::common::MicrophoneInfo::Directionality::SUPER_CARDIOID,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
