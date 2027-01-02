#pragma once

#include "apps/home/home_layout_model.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace rodakos {

enum class HomeLayoutDecodeStatus {
    kOk,
    kTooLarge,
    kMalformed,
    kUnsupportedVersion,
    kUnsafeToDecode,
    kResourceError,
};

enum class RootSchemaScanCategory : uint8_t {
    kUnsupportedVersion = 1,
    kInvalidRootVersion = 2,
    kUnconfirmedRoot = 3,
    kKnownVersionSyntaxError = 4,
    kKnownVersionSyntaxValid = 5,
};

struct RootSchemaScanResult {
    RootSchemaScanCategory category = RootSchemaScanCategory::kUnconfirmedRoot;
    HomeLayoutDecodeStatus status = HomeLayoutDecodeStatus::kUnsafeToDecode;
    uint32_t version = 0;
    size_t root_v_count = 0;
    bool depth_exceeded_8 = false;
    bool root_boundary_unreliable = false;
    bool syntax_error = false;
    bool version_overflow = false;
    bool has_decoded_nul = false;
};

RootSchemaScanResult ScanRootSchemaVersion(std::string_view json) noexcept;

struct HomeLayoutDocumentDecodeResult {
    HomeLayoutDecodeStatus status = HomeLayoutDecodeStatus::kUnsafeToDecode;
    HomeLayoutDocument document;
    HomeLayout v1_layout;
    uint32_t source_version = 0;
};

HomeLayoutDocumentDecodeResult DecodeHomeLayoutDocument(std::string_view json);

struct HomeLayoutDecodeResult {
    HomeLayoutDecodeStatus status = HomeLayoutDecodeStatus::kUnsafeToDecode;
    HomeLayout layout;
    uint32_t source_version = 0;
};

HomeLayoutDecodeResult DecodeHomeLayout(std::string_view json);

enum class HomeLayoutEncodeStatus {
    kOk,
    kInvalidModel,
    kTooLarge,
    kOutOfMemory,
};

struct HomeLayoutEncodeResult {
    HomeLayoutEncodeStatus status = HomeLayoutEncodeStatus::kInvalidModel;
    std::string json;
};

HomeLayoutEncodeResult EncodeHomeLayoutDocument(const HomeLayoutDocument& doc);
HomeLayoutEncodeResult EncodeHomeLayout(const HomeLayout& layout);

}  // namespace rodakos
