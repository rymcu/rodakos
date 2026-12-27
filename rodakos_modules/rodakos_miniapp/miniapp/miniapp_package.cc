#include "miniapp/miniapp_package.h"

#include "miniapp/miniapp_quota_ledger.h"
#include "rodak_sha256.h"

#include <cJSON.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <mbedtls/version.h>
#include <psa/crypto.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <set>
#include <string_view>

namespace rodakos {
namespace {

constexpr std::string_view kBundleMagic = "RMINI1";
constexpr std::string_view kManifestSchema = "rodak-miniapp-v1";
constexpr std::string_view kSigningDomainPrefix = "rodak-miniapp-v1\n";

uint16_t ReadLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t ReadLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

bool ParseRsa2048PublicKey(mbedtls_pk_context& key, const std::string& pem) {
    if (pem.empty() || pem.size() > 2048 || psa_crypto_init() != PSA_SUCCESS) {
        return false;
    }
    if (mbedtls_pk_parse_public_key(
            &key, reinterpret_cast<const unsigned char*>(pem.c_str()), pem.size() + 1) != 0) {
        return false;
    }
    if (mbedtls_pk_get_bitlen(&key) != 2048) {
        return false;
    }
#if MBEDTLS_VERSION_MAJOR >= 4
    return mbedtls_pk_can_do_psa(
        &key, PSA_ALG_RSA_PKCS1V15_SIGN(PSA_ALG_SHA_256), PSA_KEY_USAGE_VERIFY_HASH);
#else
    return mbedtls_pk_can_do(&key, MBEDTLS_PK_RSA) != 0;
#endif
}

cJSON* ParseStrictJson(const char* text, size_t length) {
    const char* end = nullptr;
    cJSON* root = cJSON_ParseWithLengthOpts(text, length, &end, false);
    while (end != nullptr && end < text + length &&
           (*end == ' ' || *end == '\n' || *end == '\r' || *end == '\t')) {
        ++end;
    }
    if (root == nullptr || end != text + length) {
        cJSON_Delete(root);
        return nullptr;
    }
    return root;
}

bool ValidateUniqueKeysRecursive(const cJSON* node) {
    if (cJSON_IsObject(node)) {
        std::set<std::string> seen;
        for (const cJSON* child = node->child; child != nullptr; child = child->next) {
            if (child->string == nullptr || !seen.insert(child->string).second) {
                return false;
            }
            if (!ValidateUniqueKeysRecursive(child)) {
                return false;
            }
        }
        return true;
    }
    if (cJSON_IsArray(node)) {
        for (const cJSON* child = node->child; child != nullptr; child = child->next) {
            if (!ValidateUniqueKeysRecursive(child)) {
                return false;
            }
        }
    }
    return true;
}

bool ValidateAllowedManifestKeys(const cJSON* object) {
    static const std::set<std::string_view> kAllowedKeys = {
        "schema",
        "appId",
        "title",
        "version",
        "keyId",
        "psramQuotaBytes",
        "maxMemoryPages",
        "instructionBudget",
        "permissions",
        "wasmSize",
        "wasmSha256",
        "iconWidth",
        "iconHeight",
        "iconSize",
        "iconSha256",
    };
    for (const cJSON* item = object->child; item != nullptr; item = item->next) {
        if (item->string == nullptr || !kAllowedKeys.contains(item->string)) {
            return false;
        }
    }
    return true;
}

bool ReadRequiredString(const cJSON* object, const char* name, std::string& out) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(object, name);
    if (!cJSON_IsString(item) || item->valuestring == nullptr) {
        return false;
    }
    out = item->valuestring;
    return true;
}

bool ReadIntegerRange(const cJSON* object,
                      const char* name,
                      bool required,
                      uint64_t default_val,
                      uint64_t min_val,
                      uint64_t max_val,
                      uint64_t& out) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(object, name);
    if (item == nullptr) {
        if (required) {
            return false;
        }
        out = default_val;
        return true;
    }
    if (!cJSON_IsNumber(item) || !std::isfinite(item->valuedouble) ||
        item->valuedouble < static_cast<double>(min_val) ||
        item->valuedouble > static_cast<double>(max_val) ||
        std::floor(item->valuedouble) != item->valuedouble) {
        return false;
    }
    out = static_cast<uint64_t>(item->valuedouble);
    return true;
}

bool IsCleanTitle(std::string_view title) {
    if (title.empty() || title.size() > 32) {
        return false;
    }
    return std::all_of(title.begin(), title.end(), [](unsigned char ch) {
        return ch >= 0x20 && ch != 0x7f;
    });
}

bool ComputeSha256Hex(std::span<const uint8_t> bytes, std::string& out_hex) {
    Sha256 sha;
    std::array<unsigned char, 32> digest = {};
    if (!sha.Start() || !sha.Update(bytes.data(), bytes.size()) || !sha.Finish(digest)) {
        return false;
    }
    out_hex = Sha256ToHex(digest);
    return true;
}

}  // namespace

bool IsValidMiniAppAppId(std::string_view app_id) {
    if (app_id.size() < 2 || app_id.size() > 31) {
        return false;
    }
    const unsigned char first = static_cast<unsigned char>(app_id.front());
    if (first < 'a' || first > 'z') {
        return false;
    }
    return std::all_of(app_id.begin() + 1, app_id.end(), [](unsigned char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
    });
}

bool IsValidMiniAppSha256Hex(std::string_view digest) {
    return digest.size() == 64 &&
           std::all_of(digest.begin(), digest.end(), [](unsigned char ch) {
               return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
           });
}

bool ComputeMiniAppPublicKeyId(const std::string& public_key_pem, std::string& out_key_id) {
    out_key_id.clear();
    mbedtls_pk_context key;
    mbedtls_pk_init(&key);
    std::array<uint8_t, 512> der = {};
    const int der_len = ParseRsa2048PublicKey(key, public_key_pem)
                            ? mbedtls_pk_write_pubkey_der(&key, der.data(), der.size())
                            : -1;
    mbedtls_pk_free(&key);
    if (der_len <= 0) {
        return false;
    }
    return ComputeSha256Hex(
        std::span<const uint8_t>(der.data() + der.size() - static_cast<size_t>(der_len),
                                 static_cast<size_t>(der_len)),
        out_key_id);
}

bool VerifyMiniAppPackage(std::span<const uint8_t> bundle,
                          const std::string& trusted_public_key_pem,
                          const std::string& expected_key_id,
                          VerifiedMiniAppPackage& out_package,
                          std::string& error) {
    out_package = {};
    if (bundle.size() < kMiniAppHeaderBytes + 1 + kMiniAppSignatureBytes ||
        bundle.size() > kMiniAppMaxBundleBytes) {
        error = "bundle_size_invalid";
        return false;
    }
    if (std::memcmp(bundle.data(), kBundleMagic.data(), kBundleMagic.size()) != 0) {
        error = "bundle_magic_invalid";
        return false;
    }
    const uint16_t format_version = ReadLe16(bundle.data() + 6);
    const uint32_t manifest_len = ReadLe32(bundle.data() + 8);
    const uint16_t sig_len = ReadLe16(bundle.data() + 12);
    const uint16_t flags = ReadLe16(bundle.data() + 14);
    if (format_version != 1 || flags != 0 || sig_len != kMiniAppSignatureBytes ||
        manifest_len == 0 || manifest_len > kMiniAppMaxManifestBytes) {
        error = "bundle_header_invalid";
        return false;
    }
    const size_t payload_offset = kMiniAppHeaderBytes + manifest_len + kMiniAppSignatureBytes;
    if (payload_offset > bundle.size()) {
        error = "bundle_truncated";
        return false;
    }

    const uint8_t* manifest_ptr = bundle.data() + kMiniAppHeaderBytes;
    if (std::memchr(manifest_ptr, '\0', manifest_len) != nullptr) {
        error = "manifest_contains_nul";
        return false;
    }
    const uint8_t* sig_ptr = manifest_ptr + manifest_len;

    std::string actual_key_id;
    if (!ComputeMiniAppPublicKeyId(trusted_public_key_pem, actual_key_id)) {
        error = "publisher_key_invalid";
        return false;
    }
    if (!expected_key_id.empty() && actual_key_id != expected_key_id) {
        error = "publisher_key_mismatch";
        return false;
    }

    Sha256 sig_hash;
    std::array<unsigned char, 32> sig_digest = {};
    if (!sig_hash.Start() ||
        !sig_hash.Update(kSigningDomainPrefix.data(), kSigningDomainPrefix.size()) ||
        !sig_hash.Update(manifest_ptr, manifest_len) ||
        !sig_hash.Finish(sig_digest)) {
        error = "signature_hash_failed";
        return false;
    }

    mbedtls_pk_context key;
    mbedtls_pk_init(&key);
    const bool sig_ok =
        ParseRsa2048PublicKey(key, trusted_public_key_pem) &&
        mbedtls_pk_verify(&key,
                          MBEDTLS_MD_SHA256,
                          sig_digest.data(),
                          sig_digest.size(),
                          sig_ptr,
                          kMiniAppSignatureBytes) == 0;
    mbedtls_pk_free(&key);
    if (!sig_ok) {
        error = "signature_invalid";
        return false;
    }

    cJSON* root = ParseStrictJson(reinterpret_cast<const char*>(manifest_ptr), manifest_len);
    if (root == nullptr || !cJSON_IsObject(root) ||
        !ValidateUniqueKeysRecursive(root) || !ValidateAllowedManifestKeys(root)) {
        cJSON_Delete(root);
        error = "manifest_json_invalid";
        return false;
    }

    std::string schema;
    MiniAppManifest parsed;
    uint64_t version_u64 = 0;
    uint64_t quota_u64 = 0;
    uint64_t max_pages_u64 = 0;
    uint64_t budget_u64 = 0;
    uint64_t wasm_size_u64 = 0;
    uint64_t icon_w_u64 = 0;
    uint64_t icon_h_u64 = 0;
    uint64_t icon_size_u64 = 0;

    bool ok = ReadRequiredString(root, "schema", schema) && schema == kManifestSchema &&
              ReadRequiredString(root, "appId", parsed.app_id) &&
              IsValidMiniAppAppId(parsed.app_id) &&
              ReadRequiredString(root, "title", parsed.title) &&
              IsCleanTitle(parsed.title) &&
              ReadIntegerRange(root, "version", true, 0, 1, 0xffffffffULL, version_u64) &&
              ReadRequiredString(root, "keyId", parsed.key_id) &&
              parsed.key_id == actual_key_id &&
              ReadIntegerRange(root,
                               "psramQuotaBytes",
                               false,
                               kMiniAppDefaultQuotaBytes,
                               kMiniAppMinQuotaBytes,
                               kMiniAppMaxQuotaBytes,
                               quota_u64) &&
              ReadIntegerRange(
                  root, "maxMemoryPages", true, 0, 1, kMiniAppMaxLinearMemoryPages, max_pages_u64) &&
              ReadIntegerRange(root,
                               "instructionBudget",
                               false,
                               kMiniAppDefaultInstructionBudget,
                               kMiniAppMinInstructionBudget,
                               kMiniAppMaxInstructionBudget,
                               budget_u64) &&
              ReadIntegerRange(root, "wasmSize", true, 0, 8, kMiniAppMaxWasmBytes, wasm_size_u64) &&
              ReadRequiredString(root, "wasmSha256", parsed.wasm_sha256) &&
              IsValidMiniAppSha256Hex(parsed.wasm_sha256) &&
              ReadIntegerRange(root, "iconSize", false, 0, 0, 64u * 64u * 2u, icon_size_u64);

    const cJSON* perms = cJSON_GetObjectItemCaseSensitive(root, "permissions");
    if (!cJSON_IsArray(perms)) {
        ok = false;
    } else {
        std::set<std::string> seen_perms;
        for (const cJSON* perm = perms->child; perm != nullptr; perm = perm->next) {
            if (!cJSON_IsString(perm) || perm->valuestring == nullptr ||
                !seen_perms.insert(perm->valuestring).second) {
                ok = false;
                break;
            }
            const std::string_view p(perm->valuestring);
            if (p == "ui") {
                parsed.capabilities |= kMiniAppCapUi;
            } else if (p == "sensor_readonly") {
                parsed.capabilities |= kMiniAppCapSensorReadOnly;
            } else if (p == "storage_sandbox") {
                parsed.capabilities |= kMiniAppCapStorageSandbox;
            } else {
                ok = false;
                break;
            }
        }
    }

    if (ok && icon_size_u64 > 0) {
        ok = ReadIntegerRange(root, "iconWidth", true, 0, 1, 64, icon_w_u64) &&
             ReadIntegerRange(root, "iconHeight", true, 0, 1, 64, icon_h_u64) &&
             icon_size_u64 == icon_w_u64 * icon_h_u64 * 2u &&
             ReadRequiredString(root, "iconSha256", parsed.icon_sha256) &&
             IsValidMiniAppSha256Hex(parsed.icon_sha256);
    } else if (ok) {
        ok = ReadIntegerRange(root, "iconWidth", false, 0, 0, 0, icon_w_u64) &&
             ReadIntegerRange(root, "iconHeight", false, 0, 0, 0, icon_h_u64) &&
             cJSON_GetObjectItemCaseSensitive(root, "iconSha256") == nullptr;
    }
    cJSON_Delete(root);

    if (!ok) {
        error = "manifest_fields_invalid";
        return false;
    }
    if (max_pages_u64 * 65536ULL > (quota_u64 * 3ULL) / 4ULL) {
        error = "manifest_memory_exceeds_quota_ratio";
        return false;
    }

    parsed.version = static_cast<uint32_t>(version_u64);
    parsed.psram_quota_bytes = static_cast<size_t>(quota_u64);
    parsed.max_memory_pages = static_cast<uint32_t>(max_pages_u64);
    parsed.instruction_budget = static_cast<uint32_t>(budget_u64);
    parsed.wasm_size = static_cast<size_t>(wasm_size_u64);
    parsed.icon_width = static_cast<uint16_t>(icon_w_u64);
    parsed.icon_height = static_cast<uint16_t>(icon_h_u64);
    parsed.icon_size = static_cast<size_t>(icon_size_u64);

    if (bundle.size() - payload_offset != parsed.wasm_size + parsed.icon_size) {
        error = "bundle_payload_length_mismatch";
        return false;
    }

    const std::span<const uint8_t> wasm_slice(bundle.data() + payload_offset, parsed.wasm_size);
    std::string actual_wasm_sha;
    if (!ComputeSha256Hex(wasm_slice, actual_wasm_sha) || actual_wasm_sha != parsed.wasm_sha256) {
        error = "wasm_sha256_mismatch";
        return false;
    }

    if (parsed.icon_size > 0) {
        const std::span<const uint8_t> icon_slice(
            bundle.data() + payload_offset + parsed.wasm_size, parsed.icon_size);
        std::string actual_icon_sha;
        if (!ComputeSha256Hex(icon_slice, actual_icon_sha) ||
            actual_icon_sha != parsed.icon_sha256) {
            error = "icon_sha256_mismatch";
            return false;
        }
        out_package.icon_rgb565.assign(icon_slice.begin(), icon_slice.end());
    }

    out_package.manifest = std::move(parsed);
    out_package.wasm_bytes.assign(wasm_slice.begin(), wasm_slice.end());
    error.clear();
    return true;
}

}  // namespace rodakos
