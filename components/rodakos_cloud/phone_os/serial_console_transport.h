#pragma once

#include <cstddef>
#include <cstdint>

#if defined(ESP_PLATFORM)
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

namespace rodakos {

#if defined(ESP_PLATFORM)
using SerialCoreId = BaseType_t;
inline constexpr SerialCoreId kSerialNoCoreAffinity = tskNO_AFFINITY;
#else
using SerialCoreId = int;
inline constexpr SerialCoreId kSerialNoCoreAffinity = -1;
#endif

enum class SerialConsoleBackend : uint8_t {
    kUsbSerialJtag = 0,
    kUart = 1,
    kDualUartAndUsbJtag = 2,
};

enum class SerialConsoleChannel : uint8_t {
    kPrimary = 0,
    kSecondary = 1,
};

struct SerialConsoleDriverOps {
    SerialCoreId (*current_core)(void* ctx) = nullptr;
    bool (*uart_is_installed)(void* ctx, int uart_port) = nullptr;
    bool (*uart_install)(void* ctx, int uart_port, size_t rx_bytes, size_t tx_bytes) = nullptr;
    void (*uart_uninstall)(void* ctx, int uart_port) = nullptr;
    int (*uart_read)(void* ctx, int uart_port, uint8_t* buffer, size_t capacity) = nullptr;
    bool (*uart_wait_tx_done)(void* ctx, int uart_port, uint32_t timeout_ms) = nullptr;

    bool (*usb_jtag_is_installed)(void* ctx) = nullptr;
    bool (*usb_jtag_install)(void* ctx, size_t rx_bytes, size_t tx_bytes, bool attach_vfs) = nullptr;
    void (*usb_jtag_uninstall)(void* ctx, bool detach_vfs) = nullptr;
    int (*usb_jtag_read)(void* ctx, uint8_t* buffer, size_t capacity) = nullptr;
    int (*usb_jtag_write_nonblocking)(void* ctx, const uint8_t* data, size_t length) = nullptr;
    bool (*usb_jtag_is_connected)(void* ctx) = nullptr;
    bool (*usb_jtag_wait_tx_done)(void* ctx, uint32_t timeout_ms) = nullptr;

    void (*write_primary_stdout)(void* ctx, const char* data, size_t length) = nullptr;
    void (*flush_stdio)(void* ctx) = nullptr;
    bool secondary_usb_mirrors_stdout = false;
    void* context = nullptr;
};

SerialConsoleBackend DefaultSerialConsoleBackend();
int DefaultSerialConsoleUartPort();

class SerialConsoleTransport {
public:
    SerialConsoleTransport();
    SerialConsoleTransport(SerialConsoleBackend backend, int uart_port,
                           const SerialConsoleDriverOps& ops);
    ~SerialConsoleTransport();

    SerialConsoleTransport(const SerialConsoleTransport&) = delete;
    SerialConsoleTransport& operator=(const SerialConsoleTransport&) = delete;

    bool Install(size_t rx_buffer_bytes = 4096, size_t tx_buffer_bytes = 512);
    void Uninstall();

    bool IsInstalled() const { return installed_; }
    SerialConsoleBackend backend() const { return backend_; }
    SerialCoreId PinnedCore() const { return pinned_core_; }
    bool HasSecondaryChannel() const { return owns_secondary_usb_jtag_; }

    int ReadBytes(uint8_t* buffer, size_t capacity) {
        return ReadBytes(SerialConsoleChannel::kPrimary, buffer, capacity);
    }
    int ReadBytes(SerialConsoleChannel channel, uint8_t* buffer, size_t capacity);

    void SetActiveReplyChannel(SerialConsoleChannel channel) {
        active_reply_channel_ = channel;
    }
    SerialConsoleChannel active_reply_channel() const { return active_reply_channel_; }

    void WriteFrame(const char* data, size_t length, bool broadcast_all_channels = false);
    bool WaitTxDone(uint32_t timeout_ms);

private:
    SerialConsoleBackend backend_;
    int uart_port_ = 0;
    SerialConsoleDriverOps ops_;
    bool installed_ = false;
    bool owns_uart_ = false;
    bool owns_primary_usb_jtag_ = false;
    bool owns_secondary_usb_jtag_ = false;
    SerialCoreId pinned_core_ = kSerialNoCoreAffinity;
    SerialConsoleChannel active_reply_channel_ = SerialConsoleChannel::kPrimary;
};

}  // namespace rodakos
