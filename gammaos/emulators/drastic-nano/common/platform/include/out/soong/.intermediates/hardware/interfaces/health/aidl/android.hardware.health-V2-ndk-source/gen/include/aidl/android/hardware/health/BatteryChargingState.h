/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=ndk --structured --version 2 --hash d92c40b74b56341959d2ad70271145fdbd70b5c7 --stability vintf --min_sdk_version current --ninja -d out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/staging/android/hardware/health/BatteryChargingState.cpp.d -h out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/include/staging -o out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/staging -Nhardware/interfaces/health/aidl/aidl_api/android.hardware.health/2 hardware/interfaces/health/aidl/aidl_api/android.hardware.health/2/android/hardware/health/BatteryChargingState.aidl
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
enum class BatteryChargingState : int32_t {
  INVALID = 0,
  NORMAL = 1,
  TOO_COLD = 2,
  TOO_HOT = 3,
  LONG_LIFE = 4,
  ADAPTIVE = 5,
};

}  // namespace health
}  // namespace hardware
}  // namespace android
}  // namespace aidl
namespace aidl {
namespace android {
namespace hardware {
namespace health {
[[nodiscard]] static inline std::string toString(BatteryChargingState val) {
  switch(val) {
  case BatteryChargingState::INVALID:
    return "INVALID";
  case BatteryChargingState::NORMAL:
    return "NORMAL";
  case BatteryChargingState::TOO_COLD:
    return "TOO_COLD";
  case BatteryChargingState::TOO_HOT:
    return "TOO_HOT";
  case BatteryChargingState::LONG_LIFE:
    return "LONG_LIFE";
  case BatteryChargingState::ADAPTIVE:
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
constexpr inline std::array<aidl::android::hardware::health::BatteryChargingState, 6> enum_values<aidl::android::hardware::health::BatteryChargingState> = {
  aidl::android::hardware::health::BatteryChargingState::INVALID,
  aidl::android::hardware::health::BatteryChargingState::NORMAL,
  aidl::android::hardware::health::BatteryChargingState::TOO_COLD,
  aidl::android::hardware::health::BatteryChargingState::TOO_HOT,
  aidl::android::hardware::health::BatteryChargingState::LONG_LIFE,
  aidl::android::hardware::health::BatteryChargingState::ADAPTIVE,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace ndk
