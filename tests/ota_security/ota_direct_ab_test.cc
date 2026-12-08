#include "test_framework.h"
#include "fixtures.h"
#include "ota_report_host.h"

#include "phone_os/board_identity.h"
#include "phone_os/device_cloud_config.h"
#include "phone_os/ota_direct_ab.h"
#include "phone_os/ota_update_service.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

std::string ReadBinaryFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string ValidImageBytes() {
    return ReadBinaryFile(std::string(kFixtureDir) + "/valid.bin");
}

std::string TamperedImageBytes() {
    return ReadBinaryFile(std::string(kFixtureDir) + "/tampered.bin");
}

std::string MakeManifestResponse(const std::string& signature_hex, size_t file_size = 13000) {
    return std::string(R"({"code":200,"data":{"taskNo":"test-ota","version":"1.0",)") +
           R"("manifestVersion":2,"fileSize":)" + std::to_string(file_size) +
           R"(,"url":"https://api.rodak.local/api/v1/ota/artifacts/test-ota?ticketId=t-1",)" +
           R"("checksumType":"sha256","checksumValue":")" + kDigest +
           R"(","signatureType":"rsa2048-sha256","signatureValue":")" + signature_hex + R"("}})";
}

struct AppMainPumpGuard {
    explicit AppMainPumpGuard(rodakos::OtaUpdateService& service) {
        ota_report_host::StartAppMainPump(service);
    }
    ~AppMainPumpGuard() { ota_report_host::StopAppMainPump(); }
};

}  // namespace

RODAK_TEST("Compile-time RODAKOS_BOARD_NAME and RODAKOS_OTA_DIRECT_AB map to C3 + ota_ab") {
    constexpr auto identity = rodakos::CurrentBoardIdentity();
    RODAK_CHECK_EQ(std::string(identity.product_key), "rymcu-esp32c3-devkitm-1");
    RODAK_CHECK_EQ(std::string(identity.board_type), "rymcu_esp32c3_devkitm_1");
    RODAK_CHECK_EQ(std::string(identity.ota_target_slot), "ota_ab");
}

RODAK_TEST("DirectAbOta NVS state round-trips alternating A/B slots and clears cleanly") {
    ota_report_host::Reset();
    rodakos::DirectAbOtaRecord loaded;
    RODAK_CHECK_EQ(rodakos::LoadDirectAbOtaRecordStatus(loaded), rodakos::OtaUpdateLoadResult::kEmpty);

    rodakos::DirectAbOtaRecord booting;
    booting.phase = rodakos::DirectAbOtaPhase::kBootingNew;
    booting.task_no = "ota_1700000000_abcd1234";
    booting.target_version = "1.2.0";
    booting.target_subtype = ESP_PARTITION_SUBTYPE_APP_OTA_1;
    booting.target_address = 0x1f0000;
    booting.detail = "switching";
    RODAK_CHECK(rodakos::SaveDirectAbOtaRecord(booting));

    RODAK_CHECK_EQ(rodakos::LoadDirectAbOtaRecordStatus(loaded), rodakos::OtaUpdateLoadResult::kValid);
    RODAK_CHECK_EQ(loaded.phase, rodakos::DirectAbOtaPhase::kBootingNew);
    RODAK_CHECK_EQ(loaded.task_no, booting.task_no);
    RODAK_CHECK_EQ(loaded.target_version, "1.2.0");
    RODAK_CHECK_EQ(loaded.target_subtype, ESP_PARTITION_SUBTYPE_APP_OTA_1);
    RODAK_CHECK_EQ(loaded.target_address, 0x1f0000U);

    booting.phase = rodakos::DirectAbOtaPhase::kConfirmed;
    RODAK_CHECK(rodakos::SaveDirectAbOtaRecord(booting));
    RODAK_CHECK_EQ(rodakos::LoadDirectAbOtaRecordStatus(loaded), rodakos::OtaUpdateLoadResult::kValid);
    RODAK_CHECK_EQ(loaded.phase, rodakos::DirectAbOtaPhase::kConfirmed);

    RODAK_CHECK(rodakos::ClearDirectAbOtaRecord());
    RODAK_CHECK_EQ(rodakos::LoadDirectAbOtaRecordStatus(loaded), rodakos::OtaUpdateLoadResult::kEmpty);
}

RODAK_TEST("VerifyDirectAbOtaSignature accepts ota_ab or same-product ota_0 fallback and blocks cross-product") {
    rodakos::OtaUpdateRecord rec;
    rec.task_no = "test-ota";
    rec.target_version = "1.0";
    rec.pending_size = 13000;
    rec.pending_sha256 = kDigest;

    constexpr auto c3 = rodakos::CurrentBoardIdentity();
    RODAK_CHECK(rodakos::VerifyDirectAbOtaSignature(rec, kC3AbSignature, c3, true));
    RODAK_CHECK(rodakos::VerifyDirectAbOtaSignature(rec, kC3Slot0Signature, c3, true));
    RODAK_CHECK_FALSE(rodakos::VerifyDirectAbOtaSignature(rec, kC3Slot0Signature, c3, false));

    // BigSmart and ESP32-DevKitC signatures must be rejected on ESP32-C3.
    RODAK_CHECK_FALSE(rodakos::VerifyDirectAbOtaSignature(rec, kSignature, c3, true));
    RODAK_CHECK_FALSE(rodakos::VerifyDirectAbOtaSignature(rec, kEsp32AbSignature, c3, true));
}

RODAK_TEST("Direct A/B OTA streams 4 KB chunks to passive slot, confirms PENDING_VERIFY boot, and reports success") {
    ota_report_host::Reset();
    rodakos::DeviceCloudConfigService cloud;
    rodakos::OtaUpdateService service(cloud, nullptr);
    AppMainPumpGuard pump(service);

    std::vector<std::string> progress_events;
    service.SetProgressPublisher([&](const std::string& payload, bool) {
        progress_events.push_back(payload);
        return true;
    });

    const std::string firmware = ValidImageBytes();
    RODAK_CHECK_EQ(firmware.size(), 13000U);

    // 1. Download ticket -> 2. Signed manifest (ota_ab) -> 3. Binary artifact stream.
    ota_report_host::EnqueueHttpResponse({200, R"({"code":200,"data":{"ticketId":"t-1"}})", ESP_OK});
    ota_report_host::EnqueueHttpResponse({200, MakeManifestResponse(kC3AbSignature), ESP_OK});
    ota_report_host::EnqueueHttpResponse({200, firmware, ESP_OK});

    RODAK_CHECK(service.HandleNotification(
        R"({"protocolVersion":2,"taskNo":"test-ota","fromVersion":"1.0.0-host","toVersion":"1.0"})"));
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();

    const auto after_flash = ota_report_host::GetSnapshot();
    RODAK_CHECK_EQ(after_flash.ota_begin_count, 1);
    // 13,000 bytes streamed in 4,096-byte chunks -> 4 writes (4096 + 4096 + 4096 + 712).
    RODAK_CHECK_EQ(after_flash.ota_write_count, 4);
    RODAK_CHECK_EQ(after_flash.ota_end_count, 1);
    RODAK_CHECK_EQ(after_flash.ota_abort_count, 0);
    RODAK_CHECK_EQ(after_flash.flashed_bytes, firmware);
    RODAK_CHECK_EQ(after_flash.selected_boot_subtype, ESP_PARTITION_SUBTYPE_APP_OTA_1);
    RODAK_CHECK_EQ(after_flash.restart_count, 1);

    bool saw_downloading = false;
    bool saw_verifying = false;
    bool saw_staged = false;
    for (const auto& event : progress_events) {
        if (event.find("\"downloading\"") != std::string::npos) saw_downloading = true;
        if (event.find("\"verifying\"") != std::string::npos) saw_verifying = true;
        if (event.find("\"staged\"") != std::string::npos) saw_staged = true;
    }
    RODAK_CHECK(saw_downloading);
    RODAK_CHECK(saw_verifying);
    RODAK_CHECK(saw_staged);

    rodakos::DirectAbOtaRecord booting;
    RODAK_CHECK_EQ(rodakos::LoadDirectAbOtaRecordStatus(booting), rodakos::OtaUpdateLoadResult::kValid);
    RODAK_CHECK_EQ(booting.phase, rodakos::DirectAbOtaPhase::kBootingNew);
    RODAK_CHECK_EQ(booting.target_subtype, ESP_PARTITION_SUBTYPE_APP_OTA_1);

    // Simulate reboot onto passive ota_1 in ESP_OTA_IMG_PENDING_VERIFY state.
    ota_report_host::StopAppMainPump();
    ota_report_host::SetRunningPartitionSubtype(ESP_PARTITION_SUBTYPE_APP_OTA_1);
    ota_report_host::SetRunningPartitionState(ESP_OTA_IMG_PENDING_VERIFY);

    rodakos::OtaUpdateService post_reboot_service(cloud, nullptr);
    AppMainPumpGuard post_pump(post_reboot_service);
    std::vector<std::string> post_progress;
    post_reboot_service.SetProgressPublisher([&](const std::string& payload, bool) {
        post_progress.push_back(payload);
        return true;
    });

    RODAK_CHECK(post_reboot_service.ConfirmRunningImage());
    rodakos::DirectAbOtaRecord confirmed;
    RODAK_CHECK_EQ(rodakos::LoadDirectAbOtaRecordStatus(confirmed), rodakos::OtaUpdateLoadResult::kValid);
    RODAK_CHECK_EQ(confirmed.phase, rodakos::DirectAbOtaPhase::kConfirmed);
    RODAK_CHECK_EQ(ota_report_host::GetSnapshot().mark_valid_count, 1);

    // Network ready reports success to Rodak and clears NVS record.
    ota_report_host::EnqueueHttpResponse({200, R"({"code":200})", ESP_OK});
    post_reboot_service.OnNetworkReady();
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();

    rodakos::DirectAbOtaRecord cleared;
    RODAK_CHECK_EQ(rodakos::LoadDirectAbOtaRecordStatus(cleared), rodakos::OtaUpdateLoadResult::kEmpty);
    const auto final_snap = ota_report_host::GetSnapshot();
    RODAK_CHECK_FALSE(final_snap.http_post_bodies.empty());
    RODAK_CHECK(final_snap.http_post_bodies.back().find("\"success\":true") != std::string::npos);
    RODAK_CHECK_FALSE(post_progress.empty());
    RODAK_CHECK(post_progress.back().find("\"success\"") != std::string::npos);
}

RODAK_TEST("Direct A/B OTA rejects wrong-product signature and oversized image BEFORE erasing flash") {
    // 1. Wrong-product signature (signed for rymcu-bigsmart instead of rymcu-esp32c3-devkitm-1).
    ota_report_host::Reset();
    rodakos::DeviceCloudConfigService cloud;
    rodakos::OtaUpdateService service(cloud, nullptr);
    AppMainPumpGuard pump(service);

    ota_report_host::EnqueueHttpResponse({200, R"({"code":200,"data":{"ticketId":"t-bad-sig"}})", ESP_OK});
    ota_report_host::EnqueueHttpResponse({200, MakeManifestResponse(kSignature), ESP_OK});
    ota_report_host::EnqueueHttpResponse({200, R"({"code":200})", ESP_OK});  // failure report

    RODAK_CHECK(service.HandleNotification(
        R"({"protocolVersion":2,"taskNo":"test-ota","fromVersion":"1.0.0-host","toVersion":"1.0"})"));
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();

    const auto sig_snap = ota_report_host::GetSnapshot();
    RODAK_CHECK_EQ(sig_snap.ota_begin_count, 0);
    RODAK_CHECK_EQ(sig_snap.ota_write_count, 0);
    RODAK_CHECK_EQ(sig_snap.selected_boot_subtype, -1);
    RODAK_CHECK_EQ(sig_snap.restart_count, 0);
    RODAK_CHECK_FALSE(sig_snap.http_post_bodies.empty());
    RODAK_CHECK(sig_snap.http_post_bodies.back().find("SIGNATURE_INVALID") != std::string::npos);

    // 2. Valid signature, but manifest fileSize (13,000 B) exceeds passive partition size (8,192 B).
    ota_report_host::StopAppMainPump();
    ota_report_host::Reset();
    ota_report_host::SetPassivePartitionSize(8192);
    rodakos::OtaUpdateService size_service(cloud, nullptr);
    AppMainPumpGuard size_pump(size_service);

    ota_report_host::EnqueueHttpResponse({200, R"({"code":200,"data":{"ticketId":"t-oversize"}})", ESP_OK});
    ota_report_host::EnqueueHttpResponse({200, MakeManifestResponse(kC3AbSignature), ESP_OK});
    ota_report_host::EnqueueHttpResponse({200, R"({"code":200})", ESP_OK});  // failure report

    RODAK_CHECK(size_service.HandleNotification(
        R"({"protocolVersion":2,"taskNo":"test-ota","fromVersion":"1.0.0-host","toVersion":"1.0"})"));
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();

    const auto size_snap = ota_report_host::GetSnapshot();
    RODAK_CHECK_EQ(size_snap.ota_begin_count, 0);
    RODAK_CHECK_EQ(size_snap.selected_boot_subtype, -1);
    RODAK_CHECK_EQ(size_snap.restart_count, 0);
    RODAK_CHECK_FALSE(size_snap.http_post_bodies.empty());
    RODAK_CHECK(size_snap.http_post_bodies.back().find("IMAGE_TOO_LARGE") != std::string::npos);
}

RODAK_TEST("Direct A/B OTA aborts on SHA-256 mismatch BEFORE esp_ota_end and esp_ota_set_boot_partition") {
    ota_report_host::Reset();
    rodakos::DeviceCloudConfigService cloud;
    rodakos::OtaUpdateService service(cloud, nullptr);
    AppMainPumpGuard pump(service);

    ota_report_host::EnqueueHttpResponse({200, R"({"code":200,"data":{"ticketId":"t-tamper"}})", ESP_OK});
    ota_report_host::EnqueueHttpResponse({200, MakeManifestResponse(kC3AbSignature), ESP_OK});
    ota_report_host::EnqueueHttpResponse({200, TamperedImageBytes(), ESP_OK});
    ota_report_host::EnqueueHttpResponse({200, R"({"code":200})", ESP_OK});  // failure report

    RODAK_CHECK(service.HandleNotification(
        R"({"protocolVersion":2,"taskNo":"test-ota","fromVersion":"1.0.0-host","toVersion":"1.0"})"));
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();

    const auto snap = ota_report_host::GetSnapshot();
    RODAK_CHECK_EQ(snap.ota_begin_count, 1);
    RODAK_CHECK_EQ(snap.ota_abort_count, 1);
    RODAK_CHECK_EQ(snap.ota_end_count, 0);
    RODAK_CHECK_EQ(snap.selected_boot_subtype, -1);
    RODAK_CHECK_EQ(snap.restart_count, 0);
    RODAK_CHECK_FALSE(snap.http_post_bodies.empty());
    RODAK_CHECK(snap.http_post_bodies.back().find("CHECKSUM_MISMATCH") != std::string::npos);
}

RODAK_TEST("Direct A/B OTA detects bootloader rollback and retries failed HTTP report until acknowledged") {
    ota_report_host::Reset();
    rodakos::DirectAbOtaRecord booting;
    booting.phase = rodakos::DirectAbOtaPhase::kBootingNew;
    booting.task_no = "task-rollback-ab";
    booting.target_version = "2.1.0";
    booting.target_subtype = ESP_PARTITION_SUBTYPE_APP_OTA_1;
    booting.target_address = 0x1f0000;
    RODAK_CHECK(rodakos::SaveDirectAbOtaRecord(booting));

    // Bootloader rolled back to ota_0 instead of booting target ota_1.
    ota_report_host::SetRunningPartitionSubtype(ESP_PARTITION_SUBTYPE_APP_OTA_0);

    rodakos::DeviceCloudConfigService cloud;
    rodakos::OtaUpdateService service(cloud, nullptr);
    AppMainPumpGuard pump(service);

    RODAK_CHECK(service.ConfirmRunningImage());
    rodakos::DirectAbOtaRecord rolled_back;
    RODAK_CHECK_EQ(rodakos::LoadDirectAbOtaRecordStatus(rolled_back), rodakos::OtaUpdateLoadResult::kValid);
    RODAK_CHECK_EQ(rolled_back.phase, rodakos::DirectAbOtaPhase::kRollbackFailed);
    RODAK_CHECK_EQ(rolled_back.error_code, "BOOT_ROLLBACK");

    // First report gets 503 -> timer retry -> second report gets 200 and clears NVS.
    ota_report_host::EnqueueHttpResponse({503, R"({"code":503})", ESP_OK});
    ota_report_host::EnqueueHttpResponse({200, R"({"code":200})", ESP_OK});

    service.OnNetworkReady();
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();
    RODAK_CHECK(ota_report_host::GetSnapshot().timer_armed);

    RODAK_CHECK(ota_report_host::FireRetryTimer());
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();

    rodakos::DirectAbOtaRecord after;
    RODAK_CHECK_EQ(rodakos::LoadDirectAbOtaRecordStatus(after), rodakos::OtaUpdateLoadResult::kEmpty);
    const auto done = ota_report_host::GetSnapshot();
    RODAK_CHECK_FALSE(done.http_post_bodies.empty());
    RODAK_CHECK(done.http_post_bodies.back().find("\"success\":false") != std::string::npos);
    RODAK_CHECK(done.http_post_bodies.back().find("BOOT_ROLLBACK") != std::string::npos);
}
