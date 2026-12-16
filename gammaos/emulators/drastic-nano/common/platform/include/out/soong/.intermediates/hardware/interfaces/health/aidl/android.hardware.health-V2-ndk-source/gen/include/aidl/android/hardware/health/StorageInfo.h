/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=ndk --structured --version 2 --hash d92c40b74b56341959d2ad70271145fdbd70b5c7 --stability vintf --min_sdk_version current --ninja -d out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/staging/android/hardware/health/StorageInfo.cpp.d -h out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/include/staging -o out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/staging -Nhardware/interfaces/health/aidl/aidl_api/android.hardware.health/2 hardware/interfaces/health/aidl/aidl_api/android.hardware.health/2/android/hardware/health/StorageInfo.aidl
 */
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <android/binder_interface_utils.h>
#include <android/binder_parcelable_utils.h>
#include <android/binder_to_string.h>
#ifdef BINDER_STABILITY_SUPPORT
#include <android/binder_stability.h>
#endif  // BINDER_STABILITY_SUPPORT

namespace aidl {
namespace android {
namespace hardware {
namespace health {
class StorageInfo {
public:
  typedef std::false_type fixed_size;
  static const char* descriptor;

  int32_t eol = 0;
  int32_t lifetimeA = 0;
  int32_t lifetimeB = 0;
  std::string version;

  binder_status_t readFromParcel(const AParcel* parcel);
  binder_status_t writeToParcel(AParcel* parcel) const;

  inline bool operator==(const StorageInfo& _rhs) const {
    return std::tie(eol, lifetimeA, lifetimeB, version) == std::tie(_rhs.eol, _rhs.lifetimeA, _rhs.lifetimeB, _rhs.version);
  }
  inline bool operator<(const StorageInfo& _rhs) const {
    return std::tie(eol, lifetimeA, lifetimeB, version) < std::tie(_rhs.eol, _rhs.lifetimeA, _rhs.lifetimeB, _rhs.version);
  }
  inline bool operator!=(const StorageInfo& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const StorageInfo& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const StorageInfo& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const StorageInfo& _rhs) const {
    return !(_rhs < *this);
  }

  static const ::ndk::parcelable_stability_t _aidl_stability = ::ndk::STABILITY_VINTF;
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "StorageInfo{";
    _aidl_os << "eol: " << ::android::internal::ToString(eol);
    _aidl_os << ", lifetimeA: " << ::android::internal::ToString(lifetimeA);
    _aidl_os << ", lifetimeB: " << ::android::internal::ToString(lifetimeB);
    _aidl_os << ", version: " << ::android::internal::ToString(version);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};
}  // namespace health
}  // namespace hardware
}  // namespace android
}  // namespace aidl
