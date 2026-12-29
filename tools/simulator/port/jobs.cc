#include "sim_board.h"
#include "freertos/queue.h"
#include "phone_os/task-retirement.h"

#include <array>
#include <deque>
#include <string_view>
#include <utility>

namespace {
struct Job {
    TaskFunction_t run = nullptr;
    void* context = nullptr;
};
std::deque<Job> jobs;
std::array<Job, rodakos::kTaskRetirementSlots> slots;
int worker_token;
Job music_monitor;
bool draining_jobs = false;
}  // namespace

int xTaskCreate(TaskFunction_t fn, const char* name, uint32_t, void* ctx, unsigned, TaskHandle_t* out) {
    const std::string_view id(name);
    if (out != nullptr) *out = &worker_token;
    if (id == "btn_bind") return pdPASS;
    if (id == "music_player") {
        music_monitor = {fn, ctx};
        return pdPASS;
    }
    // Only finite jobs are allowed on the browser thread. Permanent RTOS loops never return.
    if (id != "camera_capture" && id != "rec_tone" && id != "settings_sum" &&
        id != "sysinfo_sd" && id != "files_cap" && id != "usb_sd_probe" &&
        id != "cloud_refresh" && id != "cloud_unbind" && id != "web_stop" &&
        id != "factory_reset") return pdFAIL;
    jobs.push_back({fn, ctx});
    return pdPASS;
}

void simulator::ResetJobs() {
    jobs.clear();
    slots = {};
    music_monitor = {};
    SimQueues().clear();
}

void simulator::RunPendingJobs() {
    if (draining_jobs) return;
    draining_jobs = true;
    if (music_monitor.run != nullptr) PollMedia();
    while (!jobs.empty()) {
        auto pending = std::exchange(jobs, {});
        for (const auto& job : pending) job.run(job.context);
    }
    draining_jobs = false;
}

void vTaskDelay(TickType_t) {}

void sim_music_delay(TickType_t) {
    // MusicPlayerService::Deinit waits for the monitor to observe its stop flag.
    // Its periodic Refresh runs from the virtual clock, so only the final pass is needed.
    if (music_monitor.run != nullptr) {
        auto job = std::exchange(music_monitor, {});
        job.run(job.context);
    }
}

namespace rodakos {
TaskRetirementOwner::TaskRetirementOwner() = default;
TaskRetirementOwner::~TaskRetirementOwner() = default;
TaskRetirementTicket::TaskRetirementTicket(const TaskRetirementTicket& other) = default;
TaskRetirementTicket::TaskRetirementTicket(TaskRetirementTicket&& other) noexcept
    : slot_(other.slot_), generation_(std::exchange(other.generation_, 0)) {}
TaskRetirementTicket& TaskRetirementTicket::operator=(const TaskRetirementTicket& other) = default;
TaskRetirementTicket::~TaskRetirementTicket() = default;
TaskRetirementTicket& TaskRetirementTicket::operator=(TaskRetirementTicket&& other) noexcept {
    slot_ = other.slot_;
    generation_ = std::exchange(other.generation_, 0);
    return *this;
}
void TaskRetirementTicket::Reset() { generation_ = 0; }
void TaskRetirementTicket::Join() const {
    if (!*this) return;
    if (slot_ < slots.size()) TaskRetirementEntry(&slots[slot_]);
    simulator::RunPendingJobs();
}
TaskRetirementTicket ReserveTaskRetirement(TaskRetirementOwner&, TaskRetirementBody body, void* ctx) {
    for (uint32_t i = 0; i < slots.size(); ++i) {
        if (slots[i].run == nullptr) {
            slots[i] = {body, ctx};
            return {i, 1};
        }
    }
    return {};
}
void* TaskRetirementContext(const TaskRetirementTicket& ticket) { return &slots[ticket.slot_]; }
void TaskRetirementEntry(void* ctx) {
    const auto job = std::exchange(*static_cast<Job*>(ctx), {});
    if (job.run != nullptr) job.run(job.context);
}
void PublishTaskRetirement(const TaskRetirementTicket&, TaskHandle_t) {}
void CancelTaskRetirement(const TaskRetirementTicket& ticket) { slots[ticket.slot_] = {}; }
}  // namespace rodakos
