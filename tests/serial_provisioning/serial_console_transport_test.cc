#include "test_framework.h"

#include "phone_os/serial_console_transport.h"
#include "phone_os/serial_provisioning_protocol.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace {

struct FakeSerialHardware {
    int current_core = 0;

    bool uart_installed = false;
    int installed_uart_port = -1;
    size_t uart_rx_buf = 0;
    size_t uart_tx_buf = 0;
    std::deque<uint8_t> uart_rx_bytes;
    int uart_wait_tx_calls = 0;

    bool usb_installed = false;
    bool usb_vfs_attached = false;
    bool usb_connected = false;
    size_t usb_rx_buf = 0;
    size_t usb_tx_buf = 0;
    std::deque<uint8_t> usb_rx_bytes;
    std::string usb_tx_mirror;
    int usb_wait_tx_calls = 0;

    std::string primary_stdout;
    int flush_calls = 0;

    void PushUartRx(const std::string& text) {
        for (char ch : text) {
            uart_rx_bytes.push_back(static_cast<uint8_t>(ch));
        }
    }

    void PushUsbRx(const std::string& text) {
        for (char ch : text) {
            usb_rx_bytes.push_back(static_cast<uint8_t>(ch));
        }
    }

    rodakos::SerialConsoleDriverOps MakeOps(bool secondary_mirrors_stdout = false) {
        rodakos::SerialConsoleDriverOps ops;
        ops.context = this;
        ops.secondary_usb_mirrors_stdout = secondary_mirrors_stdout;
        ops.current_core = +[](void* ctx) -> rodakos::SerialCoreId {
            return static_cast<FakeSerialHardware*>(ctx)->current_core;
        };
        ops.uart_is_installed = +[](void* ctx, int) {
            return static_cast<FakeSerialHardware*>(ctx)->uart_installed;
        };
        ops.uart_install = +[](void* ctx, int port, size_t rx, size_t tx) {
            auto* hw = static_cast<FakeSerialHardware*>(ctx);
            hw->uart_installed = true;
            hw->installed_uart_port = port;
            hw->uart_rx_buf = rx;
            hw->uart_tx_buf = tx;
            return true;
        };
        ops.uart_uninstall = +[](void* ctx, int) {
            auto* hw = static_cast<FakeSerialHardware*>(ctx);
            hw->uart_installed = false;
            hw->installed_uart_port = -1;
        };
        ops.uart_read = +[](void* ctx, int, uint8_t* buf, size_t cap) -> int {
            auto* hw = static_cast<FakeSerialHardware*>(ctx);
            const size_t n = std::min(cap, hw->uart_rx_bytes.size());
            for (size_t i = 0; i < n; ++i) {
                buf[i] = hw->uart_rx_bytes.front();
                hw->uart_rx_bytes.pop_front();
            }
            return static_cast<int>(n);
        };
        ops.uart_wait_tx_done = +[](void* ctx, int, uint32_t) {
            ++static_cast<FakeSerialHardware*>(ctx)->uart_wait_tx_calls;
            return true;
        };
        ops.usb_jtag_is_installed = +[](void* ctx) {
            return static_cast<FakeSerialHardware*>(ctx)->usb_installed;
        };
        ops.usb_jtag_install = +[](void* ctx, size_t rx, size_t tx, bool attach_vfs) {
            auto* hw = static_cast<FakeSerialHardware*>(ctx);
            hw->usb_installed = true;
            hw->usb_vfs_attached = attach_vfs;
            hw->usb_rx_buf = rx;
            hw->usb_tx_buf = tx;
            return true;
        };
        ops.usb_jtag_uninstall = +[](void* ctx, bool detach_vfs) {
            auto* hw = static_cast<FakeSerialHardware*>(ctx);
            if (detach_vfs) {
                hw->usb_vfs_attached = false;
            }
            hw->usb_installed = false;
        };
        ops.usb_jtag_read = +[](void* ctx, uint8_t* buf, size_t cap) -> int {
            auto* hw = static_cast<FakeSerialHardware*>(ctx);
            const size_t n = std::min(cap, hw->usb_rx_bytes.size());
            for (size_t i = 0; i < n; ++i) {
                buf[i] = hw->usb_rx_bytes.front();
                hw->usb_rx_bytes.pop_front();
            }
            return static_cast<int>(n);
        };
        ops.usb_jtag_write_nonblocking = +[](void* ctx, const uint8_t* data, size_t len) -> int {
            auto* hw = static_cast<FakeSerialHardware*>(ctx);
            hw->usb_tx_mirror.append(reinterpret_cast<const char*>(data), len);
            return static_cast<int>(len);
        };
        ops.usb_jtag_is_connected = +[](void* ctx) {
            return static_cast<FakeSerialHardware*>(ctx)->usb_connected;
        };
        ops.usb_jtag_wait_tx_done = +[](void* ctx, uint32_t) {
            ++static_cast<FakeSerialHardware*>(ctx)->usb_wait_tx_calls;
            return true;
        };
        ops.write_primary_stdout = +[](void* ctx, const char* data, size_t len) {
            static_cast<FakeSerialHardware*>(ctx)->primary_stdout.append(data, len);
        };
        ops.flush_stdio = +[](void* ctx) {
            ++static_cast<FakeSerialHardware*>(ctx)->flush_calls;
        };
        return ops;
    }
};

}  // namespace

RODAK_TEST("SerialConsoleTransport USB Serial/JTAG backend preserves BigSmart lifecycle and core pin") {
    FakeSerialHardware hw;
    hw.current_core = 1;
    rodakos::SerialConsoleTransport transport(
        rodakos::SerialConsoleBackend::kUsbSerialJtag, 0, hw.MakeOps());

    RODAK_CHECK(transport.Install(4096, 512));
    RODAK_CHECK(transport.IsInstalled());
    RODAK_CHECK_EQ(transport.PinnedCore(), 1);
    RODAK_CHECK(hw.usb_installed);
    RODAK_CHECK(hw.usb_vfs_attached);
    RODAK_CHECK_FALSE(hw.uart_installed);
    RODAK_CHECK_FALSE(transport.HasSecondaryChannel());

    hw.PushUsbRx("RODAK_PROVISION_V1 {\"ssid\":\"Lab\"}\n");
    uint8_t buf[64] = {};
    const int n = transport.ReadBytes(buf, sizeof(buf));
    RODAK_CHECK_EQ(n, 34);
    RODAK_CHECK_EQ(std::string(reinterpret_cast<char*>(buf), static_cast<size_t>(n)),
                   "RODAK_PROVISION_V1 {\"ssid\":\"Lab\"}\n");

    transport.WriteFrame("RODAK_PROVISION_RESULT {\"ok\":true}\n", 35, false);
    RODAK_CHECK_EQ(hw.primary_stdout, "RODAK_PROVISION_RESULT {\"ok\":true}\n");
    RODAK_CHECK(hw.usb_tx_mirror.empty());
    RODAK_CHECK(transport.WaitTxDone(250));
    RODAK_CHECK_EQ(hw.usb_wait_tx_calls, 1);

    transport.Uninstall();
    RODAK_CHECK_FALSE(transport.IsInstalled());
    RODAK_CHECK_FALSE(hw.usb_installed);
    RODAK_CHECK_FALSE(hw.usb_vfs_attached);
    RODAK_CHECK_EQ(transport.PinnedCore(), rodakos::kSerialNoCoreAffinity);
}

RODAK_TEST("SerialConsoleTransport refuses takeover when UART or USB driver is already owned") {
    FakeSerialHardware hw;
    hw.usb_installed = true;
    rodakos::SerialConsoleTransport usb_transport(
        rodakos::SerialConsoleBackend::kUsbSerialJtag, 0, hw.MakeOps());
    RODAK_CHECK_FALSE(usb_transport.Install(4096, 512));
    RODAK_CHECK_EQ(usb_transport.PinnedCore(), rodakos::kSerialNoCoreAffinity);

    hw.usb_installed = false;
    hw.uart_installed = true;
    rodakos::SerialConsoleTransport uart_transport(
        rodakos::SerialConsoleBackend::kUart, 0, hw.MakeOps());
    RODAK_CHECK_FALSE(uart_transport.Install(4096, 512));
    RODAK_CHECK_EQ(uart_transport.PinnedCore(), rodakos::kSerialNoCoreAffinity);
}

RODAK_TEST("SerialConsoleTransport UART0 backend works without USB Serial/JTAG hardware") {
    FakeSerialHardware hw;
    hw.current_core = 0;
    auto ops = hw.MakeOps();
    ops.usb_jtag_is_installed = nullptr;
    ops.usb_jtag_install = nullptr;
    ops.usb_jtag_read = nullptr;

    rodakos::SerialConsoleTransport transport(
        rodakos::SerialConsoleBackend::kUart, 0, ops);
    RODAK_CHECK(transport.Install(4096, 512));
    RODAK_CHECK(hw.uart_installed);
    RODAK_CHECK_EQ(hw.installed_uart_port, 0);
    RODAK_CHECK_EQ(hw.uart_rx_buf, 4096U);
    RODAK_CHECK_EQ(hw.uart_tx_buf, 512U);
    RODAK_CHECK_EQ(transport.PinnedCore(), 0);
    RODAK_CHECK_FALSE(transport.HasSecondaryChannel());

    hw.PushUartRx("RODAK_PROVISION_V1 {}\n");
    uint8_t buf[32] = {};
    const int n = transport.ReadBytes(buf, sizeof(buf));
    RODAK_CHECK_EQ(n, 22);
    RODAK_CHECK(transport.WaitTxDone(250));
    RODAK_CHECK_EQ(hw.uart_wait_tx_calls, 1);
    transport.Uninstall();
    RODAK_CHECK_FALSE(hw.uart_installed);
}

RODAK_TEST("SerialConsoleTransport dual UART0 + USB-JTAG mode isolates RX frames and mirrors replies") {
    FakeSerialHardware hw;
    rodakos::SerialConsoleTransport transport(
        rodakos::SerialConsoleBackend::kDualUartAndUsbJtag, 0, hw.MakeOps(false));
    RODAK_CHECK(transport.Install(4096, 512));
    RODAK_CHECK(hw.uart_installed);
    RODAK_CHECK(hw.usb_installed);
    RODAK_CHECK_FALSE(hw.usb_vfs_attached);
    RODAK_CHECK(transport.HasSecondaryChannel());

    // READY broadcasts to both UART0 stdout and secondary USB-JTAG.
    const std::string ready = "\nRODAK_PROVISION_READY {\"version\":1,\"server_trust\":1}\n";
    transport.WriteFrame(ready.data(), ready.size(), true);
    RODAK_CHECK_EQ(hw.primary_stdout, ready);
    RODAK_CHECK_EQ(hw.usb_tx_mirror, ready);

    // Interleaved chunks on UART0 and USB-JTAG do not corrupt each other when accumulated per channel.
    hw.PushUartRx("RODAK_PROVISION_V1 {\"port\":\"uart");
    hw.PushUsbRx("RODAK_PROVISION_V1 {\"port\":\"usb\"}\n");
    hw.PushUartRx("\"}\n");

    rodakos::SerialProvisioningFrameAccumulator primary_acc;
    rodakos::SerialProvisioningFrameAccumulator secondary_acc;
    std::vector<std::pair<rodakos::SerialConsoleChannel, std::string>> lines;
    const auto drain = [&](rodakos::SerialConsoleChannel ch,
                           rodakos::SerialProvisioningFrameAccumulator& acc) {
        uint8_t chunk[16] = {};
        std::string line;
        for (;;) {
            const int count = transport.ReadBytes(ch, chunk, sizeof(chunk));
            if (count <= 0) break;
            for (int i = 0; i < count; ++i) {
                if (acc.Push(chunk[i], line) == rodakos::SerialProvisioningFrameResult::kLineReady) {
                    lines.emplace_back(ch, line);
                }
            }
        }
    };
    drain(rodakos::SerialConsoleChannel::kPrimary, primary_acc);
    drain(rodakos::SerialConsoleChannel::kSecondary, secondary_acc);

    RODAK_CHECK_EQ(lines.size(), 2U);
    RODAK_CHECK(lines[0].first == rodakos::SerialConsoleChannel::kPrimary);
    RODAK_CHECK_EQ(lines[0].second, "RODAK_PROVISION_V1 {\"port\":\"uart\"}");
    RODAK_CHECK(lines[1].first == rodakos::SerialConsoleChannel::kSecondary);
    RODAK_CHECK_EQ(lines[1].second, "RODAK_PROVISION_V1 {\"port\":\"usb\"}");

    // When UART0 is active and USB host is unplugged, WaitTxDone does not stall on USB-JTAG.
    hw.primary_stdout.clear();
    hw.usb_tx_mirror.clear();
    hw.usb_connected = false;
    transport.SetActiveReplyChannel(rodakos::SerialConsoleChannel::kPrimary);
    const std::string res_uart = "RODAK_PROVISION_RESULT {\"ok\":true}\n";
    transport.WriteFrame(res_uart.data(), res_uart.size(), false);
    RODAK_CHECK_EQ(hw.primary_stdout, res_uart);
    RODAK_CHECK(hw.usb_tx_mirror.empty());
    RODAK_CHECK(transport.WaitTxDone(250));
    RODAK_CHECK_EQ(hw.uart_wait_tx_calls, 1);
    RODAK_CHECK_EQ(hw.usb_wait_tx_calls, 0);

    // When USB-JTAG is active, reply is mirrored to USB-JTAG and WaitTxDone drains USB-JTAG too.
    transport.SetActiveReplyChannel(rodakos::SerialConsoleChannel::kSecondary);
    transport.WriteFrame(res_uart.data(), res_uart.size(), false);
    RODAK_CHECK_EQ(hw.usb_tx_mirror, res_uart);
    RODAK_CHECK(transport.WaitTxDone(250));
    RODAK_CHECK_EQ(hw.usb_wait_tx_calls, 1);
}
