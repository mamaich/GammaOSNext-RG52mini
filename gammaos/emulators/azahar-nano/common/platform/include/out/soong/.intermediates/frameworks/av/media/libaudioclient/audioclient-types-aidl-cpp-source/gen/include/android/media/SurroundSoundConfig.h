/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging/android/media/SurroundSoundConfig.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/SurroundSoundConfig.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/SurroundSoundConfig.h>
#include <android/media/audio/common/AudioFormatDescription.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <tuple>
#include <utils/String16.h>
#include <vector>

namespace android::media::audio::common {
class AudioFormatDescription;
}  // namespace android::media::audio::common
namespace android {
namespace media {
class SurroundSoundConfig : public ::android::Parcelable {
public:
  class SurroundFormatFamily : public ::android::Parcelable {
  public:
    ::android::media::audio::common::AudioFormatDescription primaryFormat;
    ::std::vector<::android::media::audio::common::AudioFormatDescription> subFormats;
    inline bool operator==(const SurroundFormatFamily& _rhs) const {
      return std::tie(primaryFormat, subFormats) == std::tie(_rhs.primaryFormat, _rhs.subFormats);
    }
    inline bool operator<(const SurroundFormatFamily& _rhs) const {
      return std::tie(primaryFormat, subFormats) < std::tie(_rhs.primaryFormat, _rhs.subFormats);
    }
    inline bool operator!=(const SurroundFormatFamily& _rhs) const {
      return !(*this == _rhs);
    }
    inline bool operator>(const SurroundFormatFamily& _rhs) const {
      return _rhs < *this;
    }
    inline bool operator>=(const SurroundFormatFamily& _rhs) const {
      return !(*this < _rhs);
    }
    inline bool operator<=(const SurroundFormatFamily& _rhs) const {
      return !(_rhs < *this);
    }

    ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
    ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
    static const ::android::String16& getParcelableDescriptor() {
      static const ::android::StaticString16 DESCRIPTOR (u"android.media.SurroundSoundConfig.SurroundFormatFamily");
      return DESCRIPTOR;
    }
    inline std::string toString() const {
      std::ostringstream _aidl_os;
      _aidl_os << "SurroundFormatFamily{";
      _aidl_os << "primaryFormat: " << ::android::internal::ToString(primaryFormat);
      _aidl_os << ", subFormats: " << ::android::internal::ToString(subFormats);
      _aidl_os << "}";
      return _aidl_os.str();
    }
  };  // class SurroundFormatFamily
  ::std::vector<::android::media::SurroundSoundConfig::SurroundFormatFamily> formatFamilies;
  inline bool operator==(const SurroundSoundConfig& _rhs) const {
    return std::tie(formatFamilies) == std::tie(_rhs.formatFamilies);
  }
  inline bool operator<(const SurroundSoundConfig& _rhs) const {
    return std::tie(formatFamilies) < std::tie(_rhs.formatFamilies);
  }
  inline bool operator!=(const SurroundSoundConfig& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const SurroundSoundConfig& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const SurroundSoundConfig& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const SurroundSoundConfig& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.SurroundSoundConfig");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "SurroundSoundConfig{";
    _aidl_os << "formatFamilies: " << ::android::internal::ToString(formatFamilies);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class SurroundSoundConfig
}  // namespace media
}  // namespace android
