/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version 29 -pout/soong/.intermediates/system/hardware/interfaces/media/android.media.audio.common.types_interface/3/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/audioclient-types-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/audiopolicy-types-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/capture_state_listener-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl_interface/preprocessed.aidl -pout/soong/.intermediates/frameworks/av/media/libaudioclient/spatializer-aidl_interface/preprocessed.aidl --ninja -d out/soong/.intermediates/frameworks/av/media/libaudioclient/audiopolicy-aidl-cpp-source/gen/staging/android/media/RecordClientInfo.cpp.d -h out/soong/.intermediates/frameworks/av/media/libaudioclient/audiopolicy-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/av/media/libaudioclient/audiopolicy-aidl-cpp-source/gen/staging -Nframeworks/av/media/libaudioclient/aidl frameworks/av/media/libaudioclient/aidl/android/media/RecordClientInfo.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/media/audio/common/AudioSource.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <tuple>
#include <utils/String16.h>

namespace android {
namespace media {
class RecordClientInfo : public ::android::Parcelable {
public:
  int32_t riid = 0;
  int32_t uid = 0;
  int32_t session = 0;
  ::android::media::audio::common::AudioSource source = ::android::media::audio::common::AudioSource(0);
  int32_t portId = 0;
  bool silenced = false;
  inline bool operator==(const RecordClientInfo& _rhs) const {
    return std::tie(riid, uid, session, source, portId, silenced) == std::tie(_rhs.riid, _rhs.uid, _rhs.session, _rhs.source, _rhs.portId, _rhs.silenced);
  }
  inline bool operator<(const RecordClientInfo& _rhs) const {
    return std::tie(riid, uid, session, source, portId, silenced) < std::tie(_rhs.riid, _rhs.uid, _rhs.session, _rhs.source, _rhs.portId, _rhs.silenced);
  }
  inline bool operator!=(const RecordClientInfo& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const RecordClientInfo& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const RecordClientInfo& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const RecordClientInfo& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.media.RecordClientInfo");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "RecordClientInfo{";
    _aidl_os << "riid: " << ::android::internal::ToString(riid);
    _aidl_os << ", uid: " << ::android::internal::ToString(uid);
    _aidl_os << ", session: " << ::android::internal::ToString(session);
    _aidl_os << ", source: " << ::android::internal::ToString(source);
    _aidl_os << ", portId: " << ::android::internal::ToString(portId);
    _aidl_os << ", silenced: " << ::android::internal::ToString(silenced);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class RecordClientInfo
}  // namespace media
}  // namespace android
