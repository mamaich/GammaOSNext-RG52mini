/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=cpp -Weverything -Wno-missing-permission-annotation -t --min_sdk_version current --ninja -d out/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl-cpp-source/gen/staging/android/content/AttributionSourceState.cpp.d -h out/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl-cpp-source/gen/include/staging -o out/soong/.intermediates/frameworks/native/libs/permission/framework-permission-aidl-cpp-source/gen/staging -Nframeworks/native/libs/permission/aidl frameworks/native/libs/permission/aidl/android/content/AttributionSourceState.aidl
 */
#pragma once

#include <android/binder_to_string.h>
#include <android/content/AttributionSourceState.h>
#include <binder/IBinder.h>
#include <binder/Parcel.h>
#include <binder/Status.h>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <utils/String16.h>
#include <vector>

namespace android::content {
class AttributionSourceState;
}  // namespace android::content
namespace android {
namespace content {
class AttributionSourceState : public ::android::Parcelable {
public:
  int32_t pid = -1;
  int32_t uid = -1;
  int32_t deviceId = 0;
  ::std::optional<::std::string> packageName;
  ::std::optional<::std::string> attributionTag;
  ::android::sp<::android::IBinder> token;
  ::std::optional<::std::vector<::std::optional<::std::string>>> renouncedPermissions;
  ::std::vector<::android::content::AttributionSourceState> next;
  inline bool operator==(const AttributionSourceState& _rhs) const {
    return std::tie(pid, uid, deviceId, packageName, attributionTag, token, renouncedPermissions, next) == std::tie(_rhs.pid, _rhs.uid, _rhs.deviceId, _rhs.packageName, _rhs.attributionTag, _rhs.token, _rhs.renouncedPermissions, _rhs.next);
  }
  inline bool operator<(const AttributionSourceState& _rhs) const {
    return std::tie(pid, uid, deviceId, packageName, attributionTag, token, renouncedPermissions, next) < std::tie(_rhs.pid, _rhs.uid, _rhs.deviceId, _rhs.packageName, _rhs.attributionTag, _rhs.token, _rhs.renouncedPermissions, _rhs.next);
  }
  inline bool operator!=(const AttributionSourceState& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const AttributionSourceState& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const AttributionSourceState& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const AttributionSourceState& _rhs) const {
    return !(_rhs < *this);
  }

  ::android::status_t readFromParcel(const ::android::Parcel* _aidl_parcel) final;
  ::android::status_t writeToParcel(::android::Parcel* _aidl_parcel) const final;
  static const ::android::String16& getParcelableDescriptor() {
    static const ::android::StaticString16 DESCRIPTOR (u"android.content.AttributionSourceState");
    return DESCRIPTOR;
  }
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "AttributionSourceState{";
    _aidl_os << "pid: " << ::android::internal::ToString(pid);
    _aidl_os << ", uid: " << ::android::internal::ToString(uid);
    _aidl_os << ", deviceId: " << ::android::internal::ToString(deviceId);
    _aidl_os << ", packageName: " << ::android::internal::ToString(packageName);
    _aidl_os << ", attributionTag: " << ::android::internal::ToString(attributionTag);
    _aidl_os << ", token: " << ::android::internal::ToString(token);
    _aidl_os << ", renouncedPermissions: " << ::android::internal::ToString(renouncedPermissions);
    _aidl_os << ", next: " << ::android::internal::ToString(next);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};  // class AttributionSourceState
}  // namespace content
}  // namespace android
