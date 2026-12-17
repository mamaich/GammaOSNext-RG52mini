/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging/android/media/AudioPortExtSys.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/AudioPortExtSys.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/AudioPortDeviceExtSys.h>
#include <android/media/AudioPortMixExtSys.h>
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

namespace android::media {
class AudioPortDeviceExtSys;
class AudioPortMixExtSys;
}  // namespace android::media
namespace android {
namespace media {
class AudioPortExtSys : public ::android::Parcelable {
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
  static constexpr bool _not_self = !std::is_same_v<std::remove_cv_t<std::remove_reference_t<_Tp>>, AudioPortExtSys>;

  AudioPortExtSys() : _value(std::in_place_index<static_cast<size_t>(unspecified)>, bool(false)) { }

  template <typename _Tp, typename = std::enable_if_t<_not_self<_Tp>>>
  // NOLINTNEXTLINE(google-explicit-constructor)
  constexpr AudioPortExtSys(_Tp&& _arg)
      : _value(std::forward<_Tp>(_arg)) {}

  template <size_t _Np, typename... _Tp>
  constexpr explicit AudioPortExtSys(std::in_place_index_t<_Np>, _Tp&&... _args)
      : _value(std::in_place_index<_Np>, std::forward<_Tp>(_args)...) {}

  template <Tag _tag, typename... _Tp>
  static AudioPortExtSys make(_Tp&&... _args) {
    return AudioPortExtSys(std::in_place_index<static_cast<size_t>(_tag)>, std::forward<_Tp>(_args)...);
  }

  template <Tag _tag, typename _Tp, typename... _Up>
  static AudioPortExtSys make(std::initializer_list<_Tp> _il, _Up&&... _args) {
    return AudioPortExtSys(std::in_place_index<static_cast<size_t>(_tag)>, std::move(_il), std::forward<_Up>(_args)...);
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

  inline bool operator==(const AudioPortExtSys& _rhs) const {
    return _value == _rhs._value;
  }
  inline bool operator<(const AudioPortExtSys& _rhs) const {
    return _value < _rhs._value;
  }
  inline bool operator!=(const AudioPortExtSys& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioPortExtSys& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioPortExtSys& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioPortExtSys& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.AudioPortExtSys");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream os;
    os << "AudioPortExtSys{";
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
  std::variant<bool, ::android::media::AudioPortDeviceExtSys, ::android::media::AudioPortMixExtSys, int32_t> _value;
};  // class AudioPortExtSys
}  // namespace media
}  // namespace android
namespace android {
namespace media {
[[nodiscard]] static inline std::string toString(AudioPortExtSys::Tag val) {
  switch(val) {
  case AudioPortExtSys::Tag::unspecified:
    return "unspecified";
  case AudioPortExtSys::Tag::device:
    return "device";
  case AudioPortExtSys::Tag::mix:
    return "mix";
  case AudioPortExtSys::Tag::session:
    return "session";
  default:
    return std::to_string(static_cast<int32_t>(val));
  }
}
}  // namespace media
}  // namespace android
namespace android {
namespace internal {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc++17-extensions"
template <>
constexpr inline std::array<::android::media::AudioPortExtSys::Tag, 4> enum_values<::android::media::AudioPortExtSys::Tag> = {
  ::android::media::AudioPortExtSys::Tag::unspecified,
  ::android::media::AudioPortExtSys::Tag::device,
  ::android::media::AudioPortExtSys::Tag::mix,
  ::android::media::AudioPortExtSys::Tag::session,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
