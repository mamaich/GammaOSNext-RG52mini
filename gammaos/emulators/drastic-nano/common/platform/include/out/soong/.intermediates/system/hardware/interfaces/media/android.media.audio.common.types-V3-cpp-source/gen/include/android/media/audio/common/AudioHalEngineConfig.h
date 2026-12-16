/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp --structured --version 3 --hash 0c86a38729dd5d560fe3a0eca6aa9d8cf83efb00 -t --stability vintf --min_sdk_version 29 --ninja -d out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging/android/media/audio/common/AudioHalEngineConfig.cpp.d -h out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/include/staging -o out/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types-V3-cpp-source/gen/staging -Nsystem/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3 system/hardware/interfaces/media/aidl_api/android.media.audio.common.types/3/android/media/audio/common/AudioHalEngineConfig.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/audio/common/AudioHalCapCriterion.h>
#include <android/media/audio/common/AudioHalCapCriterionType.h>
#include <android/media/audio/common/AudioHalEngineConfig.h>
#include <android/media/audio/common/AudioHalProductStrategy.h>
#include <android/media/audio/common/AudioHalVolumeGroup.h>
#include <android/media/audio/common/AudioProductStrategyType.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <optional>
#include <tuple>
#include <utils/String16.h>
#include <vector>

namespace android::media::audio::common {
class AudioHalCapCriterion;
class AudioHalCapCriterionType;
class AudioHalProductStrategy;
class AudioHalVolumeGroup;
}  // namespace android::media::audio::common
namespace android {
namespace media {
namespace audio {
namespace common {
class AudioHalEngineConfig : public ::android::Parcelable {
public:
  class CapSpecificConfig : public ::android::Parcelable {
  public:
    ::std::vector<::android::media::audio::common::AudioHalCapCriterion> criteria;
    ::std::vector<::android::media::audio::common::AudioHalCapCriterionType> criterionTypes;
    inline bool operator==(const CapSpecificConfig& _rhs) const {
      return std::tie(criteria, criterionTypes) == std::tie(_rhs.criteria, _rhs.criterionTypes);
    }
    inline bool operator<(const CapSpecificConfig& _rhs) const {
      return std::tie(criteria, criterionTypes) < std::tie(_rhs.criteria, _rhs.criterionTypes);
    }
    inline bool operator!=(const CapSpecificConfig& _rhs) const {
      return !(*this == _rhs);
    }
    inline bool operator>(const CapSpecificConfig& _rhs) const {
      return _rhs < *this;
    }
    inline bool operator>=(const CapSpecificConfig& _rhs) const {
      return !(*this < _rhs);
    }
    inline bool operator<=(const CapSpecificConfig& _rhs) const {
      return !(_rhs < *this);
    }

    ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
    ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
    ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
    static const ::android::String16& getParcelableDescriptor() {
      static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.AudioHalEngineConfig.CapSpecificConfig");
      return DESCRIPTOR;
    }
    inline std::string toString() const {
      std::ostringstream _aidl_os;
      _aidl_os << "CapSpecificConfig{";
      _aidl_os << "criteria: " << ::android::internal::ToString(criteria);
      _aidl_os << ", criterionTypes: " << ::android::internal::ToString(criterionTypes);
      _aidl_os << "}";
      return _aidl_os.str();
    }
  };  // class CapSpecificConfig
  int32_t defaultProductStrategyId = -1;
  ::std::vector<::android::media::audio::common::AudioHalProductStrategy> productStrategies;
  ::std::vector<::android::media::audio::common::AudioHalVolumeGroup> volumeGroups;
  ::std::optional<::android::media::audio::common::AudioHalEngineConfig::CapSpecificConfig> capSpecificConfig;
  inline bool operator==(const AudioHalEngineConfig& _rhs) const {
    return std::tie(defaultProductStrategyId, productStrategies, volumeGroups, capSpecificConfig) == std::tie(_rhs.defaultProductStrategyId, _rhs.productStrategies, _rhs.volumeGroups, _rhs.capSpecificConfig);
  }
  inline bool operator<(const AudioHalEngineConfig& _rhs) const {
    return std::tie(defaultProductStrategyId, productStrategies, volumeGroups, capSpecificConfig) < std::tie(_rhs.defaultProductStrategyId, _rhs.productStrategies, _rhs.volumeGroups, _rhs.capSpecificConfig);
  }
  inline bool operator!=(const AudioHalEngineConfig& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioHalEngineConfig& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioHalEngineConfig& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioHalEngineConfig& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::Parcelable::Stability getStability() const override { return ::android::Parcelable::Stability::STABILITY_VINTF; }
  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.audio.common.AudioHalEngineConfig");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioHalEngineConfig{";
    _aidl_os << "defaultProductStrategyId: " << ::android::internal::ToString(defaultProductStrategyId);
    _aidl_os << ", productStrategies: " << ::android::internal::ToString(productStrategies);
    _aidl_os << ", volumeGroups: " << ::android::internal::ToString(volumeGroups);
    _aidl_os << ", capSpecificConfig: " << ::android::internal::ToString(capSpecificConfig);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioHalEngineConfig
}  // namespace common
}  // namespace audio
}  // namespace media
}  // namespace android
