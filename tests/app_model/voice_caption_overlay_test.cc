#include "test_framework.h"

#include "phone_os/voice_caption_timeline.h"
#include "phone_os/voice_overlay_model.h"

#include <string>

namespace {
using rodakos::VoiceCaptionTimeline;
using rodakos::VoiceOverlayContext;
using rodakos::VoiceOverlayMode;
using rodakos::VoiceOverlayModel;
using rodakos::VoiceTurnProgressSnapshot;
using rodakos::VoiceTurnStage;
}  // namespace

RODAK_TEST("caption timeline follows written frames, not cue arrival") {
    VoiceCaptionTimeline timeline;
    timeline.Begin(1);
    // Both sentences arrive before any of their audio is heard.
    RODAK_CHECK(timeline.AddCue(1, 1, 32, "明天北京晴。"));
    RODAK_CHECK(timeline.AddCue(1, 33, 68, "气温 6 到 18 度。"));
    RODAK_CHECK(timeline.current_text().empty());

    RODAK_CHECK(timeline.Advance(1, 1));
    RODAK_CHECK_EQ(timeline.current_text(), std::string("明天北京晴。"));
    // Frames inside the first sentence and up to the next cue keep the first text.
    RODAK_CHECK_FALSE(timeline.Advance(1, 20));
    RODAK_CHECK_FALSE(timeline.Advance(1, 32));
    RODAK_CHECK_EQ(timeline.current_text(), std::string("明天北京晴。"));
    RODAK_CHECK(timeline.Advance(1, 33));
    RODAK_CHECK_EQ(timeline.current_text(), std::string("气温 6 到 18 度。"));
    RODAK_CHECK_EQ(timeline.pending_cues(), size_t{0});
}

RODAK_TEST("caption timeline skips a cue whose first frames were lost and drops late cues") {
    VoiceCaptionTimeline timeline;
    timeline.Begin(4);
    RODAK_CHECK(timeline.AddCue(4, 1, 10, "第一句"));
    RODAK_CHECK(timeline.AddCue(4, 11, 20, "第二句"));
    // Frame 1..4 lost: the first written frame inside the range still shows the sentence.
    RODAK_CHECK(timeline.Advance(4, 5));
    RODAK_CHECK_EQ(timeline.current_text(), std::string("第一句"));
    // The whole second sentence was lost; frame 25 belongs to no cue.
    RODAK_CHECK_FALSE(timeline.Advance(4, 25));
    RODAK_CHECK_EQ(timeline.pending_cues(), size_t{0});
    // A cue whose frames already played is useless and must not show later.
    RODAK_CHECK_FALSE(timeline.AddCue(4, 21, 24, "迟到"));
    // Overlapping and other-epoch cues are refused.
    RODAK_CHECK(timeline.AddCue(4, 30, 40, "第四句"));
    RODAK_CHECK_FALSE(timeline.AddCue(4, 35, 45, "重叠"));
    RODAK_CHECK_FALSE(timeline.AddCue(5, 50, 60, "别的回复"));
    RODAK_CHECK_FALSE(timeline.Advance(5, 30));
}

RODAK_TEST("caption timeline shows the output.start fallback until a cue arrives") {
    VoiceCaptionTimeline timeline;
    timeline.Begin(2, "好的。");
    RODAK_CHECK(timeline.current_text().empty());
    RODAK_CHECK(timeline.Advance(2, 1));
    RODAK_CHECK_EQ(timeline.current_text(), std::string("好的。"));
    timeline.Begin(3, "整段回复");
    // Once any cue arrives the reply is captioned; the whole-reply text never shows.
    RODAK_CHECK(timeline.AddCue(3, 5, 9, "分句"));
    RODAK_CHECK_FALSE(timeline.Advance(3, 1));
    RODAK_CHECK(timeline.current_text().empty());
    RODAK_CHECK(timeline.Advance(3, 5));
    RODAK_CHECK_EQ(timeline.current_text(), std::string("分句"));
}

RODAK_TEST("caption timeline clears at once on reset and bounds its queue") {
    VoiceCaptionTimeline timeline;
    timeline.Begin(1);
    RODAK_CHECK(timeline.AddCue(1, 1, 2, "a"));
    RODAK_CHECK(timeline.Advance(1, 1));
    timeline.Reset();
    RODAK_CHECK(timeline.current_text().empty());
    RODAK_CHECK_FALSE(timeline.active());
    RODAK_CHECK_FALSE(timeline.AddCue(1, 3, 4, "b"));

    timeline.Begin(9);
    for (uint32_t index = 0; index < VoiceCaptionTimeline::kMaxPendingCues + 3; ++index) {
        timeline.AddCue(9, index * 10 + 1, index * 10 + 5, "x");
    }
    RODAK_CHECK_EQ(timeline.pending_cues(), VoiceCaptionTimeline::kMaxPendingCues);
}

RODAK_TEST("voice overlay waits 450 ms before progress and shows captions at once") {
    VoiceOverlayModel model;
    VoiceTurnProgressSnapshot snapshot;
    VoiceOverlayContext context;
    snapshot.awaiting_reply = true;
    RODAK_CHECK(model.Update(snapshot, context, 1000).mode == VoiceOverlayMode::kHidden);
    RODAK_CHECK(model.Update(snapshot, context, 1449).mode == VoiceOverlayMode::kHidden);
    auto frame = model.Update(snapshot, context, 1450);
    RODAK_CHECK(frame.mode == VoiceOverlayMode::kProgress);
    RODAK_CHECK_EQ(frame.text, std::string("已收到"));
    snapshot.stage = VoiceTurnStage::kTool;
    RODAK_CHECK_EQ(model.Update(snapshot, context, 1500).text, std::string("正在处理"));
    snapshot.label = "正在查询天气";
    RODAK_CHECK_EQ(model.Update(snapshot, context, 1600).text, std::string("正在查询天气"));

    // A fast reply never shows progress.
    model.Reset();
    snapshot = {};
    snapshot.awaiting_reply = true;
    RODAK_CHECK(model.Update(snapshot, context, 0).mode == VoiceOverlayMode::kHidden);
    snapshot.awaiting_reply = false;
    snapshot.caption = "好的";
    frame = model.Update(snapshot, context, 120);
    RODAK_CHECK(frame.mode == VoiceOverlayMode::kCaption);
    RODAK_CHECK_EQ(frame.text, std::string("好的"));
    snapshot.caption.clear();
    RODAK_CHECK(model.Update(snapshot, context, 200).mode == VoiceOverlayMode::kHidden);
}

RODAK_TEST("voice overlay yields to Shell modals, keyboard, apps, toast and screen share") {
    VoiceOverlayModel model;
    VoiceTurnProgressSnapshot snapshot;
    snapshot.caption = "字幕";
    VoiceOverlayContext context;
    RODAK_CHECK(model.Update(snapshot, context, 0).mode == VoiceOverlayMode::kCaption);
    const auto blocked = [&](void (*set)(VoiceOverlayContext&)) {
        VoiceOverlayContext copy;
        set(copy);
        return model.Update(snapshot, copy, 0).mode == VoiceOverlayMode::kHidden;
    };
    RODAK_CHECK(blocked([](VoiceOverlayContext& c) { c.shell_modal = true; }));
    RODAK_CHECK(blocked([](VoiceOverlayContext& c) { c.keyboard_visible = true; }));
    RODAK_CHECK(blocked([](VoiceOverlayContext& c) { c.app_suppresses = true; }));
    RODAK_CHECK(blocked([](VoiceOverlayContext& c) { c.toast_visible = true; }));
    RODAK_CHECK(blocked([](VoiceOverlayContext& c) { c.screen_share_active = true; }));
    // After the blocker goes, the current sentence returns.
    RODAK_CHECK_EQ(model.Update(snapshot, context, 0).text, std::string("字幕"));
}

RODAK_TEST("voice overlay tap hides the bar until its text changes") {
    VoiceOverlayModel model;
    VoiceTurnProgressSnapshot snapshot;
    VoiceOverlayContext context;
    snapshot.caption = "第一句";
    RODAK_CHECK(model.Update(snapshot, context, 0).mode == VoiceOverlayMode::kCaption);
    model.Dismiss();
    RODAK_CHECK(model.Update(snapshot, context, 10).mode == VoiceOverlayMode::kHidden);
    snapshot.caption = "第二句";
    RODAK_CHECK_EQ(model.Update(snapshot, context, 20).text, std::string("第二句"));
}

RODAK_TEST("caption timeline splits cues wider than two lines at clause punctuation") {
    VoiceCaptionTimeline timeline;
    timeline.Begin(7);
    const std::string long_alert =
        "主人，RodakOS RYMCU ESP32-S3-DevKitC-1 离线十分钟了，看看是不是没电或网络断了。";
    RODAK_CHECK(timeline.AddCue(7, 1, 60, long_alert));
    RODAK_CHECK_EQ(timeline.pending_cues(), size_t{1});
    // Overlapping follow-up cues against the full [1..60] span are still rejected.
    RODAK_CHECK_FALSE(timeline.AddCue(7, 45, 70, "重叠"));
    RODAK_CHECK(timeline.AddCue(7, 61, 80, "请尽快检查。"));
    RODAK_CHECK_EQ(timeline.pending_cues(), size_t{2});

    RODAK_CHECK(timeline.Advance(7, 1));
    RODAK_CHECK_EQ(timeline.current_text(),
                   std::string("主人，RodakOS RYMCU ESP32-S3-DevKitC-1 离线十分钟了，"));
    // Second segment of cue 1 is still pending, so cue 1 remains in the queue.
    RODAK_CHECK_EQ(timeline.pending_cues(), size_t{2});

    bool switched_to_tail = false;
    uint32_t switch_seq = 0;
    for (uint32_t seq = 2; seq <= 60; ++seq) {
        if (timeline.Advance(7, seq)) {
            switched_to_tail = true;
            switch_seq = seq;
            break;
        }
    }
    RODAK_CHECK(switched_to_tail);
    RODAK_CHECK(switch_seq > 20 && switch_seq <= 50);
    RODAK_CHECK_EQ(timeline.current_text(), std::string("看看是不是没电或网络断了。"));
    RODAK_CHECK_EQ(timeline.pending_cues(), size_t{1});

    RODAK_CHECK(timeline.Advance(7, 61));
    RODAK_CHECK_EQ(timeline.current_text(), std::string("请尽快检查。"));
    RODAK_CHECK_EQ(timeline.pending_cues(), size_t{0});
}

RODAK_TEST("caption timeline skips lost leading segments and keeps single-frame long cues intact") {
    VoiceCaptionTimeline timeline;
    timeline.Begin(8);
    const std::string two_clauses =
        "今天下午北京多云转晴，最高气温十八摄氏度，夜间有三级偏北风，出门记得添件外套。";
    RODAK_CHECK(timeline.AddCue(8, 10, 50, two_clauses));
    // Frames 10..44 were lost: jumping straight to frame 45 shows the trailing clause immediately.
    RODAK_CHECK(timeline.Advance(8, 45));
    RODAK_CHECK_EQ(timeline.current_text(), std::string("夜间有三级偏北风，出门记得添件外套。"));
    RODAK_CHECK_EQ(timeline.pending_cues(), size_t{0});

    // A single-frame cue has no second frame to switch on, so it stays whole for multi-line display.
    RODAK_CHECK(timeline.AddCue(8, 55, 55, two_clauses));
    RODAK_CHECK(timeline.Advance(8, 55));
    RODAK_CHECK_EQ(timeline.current_text(), two_clauses);

    // Without punctuation, splitting never cuts inside an ASCII model token.
    const std::string no_punct =
        "设备型号 ESP32-S3-DevKitC-1 当前信号强度正常且电池电压稳定无需额外维护操作";
    RODAK_CHECK(timeline.AddCue(8, 60, 100, no_punct));
    RODAK_CHECK(timeline.Advance(8, 60));
    const std::string first_half = timeline.current_text();
    RODAK_CHECK(!first_half.empty() && first_half.size() < no_punct.size());
    std::string second_half;
    for (uint32_t seq = 61; seq <= 100; ++seq) {
        if (timeline.Advance(8, seq)) {
            second_half = timeline.current_text();
            break;
        }
    }
    RODAK_CHECK(!second_half.empty());
    // Either half contains the full ASCII token intact rather than splitting it mid-word.
    const bool token_intact =
        first_half.find("ESP32-S3-DevKitC-1") != std::string::npos ||
        second_half.find("ESP32-S3-DevKitC-1") != std::string::npos;
    RODAK_CHECK(token_intact);
}
