#pragma once

#include "phone_os/phone_services.h"

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

class PhoneSystem;

namespace simulator {
// PhoneServices holds non-owning pointers. Keep the devices for one boot and
// destroy dependents first (e.g. the music monitor before its audio backend).
struct Devices {
    PhoneServices services;

    template<class T, class... Args>
    T& Make(Args&&... args) {
        auto device = std::make_shared<T>(std::forward<Args>(args)...);
        owned_.push_back(device);
        return *device;
    }

    void Reset() {
        while (!owned_.empty()) owned_.pop_back();
        services = {};
    }

private:
    std::vector<std::shared_ptr<void>> owned_;
};

void MountBoard(PhoneSystem& system, Devices& devices);
void MountStorage(PhoneServices& services);
void MountMedia(Devices& devices);
void MountNetwork(Devices& devices, bool factory_reset);
void MountVoice(Devices& devices);
void MountInbox(Devices& devices);
void StartVoiceDemo();
void TickVoice();
void MountCamera(Devices& devices);
bool PressKey(PhoneSystem& system, bool boot, int gesture);
void SetAttitude(int roll, int pitch);
int Brightness();
int LedColor();
uint32_t LightState();
bool SetLight(int color, int brightness);
bool RebootRequested();
bool RebootDue();
bool FactoryResetRequested();
void EraseSettings();
void ResetBoard();
void ResetMedia();
void ResetVoice();
void ResetJobs();
void ResetClock();
void RunPendingJobs();
void PollMedia();
}  // namespace simulator
