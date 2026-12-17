/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/av-types-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/effect-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libshmem/shared-file-region-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioflinger-aidl-cpp-source/gen/staging/android/media/IAudioFlingerClient.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioflinger-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioflinger-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/IAudioFlingerClient.aidl
 */
#pragma once

#include <android/media/AudioIoConfigEvent.h>
#include <android/media/AudioIoDescriptor.h>
#include <android/media/audio/common/AudioLatencyMode.h>
#include <binder/IBinder.h>
#include <binder/IInterface.h>
#include <binder/Status.h>
#include <binder/Trace.h>
#include <cstdint>
#include <utils/StrongPointer.h>
#include <vector>

namespace android::media {
class AudioIoDescriptor;
}  // namespace android::media
namespace android {
namespace media {
class IAudioFlingerClientDelegator;

class IAudioFlingerClient : public ::android::IInterface {
public:
  typedef IAudioFlingerClientDelegator DefaultDelegator;
  DECLARE_META_INTERFACE(AudioFlingerClient)
  virtual ::android::binder::Status ioConfigChanged(::android::media::AudioIoConfigEvent event, const ::android::media::AudioIoDescriptor& ioDesc) = 0;
  virtual ::android::binder::Status onSupportedLatencyModesChanged(int32_t output, const ::std::vector<::android::media::audio::common::AudioLatencyMode>& latencyModes) = 0;
};  // class IAudioFlingerClient

class IAudioFlingerClientDefault : public IAudioFlingerClient {
public:
  ::android::IBinder* onAsBinder() override {
    return nullptr;
  }
  ::android::binder::Status ioConfigChanged(::android::media::AudioIoConfigEvent /*event*/, const ::android::media::AudioIoDescriptor& /*ioDesc*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status onSupportedLatencyModesChanged(int32_t /*output*/, const ::std::vector<::android::media::audio::common::AudioLatencyMode>& /*latencyModes*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
};  // class IAudioFlingerClientDefault
}  // namespace media
}  // namespace android
