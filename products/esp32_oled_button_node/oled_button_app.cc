#include "oled_button_app.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace rodak::oled_button {
namespace {

bool IsValidReading(double temp_c, double hum_rh) noexcept {
    return std::isfinite(temp_c) && std::isfinite(hum_rh) &&
           temp_c >= -45.0 && temp_c <= 130.0 &&
           hum_rh >= 0.0 && hum_rh <= 100.0;
}

CmdResult HandleSetPageCommand(AppCtx& ctx,
                               JsonValueView payload,
                               CommandReply& reply,
                               DeferredReply&) {
    if (!payload.IsObject() || !payload.HasField("page")) {
        reply.Fail("invalid_payload");
        return CmdResult::kDone;
    }
    const JsonValueView page_val = payload.GetField("page");
    if (!page_val.IsNumber()) {
        reply.Fail("invalid_payload");
        return CmdResult::kDone;
    }
    const int64_t requested = page_val.IntOr(-1);
    if (requested < 0 || requested >= kPageCount) {
        reply.Fail("invalid_payload");
        return CmdResult::kDone;
    }

    auto& state = ctx.State<OledButtonAppState>();
    state.active_page = static_cast<uint8_t>(requested);
    ++state.ui_revision;
    ctx.RequestShadowReport();

    reply.AddInt("active_page", state.active_page);
    return CmdResult::kDone;
}

CmdResult HandleSetNoteCommand(AppCtx& ctx,
                               JsonValueView payload,
                               CommandReply& reply,
                               DeferredReply&) {
    if (!payload.IsObject() || !payload.HasField("text")) {
        reply.Fail("invalid_payload");
        return CmdResult::kDone;
    }
    const JsonValueView text_val = payload.GetField("text");
    if (!text_val.IsString()) {
        reply.Fail("invalid_payload");
        return CmdResult::kDone;
    }
    const std::string_view note = text_val.StringOr("");
    if (note.empty()) {
        reply.Fail("invalid_payload");
        return CmdResult::kDone;
    }

    auto& state = ctx.State<OledButtonAppState>();
    SetCustomNote(state, note);
    ++state.ui_revision;
    ctx.RequestShadowReport();

    reply.AddString("custom_note", state.custom_note.data());
    return CmdResult::kDone;
}

CmdResult HandleResetCounterCommand(AppCtx& ctx,
                                    JsonValueView,
                                    CommandReply& reply,
                                    DeferredReply&) {
    auto& state = ctx.State<OledButtonAppState>();
    state.pulse_counter = 0;
    ++state.ui_revision;
    ctx.RequestShadowReport();
    ctx.RequestTelemetryPublish();

    reply.AddInt("pulse_counter", 0);
    return CmdResult::kDone;
}

CmdResult HandleGetStateCommand(AppCtx& ctx,
                                JsonValueView,
                                CommandReply& reply,
                                DeferredReply&) {
    const auto& state = ctx.State<OledButtonAppState>();
    reply.AddInt("active_page", state.active_page);
    reply.AddString("temp_unit", state.use_fahrenheit ? "F" : "C");
    reply.AddInt("pulse_counter", state.pulse_counter);
    reply.AddInt("user_single_clicks", state.user_single_clicks);
    reply.AddInt("user_double_clicks", state.user_double_clicks);
    reply.AddInt("user_long_presses", state.user_long_presses);
    reply.AddString("custom_note", state.custom_note.data());
    reply.AddBool("has_env_sample", state.has_env_sample && !state.env_sensor_error);
    if (state.has_env_sample && !state.env_sensor_error) {
        reply.AddNumber("temperature_c", state.temperature_c);
        reply.AddNumber("humidity_rh", state.humidity_rh);
    }
    return CmdResult::kDone;
}

bool ApplyOledPageShadow(AppCtx& ctx, JsonValueView desired) {
    if (!desired.IsNumber()) {
        return false;
    }
    const int64_t page = desired.IntOr(-1);
    if (page < 0 || page >= kPageCount) {
        return false;
    }
    auto& state = ctx.State<OledButtonAppState>();
    if (state.active_page != static_cast<uint8_t>(page)) {
        state.active_page = static_cast<uint8_t>(page);
        ++state.ui_revision;
    }
    return true;
}

void ReportOledPageShadow(AppCtx& ctx, ShadowFieldWriter& out) {
    out.SetInt(ctx.State<OledButtonAppState>().active_page);
}

bool ApplyTempUnitShadow(AppCtx& ctx, JsonValueView desired) {
    if (!desired.IsString()) {
        return false;
    }
    const std::string_view unit = desired.StringOr("");
    bool fahrenheit = false;
    if (unit == "F" || unit == "f" || unit == "fahrenheit") {
        fahrenheit = true;
    } else if (unit == "C" || unit == "c" || unit == "celsius") {
        fahrenheit = false;
    } else {
        return false;
    }
    auto& state = ctx.State<OledButtonAppState>();
    if (state.use_fahrenheit != fahrenheit) {
        state.use_fahrenheit = fahrenheit;
        ++state.ui_revision;
    }
    return true;
}

void ReportTempUnitShadow(AppCtx& ctx, ShadowFieldWriter& out) {
    out.SetString(ctx.State<OledButtonAppState>().use_fahrenheit ? "F" : "C");
}

bool ApplyCustomNoteShadow(AppCtx& ctx, JsonValueView desired) {
    if (!desired.IsString()) {
        return false;
    }
    const std::string_view text = desired.StringOr("");
    if (text.empty()) {
        return false;
    }
    auto& state = ctx.State<OledButtonAppState>();
    SetCustomNote(state, text);
    ++state.ui_revision;
    return true;
}

void ReportCustomNoteShadow(AppCtx& ctx, ShadowFieldWriter& out) {
    out.SetString(ctx.State<OledButtonAppState>().custom_note.data());
}

void OnSystemReady(AppCtx& ctx) {
    auto& state = ctx.State<OledButtonAppState>();
    state.cloud_connected = ctx.IsCloudConnected();
    ++state.ui_revision;
}

// Demonstrates custom peripheral data passthrough into `devices/{deviceKey}/telemetry`.
void OnTelemetry(AppCtx& ctx, TelemetryWriter& out) {
    const auto& state = ctx.State<OledButtonAppState>();
    out.AddObject("oled_node", [&](JsonObjectWriter& node) {
        node.AddInt("active_page", state.active_page);
        node.AddString("temp_unit", state.use_fahrenheit ? "F" : "C");
        node.AddInt("pulse_counter", state.pulse_counter);
        node.AddInt("user_single_clicks", state.user_single_clicks);
        node.AddInt("user_double_clicks", state.user_double_clicks);
        node.AddInt("user_long_presses", state.user_long_presses);
        node.AddString("last_action", LastButtonActionLabel(state.last_action));
        node.AddString("custom_note", state.custom_note.data());
    });
}

void OnEvent(AppCtx& ctx, const Event& event) {
    auto& state = ctx.State<OledButtonAppState>();
    switch (event.kind) {
        case EventKind::kCloudConnected:
            if (!state.cloud_connected) {
                state.cloud_connected = true;
                ++state.ui_revision;
            }
            break;
        case EventKind::kCloudDisconnected:
            if (state.cloud_connected) {
                state.cloud_connected = false;
                ++state.ui_revision;
            }
            break;
        case EventKind::kButton:
            if (event.source_id == kUserButtonSourceId) {
                if (event.subkind == kButtonSubkindSingleClick) {
                    state.active_page = static_cast<uint8_t>((state.active_page + 1u) % kPageCount);
                    ++state.user_single_clicks;
                    ++state.pulse_counter;
                    state.last_action = LastButtonAction::kUserSingleClick;
                    ++state.ui_revision;
                    ctx.RequestShadowReport();
                    ctx.RequestTelemetryPublish();
                } else if (event.subkind == kButtonSubkindDoubleClick) {
                    state.use_fahrenheit = !state.use_fahrenheit;
                    ++state.user_double_clicks;
                    state.last_action = LastButtonAction::kUserDoubleClick;
                    ++state.ui_revision;
                    ctx.RequestShadowReport();
                } else if (event.subkind == kButtonSubkindLongPress) {
                    state.pulse_counter = 0;
                    ++state.user_long_presses;
                    state.last_action = LastButtonAction::kUserLongPressReset;
                    ++state.ui_revision;
                    ctx.RequestShadowReport();
                    ctx.RequestTelemetryPublish();
                }
            } else if (event.source_id == kBootButtonSourceId &&
                       event.subkind == kButtonSubkindSingleClick) {
                ++state.boot_clicks;
                state.last_action = LastButtonAction::kBootSingleClick;
                ++state.ui_revision;
            }
            break;
        case EventKind::kSensorUpdated: {
            const auto status = static_cast<rodakos::SensorReadStatus>(event.subkind);
            const double temp_c = static_cast<double>(event.value_a) / 100.0;
            const double hum_rh = static_cast<double>(event.value_b) / 100.0;
            if (status == rodakos::SensorReadStatus::kOk && IsValidReading(temp_c, hum_rh)) {
                state.has_env_sample = true;
                state.env_sensor_error = false;
                state.temperature_c = temp_c;
                state.humidity_rh = hum_rh;
                state.sensor_i2c_addr = static_cast<uint8_t>(event.source_id & 0xFFu);
                state.sensor_sequence = event.sequence;
            } else {
                state.env_sensor_error = true;
            }
            ++state.ui_revision;
            break;
        }
        default:
            break;
    }
}

constexpr CommandDef kCommands[] = {
    {.name = "oled.set_page", .handler = HandleSetPageCommand},
    {.name = "oled.set_note", .handler = HandleSetNoteCommand},
    {.name = "oled.reset_counter", .handler = HandleResetCounterCommand},
    {.name = "oled.get_state", .handler = HandleGetStateCommand},
};

constexpr ShadowFieldDef kShadow[] = {
    {.key = "oled_page", .apply = ApplyOledPageShadow, .report = ReportOledPageShadow},
    {.key = "temp_unit", .apply = ApplyTempUnitShadow, .report = ReportTempUnitShadow},
    {.key = "custom_note", .apply = ApplyCustomNoteShadow, .report = ReportCustomNoteShadow},
};

void RenderHeader(const OledButtonAppState& state, rodakos::Ssd1306OledCanvas& canvas) noexcept {
    char page_title[16] = {};
    std::snprintf(page_title, sizeof(page_title), "RODAK %u/%u",
                  static_cast<unsigned>(state.active_page + 1u),
                  static_cast<unsigned>(kPageCount));
    canvas.DrawText(0, 1, page_title, 1);

    const std::string_view badge = state.cloud_connected ? "ONLINE" : "LOCAL";
    const int badge_w = rodakos::Ssd1306OledCanvas::MeasureTextWidth(badge, 1) + 6;
    canvas.DrawInvertedBadge(rodakos::kSsd1306Width - badge_w, 0, badge);
    canvas.DrawHLine(0, 11, rodakos::kSsd1306Width, true);
}

void RenderOverviewPage(const OledButtonAppState& state,
                        rodakos::Ssd1306OledCanvas& canvas) noexcept {
    char line[32] = {};
    if (state.has_env_sample && !state.env_sensor_error) {
        const double shown_t = ConvertCelsiusForView(state.temperature_c, state.use_fahrenheit);
        std::snprintf(line, sizeof(line), "%.1f %s",
                      shown_t, state.use_fahrenheit ? "F" : "C");
        canvas.DrawText(2, 16, line, 2);

        std::snprintf(line, sizeof(line), "RH %.1f%%  0x%02X",
                      state.humidity_rh, static_cast<unsigned>(state.sensor_i2c_addr));
        canvas.DrawText(2, 36, line, 1);
    } else {
        std::snprintf(line, sizeof(line), "CNT %lu",
                      static_cast<unsigned long>(state.pulse_counter));
        canvas.DrawText(2, 16, line, 2);
        canvas.DrawText(2, 36, "I2C ENV: STANDBY", 1);
    }

    canvas.DrawHLine(0, 49, rodakos::kSsd1306Width, true);
    canvas.DrawText(0, 54, state.custom_note.data(), 1);
}

void RenderButtonPassthroughPage(const OledButtonAppState& state,
                                 rodakos::Ssd1306OledCanvas& canvas) noexcept {
    char line[32] = {};
    std::snprintf(line, sizeof(line), "GPIO4 S:%lu D:%lu L:%lu",
                  static_cast<unsigned long>(state.user_single_clicks),
                  static_cast<unsigned long>(state.user_double_clicks),
                  static_cast<unsigned long>(state.user_long_presses));
    canvas.DrawText(0, 15, line, 1);

    std::snprintf(line, sizeof(line), "LAST: %s", LastButtonActionLabel(state.last_action));
    canvas.DrawText(0, 26, line, 1);

    const uint8_t bar_pct = static_cast<uint8_t>(
        std::min<uint32_t>(100u, (state.pulse_counter % 20u) * 5u));
    canvas.DrawProgressBar(0, 38, 92, 9, bar_pct);
    std::snprintf(line, sizeof(line), "%3u%%", static_cast<unsigned>(bar_pct));
    canvas.DrawTextRightAligned(127, 39, line, 1);

    canvas.DrawText(0, 54, "1x:PAGE 2x:UNIT LP:CLR", 1);
}

void RenderCloudNotePage(const OledButtonAppState& state,
                         rodakos::Ssd1306OledCanvas& canvas) noexcept {
    canvas.DrawText(0, 15, "CLOUD PASSTHROUGH", 1);
    canvas.DrawText(0, 27, state.custom_note.data(), 1);

    char line[32] = {};
    std::snprintf(line, sizeof(line), "UNIT:%s  BOOT:%lu",
                  state.use_fahrenheit ? "FAHR" : "CELS",
                  static_cast<unsigned long>(state.boot_clicks));
    canvas.DrawText(0, 40, line, 1);
    canvas.DrawText(0, 54, "CMD: oled.set_note", 1);
}

}  // namespace

double ConvertCelsiusForView(double celsius, bool fahrenheit) noexcept {
    return fahrenheit ? (celsius * 9.0 / 5.0 + 32.0) : celsius;
}

const char* LastButtonActionLabel(LastButtonAction action) noexcept {
    switch (action) {
        case LastButtonAction::kNone:
            return "NONE";
        case LastButtonAction::kBootSingleClick:
            return "BOOT_1X";
        case LastButtonAction::kUserSingleClick:
            return "GPIO4_1X";
        case LastButtonAction::kUserDoubleClick:
            return "GPIO4_2X";
        case LastButtonAction::kUserLongPressReset:
            return "GPIO4_RST";
    }
    return "NONE";
}

void SetCustomNote(OledButtonAppState& state, std::string_view text) noexcept {
    state.custom_note.fill('\0');
    const size_t max_len = state.custom_note.size() - 1;
    size_t out_idx = 0;
    for (char ch : text) {
        if (out_idx >= max_len) {
            break;
        }
        const unsigned char uch = static_cast<unsigned char>(ch);
        state.custom_note[out_idx++] = (uch >= 0x20u && uch <= 0x7Eu) ? ch : '?';
    }
}

void RenderOledButtonScreen(const OledButtonAppState& state,
                            rodakos::Ssd1306OledCanvas& canvas) noexcept {
    canvas.Clear(false);
    RenderHeader(state, canvas);
    switch (state.active_page % kPageCount) {
        case 0:
            RenderOverviewPage(state, canvas);
            break;
        case 1:
            RenderButtonPassthroughPage(state, canvas);
            break;
        case 2:
        default:
            RenderCloudNotePage(state, canvas);
            break;
    }
}

void RenderOledButtonScreenThunk(void* ctx, rodakos::Ssd1306OledCanvas& canvas) noexcept {
    if (ctx == nullptr) {
        return;
    }
    RenderOledButtonScreen(*static_cast<const OledButtonAppState*>(ctx), canvas);
}

const UserAppDescriptor kOledButtonAppDescriptor{
    .app_name = "esp32_oled_button_node",
    .commands = kCommands,
    .shadow = kShadow,
    .on_system_ready = OnSystemReady,
    .on_telemetry = OnTelemetry,
    .on_event = OnEvent,
    .timer_period_ms = 0,
};

}  // namespace rodak::oled_button
