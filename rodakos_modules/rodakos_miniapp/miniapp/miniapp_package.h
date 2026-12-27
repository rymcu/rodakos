#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace rodakos {

inline constexpr size_t kMiniAppHeaderBytes = 16;
inline constexpr size_t kMiniAppSignatureBytes = 256;
inline constexpr size_t kMiniAppMaxManifestBytes = 16384;
inline constexpr size_t kMiniAppMaxWasmBytes = 262144;
inline constexpr size_t kMiniAppMaxBundleBytes = 524288;
inline constexpr uint32_t kMiniAppMaxLinearMemoryPages = 16;
inline constexpr uint32_t kMiniAppMinInstructionBudget = 1000;
inline constexpr uint32_t kMiniAppDefaultInstructionBudget = 4000000;
inline constexpr uint32_t kMiniAppMaxInstructionBudget = 4000000;

enum MiniAppCapability : uint32_t {
    kMiniAppCapNone = 0,
    kMiniAppCapUi = 1u << 0,
    kMiniAppCapSensorReadOnly = 1u << 1,
    kMiniAppCapStorageSandbox = 1u << 2,
};

struct MiniAppManifest {
    std::string app_id;
    std::string title;
    uint32_t version = 0;
    std::string key_id;
    size_t psram_quota_bytes = 1048576;
    uint32_t max_memory_pages = 1;
    uint32_t instruction_budget = kMiniAppDefaultInstructionBudget;
    uint32_t capabilities = kMiniAppCapNone;
    size_t wasm_size = 0;
    std::string wasm_sha256;
    uint16_t icon_width = 0;
    uint16_t icon_height = 0;
    size_t icon_size = 0;
    std::string icon_sha256;
};

struct VerifiedMiniAppPackage {
    MiniAppManifest manifest;
    std::vector<uint8_t> wasm_bytes;
    std::vector<uint8_t> icon_rgb565;
};

bool IsValidMiniAppAppId(std::string_view app_id);
bool IsValidMiniAppSha256Hex(std::string_view digest);
bool ComputeMiniAppPublicKeyId(const std::string& public_key_pem, std::string& out_key_id);

bool VerifyMiniAppPackage(std::span<const uint8_t> bundle,
                          const std::string& trusted_public_key_pem,
                          const std::string& expected_key_id,
                          VerifiedMiniAppPackage& out_package,
                          std::string& error);

}  // namespace rodakos
