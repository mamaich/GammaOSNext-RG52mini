/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/MicrophoneDynamicInfo.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/MicrophoneDynamicInfo.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/audio/common/MicrophoneDynamicInfo.h>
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
class MicrophoneDynamicInfo : public ::android::Parcelable {
public:
  enum class ChannelMapping : int32_t {
    UNUSED = 0,
    DIRECT = 1,
    PROCESSED = 2,
  };
  ::std::string id;
  ::std::vector<::android::media::audio::common::MicrophoneDynamicInfo::ChannelMapping> channelMapping;
  inline bool operator==(const MicrophoneDynamicInfo& _rhs) const {
    return std::tie(id, channelMapping) == std::tie(_rhs.id, _rhs.channelMapping);
  }
  inline bool operator<(const MicrophoneDynamicInfo& _rhs) const {
    return std::tie(id, channelMapping) < std::tie(_rhs.id, _rhs.channelMapping);
  }
  inline bool operator!=(const MicrophoneDynamicInfo& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const MicrophoneDynamicInfo& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const MicrophoneDynamicInfo& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const MicrophoneDynamicInfo& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.MicrophoneDynamicInfo");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "MicrophoneDynamicInfo{";
    _aidl_os << "id: " << ::android::internal::ToString(id);
    _aidl_os << ", channelMapping: " << ::android::internal::ToString(channelMapping);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class MicrophoneDynamicInfo
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
namespace android {
namespace media {
namespace audio {
namespace common {
[[nodiscard]] static inline std::string toString(MicrophoneDynamicInfo::ChannelMapping val) {
  switch(val) {
  case MicrophoneDynamicInfo::ChannelMapping::UNUSED:
    return "UNUSED";
  case MicrophoneDynamicInfo::ChannelMapping::DIRECT:
    return "DIRECT";
  case MicrophoneDynamicInfo::ChannelMapping::PROCESSED:
    return "PROCESSED";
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
constexpr inline std::array<::android::media::audio::common::MicrophoneDynamicInfo::ChannelMapping, 3> enum_values<::android::media::audio::common::MicrophoneDynamicInfo::ChannelMapping> = {
  ::android::media::audio::common::MicrophoneDynamicInfo::ChannelMapping::UNUSED,
  ::android::media::audio::common::MicrophoneDynamicInfo::ChannelMapping::DIRECT,
  ::android::media::audio::common::MicrophoneDynamicInfo::ChannelMapping::PROCESSED,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace android
