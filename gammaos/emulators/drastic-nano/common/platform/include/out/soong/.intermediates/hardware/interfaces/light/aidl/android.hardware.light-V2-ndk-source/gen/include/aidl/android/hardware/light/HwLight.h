/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=ndk --structured --version 2 --hash c7d3d941d303c70d1c22759a0b09e41930c1cddb --stability vintf --min_sdk_version current --ninja -d out/soong/.intermediates/hardware/interfaces/light/aidl/android.hardware.light-V2-ndk-source/gen/staging/android/hardware/light/HwLight.cpp.d -h out/soong/.intermediates/hardware/interfaces/light/aidl/android.hardware.light-V2-ndk-source/gen/include/staging -o out/soong/.intermediates/hardware/interfaces/light/aidl/android.hardware.light-V2-ndk-source/gen/staging -Nhardware/interfaces/light/aidl/aidl_api/android.hardware.light/2 hardware/interfaces/light/aidl/aidl_api/android.hardware.light/2/android/hardware/light/HwLight.aidl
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
#include <aidl/android/hardware/light/LightType.h>
#ifdef BINDER_STABILITY_SUPPORT
#include <android/binder_stability.h>
#endif  // BINDER_STABILITY_SUPPORT

namespace aidl {
namespace android {
namespace hardware {
namespace light {
class HwLight {
public:
  typedef std::false_type fixed_size;
  static const char* descriptor;

  int32_t id = 0;
  int32_t ordinal = 0;
  ::aidl::android::hardware::light::LightType type = ::aidl::android::hardware::light::LightType(0);

  binder_status_t readFromParcel(const AParcel* parcel);
  binder_status_t writeToParcel(AParcel* parcel) const;

  inline bool operator==(const HwLight& _rhs) const {
    return std::tie(id, ordinal, type) == std::tie(_rhs.id, _rhs.ordinal, _rhs.type);
  }
  inline bool operator<(const HwLight& _rhs) const {
    return std::tie(id, ordinal, type) < std::tie(_rhs.id, _rhs.ordinal, _rhs.type);
  }
  inline bool operator!=(const HwLight& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const HwLight& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const HwLight& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const HwLight& _rhs) const {
    return !(_rhs < *this);
  }

  static const ::ndk::parcelable_stability_t _aidl_stability = ::ndk::STABILITY_VINTF;
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "HwLight{";
    _aidl_os << "id: " << ::android::internal::ToString(id);
    _aidl_os << ", ordinal: " << ::android::internal::ToString(ordinal);
    _aidl_os << ", type: " << ::android::internal::ToString(type);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};
}  // namespace light
}  // namespace hardware
}  // namespace android
}  // namespace aidl
