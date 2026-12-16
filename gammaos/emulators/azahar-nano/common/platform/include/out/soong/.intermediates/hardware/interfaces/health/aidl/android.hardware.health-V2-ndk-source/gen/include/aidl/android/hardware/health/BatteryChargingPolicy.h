/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=ndk --structured --version 2 --hash d92c40b74b56341959d2ad70271145fdbd70b5c7 --stability vintf --min_sdk_version current --ninja -d out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/staging/android/hardware/health/BatteryChargingPolicy.cpp.d -h out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/include/staging -o out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/staging -Nhardware/interfaces/health/aidl/aidl_api/android.hardware.health/2 hardware/interfaces/health/aidl/aidl_api/android.hardware.health/2/android/hardware/health/BatteryChargingPolicy.aidl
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
enum class BatteryChargingPolicy : int32_t {
  INVALID = 0,
  DEFAULT = 1,
  LONG_LIFE = 2,
  ADAPTIVE = 3,
};

}  // namespace health
}  // namespace hardware
}  // namespace android
}  // namespace aidl
namespace aidl {
namespace android {
namespace hardware {
namespace health {
[[nodiscard]] static inline std::string toString(BatteryChargingPolicy val) {
  switch(val) {
  case BatteryChargingPolicy::INVALID:
    return "INVALID";
  case BatteryChargingPolicy::DEFAULT:
    return "DEFAULT";
  case BatteryChargingPolicy::LONG_LIFE:
    return "LONG_LIFE";
  case BatteryChargingPolicy::ADAPTIVE:
    return "ADAPTIVE";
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
constexpr inline std::array<aidl::android::hardware::health::BatteryChargingPolicy, 4> enum_values<aidl::android::hardware::health::BatteryChargingPolicy> = {
  aidl::android::hardware::health::BatteryChargingPolicy::INVALID,
  aidl::android::hardware::health::BatteryChargingPolicy::DEFAULT,
  aidl::android::hardware::health::BatteryChargingPolicy::LONG_LIFE,
  aidl::android::hardware::health::BatteryChargingPolicy::ADAPTIVE,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace ndk
