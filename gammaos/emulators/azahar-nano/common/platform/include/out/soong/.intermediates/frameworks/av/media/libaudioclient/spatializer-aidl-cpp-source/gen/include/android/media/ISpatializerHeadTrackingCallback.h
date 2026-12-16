/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/audiopolicy-types-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/spatializer-aidl-cpp-source/gen/staging/android/media/ISpatializerHeadTrackingCallback.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/spatializer-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/spatializer-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/ISpatializerHeadTrackingCallback.aidl
 */
#pragma once

#include <android/media/audio/common/HeadTracking.h>
#include <binder/IBinder.h>
#include <binder/IInterface.h>
#include <binder/Status.h>
#include <binder/Trace.h>
#include <utils/StrongPointer.h>
#include <vector>

namespace android {
namespace media {
class ISpatializerHeadTrackingCallbackDelegator;

class ISpatializerHeadTrackingCallback : public ::android::IInterface {
public:
  typedef ISpatializerHeadTrackingCallbackDelegator DefaultDelegator;
  DECLARE_META_INTERFACE(SpatializerHeadTrackingCallback)
  virtual ::android::binder::Status onHeadTrackingModeChanged(::android::media::audio::common::HeadTracking::Mode mode) = 0;
  virtual ::android::binder::Status onHeadToSoundStagePoseUpdated(const ::std::vector<float>& headToStage) = 0;
};  // class ISpatializerHeadTrackingCallback

class ISpatializerHeadTrackingCallbackDefault : public ISpatializerHeadTrackingCallback {
public:
  ::android::IBinder* onAsBinder() override {
    return nullptr;
  }
  ::android::binder::Status onHeadTrackingModeChanged(::android::media::audio::common::HeadTracking::Mode /*mode*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status onHeadToSoundStagePoseUpdated(const ::std::vector<float>& /*headToStage*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
};  // class ISpatializerHeadTrackingCallbackDefault
}  // namespace media
}  // namespace android
