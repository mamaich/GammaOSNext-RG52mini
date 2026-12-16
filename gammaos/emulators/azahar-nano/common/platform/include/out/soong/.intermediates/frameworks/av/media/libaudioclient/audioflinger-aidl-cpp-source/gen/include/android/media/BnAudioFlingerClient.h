/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/av-types-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/effect-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libshmem/shared-file-region-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioflinger-aidl-cpp-source/gen/staging/android/media/IAudioFlingerClient.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioflinger-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioflinger-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/IAudioFlingerClient.aidl
 */
#pragma once

#include <binder/IInterface.h>
#include <android/media/IAudioFlingerClient.h>
#include <android/media/BnAudioFlingerClient.h>
#include <binder/Delegate.h>


namespace android {
namespace media {
class BnAudioFlingerClient : public ::android::BnInterface<IAudioFlingerClient> {
public:
  static constexpr uint32_t TRANSACTION_ioConfigChanged = ::android::IBinder::FIRST_CALL_TRANSACTION + 0;
  static constexpr uint32_t TRANSACTION_onSupportedLatencyModesChanged = ::android::IBinder::FIRST_CALL_TRANSACTION + 1;
  explicit BnAudioFlingerClient();
  ::android::status_t onTransact(uint32_t _aidl_code, const ::android::Parcel& _aidl_data, ::android::Parcel* _aidl_reply, uint32_t _aidl_flags) override;
};  // class BnAudioFlingerClient

class IAudioFlingerClientDelegator : public BnAudioFlingerClient {
public:
  explicit IAudioFlingerClientDelegator(const ::android::sp<IAudioFlingerClient> &impl) : _aidl_delegate(impl) {}

  ::android::sp<IAudioFlingerClient> getImpl() { return _aidl_delegate; }
  ::android::binder::Status ioConfigChanged(::android::media::AudioIoConfigEvent event, const ::android::media::AudioIoDescriptor& ioDesc) override {
    return _aidl_delegate->ioConfigChanged(event, ioDesc);
  }
  ::android::binder::Status onSupportedLatencyModesChanged(int32_t output, const ::std::vector<::android::media::audio::common::AudioLatencyMode>& latencyModes) override {
    return _aidl_delegate->onSupportedLatencyModesChanged(output, latencyModes);
  }
private:
  ::android::sp<IAudioFlingerClient> _aidl_delegate;
};  // class IAudioFlingerClientDelegator
}  // namespace media
}  // namespace android
