#include "test_framework.h"

#include "miniapp/miniapp_capability_broker.h"
#include "miniapp/miniapp_package.h"
#include "miniapp/miniapp_phone_app.h"
#include "miniapp/miniapp_quota_ledger.h"
#include "miniapp/miniapp_sandbox.h"
#include "miniapp/miniapp_wasm_validator.h"
#include "miniapp_test_keys.h"
#include "phone_os/phone_system.h"
#include "phone_ui/phone_ui.h"
#include "rodak_sha256.h"

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <mbedtls/version.h>
#include <psa/crypto.h>
#include <src/others/test/lv_test.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// Host PhoneShell implementation mounting overlays on lv_layer_top() and enforcing lock-screen
// navigation blocking identical to production PhoneShell.
PhoneShell::PhoneShell(PhoneSystem& system, PhoneUi& ui, PhoneServices& services)
    : system_(system), ui_(ui), services_(services) {}

bool PhoneShell::Initialize() {
    initialized_ = true;
    gestures_available_ = true;
    return true;
}

bool PhoneShell::PrepareNavigation() {
    if (locked()) {
        return false;
    }
    if (control_center_open()) {
        DestroyOverlay();
        mode_ = PhoneShellMode::kNone;
    }
    return true;
}

void PhoneShell::DestroyOverlay() {
    if (overlay_ != nullptr) {
        lv_obj_delete(overlay_);
        overlay_ = nullptr;
    }
}

void PhoneShell::CloseCallback(lv_event_t* event) {
    auto* self = static_cast<PhoneShell*>(lv_event_get_user_data(event));
    if (self != nullptr) {
        self->DestroyOverlay();
        self->mode_ = PhoneShellMode::kNone;
    }
}

bool PhoneShell::Lock() {
    if (!initialized_) {
        return false;
    }
    PhoneUiLock lock(ui_);
    DestroyOverlay();
    mode_ = PhoneShellMode::kLocked;
    overlay_ = lv_obj_create(lv_layer_top());
    lv_obj_set_size(overlay_, 320, 240);
    lv_obj_add_event_cb(overlay_, CloseCallback, LV_EVENT_CLICKED, this);
    lv_obj_move_foreground(overlay_);
    return true;
}

bool PhoneShell::ToggleControlCenter() {
    if (!initialized_ || locked()) {
        return false;
    }
    PhoneUiLock lock(ui_);
    if (control_center_open()) {
        DestroyOverlay();
        mode_ = PhoneShellMode::kNone;
    } else {
        DestroyOverlay();
        mode_ = PhoneShellMode::kControlCenter;
        overlay_ = lv_obj_create(lv_layer_top());
        lv_obj_set_size(overlay_, 320, 240);
        lv_obj_move_foreground(overlay_);
    }
    return true;
}

void PhoneShell::RefreshTheme() {}
void PhoneShell::HidePrivateContentNow() {}
void PhoneShell::SetRemoteControlIndicatorVisible(bool) {}
bool PhoneShell::SetLockOnBoot(bool enabled) {
    preferences_.lock_on_boot = enabled;
    return true;
}
bool PhoneShell::SetControlCenterGestureEnabled(bool enabled) {
    preferences_.control_center_gesture_enabled = enabled;
    return true;
}

namespace {

constexpr uint8_t kValI32 = 0x7f;

void AppendU32Leb(std::vector<uint8_t>& out, uint32_t value) {
    do {
        uint8_t byte = static_cast<uint8_t>(value & 0x7fu);
        value >>= 7u;
        if (value != 0) {
            byte |= 0x80u;
        }
        out.push_back(byte);
    } while (value != 0);
}

void AppendI32Leb(std::vector<uint8_t>& out, int32_t value) {
    bool more = true;
    while (more) {
        uint8_t byte = static_cast<uint8_t>(value & 0x7f);
        value >>= 7;
        if ((value == 0 && (byte & 0x40u) == 0) || (value == -1 && (byte & 0x40u) != 0)) {
            more = false;
        } else {
            byte |= 0x80u;
        }
        out.push_back(byte);
    }
}

void AppendName(std::vector<uint8_t>& out, std::string_view text) {
    AppendU32Leb(out, static_cast<uint32_t>(text.size()));
    out.insert(out.end(), text.begin(), text.end());
}

void AppendSection(std::vector<uint8_t>& wasm, uint8_t id, const std::vector<uint8_t>& body) {
    wasm.push_back(id);
    AppendU32Leb(wasm, static_cast<uint32_t>(body.size()));
    wasm.insert(wasm.end(), body.begin(), body.end());
}

void OpI32Const(std::vector<uint8_t>& code, int32_t v) {
    code.push_back(0x41);
    AppendI32Leb(code, v);
}

void OpLocalGet(std::vector<uint8_t>& code, uint32_t idx) {
    code.push_back(0x20);
    AppendU32Leb(code, idx);
}

void OpLocalSet(std::vector<uint8_t>& code, uint32_t idx) {
    code.push_back(0x21);
    AppendU32Leb(code, idx);
}

void OpCall(std::vector<uint8_t>& code, uint32_t func_idx) {
    code.push_back(0x10);
    AppendU32Leb(code, func_idx);
}

struct WasmModuleBuilder {
    struct FuncType {
        std::vector<uint8_t> params;
        std::vector<uint8_t> results;
    };
    struct ImportFunc {
        std::string mod;
        std::string name;
        uint32_t type_idx = 0;
    };
    struct DefinedFunc {
        uint32_t type_idx = 0;
        uint32_t i32_locals = 0;
        std::vector<uint8_t> body;  // without trailing 0x0b end
    };
    struct ExportEntry {
        std::string name;
        uint8_t kind = 0x00;
        uint32_t index = 0;
    };
    struct DataSegment {
        int32_t offset = 0;
        std::vector<uint8_t> bytes;
    };

    std::vector<FuncType> types;
    std::vector<ImportFunc> imports;
    std::vector<DefinedFunc> funcs;
    std::vector<ExportEntry> exports;
    std::vector<DataSegment> data_segments;
    uint32_t initial_pages = 1;
    uint32_t max_pages = 2;
    bool has_memory = true;
    std::optional<uint32_t> start_func_idx;

    uint32_t AddI32Type(size_t param_count, size_t result_count) {
        FuncType ft;
        ft.params.assign(param_count, kValI32);
        ft.results.assign(result_count, kValI32);
        for (size_t i = 0; i < types.size(); ++i) {
            if (types[i].params == ft.params && types[i].results == ft.results) {
                return static_cast<uint32_t>(i);
            }
        }
        types.push_back(std::move(ft));
        return static_cast<uint32_t>(types.size() - 1);
    }

    uint32_t AddImport(std::string mod, std::string name, size_t params, size_t results) {
        const uint32_t tidx = AddI32Type(params, results);
        imports.push_back({std::move(mod), std::move(name), tidx});
        return static_cast<uint32_t>(imports.size() - 1);
    }

    uint32_t AddFunc(size_t params,
                     size_t results,
                     uint32_t i32_locals,
                     std::vector<uint8_t> body,
                     std::string export_name = {}) {
        const uint32_t tidx = AddI32Type(params, results);
        funcs.push_back({tidx, i32_locals, std::move(body)});
        const uint32_t fidx = static_cast<uint32_t>(imports.size() + funcs.size() - 1);
        if (!export_name.empty()) {
            exports.push_back({std::move(export_name), 0x00, fidx});
        }
        return fidx;
    }

    void AddDataString(int32_t offset, std::string_view text) {
        data_segments.push_back(
            {offset, std::vector<uint8_t>(text.begin(), text.end())});
    }

    std::vector<uint8_t> Build() const {
        std::vector<uint8_t> wasm = {0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00};

        if (!types.empty()) {
            std::vector<uint8_t> sec;
            AppendU32Leb(sec, static_cast<uint32_t>(types.size()));
            for (const auto& t : types) {
                sec.push_back(0x60);
                AppendU32Leb(sec, static_cast<uint32_t>(t.params.size()));
                sec.insert(sec.end(), t.params.begin(), t.params.end());
                AppendU32Leb(sec, static_cast<uint32_t>(t.results.size()));
                sec.insert(sec.end(), t.results.begin(), t.results.end());
            }
            AppendSection(wasm, 1, sec);
        }

        if (!imports.empty()) {
            std::vector<uint8_t> sec;
            AppendU32Leb(sec, static_cast<uint32_t>(imports.size()));
            for (const auto& imp : imports) {
                AppendName(sec, imp.mod);
                AppendName(sec, imp.name);
                sec.push_back(0x00);
                AppendU32Leb(sec, imp.type_idx);
            }
            AppendSection(wasm, 2, sec);
        }

        if (!funcs.empty()) {
            std::vector<uint8_t> sec;
            AppendU32Leb(sec, static_cast<uint32_t>(funcs.size()));
            for (const auto& fn : funcs) {
                AppendU32Leb(sec, fn.type_idx);
            }
            AppendSection(wasm, 3, sec);
        }

        if (has_memory) {
            std::vector<uint8_t> sec;
            AppendU32Leb(sec, 1);
            sec.push_back(0x01);
            AppendU32Leb(sec, initial_pages);
            AppendU32Leb(sec, max_pages);
            AppendSection(wasm, 5, sec);
        }

        if (!exports.empty()) {
            std::vector<uint8_t> sec;
            AppendU32Leb(sec, static_cast<uint32_t>(exports.size()));
            for (const auto& ex : exports) {
                AppendName(sec, ex.name);
                sec.push_back(ex.kind);
                AppendU32Leb(sec, ex.index);
            }
            AppendSection(wasm, 7, sec);
        }

        if (start_func_idx.has_value()) {
            std::vector<uint8_t> sec;
            AppendU32Leb(sec, *start_func_idx);
            AppendSection(wasm, 8, sec);
        }

        if (!funcs.empty()) {
            std::vector<uint8_t> sec;
            AppendU32Leb(sec, static_cast<uint32_t>(funcs.size()));
            for (const auto& fn : funcs) {
                std::vector<uint8_t> func_body;
                if (fn.i32_locals == 0) {
                    AppendU32Leb(func_body, 0);
                } else {
                    AppendU32Leb(func_body, 1);
                    AppendU32Leb(func_body, fn.i32_locals);
                    func_body.push_back(kValI32);
                }
                func_body.insert(func_body.end(), fn.body.begin(), fn.body.end());
                func_body.push_back(0x0b);  // end
                AppendU32Leb(sec, static_cast<uint32_t>(func_body.size()));
                sec.insert(sec.end(), func_body.begin(), func_body.end());
            }
            AppendSection(wasm, 10, sec);
        }

        if (!data_segments.empty()) {
            std::vector<uint8_t> sec;
            AppendU32Leb(sec, static_cast<uint32_t>(data_segments.size()));
            for (const auto& seg : data_segments) {
                sec.push_back(0x00);
                OpI32Const(sec, seg.offset);
                sec.push_back(0x0b);
                AppendU32Leb(sec, static_cast<uint32_t>(seg.bytes.size()));
                sec.insert(sec.end(), seg.bytes.begin(), seg.bytes.end());
            }
            AppendSection(wasm, 11, sec);
        }

        return wasm;
    }
};

std::string Sha256HexOf(std::span<const uint8_t> data) {
    rodakos::Sha256 sha;
    std::array<unsigned char, 32> digest = {};
    RODAK_CHECK(sha.Start());
    RODAK_CHECK(sha.Update(data.data(), data.size()));
    RODAK_CHECK(sha.Finish(digest));
    return rodakos::Sha256ToHex(digest);
}

std::array<uint8_t, 256> Rsa2048SignManifest(std::string_view manifest_json,
                                             const char* private_pem) {
    RODAK_CHECK(psa_crypto_init() == PSA_SUCCESS);
    rodakos::Sha256 sha;
    std::array<unsigned char, 32> digest = {};
    constexpr std::string_view kPrefix = "rodak-miniapp-v1\n";
    RODAK_CHECK(sha.Start());
    RODAK_CHECK(sha.Update(kPrefix.data(), kPrefix.size()));
    RODAK_CHECK(sha.Update(manifest_json.data(), manifest_json.size()));
    RODAK_CHECK(sha.Finish(digest));

    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;
    mbedtls_pk_context pk;
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&ctr_drbg);
    mbedtls_pk_init(&pk);

    constexpr const char* kPers = "rodak_miniapp_test";
    RODAK_CHECK_EQ(
        mbedtls_ctr_drbg_seed(&ctr_drbg,
                              mbedtls_entropy_func,
                              &entropy,
                              reinterpret_cast<const unsigned char*>(kPers),
                              std::strlen(kPers)),
        0);

#if MBEDTLS_VERSION_MAJOR >= 3
    RODAK_CHECK_EQ(
        mbedtls_pk_parse_key(&pk,
                             reinterpret_cast<const unsigned char*>(private_pem),
                             std::strlen(private_pem) + 1,
                             nullptr,
                             0,
                             mbedtls_ctr_drbg_random,
                             &ctr_drbg),
        0);
#else
    RODAK_CHECK_EQ(
        mbedtls_pk_parse_key(&pk,
                             reinterpret_cast<const unsigned char*>(private_pem),
                             std::strlen(private_pem) + 1,
                             nullptr,
                             0),
        0);
#endif

    std::array<uint8_t, 256> sig = {};
    size_t sig_len = 0;
#if MBEDTLS_VERSION_MAJOR >= 3
    RODAK_CHECK_EQ(mbedtls_pk_sign(&pk,
                                   MBEDTLS_MD_SHA256,
                                   digest.data(),
                                   digest.size(),
                                   sig.data(),
                                   sig.size(),
                                   &sig_len,
                                   mbedtls_ctr_drbg_random,
                                   &ctr_drbg),
                   0);
#else
    RODAK_CHECK_EQ(mbedtls_pk_sign(&pk,
                                   MBEDTLS_MD_SHA256,
                                   digest.data(),
                                   digest.size(),
                                   sig.data(),
                                   &sig_len,
                                   mbedtls_ctr_drbg_random,
                                   &ctr_drbg),
                   0);
#endif
    RODAK_CHECK_EQ(sig_len, size_t(256));

    mbedtls_pk_free(&pk);
    mbedtls_ctr_drbg_free(&ctr_drbg);
    mbedtls_entropy_free(&entropy);
    return sig;
}

struct BundleSpec {
    std::string app_id = "weather_card";
    std::string title = "Weather Card";
    uint32_t version = 1;
    std::string key_id = kTrustedKeyId;
    size_t psram_quota_bytes = 524288;
    uint32_t max_memory_pages = 2;
    uint32_t instruction_budget = 200000;
    std::vector<std::string> permissions = {"ui", "sensor_readonly", "storage_sandbox"};
    std::string raw_manifest_override;
    const char* signing_private_pem = kTrustedPrivatePem;
};

void AppendLe16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xffu));
    out.push_back(static_cast<uint8_t>((v >> 8u) & 0xffu));
}

void AppendLe32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xffu));
    out.push_back(static_cast<uint8_t>((v >> 8u) & 0xffu));
    out.push_back(static_cast<uint8_t>((v >> 16u) & 0xffu));
    out.push_back(static_cast<uint8_t>((v >> 24u) & 0xffu));
}

std::vector<uint8_t> BuildSignedRminiBundle(const std::vector<uint8_t>& wasm_bytes,
                                            const BundleSpec& spec = {}) {
    std::string manifest_json = spec.raw_manifest_override;
    if (manifest_json.empty()) {
        std::ostringstream perms;
        perms << "[";
        for (size_t i = 0; i < spec.permissions.size(); ++i) {
            if (i > 0) perms << ",";
            perms << "\"" << spec.permissions[i] << "\"";
        }
        perms << "]";

        std::ostringstream oss;
        oss << "{"
            << "\"schema\":\"rodak-miniapp-v1\","
            << "\"appId\":\"" << spec.app_id << "\","
            << "\"title\":\"" << spec.title << "\","
            << "\"version\":" << spec.version << ","
            << "\"keyId\":\"" << spec.key_id << "\","
            << "\"psramQuotaBytes\":" << spec.psram_quota_bytes << ","
            << "\"maxMemoryPages\":" << spec.max_memory_pages << ","
            << "\"instructionBudget\":" << spec.instruction_budget << ","
            << "\"permissions\":" << perms.str() << ","
            << "\"wasmSize\":" << wasm_bytes.size() << ","
            << "\"wasmSha256\":\"" << Sha256HexOf(wasm_bytes) << "\""
            << "}";
        manifest_json = oss.str();
    }

    const auto sig = Rsa2048SignManifest(manifest_json, spec.signing_private_pem);
    std::vector<uint8_t> bundle;
    bundle.insert(bundle.end(), {'R', 'M', 'I', 'N', 'I', '1'});
    AppendLe16(bundle, 1);
    AppendLe32(bundle, static_cast<uint32_t>(manifest_json.size()));
    AppendLe16(bundle, 256);
    AppendLe16(bundle, 0);
    bundle.insert(bundle.end(), manifest_json.begin(), manifest_json.end());
    bundle.insert(bundle.end(), sig.begin(), sig.end());
    bundle.insert(bundle.end(), wasm_bytes.begin(), wasm_bytes.end());
    return bundle;
}

class ScopedTempDir {
public:
    ScopedTempDir() {
        static std::atomic<uint32_t> counter{0};
        const auto base = std::filesystem::temp_directory_path();
        path_ = base / ("rodak_miniapp_test_" + std::to_string(::getpid()) + "_" +
                        std::to_string(++counter));
        std::filesystem::remove_all(path_);
        std::filesystem::create_directories(path_);
    }
    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

class ScopedHostContainer {
public:
    ScopedHostContainer() {
        lv_obj_clean(lv_screen_active());
        obj_ = lv_obj_create(lv_screen_active());
        lv_obj_set_pos(obj_, 0, 40);
        lv_obj_set_size(obj_, 320, 200);
        lv_obj_update_layout(lv_screen_active());
    }
    ~ScopedHostContainer() {
        if (obj_ != nullptr && lv_obj_is_valid(obj_)) {
            lv_obj_delete(obj_);
        }
    }
    lv_obj_t* get() const { return obj_; }

private:
    lv_obj_t* obj_ = nullptr;
};

rodakos::MiniAppSandboxConfig DefaultSandboxConfig(const std::filesystem::path& storage_root) {
    rodakos::MiniAppSandboxConfig cfg;
    cfg.trusted_public_key_pem = kTrustedPublicPem;
    cfg.expected_key_id = kTrustedKeyId;
    cfg.storage_root = storage_root.string();
    cfg.heap_snapshot_provider = []() {
        return rodakos::MiniAppHeapSnapshot{
            .internal_largest_free_bytes = 32768,
            .psram_free_bytes = 6u * 1024u * 1024u,
        };
    };
    cfg.sensor_snapshot_provider = []() {
        return rodakos::MiniAppSensorSnapshot{
            .temp_centi_c = 2645,
            .humidity_centi_pct = 5820,
            .uptime_ms = 123456,
        };
    };
    return cfg;
}

// Build a valid full-featured MiniApp exercising UI, sensor_readonly, storage_sandbox,
// on_event, and on_tick.
std::vector<uint8_t> BuildValidInteractiveWasm() {
    WasmModuleBuilder b;
    const uint32_t fn_create_label = b.AddImport("rodak_miniapp", "ui_create_label", 2, 1);
    const uint32_t fn_create_button = b.AddImport("rodak_miniapp", "ui_create_button", 2, 1);
    const uint32_t fn_set_text = b.AddImport("rodak_miniapp", "ui_set_text", 3, 1);
    const uint32_t fn_set_pos = b.AddImport("rodak_miniapp", "ui_set_pos", 3, 1);
    const uint32_t fn_set_size = b.AddImport("rodak_miniapp", "ui_set_size", 3, 1);
    const uint32_t fn_get_temp = b.AddImport("rodak_miniapp", "sensor_get_temp_centi_c", 0, 1);
    const uint32_t fn_get_hum = b.AddImport("rodak_miniapp", "sensor_get_humidity_centi_pct", 0, 1);
    const uint32_t fn_store_write = b.AddImport("rodak_miniapp", "storage_write", 4, 1);
    const uint32_t fn_store_read = b.AddImport("rodak_miniapp", "storage_read", 4, 1);

    b.AddDataString(16, "26.4C / 58.2%");      // len 13
    b.AddDataString(48, "Refresh");            // len 7
    b.AddDataString(64, "Updated!");           // len 8
    b.AddDataString(96, "prefs/state.bin");    // len 15
    b.AddDataString(128, "RODAK_KV_OK");       // len 11
    b.AddDataString(160, "TickActive");        // len 10

    // on_start() -> i32
    std::vector<uint8_t> start_body;
    // Verify sensor snapshot values (2645 + 5820 == 8465), store at mem[256]
    OpI32Const(start_body, 256);
    OpCall(start_body, fn_get_temp);
    OpCall(start_body, fn_get_hum);
    start_body.push_back(0x6a);  // i32.add
    start_body.push_back(0x36);
    start_body.push_back(0x00);
    start_body.push_back(0x00);  // i32.store

    // Create label (id=1) & position it
    OpI32Const(start_body, 16);
    OpI32Const(start_body, 13);
    OpCall(start_body, fn_create_label);
    OpLocalSet(start_body, 0);

    OpLocalGet(start_body, 0);
    OpI32Const(start_body, 12);
    OpI32Const(start_body, 10);
    OpCall(start_body, fn_set_pos);
    start_body.push_back(0x1a);  // drop

    // Create button (id=2) & size/position it
    OpI32Const(start_body, 48);
    OpI32Const(start_body, 7);
    OpCall(start_body, fn_create_button);
    OpLocalSet(start_body, 1);

    OpLocalGet(start_body, 1);
    OpI32Const(start_body, 12);
    OpI32Const(start_body, 44);
    OpCall(start_body, fn_set_pos);
    start_body.push_back(0x1a);

    OpLocalGet(start_body, 1);
    OpI32Const(start_body, 96);
    OpI32Const(start_body, 32);
    OpCall(start_body, fn_set_size);
    start_body.push_back(0x1a);

    // Write "RODAK_KV_OK" (len 11) to "prefs/state.bin" (len 15), then read back into mem[300]
    OpI32Const(start_body, 96);
    OpI32Const(start_body, 15);
    OpI32Const(start_body, 128);
    OpI32Const(start_body, 11);
    OpCall(start_body, fn_store_write);
    start_body.push_back(0x1a);

    OpI32Const(start_body, 96);
    OpI32Const(start_body, 15);
    OpI32Const(start_body, 300);
    OpI32Const(start_body, 11);
    OpCall(start_body, fn_store_read);  // returns 11 on stack
    b.AddFunc(0, 1, 2, std::move(start_body), "on_start");

    // on_event(widget_id, event_code) -> i32: update label 1 to "Updated!"
    std::vector<uint8_t> event_body;
    OpI32Const(event_body, 1);
    OpI32Const(event_body, 64);
    OpI32Const(event_body, 8);
    OpCall(event_body, fn_set_text);
    b.AddFunc(2, 1, 0, std::move(event_body), "on_event");

    // on_tick(now_ms) -> i32: update label 1 to "TickActive"
    std::vector<uint8_t> tick_body;
    OpI32Const(tick_body, 1);
    OpI32Const(tick_body, 160);
    OpI32Const(tick_body, 10);
    OpCall(tick_body, fn_set_text);
    b.AddFunc(1, 1, 0, std::move(tick_body), "on_tick");

    return b.Build();
}

class HomeFixtureApp final : public PhoneApp {
public:
    bool OnCreate(PhoneAppContext& context) override {
        PhoneUiLock lock(context.ui());
        root_ = lv_obj_create(context.ui().screen());
        lv_obj_set_size(root_, 320, 240);
        lv_obj_t* lbl = lv_label_create(root_);
        lv_label_set_text(lbl, "HomeDesktop");
        return true;
    }
    void OnResume() override {}
    void OnPause() override {}
    void OnDestroy() override {
        if (root_ != nullptr && lv_obj_is_valid(root_)) {
            lv_obj_delete(root_);
            root_ = nullptr;
        }
    }

private:
    lv_obj_t* root_ = nullptr;
};

}  // namespace

RODAK_TEST("api.json contract and C NativeSymbol table stay 1:1 synchronized") {
    std::ifstream ifs(RODAKOS_MINIAPP_API_JSON_PATH);
    RODAK_CHECK(ifs.is_open());
    std::stringstream buffer;
    buffer << ifs.rdbuf();
    const std::string disk_json = buffer.str();

    std::string error;
    RODAK_CHECK(rodakos::VerifyMiniAppApiJsonContract(disk_json, error));
    RODAK_CHECK(error.empty());
    RODAK_CHECK(rodakos::MiniAppCapabilityBroker::SelfCheckContract(error));

    std::string drifted = disk_json;
    const auto pos = drifted.find("(*~)i");
    RODAK_CHECK(pos != std::string::npos);
    drifted.replace(pos, 5, "(ii)i");
    RODAK_CHECK_FALSE(rodakos::VerifyMiniAppApiJsonContract(drifted, error));
    RODAK_CHECK_EQ(error, std::string("api_json_function_drift"));
}

RODAK_TEST("valid signed .rmini executes UI sensor snapshot storage round-trip and clean teardown") {
    ScopedTempDir temp_dir;
    ScopedHostContainer host;
    const auto wasm = BuildValidInteractiveWasm();
    const auto bundle = BuildSignedRminiBundle(wasm);

    rodakos::MiniAppSandbox sandbox;
    std::string error;
    RODAK_CHECK(sandbox.LaunchFromSignedBundle(
        bundle, DefaultSandboxConfig(temp_dir.path()), host.get(), error));
    RODAK_CHECK(error.empty());
    RODAK_CHECK_EQ(sandbox.state(), rodakos::MiniAppSandboxState::kRunning);
    RODAK_CHECK_NE(sandbox.sandbox_root(), static_cast<lv_obj_t*>(nullptr));
    RODAK_CHECK_EQ(sandbox.error_card(), static_cast<lv_obj_t*>(nullptr));
    RODAK_CHECK_EQ(sandbox.ledger().live_widget_count(), size_t(2));
    RODAK_CHECK(sandbox.ledger().used_bytes() > 65536);

    lv_obj_t* lbl = sandbox.FindGuestWidgetForTesting(1);
    lv_obj_t* btn = sandbox.FindGuestWidgetForTesting(2);
    RODAK_CHECK_NE(lbl, static_cast<lv_obj_t*>(nullptr));
    RODAK_CHECK_NE(btn, static_cast<lv_obj_t*>(nullptr));
    RODAK_CHECK_EQ(lv_obj_get_parent(lbl), sandbox.sandbox_root());
    RODAK_CHECK_EQ(lv_obj_get_parent(btn), sandbox.sandbox_root());
    RODAK_CHECK_EQ(std::string(lv_label_get_text(lbl)), std::string("26.4C / 58.2%"));

    // Verify isolated path-leased file on disk
    const auto stored_file =
        temp_dir.path() / "miniapps" / "data" / "weather_card" / "prefs" / "state.bin";
    RODAK_CHECK(std::filesystem::is_regular_file(stored_file));
    std::ifstream kv_in(stored_file, std::ios::binary);
    std::string kv_content((std::istreambuf_iterator<char>(kv_in)),
                           std::istreambuf_iterator<char>());
    RODAK_CHECK_EQ(kv_content, std::string("RODAK_KV_OK"));

    // Simulate LVGL button click -> routes through CapabilityBroker into on_event(2, 1)
    lv_obj_send_event(btn, LV_EVENT_CLICKED, nullptr);
    RODAK_CHECK_EQ(sandbox.state(), rodakos::MiniAppSandboxState::kRunning);
    RODAK_CHECK_EQ(std::string(lv_label_get_text(lbl)), std::string("Updated!"));

    // Dispatch metered tick -> updates label to "TickActive"
    RODAK_CHECK(sandbox.DispatchTick(500));
    RODAK_CHECK_EQ(std::string(lv_label_get_text(lbl)), std::string("TickActive"));

    sandbox.Shutdown();
    RODAK_CHECK_EQ(sandbox.state(), rodakos::MiniAppSandboxState::kStopped);
    RODAK_CHECK_EQ(sandbox.ledger().used_bytes(), size_t(0));
    RODAK_CHECK_EQ(sandbox.ledger().active_block_count(), size_t(0));
    RODAK_CHECK_EQ(sandbox.ledger().live_widget_count(), size_t(0));
}

RODAK_TEST("while(1) infinite loop traps deterministically on instruction metering budget") {
    ScopedTempDir temp_dir;
    ScopedHostContainer host;

    WasmModuleBuilder b;
    const uint32_t fn_create_label = b.AddImport("rodak_miniapp", "ui_create_label", 2, 1);
    b.AddDataString(16, "BeforeHang");

    // Create 1 widget, then enter infinite backward branch: loop { br 0 }
    std::vector<uint8_t> loop_body;
    OpI32Const(loop_body, 16);
    OpI32Const(loop_body, 10);
    OpCall(loop_body, fn_create_label);
    loop_body.push_back(0x1a);  // drop
    loop_body.push_back(0x03);  // loop
    loop_body.push_back(0x40);  // void
    loop_body.push_back(0x0c);  // br 0
    loop_body.push_back(0x00);
    loop_body.push_back(0x0b);  // end loop
    OpI32Const(loop_body, 0);
    b.AddFunc(0, 1, 0, std::move(loop_body), "on_start");

    BundleSpec spec;
    spec.app_id = "inf_loop_app";
    spec.instruction_budget = 25000;
    const auto bundle = BuildSignedRminiBundle(b.Build(), spec);

    rodakos::MiniAppSandbox sandbox;
    std::string error;
    const auto t0 = std::chrono::steady_clock::now();
    RODAK_CHECK(sandbox.LaunchFromSignedBundle(
        bundle, DefaultSandboxConfig(temp_dir.path()), host.get(), error));
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0)
            .count();

    RODAK_CHECK(elapsed_ms < 2000);
    RODAK_CHECK_EQ(sandbox.state(), rodakos::MiniAppSandboxState::kTrapped);
    RODAK_CHECK(sandbox.last_trap_reason().find("instruction limit exceeded") !=
                std::string::npos);
    RODAK_CHECK_EQ(sandbox.sandbox_root(), static_cast<lv_obj_t*>(nullptr));
    RODAK_CHECK_NE(sandbox.error_card(), static_cast<lv_obj_t*>(nullptr));
    // All guest widgets & WAMR linear memory must already be reclaimed on trap!
    RODAK_CHECK_EQ(sandbox.ledger().used_bytes(), size_t(0));
    RODAK_CHECK_EQ(sandbox.ledger().live_widget_count(), size_t(0));
}

RODAK_TEST("out-of-bounds WASM linear memory load and store trap cleanly without crash") {
    ScopedTempDir temp_dir;
    ScopedHostContainer host;

    for (bool test_store : {false, true}) {
        WasmModuleBuilder b;
        b.initial_pages = 1;
        b.max_pages = 1;
        std::vector<uint8_t> oob_body;
        OpI32Const(oob_body, 65536);  // 1 byte past end of 1-page (64 KiB) linear memory
        if (test_store) {
            OpI32Const(oob_body, 0x12345678);
            oob_body.push_back(0x36);  // i32.store
            oob_body.push_back(0x00);
            oob_body.push_back(0x00);
            OpI32Const(oob_body, 0);
        } else {
            oob_body.push_back(0x28);  // i32.load
            oob_body.push_back(0x00);
            oob_body.push_back(0x00);
        }
        b.AddFunc(0, 1, 0, std::move(oob_body), "on_start");

        BundleSpec spec;
        spec.app_id = "oob_mem_app";
        spec.max_memory_pages = 1;
        const auto bundle = BuildSignedRminiBundle(b.Build(), spec);

        rodakos::MiniAppSandbox sandbox;
        std::string error;
        RODAK_CHECK(sandbox.LaunchFromSignedBundle(
            bundle, DefaultSandboxConfig(temp_dir.path()), host.get(), error));
        RODAK_CHECK_EQ(sandbox.state(), rodakos::MiniAppSandboxState::kTrapped);
        RODAK_CHECK(sandbox.last_trap_reason().find("out of bounds memory access") !=
                    std::string::npos);
        RODAK_CHECK_NE(sandbox.error_card(), static_cast<lv_obj_t*>(nullptr));
        RODAK_CHECK_EQ(sandbox.ledger().used_bytes(), size_t(0));
    }
}

RODAK_TEST("PSRAM quota ledger enforces DMA floor system reserve widget cap and string quota") {
    ScopedTempDir temp_dir;
    ScopedHostContainer host;

    // 1. Pre-launch internal DMA floor (< 8,192 B) and system PSRAM reserve (< quota + 1 MiB)
    {
        const auto valid_bundle = BuildSignedRminiBundle(BuildValidInteractiveWasm());
        rodakos::MiniAppSandbox sandbox;
        std::string error;

        auto low_dma_cfg = DefaultSandboxConfig(temp_dir.path());
        low_dma_cfg.heap_snapshot_provider = []() {
            return rodakos::MiniAppHeapSnapshot{
                .internal_largest_free_bytes = 8191,
                .psram_free_bytes = 8u * 1024u * 1024u,
            };
        };
        RODAK_CHECK_FALSE(
            sandbox.LaunchFromSignedBundle(valid_bundle, low_dma_cfg, host.get(), error));
        RODAK_CHECK_EQ(error, std::string("heap_internal_dma_low"));

        auto low_psram_cfg = DefaultSandboxConfig(temp_dir.path());
        low_psram_cfg.heap_snapshot_provider = []() {
            return rodakos::MiniAppHeapSnapshot{
                .internal_largest_free_bytes = 16384,
                .psram_free_bytes = 524288u + 1048575u,
            };
        };
        RODAK_CHECK_FALSE(
            sandbox.LaunchFromSignedBundle(valid_bundle, low_psram_cfg, host.get(), error));
        RODAK_CHECK_EQ(error, std::string("heap_psram_reserve_low"));
    }

    // 2. Runaway LVGL widget creation loop (> 128 widgets)
    {
        WasmModuleBuilder b;
        const uint32_t fn_create_label = b.AddImport("rodak_miniapp", "ui_create_label", 2, 1);
        b.AddDataString(16, "SpamWidget");
        std::vector<uint8_t> body;
        body.push_back(0x03);  // loop
        body.push_back(0x40);
        OpI32Const(body, 16);
        OpI32Const(body, 10);
        OpCall(body, fn_create_label);
        body.push_back(0x1a);
        body.push_back(0x0c);  // br 0
        body.push_back(0x00);
        body.push_back(0x0b);
        OpI32Const(body, 0);
        b.AddFunc(0, 1, 0, std::move(body), "on_start");

        BundleSpec spec;
        spec.app_id = "widget_spam";
        const auto bundle = BuildSignedRminiBundle(b.Build(), spec);

        rodakos::MiniAppSandbox sandbox;
        std::string error;
        RODAK_CHECK(sandbox.LaunchFromSignedBundle(
            bundle, DefaultSandboxConfig(temp_dir.path()), host.get(), error));
        RODAK_CHECK_EQ(sandbox.state(), rodakos::MiniAppSandboxState::kTrapped);
        RODAK_CHECK(sandbox.last_trap_reason().find("psram quota exhausted") !=
                    std::string::npos);
        RODAK_CHECK_NE(sandbox.error_card(), static_cast<lv_obj_t*>(nullptr));
        RODAK_CHECK_EQ(sandbox.ledger().used_bytes(), size_t(0));
        RODAK_CHECK_EQ(sandbox.ledger().live_widget_count(), size_t(0));
    }

    // 3. Tight PSRAM quota (96 KiB with 1x 64 KiB page) exhausted by widget + 512 B strings
    {
        WasmModuleBuilder b;
        b.initial_pages = 1;
        b.max_pages = 1;
        const uint32_t fn_create_label = b.AddImport("rodak_miniapp", "ui_create_label", 2, 1);
        b.AddDataString(16, std::string(512, 'Q'));
        std::vector<uint8_t> body;
        body.push_back(0x03);  // loop
        body.push_back(0x40);
        OpI32Const(body, 16);
        OpI32Const(body, 512);
        OpCall(body, fn_create_label);
        body.push_back(0x1a);
        body.push_back(0x0c);  // br 0
        body.push_back(0x00);
        body.push_back(0x0b);
        OpI32Const(body, 0);
        b.AddFunc(0, 1, 0, std::move(body), "on_start");

        BundleSpec spec;
        spec.app_id = "tight_quota_app";
        spec.psram_quota_bytes = 98304;  // 96 KiB total quota (linear memory takes 64 KiB)
        spec.max_memory_pages = 1;
        const auto bundle = BuildSignedRminiBundle(b.Build(), spec);

        rodakos::MiniAppSandbox sandbox;
        std::string error;
        RODAK_CHECK(sandbox.LaunchFromSignedBundle(
            bundle, DefaultSandboxConfig(temp_dir.path()), host.get(), error));
        RODAK_CHECK_EQ(sandbox.state(), rodakos::MiniAppSandboxState::kTrapped);
        RODAK_CHECK(sandbox.last_trap_reason().find("psram quota exhausted") !=
                    std::string::npos);
        RODAK_CHECK(sandbox.ledger().peak_bytes() <= spec.psram_quota_bytes);
        RODAK_CHECK_EQ(sandbox.ledger().used_bytes(), size_t(0));
    }
}

RODAK_TEST("storage_sandbox blocks ../rodakos NUL bytes absolute paths and lease conflicts") {
    ScopedTempDir temp_dir;
    ScopedHostContainer host;

    // Create protected /rodakos sentinel outside /miniapps/data/<app_id>/
    const auto rodakos_dir = temp_dir.path() / "rodakos";
    std::filesystem::create_directories(rodakos_dir);
    const auto sentinel = rodakos_dir / "ota_state.bin";
    {
        std::ofstream out(sentinel, std::ios::binary);
        out << "IMMUTABLE_SYSTEM_DATA";
    }

    // Direct path-resolver & lease-conflict checks
    {
        std::string virt;
        std::string host_path;
        std::string err;
        const std::string embedded_nul("ok\0../rodakos/ota_state.bin", 27);
        for (std::string_view bad : {std::string_view("../rodakos/ota_state.bin"),
                                     std::string_view("../../../rodakos/ota_state.bin"),
                                     std::string_view("..\\..\\..\\rodakos\\ota_state.bin"),
                                     std::string_view("/rodakos/ota_state.bin"),
                                     std::string_view("sub/../../rodakos/pwn"),
                                     std::string_view("~/rodakos/pwn"),
                                     std::string_view("C:/rodakos/pwn"),
                                     std::string_view(embedded_nul),
                                     std::string_view("")}) {
            RODAK_CHECK_FALSE(rodakos::ResolveMiniAppStoragePath(
                temp_dir.path().string(), "notes_app", bad, virt, host_path, err));
        }

        rodakos::MiniAppStorageLeaseSet leases;
        RODAK_CHECK(leases.TryAcquire("/miniapps/data/notes_app/config.json"));
        RODAK_CHECK_FALSE(leases.TryAcquire("/miniapps/data/notes_app/config.json"));
        RODAK_CHECK(leases.Conflicts("/miniapps/data/notes_app"));
        leases.Release("/miniapps/data/notes_app/config.json");
        RODAK_CHECK_FALSE(leases.Conflicts("/miniapps/data/notes_app/config.json"));
    }

    // Bytecode guest attempting ../rodakos write/read/delete from inside WAMR
    WasmModuleBuilder b;
    const uint32_t fn_write = b.AddImport("rodak_miniapp", "storage_write", 4, 1);
    const uint32_t fn_read = b.AddImport("rodak_miniapp", "storage_read", 4, 1);
    const uint32_t fn_del = b.AddImport("rodak_miniapp", "storage_delete", 2, 1);
    b.AddDataString(16, "../../../rodakos/ota_state.bin");   // len 30
    b.AddDataString(64, "/rodakos/ota_state.bin");           // len 22
    b.AddDataString(112, std::string("a\0../rodakos", 12)); // len 12
    b.AddDataString(144, "PWNED");                           // len 5
    b.AddDataString(160, "safe/note.txt");                   // len 13

    std::vector<uint8_t> body;
    // All three escapes must return -3; sum them in local 0 (expected -9)
    OpI32Const(body, 16);
    OpI32Const(body, 30);
    OpI32Const(body, 144);
    OpI32Const(body, 5);
    OpCall(body, fn_write);

    OpI32Const(body, 64);
    OpI32Const(body, 22);
    OpI32Const(body, 256);
    OpI32Const(body, 16);
    OpCall(body, fn_read);
    body.push_back(0x6a);  // add

    OpI32Const(body, 112);
    OpI32Const(body, 12);
    OpCall(body, fn_del);
    body.push_back(0x6a);  // add -> -9
    OpLocalSet(body, 0);

    // Valid relative write must succeed (returns 5); fail on_start if escapes did not return -9
    OpLocalGet(body, 0);
    OpI32Const(body, -9);
    body.push_back(0x47);  // i32.ne
    body.push_back(0x04);  // if
    body.push_back(0x40);
    body.push_back(0x00);  // unreachable!
    body.push_back(0x0b);

    OpI32Const(body, 160);
    OpI32Const(body, 13);
    OpI32Const(body, 144);
    OpI32Const(body, 5);
    OpCall(body, fn_write);
    b.AddFunc(0, 1, 1, std::move(body), "on_start");

    BundleSpec spec;
    spec.app_id = "notes_app";
    spec.permissions = {"storage_sandbox"};
    const auto bundle = BuildSignedRminiBundle(b.Build(), spec);

    rodakos::MiniAppSandbox sandbox;
    std::string error;
    RODAK_CHECK(sandbox.LaunchFromSignedBundle(
        bundle, DefaultSandboxConfig(temp_dir.path()), host.get(), error));
    RODAK_CHECK_EQ(sandbox.state(), rodakos::MiniAppSandboxState::kRunning);

    // Verify /rodakos/ota_state.bin was NOT touched
    std::ifstream check_in(sentinel, std::ios::binary);
    std::string sentinel_text((std::istreambuf_iterator<char>(check_in)),
                              std::istreambuf_iterator<char>());
    RODAK_CHECK_EQ(sentinel_text, std::string("IMMUTABLE_SYSTEM_DATA"));
    RODAK_CHECK(std::filesystem::is_regular_file(
        temp_dir.path() / "miniapps" / "data" / "notes_app" / "safe" / "note.txt"));
    sandbox.Shutdown();
}

RODAK_TEST("tampered .rmini signature manifest or .wasm payload fails closed before load") {
    ScopedTempDir temp_dir;
    ScopedHostContainer host;
    const auto wasm = BuildValidInteractiveWasm();
    const auto valid_bundle = BuildSignedRminiBundle(wasm);
    const auto cfg = DefaultSandboxConfig(temp_dir.path());

    // 1. Flipped bit in RSA-2048 signature
    {
        auto tampered = valid_bundle;
        const uint32_t mlen = static_cast<uint32_t>(tampered[8]) |
                              (static_cast<uint32_t>(tampered[9]) << 8);
        tampered[16 + mlen + 17] ^= 0x01u;
        rodakos::MiniAppSandbox sandbox;
        std::string error;
        RODAK_CHECK_FALSE(sandbox.LaunchFromSignedBundle(tampered, cfg, host.get(), error));
        RODAK_CHECK_EQ(error, std::string("signature_invalid"));
    }

    // 2. Signed with untrusted RSA-2048 keypair
    {
        BundleSpec wrong_key_spec;
        wrong_key_spec.signing_private_pem = kWrongPrivatePem;
        const auto wrong_sig_bundle = BuildSignedRminiBundle(wasm, wrong_key_spec);
        rodakos::MiniAppSandbox sandbox;
        std::string error;
        RODAK_CHECK_FALSE(
            sandbox.LaunchFromSignedBundle(wrong_sig_bundle, cfg, host.get(), error));
        RODAK_CHECK_EQ(error, std::string("signature_invalid"));
    }

    // 3. Flipped byte in .wasm payload after valid signature
    {
        auto tampered_wasm = valid_bundle;
        tampered_wasm.back() ^= 0xffu;
        rodakos::MiniAppSandbox sandbox;
        std::string error;
        RODAK_CHECK_FALSE(sandbox.LaunchFromSignedBundle(tampered_wasm, cfg, host.get(), error));
        RODAK_CHECK_EQ(error, std::string("wasm_sha256_mismatch"));
    }

    // 4. Tampered manifest byte after signing
    {
        auto tampered_manifest = valid_bundle;
        tampered_manifest[25] ^= 0x01u;
        rodakos::MiniAppSandbox sandbox;
        std::string error;
        RODAK_CHECK_FALSE(
            sandbox.LaunchFromSignedBundle(tampered_manifest, cfg, host.get(), error));
        RODAK_CHECK_EQ(error, std::string("signature_invalid"));
    }

    // 5. Duplicate JSON key in signed manifest
    {
        BundleSpec dup_spec;
        std::ostringstream oss;
        oss << "{\"schema\":\"rodak-miniapp-v1\",\"appId\":\"dup_app\",\"title\":\"Dup\","
            << "\"version\":1,\"keyId\":\"" << kTrustedKeyId << "\",\"maxMemoryPages\":1,"
            << "\"permissions\":[\"ui\"],\"permissions\":[\"ui\",\"storage_sandbox\"],"
            << "\"wasmSize\":" << wasm.size() << ",\"wasmSha256\":\"" << Sha256HexOf(wasm)
            << "\"}";
        dup_spec.raw_manifest_override = oss.str();
        const auto dup_bundle = BuildSignedRminiBundle(wasm, dup_spec);
        rodakos::MiniAppSandbox sandbox;
        std::string error;
        RODAK_CHECK_FALSE(sandbox.LaunchFromSignedBundle(dup_bundle, cfg, host.get(), error));
        RODAK_CHECK_EQ(error, std::string("manifest_json_invalid"));
    }
}

RODAK_TEST("pre-metering validator rejects start section ctor exports AOT magic and ungranted imports") {
    ScopedTempDir temp_dir;
    ScopedHostContainer host;
    const auto cfg = DefaultSandboxConfig(temp_dir.path());

    // 1. Section 8 (start section)
    {
        WasmModuleBuilder b;
        std::vector<uint8_t> init_body;
        const uint32_t init_fn = b.AddFunc(0, 0, 0, std::move(init_body));
        b.start_func_idx = init_fn;

        std::vector<uint8_t> start_body;
        OpI32Const(start_body, 0);
        b.AddFunc(0, 1, 0, std::move(start_body), "on_start");

        const auto bundle = BuildSignedRminiBundle(b.Build());
        rodakos::MiniAppSandbox sandbox;
        std::string error;
        RODAK_CHECK_FALSE(sandbox.LaunchFromSignedBundle(bundle, cfg, host.get(), error));
        RODAK_CHECK_EQ(error, std::string("unmetered_start_section_forbidden"));
    }

    // 2. Forbidden pre-metering post-instantiate exports
    for (const char* forbidden_export :
         {"__wasm_call_ctors", "__post_instantiate", "_initialize"}) {
        WasmModuleBuilder b;
        b.AddFunc(0, 0, 0, {}, forbidden_export);
        std::vector<uint8_t> start_body;
        OpI32Const(start_body, 0);
        b.AddFunc(0, 1, 0, std::move(start_body), "on_start");

        const auto bundle = BuildSignedRminiBundle(b.Build());
        rodakos::MiniAppSandbox sandbox;
        std::string error;
        RODAK_CHECK_FALSE(sandbox.LaunchFromSignedBundle(bundle, cfg, host.get(), error));
        RODAK_CHECK_EQ(error, std::string("unmetered_ctor_export_forbidden"));
    }

    // 3. AOT binary magic (\0aot) rejected even if signed
    {
        const std::vector<uint8_t> fake_aot = {0x00, 'a', 'o', 't', 0x02, 0x00, 0x00, 0x00,
                                               0x00, 0x00, 0x00, 0x00};
        const auto bundle = BuildSignedRminiBundle(fake_aot);
        rodakos::MiniAppSandbox sandbox;
        std::string error;
        RODAK_CHECK_FALSE(sandbox.LaunchFromSignedBundle(bundle, cfg, host.get(), error));
        RODAK_CHECK_EQ(error, std::string("aot_module_forbidden"));
    }

    // 4. Importing storage_write without storage_sandbox permission in manifest
    {
        WasmModuleBuilder b;
        b.AddImport("rodak_miniapp", "storage_write", 4, 1);
        std::vector<uint8_t> start_body;
        OpI32Const(start_body, 0);
        b.AddFunc(0, 1, 0, std::move(start_body), "on_start");

        BundleSpec spec;
        spec.permissions = {"ui"};
        const auto bundle = BuildSignedRminiBundle(b.Build(), spec);
        rodakos::MiniAppSandbox sandbox;
        std::string error;
        RODAK_CHECK_FALSE(sandbox.LaunchFromSignedBundle(bundle, cfg, host.get(), error));
        RODAK_CHECK_EQ(error, std::string("capability_not_granted"));
    }

    // 5. Unbounded linear memory section (flags == 0x00 without explicit max pages)
    {
        std::vector<uint8_t> unbounded_wasm = {
            0x00, 'a',  's',  'm',  0x01, 0x00, 0x00, 0x00,
            0x01, 0x05, 0x01, 0x60, 0x00, 0x01, 0x7f,        // type () -> i32
            0x03, 0x02, 0x01, 0x00,                          // func 0
            0x05, 0x03, 0x01, 0x00, 0x01,                    // memory (flags=0x00, init=1, no max)
            0x07, 0x0c, 0x01, 0x08, 'o',  'n',  '_',  's',  't', 'a', 'r', 't', 0x00, 0x00,
            0x0a, 0x06, 0x01, 0x04, 0x00, 0x41, 0x00, 0x0b,  // code: i32.const 0; end
        };
        const auto bundle = BuildSignedRminiBundle(unbounded_wasm);
        rodakos::MiniAppSandbox sandbox;
        std::string error;
        RODAK_CHECK_FALSE(sandbox.LaunchFromSignedBundle(bundle, cfg, host.get(), error));
        RODAK_CHECK_EQ(error, std::string("wasm_memory_unbounded_forbidden"));
    }
}

RODAK_TEST("PhoneShell overlays IO10 ReturnHome escape and async RequestEscapeTerminate cannot be hijacked") {
    ScopedTempDir temp_dir;
    lv_obj_clean(lv_screen_active());
    lv_obj_clean(lv_layer_top());

    const auto interactive_bundle = BuildSignedRminiBundle(BuildValidInteractiveWasm());

    // Build a trapped app bundle as well
    WasmModuleBuilder trap_builder;
    trap_builder.AddFunc(0, 1, 0, {0x00 /* unreachable */}, "on_start");
    BundleSpec trap_spec;
    trap_spec.app_id = "trapped_mini";
    trap_spec.title = "Trapped Mini";
    const auto trapped_bundle = BuildSignedRminiBundle(trap_builder.Build(), trap_spec);

    PhoneUi ui(320, 240);
    PhoneServices services{};
    rodakos::MiniAppPhoneApp* live_mini = nullptr;

    PhoneSystem system(ui, services);
    PhoneAppDescriptor home_desc;
    home_desc.id = "home";
    home_desc.title = "Home";
    home_desc.role = PhoneAppRole::kHome;
    home_desc.show_on_home = false;
    home_desc.create = []() { return std::make_unique<HomeFixtureApp>(); };
    system.registry().Register(std::move(home_desc));

    PhoneAppDescriptor mini_desc;
    mini_desc.id = "mini.weather";
    mini_desc.title = "Weather";
    mini_desc.create = [&]() {
        auto app = std::make_unique<rodakos::MiniAppPhoneApp>(
            interactive_bundle, DefaultSandboxConfig(temp_dir.path()), &system.shell());
        live_mini = app.get();
        return app;
    };
    system.registry().Register(std::move(mini_desc));

    PhoneAppDescriptor trap_desc;
    trap_desc.id = "mini.trapped";
    trap_desc.title = "Trapped";
    trap_desc.create = [&]() {
        auto app = std::make_unique<rodakos::MiniAppPhoneApp>(
            trapped_bundle, DefaultSandboxConfig(temp_dir.path()), &system.shell());
        live_mini = app.get();
        return app;
    };
    system.registry().Register(std::move(trap_desc));

    // Also register a MiniApp whose on_event runs a 4,000,000-instruction loop so we can test
    // PhoneNavigation::RequestAsyncEscape() through PhoneAppHost -> MiniAppPhoneApp.
    WasmModuleBuilder async_loop_builder;
    std::vector<uint8_t> async_start_ok;
    OpI32Const(async_start_ok, 0);
    async_loop_builder.AddFunc(0, 1, 0, std::move(async_start_ok), "on_start");
    std::vector<uint8_t> async_event_loop = {0x03, 0x40, 0x0c, 0x00, 0x0b};
    OpI32Const(async_event_loop, 0);
    async_loop_builder.AddFunc(2, 1, 0, std::move(async_event_loop), "on_event");
    BundleSpec async_loop_spec;
    async_loop_spec.app_id = "async_escape_app";
    async_loop_spec.instruction_budget = 4000000;
    const auto async_loop_bundle =
        BuildSignedRminiBundle(async_loop_builder.Build(), async_loop_spec);

    PhoneAppDescriptor async_desc;
    async_desc.id = "mini.async_hang";
    async_desc.title = "Async Hang";
    async_desc.create = [&]() {
        auto app = std::make_unique<rodakos::MiniAppPhoneApp>(
            async_loop_bundle, DefaultSandboxConfig(temp_dir.path()), &system.shell());
        live_mini = app.get();
        return app;
    };
    system.registry().Register(std::move(async_desc));

    RODAK_CHECK(system.Start());
    RODAK_CHECK_EQ(system.GetAppHostState().current_app_id, std::string("home"));

    // Launch running MiniApp, verify Lock pauses execution and Unlock resumes execution cleanly.
    RODAK_CHECK(system.LaunchApp("mini.weather"));
    RODAK_CHECK_EQ(system.GetAppHostState().current_app_id, std::string("mini.weather"));
    RODAK_CHECK_NE(live_mini, static_cast<rodakos::MiniAppPhoneApp*>(nullptr));
    RODAK_CHECK_EQ(live_mini->sandbox().state(), rodakos::MiniAppSandboxState::kRunning);

    lv_obj_t* weather_lbl = live_mini->sandbox().FindGuestWidgetForTesting(1);
    RODAK_CHECK_NE(weather_lbl, static_cast<lv_obj_t*>(nullptr));
    RODAK_CHECK_EQ(std::string(lv_label_get_text(weather_lbl)), std::string("26.4C / 58.2%"));

    RODAK_CHECK(system.Lock());
    RODAK_CHECK(system.shell().locked());
    live_mini->StepTickForTesting(100);
    RODAK_CHECK(live_mini->sandbox().paused());
    RODAK_CHECK_EQ(std::string(lv_label_get_text(weather_lbl)), std::string("26.4C / 58.2%"));

    // Unlock the lock-screen overlay -> next tick must unpause sandbox and run on_tick!
    RODAK_CHECK(lv_obj_get_child_cnt(lv_layer_top()) >= 1u);
    lv_obj_send_event(lv_obj_get_child(lv_layer_top(), 0), LV_EVENT_CLICKED, nullptr);
    RODAK_CHECK_FALSE(system.shell().locked());
    live_mini->StepTickForTesting(200);
    RODAK_CHECK_FALSE(live_mini->sandbox().paused());
    RODAK_CHECK_EQ(std::string(lv_label_get_text(weather_lbl)), std::string("TickActive"));

    RODAK_CHECK(system.ToggleControlCenter());
    RODAK_CHECK(lv_obj_get_child_cnt(lv_layer_top()) >= 1u);
    // ReturnHome (IO10 escape) closes Control Center, destroys MiniApp, and returns to Home!
    RODAK_CHECK(system.ReturnHome());
    RODAK_CHECK_EQ(system.GetAppHostState().current_app_id, std::string("home"));

    // Launch trapped MiniApp (showing Sandbox Error Card), then verify Back() escapes
    RODAK_CHECK(system.LaunchApp("mini.trapped"));
    RODAK_CHECK_EQ(system.GetAppHostState().current_app_id, std::string("mini.trapped"));
    RODAK_CHECK_EQ(live_mini->sandbox().state(), rodakos::MiniAppSandboxState::kTrapped);
    RODAK_CHECK_NE(live_mini->sandbox().error_card(), static_cast<lv_obj_t*>(nullptr));
    RODAK_CHECK(system.Back());
    RODAK_CHECK_EQ(system.GetAppHostState().current_app_id, std::string("home"));

    // Cross-thread asynchronous PhoneNavigation::RequestAsyncEscape() (IO10 pre-lock hook)
    // interrupting an in-flight long loop inside PhoneAppHost!
    RODAK_CHECK(system.LaunchApp("mini.async_hang"));
    RODAK_CHECK_EQ(system.GetAppHostState().current_app_id, std::string("mini.async_hang"));
    RODAK_CHECK_EQ(live_mini->sandbox().state(), rodakos::MiniAppSandboxState::kRunning);
    {
        std::thread io10_worker([&]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            system.navigation().RequestAsyncEscape();
        });
        RODAK_CHECK_FALSE(live_mini->sandbox().DispatchEvent(1, 1));
        io10_worker.join();
    }
    RODAK_CHECK_EQ(live_mini->sandbox().state(), rodakos::MiniAppSandboxState::kTrapped);
    RODAK_CHECK(!live_mini->sandbox().last_trap_reason().empty());
    RODAK_CHECK_EQ(live_mini->sandbox().ledger().used_bytes(), size_t(0));
    RODAK_CHECK(system.ReturnHome());
    RODAK_CHECK_EQ(system.GetAppHostState().current_app_id, std::string("home"));

    lv_obj_clean(lv_layer_top());
}

RODAK_TEST("bulk-memory fill and overlapping copy are metered and preserve memmove semantics") {
    ScopedTempDir temp_dir;
    ScopedHostContainer host;

    // 1. Repeated 64 KiB memory.fill loop must hit instruction budget instead of bypassing metering
    {
        WasmModuleBuilder b;
        b.initial_pages = 1;
        b.max_pages = 1;
        std::vector<uint8_t> body;
        body.push_back(0x03);  // loop
        body.push_back(0x40);  // void
        OpI32Const(body, 0);      // dst = 0
        OpI32Const(body, 0xaa);   // val = 0xaa
        OpI32Const(body, 65536);  // len = 64 KiB (charges 16384 instructions -> traps on 2nd fill)
        body.push_back(0xfc);
        body.push_back(0x0b);  // memory.fill
        body.push_back(0x00);
        body.push_back(0x0c);  // br 0
        body.push_back(0x00);
        body.push_back(0x0b);  // end loop
        OpI32Const(body, 0);
        b.AddFunc(0, 1, 0, std::move(body), "on_start");

        BundleSpec spec;
        spec.app_id = "bulk_fill_dos";
        spec.max_memory_pages = 1;
        spec.instruction_budget = 25000;
        const auto bundle = BuildSignedRminiBundle(b.Build(), spec);

        rodakos::MiniAppSandbox sandbox;
        std::string error;
        const auto t0 = std::chrono::steady_clock::now();
        RODAK_CHECK(sandbox.LaunchFromSignedBundle(
            bundle, DefaultSandboxConfig(temp_dir.path()), host.get(), error));
        const auto elapsed_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0)
                .count();
        RODAK_CHECK(elapsed_ms < 500);
        RODAK_CHECK_EQ(sandbox.state(), rodakos::MiniAppSandboxState::kTrapped);
        RODAK_CHECK(sandbox.last_trap_reason().find("instruction limit exceeded") !=
                    std::string::npos);
        RODAK_CHECK_EQ(sandbox.ledger().used_bytes(), size_t(0));
    }

    // 2. Normal small memory.fill + overlapping backward & forward memory.copy across >4 KiB chunks
    {
        WasmModuleBuilder b;
        b.initial_pages = 1;
        b.max_pages = 1;
        const uint32_t fn_create_label = b.AddImport("rodak_miniapp", "ui_create_label", 2, 1);
        b.AddDataString(16, "ABCD");

        std::vector<uint8_t> body;
        // Fill [1000 .. 1000+6000) with 'X' (spans two 4 KiB slices)
        OpI32Const(body, 1000);
        OpI32Const(body, 'X');
        OpI32Const(body, 6000);
        body.push_back(0xfc);
        body.push_back(0x0b);
        body.push_back(0x00);

        // Place distinct header "ABCD" at 1000 and trailer "ABCD" at 6996
        OpI32Const(body, 1000);
        OpI32Const(body, 16);
        OpI32Const(body, 4);
        body.push_back(0xfc);
        body.push_back(0x0a);  // memory.copy
        body.push_back(0x00);
        body.push_back(0x00);

        // Overlapping upward copy (dst > src): copy [1000..7000) to [1500..7500)
        OpI32Const(body, 1500);
        OpI32Const(body, 1000);
        OpI32Const(body, 6000);
        body.push_back(0xfc);
        body.push_back(0x0a);
        body.push_back(0x00);
        body.push_back(0x00);

        // Overlapping downward copy (dst < src): copy [1500..7500) to [1200..7200)
        OpI32Const(body, 1200);
        OpI32Const(body, 1500);
        OpI32Const(body, 6000);
        body.push_back(0xfc);
        body.push_back(0x0a);
        body.push_back(0x00);
        body.push_back(0x00);

        // Label reads 6 bytes from 1200 -> must be "ABCDXX"
        OpI32Const(body, 1200);
        OpI32Const(body, 6);
        OpCall(body, fn_create_label);
        b.AddFunc(0, 1, 0, std::move(body), "on_start");

        BundleSpec spec;
        spec.app_id = "bulk_copy_ok";
        spec.max_memory_pages = 1;
        spec.instruction_budget = 25000;
        const auto bundle = BuildSignedRminiBundle(b.Build(), spec);

        rodakos::MiniAppSandbox sandbox;
        std::string error;
        RODAK_CHECK(sandbox.LaunchFromSignedBundle(
            bundle, DefaultSandboxConfig(temp_dir.path()), host.get(), error));
        RODAK_CHECK_EQ(sandbox.state(), rodakos::MiniAppSandboxState::kRunning);
        lv_obj_t* lbl = sandbox.FindGuestWidgetForTesting(1);
        RODAK_CHECK_NE(lbl, static_cast<lv_obj_t*>(nullptr));
        RODAK_CHECK_EQ(std::string(lv_label_get_text(lbl)), std::string("ABCDXX"));
        sandbox.Shutdown();
        RODAK_CHECK_EQ(sandbox.ledger().used_bytes(), size_t(0));
    }
}

RODAK_TEST("button click on_event trap and error card return home callback have zero UAF") {
    ScopedTempDir temp_dir;
    ScopedHostContainer host;

    for (bool infinite_loop_trap : {false, true}) {
        WasmModuleBuilder b;
        const uint32_t fn_create_button = b.AddImport("rodak_miniapp", "ui_create_button", 2, 1);
        b.AddDataString(16, "Crash");

        std::vector<uint8_t> start_body;
        OpI32Const(start_body, 16);
        OpI32Const(start_body, 5);
        OpCall(start_body, fn_create_button);
        b.AddFunc(0, 1, 0, std::move(start_body), "on_start");

        std::vector<uint8_t> event_body;
        if (infinite_loop_trap) {
            event_body = {0x03, 0x40, 0x0c, 0x00, 0x0b};
            OpI32Const(event_body, 0);
        } else {
            event_body = {0x00};  // unreachable
        }
        b.AddFunc(2, 1, 0, std::move(event_body), "on_event");

        BundleSpec spec;
        spec.app_id = infinite_loop_trap ? "btn_loop_trap" : "btn_unreach_trap";
        spec.instruction_budget = 10000;
        const auto bundle = BuildSignedRminiBundle(b.Build(), spec);

        auto sandbox = std::make_unique<rodakos::MiniAppSandbox>();
        auto cfg = DefaultSandboxConfig(temp_dir.path());
        bool home_called = false;
        cfg.on_error_card_return_home = [&]() {
            home_called = true;
            // Self-destroying inside the Return Home callback exercises stack-copied callback safety
            sandbox.reset();
        };

        std::string error;
        RODAK_CHECK(sandbox->LaunchFromSignedBundle(bundle, cfg, host.get(), error));
        RODAK_CHECK_EQ(sandbox->state(), rodakos::MiniAppSandboxState::kRunning);

        lv_obj_t* btn = sandbox->FindGuestWidgetForTesting(1);
        RODAK_CHECK_NE(btn, static_cast<lv_obj_t*>(nullptr));
        // Clicking destroys broker_ and sandbox_root_ synchronously inside ButtonClickedCallback!
        lv_obj_send_event(btn, LV_EVENT_CLICKED, nullptr);

        RODAK_CHECK_EQ(sandbox->state(), rodakos::MiniAppSandboxState::kTrapped);
        RODAK_CHECK_NE(sandbox->error_card(), static_cast<lv_obj_t*>(nullptr));
        RODAK_CHECK_EQ(sandbox->ledger().used_bytes(), size_t(0));
        RODAK_CHECK_EQ(sandbox->ledger().live_widget_count(), size_t(0));

        // Click "Return Home" button on error card (3rd child: title, reason, home_btn)
        lv_obj_t* home_btn = lv_obj_get_child(sandbox->error_card(), 2);
        RODAK_CHECK_NE(home_btn, static_cast<lv_obj_t*>(nullptr));
        lv_obj_send_event(home_btn, LV_EVENT_CLICKED, nullptr);
        RODAK_CHECK(home_called);
        RODAK_CHECK_EQ(sandbox.get(), static_cast<rodakos::MiniAppSandbox*>(nullptr));
    }
}

RODAK_TEST("memory.grow succeeds within PSRAM quota zero-initializes pages and returns -1 on overflow") {
    ScopedTempDir temp_dir;
    ScopedHostContainer host;

    WasmModuleBuilder b;
    b.initial_pages = 1;
    b.max_pages = 3;
    const uint32_t fn_create_label = b.AddImport("rodak_miniapp", "ui_create_label", 2, 1);
    b.AddDataString(16, "GROW_OK");
    b.AddDataString(64, std::string(512, 'M'));

    std::vector<uint8_t> body;
    // First memory.grow(1) must return previous page count 1 (pages 1 -> 2, 128 KiB)
    OpI32Const(body, 1);
    body.push_back(0x40);  // memory.grow
    body.push_back(0x00);
    OpI32Const(body, 1);
    body.push_back(0x47);  // i32.ne
    body.push_back(0x04);  // if
    body.push_back(0x40);
    body.push_back(0x00);  // unreachable
    body.push_back(0x0b);

    // Newly grown byte at offset 70000 must be zero-initialized
    OpI32Const(body, 70000);
    body.push_back(0x2d);  // i32.load8_u
    body.push_back(0x00);
    body.push_back(0x00);
    OpI32Const(body, 0);
    body.push_back(0x47);  // i32.ne
    body.push_back(0x04);
    body.push_back(0x40);
    body.push_back(0x00);
    body.push_back(0x0b);

    // Store 'Z' at offset 70000 and verify readback
    OpI32Const(body, 70000);
    OpI32Const(body, 'Z');
    body.push_back(0x3a);  // i32.store8
    body.push_back(0x00);
    body.push_back(0x00);

    // Consume ~68 KiB of quota via 64 labels (each 512 B widget + 512 B string),
    // leaving ~30-45 KiB free (< 1 WASM page) inside the 256 KiB quota.
    OpI32Const(body, 0);
    OpLocalSet(body, 0);
    body.push_back(0x03);  // loop
    body.push_back(0x40);
    OpI32Const(body, 64);
    OpI32Const(body, 512);
    OpCall(body, fn_create_label);
    body.push_back(0x1a);  // drop
    OpLocalGet(body, 0);
    OpI32Const(body, 1);
    body.push_back(0x6a);  // i32.add
    body.push_back(0x22);  // local.tee 0
    body.push_back(0x00);
    OpI32Const(body, 64);
    body.push_back(0x48);  // i32.lt_s
    body.push_back(0x0d);  // br_if 0
    body.push_back(0x00);
    body.push_back(0x0b);  // end loop

    // Second memory.grow(1) is within max_pages=3, but needs +64 KiB exceeding remaining PSRAM
    // quota -> WAMR must return -1 cleanly without crashing or corrupting existing linear memory.
    OpI32Const(body, 1);
    body.push_back(0x40);
    body.push_back(0x00);
    OpI32Const(body, -1);
    body.push_back(0x47);
    body.push_back(0x04);
    body.push_back(0x40);
    body.push_back(0x00);
    body.push_back(0x0b);

    // Existing linear memory content at 70000 must still be intact ('Z')
    OpI32Const(body, 70000);
    body.push_back(0x2d);
    body.push_back(0x00);
    body.push_back(0x00);
    OpI32Const(body, 'Z');
    body.push_back(0x47);
    body.push_back(0x04);
    body.push_back(0x40);
    body.push_back(0x00);
    body.push_back(0x0b);

    // Final marker label (widget id 65) confirms on_start finished cleanly
    OpI32Const(body, 16);
    OpI32Const(body, 7);
    OpCall(body, fn_create_label);
    b.AddFunc(0, 1, 1, std::move(body), "on_start");

    BundleSpec spec;
    spec.app_id = "grow_quota_app";
    spec.max_memory_pages = 3;
    spec.psram_quota_bytes = 262144;
    const auto bundle = BuildSignedRminiBundle(b.Build(), spec);

    rodakos::MiniAppSandbox sandbox;
    std::string error;
    RODAK_CHECK(sandbox.LaunchFromSignedBundle(
        bundle, DefaultSandboxConfig(temp_dir.path()), host.get(), error));
    RODAK_CHECK_EQ(sandbox.state(), rodakos::MiniAppSandboxState::kRunning);
    RODAK_CHECK(sandbox.ledger().allocation_failures() >= size_t(1));
    lv_obj_t* marker = sandbox.FindGuestWidgetForTesting(65);
    RODAK_CHECK_NE(marker, static_cast<lv_obj_t*>(nullptr));
    RODAK_CHECK_EQ(std::string(lv_label_get_text(marker)), std::string("GROW_OK"));

    sandbox.Shutdown();
    RODAK_CHECK_EQ(sandbox.ledger().used_bytes(), size_t(0));
    RODAK_CHECK_EQ(sandbox.ledger().live_widget_count(), size_t(0));
}

RODAK_TEST("MiniAppQuotaLedger enforces 96 KiB minimum quota and charges BlockHeader overhead") {
    rodakos::MiniAppHeapSnapshot healthy{
        .internal_largest_free_bytes = 32768,
        .psram_free_bytes = 6u * 1024u * 1024u,
    };
    std::string error;
    RODAK_CHECK_FALSE(rodakos::CheckMiniAppHeapAdmission(65536, healthy, error));
    RODAK_CHECK_EQ(error, std::string("quota_range_invalid"));

    RODAK_CHECK(rodakos::CheckMiniAppHeapAdmission(98304, healthy, error));
    RODAK_CHECK(error.empty());

    rodakos::MiniAppQuotaLedger ledger(98304);
    void* p = ledger.Allocate(1, false);
    RODAK_CHECK_NE(p, static_cast<void*>(nullptr));
    // Must charge sizeof(BlockHeader) (>= 32 B) + 1 B so tiny blocks cannot bypass the ledger
    RODAK_CHECK(ledger.used_bytes() >= 33);
    const size_t initial_charged = ledger.used_bytes();

    p = ledger.Reallocate(p, 128, true);
    RODAK_CHECK_NE(p, static_cast<void*>(nullptr));
    RODAK_CHECK_EQ(ledger.used_bytes(), initial_charged + 127);

    ledger.Free(p);
    RODAK_CHECK_EQ(ledger.used_bytes(), size_t(0));
    RODAK_CHECK_EQ(ledger.active_block_count(), size_t(0));
}

RODAK_TEST("storage_sandbox enforces 64 file cap path depth 4 and trailing slash storage root") {
    ScopedTempDir temp_dir;
    std::string virt;
    std::string host_path;
    std::string err;

    // Depth cap: 4 segments OK, 5 segments rejected
    RODAK_CHECK(rodakos::ResolveMiniAppStoragePath(
        temp_dir.path().string() + "/", "cap_app", "a/b/c/d", virt, host_path, err));
    RODAK_CHECK_EQ(virt, std::string("/miniapps/data/cap_app/a/b/c/d"));
    RODAK_CHECK_FALSE(rodakos::ResolveMiniAppStoragePath(
        temp_dir.path().string() + "/", "cap_app", "a/b/c/d/e", virt, host_path, err));
    RODAK_CHECK_EQ(err, std::string("storage_depth_exceeded"));

    // Broker file-count cap: 64 empty files succeed, 65th fails with -6, overwrite existing succeeds
    rodakos::MiniAppQuotaLedger ledger(131072);
    rodakos::MiniAppStorageLeaseSet leases;
    rodakos::MiniAppCapabilityBroker broker(
        "cap_app",
        rodakos::kMiniAppCapStorageSandbox,
        ledger,
        temp_dir.path().string() + "///",
        leases,
        {},
        {});

    const uint8_t empty_byte = 0;
    for (int i = 0; i < 64; ++i) {
        const std::string name = "f" + std::to_string(i) + ".bin";
        RODAK_CHECK_EQ(
            broker.HostStorageWrite(
                nullptr, name.data(), static_cast<uint32_t>(name.size()), &empty_byte, 0),
            int32_t(0));
    }
    // 65th new file must be rejected with -6 (storage quota / file cap exceeded)
    RODAK_CHECK_EQ(
        broker.HostStorageWrite(nullptr, "f64.bin", 7, &empty_byte, 0), int32_t(-6));
    // Overwriting an existing file among the 64 must still succeed
    const uint8_t payload[2] = {'O', 'K'};
    RODAK_CHECK_EQ(
        broker.HostStorageWrite(nullptr, "f0.bin", 6, payload, 2), int32_t(2));
}

RODAK_TEST("50 consecutive MiniApp launch interaction and stop cycles leak 0 bytes") {
    ScopedTempDir temp_dir;
    lv_obj_clean(lv_screen_active());
    lv_obj_clean(lv_layer_top());

    const auto bundle = BuildSignedRminiBundle(BuildValidInteractiveWasm());
    const auto cfg = DefaultSandboxConfig(temp_dir.path());

    for (int cycle = 0; cycle < 50; ++cycle) {
        ScopedHostContainer host;
        rodakos::MiniAppSandbox sandbox;
        std::string error;
        RODAK_CHECK(sandbox.LaunchFromSignedBundle(bundle, cfg, host.get(), error));
        RODAK_CHECK_EQ(sandbox.state(), rodakos::MiniAppSandboxState::kRunning);

        lv_obj_t* btn = sandbox.FindGuestWidgetForTesting(2);
        RODAK_CHECK_NE(btn, static_cast<lv_obj_t*>(nullptr));
        lv_obj_send_event(btn, LV_EVENT_CLICKED, nullptr);
        RODAK_CHECK(sandbox.DispatchTick(static_cast<uint32_t>(cycle * 100)));
        RODAK_CHECK_EQ(sandbox.state(), rodakos::MiniAppSandboxState::kRunning);

        sandbox.Shutdown();
        RODAK_CHECK_EQ(sandbox.ledger().used_bytes(), size_t(0));
        RODAK_CHECK_EQ(sandbox.ledger().active_block_count(), size_t(0));
        RODAK_CHECK_EQ(sandbox.ledger().live_widget_count(), size_t(0));
    }
}
