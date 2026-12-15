#pragma once

#include <array>
#include <cstdint>

namespace fake_i2c {

enum class SimulatedChip {
    kNone = 0,
    kSht3x,
    kAht20,
    kSsd1306,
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
    bool ssd1306_display_on = false;
    bool ssd1306_charge_pump_on = false;
    bool ssd1306_fail_writes = false;
    uint8_t ssd1306_contrast = 0x7F;
    uint8_t ssd1306_active_page = 0;
    uint8_t ssd1306_active_col = 0;
    unsigned ssd1306_page_writes = 0;
    unsigned ssd1306_display_off_commands = 0;
    std::array<uint8_t, 1024> ssd1306_gddram{};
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
void AttachSsd1306(uint8_t address = 0x3C);
void SetSsd1306FailWrites(uint8_t address, bool fail);
void ResetSsd1306Panel(uint8_t address);
void DetachAddress(uint8_t address);
void SetReadings(uint8_t address, float temperature_c, float humidity_rh);
void SetCorruptCrc(uint8_t address, bool corrupt);
SimulatedEndpoint EndpointState(uint8_t address);
unsigned SensorLogCount();

}  // namespace fake_i2c
