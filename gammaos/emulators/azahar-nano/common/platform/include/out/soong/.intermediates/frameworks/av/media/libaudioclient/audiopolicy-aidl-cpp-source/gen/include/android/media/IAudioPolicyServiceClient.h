/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/audiopolicy-types-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/capture_state_listener-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/spatializer-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audiopolicy-aidl-cpp-source/gen/staging/android/media/IAudioPolicyServiceClient.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audiopolicy-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audiopolicy-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/IAudioPolicyServiceClient.aidl
 */
#pragma once

#include <android/media/EffectDescriptor.h>
#include <android/media/RecordClientInfo.h>
#include <android/media/audio/common/AudioConfigBase.h>
#include <android/media/audio/common/AudioSource.h>
#include <binder/IBinder.h>
#include <binder/IInterface.h>
#include <binder/Status.h>
#include <binder/Trace.h>
#include <cstdint>
#include <string>
#include <utils/StrongPointer.h>
#include <vector>

namespace android::media {
class EffectDescriptor;
class RecordClientInfo;
}  // namespace android::media
namespace android::media::audio::common {
class AudioConfigBase;
}  // namespace android::media::audio::common
namespace android {
namespace media {
class IAudioPolicyServiceClientDelegator;

class IAudioPolicyServiceClient : public ::android::IInterface {
public:
  typedef IAudioPolicyServiceClientDelegator DefaultDelegator;
  DECLARE_META_INTERFACE(AudioPolicyServiceClient)
  virtual ::android::binder::Status onAudioVolumeGroupChanged(int32_t group, int32_t flags) = 0;
  virtual ::android::binder::Status onAudioPortListUpdate() = 0;
  virtual ::android::binder::Status onAudioPatchListUpdate() = 0;
  virtual ::android::binder::Status onDynamicPolicyMixStateUpdate(const ::std::string& regId, int32_t state) = 0;
  virtual ::android::binder::Status onRecordingConfigurationUpdate(int32_t event, const ::android::media::RecordClientInfo& clientInfo, const ::android::media::audio::common::AudioConfigBase& clientConfig, const ::std::vector<::android::media::EffectDescriptor>& clientEffects, const ::android::media::audio::common::AudioConfigBase& deviceConfig, const ::std::vector<::android::media::EffectDescriptor>& effects, int32_t patchHandle, ::android::media::audio::common::AudioSource source) = 0;
  virtual ::android::binder::Status onRoutingUpdated() = 0;
  virtual ::android::binder::Status onVolumeRangeInitRequest() = 0;
};  // class IAudioPolicyServiceClient

class IAudioPolicyServiceClientDefault : public IAudioPolicyServiceClient {
public:
  ::android::IBinder* onAsBinder() override {
    return nullptr;
  }
  ::android::binder::Status onAudioVolumeGroupChanged(int32_t /*group*/, int32_t /*flags*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status onAudioPortListUpdate() override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status onAudioPatchListUpdate() override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status onDynamicPolicyMixStateUpdate(const ::std::string& /*regId*/, int32_t /*state*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status onRecordingConfigurationUpdate(int32_t /*event*/, const ::android::media::RecordClientInfo& /*clientInfo*/, const ::android::media::audio::common::AudioConfigBase& /*clientConfig*/, const ::std::vector<::android::media::EffectDescriptor>& /*clientEffects*/, const ::android::media::audio::common::AudioConfigBase& /*deviceConfig*/, const ::std::vector<::android::media::EffectDescriptor>& /*effects*/, int32_t /*patchHandle*/, ::android::media::audio::common::AudioSource /*source*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status onRoutingUpdated() override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status onVolumeRangeInitRequest() override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
};  // class IAudioPolicyServiceClientDefault
}  // namespace media
}  // namespace android
