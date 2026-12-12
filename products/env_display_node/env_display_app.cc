#include "env_display_app.h"

#include <cmath>
#include <string_view>
#include <utility>

namespace rodak::env_display {
namespace {

constexpr double kMinAlertThresholdC = -20.0;
constexpr double kMaxAlertThresholdC = 85.0;
constexpr int64_t kMinBacklightPercent = 5;
constexpr int64_t kMaxBacklightPercent = 100;

void RecomputeAlarmAndPublishView(EnvDisplayAppState& app) {
    app.high_temp_alarm =
        app.has_sample && !app.sensor_error && (app.temperature_c >= app.alert_threshold_c);
    app.view_mailbox.Publish(EnvDisplayViewSnapshot{
        .has_sample = app.has_sample,
        .sensor_error = app.sensor_error,
        .cloud_connected = app.cloud_connected,
        .high_temp_alarm = app.high_temp_alarm,
        .fahrenheit = app.use_fahrenheit,
        .backlight_percent = app.backlight_percent,
        .temperature_c = app.temperature_c,
        .humidity_rh = app.humidity_rh,
        .alert_threshold_c = app.alert_threshold_c,
        .sample_sequence = app.sample_sequence,
    });
}

void OnSystemReady(AppCtx& ctx) {
    auto& app = ctx.State<EnvDisplayAppState>();
    app.ready = true;
    app.cloud_connected = ctx.IsCloudConnected();
    RecomputeAlarmAndPublishView(app);
}

CmdResult HandleEnvStatus(AppCtx& ctx, JsonValueView, CommandReply& reply, DeferredReply&) {
    auto& app = ctx.State<EnvDisplayAppState>();
    reply.AddBool("has_sample", app.has_sample);
    reply.AddBool("sensor_error", app.sensor_error);
    reply.AddBool("high_temp_alarm", app.high_temp_alarm);
    reply.AddString("temp_unit", app.use_fahrenheit ? "F" : "C");
    reply.AddInt("backlight_percent", app.backlight_percent);
    reply.AddNumber("temp_alert_threshold_c", app.alert_threshold_c);
    reply.AddInt("sample_seq", static_cast<int64_t>(app.sample_sequence));
    if (app.has_sample && !app.sensor_error) {
        reply.AddNumber("temperature_c", app.temperature_c);
        reply.AddNumber("display_temp", CelsiusToDisplayValue(app.temperature_c, app.use_fahrenheit));
        reply.AddNumber("humidity_rh", app.humidity_rh);
    }
    return CmdResult::kDone;
}

CmdResult HandleSampleNow(AppCtx& ctx, JsonValueView, CommandReply& reply,
                          DeferredReply& deferred) {
    auto& app = ctx.State<EnvDisplayAppState>();
    if (app.pending_sample_reply.IsPending()) {
        reply.Fail("sample_in_progress");
        return CmdResult::kDone;
    }
    if (app.trigger_immediate_sample != nullptr &&
        !app.trigger_immediate_sample(app.sample_trigger_ctx)) {
        reply.Fail("sensor_unavailable");
        return CmdResult::kDone;
    }
    app.pending_sample_reply = std::move(deferred);
    return CmdResult::kDeferred;
}

bool ApplyAlertThreshold(AppCtx& ctx, JsonValueView desired) {
    if (!desired.IsNumber()) {
        return false;
    }
    const double threshold = desired.NumberOr();
    if (!std::isfinite(threshold) || threshold < kMinAlertThresholdC ||
        threshold > kMaxAlertThresholdC) {
        return false;
    }
    auto& app = ctx.State<EnvDisplayAppState>();
    app.alert_threshold_c = std::round(threshold * 10.0) / 10.0;
    RecomputeAlarmAndPublishView(app);
    return true;
}

void ReportAlertThreshold(AppCtx& ctx, ShadowFieldWriter& out) {
    out.SetNumber(ctx.State<EnvDisplayAppState>().alert_threshold_c);
}

bool ApplyTempUnit(AppCtx& ctx, JsonValueView desired) {
    if (!desired.IsString()) {
        return false;
    }
    const std::string_view unit = desired.StringOr();
    if (unit != "C" && unit != "F") {
        return false;
    }
    auto& app = ctx.State<EnvDisplayAppState>();
    app.use_fahrenheit = (unit == "F");
    RecomputeAlarmAndPublishView(app);
    return true;
}

void ReportTempUnit(AppCtx& ctx, ShadowFieldWriter& out) {
    out.SetString(ctx.State<EnvDisplayAppState>().use_fahrenheit ? "F" : "C");
}

bool ApplyBacklightPercent(AppCtx& ctx, JsonValueView desired) {
    if (!desired.IsNumber()) {
        return false;
    }
    const double raw = desired.NumberOr(-1.0);
    if (!std::isfinite(raw) || std::floor(raw) != raw) {
        return false;
    }
    const int64_t pct = static_cast<int64_t>(raw);
    if (pct < kMinBacklightPercent || pct > kMaxBacklightPercent) {
        return false;
    }
    auto& app = ctx.State<EnvDisplayAppState>();
    app.backlight_percent = static_cast<uint8_t>(pct);
    RecomputeAlarmAndPublishView(app);
    return true;
}

void ReportBacklightPercent(AppCtx& ctx, ShadowFieldWriter& out) {
    out.SetInt(ctx.State<EnvDisplayAppState>().backlight_percent);
}

void OnTelemetry(AppCtx& ctx, TelemetryWriter& out) {
    const auto& app = ctx.State<EnvDisplayAppState>();
    out.AddBool("high_temp_alarm", app.high_temp_alarm);
    out.AddNumber("temp_alert_threshold_c", app.alert_threshold_c);
    out.AddInt("backlight_percent", app.backlight_percent);
    out.AddInt("app_sample_seq", static_cast<int64_t>(app.sample_sequence));
}

void OnEvent(AppCtx& ctx, const Event& event) {
    auto& app = ctx.State<EnvDisplayAppState>();
    switch (event.kind) {
        case EventKind::kCloudConnected:
            app.cloud_connected = true;
            RecomputeAlarmAndPublishView(app);
            break;

        case EventKind::kCloudDisconnected:
            app.cloud_connected = false;
            RecomputeAlarmAndPublishView(app);
            break;

        case EventKind::kButton:
            // Local edge automation: BOOT single-click toggles °C / °F on the compact display and
            // echoes the updated preference to Device Shadow.
            app.use_fahrenheit = !app.use_fahrenheit;
            RecomputeAlarmAndPublishView(app);
            ctx.RequestShadowReport();
            break;

        case EventKind::kSensorUpdated: {
            // subkind == 0 reflects SensorReadStatus::kOk from SensorHubService.
            const bool sample_ok = (event.subkind == 0);
            app.sample_sequence = event.sequence;
            if (sample_ok) {
                app.has_sample = true;
                app.sensor_error = false;
                app.temperature_c = static_cast<double>(event.value_a) / 100.0;
                app.humidity_rh = static_cast<double>(event.value_b) / 100.0;
            } else {
                app.sensor_error = true;
            }
            RecomputeAlarmAndPublishView(app);

            if (app.pending_sample_reply.IsPending()) {
                if (sample_ok) {
                    const double temp_c = app.temperature_c;
                    const double hum_rh = app.humidity_rh;
                    const bool alarm = app.high_temp_alarm;
                    const uint32_t seq = app.sample_sequence;
                    app.pending_sample_reply.CompleteOk([&](JsonObjectWriter& res) {
                        res.AddNumber("temperature_c", temp_c);
                        res.AddNumber("humidity_rh", hum_rh);
                        res.AddBool("high_temp_alarm", alarm);
                        res.AddInt("sample_seq", static_cast<int64_t>(seq));
                    });
                } else {
                    app.pending_sample_reply.CompleteError("sensor_read_failed");
                }
            }
            break;
        }

        default:
            break;
    }
}

constexpr CommandDef kCommands[] = {
    {"env.status", HandleEnvStatus},
    {"env.sample_now", HandleSampleNow},
};

constexpr ShadowFieldDef kShadowFields[] = {
    {"temp_alert_threshold_c", ApplyAlertThreshold, ReportAlertThreshold},
    {"temp_unit", ApplyTempUnit, ReportTempUnit},
    {"backlight_percent", ApplyBacklightPercent, ReportBacklightPercent},
};

}  // namespace

void EnvDisplayViewMailbox::Publish(const EnvDisplayViewSnapshot& next) {
    std::lock_guard<std::mutex> lock(mutex_);
    const uint32_t rev = revision_.load(std::memory_order_relaxed) + 1;
    current_ = next;
    current_.revision = rev;
    revision_.store(rev, std::memory_order_release);
}

bool EnvDisplayViewMailbox::ReadIfChanged(uint32_t& last_seen_revision,
                                          EnvDisplayViewSnapshot& out) const {
    const uint32_t current_rev = revision_.load(std::memory_order_acquire);
    if (current_rev == 0 || current_rev == last_seen_revision) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    out = current_;
    last_seen_revision = current_.revision;
    return true;
}

EnvDisplayViewSnapshot EnvDisplayViewMailbox::Latest() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return current_;
}

double CelsiusToDisplayValue(double temp_c, bool fahrenheit) {
    const double converted = fahrenheit ? (temp_c * 9.0 / 5.0 + 32.0) : temp_c;
    return std::round(converted * 10.0) / 10.0;
}

const UserAppDescriptor kEnvDisplayAppDescriptor{
    .app_name = "env_display_node",
    .commands = kCommands,
    .shadow = kShadowFields,
    .on_system_ready = OnSystemReady,
    .on_telemetry = OnTelemetry,
    .on_event = OnEvent,
    .timer_period_ms = 0,
};

}  // namespace rodak::env_display
