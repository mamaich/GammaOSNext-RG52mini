/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=ndk --structured --version 2 --hash d92c40b74b56341959d2ad70271145fdbd70b5c7 --stability vintf --min_sdk_version current --ninja -d out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/staging/android/hardware/health/HealthInfo.cpp.d -h out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/include/staging -o out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/staging -Nhardware/interfaces/health/aidl/aidl_api/android.hardware.health/2 hardware/interfaces/health/aidl/aidl_api/android.hardware.health/2/android/hardware/health/HealthInfo.aidl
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
#include <aidl/android/hardware/health/BatteryCapacityLevel.h>
#include <aidl/android/hardware/health/BatteryChargingPolicy.h>
#include <aidl/android/hardware/health/BatteryChargingState.h>
#include <aidl/android/hardware/health/BatteryHealth.h>
#include <aidl/android/hardware/health/BatteryHealthData.h>
#include <aidl/android/hardware/health/BatteryStatus.h>
#include <aidl/android/hardware/health/DiskStats.h>
#include <aidl/android/hardware/health/StorageInfo.h>
#ifdef BINDER_STABILITY_SUPPORT
#include <android/binder_stability.h>
#endif  // BINDER_STABILITY_SUPPORT

namespace aidl::android::hardware::health {
class BatteryHealthData;
class DiskStats;
class StorageInfo;
}  // namespace aidl::android::hardware::health
namespace aidl {
namespace android {
namespace hardware {
namespace health {
class HealthInfo {
public:
  typedef std::false_type fixed_size;
  static const char* descriptor;

  bool chargerAcOnline = false;
  bool chargerUsbOnline = false;
  bool chargerWirelessOnline = false;
  bool chargerDockOnline = false;
  int32_t maxChargingCurrentMicroamps = 0;
  int32_t maxChargingVoltageMicrovolts = 0;
  ::aidl::android::hardware::health::BatteryStatus batteryStatus = ::aidl::android::hardware::health::BatteryStatus(0);
  ::aidl::android::hardware::health::BatteryHealth batteryHealth = ::aidl::android::hardware::health::BatteryHealth(0);
  bool batteryPresent = false;
  int32_t batteryLevel = 0;
  int32_t batteryVoltageMillivolts = 0;
  int32_t batteryTemperatureTenthsCelsius = 0;
  int32_t batteryCurrentMicroamps = 0;
  int32_t batteryCycleCount = 0;
  int32_t batteryFullChargeUah = 0;
  int32_t batteryChargeCounterUah = 0;
  std::string batteryTechnology;
  int32_t batteryCurrentAverageMicroamps = 0;
  std::vector<::aidl::android::hardware::health::DiskStats> diskStats;
  std::vector<::aidl::android::hardware::health::StorageInfo> storageInfos;
  ::aidl::android::hardware::health::BatteryCapacityLevel batteryCapacityLevel = ::aidl::android::hardware::health::BatteryCapacityLevel(0);
  int64_t batteryChargeTimeToFullNowSeconds = 0L;
  int32_t batteryFullChargeDesignCapacityUah = 0;
  ::aidl::android::hardware::health::BatteryChargingState chargingState = ::aidl::android::hardware::health::BatteryChargingState(0);
  ::aidl::android::hardware::health::BatteryChargingPolicy chargingPolicy = ::aidl::android::hardware::health::BatteryChargingPolicy(0);
  std::optional<::aidl::android::hardware::health::BatteryHealthData> batteryHealthData;

  binder_status_t readFromParcel(const AParcel* parcel);
  binder_status_t writeToParcel(AParcel* parcel) const;

  inline bool operator==(const HealthInfo& _rhs) const {
    return std::tie(chargerAcOnline, chargerUsbOnline, chargerWirelessOnline, chargerDockOnline, maxChargingCurrentMicroamps, maxChargingVoltageMicrovolts, batteryStatus, batteryHealth, batteryPresent, batteryLevel, batteryVoltageMillivolts, batteryTemperatureTenthsCelsius, batteryCurrentMicroamps, batteryCycleCount, batteryFullChargeUah, batteryChargeCounterUah, batteryTechnology, batteryCurrentAverageMicroamps, diskStats, storageInfos, batteryCapacityLevel, batteryChargeTimeToFullNowSeconds, batteryFullChargeDesignCapacityUah, chargingState, chargingPolicy, batteryHealthData) == std::tie(_rhs.chargerAcOnline, _rhs.chargerUsbOnline, _rhs.chargerWirelessOnline, _rhs.chargerDockOnline, _rhs.maxChargingCurrentMicroamps, _rhs.maxChargingVoltageMicrovolts, _rhs.batteryStatus, _rhs.batteryHealth, _rhs.batteryPresent, _rhs.batteryLevel, _rhs.batteryVoltageMillivolts, _rhs.batteryTemperatureTenthsCelsius, _rhs.batteryCurrentMicroamps, _rhs.batteryCycleCount, _rhs.batteryFullChargeUah, _rhs.batteryChargeCounterUah, _rhs.batteryTechnology, _rhs.batteryCurrentAverageMicroamps, _rhs.diskStats, _rhs.storageInfos, _rhs.batteryCapacityLevel, _rhs.batteryChargeTimeToFullNowSeconds, _rhs.batteryFullChargeDesignCapacityUah, _rhs.chargingState, _rhs.chargingPolicy, _rhs.batteryHealthData);
  }
  inline bool operator<(const HealthInfo& _rhs) const {
    return std::tie(chargerAcOnline, chargerUsbOnline, chargerWirelessOnline, chargerDockOnline, maxChargingCurrentMicroamps, maxChargingVoltageMicrovolts, batteryStatus, batteryHealth, batteryPresent, batteryLevel, batteryVoltageMillivolts, batteryTemperatureTenthsCelsius, batteryCurrentMicroamps, batteryCycleCount, batteryFullChargeUah, batteryChargeCounterUah, batteryTechnology, batteryCurrentAverageMicroamps, diskStats, storageInfos, batteryCapacityLevel, batteryChargeTimeToFullNowSeconds, batteryFullChargeDesignCapacityUah, chargingState, chargingPolicy, batteryHealthData) < std::tie(_rhs.chargerAcOnline, _rhs.chargerUsbOnline, _rhs.chargerWirelessOnline, _rhs.chargerDockOnline, _rhs.maxChargingCurrentMicroamps, _rhs.maxChargingVoltageMicrovolts, _rhs.batteryStatus, _rhs.batteryHealth, _rhs.batteryPresent, _rhs.batteryLevel, _rhs.batteryVoltageMillivolts, _rhs.batteryTemperatureTenthsCelsius, _rhs.batteryCurrentMicroamps, _rhs.batteryCycleCount, _rhs.batteryFullChargeUah, _rhs.batteryChargeCounterUah, _rhs.batteryTechnology, _rhs.batteryCurrentAverageMicroamps, _rhs.diskStats, _rhs.storageInfos, _rhs.batteryCapacityLevel, _rhs.batteryChargeTimeToFullNowSeconds, _rhs.batteryFullChargeDesignCapacityUah, _rhs.chargingState, _rhs.chargingPolicy, _rhs.batteryHealthData);
  }
  inline bool operator!=(const HealthInfo& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const HealthInfo& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const HealthInfo& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const HealthInfo& _rhs) const {
    return !(_rhs < *this);
  }

  static const ::ndk::parcelable_stability_t _aidl_stability = ::ndk::STABILITY_VINTF;
  enum : int32_t { BATTERY_CHARGE_TIME_TO_FULL_NOW_SECONDS_UNSUPPORTED = -1 };
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "HealthInfo{";
    _aidl_os << "chargerAcOnline: " << ::android::internal::ToString(chargerAcOnline);
    _aidl_os << ", chargerUsbOnline: " << ::android::internal::ToString(chargerUsbOnline);
    _aidl_os << ", chargerWirelessOnline: " << ::android::internal::ToString(chargerWirelessOnline);
    _aidl_os << ", chargerDockOnline: " << ::android::internal::ToString(chargerDockOnline);
    _aidl_os << ", maxChargingCurrentMicroamps: " << ::android::internal::ToString(maxChargingCurrentMicroamps);
    _aidl_os << ", maxChargingVoltageMicrovolts: " << ::android::internal::ToString(maxChargingVoltageMicrovolts);
    _aidl_os << ", batteryStatus: " << ::android::internal::ToString(batteryStatus);
    _aidl_os << ", batteryHealth: " << ::android::internal::ToString(batteryHealth);
    _aidl_os << ", batteryPresent: " << ::android::internal::ToString(batteryPresent);
    _aidl_os << ", batteryLevel: " << ::android::internal::ToString(batteryLevel);
    _aidl_os << ", batteryVoltageMillivolts: " << ::android::internal::ToString(batteryVoltageMillivolts);
    _aidl_os << ", batteryTemperatureTenthsCelsius: " << ::android::internal::ToString(batteryTemperatureTenthsCelsius);
    _aidl_os << ", batteryCurrentMicroamps: " << ::android::internal::ToString(batteryCurrentMicroamps);
    _aidl_os << ", batteryCycleCount: " << ::android::internal::ToString(batteryCycleCount);
    _aidl_os << ", batteryFullChargeUah: " << ::android::internal::ToString(batteryFullChargeUah);
    _aidl_os << ", batteryChargeCounterUah: " << ::android::internal::ToString(batteryChargeCounterUah);
    _aidl_os << ", batteryTechnology: " << ::android::internal::ToString(batteryTechnology);
    _aidl_os << ", batteryCurrentAverageMicroamps: " << ::android::internal::ToString(batteryCurrentAverageMicroamps);
    _aidl_os << ", diskStats: " << ::android::internal::ToString(diskStats);
    _aidl_os << ", storageInfos: " << ::android::internal::ToString(storageInfos);
    _aidl_os << ", batteryCapacityLevel: " << ::android::internal::ToString(batteryCapacityLevel);
    _aidl_os << ", batteryChargeTimeToFullNowSeconds: " << ::android::internal::ToString(batteryChargeTimeToFullNowSeconds);
    _aidl_os << ", batteryFullChargeDesignCapacityUah: " << ::android::internal::ToString(batteryFullChargeDesignCapacityUah);
    _aidl_os << ", chargingState: " << ::android::internal::ToString(chargingState);
    _aidl_os << ", chargingPolicy: " << ::android::internal::ToString(chargingPolicy);
    _aidl_os << ", batteryHealthData: " << ::android::internal::ToString(batteryHealthData);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};
}  // namespace health
}  // namespace hardware
}  // namespace android
}  // namespace aidl
