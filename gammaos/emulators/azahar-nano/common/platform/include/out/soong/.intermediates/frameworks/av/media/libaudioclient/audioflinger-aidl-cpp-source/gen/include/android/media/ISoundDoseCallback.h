/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/av-types-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/effect-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libshmem/shared-file-region-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioflinger-aidl-cpp-source/gen/staging/android/media/ISoundDoseCallback.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioflinger-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioflinger-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/ISoundDoseCallback.aidl
 */
#pragma once

#include <android/media/SoundDoseRecord.h>
#include <binder/IBinder.h>
#include <binder/IInterface.h>
#include <binder/Status.h>
#include <binder/Trace.h>
#include <cstdint>
#include <utils/StrongPointer.h>
#include <vector>

namespace android::media {
class SoundDoseRecord;
}  // namespace android::media
namespace android {
namespace media {
class ISoundDoseCallbackDelegator;

class ISoundDoseCallback : public ::android::IInterface {
public:
  typedef ISoundDoseCallbackDelegator DefaultDelegator;
  DECLARE_META_INTERFACE(SoundDoseCallback)
  virtual ::android::binder::Status onMomentaryExposure(float currentMel, int32_t deviceId) = 0;
  virtual ::android::binder::Status onNewCsdValue(float currentCsd, const ::std::vector<::android::media::SoundDoseRecord>& records) = 0;
};  // class ISoundDoseCallback

class ISoundDoseCallbackDefault : public ISoundDoseCallback {
public:
  ::android::IBinder* onAsBinder() override {
    return nullptr;
  }
  ::android::binder::Status onMomentaryExposure(float /*currentMel*/, int32_t /*deviceId*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status onNewCsdValue(float /*currentCsd*/, const ::std::vector<::android::media::SoundDoseRecord>& /*records*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
};  // class ISoundDoseCallbackDefault
}  // namespace media
}  // namespace android
