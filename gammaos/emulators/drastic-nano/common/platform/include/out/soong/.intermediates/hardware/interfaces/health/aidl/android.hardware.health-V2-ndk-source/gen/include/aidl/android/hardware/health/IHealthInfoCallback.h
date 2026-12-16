/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=ndk --structured --version 2 --hash d92c40b74b56341959d2ad70271145fdbd70b5c7 --stability vintf --min_sdk_version current --ninja -d out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/staging/android/hardware/health/IHealthInfoCallback.cpp.d -h out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/include/staging -o out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/staging -Nhardware/interfaces/health/aidl/aidl_api/android.hardware.health/2 hardware/interfaces/health/aidl/aidl_api/android.hardware.health/2/android/hardware/health/IHealthInfoCallback.aidl
 */
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <android/binder_interface_utils.h>
#include <aidl/android/hardware/health/HealthInfo.h>
#ifdef BINDER_STABILITY_SUPPORT
#include <android/binder_stability.h>
#endif  // BINDER_STABILITY_SUPPORT

namespace aidl::android::hardware::health {
class HealthInfo;
}  // namespace aidl::android::hardware::health
namespace aidl {
namespace android {
namespace hardware {
namespace health {
class IHealthInfoCallbackDelegator;

class IHealthInfoCallback : public ::ndk::ICInterface {
public:
  typedef IHealthInfoCallbackDelegator DefaultDelegator;
  static const char* descriptor;
  IHealthInfoCallback();
  virtual ~IHealthInfoCallback();

  static inline const int32_t version = 2;
  static inline const std::string hash = "d92c40b74b56341959d2ad70271145fdbd70b5c7";
  static constexpr uint32_t TRANSACTION_healthInfoChanged = FIRST_CALL_TRANSACTION + 0;

  static std::shared_ptr<IHealthInfoCallback> fromBinder(const ::ndk::SpAIBinder& binder);
  static binder_status_t writeToParcel(AParcel* parcel, const std::shared_ptr<IHealthInfoCallback>& instance);
  static binder_status_t readFromParcel(const AParcel* parcel, std::shared_ptr<IHealthInfoCallback>* instance);
  static bool setDefaultImpl(const std::shared_ptr<IHealthInfoCallback>& impl);
  static const std::shared_ptr<IHealthInfoCallback>& getDefaultImpl();
  virtual ::ndk::ScopedAStatus healthInfoChanged(const ::aidl::android::hardware::health::HealthInfo& in_info) = 0;
  virtual ::ndk::ScopedAStatus getInterfaceVersion(int32_t* _aidl_return) = 0;
  virtual ::ndk::ScopedAStatus getInterfaceHash(std::string* _aidl_return) = 0;
private:
  static std::shared_ptr<IHealthInfoCallback> default_impl;
};
class IHealthInfoCallbackDefault : public IHealthInfoCallback {
public:
  ::ndk::ScopedAStatus healthInfoChanged(const ::aidl::android::hardware::health::HealthInfo& in_info) override;
  ::ndk::ScopedAStatus getInterfaceVersion(int32_t* _aidl_return) override;
  ::ndk::ScopedAStatus getInterfaceHash(std::string* _aidl_return) override;
  ::ndk::SpAIBinder asBinder() override;
  bool isRemote() override;
};
}  // namespace health
}  // namespace hardware
}  // namespace android
}  // namespace aidl
