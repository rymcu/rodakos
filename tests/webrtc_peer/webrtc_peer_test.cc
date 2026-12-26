/*
 * SPDX-FileCopyrightText: 2026 RodakOS Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "esp_peer.h"
#include "esp_peer_default.h"
#include "peer_dtls.h"
#include "peer_ice.h"
#include "peer_pal.h"
#include "peer_sctp.h"
#include "peer_sdp.h"
#include "peer_stun.h"
#include "webrtc-peer-config.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <pthread.h>
#include <string>
#include <vector>

namespace {

#define TEST_REQUIRE(cond)                                                     \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "TEST_REQUIRE failed at %s:%d: %s\n",         \
                         __FILE__, __LINE__, #cond);                           \
            std::abort();                                                      \
        }                                                                      \
    } while (0)

struct SignalingMsg {
    esp_peer_msg_type_t type;
    std::string         text;
};

struct ReceivedFrame {
    esp_peer_data_channel_type_t type;
    uint16_t                     stream_id;
    std::vector<uint8_t>         bytes;
};

struct TestPeerNode {
    explicit TestPeerNode(std::string n) : name(std::move(n)) {}

    std::string                           name;
    esp_peer_handle_t                     handle = nullptr;
    std::vector<esp_peer_state_t>         states;
    std::vector<SignalingMsg>             outbox;
    std::map<std::string, uint16_t>       open_channels;
    std::vector<std::string>              closed_channels;
    std::vector<ReceivedFrame>            received;
    std::vector<esp_peer_data_channel_cfg_t> auto_channels;
    std::vector<std::string>              auto_labels;
    bool                                  connect_failed = false;
    bool                                  dc_connected = false;
    bool                                  cancel_on_new_conn = false;

    static int OnState(esp_peer_state_t state, void *ctx) {
        auto *self = static_cast<TestPeerNode *>(ctx);
        self->states.push_back(state);
        if (state == ESP_PEER_STATE_NEW_CONNECTION && self->cancel_on_new_conn) {
            (void)esp_peer_disconnect(self->handle);
            return ESP_PEER_ERR_NONE;
        }
        if (state == ESP_PEER_STATE_CONNECT_FAILED) {
            self->connect_failed = true;
        }
        if (state == ESP_PEER_STATE_DATA_CHANNEL_CONNECTED) {
            self->dc_connected = true;
            for (auto &cfg : self->auto_channels) {
                int rc = esp_peer_create_data_channel(self->handle, &cfg);
                TEST_REQUIRE(rc == ESP_PEER_ERR_NONE);
            }
        }
        return ESP_PEER_ERR_NONE;
    }

    static int OnMsg(esp_peer_msg_t *info, void *ctx) {
        auto *self = static_cast<TestPeerNode *>(ctx);
        if (info != nullptr && info->data != nullptr && info->size > 0) {
            self->outbox.push_back(SignalingMsg{
                info->type,
                std::string(reinterpret_cast<const char *>(info->data),
                            static_cast<size_t>(info->size)),
            });
        }
        return ESP_PEER_ERR_NONE;
    }

    static int OnChannelOpen(esp_peer_data_channel_info_t *ch, void *ctx) {
        auto *self = static_cast<TestPeerNode *>(ctx);
        if (ch != nullptr && ch->label != nullptr) {
            self->open_channels[ch->label] = ch->stream_id;
        }
        return ESP_PEER_ERR_NONE;
    }

    static int OnChannelClose(esp_peer_data_channel_info_t *ch, void *ctx) {
        auto *self = static_cast<TestPeerNode *>(ctx);
        if (ch != nullptr && ch->label != nullptr) {
            self->closed_channels.emplace_back(ch->label);
            self->open_channels.erase(ch->label);
        }
        return ESP_PEER_ERR_NONE;
    }

    static int OnData(esp_peer_data_frame_t *frame, void *ctx) {
        auto *self = static_cast<TestPeerNode *>(ctx);
        if (frame != nullptr) {
            ReceivedFrame rf{};
            rf.type = frame->type;
            rf.stream_id = frame->stream_id;
            if (frame->data != nullptr && frame->size > 0) {
                rf.bytes.assign(frame->data, frame->data + frame->size);
            }
            self->received.push_back(std::move(rf));
        }
        return ESP_PEER_ERR_NONE;
    }

    void AddAutoChannel(const char *label,
                        esp_peer_data_channel_reliable_type_t type,
                        bool ordered, uint16_t param = 0) {
        auto_labels.emplace_back(label);
        esp_peer_data_channel_cfg_t cfg{};
        cfg.type = type;
        cfg.ordered = ordered;
        if (type == ESP_PEER_DATA_CHANNEL_PARTIAL_RELIABLE_TIMEOUT) {
            cfg.max_packet_lifetime = param;
        } else if (type == ESP_PEER_DATA_CHANNEL_PARTIAL_RELIABLE_RETX) {
            cfg.max_retransmit_count = param;
        }
        auto_channels.push_back(cfg);
        /* Refresh label pointers in case vector reallocated. */
        for (size_t i = 0; i < auto_channels.size(); ++i) {
            auto_channels[i].label = const_cast<char *>(auto_labels[i].c_str());
        }
    }

    void Open(esp_peer_role_t role, bool manual_ch = true) {
        auto extra = rodakos::MakeWebRtcPeerDefaultConfig();
        extra.agent_recv_timeout = 2;

        esp_peer_cfg_t cfg{};
        cfg.role = role;
        cfg.enable_data_channel = true;
        cfg.manual_ch_create = manual_ch;
        cfg.no_auto_reconnect = true;
        cfg.extra_cfg = &extra;
        cfg.extra_size = sizeof(extra);
        cfg.ctx = this;
        cfg.on_state = &TestPeerNode::OnState;
        cfg.on_msg = &TestPeerNode::OnMsg;
        cfg.on_channel_open = &TestPeerNode::OnChannelOpen;
        cfg.on_channel_close = &TestPeerNode::OnChannelClose;
        cfg.on_data = &TestPeerNode::OnData;

        int rc = esp_peer_open(&cfg, esp_peer_get_default_impl(), &handle);
        TEST_REQUIRE(rc == ESP_PEER_ERR_NONE);
        TEST_REQUIRE(handle != nullptr);
    }

    void Close() {
        if (handle != nullptr) {
            int rc = esp_peer_close(handle);
            TEST_REQUIRE(rc == ESP_PEER_ERR_NONE);
            handle = nullptr;
        }
    }

    ~TestPeerNode() { Close(); }
};

void DeliverSignaling(TestPeerNode &from, TestPeerNode &to) {
    while (!from.outbox.empty()) {
        SignalingMsg msg = std::move(from.outbox.front());
        from.outbox.erase(from.outbox.begin());
        esp_peer_msg_t raw{};
        raw.type = msg.type;
        raw.data = reinterpret_cast<uint8_t *>(msg.text.data());
        raw.size = static_cast<int>(msg.text.size());
        int rc = esp_peer_send_msg(to.handle, &raw);
        TEST_REQUIRE(rc == ESP_PEER_ERR_NONE);
    }
}

/* Reassemble RodakOS 5-byte JPEG chunks `[seq|0x80, len_be32, payload...]`. */
std::vector<uint8_t> ReassembleJpegChunks(const std::vector<ReceivedFrame> &frames,
                                          uint16_t expected_sid) {
    std::vector<uint8_t> out;
    uint8_t expected_seq = 0;
    bool saw_end = false;
    for (const auto &f : frames) {
        if (f.stream_id != expected_sid) {
            continue;
        }
        TEST_REQUIRE(f.type == ESP_PEER_DATA_CHANNEL_DATA);
        TEST_REQUIRE(f.bytes.size() > 5u);
        uint8_t seq = static_cast<uint8_t>(f.bytes[0] & 0x7Fu);
        bool is_end = (f.bytes[0] & 0x80u) != 0;
        uint32_t plen = (static_cast<uint32_t>(f.bytes[1]) << 24) |
                        (static_cast<uint32_t>(f.bytes[2]) << 16) |
                        (static_cast<uint32_t>(f.bytes[3]) << 8) |
                        static_cast<uint32_t>(f.bytes[4]);
        TEST_REQUIRE(seq == expected_seq);
        TEST_REQUIRE(plen + 5u == f.bytes.size());
        out.insert(out.end(), f.bytes.begin() + 5, f.bytes.end());
        ++expected_seq;
        if (is_end) {
            saw_end = true;
            break;
        }
    }
    TEST_REQUIRE(saw_end);
    return out;
}

void SendChunkedJpeg(TestPeerNode &sender, uint16_t stream_id,
                     const std::vector<uint8_t> &jpeg, size_t chunk_size,
                     TestPeerNode &receiver) {
    size_t offset = 0;
    size_t seq = 0;
    while (offset < jpeg.size()) {
        size_t plen = std::min(chunk_size, jpeg.size() - offset);
        std::vector<uint8_t> pkt(5u + plen);
        pkt[0] = static_cast<uint8_t>(seq) |
                 ((offset + plen == jpeg.size()) ? 0x80u : 0u);
        pkt[1] = static_cast<uint8_t>((plen >> 24) & 0xFFu);
        pkt[2] = static_cast<uint8_t>((plen >> 16) & 0xFFu);
        pkt[3] = static_cast<uint8_t>((plen >> 8) & 0xFFu);
        pkt[4] = static_cast<uint8_t>(plen & 0xFFu);
        std::memcpy(pkt.data() + 5u, jpeg.data() + offset, plen);

        esp_peer_data_frame_t frame{};
        frame.type = ESP_PEER_DATA_CHANNEL_DATA;
        frame.stream_id = stream_id;
        frame.data = pkt.data();
        frame.size = static_cast<int>(pkt.size());

        uint64_t deadline = peer_pal_time_ms() + 3000u;
        while (true) {
            int rc = esp_peer_send_data(sender.handle, &frame);
            if (rc == ESP_PEER_ERR_NONE) {
                break;
            }
            TEST_REQUIRE(rc == ESP_PEER_ERR_WOULD_BLOCK);
            TEST_REQUIRE(peer_pal_time_ms() < deadline);
            TEST_REQUIRE(esp_peer_main_loop(sender.handle) == ESP_PEER_ERR_NONE);
            TEST_REQUIRE(esp_peer_main_loop(receiver.handle) == ESP_PEER_ERR_NONE);
        }
        offset += plen;
        ++seq;
    }
}

void TestPosixLoopbackDisplay20KbAndControl() {
    esp_peer_set_local_ipv4_override("127.0.0.1");
    TEST_REQUIRE(esp_peer_pre_generate_cert() == ESP_PEER_ERR_NONE);

    TestPeerNode offerer{"offerer"};
    TestPeerNode answerer{"answerer"};
    offerer.AddAutoChannel("screen-jpeg",
                           ESP_PEER_DATA_CHANNEL_PARTIAL_RELIABLE_TIMEOUT,
                           true, 250);
    offerer.AddAutoChannel("screen-control",
                           ESP_PEER_DATA_CHANNEL_RELIABLE, true, 0);

    offerer.Open(ESP_PEER_ROLE_CONTROLLING, true);
    answerer.Open(ESP_PEER_ROLE_CONTROLLED, true);

    TEST_REQUIRE(esp_peer_new_connection(offerer.handle) == ESP_PEER_ERR_NONE);
    TEST_REQUIRE(esp_peer_new_connection(answerer.handle) == ESP_PEER_ERR_NONE);
    TEST_REQUIRE(offerer.outbox.size() == 1u);

    DeliverSignaling(offerer, answerer);
    TEST_REQUIRE(answerer.outbox.size() == 1u);
    DeliverSignaling(answerer, offerer);

    uint64_t deadline = peer_pal_time_ms() + 5000u;
    while (offerer.open_channels.size() < 2u ||
           answerer.open_channels.size() < 2u) {
        TEST_REQUIRE(peer_pal_time_ms() < deadline);
        TEST_REQUIRE(esp_peer_main_loop(offerer.handle) == ESP_PEER_ERR_NONE);
        TEST_REQUIRE(esp_peer_main_loop(answerer.handle) == ESP_PEER_ERR_NONE);
    }

    esp_peer_addr_t paired{};
    TEST_REQUIRE(esp_peer_get_paired_addr(offerer.handle, &paired) ==
                 ESP_PEER_ERR_NONE);
    TEST_REQUIRE(paired.family == 4u && paired.port != 0u);

    uint16_t video_sid = offerer.open_channels["screen-jpeg"];
    uint16_t ctrl_sid = offerer.open_channels["screen-control"];
    /* Answerer answered a=setup:active (DTLS Client), so Offerer is DTLS Server (odd stream IDs 1, 3). */
    TEST_REQUIRE((video_sid & 1u) == 1u);
    TEST_REQUIRE((ctrl_sid & 1u) == 1u);
    TEST_REQUIRE(video_sid != ctrl_sid);

    std::vector<uint8_t> synthetic_jpeg(68000u);
    for (size_t i = 0; i < synthetic_jpeg.size(); ++i) {
        synthetic_jpeg[i] = static_cast<uint8_t>((i * 131u + 17u) & 0xFFu);
    }

    /* Send 20 KiB chunks on screen-jpeg while exchanging JSON control + ACK on screen-control. */
    SendChunkedJpeg(offerer, video_sid, synthetic_jpeg, 20480u, answerer);

    const std::string ctrl_cmd =
        R"({"seq":1,"kind":"pointer","action":"down","x":160,"y":120})";
    esp_peer_data_frame_t ctrl_frame{};
    ctrl_frame.type = ESP_PEER_DATA_CHANNEL_STRING;
    ctrl_frame.stream_id = ctrl_sid;
    ctrl_frame.data = reinterpret_cast<uint8_t *>(const_cast<char *>(ctrl_cmd.data()));
    ctrl_frame.size = static_cast<int>(ctrl_cmd.size());
    TEST_REQUIRE(esp_peer_send_data(answerer.handle, &ctrl_frame) ==
                 ESP_PEER_ERR_NONE);

    deadline = peer_pal_time_ms() + 5000u;
    while (answerer.received.size() < 4u || offerer.received.size() < 1u) {
        TEST_REQUIRE(peer_pal_time_ms() < deadline);
        TEST_REQUIRE(esp_peer_main_loop(offerer.handle) == ESP_PEER_ERR_NONE);
        TEST_REQUIRE(esp_peer_main_loop(answerer.handle) == ESP_PEER_ERR_NONE);
    }

    std::vector<uint8_t> reassembled =
        ReassembleJpegChunks(answerer.received, video_sid);
    TEST_REQUIRE(reassembled == synthetic_jpeg);

    TEST_REQUIRE(offerer.received[0].type == ESP_PEER_DATA_CHANNEL_STRING);
    TEST_REQUIRE(offerer.received[0].stream_id == ctrl_sid);
    std::string rx_cmd(offerer.received[0].bytes.begin(),
                       offerer.received[0].bytes.end());
    TEST_REQUIRE(rx_cmd == ctrl_cmd);

    const std::string ack_json = R"({"seq":1,"accepted":true})";
    esp_peer_data_frame_t ack_frame{};
    ack_frame.type = ESP_PEER_DATA_CHANNEL_STRING;
    ack_frame.stream_id = ctrl_sid;
    ack_frame.data = reinterpret_cast<uint8_t *>(const_cast<char *>(ack_json.data()));
    ack_frame.size = static_cast<int>(ack_json.size());
    TEST_REQUIRE(esp_peer_send_data(offerer.handle, &ack_frame) ==
                 ESP_PEER_ERR_NONE);

    deadline = peer_pal_time_ms() + 3000u;
    while (answerer.received.size() < 5u) {
        TEST_REQUIRE(peer_pal_time_ms() < deadline);
        TEST_REQUIRE(esp_peer_main_loop(offerer.handle) == ESP_PEER_ERR_NONE);
        TEST_REQUIRE(esp_peer_main_loop(answerer.handle) == ESP_PEER_ERR_NONE);
    }
    std::string rx_ack(answerer.received.back().bytes.begin(),
                       answerer.received.back().bytes.end());
    TEST_REQUIRE(rx_ack == ack_json);

    TEST_REQUIRE(esp_peer_close_data_channel(offerer.handle, "screen-control") ==
                 ESP_PEER_ERR_NONE);
    deadline = peer_pal_time_ms() + 2000u;
    while (answerer.closed_channels.empty()) {
        TEST_REQUIRE(peer_pal_time_ms() < deadline);
        TEST_REQUIRE(esp_peer_main_loop(offerer.handle) == ESP_PEER_ERR_NONE);
        TEST_REQUIRE(esp_peer_main_loop(answerer.handle) == ESP_PEER_ERR_NONE);
    }
    TEST_REQUIRE(answerer.closed_channels[0] == "screen-control");

    TEST_REQUIRE(esp_peer_disconnect(offerer.handle) == ESP_PEER_ERR_NONE);
}

void RunCameraStreamZeroCase(bool force_passive_answer) {
    esp_peer_set_local_ipv4_override("127.0.0.1");

    TestPeerNode offerer{"cam-offerer"};
    TestPeerNode answerer{"cam-answerer"};
    offerer.AddAutoChannel("camera-jpeg", ESP_PEER_DATA_CHANNEL_RELIABLE, true);

    offerer.Open(ESP_PEER_ROLE_CONTROLLING, true);
    answerer.Open(ESP_PEER_ROLE_CONTROLLED, true);

    TEST_REQUIRE(esp_peer_new_connection(offerer.handle) == ESP_PEER_ERR_NONE);
    TEST_REQUIRE(esp_peer_new_connection(answerer.handle) == ESP_PEER_ERR_NONE);

    if (force_passive_answer) {
        /* Force Offer to a=setup:active so Answerer replies a=setup:passive and Offerer runs as DTLS Client (even stream 0). */
        std::string &offer_sdp = offerer.outbox.at(0).text;
        size_t pos = offer_sdp.find("a=setup:actpass");
        TEST_REQUIRE(pos != std::string::npos);
        offer_sdp.replace(pos, std::strlen("a=setup:actpass"), "a=setup:active");
    }

    DeliverSignaling(offerer, answerer);
    DeliverSignaling(answerer, offerer);

    uint64_t deadline = peer_pal_time_ms() + 5000u;
    while (offerer.open_channels.empty() || answerer.open_channels.empty()) {
        TEST_REQUIRE(peer_pal_time_ms() < deadline);
        TEST_REQUIRE(esp_peer_main_loop(offerer.handle) == ESP_PEER_ERR_NONE);
        TEST_REQUIRE(esp_peer_main_loop(answerer.handle) == ESP_PEER_ERR_NONE);
    }

    uint16_t actual_sid = offerer.open_channels["camera-jpeg"];
    if (force_passive_answer) {
        TEST_REQUIRE(actual_sid == 0u);
    } else {
        TEST_REQUIRE(actual_sid == 1u);
    }

    std::vector<uint8_t> cam_jpeg(45000u);
    for (size_t i = 0; i < cam_jpeg.size(); ++i) {
        cam_jpeg[i] = static_cast<uint8_t>((i * 73u + 9u) & 0xFFu);
    }

    /* WebRtcCameraService zero-initializes frame.stream_id = 0 regardless of odd/even DTLS role. */
    SendChunkedJpeg(offerer, 0u, cam_jpeg, 10240u, answerer);

    deadline = peer_pal_time_ms() + 5000u;
    while (answerer.received.size() < 5u) {
        TEST_REQUIRE(peer_pal_time_ms() < deadline);
        TEST_REQUIRE(esp_peer_main_loop(offerer.handle) == ESP_PEER_ERR_NONE);
        TEST_REQUIRE(esp_peer_main_loop(answerer.handle) == ESP_PEER_ERR_NONE);
    }

    std::vector<uint8_t> rx =
        ReassembleJpegChunks(answerer.received, actual_sid);
    TEST_REQUIRE(rx == cam_jpeg);
}

void TestCameraSingleChannelStreamZeroRouting() {
    /* Also verify synchronous cancellation inside esp_peer_new_connection. */
    {
        TestPeerNode cancelled{"cancelled"};
        cancelled.cancel_on_new_conn = true;
        cancelled.Open(ESP_PEER_ROLE_CONTROLLING, true);
        TEST_REQUIRE(esp_peer_new_connection(cancelled.handle) ==
                     ESP_PEER_ERR_NONE);
        TEST_REQUIRE(cancelled.outbox.empty());
    }
    RunCameraStreamZeroCase(false);
    RunCameraStreamZeroCase(true);
}

void TestTrickleIceIncrementalAndBoundedQueue() {
    esp_peer_set_local_ipv4_override("127.0.0.1");

    TestPeerNode offerer{"trickle-offerer"};
    TestPeerNode answerer{"trickle-answerer"};
    offerer.AddAutoChannel("camera-jpeg", ESP_PEER_DATA_CHANNEL_RELIABLE, true);

    offerer.Open(ESP_PEER_ROLE_CONTROLLING, true);
    answerer.Open(ESP_PEER_ROLE_CONTROLLED, true);

    TEST_REQUIRE(esp_peer_new_connection(offerer.handle) == ESP_PEER_ERR_NONE);
    TEST_REQUIRE(esp_peer_new_connection(answerer.handle) == ESP_PEER_ERR_NONE);

    DeliverSignaling(offerer, answerer);
    TEST_REQUIRE(answerer.outbox.size() == 1u);

    /* Strip all bundled `a=candidate:...` lines from Answer SDP to exercise pure Trickle ICE. */
    std::string raw_ans = answerer.outbox[0].text;
    answerer.outbox.clear();
    std::string stripped_ans;
    std::vector<std::string> extracted_cands;
    size_t pos = 0;
    while (pos < raw_ans.size()) {
        size_t nl = raw_ans.find('\n', pos);
        size_t end = (nl == std::string::npos) ? raw_ans.size() : (nl + 1u);
        std::string line = raw_ans.substr(pos, end - pos);
        pos = end;
        if (line.rfind("a=candidate:", 0) == 0) {
            extracted_cands.push_back(line);
        } else if (line.rfind("a=end-of-candidates", 0) != 0) {
            stripped_ans += line;
        }
    }
    TEST_REQUIRE(!extracted_cands.empty());

    /* Feed early non-UDP/IPv6/mDNS trickle candidates BEFORE SDP Answer arrives! */
    const char *skip_cands[] = {
        "candidate:1 1 tcp 1518280447 127.0.0.1 9 typ host tcptype active",
        "candidate:2 1 udp 2122262783 ::1 54321 typ host",
        "candidate:3 1 udp 2122194687 abcd-1234.local 54322 typ host",
    };
    for (const char *sc : skip_cands) {
        esp_peer_msg_t m{ESP_PEER_MSG_TYPE_CANDIDATE,
                         reinterpret_cast<uint8_t *>(const_cast<char *>(sc)),
                         static_cast<int>(std::strlen(sc))};
        TEST_REQUIRE(esp_peer_send_msg(offerer.handle, &m) == ESP_PEER_ERR_NONE);
    }

    /* Malformed candidate must return ESP_PEER_ERR_BAD_DATA without crashing. */
    const char *bad_cand = "candidate:broken_garbage_without_fields";
    esp_peer_msg_t bad_m{ESP_PEER_MSG_TYPE_CANDIDATE,
                         reinterpret_cast<uint8_t *>(const_cast<char *>(bad_cand)),
                         static_cast<int>(std::strlen(bad_cand))};
    TEST_REQUIRE(esp_peer_send_msg(offerer.handle, &bad_m) ==
                 ESP_PEER_ERR_BAD_DATA);

    /* Deliver 0-candidate SDP Answer. */
    esp_peer_msg_t ans_m{ESP_PEER_MSG_TYPE_SDP,
                         reinterpret_cast<uint8_t *>(stripped_ans.data()),
                         static_cast<int>(stripped_ans.size())};
    TEST_REQUIRE(esp_peer_send_msg(offerer.handle, &ans_m) == ESP_PEER_ERR_NONE);

    /* Now trickle the real IPv4 UDP candidate + 40 extra synthetic candidates (> 32 bound). */
    for (const std::string &c : extracted_cands) {
        esp_peer_msg_t cm{ESP_PEER_MSG_TYPE_CANDIDATE,
                          reinterpret_cast<uint8_t *>(const_cast<char *>(c.data())),
                          static_cast<int>(c.size())};
        TEST_REQUIRE(esp_peer_send_msg(offerer.handle, &cm) ==
                     ESP_PEER_ERR_NONE);
    }
    for (int i = 0; i < 40; ++i) {
        char extra_c[128];
        std::snprintf(extra_c, sizeof(extra_c),
                      "candidate:%d 1 udp %u 192.0.2.%d %d typ host",
                      10 + i, 1000u + static_cast<unsigned>(i),
                      1 + (i % 200), 40000 + i);
        esp_peer_msg_t cm{ESP_PEER_MSG_TYPE_CANDIDATE,
                          reinterpret_cast<uint8_t *>(extra_c),
                          static_cast<int>(std::strlen(extra_c))};
        TEST_REQUIRE(esp_peer_send_msg(offerer.handle, &cm) ==
                     ESP_PEER_ERR_NONE);
    }

    uint64_t deadline = peer_pal_time_ms() + 5000u;
    while (offerer.open_channels.empty() || answerer.open_channels.empty()) {
        TEST_REQUIRE(peer_pal_time_ms() < deadline);
        TEST_REQUIRE(esp_peer_main_loop(offerer.handle) == ESP_PEER_ERR_NONE);
        TEST_REQUIRE(esp_peer_main_loop(answerer.handle) == ESP_PEER_ERR_NONE);
    }
}

void TestDtlsFingerprintMismatchZeroBytesDelivered() {
    esp_peer_set_local_ipv4_override("127.0.0.1");

    TestPeerNode offerer{"fp-offerer"};
    TestPeerNode answerer{"fp-answerer"};
    offerer.AddAutoChannel("camera-jpeg", ESP_PEER_DATA_CHANNEL_RELIABLE, true);

    offerer.Open(ESP_PEER_ROLE_CONTROLLING, true);
    answerer.Open(ESP_PEER_ROLE_CONTROLLED, true);

    TEST_REQUIRE(esp_peer_new_connection(offerer.handle) == ESP_PEER_ERR_NONE);
    TEST_REQUIRE(esp_peer_new_connection(answerer.handle) == ESP_PEER_ERR_NONE);

    DeliverSignaling(offerer, answerer);
    TEST_REQUIRE(answerer.outbox.size() == 1u);

    /* Corrupt 1 hex character in Answerer's SHA-256 fingerprint before feeding to Offerer. */
    std::string tampered = answerer.outbox[0].text;
    size_t fp_pos = tampered.find("a=fingerprint:sha-256 ");
    TEST_REQUIRE(fp_pos != std::string::npos);
    size_t hex_idx = fp_pos + std::strlen("a=fingerprint:sha-256 ");
    tampered[hex_idx] = (tampered[hex_idx] == 'A') ? 'B' : 'A';
    answerer.outbox[0].text = tampered;
    DeliverSignaling(answerer, offerer);

    uint64_t deadline = peer_pal_time_ms() + 5000u;
    bool saw_fail_rc = false;
    while (!offerer.connect_failed) {
        TEST_REQUIRE(peer_pal_time_ms() < deadline);
        int rc_o = esp_peer_main_loop(offerer.handle);
        int rc_a = esp_peer_main_loop(answerer.handle);
        if (rc_o == ESP_PEER_ERR_FAIL || rc_a == ESP_PEER_ERR_FAIL) {
            saw_fail_rc = true;
        }
    }
    TEST_REQUIRE(saw_fail_rc);
    TEST_REQUIRE(offerer.connect_failed);
    TEST_REQUIRE(!offerer.dc_connected);
    TEST_REQUIRE(!answerer.dc_connected);
    TEST_REQUIRE(offerer.open_channels.empty());
    TEST_REQUIRE(answerer.open_channels.empty());
    TEST_REQUIRE(offerer.received.empty());
    TEST_REQUIRE(answerer.received.empty());
}

void TestRfc7983DemuxEarlyClientHelloCapAndReplayRejection() {
    /* 1. Exhaustive RFC 7983 §7 first-byte classifier check. */
    for (int b = 0; b < 256; ++b) {
        peer_rfc7983_kind_t k = peer_rfc7983_classify(static_cast<uint8_t>(b));
        if (b <= 3) {
            TEST_REQUIRE(k == PEER_PKT_STUN);
        } else if (b >= 20 && b <= 63) {
            TEST_REQUIRE(k == PEER_PKT_DTLS);
        } else if (b >= 128 && b <= 191) {
            TEST_REQUIRE(k == PEER_PKT_RTP);
        } else {
            TEST_REQUIRE(k == PEER_PKT_UNKNOWN);
        }
    }

    /* 2. ICE pre-nomination packet demux, forged STUN rejection, and <= 2 early ClientHello cap. */
    peer_ice_t *ice_a = static_cast<peer_ice_t *>(peer_pal_calloc(1, sizeof(peer_ice_t)));
    peer_ice_t *ice_b = static_cast<peer_ice_t *>(peer_pal_calloc(1, sizeof(peer_ice_t)));
    TEST_REQUIRE(ice_a != nullptr && ice_b != nullptr);
    TEST_REQUIRE(peer_ice_init(ice_a, ESP_PEER_ROLE_CONTROLLING, true, false, 32, 6) == 0);
    TEST_REQUIRE(peer_ice_init(ice_b, ESP_PEER_ROLE_CONTROLLED, true, false, 32, 6) == 0);

    TEST_REQUIRE(peer_ice_set_remote_credentials(ice_a, ice_b->local_ufrag,
                                                 ice_b->local_upwd, false) == 0);
    TEST_REQUIRE(peer_ice_set_remote_credentials(ice_b, ice_a->local_ufrag,
                                                 ice_a->local_upwd, false) == 0);

    peer_addr4_t addr_b{};
    TEST_REQUIRE(peer_pal_parse_ipv4("127.0.0.1", &addr_b.ip_be));
    addr_b.port = 55002;
    addr_b.valid = 1;

    std::vector<std::vector<uint8_t>> dtls_delivered;
    auto on_dtls = [](void *ctx, const uint8_t *data, size_t len) {
        auto *vec = static_cast<std::vector<std::vector<uint8_t>> *>(ctx);
        vec->emplace_back(data, data + len);
    };

    /* Unknown demux byte (0x55) and pre-nomination DTLS AppData (23) must be dropped. */
    uint8_t unknown_pkt[32] = {0x55, 1, 2, 3};
    peer_ice_process_datagram(ice_a, unknown_pkt, sizeof(unknown_pkt), &addr_b,
                              1000u, on_dtls, nullptr, &dtls_delivered);
    TEST_REQUIRE(ice_a->dropped_unknown_demux == 1u);

    uint8_t early_appdata[32] = {23, 0xFE, 0xFD, 0, 1};
    peer_ice_process_datagram(ice_a, early_appdata, sizeof(early_appdata),
                              &addr_b, 1000u, on_dtls, nullptr, &dtls_delivered);
    TEST_REQUIRE(ice_a->dropped_pre_nomination == 1u);
    TEST_REQUIRE(dtls_delivered.empty());

    /* Forged STUN Binding Request signed with wrong password must be rejected. */
    char uname[128];
    std::snprintf(uname, sizeof(uname), "%s:%s", ice_a->local_ufrag,
                  ice_b->local_ufrag);
    uint8_t forged_stun[256];
    size_t forged_len = 0;
    uint8_t forged_tx[12];
    TEST_REQUIRE(peer_stun_build_binding_request(
                     forged_stun, sizeof(forged_stun), &forged_len, forged_tx,
                     uname, "WrongPasswordWrongPassword123456", 12345u, false,
                     99u, false) == 0);
    peer_ice_process_datagram(ice_a, forged_stun, forged_len, &addr_b, 1000u,
                              on_dtls, nullptr, &dtls_delivered);
    TEST_REQUIRE(ice_a->stun_auth_failures == 1u);
    TEST_REQUIRE(ice_a->nominated == 0u);

    /* Feed 5 early DTLS ClientHello packets (1 real peer, 4 spoofed sources): cap must hold at <= 2! */
    for (int i = 0; i < 5; ++i) {
        uint8_t ch_pkt[40] = {};
        ch_pkt[0] = 22u; /* Handshake */
        ch_pkt[1] = 0xFEu;
        ch_pkt[2] = 0xFDu;
        ch_pkt[3] = 0u; /* epoch 0 */
        ch_pkt[4] = 0u;
        peer_put16_be(ch_pkt + 11u, 27u);
        ch_pkt[13] = 1u; /* client_hello */
        ch_pkt[25] = static_cast<uint8_t>(i);

        peer_addr4_t src = addr_b;
        if (i > 0) {
            src.port = static_cast<uint16_t>(60000 + i);
        }
        peer_ice_process_datagram(ice_a, ch_pkt, sizeof(ch_pkt), &src, 1005u,
                                  on_dtls, nullptr, &dtls_delivered);
    }
    TEST_REQUIRE(ice_a->early_hello_count == PEER_ICE_MAX_EARLY_HELLOS);
    TEST_REQUIRE(dtls_delivered.empty());

    /* Complete mutual HMAC ICE nomination and verify ONLY addr_b's early ClientHello drains! */
    peer_ice_candidate_t cand_b{};
    cand_b.addr = addr_b;
    cand_b.priority = 2130706431u;
    cand_b.type = PEER_ICE_CAND_HOST;
    TEST_REQUIRE(peer_ice_add_remote_candidate(ice_a, &cand_b) == 0);
    TEST_REQUIRE(ice_a->pair_count == 1u);

    /* Simulate outbound check + valid inbound Binding Request & Binding Response signed with real keys. */
    uint8_t valid_req[256];
    size_t valid_req_len = 0;
    uint8_t b_tx[12];
    TEST_REQUIRE(peer_stun_build_binding_request(
                     valid_req, sizeof(valid_req), &valid_req_len, b_tx, uname,
                     ice_a->local_upwd, cand_b.priority, false,
                     ice_b->tie_breaker, false) == 0);
    peer_ice_process_datagram(ice_a, valid_req, valid_req_len, &addr_b, 1010u,
                              on_dtls, nullptr, &dtls_delivered);
    TEST_REQUIRE(dtls_delivered.empty()); /* Still not nominated until outbound response HMAC verified! */

    /* Mark pair pending tx and feed valid Binding Response signed with ice_b->local_upwd. */
    uint8_t a_tx[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    std::memcpy(ice_a->pairs[0].last_tx_id, a_tx, 12u);
    ice_a->pairs[0].has_pending_tx = 1u;
    ice_a->pairs[0].tx_sent_use_cand = 1u;
    uint8_t valid_resp[128];
    size_t valid_resp_len = 0;
    TEST_REQUIRE(peer_stun_build_binding_response(
                     valid_resp, sizeof(valid_resp), &valid_resp_len, a_tx,
                     &addr_b, ice_b->local_upwd) == 0);
    peer_ice_process_datagram(ice_a, valid_resp, valid_resp_len, &addr_b, 1012u,
                              on_dtls, nullptr, &dtls_delivered);

    TEST_REQUIRE(ice_a->nominated == 1u);
    TEST_REQUIRE(ice_a->early_hellos_drained == 1u);
    TEST_REQUIRE(ice_a->early_hellos_dropped == 1u);
    TEST_REQUIRE(dtls_delivered.size() == 1u);

    peer_ice_deinit(ice_a);
    peer_ice_deinit(ice_b);
    peer_pal_free(ice_a);
    peer_pal_free(ice_b);

    /* 3. DTLS 1.2 anti-replay & tampered ciphertext rejection test. */
    peer_dtls_t *cli = static_cast<peer_dtls_t *>(peer_pal_calloc(1, sizeof(peer_dtls_t)));
    peer_dtls_t *srv = static_cast<peer_dtls_t *>(peer_pal_calloc(1, sizeof(peer_dtls_t)));
    TEST_REQUIRE(peer_dtls_init(cli) == 0);
    TEST_REQUIRE(peer_dtls_init(srv) == 0);
    TEST_REQUIRE(peer_dtls_set_expected_fingerprint(cli, srv->local_fingerprint) == 0);
    TEST_REQUIRE(peer_dtls_set_expected_fingerprint(srv, cli->local_fingerprint) == 0);

    struct WireTap {
        peer_dtls_t                 *dst;
        std::vector<std::vector<uint8_t>> app_records;
        static int Tx(void *ctx, const uint8_t *data, size_t len) {
            auto *tap = static_cast<WireTap *>(ctx);
            if (len > 0 && data[0] == 23u) {
                tap->app_records.emplace_back(data, data + len);
            }
            (void)peer_dtls_feed_packet(tap->dst, data, len);
            return static_cast<int>(len);
        }
    };
    WireTap cli_to_srv{srv, {}};
    WireTap srv_to_cli{cli, {}};

    TEST_REQUIRE(peer_dtls_start(cli, true, false, &addr_b, &WireTap::Tx,
                                 &cli_to_srv) == 0);
    TEST_REQUIRE(peer_dtls_start(srv, false, false, &addr_b, &WireTap::Tx,
                                 &srv_to_cli) == 0);

    for (int step = 0; step < 32 &&
                       (cli->state != PEER_DTLS_STATE_CONNECTED ||
                        srv->state != PEER_DTLS_STATE_CONNECTED);
         ++step) {
        TEST_REQUIRE(peer_dtls_step(cli, nullptr, nullptr) == 0);
        TEST_REQUIRE(peer_dtls_step(srv, nullptr, nullptr) == 0);
    }
    TEST_REQUIRE(cli->state == PEER_DTLS_STATE_CONNECTED);
    TEST_REQUIRE(srv->state == PEER_DTLS_STATE_CONNECTED);

    std::vector<std::string> rx_msgs;
    auto on_app = [](void *ctx, const uint8_t *data, size_t len) {
        auto *out = static_cast<std::vector<std::string> *>(ctx);
        out->emplace_back(reinterpret_cast<const char *>(data), len);
    };

    const char *hello = "dtls-authenticated-payload";
    TEST_REQUIRE(peer_dtls_send(cli, reinterpret_cast<const uint8_t *>(hello),
                                std::strlen(hello)) > 0);
    TEST_REQUIRE(peer_dtls_step(srv, on_app, &rx_msgs) == 0);
    TEST_REQUIRE(rx_msgs.size() == 1u && rx_msgs[0] == hello);
    TEST_REQUIRE(cli_to_srv.app_records.size() == 1u);

    /* Replay the exact captured encrypted DTLS ApplicationData record 3 times + 1 tampered MAC copy. */
    std::vector<uint8_t> captured = cli_to_srv.app_records[0];
    for (int r = 0; r < 3; ++r) {
        TEST_REQUIRE(peer_dtls_feed_packet(srv, captured.data(),
                                           captured.size()) == 0);
        TEST_REQUIRE(peer_dtls_step(srv, on_app, &rx_msgs) == 0);
    }
    std::vector<uint8_t> tampered_rec = captured;
    tampered_rec.back() ^= 0xFFu;
    TEST_REQUIRE(peer_dtls_feed_packet(srv, tampered_rec.data(),
                                       tampered_rec.size()) == 0);
    TEST_REQUIRE(peer_dtls_step(srv, on_app, &rx_msgs) == 0);

    /* Zero replayed or forged records may be delivered to SCTP! */
    TEST_REQUIRE(rx_msgs.size() == 1u);

    peer_dtls_deinit(cli);
    peer_dtls_deinit(srv);
    peer_pal_free(cli);
    peer_pal_free(srv);
}

void TestOversizedDcepDropUntilEorRecoveryAndFragmentedControlRejection() {
    struct SctpPair {
        peer_sctp_t a{};
        peer_sctp_t b{};
        std::vector<std::vector<uint8_t>> a_to_b;
        std::vector<std::vector<uint8_t>> b_to_a;
        std::vector<std::string>          b_open_labels;
        std::vector<std::vector<uint8_t>> b_messages;

        static int TxA(void *ctx, const uint8_t *pkt, size_t len) {
            auto *p = static_cast<SctpPair *>(ctx);
            p->a_to_b.emplace_back(pkt, pkt + len);
            return static_cast<int>(len);
        }
        static int TxB(void *ctx, const uint8_t *pkt, size_t len) {
            auto *p = static_cast<SctpPair *>(ctx);
            p->b_to_a.emplace_back(pkt, pkt + len);
            return static_cast<int>(len);
        }
        static void OnOpenB(void *ctx, const char *label, uint16_t) {
            auto *p = static_cast<SctpPair *>(ctx);
            p->b_open_labels.emplace_back(label);
        }
        static void OnDataB(void *ctx, esp_peer_data_channel_type_t, uint16_t,
                            const uint8_t *data, size_t len) {
            auto *p = static_cast<SctpPair *>(ctx);
            p->b_messages.emplace_back(data, data + len);
        }
        void Pump() {
            bool moved = true;
            while (moved) {
                moved = false;
                while (!a_to_b.empty()) {
                    auto pkt = std::move(a_to_b.front());
                    a_to_b.erase(a_to_b.begin());
                    peer_sctp_feed_packet(&b, pkt.data(), pkt.size());
                    moved = true;
                }
                while (!b_to_a.empty()) {
                    auto pkt = std::move(b_to_a.front());
                    b_to_a.erase(b_to_a.begin());
                    peer_sctp_feed_packet(&a, pkt.data(), pkt.size());
                    moved = true;
                }
            }
        }
    };

    auto *pair = new SctpPair();
    peer_sctp_callbacks_t cbs_a{};
    cbs_a.tx_pkt = &SctpPair::TxA;
    cbs_a.cb_ctx = pair;

    peer_sctp_callbacks_t cbs_b{};
    cbs_b.tx_pkt = &SctpPair::TxB;
    cbs_b.on_channel_open = &SctpPair::OnOpenB;
    cbs_b.on_data = &SctpPair::OnDataB;
    cbs_b.cb_ctx = pair;

    TEST_REQUIRE(peer_sctp_init(&pair->a, 256 * 1024, 65536, &cbs_a) == 0);
    TEST_REQUIRE(peer_sctp_init(&pair->b, 256 * 1024, 65536, &cbs_b) == 0);
    TEST_REQUIRE(peer_sctp_start(&pair->a, true, 5000, 5000, 65536) == 0);
    TEST_REQUIRE(peer_sctp_start(&pair->b, false, 5000, 5000, 65536) == 0);
    pair->Pump();
    TEST_REQUIRE(pair->a.state == PEER_SCTP_STATE_ESTABLISHED);
    TEST_REQUIRE(pair->b.state == PEER_SCTP_STATE_ESTABLISHED);

    /* Helper to craft a raw valid-CRC32c SCTP DATA chunk from A -> B advancing A's TSN cleanly. */
    auto inject_raw_data_chunk = [&](uint8_t flags, uint16_t sid, uint16_t ssn,
                                     uint32_t ppid, const uint8_t *payload,
                                     size_t plen) {
        uint32_t tsn = pair->a.next_tsn++;
        size_t clen = 16u + plen;
        size_t padded = (clen + 3u) & ~static_cast<size_t>(3u);
        std::vector<uint8_t> pkt(12u + padded, 0u);
        peer_put16_be(pkt.data(), 5000u);
        peer_put16_be(pkt.data() + 2u, 5000u);
        peer_put32_be(pkt.data() + 4u, pair->a.remote_vtag);
        pkt[12] = 0u; /* DATA */
        pkt[13] = flags;
        peer_put16_be(pkt.data() + 14u, static_cast<uint16_t>(clen));
        peer_put32_be(pkt.data() + 16u, tsn);
        peer_put16_be(pkt.data() + 20u, sid);
        peer_put16_be(pkt.data() + 22u, ssn);
        peer_put32_be(pkt.data() + 24u, ppid);
        std::memcpy(pkt.data() + 28u, payload, plen);
        uint32_t crc = peer_sctp_crc32c(pkt.data(), pkt.size());
        pkt[8] = static_cast<uint8_t>(crc & 0xFFu);
        pkt[9] = static_cast<uint8_t>((crc >> 8) & 0xFFu);
        pkt[10] = static_cast<uint8_t>((crc >> 16) & 0xFFu);
        pkt[11] = static_cast<uint8_t>((crc >> 24) & 0xFFu);
        peer_sctp_feed_packet(&pair->b, pkt.data(), pkt.size());
        pair->Pump();
    };

    /* 1. Inject fragmented DCEP control message (PPID=50 with B=1,E=0): must be rejected! */
    uint8_t fake_open[16] = {0x03, 0x00, 0, 0, 0, 0, 0, 0, 0, 4, 0, 0, 'e', 'v', 'i', 'l'};
    inject_raw_data_chunk(0x02u /* B=1, E=0 */, 2u, 0u, PEER_SCTP_PPID_DCEP,
                          fake_open, sizeof(fake_open));
    inject_raw_data_chunk(0x01u /* B=0, E=1 */, 2u, 0u, PEER_SCTP_PPID_DCEP,
                          fake_open, 4u);
    TEST_REQUIRE(pair->b.dcep_protocol_errors >= 2u);
    TEST_REQUIRE(pair->b_open_labels.empty());

    /* 2. Open valid DataChannel on stream 0, send 16 KiB valid message #1. */
    char ch_name[] = "screen-jpeg";
    esp_peer_data_channel_cfg_t ch_cfg{};
    ch_cfg.type = ESP_PEER_DATA_CHANNEL_RELIABLE;
    ch_cfg.ordered = true;
    ch_cfg.label = ch_name;
    uint16_t sid = 99u;
    TEST_REQUIRE(peer_sctp_create_channel(&pair->a, &ch_cfg, &sid) ==
                 ESP_PEER_ERR_NONE);
    TEST_REQUIRE(sid == 0u);
    pair->Pump();
    TEST_REQUIRE(pair->b_open_labels.size() == 1u &&
                 pair->b_open_labels[0] == "screen-jpeg");

    std::vector<uint8_t> msg1(16384u, 0x41u);
    TEST_REQUIRE(peer_sctp_send_data(&pair->a, sid, ESP_PEER_DATA_CHANNEL_DATA,
                                     msg1.data(), msg1.size()) ==
                 ESP_PEER_ERR_NONE);
    pair->Pump();
    TEST_REQUIRE(pair->b_messages.size() == 1u && pair->b_messages[0] == msg1);

    /* 3. Inject 70 KiB (70 * 1024 = 71,680 B > 64 KiB) fragmented message across 70 chunks! */
    std::vector<uint8_t> frag(1024u, 0xEEu);
    uint16_t oversize_ssn = pair->a.channels[0].next_ssn++;
    for (int i = 0; i < 70; ++i) {
        uint8_t flags = (i == 0) ? 0x02u : ((i == 69) ? 0x01u : 0x00u);
        inject_raw_data_chunk(flags, sid, oversize_ssn, PEER_SCTP_PPID_BINARY,
                              frag.data(), frag.size());
    }
    /* Sync A's SACK state. */
    TEST_REQUIRE(peer_sctp_step(&pair->b, peer_pal_time_ms() + 50u) == 0);
    pair->Pump();

    TEST_REQUIRE(pair->b.oversized_drops == 1u);
    TEST_REQUIRE(pair->b_messages.size() == 1u); /* 0 bytes of 70 KiB message delivered! */
    TEST_REQUIRE(pair->b.state == PEER_SCTP_STATE_ESTABLISHED);

    /* 4. Immediately send valid 20 KiB message #2 after EOR recovery and verify exact delivery! */
    std::vector<uint8_t> msg2(20480u);
    for (size_t i = 0; i < msg2.size(); ++i) {
        msg2[i] = static_cast<uint8_t>((i * 29u + 5u) & 0xFFu);
    }
    TEST_REQUIRE(peer_sctp_send_data(&pair->a, sid, ESP_PEER_DATA_CHANNEL_DATA,
                                     msg2.data(), msg2.size()) ==
                 ESP_PEER_ERR_NONE);
    pair->Pump();
    TEST_REQUIRE(pair->b_messages.size() == 2u);
    TEST_REQUIRE(pair->b_messages[1] == msg2);

    peer_sctp_deinit(&pair->a);
    peer_sctp_deinit(&pair->b);
    delete pair;
}

struct WakeThreadCtx {
    esp_peer_handle_t   peer;
    std::atomic<bool>   entered{false};
    std::atomic<bool>   stop{false};
    std::atomic<size_t> wake_count{0};
};

void *WakeOwnerThread(void *arg) {
    auto *ctx = static_cast<WakeThreadCtx *>(arg);
    do {
        ctx->entered.store(true, std::memory_order_release);
        int rc = esp_peer_wait_event(ctx->peer, 2000u);
        TEST_REQUIRE(rc == ESP_PEER_ERR_NONE);
        ctx->wake_count.fetch_add(1u, std::memory_order_relaxed);
    } while (!ctx->stop.load(std::memory_order_acquire));
    return nullptr;
}

void TestWakeupPrimitiveNoTaskNotifySlotZeroAndSourceAudit() {
    /* 1. Verify esp_peer_wait_event + pthread_join coexistence across 24 cycles. */
    for (int i = 0; i < 24; ++i) {
        TestPeerNode node{"wake-node"};
        node.Open(ESP_PEER_ROLE_CONTROLLING, true);
        TEST_REQUIRE(esp_peer_new_connection(node.handle) == ESP_PEER_ERR_NONE);

        WakeThreadCtx wctx{};
        wctx.peer = node.handle;
        pthread_t th{};
        TEST_REQUIRE(pthread_create(&th, nullptr, &WakeOwnerThread, &wctx) == 0);
        while (!wctx.entered.load(std::memory_order_acquire)) {
            sched_yield();
        }

        const char *cand = "candidate:1 1 udp 2130706431 127.0.0.1 54321 typ host";
        esp_peer_msg_t msg{ESP_PEER_MSG_TYPE_CANDIDATE,
                           reinterpret_cast<uint8_t *>(const_cast<char *>(cand)),
                           static_cast<int>(std::strlen(cand))};
        wctx.stop.store(true, std::memory_order_release);
        TEST_REQUIRE(esp_peer_send_msg(node.handle, &msg) == ESP_PEER_ERR_NONE);
        (void)esp_peer_disconnect(node.handle);

        TEST_REQUIRE(pthread_join(th, nullptr) == 0);
        TEST_REQUIRE(wctx.wake_count.load() >= 1u);
    }

    /* 2. Audit rodakos_modules/esp_peer directory for zero binary archives, zero Slot-0 TaskNotify, and zero private MbedTLS glue. */
    namespace fs = std::filesystem;
    const fs::path root(RODAKOS_ESP_PEER_DIR);
    TEST_REQUIRE(fs::is_directory(root));
    size_t c_file_count = 0;
    for (const auto &entry : fs::recursive_directory_iterator(root)) {
        if (!entry.is_regular_file()) {
            continue;
        }
        const std::string ext = entry.path().extension().string();
        TEST_REQUIRE(ext != ".a" && ext != ".so" && ext != ".lib" &&
                     ext != ".o" && ext != ".obj");
        if (ext == ".c" || ext == ".h" || ext == ".txt" || ext == ".yml") {
            if (ext == ".c") {
                ++c_file_count;
            }
            std::ifstream in(entry.path(), std::ios::binary);
            std::string content((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
            /* Strip comments not needed: even comments must not use TaskNotify or private identifiers in code. */
            TEST_REQUIRE(content.find("xTaskNotify") == std::string::npos);
            TEST_REQUIRE(content.find("ulTaskNotify") == std::string::npos);
            TEST_REQUIRE(content.find("vTaskNotify") == std::string::npos);
            TEST_REQUIRE(content.find("MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS") ==
                         std::string::npos);
            TEST_REQUIRE(content.find("Espressif-Modified-MIT") ==
                         std::string::npos);
        }
    }
    TEST_REQUIRE(c_file_count >= 8u);
}

size_t CountOpenFileDescriptors() {
    DIR *dir = opendir("/proc/self/fd");
    TEST_REQUIRE(dir != nullptr);
    size_t count = 0;
    while (readdir(dir) != nullptr) {
        ++count;
    }
    closedir(dir);
    return count;
}

void TestHundredRoundLifecycleZeroMemoryAndZeroFdLeak() {
    esp_peer_set_local_ipv4_override("127.0.0.1");
    TEST_REQUIRE(esp_peer_pre_generate_cert() == ESP_PEER_ERR_NONE);

    /* Warm up MbedTLS / PSA internal one-time tables before recording baseline fd count. */
    {
        TestPeerNode warm{"warm"};
        warm.Open(ESP_PEER_ROLE_CONTROLLING, true);
        TEST_REQUIRE(esp_peer_new_connection(warm.handle) == ESP_PEER_ERR_NONE);
    }
    const size_t baseline_fds = CountOpenFileDescriptors();

    for (int round = 0; round < 100; ++round) {
        TestPeerNode offerer{"stress-o"};
        TestPeerNode answerer{"stress-a"};
        offerer.AddAutoChannel("camera-jpeg", ESP_PEER_DATA_CHANNEL_RELIABLE,
                               true);

        offerer.Open(ESP_PEER_ROLE_CONTROLLING, true);
        answerer.Open(ESP_PEER_ROLE_CONTROLLED, true);

        TEST_REQUIRE(esp_peer_new_connection(offerer.handle) ==
                     ESP_PEER_ERR_NONE);
        TEST_REQUIRE(esp_peer_new_connection(answerer.handle) ==
                     ESP_PEER_ERR_NONE);

        DeliverSignaling(offerer, answerer);
        DeliverSignaling(answerer, offerer);

        uint64_t deadline = peer_pal_time_ms() + 5000u;
        while (offerer.open_channels.empty() ||
               answerer.open_channels.empty()) {
            TEST_REQUIRE(peer_pal_time_ms() < deadline);
            TEST_REQUIRE(esp_peer_main_loop(offerer.handle) ==
                         ESP_PEER_ERR_NONE);
            TEST_REQUIRE(esp_peer_main_loop(answerer.handle) ==
                         ESP_PEER_ERR_NONE);
        }

        uint8_t payload[64];
        std::memset(payload, static_cast<int>(round & 0xFF), sizeof(payload));
        esp_peer_data_frame_t frame{};
        frame.type = ESP_PEER_DATA_CHANNEL_DATA;
        frame.stream_id = 0u;
        frame.data = payload;
        frame.size = sizeof(payload);
        TEST_REQUIRE(esp_peer_send_data(offerer.handle, &frame) ==
                     ESP_PEER_ERR_NONE);

        deadline = peer_pal_time_ms() + 3000u;
        while (answerer.received.empty()) {
            TEST_REQUIRE(peer_pal_time_ms() < deadline);
            TEST_REQUIRE(esp_peer_main_loop(offerer.handle) ==
                         ESP_PEER_ERR_NONE);
            TEST_REQUIRE(esp_peer_main_loop(answerer.handle) ==
                         ESP_PEER_ERR_NONE);
        }
        TEST_REQUIRE(answerer.received[0].bytes.size() == sizeof(payload));

        TEST_REQUIRE(esp_peer_disconnect(offerer.handle) == ESP_PEER_ERR_NONE);
        offerer.Close();
        answerer.Close();
    }

    const size_t final_fds = CountOpenFileDescriptors();
    TEST_REQUIRE(final_fds == baseline_fds);
}

uint64_t NextRng(uint64_t &state) {
    state ^= state >> 12;
    state ^= state << 25;
    state ^= state >> 27;
    return state * 2685821657736338717ULL;
}

void TestDeterministicMalformedCorpusFuzz() {
    uint64_t rng = 0x524F44414B313232ULL;

    /* 1. STUN parser & verifier corpus + 600 mutated vectors. */
    uint8_t valid_stun[256];
    size_t valid_stun_len = 0;
    uint8_t tx[12];
    TEST_REQUIRE(peer_stun_build_binding_request(
                     valid_stun, sizeof(valid_stun), &valid_stun_len, tx,
                     "remUfrag:locUfrag", "Password1234567890123456",
                     2130706431u, true, 0x1122334455667788ULL, true) == 0);

    for (int i = 0; i < 600; ++i) {
        size_t len = static_cast<size_t>(NextRng(rng) % 300u);
        std::vector<uint8_t> buf(len);
        if (i < 400 && len > 0) {
            size_t copy_n = std::min(len, valid_stun_len);
            std::memcpy(buf.data(), valid_stun, copy_n);
            size_t edits = 1u + static_cast<size_t>(NextRng(rng) % 4u);
            for (size_t e = 0; e < edits; ++e) {
                buf[NextRng(rng) % len] ^=
                    static_cast<uint8_t>(1u + (NextRng(rng) % 255u));
            }
        } else {
            for (size_t k = 0; k < len; ++k) {
                buf[k] = static_cast<uint8_t>(NextRng(rng) & 0xFFu);
            }
        }
        peer_stun_msg_t parsed{};
        if (peer_stun_parse(buf.data(), buf.size(), &parsed) == 0) {
            (void)peer_stun_verify(buf.data(), buf.size(), &parsed,
                                   "Password1234567890123456");
        }
    }

    /* 2. SDP & Candidate parser corpus + 600 mutated vectors. */
    const std::string base_sdp =
        "v=0\r\n"
        "o=- 12345 2 IN IP4 127.0.0.1\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "a=group:BUNDLE 0\r\n"
        "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "a=ice-ufrag:abcd1234efgh5678\r\n"
        "a=ice-pwd:abcdefghijklmnopqrstuvwx12345678\r\n"
        "a=fingerprint:sha-256 "
        "AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99:"
        "AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99\r\n"
        "a=setup:active\r\n"
        "a=mid:0\r\n"
        "a=sctp-port:5000\r\n"
        "a=max-message-size:65536\r\n"
        "a=candidate:1 1 udp 2130706431 192.168.1.10 51234 typ host\r\n";

    const char *sdp_edge_corpus[] = {
        "",
        "v=1\r\n",
        "v=0\r\no=-\r\ns=-\r\nt=0 0\r\nm=application 0 UDP/DTLS/SCTP webrtc-datachannel\r\n",
        "v=0\r\no=- 1 1 IN IP4 0.0.0.0\r\ns=-\r\nt=0 0\r\na=ice-mismatch\r\n",
        "candidate:1 1 udp 0 127.0.0.1 0 typ host",
        "candidate:1 1 udp 999 999.999.999.999 5000 typ host",
        "candidate:1 1 udp 999 010.0.0.1 5000 typ host",
        "candidate:1 1 udp 999 224.0.0.1 5000 typ host",
    };
    for (const char *edge : sdp_edge_corpus) {
        auto *desc = static_cast<peer_sdp_desc_t *>(
            peer_pal_malloc(sizeof(peer_sdp_desc_t)));
        TEST_REQUIRE(peer_sdp_parse(edge, std::strlen(edge), desc) != 0);
        peer_pal_free(desc);
        peer_ice_candidate_t c{};
        TEST_REQUIRE(peer_sdp_parse_candidate(edge, std::strlen(edge), &c) != 0);
    }

    auto *desc =
        static_cast<peer_sdp_desc_t *>(peer_pal_malloc(sizeof(peer_sdp_desc_t)));
    TEST_REQUIRE(peer_sdp_parse(base_sdp.data(), base_sdp.size(), desc) == 0);
    for (int i = 0; i < 600; ++i) {
        std::string mut = base_sdp;
        size_t op = static_cast<size_t>(NextRng(rng) % 4u);
        if (op == 0 && !mut.empty()) {
            mut.resize(static_cast<size_t>(NextRng(rng) % mut.size()));
        } else if (op == 1) {
            size_t edits = 1u + static_cast<size_t>(NextRng(rng) % 6u);
            for (size_t e = 0; e < edits; ++e) {
                mut[NextRng(rng) % mut.size()] =
                    static_cast<char>(NextRng(rng) & 0xFFu);
            }
        } else if (op == 2) {
            mut.insert(NextRng(rng) % mut.size(), 1200u, 'X');
        } else {
            peer_ice_candidate_t cand{};
            std::string cand_mut =
                "a=candidate:1 1 udp 2130706431 192.168.1.10 51234 typ host";
            cand_mut[NextRng(rng) % cand_mut.size()] =
                static_cast<char>(NextRng(rng) & 0xFFu);
            (void)peer_sdp_parse_candidate(cand_mut.data(), cand_mut.size(),
                                           &cand);
        }
        (void)peer_sdp_parse(mut.data(), mut.size(), desc);
    }
    peer_pal_free(desc);

    /* 3. SCTP/DCEP packet parser fuzzing (with valid CRC-32c recomputed on 50% of inputs!). */
    peer_sctp_t *sctp =
        static_cast<peer_sctp_t *>(peer_pal_calloc(1, sizeof(peer_sctp_t)));
    peer_sctp_callbacks_t cbs{};
    cbs.tx_pkt = [](void *, const uint8_t *, size_t len) {
        return static_cast<int>(len);
    };
    TEST_REQUIRE(peer_sctp_init(sctp, 65536, 65536, &cbs) == 0);
    sctp->state = PEER_SCTP_STATE_ESTABLISHED;
    sctp->local_port = 5000u;
    sctp->remote_port = 5000u;
    sctp->remote_vtag = 0xCAFEBABEu;
    sctp->cum_tsn_ack = 1000u;
    sctp->has_remote_tsn = 1u;

    for (int i = 0; i < 600; ++i) {
        size_t plen = 12u + static_cast<size_t>(NextRng(rng) % 256u);
        std::vector<uint8_t> pkt(plen);
        for (size_t k = 0; k < plen; ++k) {
            pkt[k] = static_cast<uint8_t>(NextRng(rng) & 0xFFu);
        }
        if ((i & 1) == 0 && plen >= 16u) {
            peer_put16_be(pkt.data(), 5000u);
            peer_put16_be(pkt.data() + 2u, 5000u);
            uint32_t vtag = (pkt[12] == 1u) ? 0u : sctp->local_vtag;
            peer_put32_be(pkt.data() + 4u, vtag);
            std::memset(pkt.data() + 8u, 0, 4u);
            uint32_t crc = peer_sctp_crc32c(pkt.data(), pkt.size());
            pkt[8] = static_cast<uint8_t>(crc & 0xFFu);
            pkt[9] = static_cast<uint8_t>((crc >> 8) & 0xFFu);
            pkt[10] = static_cast<uint8_t>((crc >> 16) & 0xFFu);
            pkt[11] = static_cast<uint8_t>((crc >> 24) & 0xFFu);
        }
        peer_sctp_feed_packet(sctp, pkt.data(), pkt.size());
        if (sctp->state == PEER_SCTP_STATE_FAILED ||
            sctp->state == PEER_SCTP_STATE_CLOSED) {
            sctp->state = PEER_SCTP_STATE_ESTABLISHED;
        }
    }
    peer_sctp_deinit(sctp);
    peer_pal_free(sctp);
}

}  // namespace

int main() {
    std::printf("[1/7] TestPosixLoopbackDisplay20KbAndControl...\n");
    TestPosixLoopbackDisplay20KbAndControl();

    std::printf("[2/7] TestCameraSingleChannelStreamZeroRouting...\n");
    TestCameraSingleChannelStreamZeroRouting();

    std::printf("[3/7] TestTrickleIceIncrementalAndBoundedQueue...\n");
    TestTrickleIceIncrementalAndBoundedQueue();

    std::printf("[4/7] TestDtlsFingerprintMismatchZeroBytesDelivered...\n");
    TestDtlsFingerprintMismatchZeroBytesDelivered();

    std::printf("[5/7] TestRfc7983DemuxEarlyClientHelloCapAndReplayRejection...\n");
    TestRfc7983DemuxEarlyClientHelloCapAndReplayRejection();

    std::printf("[6/7] TestOversizedDcepDropUntilEorRecoveryAndFragmentedControlRejection...\n");
    TestOversizedDcepDropUntilEorRecoveryAndFragmentedControlRejection();

    std::printf("[7/7] TestWakeupAndHundredRoundStressAndMalformedFuzz...\n");
    TestWakeupPrimitiveNoTaskNotifySlotZeroAndSourceAudit();
    TestHundredRoundLifecycleZeroMemoryAndZeroFdLeak();
    TestDeterministicMalformedCorpusFuzz();

    std::printf("All WebRTC peer Host ASan/UBSan/LSan tests passed!\n");
    return 0;
}
