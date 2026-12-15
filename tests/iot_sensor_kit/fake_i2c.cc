#include "fake_i2c.h"

#include "iot_kit/temp_humidity_codec.h"

#include <driver/i2c_master.h>
#include <esp_board_manager.h>
#include <esp_board_manager_defs.h>
#include <esp_board_periph.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

struct FakeI2cBus {
    int dummy = 1;
};

struct FakeI2cDevice {
    uint8_t address = 0;
    bool awaiting_measurement_read = false;
};

namespace {

std::mutex g_i2c_mutex;
bool g_bus_available = true;
int g_bus_ref_count = 0;
FakeI2cBus g_bus_instance;
std::map<uint8_t, fake_i2c::SimulatedEndpoint> g_endpoints;
std::set<FakeI2cDevice*> g_live_devices;
unsigned g_sensor_log_count = 0;

void EncodeSht3xResponse(const fake_i2c::SimulatedEndpoint& endpoint, uint8_t (&out)[6]) {
    const double clamped_t = std::clamp<double>(endpoint.temperature_c, -45.0, 130.0);
    const double clamped_rh = std::clamp<double>(endpoint.humidity_rh, 0.0, 100.0);
    const uint16_t raw_t =
        static_cast<uint16_t>(std::lround(((clamped_t + 45.0) * 65535.0) / 175.0));
    const uint16_t raw_rh =
        static_cast<uint16_t>(std::lround((clamped_rh * 65535.0) / 100.0));
    out[0] = static_cast<uint8_t>((raw_t >> 8u) & 0xFFu);
    out[1] = static_cast<uint8_t>(raw_t & 0xFFu);
    out[2] = rodakos::ComputeSensirionCrc8(&out[0], 2);
    out[3] = static_cast<uint8_t>((raw_rh >> 8u) & 0xFFu);
    out[4] = static_cast<uint8_t>(raw_rh & 0xFFu);
    out[5] = rodakos::ComputeSensirionCrc8(&out[3], 2);
    if (endpoint.corrupt_crc) {
        out[5] ^= 0x5Au;
    }
}

void EncodeAht20Response(fake_i2c::SimulatedEndpoint& endpoint, uint8_t (&out)[7]) {
    std::memset(out, 0, sizeof(out));
    uint8_t status = endpoint.aht20_calibrated ? rodakos::kAht20StatusCalibratedMask : 0u;
    if (endpoint.aht20_busy_reads_remaining > 0) {
        --endpoint.aht20_busy_reads_remaining;
        status |= rodakos::kAht20StatusBusyMask;
        out[0] = status;
        out[6] = rodakos::ComputeSensirionCrc8(out, 6);
        return;
    }
    out[0] = status;

    const double clamped_t = std::clamp<double>(endpoint.temperature_c, -50.0, 150.0);
    const double clamped_rh = std::clamp<double>(endpoint.humidity_rh, 0.0, 99.999);
    const uint32_t raw_rh =
        std::min<uint32_t>(0xFFFFFu, static_cast<uint32_t>(std::lround((clamped_rh * 1048576.0) / 100.0)));
    const uint32_t raw_t = std::min<uint32_t>(
        0xFFFFFu, static_cast<uint32_t>(std::lround(((clamped_t + 50.0) * 1048576.0) / 200.0)));

    out[1] = static_cast<uint8_t>((raw_rh >> 12u) & 0xFFu);
    out[2] = static_cast<uint8_t>((raw_rh >> 4u) & 0xFFu);
    out[3] = static_cast<uint8_t>(((raw_rh & 0x0Fu) << 4u) | ((raw_t >> 16u) & 0x0Fu));
    out[4] = static_cast<uint8_t>((raw_t >> 8u) & 0xFFu);
    out[5] = static_cast<uint8_t>(raw_t & 0xFFu);
    out[6] = rodakos::ComputeSensirionCrc8(out, 6);
    if (endpoint.corrupt_crc) {
        out[6] ^= 0xA5u;
    }
}

}  // namespace

namespace fake_i2c {

void Reset() {
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    g_bus_available = true;
    g_bus_ref_count = 0;
    g_sensor_log_count = 0;
    g_endpoints.clear();
    for (FakeI2cDevice* dev : g_live_devices) {
        delete dev;
    }
    g_live_devices.clear();
}

void SetBusAvailable(bool available) {
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    g_bus_available = available;
}

int BusRefCount() {
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    return g_bus_ref_count;
}

unsigned ActiveDeviceNodes() {
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    return static_cast<unsigned>(g_live_devices.size());
}

void AttachSht3x(uint8_t address, float temperature_c, float humidity_rh, bool corrupt_crc) {
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    SimulatedEndpoint ep;
    ep.chip = SimulatedChip::kSht3x;
    ep.temperature_c = temperature_c;
    ep.humidity_rh = humidity_rh;
    ep.corrupt_crc = corrupt_crc;
    g_endpoints[address] = ep;
}

void AttachAht20(float temperature_c,
                 float humidity_rh,
                 bool calibrated,
                 int busy_reads,
                 bool corrupt_crc) {
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    SimulatedEndpoint ep;
    ep.chip = SimulatedChip::kAht20;
    ep.temperature_c = temperature_c;
    ep.humidity_rh = humidity_rh;
    ep.aht20_calibrated = calibrated;
    ep.aht20_busy_reads_remaining = busy_reads;
    ep.corrupt_crc = corrupt_crc;
    g_endpoints[rodakos::kAht20I2cAddress] = ep;
}

void AttachSsd1306(uint8_t address) {
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    SimulatedEndpoint ep;
    ep.chip = SimulatedChip::kSsd1306;
    g_endpoints[address] = ep;
}

void SetSsd1306FailWrites(uint8_t address, bool fail) {
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    auto it = g_endpoints.find(address);
    if (it != g_endpoints.end()) {
        it->second.ssd1306_fail_writes = fail;
    }
}

void ResetSsd1306Panel(uint8_t address) {
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    auto it = g_endpoints.find(address);
    if (it != g_endpoints.end() && it->second.chip == SimulatedChip::kSsd1306) {
        it->second.ssd1306_display_on = false;
        it->second.ssd1306_charge_pump_on = false;
        it->second.ssd1306_contrast = 0x7F;
        it->second.ssd1306_active_page = 0;
        it->second.ssd1306_active_col = 0;
        it->second.ssd1306_gddram.fill(0);
    }
}

void DetachAddress(uint8_t address) {
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    g_endpoints.erase(address);
}

void SetReadings(uint8_t address, float temperature_c, float humidity_rh) {
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    auto it = g_endpoints.find(address);
    if (it != g_endpoints.end()) {
        it->second.temperature_c = temperature_c;
        it->second.humidity_rh = humidity_rh;
    }
}

void SetCorruptCrc(uint8_t address, bool corrupt) {
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    auto it = g_endpoints.find(address);
    if (it != g_endpoints.end()) {
        it->second.corrupt_crc = corrupt;
    }
}

SimulatedEndpoint EndpointState(uint8_t address) {
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    const auto it = g_endpoints.find(address);
    return it == g_endpoints.end() ? SimulatedEndpoint{} : it->second;
}

unsigned SensorLogCount() {
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    return g_sensor_log_count;
}

void CaptureSensorLog(char, const char* tag, const char* format, ...) {
    if (tag == nullptr || std::strcmp(tag, "TempHumidityI2c") != 0 || format == nullptr) {
        return;
    }
    char buffer[256] = {};
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    ++g_sensor_log_count;
}

}  // namespace fake_i2c

bool fake_board_check_name(const char* name) {
    if (name == nullptr) {
        return false;
    }
    if (std::strcmp(name, ESP_BOARD_PERIPH_NAME_I2C_MASTER) == 0) {
        std::lock_guard<std::mutex> lock(g_i2c_mutex);
        return g_bus_available;
    }
    return std::strcmp(name, "rgb_light") == 0;
}

esp_err_t esp_board_periph_ref_handle(const char* name, void** periph_handle) {
    if (name == nullptr || periph_handle == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    if (std::strcmp(name, ESP_BOARD_PERIPH_NAME_I2C_MASTER) != 0 || !g_bus_available) {
        return ESP_FAIL;
    }
    ++g_bus_ref_count;
    *periph_handle = &g_bus_instance;
    return ESP_OK;
}

esp_err_t esp_board_periph_unref_handle(const char* name) {
    if (name == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    if (std::strcmp(name, ESP_BOARD_PERIPH_NAME_I2C_MASTER) != 0 || g_bus_ref_count <= 0) {
        return ESP_ERR_INVALID_STATE;
    }
    --g_bus_ref_count;
    return ESP_OK;
}

esp_err_t esp_board_periph_get_handle(const char* name, void** periph_handle) {
    if (name == nullptr || periph_handle == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    if (std::strcmp(name, ESP_BOARD_PERIPH_NAME_I2C_MASTER) != 0 || !g_bus_available) {
        return ESP_FAIL;
    }
    *periph_handle = &g_bus_instance;
    return ESP_OK;
}

esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus_handle,
                           uint16_t address,
                           int) {
    if (bus_handle == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    if (!g_bus_available) {
        return ESP_FAIL;
    }
    const auto it = g_endpoints.find(static_cast<uint8_t>(address));
    return (it != g_endpoints.end() && it->second.chip != fake_i2c::SimulatedChip::kNone)
               ? ESP_OK
               : ESP_FAIL;
}

esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus_handle,
                                    const i2c_device_config_t* dev_config,
                                    i2c_master_dev_handle_t* ret_handle) {
    if (bus_handle == nullptr || dev_config == nullptr || ret_handle == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    auto* dev = new FakeI2cDevice{static_cast<uint8_t>(dev_config->device_address), false};
    g_live_devices.insert(dev);
    *ret_handle = dev;
    return ESP_OK;
}

esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t handle) {
    if (handle == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    const auto it = g_live_devices.find(handle);
    if (it == g_live_devices.end()) {
        return ESP_ERR_INVALID_STATE;
    }
    g_live_devices.erase(it);
    delete handle;
    return ESP_OK;
}

esp_err_t i2c_master_transmit(i2c_master_dev_handle_t i2c_dev,
                              const uint8_t* write_buffer,
                              size_t write_size,
                              int) {
    if (i2c_dev == nullptr || write_buffer == nullptr || write_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    if (!g_bus_available) {
        return ESP_FAIL;
    }
    auto it = g_endpoints.find(i2c_dev->address);
    if (it == g_endpoints.end() || it->second.chip == fake_i2c::SimulatedChip::kNone) {
        return ESP_FAIL;
    }

    auto& ep = it->second;
    if (ep.chip == fake_i2c::SimulatedChip::kSht3x) {
        if (write_size == 2 && write_buffer[0] == 0x30 && write_buffer[1] == 0xA2) {
            ++ep.soft_reset_commands;
            i2c_dev->awaiting_measurement_read = false;
            return ESP_OK;
        }
        if (write_size == 2 && write_buffer[0] == 0x24 && write_buffer[1] == 0x00) {
            ++ep.trigger_commands;
            i2c_dev->awaiting_measurement_read = true;
            return ESP_OK;
        }
        return ESP_FAIL;
    }

    if (ep.chip == fake_i2c::SimulatedChip::kAht20) {
        if (write_size == 3 && write_buffer[0] == 0xBE && write_buffer[1] == 0x08 &&
            write_buffer[2] == 0x00) {
            ++ep.init_commands;
            ep.aht20_calibrated = true;
            return ESP_OK;
        }
        if (write_size == 3 && write_buffer[0] == 0xAC && write_buffer[1] == 0x33 &&
            write_buffer[2] == 0x00) {
            ++ep.trigger_commands;
            i2c_dev->awaiting_measurement_read = true;
            return ESP_OK;
        }
        if (write_size == 1 && write_buffer[0] == 0xBA) {
            ++ep.soft_reset_commands;
            i2c_dev->awaiting_measurement_read = false;
            return ESP_OK;
        }
        return ESP_FAIL;
    }

    if (ep.chip == fake_i2c::SimulatedChip::kSsd1306) {
        if (ep.ssd1306_fail_writes) {
            return ESP_FAIL;
        }
        if (write_buffer[0] == 0x00) {
            for (size_t i = 1; i < write_size; ++i) {
                const uint8_t cmd = write_buffer[i];
                if (cmd == 0xAE) {
                    ep.ssd1306_display_on = false;
                    ++ep.ssd1306_display_off_commands;
                } else if (cmd == 0xAF) {
                    ep.ssd1306_display_on = true;
                } else if (cmd == 0x8D && i + 1 < write_size) {
                    if (write_buffer[i + 1] == 0x14) {
                        ep.ssd1306_charge_pump_on = true;
                        ++ep.init_commands;
                    } else if (write_buffer[i + 1] == 0x10) {
                        ep.ssd1306_charge_pump_on = false;
                    }
                    ++i;
                } else if (cmd == 0x81 && i + 1 < write_size) {
                    ep.ssd1306_contrast = write_buffer[i + 1];
                    ++i;
                } else if ((cmd & 0xF8u) == 0xB0u) {
                    ep.ssd1306_active_page = static_cast<uint8_t>(cmd & 0x07u);
                } else if (cmd <= 0x0Fu) {
                    ep.ssd1306_active_col =
                        static_cast<uint8_t>((ep.ssd1306_active_col & 0xF0u) | cmd);
                } else if ((cmd & 0xF0u) == 0x10u) {
                    ep.ssd1306_active_col =
                        static_cast<uint8_t>(((cmd & 0x0Fu) << 4u) | (ep.ssd1306_active_col & 0x0Fu));
                } else if (cmd == 0x20 || cmd == 0xA8 || cmd == 0xD3 || cmd == 0xDA ||
                           cmd == 0xD5 || cmd == 0xD9 || cmd == 0xDB) {
                    ++i;
                }
            }
            return ESP_OK;
        }
        if (write_buffer[0] == 0x40 && write_size > 1) {
            const size_t data_len = write_size - 1;
            const size_t page_base = static_cast<size_t>(ep.ssd1306_active_page) * 128u;
            for (size_t i = 0; i < data_len; ++i) {
                const size_t col = static_cast<size_t>(ep.ssd1306_active_col) + i;
                if (col < 128u && page_base + col < ep.ssd1306_gddram.size()) {
                    ep.ssd1306_gddram[page_base + col] = write_buffer[1 + i];
                }
            }
            ++ep.ssd1306_page_writes;
            return ESP_OK;
        }
        return ESP_FAIL;
    }
    return ESP_FAIL;
}

esp_err_t i2c_master_receive(i2c_master_dev_handle_t i2c_dev,
                             uint8_t* read_buffer,
                             size_t read_size,
                             int) {
    if (i2c_dev == nullptr || read_buffer == nullptr || read_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(g_i2c_mutex);
    if (!g_bus_available) {
        return ESP_FAIL;
    }
    auto it = g_endpoints.find(i2c_dev->address);
    if (it == g_endpoints.end() || it->second.chip == fake_i2c::SimulatedChip::kNone) {
        return ESP_FAIL;
    }

    auto& ep = it->second;
    if (ep.chip == fake_i2c::SimulatedChip::kSht3x) {
        if (read_size != 6 || !i2c_dev->awaiting_measurement_read) {
            return ESP_FAIL;
        }
        uint8_t frame[6] = {};
        EncodeSht3xResponse(ep, frame);
        std::memcpy(read_buffer, frame, sizeof(frame));
        i2c_dev->awaiting_measurement_read = false;
        return ESP_OK;
    }

    if (ep.chip == fake_i2c::SimulatedChip::kAht20) {
        if (read_size == 1) {
            read_buffer[0] = ep.aht20_calibrated ? rodakos::kAht20StatusCalibratedMask : 0u;
            return ESP_OK;
        }
        if (read_size == 7 && i2c_dev->awaiting_measurement_read) {
            uint8_t frame[7] = {};
            EncodeAht20Response(ep, frame);
            std::memcpy(read_buffer, frame, sizeof(frame));
            if ((frame[0] & rodakos::kAht20StatusBusyMask) == 0) {
                i2c_dev->awaiting_measurement_read = false;
            }
            return ESP_OK;
        }
        return ESP_FAIL;
    }
    return ESP_FAIL;
}

esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t i2c_dev,
                                      const uint8_t* write_buffer,
                                      size_t write_size,
                                      uint8_t* read_buffer,
                                      size_t read_size,
                                      int xfer_timeout_ms) {
    const esp_err_t tx_err =
        i2c_master_transmit(i2c_dev, write_buffer, write_size, xfer_timeout_ms);
    if (tx_err != ESP_OK) {
        return tx_err;
    }
    return i2c_master_receive(i2c_dev, read_buffer, read_size, xfer_timeout_ms);
}
