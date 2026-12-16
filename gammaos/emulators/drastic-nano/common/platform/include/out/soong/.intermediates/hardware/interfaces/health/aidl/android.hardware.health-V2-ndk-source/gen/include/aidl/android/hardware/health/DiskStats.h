/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl --lang=ndk --structured --version 2 --hash d92c40b74b56341959d2ad70271145fdbd70b5c7 --stability vintf --min_sdk_version current --ninja -d out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/staging/android/hardware/health/DiskStats.cpp.d -h out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/include/staging -o out/soong/.intermediates/hardware/interfaces/health/aidl/android.hardware.health-V2-ndk-source/gen/staging -Nhardware/interfaces/health/aidl/aidl_api/android.hardware.health/2 hardware/interfaces/health/aidl/aidl_api/android.hardware.health/2/android/hardware/health/DiskStats.aidl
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
class DiskStats {
public:
  typedef std::false_type fixed_size;
  static const char* descriptor;

  int64_t reads = 0L;
  int64_t readMerges = 0L;
  int64_t readSectors = 0L;
  int64_t readTicks = 0L;
  int64_t writes = 0L;
  int64_t writeMerges = 0L;
  int64_t writeSectors = 0L;
  int64_t writeTicks = 0L;
  int64_t ioInFlight = 0L;
  int64_t ioTicks = 0L;
  int64_t ioInQueue = 0L;

  binder_status_t readFromParcel(const AParcel* parcel);
  binder_status_t writeToParcel(AParcel* parcel) const;

  inline bool operator==(const DiskStats& _rhs) const {
    return std::tie(reads, readMerges, readSectors, readTicks, writes, writeMerges, writeSectors, writeTicks, ioInFlight, ioTicks, ioInQueue) == std::tie(_rhs.reads, _rhs.readMerges, _rhs.readSectors, _rhs.readTicks, _rhs.writes, _rhs.writeMerges, _rhs.writeSectors, _rhs.writeTicks, _rhs.ioInFlight, _rhs.ioTicks, _rhs.ioInQueue);
  }
  inline bool operator<(const DiskStats& _rhs) const {
    return std::tie(reads, readMerges, readSectors, readTicks, writes, writeMerges, writeSectors, writeTicks, ioInFlight, ioTicks, ioInQueue) < std::tie(_rhs.reads, _rhs.readMerges, _rhs.readSectors, _rhs.readTicks, _rhs.writes, _rhs.writeMerges, _rhs.writeSectors, _rhs.writeTicks, _rhs.ioInFlight, _rhs.ioTicks, _rhs.ioInQueue);
  }
  inline bool operator!=(const DiskStats& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const DiskStats& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const DiskStats& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const DiskStats& _rhs) const {
    return !(_rhs < *this);
  }

  static const ::ndk::parcelable_stability_t _aidl_stability = ::ndk::STABILITY_VINTF;
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "DiskStats{";
    _aidl_os << "reads: " << ::android::internal::ToString(reads);
    _aidl_os << ", readMerges: " << ::android::internal::ToString(readMerges);
    _aidl_os << ", readSectors: " << ::android::internal::ToString(readSectors);
    _aidl_os << ", readTicks: " << ::android::internal::ToString(readTicks);
    _aidl_os << ", writes: " << ::android::internal::ToString(writes);
    _aidl_os << ", writeMerges: " << ::android::internal::ToString(writeMerges);
    _aidl_os << ", writeSectors: " << ::android::internal::ToString(writeSectors);
    _aidl_os << ", writeTicks: " << ::android::internal::ToString(writeTicks);
    _aidl_os << ", ioInFlight: " << ::android::internal::ToString(ioInFlight);
    _aidl_os << ", ioTicks: " << ::android::internal::ToString(ioTicks);
    _aidl_os << ", ioInQueue: " << ::android::internal::ToString(ioInQueue);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};
}  // namespace health
}  // namespace hardware
}  // namespace android
}  // namespace aidl
