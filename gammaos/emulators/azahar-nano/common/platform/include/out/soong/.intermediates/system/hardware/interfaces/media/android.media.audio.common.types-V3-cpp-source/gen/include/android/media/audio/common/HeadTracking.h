/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/HeadTracking.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/HeadTracking.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <array>
#include <binder/Enums.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cassert>
#include <cstdint>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <utils/String16.h>
#include <variant>

#ifndef __BIONIC__
#define __assert2(a,b,c,d) ((void)0)
#endif

namespace android {
namespace media {
namespace audio {
namespace common {
class HeadTracking : public ::android::Parcelable {
public:
  enum class Mode : int8_t {
    OTHER = 0,
    DISABLED = 1,
    RELATIVE_WORLD = 2,
    RELATIVE_SCREEN = 3,
  };
  enum class ConnectionMode : int8_t {
    FRAMEWORK_PROCESSED = 0,
    DIRECT_TO_SENSOR_SW = 1,
    DIRECT_TO_SENSOR_TUNNEL = 2,
  };
  class SensorData : public ::android::Parcelable {
  public:
    enum class Tag : int32_t {
      headToStage = 0,
    };
    // Expose tag symbols for legacy code
    static const inline Tag headToStage = Tag::headToStage;

    template<typename _Tp>
    static constexpr bool _not_self = !std::is_same_v<std::remove_cv_t<std::remove_reference_t<_Tp>>, SensorData>;

    SensorData() : _value(std::in_place_index<static_cast<size_t>(headToStage)>, std::array<float, 6>({{0.000000f, 0.000000f, 0.000000f, 0.000000f, 0.000000f, 0.000000f}})) { }

    template <typename _Tp, typename = std::enable_if_t<_not_self<_Tp>>>
    // NOLINTNEXTLINE(google-explicit-constructor)
    constexpr SensorData(_Tp&& _arg)
        : _value(std::forward<_Tp>(_arg)) {}

    template <size_t _Np, typename... _Tp>
    constexpr explicit SensorData(std::in_place_index_t<_Np>, _Tp&&... _args)
        : _value(std::in_place_index<_Np>, std::forward<_Tp>(_args)...) {}

    template <Tag _tag, typename... _Tp>
    static SensorData make(_Tp&&... _args) {
      return SensorData(std::in_place_index<static_cast<size_t>(_tag)>, std::forward<_Tp>(_args)...);
    }

    template <Tag _tag, typename _Tp, typename... _Up>
    static SensorData make(std::initializer_list<_Tp> _il, _Up&&... _args) {
      return SensorData(std::in_place_index<static_cast<size_t>(_tag)>, std::move(_il), std::forward<_Up>(_args)...);
    }

    Tag getTag() const {
      return static_cast<Tag>(_value.index());
    }

    template <Tag _tag>
    const auto& get() const {
      if (getTag() != _tag) { __assert2(__FILE__, __LINE__, __PRETTY_FUNCTION__, "bad access: a wrong tag"); }
      return std::get<static_cast<size_t>(_tag)>(_value);
    }

    template <Tag _tag>
    auto& get() {
      if (getTag() != _tag) { __assert2(__FILE__, __LINE__, __PRETTY_FUNCTION__, "bad access: a wrong tag"); }
      return std::get<static_cast<size_t>(_tag)>(_value);
    }

    template <Tag _tag, typename... _Tp>
    void set(_Tp&&... _args) {
      _value.emplace<static_cast<size_t>(_tag)>(std::forward<_Tp>(_args)...);
    }

    inline bool operator==(const SensorData& _rhs) const {
      return _value == _rhs._value;
    }
    inline bool operator<(const SensorData& _rhs) const {
      return _value < _rhs._value;
    }
    inline bool operator!=(const SensorData& _rhs) const {
      return !(*this == _rhs);
    }
    inline bool operator>(const SensorData& _rhs) const {
      return _rhs < *this;
    }
    inline bool operator>=(const SensorData& _rhs) const {
      return !(*this < _rhs);
    }
    inline bool operator<=(const SensorData& _rhs) const {
      return !(_rhs < *this);
    }

    ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
    ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
    ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
    static const ::android::String16& getParcelableDescriptor() {
      static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.HeadTracking.SensorData");
      return DESCRIPTOR;
    }
    inline std::string toString() const {
      std::ostringstream os;
      os << "SensorData{";
      switch (getTag()) {
      case headToStage: os << "headToStage: " << ::android::internal::ToString(get<headToStage>()); break;
      }
      os << "}";
      return os.str();
    }
  private:
    std::variant<std::array<float, 6>> _value;
  };  // class SensorData
  inline bool operator==(const HeadTracking&) const {
    return std::tie() == std::tie();
  }
  inline bool operator<(const HeadTracking&) const {
    return std::tie() < std::tie();
  }
  inline bool operator!=(const HeadTracking& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const HeadTracking& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const HeadTracking& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const HeadTracking& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.HeadTracking");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "HeadTracking{";
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class HeadTracking
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
namespace android {
namespace media {
namespace audio {
namespace common {
[[nodiscard]] static inline std::string toString(HeadTracking::Mode val) {
  switch(val) {
  case HeadTracking::Mode::OTHER:
    return "OTHER";
  case HeadTracking::Mode::DISABLED:
    return "DISABLED";
  case HeadTracking::Mode::RELATIVE_WORLD:
    return "RELATIVE_WORLD";
  case HeadTracking::Mode::RELATIVE_SCREEN:
    return "RELATIVE_SCREEN";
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
constexpr inline std::array<::android::media::audio::common::HeadTracking::Mode, 4> enum_values<::android::media::audio::common::HeadTracking::Mode> = {
  ::android::media::audio::common::HeadTracking::Mode::OTHER,
  ::android::media::audio::common::HeadTracking::Mode::DISABLED,
  ::android::media::audio::common::HeadTracking::Mode::RELATIVE_WORLD,
  ::android::media::audio::common::HeadTracking::Mode::RELATIVE_SCREEN,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
namespace android {
namespace media {
namespace audio {
namespace common {
[[nodiscard]] static inline std::string toString(HeadTracking::ConnectionMode val) {
  switch(val) {
  case HeadTracking::ConnectionMode::FRAMEWORK_PROCESSED:
    return "FRAMEWORK_PROCESSED";
  case HeadTracking::ConnectionMode::DIRECT_TO_SENSOR_SW:
    return "DIRECT_TO_SENSOR_SW";
  case HeadTracking::ConnectionMode::DIRECT_TO_SENSOR_TUNNEL:
    return "DIRECT_TO_SENSOR_TUNNEL";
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
constexpr inline std::array<::android::media::audio::common::HeadTracking::ConnectionMode, 3> enum_values<::android::media::audio::common::HeadTracking::ConnectionMode> = {
  ::android::media::audio::common::HeadTracking::ConnectionMode::FRAMEWORK_PROCESSED,
  ::android::media::audio::common::HeadTracking::ConnectionMode::DIRECT_TO_SENSOR_SW,
  ::android::media::audio::common::HeadTracking::ConnectionMode::DIRECT_TO_SENSOR_TUNNEL,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
namespace android {
namespace media {
namespace audio {
namespace common {
[[nodiscard]] static inline std::string toString(HeadTracking::SensorData::Tag val) {
  switch(val) {
  case HeadTracking::SensorData::Tag::headToStage:
    return "headToStage";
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
constexpr inline std::array<::android::media::audio::common::HeadTracking::SensorData::Tag, 1> enum_values<::android::media::audio::common::HeadTracking::SensorData::Tag> = {
  ::android::media::audio::common::HeadTracking::SensorData::Tag::headToStage,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
