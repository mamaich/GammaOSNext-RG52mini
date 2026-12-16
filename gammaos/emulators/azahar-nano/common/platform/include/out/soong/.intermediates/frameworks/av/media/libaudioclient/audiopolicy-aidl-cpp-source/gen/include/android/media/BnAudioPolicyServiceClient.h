/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/audiopolicy-types-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/capture_state_listener-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/spatializer-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audiopolicy-aidl-cpp-source/gen/staging/android/media/IAudioPolicyServiceClient.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audiopolicy-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audiopolicy-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/IAudioPolicyServiceClient.aidl
 */
#pragma once

#include <binder/IInterface.h>
#include <android/media/IAudioPolicyServiceClient.h>
#include <android/media/BnAudioPolicyServiceClient.h>
#include <binder/Delegate.h>


namespace android {
namespace media {
class BnAudioPolicyServiceClient : public ::android::BnInterface<IAudioPolicyServiceClient> {
public:
  static constexpr uint32_t TRANSACTION_onAudioVolumeGroupChanged = ::android::IBinder::FIRST_CALL_TRANSACTION + 0;
  static constexpr uint32_t TRANSACTION_onAudioPortListUpdate = ::android::IBinder::FIRST_CALL_TRANSACTION + 1;
  static constexpr uint32_t TRANSACTION_onAudioPatchListUpdate = ::android::IBinder::FIRST_CALL_TRANSACTION + 2;
  static constexpr uint32_t TRANSACTION_onDynamicPolicyMixStateUpdate = ::android::IBinder::FIRST_CALL_TRANSACTION + 3;
  static constexpr uint32_t TRANSACTION_onRecordingConfigurationUpdate = ::android::IBinder::FIRST_CALL_TRANSACTION + 4;
  static constexpr uint32_t TRANSACTION_onRoutingUpdated = ::android::IBinder::FIRST_CALL_TRANSACTION + 5;
  static constexpr uint32_t TRANSACTION_onVolumeRangeInitRequest = ::android::IBinder::FIRST_CALL_TRANSACTION + 6;
  explicit BnAudioPolicyServiceClient();
  ::android::status_t onTransact(uint32_t _aidl_code, const ::android::Parcel& _aidl_data, ::android::Parcel* _aidl_reply, uint32_t _aidl_flags) override;
};  // class BnAudioPolicyServiceClient

class IAudioPolicyServiceClientDelegator : public BnAudioPolicyServiceClient {
public:
  explicit IAudioPolicyServiceClientDelegator(const ::android::sp<IAudioPolicyServiceClient> &impl) : _aidl_delegate(impl) {}

  ::android::sp<IAudioPolicyServiceClient> getImpl() { return _aidl_delegate; }
  ::android::binder::Status onAudioVolumeGroupChanged(int32_t group, int32_t flags) override {
    return _aidl_delegate->onAudioVolumeGroupChanged(group, flags);
  }
  ::android::binder::Status onAudioPortListUpdate() override {
    return _aidl_delegate->onAudioPortListUpdate();
  }
  ::android::binder::Status onAudioPatchListUpdate() override {
    return _aidl_delegate->onAudioPatchListUpdate();
  }
  ::android::binder::Status onDynamicPolicyMixStateUpdate(const ::std::string& regId, int32_t state) override {
    return _aidl_delegate->onDynamicPolicyMixStateUpdate(regId, state);
  }
  ::android::binder::Status onRecordingConfigurationUpdate(int32_t event, const ::android::media::RecordClientInfo& clientInfo, const ::android::media::audio::common::AudioConfigBase& clientConfig, const ::std::vector<::android::media::EffectDescriptor>& clientEffects, const ::android::media::audio::common::AudioConfigBase& deviceConfig, const ::std::vector<::android::media::EffectDescriptor>& effects, int32_t patchHandle, ::android::media::audio::common::AudioSource source) override {
    return _aidl_delegate->onRecordingConfigurationUpdate(event, clientInfo, clientConfig, clientEffects, deviceConfig, effects, patchHandle, source);
  }
  ::android::binder::Status onRoutingUpdated() override {
    return _aidl_delegate->onRoutingUpdated();
  }
  ::android::binder::Status onVolumeRangeInitRequest() override {
    return _aidl_delegate->onVolumeRangeInitRequest();
  }
private:
  ::android::sp<IAudioPolicyServiceClient> _aidl_delegate;
};  // class IAudioPolicyServiceClientDelegator
}  // namespace media
}  // namespace android
