#pragma once

#include "phone_os/inbox_model.h"
#include "phone_os/inbox_summary.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace rodakos {

class InboxService final : public InboxSummaryProvider {
public:
    void RequestSync() { ++sync_requests; }

    void MarkRead(const std::string& notice_id) {
        marked_read.push_back(notice_id);
        model.MarkReadLocally(notice_id);
    }

    bool Complete(const std::string& notice_id) {
        if (!accept_actions) return false;
        completed.push_back(notice_id);
        return model.BeginAction(notice_id, InboxActionKind::kComplete, 0,
                                 "op-complete-" + std::to_string(++op_seq));
    }

    bool Snooze(const std::string& notice_id, uint32_t minutes) {
        if (!accept_actions) return false;
        snoozed.emplace_back(notice_id, minutes);
        return model.BeginAction(notice_id, InboxActionKind::kSnooze, minutes,
                                 "op-snooze-" + std::to_string(++op_seq));
    }

    bool Retry(const std::string& notice_id) {
        if (!accept_actions) return false;
        retried.push_back(notice_id);
        const InboxItem* item = model.Find(notice_id);
        if (item == nullptr) return false;
        const InboxActionKind kind =
            item->op_action == "snooze" ? InboxActionKind::kSnooze : InboxActionKind::kComplete;
        return model.BeginAction(notice_id, kind, item->op_snooze_minutes, item->op_id);
    }

    InboxSummary GetInboxSummary() override { return model.Summary(); }
    InboxView GetView() { return model.View(); }
    uint32_t view_revision() { return model.revision(); }

    InboxModel model;
    bool accept_actions = true;
    uint32_t sync_requests = 0;
    uint32_t op_seq = 0;
    std::vector<std::string> marked_read;
    std::vector<std::string> completed;
    std::vector<std::pair<std::string, uint32_t>> snoozed;
    std::vector<std::string> retried;
};

}  // namespace rodakos
