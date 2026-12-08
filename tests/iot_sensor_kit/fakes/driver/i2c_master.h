#pragma once

#include <esp_err.h>
#include <cstddef>
#include <cstdint>

enum i2c_addr_bit_len_t {
    I2C_ADDR_BIT_LEN_7 = 0,
    I2C_ADDR_BIT_LEN_10 = 1,
};

struct i2c_device_config_t {
    i2c_addr_bit_len_t dev_addr_length = I2C_ADDR_BIT_LEN_7;
    uint16_t device_address = 0;
    uint32_t scl_speed_hz = 100000;
    uint32_t scl_wait_us = 0;
    struct {
        uint32_t disable_ack_check = 0;
    } flags;
};

struct FakeI2cBus;
struct FakeI2cDevice;
using i2c_master_bus_handle_t = FakeI2cBus*;
using i2c_master_dev_handle_t = FakeI2cDevice*;

esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus_handle,
                           uint16_t address,
                           int xfer_timeout_ms);
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus_handle,
                                    const i2c_device_config_t* dev_config,
                                    i2c_master_dev_handle_t* ret_handle);
esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t handle);
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t i2c_dev,
                              const uint8_t* write_buffer,
                              size_t write_size,
                              int xfer_timeout_ms);
esp_err_t i2c_master_receive(i2c_master_dev_handle_t i2c_dev,
                             uint8_t* read_buffer,
                             size_t read_size,
                             int xfer_timeout_ms);
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t i2c_dev,
                                      const uint8_t* write_buffer,
                                      size_t write_size,
                                      uint8_t* read_buffer,
                                      size_t read_size,
                                      int xfer_timeout_ms);
