/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging/android/media/AudioHalVersion.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/AudioHalVersion.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/AudioHalVersion.h>
#include <array>
#include <binder/Enums.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <string>
#include <tuple>
#include <utils/String16.h>

namespace android {
namespace media {
class AudioHalVersion : public ::android::Parcelable {
public:
  enum class Type : int32_t {
    HIDL = 0,
    AIDL = 1,
  };
  ::android::media::AudioHalVersion::Type type = ::android::media::AudioHalVersion::Type::HIDL;
  int32_t major = 0;
  int32_t minor = 0;
  inline bool operator==(const AudioHalVersion& _rhs) const {
    return std::tie(type, major, minor) == std::tie(_rhs.type, _rhs.major, _rhs.minor);
  }
  inline bool operator<(const AudioHalVersion& _rhs) const {
    return std::tie(type, major, minor) < std::tie(_rhs.type, _rhs.major, _rhs.minor);
  }
  inline bool operator!=(const AudioHalVersion& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioHalVersion& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioHalVersion& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioHalVersion& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.AudioHalVersion");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioHalVersion{";
    _aidl_os << "type: " << ::android::internal::ToString(type);
    _aidl_os << ", major: " << ::android::internal::ToString(major);
    _aidl_os << ", minor: " << ::android::internal::ToString(minor);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioHalVersion
}  // namespace media
}  // namespace android
namespace android {
namespace media {
[[nodiscard]] static inline std::string toString(AudioHalVersion::Type val) {
  switch(val) {
  case AudioHalVersion::Type::HIDL:
    return "HIDL";
  case AudioHalVersion::Type::AIDL:
    return "AIDL";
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
constexpr inline std::array<::android::media::AudioHalVersion::Type, 2> enum_values<::android::media::AudioHalVersion::Type> = {
  ::android::media::AudioHalVersion::Type::HIDL,
  ::android::media::AudioHalVersion::Type::AIDL,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
