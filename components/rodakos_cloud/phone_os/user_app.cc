#include "phone_os/user_app.h"

#include <cJSON.h>

#include <cmath>
#include <cstring>
#include <string>
#include <utility>

namespace rodak {
namespace {

std::string EncodeCJsonUnformatted(cJSON* root) {
    if (root == nullptr) {
        return "{}";
    }
    char* printed = cJSON_PrintUnformatted(root);
    if (printed == nullptr) {
        return "{}";
    }
    std::string out(printed);
    cJSON_free(printed);
    return out;
}

}  // namespace

bool JsonValueView::IsNull() const {
    return node_ == nullptr || cJSON_IsNull(node_);
}

bool JsonValueView::IsBool() const {
    return cJSON_IsBool(node_);
}

bool JsonValueView::IsNumber() const {
    return cJSON_IsNumber(node_) && std::isfinite(node_->valuedouble);
}

bool JsonValueView::IsString() const {
    return cJSON_IsString(node_) && node_->valuestring != nullptr;
}

bool JsonValueView::IsObject() const {
    return cJSON_IsObject(node_);
}

bool JsonValueView::IsArray() const {
    return cJSON_IsArray(node_);
}

bool JsonValueView::BoolOr(bool fallback) const {
    if (!cJSON_IsBool(node_)) {
        return fallback;
    }
    return cJSON_IsTrue(node_);
}

int64_t JsonValueView::IntOr(int64_t fallback) const {
    if (!IsNumber()) {
        return fallback;
    }
    return static_cast<int64_t>(std::llround(node_->valuedouble));
}

double JsonValueView::NumberOr(double fallback) const {
    if (!IsNumber()) {
        return fallback;
    }
    return node_->valuedouble;
}

std::string_view JsonValueView::StringOr(std::string_view fallback) const {
    if (!IsString()) {
        return fallback;
    }
    return std::string_view(node_->valuestring);
}

bool JsonValueView::HasField(std::string_view key) const {
    return GetField(key).IsValid();
}

JsonValueView JsonValueView::GetField(std::string_view key) const {
    if (!cJSON_IsObject(node_) || key.empty()) {
        return {};
    }
    for (const cJSON* child = node_->child; child != nullptr; child = child->next) {
        if (child->string != nullptr &&
            std::strlen(child->string) == key.size() &&
            std::memcmp(child->string, key.data(), key.size()) == 0) {
            return JsonValueView(child);
        }
    }
    return {};
}

void JsonObjectWriter::AddBool(std::string_view key, bool value) {
    if (!cJSON_IsObject(target_) || key.empty()) {
        return;
    }
    const std::string key_str(key);
    cJSON_DeleteItemFromObjectCaseSensitive(target_, key_str.c_str());
    cJSON_AddBoolToObject(target_, key_str.c_str(), value);
}

void JsonObjectWriter::AddInt(std::string_view key, int64_t value) {
    AddNumber(key, static_cast<double>(value));
}

void JsonObjectWriter::AddNumber(std::string_view key, double value) {
    if (!cJSON_IsObject(target_) || key.empty() || !std::isfinite(value)) {
        return;
    }
    const std::string key_str(key);
    cJSON_DeleteItemFromObjectCaseSensitive(target_, key_str.c_str());
    cJSON_AddNumberToObject(target_, key_str.c_str(), value);
}

void JsonObjectWriter::AddString(std::string_view key, std::string_view value) {
    if (!cJSON_IsObject(target_) || key.empty()) {
        return;
    }
    const std::string key_str(key);
    const std::string val_str(value);
    cJSON_DeleteItemFromObjectCaseSensitive(target_, key_str.c_str());
    cJSON_AddStringToObject(target_, key_str.c_str(), val_str.c_str());
}

void JsonObjectWriter::AddNull(std::string_view key) {
    if (!cJSON_IsObject(target_) || key.empty()) {
        return;
    }
    const std::string key_str(key);
    cJSON_DeleteItemFromObjectCaseSensitive(target_, key_str.c_str());
    cJSON_AddNullToObject(target_, key_str.c_str());
}

cJSON* JsonObjectWriter::BeginNestedObject(std::string_view key) {
    if (!cJSON_IsObject(target_) || key.empty()) {
        return nullptr;
    }
    const std::string key_str(key);
    cJSON_DeleteItemFromObjectCaseSensitive(target_, key_str.c_str());
    return cJSON_AddObjectToObject(target_, key_str.c_str());
}

void ShadowFieldWriter::SetBool(bool value) {
    if (!cJSON_IsObject(parent_) || key_.empty()) {
        return;
    }
    const std::string key_str(key_);
    cJSON_DeleteItemFromObjectCaseSensitive(parent_, key_str.c_str());
    cJSON_AddBoolToObject(parent_, key_str.c_str(), value);
    written_ = true;
}

void ShadowFieldWriter::SetInt(int64_t value) {
    SetNumber(static_cast<double>(value));
}

void ShadowFieldWriter::SetNumber(double value) {
    if (!cJSON_IsObject(parent_) || key_.empty() || !std::isfinite(value)) {
        return;
    }
    const std::string key_str(key_);
    cJSON_DeleteItemFromObjectCaseSensitive(parent_, key_str.c_str());
    cJSON_AddNumberToObject(parent_, key_str.c_str(), value);
    written_ = true;
}

void ShadowFieldWriter::SetString(std::string_view value) {
    if (!cJSON_IsObject(parent_) || key_.empty()) {
        return;
    }
    const std::string key_str(key_);
    const std::string val_str(value);
    cJSON_DeleteItemFromObjectCaseSensitive(parent_, key_str.c_str());
    cJSON_AddStringToObject(parent_, key_str.c_str(), val_str.c_str());
    written_ = true;
}

void ShadowFieldWriter::SetNull() {
    if (!cJSON_IsObject(parent_) || key_.empty()) {
        return;
    }
    const std::string key_str(key_);
    cJSON_DeleteItemFromObjectCaseSensitive(parent_, key_str.c_str());
    cJSON_AddNullToObject(parent_, key_str.c_str());
    written_ = true;
}

cJSON* ShadowFieldWriter::BeginObject() {
    if (!cJSON_IsObject(parent_) || key_.empty()) {
        return nullptr;
    }
    const std::string key_str(key_);
    cJSON_DeleteItemFromObjectCaseSensitive(parent_, key_str.c_str());
    cJSON* child = cJSON_AddObjectToObject(parent_, key_str.c_str());
    if (child != nullptr) {
        written_ = true;
    }
    return child;
}

bool DeferredReply::CompleteOkJson(std::string_view result_object_json) {
    if (!pending_) {
        return false;
    }
    const DeferredCompletionBackend backend = std::move(backend_);
    pending_ = false;
    backend_ = {};
    if (backend.complete == nullptr) {
        return false;
    }
    return backend.complete(backend.context, backend.lifetime_guard, authority_, sequence_,
                            binding_epoch_, binding_scoped_replay_, true,
                            result_object_json.empty() ? "{}" : result_object_json);
}

bool DeferredReply::CompleteError(std::string_view error_code) {
    if (!pending_) {
        return false;
    }
    const DeferredCompletionBackend backend = std::move(backend_);
    pending_ = false;
    backend_ = {};
    if (backend.complete == nullptr) {
        return false;
    }
    return backend.complete(backend.context, backend.lifetime_guard, authority_, sequence_,
                            binding_epoch_, binding_scoped_replay_, false,
                            error_code.empty() ? "command_failed" : error_code);
}

bool DeferredReply::CompleteOkWithBuilder(void (*invoker)(void*, JsonObjectWriter&),
                                          void* fn_ptr) {
    cJSON* obj = cJSON_CreateObject();
    if (obj == nullptr) {
        return CompleteError("out_of_memory");
    }
    JsonObjectWriter writer(obj);
    invoker(fn_ptr, writer);
    const std::string encoded = EncodeCJsonUnformatted(obj);
    cJSON_Delete(obj);
    return CompleteOkJson(encoded);
}

}  // namespace rodak
