/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/av-types-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/effect-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libshmem/shared-file-region-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audioflinger-aidl-cpp-source/gen/staging/android/media/ISoundDose.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audioflinger-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audioflinger-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/ISoundDose.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/ISoundDose.h>
#include <android/media/SoundDoseRecord.h>
#include <binder/IBinder.h>
#include <binder/IInterface.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <binder/Trace.h>
#include <cstdint>
#include <string>
#include <tuple>
#include <utils/String16.h>
#include <utils/StrongPointer.h>
#include <vector>

namespace android::media {
class SoundDoseRecord;
}  // namespace android::media
namespace android {
namespace media {
class ISoundDoseDelegator;

class ISoundDose : public ::android::IInterface {
public:
  typedef ISoundDoseDelegator DefaultDelegator;
  DECLARE_META_INTERFACE(SoundDose)
  class AudioDeviceCategory : public ::android::Parcelable {
  public:
    ::std::string address;
    int32_t internalAudioType = 0;
    bool csdCompatible = false;
    inline bool operator==(const AudioDeviceCategory& _rhs) const {
      return std::tie(address, internalAudioType, csdCompatible) == std::tie(_rhs.address, _rhs.internalAudioType, _rhs.csdCompatible);
    }
    inline bool operator<(const AudioDeviceCategory& _rhs) const {
      return std::tie(address, internalAudioType, csdCompatible) < std::tie(_rhs.address, _rhs.internalAudioType, _rhs.csdCompatible);
    }
    inline bool operator!=(const AudioDeviceCategory& _rhs) const {
      return !(*this == _rhs);
    }
    inline bool operator>(const AudioDeviceCategory& _rhs) const {
      return _rhs < *this;
    }
    inline bool operator>=(const AudioDeviceCategory& _rhs) const {
      return !(*this < _rhs);
    }
    inline bool operator<=(const AudioDeviceCategory& _rhs) const {
      return !(_rhs < *this);
    }

    ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
    ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
    static const ::android::String16& getParcelableDescriptor() {
      static const ::android::StaticString16 DESCRIPTOR (u"android.media.ISoundDose.AudioDeviceCategory");
      return DESCRIPTOR;
    }
    inline std::string toString() const {
      std::ostringstream _aidl_os;
      _aidl_os << "AudioDeviceCategory{";
      _aidl_os << "address: " << ::android::internal::ToString(address);
      _aidl_os << ", internalAudioType: " << ::android::internal::ToString(internalAudioType);
      _aidl_os << ", csdCompatible: " << ::android::internal::ToString(csdCompatible);
      _aidl_os << "}";
      return _aidl_os.str();
    }
  };  // class AudioDeviceCategory
  virtual ::android::binder::Status setOutputRs2UpperBound(float rs2Value) = 0;
  virtual ::android::binder::Status resetCsd(float currentCsd, const ::std::vector<::android::media::SoundDoseRecord>& records) = 0;
  virtual ::android::binder::Status updateAttenuation(float attenuationDB, int32_t device) = 0;
  virtual ::android::binder::Status setCsdEnabled(bool enabled) = 0;
  virtual ::android::binder::Status initCachedAudioDeviceCategories(const ::std::vector<::android::media::ISoundDose::AudioDeviceCategory>& audioDevices) = 0;
  virtual ::android::binder::Status setAudioDeviceCategory(const ::android::media::ISoundDose::AudioDeviceCategory& audioDevice) = 0;
  virtual ::android::binder::Status getOutputRs2UpperBound(float* _aidl_return) = 0;
  virtual ::android::binder::Status getCsd(float* _aidl_return) = 0;
  virtual ::android::binder::Status isSoundDoseHalSupported(bool* _aidl_return) = 0;
  virtual ::android::binder::Status forceUseFrameworkMel(bool useFrameworkMel) = 0;
  virtual ::android::binder::Status forceComputeCsdOnAllDevices(bool computeCsdOnAllDevices) = 0;
};  // class ISoundDose

class ISoundDoseDefault : public ISoundDose {
public:
  ::android::IBinder* onAsBinder() override {
    return nullptr;
  }
  ::android::binder::Status setOutputRs2UpperBound(float /*rs2Value*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status resetCsd(float /*currentCsd*/, const ::std::vector<::android::media::SoundDoseRecord>& /*records*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status updateAttenuation(float /*attenuationDB*/, int32_t /*device*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status setCsdEnabled(bool /*enabled*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status initCachedAudioDeviceCategories(const ::std::vector<::android::media::ISoundDose::AudioDeviceCategory>& /*audioDevices*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status setAudioDeviceCategory(const ::android::media::ISoundDose::AudioDeviceCategory& /*audioDevice*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status getOutputRs2UpperBound(float* /*_aidl_return*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status getCsd(float* /*_aidl_return*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status isSoundDoseHalSupported(bool* /*_aidl_return*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status forceUseFrameworkMel(bool /*useFrameworkMel*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
  ::android::binder::Status forceComputeCsdOnAllDevices(bool /*computeCsdOnAllDevices*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
};  // class ISoundDoseDefault
}  // namespace media
}  // namespace android
