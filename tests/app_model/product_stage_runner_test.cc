#include "test_framework.h"
#include "phone_os/product_stage_runner.h"

#include <string>
#include <vector>

namespace {

struct StageTrace {
    std::vector<std::string> events;
    std::vector<std::string> warnings;
    bool nvs_ok = true;
    bool board_ok = true;
    rodak::EarlyGateOutcome early_gate_outcome = rodak::EarlyGateOutcome::kContinue;
    bool display_ok = true;
    bool compose_ok = true;
    bool start_ok = true;
    bool serial_ok = true;
    bool mqtt_ok = true;
    bool post_transport_ok = true;
    bool use_health_predicate = false;
    bool health_predicate_ok = true;
    bool ota_confirm_ok = true;
    bool custom_wifi_connect = false;
    int fake_wifi_token = 42;

    void Record(const std::string& item) { events.push_back(item); }
};

rodak::ProductSystemOps MakeSystemOps(StageTrace& trace) {
    return rodak::ProductSystemOps{
        .context = &trace,
        .on_stage_enter = [](void* ctx, rodak::BootStage stage) {
            static_cast<StageTrace*>(ctx)->Record(std::string("enter:") +
                                                  rodak::BootStageName(stage));
        },
        .init_nvs_and_factory_reset = [](void* ctx) {
            auto& t = *static_cast<StageTrace*>(ctx);
            t.Record("sys:nvs_and_factory_reset");
            return t.nvs_ok;
        },
        .init_board_manager = [](void* ctx) {
            auto& t = *static_cast<StageTrace*>(ctx);
            t.Record("sys:esp_board_manager_init");
            return t.board_ok;
        },
        .default_auto_connect_wifi = [](void* ctx, void* wifi) {
            auto& t = *static_cast<StageTrace*>(ctx);
            const int token = wifi != nullptr ? *static_cast<int*>(wifi) : -1;
            t.Record("sys:wifi_auto_connect:" + std::to_string(token));
        },
        .on_boot_ready = [](void* ctx) {
            static_cast<StageTrace*>(ctx)->Record("sys:boot_ready");
        },
        .on_system_warning = [](void* ctx, const char* msg) {
            static_cast<StageTrace*>(ctx)->warnings.emplace_back(msg != nullptr ? msg : "");
        },
    };
}

}  // namespace

RODAK_TEST("rodak::Run executes all 12 boot stages in strict blueprint order and reserves MQTT before post_transport") {
    StageTrace trace;
    const rodak::ProductHooks hooks{
        .user_state = &trace,
        .early_gate = [](void* user) {
            auto& t = *static_cast<StageTrace*>(user);
            t.Record("hook:early_gate");
            return t.early_gate_outcome;
        },
        .shape_heap = [](void* user) {
            static_cast<StageTrace*>(user)->Record("hook:shape_heap");
        },
        .display = [](rodak::ProductContext& ctx) {
            auto& t = *static_cast<StageTrace*>(ctx.user_state);
            t.Record("hook:display");
            return t.display_ok;
        },
        .compose = [](rodak::ProductContext& ctx) {
            auto& t = *static_cast<StageTrace*>(ctx.user_state);
            t.Record("hook:compose");
            ctx.wifi_adapter = &t.fake_wifi_token;
            ctx.serial_provisioning_ctx = &t;
            ctx.start_serial_provisioning = [](void* raw) {
                auto& s = *static_cast<StageTrace*>(raw);
                s.Record("sys:serial_provisioning_start");
                return s.serial_ok;
            };
            ctx.mqtt_ctx = &t;
            ctx.start_mqtt = [](void* raw) {
                auto& s = *static_cast<StageTrace*>(raw);
                s.Record("sys:unified_mqtt_start");
                return s.mqtt_ok;
            };
            ctx.ota_ctx = &t;
            ctx.confirm_running_image = [](void* raw) {
                auto& s = *static_cast<StageTrace*>(raw);
                s.Record("sys:ota_confirm_running_image");
                return s.ota_confirm_ok;
            };
            if (t.use_health_predicate) {
                ctx.health_predicate_ctx = &t;
                ctx.confirm_health_predicate = [](void* raw) {
                    auto& s = *static_cast<StageTrace*>(raw);
                    s.Record("hook:confirm_health_predicate");
                    return s.health_predicate_ok;
                };
            }
            if (t.custom_wifi_connect) {
                ctx.wifi_connect_ctx = &t;
                ctx.auto_connect_wifi = [](void* raw) {
                    static_cast<StageTrace*>(raw)->Record("hook:custom_wifi_auto_connect");
                };
            }
            ctx.main_loop_ctx = &t;
            ctx.run_main_loop = [](void* raw) {
                static_cast<StageTrace*>(raw)->Record("sys:main_loop");
            };
            return t.compose_ok;
        },
        .start = [](rodak::ProductContext& ctx) {
            auto& t = *static_cast<StageTrace*>(ctx.user_state);
            t.Record("hook:start");
            return t.start_ok;
        },
        .post_transport = [](rodak::ProductContext& ctx) {
            auto& t = *static_cast<StageTrace*>(ctx.user_state);
            t.Record("hook:post_transport");
            return t.post_transport_ok;
        },
    };

    const auto ops = MakeSystemOps(trace);
    const auto outcome = rodak::Run(hooks, &ops);
    RODAK_CHECK_EQ(static_cast<int>(outcome), static_cast<int>(rodak::BootOutcome::kCompleted));
    RODAK_CHECK(trace.warnings.empty());

    const std::vector<std::string> expected{
        "enter:nvs_and_factory_reset",
        "sys:nvs_and_factory_reset",
        "enter:early_gate",
        "hook:early_gate",
        "enter:shape_heap",
        "hook:shape_heap",
        "enter:board_manager_init",
        "sys:esp_board_manager_init",
        "enter:display",
        "hook:display",
        "enter:compose",
        "hook:compose",
        "enter:start",
        "hook:start",
        "enter:system_transport",
        "sys:serial_provisioning_start",
        "sys:unified_mqtt_start",
        "enter:post_transport",
        "hook:post_transport",
        "enter:ota_confirm",
        "sys:ota_confirm_running_image",
        "enter:wifi_auto_connect",
        "sys:wifi_auto_connect:42",
        "sys:boot_ready",
        "enter:main_loop",
        "sys:main_loop",
    };
    RODAK_CHECK_EQ(trace.events.size(), expected.size());
    for (size_t i = 0; i < expected.size(); ++i) {
        RODAK_CHECK_EQ(trace.events[i], expected[i]);
    }
}

RODAK_TEST("rodak::Run halts cleanly at Stage 2 when early_gate enters USB MSC mode") {
    StageTrace trace;
    trace.early_gate_outcome = rodak::EarlyGateOutcome::kHalted;
    const rodak::ProductHooks hooks{
        .user_state = &trace,
        .early_gate = [](void* user) {
            auto& t = *static_cast<StageTrace*>(user);
            t.Record("hook:early_gate_usb_msc");
            return t.early_gate_outcome;
        },
        .shape_heap = [](void* user) {
            static_cast<StageTrace*>(user)->Record("hook:shape_heap_must_not_run");
        },
    };
    const auto ops = MakeSystemOps(trace);
    const auto outcome = rodak::Run(hooks, &ops);
    RODAK_CHECK_EQ(static_cast<int>(outcome),
                   static_cast<int>(rodak::BootOutcome::kHaltedAtEarlyGate));
    RODAK_CHECK_EQ(trace.events.size(), 4U);
    RODAK_CHECK_EQ(trace.events.back(), std::string("hook:early_gate_usb_msc"));
}

RODAK_TEST("rodak::Run supports headless profile without display/early_gate/post_transport and confirms OTA unless health predicate vetoes") {
    StageTrace trace;
    trace.use_health_predicate = true;
    trace.health_predicate_ok = false;
    trace.custom_wifi_connect = true;

    const rodak::ProductHooks headless_hooks{
        .user_state = &trace,
        .early_gate = nullptr,
        .shape_heap = [](void* user) {
            static_cast<StageTrace*>(user)->Record("hook:headless_gpio_isr");
        },
        .display = nullptr,
        .compose = [](rodak::ProductContext& ctx) {
            auto& t = *static_cast<StageTrace*>(ctx.user_state);
            t.Record("hook:headless_compose");
            ctx.ota_ctx = &t;
            ctx.confirm_running_image = [](void* raw) {
                static_cast<StageTrace*>(raw)->Record("sys:ota_confirm_must_be_vetoed");
                return true;
            };
            ctx.health_predicate_ctx = &t;
            ctx.confirm_health_predicate = [](void* raw) {
                auto& s = *static_cast<StageTrace*>(raw);
                s.Record("hook:health_predicate");
                return s.health_predicate_ok;
            };
            ctx.wifi_connect_ctx = &t;
            ctx.auto_connect_wifi = [](void* raw) {
                static_cast<StageTrace*>(raw)->Record("hook:headless_wifi");
            };
            return true;
        },
        .start = [](rodak::ProductContext& ctx) {
            // Simulates a sensor probe warning that returns true (does not block boot).
            static_cast<StageTrace*>(ctx.user_state)->Record("hook:sensor_hub_start");
            return true;
        },
        .post_transport = nullptr,
    };

    const auto ops = MakeSystemOps(trace);
    const auto outcome = rodak::Run(headless_hooks, &ops);
    RODAK_CHECK_EQ(static_cast<int>(outcome), static_cast<int>(rodak::BootOutcome::kCompleted));
    for (const auto& ev : trace.events) {
        RODAK_CHECK(ev != "sys:ota_confirm_must_be_vetoed");
    }
    RODAK_CHECK_EQ(trace.warnings.size(), 1U);
    RODAK_CHECK(trace.warnings[0].find("health predicate") != std::string::npos);
}
