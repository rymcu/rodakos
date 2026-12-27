#pragma once

#include "miniapp/miniapp_package.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace rodakos {

struct MiniAppApiFunctionSpec {
    std::string_view name;
    std::string_view wamr_signature;
    MiniAppCapability capability = kMiniAppCapNone;
    uint8_t wasm_param_count = 0;
    uint8_t wasm_result_count = 0;
};

struct MiniAppWasmInspection {
    bool has_on_start = false;
    bool has_on_event = false;
    bool has_on_tick = false;
    uint32_t declared_initial_pages = 0;
    uint32_t declared_max_pages = 0;
    uint32_t imported_function_count = 0;
};

std::span<const MiniAppApiFunctionSpec> GetMiniAppApiSpecs();
const MiniAppApiFunctionSpec* LookupMiniAppApiSpec(std::string_view name);
bool VerifyMiniAppApiJsonContract(std::string_view api_json_text, std::string& error);

bool ValidateMiniAppWasmBytecode(std::span<const uint8_t> wasm_bytes,
                                 uint32_t max_memory_pages,
                                 uint32_t granted_capabilities,
                                 MiniAppWasmInspection& out_inspection,
                                 std::string& error);

}  // namespace rodakos
