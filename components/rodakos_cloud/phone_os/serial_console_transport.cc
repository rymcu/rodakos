#include "phone_os/serial_console_transport.h"

#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif

#include <cstdio>

#if defined(ESP_PLATFORM)
#include <driver/uart.h>
#include <driver/uart_vfs.h>
#include <esp_err.h>
#include <esp_log.h>
#include <soc/soc_caps.h>
#if defined(SOC_USB_SERIAL_JTAG_SUPPORTED) && SOC_USB_SERIAL_JTAG_SUPPORTED
#include <driver/usb_serial_jtag.h>
#include <driver/usb_serial_jtag_vfs.h>
#endif
#endif

namespace rodakos {
namespace {

#if defined(ESP_PLATFORM)
constexpr const char* TAG = "SerialConsole";
#endif

#if defined(ESP_PLATFORM) && defined(SOC_USB_SERIAL_JTAG_SUPPORTED) && SOC_USB_SERIAL_JTAG_SUPPORTED
#define RODAK_SOC_HAS_USB_SERIAL_JTAG 1
#else
#define RODAK_SOC_HAS_USB_SERIAL_JTAG 0
#endif

void DefaultWriteStdout(void*, const char* data, size_t length) {
    if (data == nullptr || length == 0) {
        return;
    }
    std::fwrite(data, 1, length, stdout);
    std::fflush(stdout);
}

void DefaultFlushStdio(void*) {
    std::fflush(stdout);
    std::fflush(stderr);
}

#if defined(ESP_PLATFORM)

SerialCoreId EspCurrentCore(void*) {
    return xPortGetCoreID();
}

bool EspUartIsInstalled(void*, int uart_port) {
    return uart_is_driver_installed(static_cast<uart_port_t>(uart_port));
}

bool EspUartInstall(void*, int uart_port, size_t rx_bytes, size_t tx_bytes) {
    const auto port = static_cast<uart_port_t>(uart_port);
    const esp_err_t err = uart_driver_install(
        port, static_cast<int>(rx_bytes), static_cast<int>(tx_bytes), 0, nullptr, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to install UART%d console driver: %s",
                 uart_port, esp_err_to_name(err));
        return false;
    }
    uart_vfs_dev_use_driver(uart_port);
    return true;
}

void EspUartUninstall(void*, int uart_port) {
    uart_vfs_dev_use_nonblocking(uart_port);
    const esp_err_t err = uart_driver_delete(static_cast<uart_port_t>(uart_port));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to uninstall UART%d console driver: %s",
                 uart_port, esp_err_to_name(err));
    }
}

int EspUartRead(void*, int uart_port, uint8_t* buffer, size_t capacity) {
    const auto port = static_cast<uart_port_t>(uart_port);
    if (!uart_is_driver_installed(port)) {
        return 0;
    }
    return uart_read_bytes(port, buffer, static_cast<uint32_t>(capacity), 0);
}

bool EspUartWaitTxDone(void*, int uart_port, uint32_t timeout_ms) {
    return uart_wait_tx_done(static_cast<uart_port_t>(uart_port),
                             pdMS_TO_TICKS(timeout_ms)) == ESP_OK;
}

#if RODAK_SOC_HAS_USB_SERIAL_JTAG

bool EspUsbJtagIsInstalled(void*) {
    return usb_serial_jtag_is_driver_installed();
}

bool EspUsbJtagInstall(void*, size_t rx_bytes, size_t tx_bytes, bool attach_vfs) {
    usb_serial_jtag_driver_config_t config = {
        .tx_buffer_size = static_cast<uint32_t>(tx_bytes),
        .rx_buffer_size = static_cast<uint32_t>(rx_bytes),
    };
    const esp_err_t err = usb_serial_jtag_driver_install(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to install USB Serial/JTAG driver: %s", esp_err_to_name(err));
        return false;
    }
    if (attach_vfs) {
        usb_serial_jtag_vfs_use_driver();
    }
    return true;
}

void EspUsbJtagUninstall(void*, bool detach_vfs) {
    if (detach_vfs) {
        usb_serial_jtag_vfs_use_nonblocking();
    }
    const esp_err_t err = usb_serial_jtag_driver_uninstall();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to uninstall USB Serial/JTAG driver: %s", esp_err_to_name(err));
    }
}

int EspUsbJtagRead(void*, uint8_t* buffer, size_t capacity) {
    if (!usb_serial_jtag_is_driver_installed()) {
        return 0;
    }
    return usb_serial_jtag_read_bytes(buffer, static_cast<uint32_t>(capacity), 0);
}

int EspUsbJtagWriteNonblocking(void*, const uint8_t* data, size_t length) {
    if (!usb_serial_jtag_is_driver_installed()) {
        return 0;
    }
    return usb_serial_jtag_write_bytes(data, length, 0);
}

bool EspUsbJtagIsConnected(void*) {
    return usb_serial_jtag_is_connected();
}

bool EspUsbJtagWaitTxDone(void*, uint32_t timeout_ms) {
    return usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(timeout_ms)) == ESP_OK;
}

#endif  // RODAK_SOC_HAS_USB_SERIAL_JTAG
#endif  // defined(ESP_PLATFORM)

SerialConsoleDriverOps BuildDefaultOps() {
    SerialConsoleDriverOps ops;
    ops.write_primary_stdout = DefaultWriteStdout;
    ops.flush_stdio = DefaultFlushStdio;
#if defined(CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG) && CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG
    ops.secondary_usb_mirrors_stdout = true;
#endif
#if defined(ESP_PLATFORM)
    ops.current_core = EspCurrentCore;
    ops.uart_is_installed = EspUartIsInstalled;
    ops.uart_install = EspUartInstall;
    ops.uart_uninstall = EspUartUninstall;
    ops.uart_read = EspUartRead;
    ops.uart_wait_tx_done = EspUartWaitTxDone;
#if RODAK_SOC_HAS_USB_SERIAL_JTAG
    ops.usb_jtag_is_installed = EspUsbJtagIsInstalled;
    ops.usb_jtag_install = EspUsbJtagInstall;
    ops.usb_jtag_uninstall = EspUsbJtagUninstall;
    ops.usb_jtag_read = EspUsbJtagRead;
    ops.usb_jtag_write_nonblocking = EspUsbJtagWriteNonblocking;
    ops.usb_jtag_is_connected = EspUsbJtagIsConnected;
    ops.usb_jtag_wait_tx_done = EspUsbJtagWaitTxDone;
#endif
#endif
    return ops;
}

}  // namespace

SerialConsoleBackend DefaultSerialConsoleBackend() {
#if RODAK_SOC_HAS_USB_SERIAL_JTAG
#if (defined(RODAKOS_CONSOLE_DUAL_UART_USB_JTAG) && RODAKOS_CONSOLE_DUAL_UART_USB_JTAG) || \
    (!(defined(RODAKOS_CONSOLE_UART) && RODAKOS_CONSOLE_UART) && \
     ((defined(CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG) && CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG) || \
      (defined(CONFIG_ESP_BOARD_RYMCU_ESP32S3_DEVKITC_1) && CONFIG_ESP_BOARD_RYMCU_ESP32S3_DEVKITC_1 && \
       !(defined(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG) && CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG))))
    return SerialConsoleBackend::kDualUartAndUsbJtag;
#elif (defined(RODAKOS_CONSOLE_UART) && RODAKOS_CONSOLE_UART) || \
      (defined(CONFIG_ESP_CONSOLE_UART) && CONFIG_ESP_CONSOLE_UART && \
       !(defined(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG) && CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG))
    return SerialConsoleBackend::kUart;
#else
    return SerialConsoleBackend::kUsbSerialJtag;
#endif
#else
    return SerialConsoleBackend::kUart;
#endif
}

int DefaultSerialConsoleUartPort() {
#if defined(CONFIG_ESP_CONSOLE_UART_NUM) && (CONFIG_ESP_CONSOLE_UART_NUM >= 0)
    return CONFIG_ESP_CONSOLE_UART_NUM;
#else
    return 0;
#endif
}

SerialConsoleTransport::SerialConsoleTransport()
    : backend_(DefaultSerialConsoleBackend()),
      uart_port_(DefaultSerialConsoleUartPort()),
      ops_(BuildDefaultOps()) {}

SerialConsoleTransport::SerialConsoleTransport(SerialConsoleBackend backend, int uart_port,
                                               const SerialConsoleDriverOps& ops)
    : backend_(backend), uart_port_(uart_port), ops_(ops) {}

SerialConsoleTransport::~SerialConsoleTransport() {
    Uninstall();
}

bool SerialConsoleTransport::Install(size_t rx_buffer_bytes, size_t tx_buffer_bytes) {
    if (installed_) {
        return true;
    }
    if (rx_buffer_bytes == 0) {
        return false;
    }
    pinned_core_ = ops_.current_core != nullptr ? ops_.current_core(ops_.context)
                                                : kSerialNoCoreAffinity;
    active_reply_channel_ = SerialConsoleChannel::kPrimary;

    if (backend_ == SerialConsoleBackend::kUsbSerialJtag) {
        if (ops_.usb_jtag_is_installed == nullptr || ops_.usb_jtag_install == nullptr) {
            pinned_core_ = kSerialNoCoreAffinity;
            return false;
        }
        if (ops_.usb_jtag_is_installed(ops_.context)) {
#if defined(ESP_PLATFORM)
            ESP_LOGE(TAG, "USB Serial/JTAG driver is already owned by another service");
#endif
            pinned_core_ = kSerialNoCoreAffinity;
            return false;
        }
        if (!ops_.usb_jtag_install(ops_.context, rx_buffer_bytes, tx_buffer_bytes, true)) {
            pinned_core_ = kSerialNoCoreAffinity;
            return false;
        }
        owns_primary_usb_jtag_ = true;
        installed_ = true;
#if defined(ESP_PLATFORM)
        ESP_LOGI(TAG, "USB Serial/JTAG provisioning RX ready (direct driver, ring=%u)",
                 static_cast<unsigned>(rx_buffer_bytes));
#endif
        return true;
    }

    if (ops_.uart_is_installed == nullptr || ops_.uart_install == nullptr) {
        pinned_core_ = kSerialNoCoreAffinity;
        return false;
    }
    if (ops_.uart_is_installed(ops_.context, uart_port_)) {
#if defined(ESP_PLATFORM)
        ESP_LOGE(TAG, "UART%d console driver is already owned by another service", uart_port_);
#endif
        pinned_core_ = kSerialNoCoreAffinity;
        return false;
    }
    if (!ops_.uart_install(ops_.context, uart_port_, rx_buffer_bytes, tx_buffer_bytes)) {
        pinned_core_ = kSerialNoCoreAffinity;
        return false;
    }
    owns_uart_ = true;

    if (backend_ == SerialConsoleBackend::kDualUartAndUsbJtag &&
        ops_.usb_jtag_is_installed != nullptr && ops_.usb_jtag_install != nullptr &&
        !ops_.usb_jtag_is_installed(ops_.context)) {
        const size_t usb_tx_bytes = tx_buffer_bytes > 0 ? tx_buffer_bytes : 512;
        if (ops_.usb_jtag_install(ops_.context, rx_buffer_bytes, usb_tx_bytes, false)) {
            owns_secondary_usb_jtag_ = true;
        }
    }

    installed_ = true;
#if defined(ESP_PLATFORM)
    ESP_LOGI(TAG, "UART%d%s provisioning RX ready (ring=%u)",
             uart_port_, owns_secondary_usb_jtag_ ? "+USB-JTAG" : "",
             static_cast<unsigned>(rx_buffer_bytes));
#endif
    return true;
}

void SerialConsoleTransport::Uninstall() {
    if (!installed_ && !owns_uart_ && !owns_primary_usb_jtag_ && !owns_secondary_usb_jtag_) {
        return;
    }
    if (ops_.flush_stdio != nullptr) {
        ops_.flush_stdio(ops_.context);
    }
    (void)WaitTxDone(250);

    if (owns_secondary_usb_jtag_) {
        if (ops_.usb_jtag_uninstall != nullptr) {
            ops_.usb_jtag_uninstall(ops_.context, false);
        }
        owns_secondary_usb_jtag_ = false;
    }
    if (owns_primary_usb_jtag_) {
        if (ops_.usb_jtag_uninstall != nullptr) {
            ops_.usb_jtag_uninstall(ops_.context, true);
        }
        owns_primary_usb_jtag_ = false;
    }
    if (owns_uart_) {
        if (ops_.uart_uninstall != nullptr) {
            ops_.uart_uninstall(ops_.context, uart_port_);
        }
        owns_uart_ = false;
    }
    installed_ = false;
    pinned_core_ = kSerialNoCoreAffinity;
    active_reply_channel_ = SerialConsoleChannel::kPrimary;
}

int SerialConsoleTransport::ReadBytes(SerialConsoleChannel channel, uint8_t* buffer,
                                      size_t capacity) {
    if (!installed_ || buffer == nullptr || capacity == 0) {
        return 0;
    }
    if (channel == SerialConsoleChannel::kSecondary) {
        if (!owns_secondary_usb_jtag_ || ops_.usb_jtag_read == nullptr) {
            return 0;
        }
        return ops_.usb_jtag_read(ops_.context, buffer, capacity);
    }
    if (owns_primary_usb_jtag_) {
        return ops_.usb_jtag_read != nullptr
                   ? ops_.usb_jtag_read(ops_.context, buffer, capacity)
                   : 0;
    }
    if (owns_uart_) {
        return ops_.uart_read != nullptr
                   ? ops_.uart_read(ops_.context, uart_port_, buffer, capacity)
                   : 0;
    }
    return 0;
}

void SerialConsoleTransport::WriteFrame(const char* data, size_t length,
                                        bool broadcast_all_channels) {
    if (data == nullptr || length == 0) {
        return;
    }
    if (ops_.write_primary_stdout != nullptr) {
        ops_.write_primary_stdout(ops_.context, data, length);
    }
    if (owns_secondary_usb_jtag_ && !ops_.secondary_usb_mirrors_stdout &&
        ops_.usb_jtag_write_nonblocking != nullptr &&
        (broadcast_all_channels || active_reply_channel_ == SerialConsoleChannel::kSecondary)) {
        (void)ops_.usb_jtag_write_nonblocking(
            ops_.context, reinterpret_cast<const uint8_t*>(data), length);
    }
}

bool SerialConsoleTransport::WaitTxDone(uint32_t timeout_ms) {
    if (!installed_) {
        return true;
    }
    if (ops_.flush_stdio != nullptr) {
        ops_.flush_stdio(ops_.context);
    }
    bool ok = true;
    if (owns_primary_usb_jtag_ && ops_.usb_jtag_wait_tx_done != nullptr) {
        if (!ops_.usb_jtag_wait_tx_done(ops_.context, timeout_ms)) {
            ok = false;
        }
    }
    if (owns_uart_ && ops_.uart_wait_tx_done != nullptr) {
        if (!ops_.uart_wait_tx_done(ops_.context, uart_port_, timeout_ms)) {
            ok = false;
        }
    }
    if (owns_secondary_usb_jtag_ && ops_.usb_jtag_wait_tx_done != nullptr) {
        const bool usb_active =
            active_reply_channel_ == SerialConsoleChannel::kSecondary ||
            (ops_.usb_jtag_is_connected != nullptr && ops_.usb_jtag_is_connected(ops_.context));
        if (usb_active && !ops_.usb_jtag_wait_tx_done(ops_.context, timeout_ms)) {
            ok = false;
        }
    }
    return ok;
}

}  // namespace rodakos
