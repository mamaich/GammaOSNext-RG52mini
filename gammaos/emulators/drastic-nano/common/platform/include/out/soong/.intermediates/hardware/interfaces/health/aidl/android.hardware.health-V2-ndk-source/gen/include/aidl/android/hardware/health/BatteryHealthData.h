/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=ndk --structured --version 2 --hash d92c40b74b56341959d2ad70271145fdbd70b5c7 --stability vintf --min_sdk_version current --ninja -d out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/staging/android/hardware/health/BatteryHealthData.cpp.d -h out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/include/staging -o out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/staging -Nhardware/interfaces/health/aidl/aidl_api/android.hardware.health/2 hardware/interfaces/health/aidl/aidl_api/android.hardware.health/2/android/hardware/health/BatteryHealthData.aidl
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
class BatteryHealthData {
public:
  typedef std::false_type fixed_size;
  static const char* descriptor;

  int64_t batteryManufacturingDateSeconds = 0L;
  int64_t batteryFirstUsageSeconds = 0L;
  int64_t batteryStateOfHealth = 0L;

  binder_status_t readFromParcel(const AParcel* parcel);
  binder_status_t writeToParcel(AParcel* parcel) const;

  inline bool operator==(const BatteryHealthData& _rhs) const {
    return std::tie(batteryManufacturingDateSeconds, batteryFirstUsageSeconds, batteryStateOfHealth) == std::tie(_rhs.batteryManufacturingDateSeconds, _rhs.batteryFirstUsageSeconds, _rhs.batteryStateOfHealth);
  }
  inline bool operator<(const BatteryHealthData& _rhs) const {
    return std::tie(batteryManufacturingDateSeconds, batteryFirstUsageSeconds, batteryStateOfHealth) < std::tie(_rhs.batteryManufacturingDateSeconds, _rhs.batteryFirstUsageSeconds, _rhs.batteryStateOfHealth);
  }
  inline bool operator!=(const BatteryHealthData& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const BatteryHealthData& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const BatteryHealthData& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const BatteryHealthData& _rhs) const {
    return !(_rhs < *this);
  }

  static const ::ndk::parcelable_stability_t _aidl_stability = ::ndk::STABILITY_VINTF;
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "BatteryHealthData{";
    _aidl_os << "batteryManufacturingDateSeconds: " << ::android::internal::ToString(batteryManufacturingDateSeconds);
    _aidl_os << ", batteryFirstUsageSeconds: " << ::android::internal::ToString(batteryFirstUsageSeconds);
    _aidl_os << ", batteryStateOfHealth: " << ::android::internal::ToString(batteryStateOfHealth);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};
}  // namespace health
}  // namespace hardware
}  // namespace android
}  // namespace aidl
