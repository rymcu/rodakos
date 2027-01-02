#pragma once

#include "apps/home/home_layout_model.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rodakos {

enum class HomeLayoutPermissionTier : uint8_t {
    kP1Frozen = 1,
    kP2ProtectedReadOnly = 2,
    kP3DefaultOverBudget = 3,
    kP4DeterministicCorrupt = 4,
    kP5ExhaustedOrOverBudget = 5,
    kP6MissingEditable = 6,
    kP7LoadedEditable = 7,
};

enum class HomeLayoutLoadStatus {
    kMissing,
    kLoaded,
    kCorrupt,
    kTooLarge,
    kUnsupportedVersion,
    kUnsafeToDecode,
    kResourceError,
    kStorageError,
};

struct HomeLayoutDocumentLoadResult {
    HomeLayoutLoadStatus status = HomeLayoutLoadStatus::kStorageError;
    HomeLayoutDocument document;
    std::vector<std::string> ephemeral_overflow_apps;
    uint32_t source_version = 0;
    bool reconciled = false;
    bool prepended_default_widgets = false;
    bool reconciled_over_budget = false;
    bool write_allowed = false;
    bool reset_allowed = false;
    HomeLayoutPermissionTier permission_tier = HomeLayoutPermissionTier::kP2ProtectedReadOnly;
};

struct HomeLayoutLoadResult {
    HomeLayoutLoadStatus status = HomeLayoutLoadStatus::kStorageError;
    HomeLayout layout;
    uint32_t source_version = 0;
    bool reconciled = false;
    bool write_allowed = false;
    bool reset_allowed = false;
    HomeLayoutPermissionTier permission_tier = HomeLayoutPermissionTier::kP2ProtectedReadOnly;
};

enum class HomeLayoutSaveStatus {
    kSaved,
    kNotLoaded,
    kReadOnly,
    kResetNotAllowed,
    kConflict,
    kCompareError,
    kStaleRevision,
    kRevisionOverflow,
    kInvalidModel,
    kTooLarge,
    kEncodeError,
    kWriteError,
    kWriteUncertain,
    kCommitError,
};

struct HomeLayoutDocumentSaveResult {
    HomeLayoutSaveStatus status = HomeLayoutSaveStatus::kNotLoaded;
    std::optional<HomeLayoutDocument> document;
};

struct HomeLayoutSaveResult {
    HomeLayoutSaveStatus status = HomeLayoutSaveStatus::kNotLoaded;
    std::optional<HomeLayout> layout;
};

bool HomeLayoutSaveLocksEditing(HomeLayoutSaveStatus status);

class HomeLayoutStore {
public:
    HomeLayoutDocumentLoadResult LoadDocument(
        const std::vector<std::string>& visible_app_ids,
        const PhoneWidgetRegistry& widget_registry,
        const std::vector<HomeAppIdMigration>& migrations = {});
    HomeLayoutDocumentLoadResult LoadDocument(
        const std::vector<std::string>& visible_app_ids,
        const PhoneWidgetRegistry&& widget_registry,
        const std::vector<HomeAppIdMigration>& migrations = {}) = delete;
    HomeLayoutDocumentSaveResult SaveDocument(const HomeLayoutDocument& candidate);
    HomeLayoutDocumentSaveResult ResetDocument(const HomeLayoutDocument& replacement);

    HomeLayoutLoadResult Load(
        const std::vector<std::string>& visible_app_ids,
        const std::vector<HomeAppIdMigration>& migrations = {});
    HomeLayoutSaveResult Save(const HomeLayout& candidate);
    HomeLayoutSaveResult Reset(const HomeLayout& replacement);

    HomeLayoutStore() = default;
    HomeLayoutStore(const HomeLayoutStore&) = delete;
    HomeLayoutStore& operator=(const HomeLayoutStore&) = delete;

    bool loaded() const { return loaded_; }
    bool write_allowed() const { return write_allowed_; }
    bool reset_allowed() const { return reset_allowed_; }
    HomeLayoutPermissionTier permission_tier() const { return permission_tier_; }

private:
    enum class SourceState {
        kMissing,
        kValue,
        kTypeMismatch,
        kTooLarge,
        kError,
    };

    enum class SourceCheckResult {
        kUnchanged,
        kChanged,
        kError,
    };

    SourceCheckResult CheckSource() const;
    HomeLayoutDocumentLoadResult LoadDocumentLocked(
        const std::vector<std::string>& visible_app_ids,
        const PhoneWidgetRegistry& widget_registry,
        const std::vector<HomeAppIdMigration>& migrations,
        bool compact_1d_mode);
    HomeLayoutDocumentSaveResult PersistDocument(const HomeLayoutDocument& candidate,
                                                 uint32_t next_revision,
                                                 HomeLayout* out_1d_layout);
    void RecomputePermissions();
    void FreezeWrites();

    bool loaded_ = false;
    bool session_frozen_ = false;
    bool non_resettable_fault_ = false;
    bool missing_default_over_budget_ = false;
    bool deterministic_corrupt_ = false;
    bool reconciled_over_budget_ = false;
    bool has_editable_source_ = false;
    bool lossless_1d_ = false;
    bool write_allowed_ = false;
    bool reset_allowed_ = false;
    HomeLayoutPermissionTier permission_tier_ = HomeLayoutPermissionTier::kP2ProtectedReadOnly;
    SourceState source_state_ = SourceState::kError;
    std::string source_encoded_;
    uint32_t current_revision_ = 0;
    const PhoneWidgetRegistry* widget_registry_ = nullptr;
};

}  // namespace rodakos
