#pragma once

#include <cstdint>

namespace fake_i2c {

enum class SimulatedChip {
    kNone = 0,
    kSht3x,
    kAht20,
};

struct SimulatedEndpoint {
    SimulatedChip chip = SimulatedChip::kNone;
    float temperature_c = 25.0f;
    float humidity_rh = 50.0f;
    bool corrupt_crc = false;
    bool aht20_calibrated = true;
    int aht20_busy_reads_remaining = 0;
    unsigned init_commands = 0;
    unsigned trigger_commands = 0;
    unsigned soft_reset_commands = 0;
};

void Reset();
void SetBusAvailable(bool available);
int BusRefCount();
unsigned ActiveDeviceNodes();

void AttachSht3x(uint8_t address, float temperature_c, float humidity_rh, bool corrupt_crc = false);
void AttachAht20(float temperature_c,
                 float humidity_rh,
                 bool calibrated = true,
                 int busy_reads = 0,
                 bool corrupt_crc = false);
void DetachAddress(uint8_t address);
void SetReadings(uint8_t address, float temperature_c, float humidity_rh);
void SetCorruptCrc(uint8_t address, bool corrupt);
SimulatedEndpoint EndpointState(uint8_t address);
unsigned SensorLogCount();

}  // namespace fake_i2c
