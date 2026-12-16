/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=ndk --structured --version 2 --hash c7d3d941d303c70d1c22759a0b09e41930c1cddb --stability vintf --min_sdk_version current --ninja -d out/soong/.intermediates/hardware/interfaces/light/aidl/android.hardware.light-V2-ndk-source/gen/staging/android/hardware/light/BrightnessMode.cpp.d -h out/soong/.intermediates/hardware/interfaces/light/aidl/android.hardware.light-V2-ndk-source/gen/include/staging -o out/soong/.intermediates/hardware/interfaces/light/aidl/android.hardware.light-V2-ndk-source/gen/staging -Nhardware/interfaces/light/aidl/aidl_api/android.hardware.light/2 hardware/interfaces/light/aidl/aidl_api/android.hardware.light/2/android/hardware/light/BrightnessMode.aidl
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
namespace light {
enum class BrightnessMode : int8_t {
  USER = 0,
  SENSOR = 1,
  LOW_PERSISTENCE = 2,
};

}  // namespace light
}  // namespace hardware
}  // namespace android
}  // namespace aidl
namespace aidl {
namespace android {
namespace hardware {
namespace light {
[[nodiscard]] static inline std::string toString(BrightnessMode val) {
  switch(val) {
  case BrightnessMode::USER:
    return "USER";
  case BrightnessMode::SENSOR:
    return "SENSOR";
  case BrightnessMode::LOW_PERSISTENCE:
    return "LOW_PERSISTENCE";
  default:
    return std::to_string(static_cast<int8_t>(val));
  }
}
}  // namespace light
}  // namespace hardware
}  // namespace android
}  // namespace aidl
namespace ndk {
namespace internal {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc++17-extensions"
template <>
constexpr inline std::array<aidl::android::hardware::light::BrightnessMode, 3> enum_values<aidl::android::hardware::light::BrightnessMode> = {
  aidl::android::hardware::light::BrightnessMode::USER,
  aidl::android::hardware::light::BrightnessMode::SENSOR,
  aidl::android::hardware::light::BrightnessMode::LOW_PERSISTENCE,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace ndk
