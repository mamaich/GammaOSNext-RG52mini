/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/audiopolicy-types-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/spatializer-aidl-cpp-source/gen/staging/android/media/ISpatializer.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/spatializer-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/spatializer-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/ISpatializer.aidl
 */
#pragma once

#include <android/media/ISpatializerHeadTrackingCallback.h>
#include <android/media/audio/common/HeadTracking.h>
#include <android/media/audio/common/Spatialization.h>
#include <binder/IBinder.h>
#include <binder/IInterface.h>
#include <binder/Status.h>
#include <binder/Trace.h>
#include <cstdint>
#include <optional>
#include <utils/StrongPointer.h>
#include <vector>

namespace android::media {
class ISpatializerHeadTrackingCallback;
}  // namespace android::media
namespace android {
namespace media {
class ISpatializerDelegator;

class ISpatializer : public ::android::IInterface {
public:
  typedef ISpatializerDelegator DefaultDelegator;
  DECLARE_META_INTERFACE(Spatializer)
  virtual ::android::binder::Status release() = 0;
  virtual ::android::binder::Status getSupportedLevels(::std::vector<::android::media::audio::common::Spatialization::Level>* _aidl_return) = 0;
  virtual ::android::binder::Status setLevel(::android::media::audio::common::Spatialization::Level level) = 0;
  virtual ::android::binder::Status getLevel(::android::media::audio::common::Spatialization::Level* _aidl_return) = 0;
  virtual ::android::binder::Status isHeadTrackingSupported(bool* _aidl_return) = 0;
  virtual ::android::binder::Status getSupportedHeadTrackingModes(::std::vector<::android::media::audio::common::HeadTracking::Mode>* _aidl_return) = 0;
  virtual ::android::binder::Status setDesiredHeadTrackingMode(::android::media::audio::common::HeadTracking::Mode mode) = 0;
  virtual ::android::binder::Status getActualHeadTrackingMode(::android::media::audio::common::HeadTracking::Mode* _aidl_return) = 0;
  virtual ::android::binder::Status recenterHeadTracker() = 0;
  virtual ::android::binder::Status setGlobalTransform(const ::std::vector<float>& screenToStage) = 0;
  virtual ::android::binder::Status setHeadSensor(int32_t sensorHandle) = 0;
  virtual ::android::binder::Status setScreenSensor(int32_t sensorHandle) = 0;
  virtual ::android::binder::Status setDisplayOrientation(float physicalToLogicalAngle) = 0;
  virtual ::android::binder::Status setHingeAngle(float hingeAngle) = 0;
  virtual ::android::binder::Status setFoldState(bool folded) = 0;
  virtual ::android::binder::Status getSupportedModes(::std::vector<::android::media::audio::common::Spatialization::Mode>* _aidl_return) = 0;
  virtual ::android::binder::Status registerHeadTrackingCallback(const ::android::sp<::android::media::ISpatializerHeadTrackingCallback>& callback) = 0;
  virtual ::android::binder::Status setParameter(int32_t key, const ::std::vector<uint8_t>& value) = 0;
  virtual ::android::binder::Status getParameter(int32_t key, ::std::vector<uint8_t>* value) = 0;
  virtual ::android::binder::Status getOutput(int32_t* _aidl_return) = 0;
};  // class ISpatializer

class ISpatializerDefault : public ISpatializer {
public:
  ::android::IBinder* onAsBinder() override {
    return nullptr;
  }
  ::android::binder::Status release() override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status getSupportedLevels(::std::vector<::android::media::audio::common::Spatialization::Level>* /*_aidl_return*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status setLevel(::android::media::audio::common::Spatialization::Level /*level*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status getLevel(::android::media::audio::common::Spatialization::Level* /*_aidl_return*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status isHeadTrackingSupported(bool* /*_aidl_return*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status getSupportedHeadTrackingModes(::std::vector<::android::media::audio::common::HeadTracking::Mode>* /*_aidl_return*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status setDesiredHeadTrackingMode(::android::media::audio::common::HeadTracking::Mode /*mode*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status getActualHeadTrackingMode(::android::media::audio::common::HeadTracking::Mode* /*_aidl_return*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status recenterHeadTracker() override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status setGlobalTransform(const ::std::vector<float>& /*screenToStage*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status setHeadSensor(int32_t /*sensorHandle*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status setScreenSensor(int32_t /*sensorHandle*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status setDisplayOrientation(float /*physicalToLogicalAngle*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status setHingeAngle(float /*hingeAngle*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status setFoldState(bool /*folded*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status getSupportedModes(::std::vector<::android::media::audio::common::Spatialization::Mode>* /*_aidl_return*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status registerHeadTrackingCallback(const ::android::sp<::android::media::ISpatializerHeadTrackingCallback>& /*callback*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status setParameter(int32_t /*key*/, const ::std::vector<uint8_t>& /*value*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status getParameter(int32_t /*key*/, ::std::vector<uint8_t>* /*value*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status getOutput(int32_t* /*_aidl_return*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
};  // class ISpatializerDefault
}  // namespace media
}  // namespace android
