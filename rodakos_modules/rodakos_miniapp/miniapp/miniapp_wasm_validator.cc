#include "miniapp/miniapp_wasm_validator.h"

#include <cJSON.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <set>
#include <vector>

namespace rodakos {
namespace {

constexpr uint8_t kWasmValTypeI32 = 0x7f;

constexpr std::array<MiniAppApiFunctionSpec, 12> kMiniAppApiTable = {{
    {"ui_clear", "()i", kMiniAppCapUi, 0, 1},
    {"ui_create_label", "(*~)i", kMiniAppCapUi, 2, 1},
    {"ui_create_button", "(*~)i", kMiniAppCapUi, 2, 1},
    {"ui_set_text", "(i*~)i", kMiniAppCapUi, 3, 1},
    {"ui_set_pos", "(iii)i", kMiniAppCapUi, 3, 1},
    {"ui_set_size", "(iii)i", kMiniAppCapUi, 3, 1},
    {"sensor_get_temp_centi_c", "()i", kMiniAppCapSensorReadOnly, 0, 1},
    {"sensor_get_humidity_centi_pct", "()i", kMiniAppCapSensorReadOnly, 0, 1},
    {"system_get_uptime_ms", "()i", kMiniAppCapSensorReadOnly, 0, 1},
    {"storage_write", "(*~*~)i", kMiniAppCapStorageSandbox, 4, 1},
    {"storage_read", "(*~*~)i", kMiniAppCapStorageSandbox, 4, 1},
    {"storage_delete", "(*~)i", kMiniAppCapStorageSandbox, 2, 1},
}};

std::string_view CapabilityToName(MiniAppCapability capability) {
    switch (capability) {
        case kMiniAppCapUi:
            return "ui";
        case kMiniAppCapSensorReadOnly:
            return "sensor_readonly";
        case kMiniAppCapStorageSandbox:
            return "storage_sandbox";
        default:
            return "";
    }
}

struct ByteReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;

    bool ReadU8(uint8_t& out) {
        if (pos >= size) {
            return false;
        }
        out = data[pos++];
        return true;
    }

    bool ReadVarU32(uint32_t& out) {
        uint64_t value = 0;
        for (uint32_t i = 0; i < 5; ++i) {
            uint8_t byte = 0;
            if (!ReadU8(byte)) {
                return false;
            }
            if (i == 4 && (byte & 0xf0u) != 0) {
                return false;
            }
            value |= static_cast<uint64_t>(byte & 0x7fu) << (i * 7u);
            if ((byte & 0x80u) == 0) {
                out = static_cast<uint32_t>(value);
                return true;
            }
        }
        return false;
    }

    bool ReadString(std::string_view& out) {
        uint32_t len = 0;
        if (!ReadVarU32(len) || len > size - pos) {
            return false;
        }
        out = std::string_view(reinterpret_cast<const char*>(data + pos), len);
        pos += len;
        return std::find(out.begin(), out.end(), '\0') == out.end();
    }

    bool Skip(size_t count) {
        if (count > size - pos) {
            return false;
        }
        pos += count;
        return true;
    }
};

struct WasmFuncSig {
    std::vector<uint8_t> params;
    std::vector<uint8_t> results;
};

bool MatchesAllI32Sig(const WasmFuncSig& sig, size_t param_count, size_t result_count) {
    if (sig.params.size() != param_count || sig.results.size() != result_count) {
        return false;
    }
    return std::all_of(sig.params.begin(), sig.params.end(),
                       [](uint8_t t) { return t == kWasmValTypeI32; }) &&
           std::all_of(sig.results.begin(), sig.results.end(),
                       [](uint8_t t) { return t == kWasmValTypeI32; });
}

}  // namespace

std::span<const MiniAppApiFunctionSpec> GetMiniAppApiSpecs() {
    return kMiniAppApiTable;
}

const MiniAppApiFunctionSpec* LookupMiniAppApiSpec(std::string_view name) {
    for (const auto& spec : kMiniAppApiTable) {
        if (spec.name == name) {
            return &spec;
        }
    }
    return nullptr;
}

bool VerifyMiniAppApiJsonContract(std::string_view api_json_text, std::string& error) {
    const char* end = nullptr;
    cJSON* root = cJSON_ParseWithLengthOpts(api_json_text.data(), api_json_text.size(), &end, false);
    while (end != nullptr && end < api_json_text.data() + api_json_text.size() &&
           (*end == ' ' || *end == '\n' || *end == '\r' || *end == '\t')) {
        ++end;
    }
    if (root == nullptr || end != api_json_text.data() + api_json_text.size() ||
        !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        error = "api_json_parse_failed";
        return false;
    }
    const cJSON* schema = cJSON_GetObjectItemCaseSensitive(root, "schema");
    const cJSON* mod = cJSON_GetObjectItemCaseSensitive(root, "module");
    const cJSON* funcs = cJSON_GetObjectItemCaseSensitive(root, "functions");
    if (!cJSON_IsString(schema) || std::string_view(schema->valuestring) != "rodak-miniapp-api-v1" ||
        !cJSON_IsString(mod) || std::string_view(mod->valuestring) != "rodak_miniapp" ||
        !cJSON_IsArray(funcs) ||
        static_cast<size_t>(cJSON_GetArraySize(funcs)) != kMiniAppApiTable.size()) {
        cJSON_Delete(root);
        error = "api_json_header_mismatch";
        return false;
    }
    size_t index = 0;
    for (const cJSON* fn = funcs->child; fn != nullptr; fn = fn->next, ++index) {
        const cJSON* name = cJSON_GetObjectItemCaseSensitive(fn, "name");
        const cJSON* sig = cJSON_GetObjectItemCaseSensitive(fn, "signature");
        const cJSON* cap = cJSON_GetObjectItemCaseSensitive(fn, "capability");
        const auto& expected = kMiniAppApiTable[index];
        if (!cJSON_IsString(name) || !cJSON_IsString(sig) || !cJSON_IsString(cap) ||
            std::string_view(name->valuestring) != expected.name ||
            std::string_view(sig->valuestring) != expected.wamr_signature ||
            std::string_view(cap->valuestring) != CapabilityToName(expected.capability)) {
            cJSON_Delete(root);
            error = "api_json_function_drift";
            return false;
        }
    }
    cJSON_Delete(root);
    error.clear();
    return true;
}

bool ValidateMiniAppWasmBytecode(std::span<const uint8_t> wasm_bytes,
                                 uint32_t max_memory_pages,
                                 uint32_t granted_capabilities,
                                 MiniAppWasmInspection& out_inspection,
                                 std::string& error) {
    out_inspection = {};
    if (wasm_bytes.size() < 8 || wasm_bytes.size() > kMiniAppMaxWasmBytes) {
        error = "wasm_size_invalid";
        return false;
    }
    static constexpr uint8_t kAotMagic[4] = {0x00, 'a', 'o', 't'};
    static constexpr uint8_t kWasmHeader[8] = {0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00};
    if (std::memcmp(wasm_bytes.data(), kAotMagic, sizeof(kAotMagic)) == 0) {
        error = "aot_module_forbidden";
        return false;
    }
    if (std::memcmp(wasm_bytes.data(), kWasmHeader, sizeof(kWasmHeader)) != 0) {
        error = "wasm_magic_invalid";
        return false;
    }

    ByteReader reader{wasm_bytes.data(), wasm_bytes.size(), 8};
    uint8_t last_known_order = 0;
    std::vector<WasmFuncSig> types;
    std::vector<uint32_t> function_type_indices;

    auto section_order = [](uint8_t id) -> uint8_t {
        // DataCount (12) sits between Element (9) and Code (10) in WebAssembly 1.1+.
        if (id == 12) return 10;
        if (id >= 10 && id <= 11) return static_cast<uint8_t>(id + 1);
        return id;
    };

    while (reader.pos < reader.size) {
        uint8_t section_id = 0;
        uint32_t section_len = 0;
        if (!reader.ReadU8(section_id) || !reader.ReadVarU32(section_len) ||
            section_len > reader.size - reader.pos) {
            error = "wasm_section_malformed";
            return false;
        }
        if (section_id > 12) {
            error = "wasm_section_unknown";
            return false;
        }
        if (section_id == 8) {
            error = "unmetered_start_section_forbidden";
            return false;
        }
        if (section_id != 0) {
            const uint8_t order = section_order(section_id);
            if (order <= last_known_order) {
                error = "wasm_section_order_invalid";
                return false;
            }
            last_known_order = order;
        }

        ByteReader sec{reader.data + reader.pos, section_len, 0};
        reader.pos += section_len;

        if (section_id == 0) {
            std::string_view custom_name;
            if (!sec.ReadString(custom_name)) {
                error = "wasm_custom_section_malformed";
                return false;
            }
            continue;
        }

        if (section_id == 1) {
            uint32_t count = 0;
            if (!sec.ReadVarU32(count) || count > 1024) {
                error = "wasm_type_section_malformed";
                return false;
            }
            types.reserve(count);
            for (uint32_t i = 0; i < count; ++i) {
                uint8_t form = 0;
                uint32_t param_count = 0;
                uint32_t result_count = 0;
                if (!sec.ReadU8(form) || form != 0x60 || !sec.ReadVarU32(param_count) ||
                    param_count > 32) {
                    error = "wasm_type_section_malformed";
                    return false;
                }
                WasmFuncSig sig;
                sig.params.resize(param_count);
                for (uint32_t p = 0; p < param_count; ++p) {
                    if (!sec.ReadU8(sig.params[p])) {
                        error = "wasm_type_section_malformed";
                        return false;
                    }
                }
                if (!sec.ReadVarU32(result_count) || result_count > 8) {
                    error = "wasm_type_section_malformed";
                    return false;
                }
                sig.results.resize(result_count);
                for (uint32_t r = 0; r < result_count; ++r) {
                    if (!sec.ReadU8(sig.results[r])) {
                        error = "wasm_type_section_malformed";
                        return false;
                    }
                }
                types.push_back(std::move(sig));
            }
            if (sec.pos != sec.size) {
                error = "wasm_type_section_malformed";
                return false;
            }
        } else if (section_id == 2) {
            uint32_t count = 0;
            if (!sec.ReadVarU32(count) || count > 128) {
                error = "wasm_import_section_malformed";
                return false;
            }
            for (uint32_t i = 0; i < count; ++i) {
                std::string_view mod_name;
                std::string_view field_name;
                uint8_t kind = 0;
                if (!sec.ReadString(mod_name) || !sec.ReadString(field_name) || !sec.ReadU8(kind)) {
                    error = "wasm_import_section_malformed";
                    return false;
                }
                if (mod_name != "rodak_miniapp") {
                    error = "unauthorized_import_module";
                    return false;
                }
                if (kind != 0x00) {
                    error = "unauthorized_import_kind";
                    return false;
                }
                uint32_t type_idx = 0;
                if (!sec.ReadVarU32(type_idx) || type_idx >= types.size()) {
                    error = "wasm_import_type_invalid";
                    return false;
                }
                const MiniAppApiFunctionSpec* spec = LookupMiniAppApiSpec(field_name);
                if (spec == nullptr) {
                    error = "unknown_host_import";
                    return false;
                }
                if ((granted_capabilities & spec->capability) == 0) {
                    error = "capability_not_granted";
                    return false;
                }
                if (!MatchesAllI32Sig(
                        types[type_idx], spec->wasm_param_count, spec->wasm_result_count)) {
                    error = "import_signature_mismatch";
                    return false;
                }
                function_type_indices.push_back(type_idx);
                ++out_inspection.imported_function_count;
            }
            if (sec.pos != sec.size) {
                error = "wasm_import_section_malformed";
                return false;
            }
        } else if (section_id == 3) {
            uint32_t count = 0;
            if (!sec.ReadVarU32(count) || count > 4096) {
                error = "wasm_function_section_malformed";
                return false;
            }
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t type_idx = 0;
                if (!sec.ReadVarU32(type_idx) || type_idx >= types.size()) {
                    error = "wasm_function_section_malformed";
                    return false;
                }
                function_type_indices.push_back(type_idx);
            }
            if (sec.pos != sec.size) {
                error = "wasm_function_section_malformed";
                return false;
            }
        } else if (section_id == 5) {
            uint32_t count = 0;
            if (!sec.ReadVarU32(count) || count > 1) {
                error = "wasm_memory_section_invalid";
                return false;
            }
            if (count == 1) {
                uint32_t flags = 0;
                uint32_t initial = 0;
                uint32_t maximum = 0;
                if (!sec.ReadVarU32(flags) || (flags & ~0x01u) != 0 ||
                    !sec.ReadVarU32(initial)) {
                    error = "wasm_memory_section_invalid";
                    return false;
                }
                if ((flags & 0x01u) == 0) {
                    error = "wasm_memory_unbounded_forbidden";
                    return false;
                }
                if (!sec.ReadVarU32(maximum)) {
                    error = "wasm_memory_section_invalid";
                    return false;
                }
                if (initial == 0 || initial > max_memory_pages ||
                    maximum < initial || maximum > max_memory_pages) {
                    error = "memory_pages_exceed_manifest";
                    return false;
                }
                out_inspection.declared_initial_pages = initial;
                out_inspection.declared_max_pages = maximum;
            }
            if (sec.pos != sec.size) {
                error = "wasm_memory_section_invalid";
                return false;
            }
        } else if (section_id == 7) {
            uint32_t count = 0;
            if (!sec.ReadVarU32(count) || count > 256) {
                error = "wasm_export_section_malformed";
                return false;
            }
            std::set<std::string_view> seen_exports;
            for (uint32_t i = 0; i < count; ++i) {
                std::string_view name;
                uint8_t kind = 0;
                uint32_t index = 0;
                if (!sec.ReadString(name) || !sec.ReadU8(kind) || !sec.ReadVarU32(index)) {
                    error = "wasm_export_section_malformed";
                    return false;
                }
                if (!seen_exports.insert(name).second) {
                    error = "wasm_duplicate_export";
                    return false;
                }
                if (name == "__wasm_call_ctors" || name == "__post_instantiate" ||
                    name == "_initialize") {
                    error = "unmetered_ctor_export_forbidden";
                    return false;
                }
                if (name == "on_start" || name == "on_event" || name == "on_tick") {
                    if (kind != 0x00 || index >= function_type_indices.size()) {
                        error = "invalid_callback_export";
                        return false;
                    }
                    const WasmFuncSig& sig = types[function_type_indices[index]];
                    if (name == "on_start") {
                        if (!MatchesAllI32Sig(sig, 0, 1)) {
                            error = "invalid_callback_signature";
                            return false;
                        }
                        out_inspection.has_on_start = true;
                    } else if (name == "on_event") {
                        if (!MatchesAllI32Sig(sig, 2, 1)) {
                            error = "invalid_callback_signature";
                            return false;
                        }
                        out_inspection.has_on_event = true;
                    } else if (name == "on_tick") {
                        if (!MatchesAllI32Sig(sig, 1, 1)) {
                            error = "invalid_callback_signature";
                            return false;
                        }
                        out_inspection.has_on_tick = true;
                    }
                }
            }
            if (sec.pos != sec.size) {
                error = "wasm_export_section_malformed";
                return false;
            }
        }
    }

    if (!out_inspection.has_on_start) {
        error = "missing_on_start_export";
        return false;
    }
    error.clear();
    return true;
}

}  // namespace rodakos
