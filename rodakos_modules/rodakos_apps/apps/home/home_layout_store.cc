#include "apps/home/home_layout_store.h"

#include "apps/home/home_layout_codec.h"
#include "settings.h"

#include <esp_log.h>
#if RODAKOS_HOME_HARDWARE_TEST_POPULATION
#include <nvs.h>
#endif

#include <limits>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>
#include <utility>

namespace rodakos {
namespace {

constexpr const char* TAG = "HomeLayout";
#if RODAKOS_HOME_HARDWARE_TEST_POPULATION
constexpr const char* kNamespace = "home_hwtest";
#else
constexpr const char* kNamespace = "home";
#endif
constexpr const char* kLayoutKey = "layout";
std::mutex g_store_mutex;

const PhoneWidgetRegistry& EmptyWidgetRegistry() {
    static const PhoneWidgetRegistry kEmpty;
    return kEmpty;
}

#if RODAKOS_HOME_HARDWARE_TEST_POPULATION
bool g_test_layout_reset = false;

bool ResetHardwareTestLayoutOnce() {
    if (g_test_layout_reset) {
        return true;
    }

    nvs_handle_t handle = 0;
    const esp_err_t open_error = nvs_open(kNamespace, NVS_READWRITE, &handle);
    if (open_error != ESP_OK) {
        ESP_LOGE(TAG, "Cannot reset isolated Home hardware-test layout: %s",
                 esp_err_to_name(open_error));
        return false;
    }

    const esp_err_t erase_error = nvs_erase_key(handle, kLayoutKey);
    const bool erased = erase_error == ESP_OK || erase_error == ESP_ERR_NVS_NOT_FOUND;
    const esp_err_t commit_error = erase_error == ESP_OK ? nvs_commit(handle) : ESP_OK;
    nvs_close(handle);
    if (!erased || commit_error != ESP_OK) {
        ESP_LOGE(TAG, "Cannot reset isolated Home hardware-test layout: erase=%s commit=%s",
                 esp_err_to_name(erase_error), esp_err_to_name(commit_error));
        return false;
    }
    g_test_layout_reset = true;
    ESP_LOGW(TAG, "Reset isolated Home hardware-test layout for this boot");
    return true;
}
#endif

bool ValidatePersistedRegisteredWidgets(const HomeLayoutDocument& doc,
                                        const PhoneWidgetRegistry& widget_registry) {
    std::unordered_map<std::string, size_t> instance_counts;
    for (const auto& page : doc.pages) {
        for (const auto& entry : page.entries) {
            if (entry.type != HomeLayoutItemType::kWidget) {
                continue;
            }
            const size_t count = ++instance_counts[entry.id];
            const PhoneWidgetDescriptor* desc = widget_registry.FindDescriptor(entry.id);
            if (desc == nullptr) {
                continue;
            }
            PhoneWidgetSpan span = PhoneWidgetSpan::k1x1;
            if (!HomeWidgetSpanFromDimensions(entry.width, entry.height, span)) {
                return false;
            }
            if ((desc->supported_spans() & static_cast<uint8_t>(span)) == 0u) {
                return false;
            }
            if (!widget_registry.ValidateWidgetParam(entry.id, entry.param)) {
                return false;
            }
            if (count > static_cast<size_t>(desc->max_instances())) {
                return false;
            }
        }
    }
    return true;
}

bool IsLossless1DDocument(const HomeLayoutDocument& doc) {
    const std::optional<HomeLayoutDocument> roundtripped =
        HomeLayoutToDocument(DocumentToHomeLayout(doc));
    return roundtripped.has_value() && SamePersistedHomeLayoutDocument(*roundtripped, doc);
}

HomeLayoutDocumentSaveResult SaveDocFailure(HomeLayoutSaveStatus status) {
    HomeLayoutDocumentSaveResult result;
    result.status = status;
    return result;
}

HomeLayoutSaveResult Save1DFailure(HomeLayoutSaveStatus status) {
    HomeLayoutSaveResult result;
    result.status = status;
    return result;
}

}  // namespace

bool HomeLayoutSaveLocksEditing(HomeLayoutSaveStatus status) {
    switch (status) {
        case HomeLayoutSaveStatus::kNotLoaded:
        case HomeLayoutSaveStatus::kReadOnly:
        case HomeLayoutSaveStatus::kResetNotAllowed:
        case HomeLayoutSaveStatus::kConflict:
        case HomeLayoutSaveStatus::kCompareError:
        case HomeLayoutSaveStatus::kStaleRevision:
        case HomeLayoutSaveStatus::kRevisionOverflow:
        case HomeLayoutSaveStatus::kWriteError:
        case HomeLayoutSaveStatus::kWriteUncertain:
        case HomeLayoutSaveStatus::kCommitError:
            return true;
        case HomeLayoutSaveStatus::kSaved:
        case HomeLayoutSaveStatus::kInvalidModel:
        case HomeLayoutSaveStatus::kTooLarge:
        case HomeLayoutSaveStatus::kEncodeError:
            return false;
    }
    return true;
}

void HomeLayoutStore::RecomputePermissions() {
    if (!loaded_ || session_frozen_) {
        permission_tier_ = session_frozen_ ? HomeLayoutPermissionTier::kP1Frozen
                                           : HomeLayoutPermissionTier::kP2ProtectedReadOnly;
        write_allowed_ = false;
        reset_allowed_ = false;
        return;
    }
    if (non_resettable_fault_) {
        permission_tier_ = HomeLayoutPermissionTier::kP2ProtectedReadOnly;
        write_allowed_ = false;
        reset_allowed_ = false;
        return;
    }
    if (missing_default_over_budget_) {
        permission_tier_ = HomeLayoutPermissionTier::kP3DefaultOverBudget;
        write_allowed_ = false;
        reset_allowed_ = false;
        return;
    }
    if (deterministic_corrupt_) {
        permission_tier_ = HomeLayoutPermissionTier::kP4DeterministicCorrupt;
        write_allowed_ = false;
        reset_allowed_ = true;
        return;
    }
    if (has_editable_source_ &&
        (current_revision_ == std::numeric_limits<uint32_t>::max() || reconciled_over_budget_)) {
        permission_tier_ = HomeLayoutPermissionTier::kP5ExhaustedOrOverBudget;
        write_allowed_ = false;
        reset_allowed_ = true;
        return;
    }
    if (source_state_ == SourceState::kMissing && has_editable_source_) {
        permission_tier_ = HomeLayoutPermissionTier::kP6MissingEditable;
        write_allowed_ = true;
        reset_allowed_ = true;
        return;
    }
    if (source_state_ == SourceState::kValue && has_editable_source_) {
        permission_tier_ = HomeLayoutPermissionTier::kP7LoadedEditable;
        write_allowed_ = true;
        reset_allowed_ = true;
        return;
    }

    permission_tier_ = HomeLayoutPermissionTier::kP2ProtectedReadOnly;
    write_allowed_ = false;
    reset_allowed_ = false;
}

void HomeLayoutStore::FreezeWrites() {
    session_frozen_ = true;
    RecomputePermissions();
}

HomeLayoutDocumentLoadResult HomeLayoutStore::LoadDocument(
    const std::vector<std::string>& visible_app_ids,
    const PhoneWidgetRegistry& widget_registry,
    const std::vector<HomeAppIdMigration>& migrations) {
    std::lock_guard<std::mutex> lock(g_store_mutex);
    return LoadDocumentLocked(visible_app_ids, widget_registry, migrations, false);
}

HomeLayoutDocumentLoadResult HomeLayoutStore::LoadDocumentLocked(
    const std::vector<std::string>& visible_app_ids,
    const PhoneWidgetRegistry& widget_registry,
    const std::vector<HomeAppIdMigration>& migrations,
    bool compact_1d_mode) {
    loaded_ = true;
    session_frozen_ = false;
    non_resettable_fault_ = false;
    missing_default_over_budget_ = false;
    deterministic_corrupt_ = false;
    reconciled_over_budget_ = false;
    has_editable_source_ = false;
    lossless_1d_ = false;
    source_state_ = SourceState::kError;
    source_encoded_.clear();
    current_revision_ = 0;
    widget_registry_ = &widget_registry;
    RecomputePermissions();

#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    uint32_t observed_source_version = 0;
    try {
#endif
        auto make_fallback = [&](HomeLayoutLoadStatus status, uint32_t source_version = 0) {
            HomeLayoutDocumentLoadResult result;
            result.status = status;
            result.document = MakeDefaultHomeLayoutDocument(visible_app_ids, widget_registry);
            result.source_version = source_version;
            result.write_allowed = write_allowed_;
            result.reset_allowed = reset_allowed_;
            result.permission_tier = permission_tier_;
            return result;
        };

#if RODAKOS_HOME_HARDWARE_TEST_POPULATION
        if (!ResetHardwareTestLayoutOnce()) {
            source_state_ = SourceState::kError;
            non_resettable_fault_ = true;
            RecomputePermissions();
            return make_fallback(HomeLayoutLoadStatus::kStorageError);
        }
        ESP_LOGW(TAG, "Using isolated Home hardware-test layout namespace");
#endif

        Settings settings(kNamespace, false);
        std::string encoded;
        const SettingsStringReadStatus read_status =
            settings.ReadString(kLayoutKey, encoded, kHomeLayoutMaxJsonBytes);
        if (read_status == SettingsStringReadStatus::kNotFound) {
            source_state_ = SourceState::kMissing;
            HomeLayoutDocument default_doc =
                MakeDefaultHomeLayoutDocument(visible_app_ids, widget_registry);
            lossless_1d_ = IsLossless1DDocument(default_doc);
            if (!FitsSustainableBudget(default_doc)) {
                missing_default_over_budget_ = true;
                RecomputePermissions();
                ESP_LOGE(TAG, "Default Home layout exceeds sustainable %u-byte budget; read-only",
                         static_cast<unsigned>(kHomeLayoutMaxJsonBytes));
            } else {
                has_editable_source_ = true;
                current_revision_ = 0;
                RecomputePermissions();
                ESP_LOGI(TAG, "No saved Home layout; using default Bento layout");
            }
            HomeLayoutDocumentLoadResult result;
            result.status = HomeLayoutLoadStatus::kMissing;
            result.document = std::move(default_doc);
            result.write_allowed = write_allowed_;
            result.reset_allowed = reset_allowed_;
            result.permission_tier = permission_tier_;
            return result;
        }
        if (read_status == SettingsStringReadStatus::kTooLarge) {
            source_state_ = SourceState::kTooLarge;
            non_resettable_fault_ = true;
            RecomputePermissions();
            ESP_LOGE(TAG, "Saved Home layout exceeds %u bytes; preserving it read-only",
                     static_cast<unsigned>(kHomeLayoutMaxJsonBytes));
            return make_fallback(HomeLayoutLoadStatus::kTooLarge);
        }
        if (read_status == SettingsStringReadStatus::kTypeMismatch) {
            source_state_ = SourceState::kTypeMismatch;
            non_resettable_fault_ = true;
            RecomputePermissions();
            ESP_LOGE(TAG, "Saved Home layout has the wrong NVS type; preserving it read-only");
            return make_fallback(HomeLayoutLoadStatus::kCorrupt);
        }
        if (read_status != SettingsStringReadStatus::kOk) {
            source_state_ = SourceState::kError;
            non_resettable_fault_ = true;
            RecomputePermissions();
            ESP_LOGE(TAG, "Cannot read saved Home layout; disabling writes for this session");
            return make_fallback(HomeLayoutLoadStatus::kStorageError);
        }

        source_state_ = SourceState::kValue;
        source_encoded_ = encoded;

        HomeLayoutDocumentDecodeResult decoded = DecodeHomeLayoutDocument(encoded);
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
        observed_source_version = decoded.source_version;
#endif
        if (decoded.status == HomeLayoutDecodeStatus::kUnsupportedVersion) {
            non_resettable_fault_ = true;
            RecomputePermissions();
            ESP_LOGW(TAG,
                     "Home layout schema v%u is newer or unsupported; preserving it read-only",
                     static_cast<unsigned>(decoded.source_version));
            return make_fallback(HomeLayoutLoadStatus::kUnsupportedVersion,
                                 decoded.source_version);
        }
        if (decoded.status == HomeLayoutDecodeStatus::kTooLarge) {
            non_resettable_fault_ = true;
            RecomputePermissions();
            return make_fallback(HomeLayoutLoadStatus::kTooLarge, decoded.source_version);
        }
        if (decoded.status == HomeLayoutDecodeStatus::kUnsafeToDecode) {
            non_resettable_fault_ = true;
            RecomputePermissions();
            ESP_LOGE(TAG, "Saved Home layout root version cannot be safely confirmed; read-only");
            return make_fallback(HomeLayoutLoadStatus::kUnsafeToDecode, decoded.source_version);
        }
        if (decoded.status == HomeLayoutDecodeStatus::kResourceError) {
            non_resettable_fault_ = true;
            RecomputePermissions();
            ESP_LOGE(TAG,
                     "Out of memory while decoding saved Home layout; preserving it read-only");
            return make_fallback(HomeLayoutLoadStatus::kResourceError, decoded.source_version);
        }
        if (decoded.status != HomeLayoutDecodeStatus::kOk) {
            deterministic_corrupt_ = true;
            RecomputePermissions();
            ESP_LOGE(TAG, "Saved Home layout is malformed; explicit reset is required");
            return make_fallback(HomeLayoutLoadStatus::kCorrupt, decoded.source_version);
        }

        if (decoded.source_version == kHomeLayoutSchemaVersionV2 &&
            !ValidatePersistedRegisteredWidgets(decoded.document, widget_registry)) {
            deterministic_corrupt_ = true;
            RecomputePermissions();
            ESP_LOGE(TAG,
                     "Saved Home layout widget metadata is malformed; explicit reset is required");
            return make_fallback(HomeLayoutLoadStatus::kCorrupt, decoded.source_version);
        }

        const bool source_lossless_1d =
            decoded.source_version == kHomeLayoutSchemaVersionV1 ||
            IsLossless1DDocument(decoded.document);

        HomeDocumentReconcileResult reconciled =
            decoded.source_version == kHomeLayoutSchemaVersionV1
                ? ReconcileHomeLayoutFromV1(decoded.v1_layout, visible_app_ids, widget_registry,
                                            migrations)
                : (compact_1d_mode && source_lossless_1d
                       ? ReconcileHomeLayoutFromV1(DocumentToHomeLayout(decoded.document),
                                                   visible_app_ids, widget_registry, migrations)
                       : ReconcileHomeLayoutDocument(decoded.document, visible_app_ids,
                                                     widget_registry, migrations));

        lossless_1d_ = source_lossless_1d && IsLossless1DDocument(reconciled.document);
        current_revision_ = reconciled.document.revision;
        reconciled_over_budget_ = reconciled.reconciled_over_budget;

        if (compact_1d_mode && decoded.source_version == kHomeLayoutSchemaVersionV2 &&
            !lossless_1d_) {
            non_resettable_fault_ = true;
            has_editable_source_ = false;
            RecomputePermissions();
            ESP_LOGW(TAG,
                     "Saved Home layout v2 uses Bento widgets or 2D coordinates; preserving "
                     "read-only under 1D compatibility bridge");
        } else {
            has_editable_source_ = true;
            RecomputePermissions();
            ESP_LOGI(TAG, "Loaded Home layout v%u revision %u%s%s",
                     static_cast<unsigned>(decoded.source_version),
                     static_cast<unsigned>(reconciled.document.revision),
                     reconciled.changed ? " with in-memory Registry reconciliation" : "",
                     reconciled_over_budget_ ? " (over sustainable budget; read-only)" : "");
        }

        HomeLayoutDocumentLoadResult result;
        result.status = HomeLayoutLoadStatus::kLoaded;
        result.document = std::move(reconciled.document);
        result.ephemeral_overflow_apps = std::move(reconciled.ephemeral_overflow_apps);
        result.source_version = decoded.source_version;
        result.reconciled = reconciled.changed;
        result.prepended_default_widgets = reconciled.prepended_default_widgets;
        result.reconciled_over_budget = reconciled.reconciled_over_budget;
        result.write_allowed = write_allowed_;
        result.reset_allowed = reset_allowed_;
        result.permission_tier = permission_tier_;
        return result;
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    } catch (const std::bad_alloc&) {
        non_resettable_fault_ = true;
        missing_default_over_budget_ = false;
        deterministic_corrupt_ = false;
        reconciled_over_budget_ = false;
        has_editable_source_ = false;
        lossless_1d_ = false;
        RecomputePermissions();
        ESP_LOGE(TAG, "Out of memory while loading saved Home layout; preserving it read-only");

        HomeLayoutDocumentLoadResult result;
        result.status = HomeLayoutLoadStatus::kResourceError;
        result.source_version = observed_source_version;
        result.write_allowed = write_allowed_;
        result.reset_allowed = reset_allowed_;
        result.permission_tier = permission_tier_;
        try {
            result.document = MakeDefaultHomeLayoutDocument(visible_app_ids, widget_registry);
        } catch (const std::bad_alloc&) {
            result.document = HomeLayoutDocument{};
        }
        return result;
    }
#endif
}

HomeLayoutLoadResult HomeLayoutStore::Load(
    const std::vector<std::string>& visible_app_ids,
    const std::vector<HomeAppIdMigration>& migrations) {
    std::lock_guard<std::mutex> lock(g_store_mutex);
    HomeLayoutDocumentLoadResult doc_res =
        LoadDocumentLocked(visible_app_ids, EmptyWidgetRegistry(), migrations, true);

    HomeLayoutLoadResult res;
    res.status = doc_res.status;
    res.source_version = doc_res.source_version;
    res.reconciled = doc_res.reconciled;
    res.write_allowed = doc_res.write_allowed;
    res.reset_allowed = doc_res.reset_allowed;
    res.permission_tier = doc_res.permission_tier;

#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    try {
#endif
        res.layout = DocumentToHomeLayout(doc_res.document);
        for (const auto& eph_app : doc_res.ephemeral_overflow_apps) {
            res.layout.items.push_back(HomeLayoutItem::App(eph_app));
        }
        return res;
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    } catch (const std::bad_alloc&) {
        non_resettable_fault_ = true;
        missing_default_over_budget_ = false;
        deterministic_corrupt_ = false;
        reconciled_over_budget_ = false;
        has_editable_source_ = false;
        lossless_1d_ = false;
        RecomputePermissions();

        res.layout = HomeLayout{};
        res.status = HomeLayoutLoadStatus::kResourceError;
        res.reconciled = false;
        res.write_allowed = write_allowed_;
        res.reset_allowed = reset_allowed_;
        res.permission_tier = permission_tier_;
        return res;
    }
#endif
}

HomeLayoutDocumentSaveResult HomeLayoutStore::SaveDocument(const HomeLayoutDocument& candidate) {
    std::lock_guard<std::mutex> lock(g_store_mutex);
    if (!loaded_) {
        return SaveDocFailure(HomeLayoutSaveStatus::kNotLoaded);
    }
    const bool p5_revision_exhausted =
        permission_tier_ == HomeLayoutPermissionTier::kP5ExhaustedOrOverBudget &&
        current_revision_ == std::numeric_limits<uint32_t>::max();
    if (!write_allowed_ && !p5_revision_exhausted) {
        return SaveDocFailure(HomeLayoutSaveStatus::kReadOnly);
    }

    // CAS check MUST run before revision, validity, or sustainable-budget checks.
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    try {
#endif
        const SourceCheckResult source_check = CheckSource();
        if (source_check != SourceCheckResult::kUnchanged) {
            FreezeWrites();
            return SaveDocFailure(source_check == SourceCheckResult::kError
                                      ? HomeLayoutSaveStatus::kCompareError
                                      : HomeLayoutSaveStatus::kConflict);
        }
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    } catch (const std::bad_alloc&) {
        return SaveDocFailure(HomeLayoutSaveStatus::kEncodeError);
    }
#endif

    if (candidate.revision != current_revision_) {
        return SaveDocFailure(HomeLayoutSaveStatus::kStaleRevision);
    }
    if (candidate.revision == std::numeric_limits<uint32_t>::max()) {
        return SaveDocFailure(HomeLayoutSaveStatus::kRevisionOverflow);
    }

    return PersistDocument(candidate, candidate.revision + 1u, nullptr);
}

HomeLayoutSaveResult HomeLayoutStore::Save(const HomeLayout& candidate) {
    std::lock_guard<std::mutex> lock(g_store_mutex);
    if (!loaded_) {
        return Save1DFailure(HomeLayoutSaveStatus::kNotLoaded);
    }
    if (!lossless_1d_) {
        return Save1DFailure(HomeLayoutSaveStatus::kReadOnly);
    }
    const bool p5_revision_exhausted =
        permission_tier_ == HomeLayoutPermissionTier::kP5ExhaustedOrOverBudget &&
        current_revision_ == std::numeric_limits<uint32_t>::max();
    if (!write_allowed_ && !p5_revision_exhausted) {
        return Save1DFailure(HomeLayoutSaveStatus::kReadOnly);
    }

    std::optional<HomeLayoutDocument> doc;
    // CAS check MUST run before revision, validity, or sustainable-budget checks.
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    try {
#endif
        const SourceCheckResult source_check = CheckSource();
        if (source_check != SourceCheckResult::kUnchanged) {
            FreezeWrites();
            return Save1DFailure(source_check == SourceCheckResult::kError
                                     ? HomeLayoutSaveStatus::kCompareError
                                     : HomeLayoutSaveStatus::kConflict);
        }

        if (candidate.revision != current_revision_) {
            return Save1DFailure(HomeLayoutSaveStatus::kStaleRevision);
        }
        if (candidate.revision == std::numeric_limits<uint32_t>::max()) {
            return Save1DFailure(HomeLayoutSaveStatus::kRevisionOverflow);
        }

        doc = HomeLayoutToDocument(candidate);
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    } catch (const std::bad_alloc&) {
        return Save1DFailure(HomeLayoutSaveStatus::kEncodeError);
    }
#endif

    if (!doc.has_value()) {
        return Save1DFailure(HomeLayoutSaveStatus::kInvalidModel);
    }

    HomeLayout prepared_1d;
    HomeLayoutDocumentSaveResult doc_res =
        PersistDocument(*doc, candidate.revision + 1u, &prepared_1d);
    HomeLayoutSaveResult res;
    res.status = doc_res.status;
    if (doc_res.status == HomeLayoutSaveStatus::kSaved) {
        res.layout = std::move(prepared_1d);
    }
    return res;
}

HomeLayoutDocumentSaveResult HomeLayoutStore::ResetDocument(
    const HomeLayoutDocument& replacement) {
    std::lock_guard<std::mutex> lock(g_store_mutex);
    if (!loaded_) {
        return SaveDocFailure(HomeLayoutSaveStatus::kNotLoaded);
    }
    if (!reset_allowed_) {
        return SaveDocFailure(HomeLayoutSaveStatus::kResetNotAllowed);
    }

    // CAS check MUST run before revision, validity, or sustainable-budget checks.
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    try {
#endif
        const SourceCheckResult source_check = CheckSource();
        if (source_check != SourceCheckResult::kUnchanged) {
            FreezeWrites();
            return SaveDocFailure(source_check == SourceCheckResult::kError
                                      ? HomeLayoutSaveStatus::kCompareError
                                      : HomeLayoutSaveStatus::kConflict);
        }
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    } catch (const std::bad_alloc&) {
        return SaveDocFailure(HomeLayoutSaveStatus::kEncodeError);
    }
#endif

    if (replacement.revision != 0u) {
        return SaveDocFailure(HomeLayoutSaveStatus::kStaleRevision);
    }

    const uint32_t next_revision =
        permission_tier_ == HomeLayoutPermissionTier::kP4DeterministicCorrupt
            ? 1u
            : (current_revision_ == std::numeric_limits<uint32_t>::max()
                   ? 0u
                   : current_revision_ + 1u);
    return PersistDocument(replacement, next_revision, nullptr);
}

HomeLayoutSaveResult HomeLayoutStore::Reset(const HomeLayout& replacement) {
    std::lock_guard<std::mutex> lock(g_store_mutex);
    if (!loaded_) {
        return Save1DFailure(HomeLayoutSaveStatus::kNotLoaded);
    }
    if (!reset_allowed_) {
        return Save1DFailure(HomeLayoutSaveStatus::kResetNotAllowed);
    }
    if (!lossless_1d_ && source_state_ == SourceState::kValue && !deterministic_corrupt_) {
        return Save1DFailure(HomeLayoutSaveStatus::kResetNotAllowed);
    }

    std::optional<HomeLayoutDocument> doc;
    // CAS check MUST run before revision, validity, or sustainable-budget checks.
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    try {
#endif
        const SourceCheckResult source_check = CheckSource();
        if (source_check != SourceCheckResult::kUnchanged) {
            FreezeWrites();
            return Save1DFailure(source_check == SourceCheckResult::kError
                                     ? HomeLayoutSaveStatus::kCompareError
                                     : HomeLayoutSaveStatus::kConflict);
        }

        if (replacement.revision != 0u) {
            return Save1DFailure(HomeLayoutSaveStatus::kStaleRevision);
        }

        doc = HomeLayoutToDocument(replacement);
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    } catch (const std::bad_alloc&) {
        return Save1DFailure(HomeLayoutSaveStatus::kEncodeError);
    }
#endif

    if (!doc.has_value()) {
        return Save1DFailure(HomeLayoutSaveStatus::kInvalidModel);
    }

    const uint32_t next_revision =
        permission_tier_ == HomeLayoutPermissionTier::kP4DeterministicCorrupt
            ? 1u
            : (current_revision_ == std::numeric_limits<uint32_t>::max()
                   ? 0u
                   : current_revision_ + 1u);
    HomeLayout prepared_1d;
    HomeLayoutDocumentSaveResult doc_res = PersistDocument(*doc, next_revision, &prepared_1d);
    HomeLayoutSaveResult res;
    res.status = doc_res.status;
    if (doc_res.status == HomeLayoutSaveStatus::kSaved) {
        res.layout = std::move(prepared_1d);
    }
    return res;
}

HomeLayoutStore::SourceCheckResult HomeLayoutStore::CheckSource() const {
    Settings settings(kNamespace, false);
    std::string current;
    const SettingsStringReadStatus status =
        settings.ReadString(kLayoutKey, current, kHomeLayoutMaxJsonBytes);
    if (status == SettingsStringReadStatus::kError) {
        return SourceCheckResult::kError;
    }
    switch (source_state_) {
        case SourceState::kMissing:
            return status == SettingsStringReadStatus::kNotFound
                       ? SourceCheckResult::kUnchanged
                       : SourceCheckResult::kChanged;
        case SourceState::kValue:
            return status == SettingsStringReadStatus::kOk && current == source_encoded_
                       ? SourceCheckResult::kUnchanged
                       : SourceCheckResult::kChanged;
        case SourceState::kTypeMismatch:
            return SourceCheckResult::kError;
        case SourceState::kTooLarge:
            return status == SettingsStringReadStatus::kTooLarge
                       ? SourceCheckResult::kUnchanged
                       : SourceCheckResult::kChanged;
        case SourceState::kError:
            return SourceCheckResult::kError;
    }
    return SourceCheckResult::kError;
}

HomeLayoutDocumentSaveResult HomeLayoutStore::PersistDocument(
    const HomeLayoutDocument& candidate,
    uint32_t next_revision,
    HomeLayout* out_1d_layout) {
    if (candidate.version != kHomeLayoutSchemaVersionV2) {
        return SaveDocFailure(HomeLayoutSaveStatus::kInvalidModel);
    }

    HomeLayoutDocument next;
    HomeLayout prepared_1d;
    HomeLayoutEncodeResult encoded;
    bool next_lossless_1d = false;

#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    try {
#endif
        next = candidate;
        next.revision = next_revision;

        if (ValidateHomeLayoutDocument(next, widget_registry_) !=
            HomeLayoutValidationStatus::kOk) {
            return SaveDocFailure(HomeLayoutSaveStatus::kInvalidModel);
        }
        if (!FitsSustainableBudget(next)) {
            return SaveDocFailure(HomeLayoutSaveStatus::kTooLarge);
        }
        if (widget_registry_ != nullptr) {
            for (auto& page : next.pages) {
                for (auto& entry : page.entries) {
                    if (entry.type == HomeLayoutItemType::kWidget) {
                        entry.availability = widget_registry_->IsAvailableOnTarget(entry.id)
                                                 ? HomeWidgetAvailability::kAvailable
                                                 : HomeWidgetAvailability::kUnavailable;
                    }
                }
            }
        }

        next_lossless_1d = IsLossless1DDocument(next);
        if (out_1d_layout != nullptr) {
            prepared_1d = DocumentToHomeLayout(next);
        }

        encoded = EncodeHomeLayoutDocument(next);
        if (encoded.status == HomeLayoutEncodeStatus::kTooLarge) {
            return SaveDocFailure(HomeLayoutSaveStatus::kTooLarge);
        }
        if (encoded.status == HomeLayoutEncodeStatus::kInvalidModel) {
            return SaveDocFailure(HomeLayoutSaveStatus::kInvalidModel);
        }
        if (encoded.status != HomeLayoutEncodeStatus::kOk) {
            return SaveDocFailure(HomeLayoutSaveStatus::kEncodeError);
        }
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    } catch (const std::bad_alloc&) {
        return SaveDocFailure(HomeLayoutSaveStatus::kEncodeError);
    }
#endif

#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    bool write_started = false;
    try {
#endif
        Settings settings(kNamespace, true);
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
        write_started = true;
#endif
        const SettingsStringWriteStatus write_status =
            settings.WriteString(kLayoutKey, encoded.json);
        if (write_status != SettingsStringWriteStatus::kOk) {
            ESP_LOGE(TAG, "Failed to stage Home layout revision %u",
                     static_cast<unsigned>(next.revision));
            FreezeWrites();
            return SaveDocFailure(write_status == SettingsStringWriteStatus::kRemoveFailed
                                      ? HomeLayoutSaveStatus::kWriteUncertain
                                      : HomeLayoutSaveStatus::kWriteError);
        }
        if (!settings.Commit()) {
            ESP_LOGE(TAG, "Failed to commit Home layout revision %u",
                     static_cast<unsigned>(next.revision));
            FreezeWrites();
            return SaveDocFailure(HomeLayoutSaveStatus::kCommitError);
        }
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    } catch (const std::bad_alloc&) {
        if (!write_started) {
            return SaveDocFailure(HomeLayoutSaveStatus::kEncodeError);
        }
        FreezeWrites();
        return SaveDocFailure(HomeLayoutSaveStatus::kWriteUncertain);
    }
#endif

    source_state_ = SourceState::kValue;
    source_encoded_ = std::move(encoded.json);
    current_revision_ = next.revision;
    lossless_1d_ = next_lossless_1d;
    deterministic_corrupt_ = false;
    reconciled_over_budget_ = false;
    missing_default_over_budget_ = false;
    non_resettable_fault_ = false;
    has_editable_source_ = true;
    RecomputePermissions();

    if (out_1d_layout != nullptr) {
        *out_1d_layout = std::move(prepared_1d);
    }

    ESP_LOGI(TAG, "Saved Home layout v2 revision %u", static_cast<unsigned>(next.revision));
    HomeLayoutDocumentSaveResult result;
    result.status = HomeLayoutSaveStatus::kSaved;
    result.document = std::move(next);
    return result;
}

}  // namespace rodakos
