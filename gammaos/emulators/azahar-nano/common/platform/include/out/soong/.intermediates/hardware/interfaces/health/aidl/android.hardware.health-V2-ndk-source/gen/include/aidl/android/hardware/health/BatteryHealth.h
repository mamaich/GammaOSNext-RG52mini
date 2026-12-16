/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=ndk --structured --version 2 --hash d92c40b74b56341959d2ad70271145fdbd70b5c7 --stability vintf --min_sdk_version current --ninja -d out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/staging/android/hardware/health/BatteryHealth.cpp.d -h out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/include/staging -o out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/staging -Nhardware/interfaces/health/aidl/aidl_api/android.hardware.health/2 hardware/interfaces/health/aidl/aidl_api/android.hardware.health/2/android/hardware/health/BatteryHealth.aidl
 */
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <android/binder_enums.h>
#ifdef BINDER_STABILITY_SUPPORT
#include <android/binder_stability.h>
#endif  // BINDER_STABILITY_SUPPORT

namespace aidl {
namespace android {
namespace hardware {
namespace health {
enum class BatteryHealth : int32_t {
  UNKNOWN = 1,
  GOOD = 2,
  OVERHEAT = 3,
  DEAD = 4,
  OVER_VOLTAGE = 5,
  UNSPECIFIED_FAILURE = 6,
  COLD = 7,
  FAIR = 8,
  NOT_AVAILABLE = 11,
  INCONSISTENT = 12,
};

}  // namespace health
}  // namespace hardware
}  // namespace android
}  // namespace aidl
namespace aidl {
namespace android {
namespace hardware {
namespace health {
[[nodiscard]] static inline std::string toString(BatteryHealth val) {
  switch(val) {
  case BatteryHealth::UNKNOWN:
    return "UNKNOWN";
  case BatteryHealth::GOOD:
    return "GOOD";
  case BatteryHealth::OVERHEAT:
    return "OVERHEAT";
  case BatteryHealth::DEAD:
    return "DEAD";
  case BatteryHealth::OVER_VOLTAGE:
    return "OVER_VOLTAGE";
  case BatteryHealth::UNSPECIFIED_FAILURE:
    return "UNSPECIFIED_FAILURE";
  case BatteryHealth::COLD:
    return "COLD";
  case BatteryHealth::FAIR:
    return "FAIR";
  case BatteryHealth::NOT_AVAILABLE:
    return "NOT_AVAILABLE";
  case BatteryHealth::INCONSISTENT:
    return "INCONSISTENT";
  default:
    return std::to_string(static_cast<int32_t>(val));
  }
}
}  // namespace health
}  // namespace hardware
}  // namespace android
}  // namespace aidl
namespace ndk {
namespace internal {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc++17-extensions"
template <>
constexpr inline std::array<aidl::android::hardware::health::BatteryHealth, 10> enum_values<aidl::android::hardware::health::BatteryHealth> = {
  aidl::android::hardware::health::BatteryHealth::UNKNOWN,
  aidl::android::hardware::health::BatteryHealth::GOOD,
  aidl::android::hardware::health::BatteryHealth::OVERHEAT,
  aidl::android::hardware::health::BatteryHealth::DEAD,
  aidl::android::hardware::health::BatteryHealth::OVER_VOLTAGE,
  aidl::android::hardware::health::BatteryHealth::UNSPECIFIED_FAILURE,
  aidl::android::hardware::health::BatteryHealth::COLD,
  aidl::android::hardware::health::BatteryHealth::FAIR,
  aidl::android::hardware::health::BatteryHealth::NOT_AVAILABLE,
  aidl::android::hardware::health::BatteryHealth::INCONSISTENT,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace ndk
