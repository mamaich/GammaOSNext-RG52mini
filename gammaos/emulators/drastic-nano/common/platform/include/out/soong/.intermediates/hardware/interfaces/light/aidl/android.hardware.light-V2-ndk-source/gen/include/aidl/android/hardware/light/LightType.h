/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=ndk --structured --version 2 --hash c7d3d941d303c70d1c22759a0b09e41930c1cddb --stability vintf --min_sdk_version current --ninja -d out/soong/.intermediates/hardware/interfaces/light/aidl/android.hardware.light-V2-ndk-source/gen/staging/android/hardware/light/LightType.cpp.d -h out/soong/.intermediates/hardware/interfaces/light/aidl/android.hardware.light-V2-ndk-source/gen/include/staging -o out/soong/.intermediates/hardware/interfaces/light/aidl/android.hardware.light-V2-ndk-source/gen/staging -Nhardware/interfaces/light/aidl/aidl_api/android.hardware.light/2 hardware/interfaces/light/aidl/aidl_api/android.hardware.light/2/android/hardware/light/LightType.aidl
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
enum class LightType : int8_t {
  BACKLIGHT = 0,
  KEYBOARD = 1,
  BUTTONS = 2,
  BATTERY = 3,
  NOTIFICATIONS = 4,
  ATTENTION = 5,
  BLUETOOTH = 6,
  WIFI = 7,
  MICROPHONE = 8,
  CAMERA = 9,
};

}  // namespace light
}  // namespace hardware
}  // namespace android
}  // namespace aidl
namespace aidl {
namespace android {
namespace hardware {
namespace light {
[[nodiscard]] static inline std::string toString(LightType val) {
  switch(val) {
  case LightType::BACKLIGHT:
    return "BACKLIGHT";
  case LightType::KEYBOARD:
    return "KEYBOARD";
  case LightType::BUTTONS:
    return "BUTTONS";
  case LightType::BATTERY:
    return "BATTERY";
  case LightType::NOTIFICATIONS:
    return "NOTIFICATIONS";
  case LightType::ATTENTION:
    return "ATTENTION";
  case LightType::BLUETOOTH:
    return "BLUETOOTH";
  case LightType::WIFI:
    return "WIFI";
  case LightType::MICROPHONE:
    return "MICROPHONE";
  case LightType::CAMERA:
    return "CAMERA";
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
constexpr inline std::array<aidl::android::hardware::light::LightType, 10> enum_values<aidl::android::hardware::light::LightType> = {
  aidl::android::hardware::light::LightType::BACKLIGHT,
  aidl::android::hardware::light::LightType::KEYBOARD,
  aidl::android::hardware::light::LightType::BUTTONS,
  aidl::android::hardware::light::LightType::BATTERY,
  aidl::android::hardware::light::LightType::NOTIFICATIONS,
  aidl::android::hardware::light::LightType::ATTENTION,
  aidl::android::hardware::light::LightType::BLUETOOTH,
  aidl::android::hardware::light::LightType::WIFI,
  aidl::android::hardware::light::LightType::MICROPHONE,
  aidl::android::hardware::light::LightType::CAMERA,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace ndk
