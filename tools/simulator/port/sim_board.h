#pragma once

#include <cstdint>
class PhoneSystem;
class PhoneServices;

namespace simulator {
void MountBoard(PhoneSystem& system, PhoneServices& services);
void MountStorage(PhoneServices& services);
void MountMedia(PhoneServices& services);
void MountNetwork(PhoneServices& services);
void MountVoice(PhoneServices& services);
void MountInbox(PhoneServices& services);
void StartVoiceDemo();
void TickVoice();
void MountCamera(PhoneServices& services);
bool PressKey(PhoneSystem& system, bool boot, int gesture);
void SetAttitude(int roll, int pitch);
int Brightness();
int LedColor();
uint32_t LightState();
bool SetLight(int color, int brightness);
bool RebootRequested();
void RunPendingJobs();
void PollMedia();
}  // namespace simulator
