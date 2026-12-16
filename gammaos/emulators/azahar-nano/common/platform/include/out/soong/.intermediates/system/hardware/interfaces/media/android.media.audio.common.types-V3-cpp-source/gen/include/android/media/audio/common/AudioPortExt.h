/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/AudioPortExt.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/AudioPortExt.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/audio/common/AudioPortDeviceExt.h>
#include <android/media/audio/common/AudioPortMixExt.h>
#include <array>
#include <binder/Enums.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cassert>
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <utils/String16.h>
#include <variant>

#ifndef __BIONIC__
#define __assert2(a,b,c,d) ((void)0)
#endif

namespace android::media::audio::common {
class AudioPortDeviceExt;
class AudioPortMixExt;
}  // namespace android::media::audio::common
namespace android {
namespace media {
namespace audio {
namespace common {
class AudioPortExt : public ::android::Parcelable {
public:
  enum class Tag : int32_t {
    unspecified = 0,
    device = 1,
    mix = 2,
    session = 3,
  };
  // Expose tag symbols for legacy code
  static const inline Tag unspecified = Tag::unspecified;
  static const inline Tag device = Tag::device;
  static const inline Tag mix = Tag::mix;
  static const inline Tag session = Tag::session;

  template<typename _Tp>
  static constexpr bool _not_self = !std::is_same_v<std::remove_cv_t<std::remove_reference_t<_Tp>>, AudioPortExt>;

  AudioPortExt() : _value(std::in_place_index<static_cast<size_t>(unspecified)>, bool(false)) { }

  template <typename _Tp, typename = std::enable_if_t<_not_self<_Tp>>>
  // NOLINTNEXTLINE(google-explicit-constructor)
  constexpr AudioPortExt(_Tp&& _arg)
      : _value(std::forward<_Tp>(_arg)) {}

  template <size_t _Np, typename... _Tp>
  constexpr explicit AudioPortExt(std::in_place_index_t<_Np>, _Tp&&... _args)
      : _value(std::in_place_index<_Np>, std::forward<_Tp>(_args)...) {}

  template <Tag _tag, typename... _Tp>
  static AudioPortExt make(_Tp&&... _args) {
    return AudioPortExt(std::in_place_index<static_cast<size_t>(_tag)>, std::forward<_Tp>(_args)...);
  }

  template <Tag _tag, typename _Tp, typename... _Up>
  static AudioPortExt make(std::initializer_list<_Tp> _il, _Up&&... _args) {
    return AudioPortExt(std::in_place_index<static_cast<size_t>(_tag)>, std::move(_il), std::forward<_Up>(_args)...);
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

  inline bool operator==(const AudioPortExt& _rhs) const {
    return _value == _rhs._value;
  }
  inline bool operator<(const AudioPortExt& _rhs) const {
    return _value < _rhs._value;
  }
  inline bool operator!=(const AudioPortExt& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioPortExt& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioPortExt& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioPortExt& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.AudioPortExt");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream os;
    os << "AudioPortExt{";
    switch (getTag()) {
    case unspecified: os << "unspecified: " << ::android::internal::ToString(get<unspecified>()); break;
    case device: os << "device: " << ::android::internal::ToString(get<device>()); break;
    case mix: os << "mix: " << ::android::internal::ToString(get<mix>()); break;
    case session: os << "session: " << ::android::internal::ToString(get<session>()); break;
    }
    os << "}";
    return os.str();
  }
private:
  std::variant<bool, ::android::media::audio::common::AudioPortDeviceExt, ::android::media::audio::common::AudioPortMixExt, int32_t> _value;
};  // class AudioPortExt
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
namespace android {
namespace media {
namespace audio {
namespace common {
[[nodiscard]] static inline std::string toString(AudioPortExt::Tag val) {
  switch(val) {
  case AudioPortExt::Tag::unspecified:
    return "unspecified";
  case AudioPortExt::Tag::device:
    return "device";
  case AudioPortExt::Tag::mix:
    return "mix";
  case AudioPortExt::Tag::session:
    return "session";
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
constexpr inline std::array<::android::media::audio::common::AudioPortExt::Tag, 4> enum_values<::android::media::audio::common::AudioPortExt::Tag> = {
  ::android::media::audio::common::AudioPortExt::Tag::unspecified,
  ::android::media::audio::common::AudioPortExt::Tag::device,
  ::android::media::audio::common::AudioPortExt::Tag::mix,
  ::android::media::audio::common::AudioPortExt::Tag::session,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
