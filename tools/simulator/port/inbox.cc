#include "sim_board.h"
#include "phone_os/inbox_service.h"
#include "phone_os/phone_services.h"

#include <ctime>

namespace rodakos {
InboxService::InboxService(DeviceCloudConfigService& cloud) : cloud_(cloud) {
    const auto now = std::time(nullptr);
    model_.SetBound(true);
    model_.SetOnline(true);
    InboxSnapshot data;
    data.inbox_revision = 1;
    data.unread_count = 2;
    data.items = {
        {.notice_id = "intro", .title = "欢迎使用 RodakOS", .summary = "试试下拉控制中心",
         .body = "从屏幕顶部向下滑动，打开控制中心。按 BOOT 键返回桌面。",
         .created_at = now - 60, .unread = true, .revision = 1},
        {.notice_id = "photo", .kind = InboxKind::kTodo, .title = "拍一张照片",
         .summary = "在相册中查看照片", .body = "打开相机拍照，再到相册中查看。",
         .created_at = now - 600, .unread = true, .revision = 1,
         .task_id = "demo", .occurrence_id = "1", .due_at = now + 600},
    };
    model_.ApplySnapshot(std::move(data), now);
}
InboxService::~InboxService() = default;
InboxSummary InboxService::GetInboxSummary() { return model_.Summary(); }
InboxView InboxService::GetView() { return model_.View(); }
uint32_t InboxService::view_revision() { return model_.revision(); }
void InboxService::MarkRead(const std::string& id) { model_.MarkReadLocally(id); }
void InboxService::RequestSync() { model_.SetOnline(true); }

namespace {
bool Apply(InboxModel& model, const std::string& id, uint32_t minutes) {
    const auto* found = model.Find(id);
    if (!found) return false;
    auto item = *found;
    const auto kind = minutes == 0 ? InboxActionKind::kComplete : InboxActionKind::kSnooze;
    if (!model.BeginAction(id, kind, minutes, "local-" + std::to_string(model.revision()))) return false;
    item.unread = false;
    ++item.revision;
    item.todo_state = minutes ? InboxTodoState::kSnoozed : InboxTodoState::kDone;
    if (minutes) item.snoozed_until = std::time(nullptr) + minutes * 60;
    model.FinishAction(id, {InboxActionOutcome::kApplied, model.inbox_revision() + 1, item});
    return true;
}
}  // namespace

bool InboxService::Complete(const std::string& id) { return Apply(model_, id, 0); }
bool InboxService::Snooze(const std::string& id, uint32_t minutes) { return Apply(model_, id, minutes); }
bool InboxService::Retry(const std::string&) { return false; }
}  // namespace rodakos

void simulator::MountInbox(Devices& devices) {
    auto& services = devices.services;
    auto& inbox = devices.Make<rodakos::InboxService>(*services.device_cloud());
    services.SetInbox(&inbox);
    services.SetInboxSummary(&inbox);
}
