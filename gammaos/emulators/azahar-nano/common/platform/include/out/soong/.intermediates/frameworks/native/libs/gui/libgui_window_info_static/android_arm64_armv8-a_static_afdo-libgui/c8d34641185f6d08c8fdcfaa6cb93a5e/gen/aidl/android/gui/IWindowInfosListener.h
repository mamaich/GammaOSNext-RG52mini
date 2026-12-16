/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: out/host/linux-x86/bin/aidl-cpp -dout/soong/.temp/sbox/3f3d683ccacece87941b2055bbedfa87ff7790ef/out/android/gui/IWindowInfosListener.cpp.d --ninja -t --min_sdk_version=platform_apis -Iframeworks/native/libs/gui/ frameworks/native/libs/gui/android/gui/IWindowInfosListener.aidl out/soong/.temp/sbox/3f3d683ccacece87941b2055bbedfa87ff7790ef/out out/soong/.temp/sbox/3f3d683ccacece87941b2055bbedfa87ff7790ef/out/android/gui/IWindowInfosListener.cpp
 */
#pragma once

#include <binder/IBinder.h>
#include <binder/IInterface.h>
#include <binder/Status.h>
#include <binder/Trace.h>
#include <gui/WindowInfosUpdate.h>
#include <utils/StrongPointer.h>

namespace android {
namespace gui {
class IWindowInfosListenerDelegator;

class IWindowInfosListener : public ::android::IInterface {
public:
  typedef IWindowInfosListenerDelegator DefaultDelegator;
  DECLARE_META_INTERFACE(WindowInfosListener)
  virtual ::android::binder::Status onWindowInfosChanged(const ::android::gui::WindowInfosUpdate& update) = 0;
};  // class IWindowInfosListener

class IWindowInfosListenerDefault : public IWindowInfosListener {
public:
  ::android::IBinder* onAsBinder() override {
    return nullptr;
  }
  ::android::binder::Status onWindowInfosChanged(const ::android::gui::WindowInfosUpdate& /*update*/) override {
    return ::android::binder::Status::fromStatusT(::android::UNKNOWN_TRANSACTION);
  }
};  // class IWindowInfosListenerDefault
}  // namespace gui
}  // namespace android
