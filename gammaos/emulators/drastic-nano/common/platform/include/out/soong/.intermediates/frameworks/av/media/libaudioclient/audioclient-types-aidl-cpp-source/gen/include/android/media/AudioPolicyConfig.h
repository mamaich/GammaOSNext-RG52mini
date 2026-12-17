/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging/android/media/AudioPolicyConfig.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/AudioPolicyConfig.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/AudioHwModule.h>
#include <android/media/SurroundSoundConfig.h>
#include <android/media/audio/common/AudioHalEngineConfig.h>
#include <android/media/audio/common/AudioMode.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <tuple>
#include <utils/String16.h>
#include <vector>

namespace android::media {
class AudioHwModule;
class SurroundSoundConfig;
}  // namespace android::media
namespace android::media::audio::common {
class AudioHalEngineConfig;
}  // namespace android::media::audio::common
namespace android {
namespace media {
class AudioPolicyConfig : public ::android::Parcelable {
public:
  ::std::vector<::android::media::AudioHwModule> modules;
  ::std::vector<::android::media::audio::common::AudioMode> supportedModes;
  ::android::media::SurroundSoundConfig surroundSoundConfig;
  ::android::media::audio::common::AudioHalEngineConfig engineConfig;
  inline bool operator==(const AudioPolicyConfig& _rhs) const {
    return std::tie(modules, supportedModes, surroundSoundConfig, engineConfig) == std::tie(_rhs.modules, _rhs.supportedModes, _rhs.surroundSoundConfig, _rhs.engineConfig);
  }
  inline bool operator<(const AudioPolicyConfig& _rhs) const {
    return std::tie(modules, supportedModes, surroundSoundConfig, engineConfig) < std::tie(_rhs.modules, _rhs.supportedModes, _rhs.surroundSoundConfig, _rhs.engineConfig);
  }
  inline bool operator!=(const AudioPolicyConfig& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AudioPolicyConfig& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AudioPolicyConfig& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AudioPolicyConfig& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.AudioPolicyConfig");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AudioPolicyConfig{";
    _aidl_os << "modules: " << ::android::internal::ToString(modules);
    _aidl_os << ", supportedModes: " << ::android::internal::ToString(supportedModes);
    _aidl_os << ", surroundSoundConfig: " << ::android::internal::ToString(surroundSoundConfig);
    _aidl_os << ", engineConfig: " << ::android::internal::ToString(engineConfig);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AudioPolicyConfig
}  // namespace media
}  // namespace android
