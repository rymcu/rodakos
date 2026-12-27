/*
 * SPDX-FileCopyrightText: 2026 RodakOS Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "peer_default.h"

#include <string.h>

static const char *TAG = "peer_default";

#define PEER_DEFAULT_MAGIC 0x52445052u /* 'RDPR' */

typedef struct {
    uint32_t                 magic;
    esp_peer_cfg_t           cfg;
    esp_peer_default_cfg_t   extra;
    esp_peer_ice_server_cfg_t *servers;
    size_t                   server_num;

    peer_pal_wakeup_t        wakeup;
    peer_ice_t               ice;
    peer_dtls_t              dtls;
    peer_sctp_t              sctp;

    bool                     is_dtls_client;
    uint16_t                 remote_sctp_port;
    uint32_t                 remote_max_msg;
    char                     sdp_mid[64];

    uint8_t                  started;
    uint8_t                  remote_sdp_set;
    uint8_t                  dtls_started;
    uint8_t                  dtls_connected_emitted;
    uint8_t                  sctp_started;
    uint8_t                  disconnected;
    uint8_t                  failed;
    uint8_t                  closing;
} peer_default_session_t;

static peer_default_session_t *as_session(esp_peer_handle_t handle)
{
    peer_default_session_t *s = (peer_default_session_t *)handle;
    if (s == NULL || s->magic != PEER_DEFAULT_MAGIC) {
        return NULL;
    }
    return s;
}

static char *dup_str_psram(const char *src)
{
    if (src == NULL) {
        return NULL;
    }
    size_t len = strlen(src);
    char *copy = (char *)peer_pal_malloc(len + 1u);
    if (copy != NULL) {
        memcpy(copy, src, len + 1u);
    }
    return copy;
}

static void free_copied_servers(peer_default_session_t *s)
{
    if (s->servers != NULL) {
        for (size_t i = 0; i < s->server_num; ++i) {
            peer_pal_free(s->servers[i].stun_url);
            peer_pal_free(s->servers[i].user);
            peer_pal_free(s->servers[i].psw);
        }
        peer_pal_free(s->servers);
        s->servers = NULL;
    }
    s->server_num = 0;
}

static int copy_servers(peer_default_session_t *s,
                        const esp_peer_ice_server_cfg_t *list, size_t num)
{
    free_copied_servers(s);
    if (list == NULL || num == 0) {
        return ESP_PEER_ERR_NONE;
    }
    s->servers = (esp_peer_ice_server_cfg_t *)peer_pal_calloc(
        num, sizeof(esp_peer_ice_server_cfg_t));
    if (s->servers == NULL) {
        return ESP_PEER_ERR_NO_MEM;
    }
    s->server_num = num;
    for (size_t i = 0; i < num; ++i) {
        if (list[i].stun_url != NULL) {
            s->servers[i].stun_url = dup_str_psram(list[i].stun_url);
            if (s->servers[i].stun_url == NULL) {
                free_copied_servers(s);
                return ESP_PEER_ERR_NO_MEM;
            }
        }
        if (list[i].user != NULL) {
            s->servers[i].user = dup_str_psram(list[i].user);
        }
        if (list[i].psw != NULL) {
            s->servers[i].psw = dup_str_psram(list[i].psw);
        }
    }
    return ESP_PEER_ERR_NONE;
}

static void emit_state(peer_default_session_t *s, esp_peer_state_t st)
{
    if (s != NULL && !s->closing && s->cfg.on_state != NULL) {
        (void)s->cfg.on_state(st, s->cfg.ctx);
    }
}

static void emit_sdp_msg(peer_default_session_t *s, char *sdp, size_t sdp_len)
{
    if (s != NULL && !s->closing && s->cfg.on_msg != NULL) {
        esp_peer_msg_t msg;
        msg.type = ESP_PEER_MSG_TYPE_SDP;
        msg.data = (uint8_t *)sdp;
        msg.size = (int)sdp_len;
        (void)s->cfg.on_msg(&msg, s->cfg.ctx);
    }
}

static int on_dtls_tx_over_ice(void *ctx, const uint8_t *data, size_t len)
{
    peer_default_session_t *s = (peer_default_session_t *)ctx;
    if (s == NULL) {
        return -1;
    }
    return peer_ice_send_nominated(&s->ice, data, len);
}

static int on_sctp_tx_over_dtls(void *ctx, const uint8_t *pkt, size_t len)
{
    peer_default_session_t *s = (peer_default_session_t *)ctx;
    if (s == NULL) {
        return -1;
    }
    return peer_dtls_send(&s->dtls, pkt, len);
}

static void on_sctp_connected(void *ctx)
{
    peer_default_session_t *s = (peer_default_session_t *)ctx;
    if (s == NULL || s->closing || s->disconnected) {
        return;
    }
    emit_state(s, ESP_PEER_STATE_DATA_CHANNEL_CONNECTED);
    if (!s->disconnected && !s->closing && s->cfg.enable_data_channel &&
        !s->cfg.manual_ch_create &&
        s->cfg.role == ESP_PEER_ROLE_CONTROLLING) {
        char default_label[] = "esp-data";
        esp_peer_data_channel_cfg_t dcfg;
        memset(&dcfg, 0, sizeof(dcfg));
        dcfg.type = ESP_PEER_DATA_CHANNEL_RELIABLE;
        dcfg.ordered = true;
        dcfg.label = default_label;
        (void)peer_sctp_create_channel(&s->sctp, &dcfg, NULL);
    }
}

static void on_sctp_channel_open(void *ctx, const char *label,
                                 uint16_t stream_id)
{
    peer_default_session_t *s = (peer_default_session_t *)ctx;
    if (s == NULL || s->closing || s->disconnected) {
        return;
    }
    if (s->cfg.on_channel_open != NULL) {
        esp_peer_data_channel_info_t info;
        info.label = label;
        info.stream_id = stream_id;
        (void)s->cfg.on_channel_open(&info, s->cfg.ctx);
    }
    if (!s->disconnected && !s->closing) {
        emit_state(s, ESP_PEER_STATE_DATA_CHANNEL_OPENED);
    }
}

static void on_sctp_channel_close(void *ctx, const char *label,
                                  uint16_t stream_id)
{
    peer_default_session_t *s = (peer_default_session_t *)ctx;
    if (s == NULL || s->closing) {
        return;
    }
    if (s->cfg.on_channel_close != NULL) {
        esp_peer_data_channel_info_t info;
        info.label = label;
        info.stream_id = stream_id;
        (void)s->cfg.on_channel_close(&info, s->cfg.ctx);
    }
    if (!s->closing) {
        emit_state(s, ESP_PEER_STATE_DATA_CHANNEL_CLOSED);
    }
}

static void on_sctp_data(void *ctx, esp_peer_data_channel_type_t type,
                         uint16_t stream_id, const uint8_t *data, size_t len)
{
    peer_default_session_t *s = (peer_default_session_t *)ctx;
    if (s == NULL || s->closing || s->disconnected) {
        return;
    }
    if (s->cfg.on_data != NULL) {
        esp_peer_data_frame_t frame;
        frame.type = type;
        frame.stream_id = stream_id;
        frame.data = (uint8_t *)data;
        frame.size = (int)len;
        (void)s->cfg.on_data(&frame, s->cfg.ctx);
    }
}

static void on_dtls_app_rx(void *ctx, const uint8_t *data, size_t len)
{
    peer_default_session_t *s = (peer_default_session_t *)ctx;
    if (s == NULL || !s->sctp_started || s->disconnected || s->closing || s->failed) {
        return;
    }
    /* A passive endpoint also starts in CLOSED while waiting for INIT. */
    bool established = s->sctp.state == PEER_SCTP_STATE_ESTABLISHED;
    peer_sctp_feed_packet(&s->sctp, data, len);
    if (established && s->sctp.state == PEER_SCTP_STATE_CLOSED &&
        !s->disconnected && !s->closing) {
        s->disconnected = 1u;
        emit_state(s, ESP_PEER_STATE_DATA_CHANNEL_DISCONNECTED);
    }
}

static int ensure_dtls_started(peer_default_session_t *s)
{
    if (s->dtls_started) {
        return 0;
    }
    if (!s->ice.nominated || !s->remote_sdp_set || s->disconnected || s->failed) {
        return -1;
    }
    emit_state(s, ESP_PEER_STATE_PAIRED);
    if (s->disconnected || s->closing) {
        return -1;
    }
    emit_state(s, ESP_PEER_STATE_CONNECTING);
    if (s->disconnected || s->closing) {
        return -1;
    }

    bool enable_srtp = (s->cfg.audio_dir != ESP_PEER_MEDIA_DIR_NONE ||
                        s->cfg.video_dir != ESP_PEER_MEDIA_DIR_NONE);
    if (peer_dtls_start(&s->dtls, s->is_dtls_client, enable_srtp,
                        &s->ice.selected_pair.remote_addr,
                        on_dtls_tx_over_ice, s) != 0) {
        s->failed = 1u;
        emit_state(s, ESP_PEER_STATE_CONNECT_FAILED);
        return -1;
    }
    s->dtls_started = 1u;
    return 0;
}

static void on_ice_dtls_rx(void *ctx, const uint8_t *data, size_t len)
{
    peer_default_session_t *s = (peer_default_session_t *)ctx;
    if (s == NULL || s->disconnected || s->failed) {
        return;
    }
    if (!s->dtls_started) {
        if (ensure_dtls_started(s) != 0) {
            return;
        }
    }
    (void)peer_dtls_feed_packet(&s->dtls, data, len);
}

static void on_ice_rtp_rx(void *ctx, const uint8_t *data, size_t len)
{
    /* Pure DataChannel profile ignores unsolicited RTP/RTCP frames safely. */
    (void)ctx;
    (void)data;
    (void)len;
}

static int peer_default_open(esp_peer_cfg_t *cfg, esp_peer_handle_t *out_peer)
{
    if (cfg == NULL || out_peer == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    peer_default_session_t *s = (peer_default_session_t *)peer_pal_calloc(
        1u, sizeof(peer_default_session_t));
    if (s == NULL) {
        return ESP_PEER_ERR_NO_MEM;
    }
    s->magic = PEER_DEFAULT_MAGIC;
    s->cfg = *cfg;
    s->cfg.server_lists = NULL;
    s->cfg.server_num = 0;

    if (cfg->extra_cfg != NULL &&
        cfg->extra_size == (int)sizeof(esp_peer_default_cfg_t)) {
        memcpy(&s->extra, cfg->extra_cfg, sizeof(s->extra));
    } else {
        s->extra.agent_recv_timeout = 50u;
        s->extra.max_candidates = 32u;
        s->extra.data_ch_cfg.send_cache_size = 160u * 1024u;
        s->extra.data_ch_cfg.recv_cache_size = PEER_DCEP_MAX_MESSAGE_BYTES;
    }

    strcpy(s->sdp_mid, "0");
    s->remote_sctp_port = PEER_SCTP_DEFAULT_PORT;
    s->remote_max_msg = PEER_DCEP_MAX_MESSAGE_BYTES;

    if (copy_servers(s, cfg->server_lists, cfg->server_num) != ESP_PEER_ERR_NONE) {
        s->magic = 0;
        peer_pal_free(s);
        return ESP_PEER_ERR_NO_MEM;
    }

    if (peer_pal_wakeup_init(&s->wakeup) != 0) {
        free_copied_servers(s);
        s->magic = 0;
        peer_pal_free(s);
        return ESP_PEER_ERR_NO_MEM;
    }

    if (peer_ice_init(&s->ice, cfg->role, s->extra.keep_role,
                      s->extra.ice_use_lite_mode, s->extra.max_candidates,
                      s->extra.alive_binding_retries) != 0) {
        peer_pal_wakeup_deinit(&s->wakeup);
        free_copied_servers(s);
        s->magic = 0;
        peer_pal_free(s);
        return ESP_PEER_ERR_FAIL;
    }

    if (peer_dtls_init(&s->dtls) != 0) {
        peer_ice_deinit(&s->ice);
        peer_pal_wakeup_deinit(&s->wakeup);
        free_copied_servers(s);
        s->magic = 0;
        peer_pal_free(s);
        return ESP_PEER_ERR_NO_MEM;
    }

    peer_sctp_callbacks_t sctp_cbs;
    memset(&sctp_cbs, 0, sizeof(sctp_cbs));
    sctp_cbs.tx_pkt = on_sctp_tx_over_dtls;
    sctp_cbs.on_connected = on_sctp_connected;
    sctp_cbs.on_channel_open = on_sctp_channel_open;
    sctp_cbs.on_channel_close = on_sctp_channel_close;
    sctp_cbs.on_data = on_sctp_data;
    sctp_cbs.cb_ctx = s;

    if (peer_sctp_init(&s->sctp, s->extra.data_ch_cfg.send_cache_size,
                       s->extra.data_ch_cfg.recv_cache_size, &sctp_cbs) != 0) {
        peer_dtls_deinit(&s->dtls);
        peer_ice_deinit(&s->ice);
        peer_pal_wakeup_deinit(&s->wakeup);
        free_copied_servers(s);
        s->magic = 0;
        peer_pal_free(s);
        return ESP_PEER_ERR_NO_MEM;
    }

    *out_peer = (esp_peer_handle_t)s;
    return ESP_PEER_ERR_NONE;
}

static int peer_default_new_connection(esp_peer_handle_t handle)
{
    peer_default_session_t *s = as_session(handle);
    if (s == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }

    peer_ice_reset_session(&s->ice);
    peer_dtls_reset_session(&s->dtls);
    peer_sctp_reset(&s->sctp);

    s->started = 1u;
    s->remote_sdp_set = 0u;
    s->dtls_started = 0u;
    s->dtls_connected_emitted = 0u;
    s->sctp_started = 0u;
    s->disconnected = 0u;
    s->failed = 0u;

    emit_state(s, ESP_PEER_STATE_NEW_CONNECTION);
    if (s->disconnected || s->closing) {
        return ESP_PEER_ERR_NONE;
    }

    emit_state(s, ESP_PEER_STATE_CANDIDATE_GATHERING);
    if (s->disconnected || s->closing) {
        return ESP_PEER_ERR_NONE;
    }

    if (peer_ice_gather_candidates(&s->ice, s->servers, s->server_num,
                                   s->extra.agent_recv_timeout) != 0) {
        PEER_LOGE(TAG, "Failed to gather local ICE candidates");
        return ESP_PEER_ERR_FAIL;
    }

    if (s->cfg.role == ESP_PEER_ROLE_CONTROLLING) {
        char *sdp = (char *)peer_pal_malloc(PEER_SDP_MAX_BYTES);
        if (sdp == NULL) {
            return ESP_PEER_ERR_NO_MEM;
        }
        size_t sdp_len = 0;
        int brc = peer_sdp_build(sdp, PEER_SDP_MAX_BYTES, &sdp_len,
                                 s->ice.local_ufrag, s->ice.local_upwd,
                                 s->dtls.local_fingerprint,
                                 PEER_SDP_SETUP_ACTPASS,
                                 s->sdp_mid, PEER_SCTP_DEFAULT_PORT,
                                 s->ice.local_cands, s->ice.local_cand_count);
        if (brc != 0) {
            peer_pal_free(sdp);
            return ESP_PEER_ERR_FAIL;
        }
        emit_sdp_msg(s, sdp, sdp_len);
        peer_pal_free(sdp);
        if (!s->disconnected && !s->closing) {
            emit_state(s, ESP_PEER_STATE_PAIRING);
        }
    }
    return ESP_PEER_ERR_NONE;
}

static int peer_default_update_ice_info(esp_peer_handle_t handle,
                                        esp_peer_role_t role,
                                        esp_peer_ice_server_cfg_t *server,
                                        int server_num)
{
    peer_default_session_t *s = as_session(handle);
    if (s == NULL || server_num < 0) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    s->cfg.role = role;
    s->ice.role = role;
    return copy_servers(s, server, (size_t)server_num);
}

static int peer_default_send_msg(esp_peer_handle_t handle, esp_peer_msg_t *msg)
{
    peer_default_session_t *s = as_session(handle);
    if (s == NULL || msg == NULL || msg->data == NULL || msg->size <= 0) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (!s->started || s->disconnected || s->closing || s->failed) {
        return ESP_PEER_ERR_WRONG_STATE;
    }

    if (msg->type == ESP_PEER_MSG_TYPE_CANDIDATE) {
        peer_ice_candidate_t cand;
        int rc = peer_sdp_parse_candidate((const char *)msg->data,
                                          (size_t)msg->size, &cand);
        if (rc < 0) {
            return ESP_PEER_ERR_BAD_DATA;
        }
        if (rc == 0) {
            (void)peer_ice_add_remote_candidate(&s->ice, &cand);
            peer_pal_wakeup_signal(&s->wakeup);
        }
        return ESP_PEER_ERR_NONE;
    }

    if (msg->type == ESP_PEER_MSG_TYPE_SDP) {
        peer_sdp_desc_t *desc =
            (peer_sdp_desc_t *)peer_pal_malloc(sizeof(peer_sdp_desc_t));
        if (desc == NULL) {
            return ESP_PEER_ERR_NO_MEM;
        }
        if (peer_sdp_parse((const char *)msg->data, (size_t)msg->size,
                           desc) != 0) {
            peer_pal_free(desc);
            return ESP_PEER_ERR_BAD_DATA;
        }

        bool is_client = false;
        if (s->cfg.role == ESP_PEER_ROLE_CONTROLLING) {
            /* RFC 8842 §5.3: Answer to an actpass Offer must be active or passive. */
            if (desc->setup == PEER_SDP_SETUP_ACTIVE) {
                is_client = false;
            } else if (desc->setup == PEER_SDP_SETUP_PASSIVE) {
                is_client = true;
            } else {
                peer_pal_free(desc);
                return ESP_PEER_ERR_BAD_DATA;
            }
        } else {
            /* Controlled Answerer: prefer active DTLS Client when Offer allows actpass/passive. */
            is_client = (desc->setup != PEER_SDP_SETUP_ACTIVE);
        }

        if (peer_dtls_set_expected_fingerprint(&s->dtls, desc->fingerprint) != 0 ||
            peer_ice_set_remote_credentials(&s->ice, desc->ufrag, desc->pwd,
                                            desc->ice_lite != 0) != 0) {
            peer_pal_free(desc);
            return ESP_PEER_ERR_BAD_DATA;
        }

        s->is_dtls_client = is_client;
        s->remote_sctp_port = desc->sctp_port;
        s->remote_max_msg = desc->max_message_size;
        strcpy(s->sdp_mid, desc->mid);
        s->remote_sdp_set = 1u;

        for (size_t i = 0; i < desc->candidate_count; ++i) {
            (void)peer_ice_add_remote_candidate(&s->ice, &desc->candidates[i]);
        }

        if (s->cfg.role == ESP_PEER_ROLE_CONTROLLED) {
            if (s->ice.local_cand_count == 0) {
                if (peer_ice_gather_candidates(&s->ice, s->servers,
                                               s->server_num,
                                               s->extra.agent_recv_timeout) != 0) {
                    peer_pal_free(desc);
                    return ESP_PEER_ERR_FAIL;
                }
            }
            char *ans = (char *)peer_pal_malloc(PEER_SDP_MAX_BYTES);
            if (ans == NULL) {
                peer_pal_free(desc);
                return ESP_PEER_ERR_NO_MEM;
            }
            size_t ans_len = 0;
            peer_sdp_setup_t ans_setup = is_client ? PEER_SDP_SETUP_ACTIVE
                                                   : PEER_SDP_SETUP_PASSIVE;
            int brc = peer_sdp_build(ans, PEER_SDP_MAX_BYTES, &ans_len,
                                     s->ice.local_ufrag, s->ice.local_upwd,
                                     s->dtls.local_fingerprint, ans_setup,
                                     s->sdp_mid, PEER_SCTP_DEFAULT_PORT,
                                     s->ice.local_cands, s->ice.local_cand_count);
            if (brc != 0) {
                peer_pal_free(ans);
                peer_pal_free(desc);
                return ESP_PEER_ERR_FAIL;
            }
            emit_sdp_msg(s, ans, ans_len);
            peer_pal_free(ans);
            if (!s->disconnected && !s->closing) {
                emit_state(s, ESP_PEER_STATE_PAIRING);
            }
        }

        peer_pal_free(desc);
        peer_pal_wakeup_signal(&s->wakeup);
        return ESP_PEER_ERR_NONE;
    }

    return ESP_PEER_ERR_NOT_SUPPORT;
}

static int peer_default_send_video(esp_peer_handle_t handle,
                                   esp_peer_video_frame_t *frame)
{
    (void)handle;
    (void)frame;
    return ESP_PEER_ERR_NOT_SUPPORT;
}

static int peer_default_send_audio(esp_peer_handle_t handle,
                                   esp_peer_audio_frame_t *frame)
{
    (void)handle;
    (void)frame;
    return ESP_PEER_ERR_NOT_SUPPORT;
}

static int peer_default_send_data(esp_peer_handle_t handle,
                                  esp_peer_data_frame_t *frame)
{
    peer_default_session_t *s = as_session(handle);
    if (s == NULL || frame == NULL || frame->size < 0 ||
        (frame->size > 0 && frame->data == NULL)) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (!s->started || s->disconnected || s->closing || s->failed ||
        !s->sctp_started) {
        return ESP_PEER_ERR_WRONG_STATE;
    }
    int rc = peer_sctp_send_data(&s->sctp, frame->stream_id, frame->type,
                                 frame->data, (size_t)frame->size);
    if (rc == ESP_PEER_ERR_NONE) {
        peer_pal_wakeup_signal(&s->wakeup);
    }
    return rc;
}

static int peer_default_create_data_channel(esp_peer_handle_t handle,
                                            esp_peer_data_channel_cfg_t *ch_cfg)
{
    peer_default_session_t *s = as_session(handle);
    if (s == NULL || ch_cfg == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (s->disconnected || s->closing || s->failed) {
        return ESP_PEER_ERR_WRONG_STATE;
    }
    int rc = peer_sctp_create_channel(&s->sctp, ch_cfg, NULL);
    if (rc == ESP_PEER_ERR_NONE) {
        peer_pal_wakeup_signal(&s->wakeup);
    }
    return rc;
}

static int peer_default_close_data_channel(esp_peer_handle_t handle,
                                           const char *label)
{
    peer_default_session_t *s = as_session(handle);
    if (s == NULL || label == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    return peer_sctp_close_channel(&s->sctp, label);
}

static int peer_default_main_loop(esp_peer_handle_t handle)
{
    peer_default_session_t *s = as_session(handle);
    if (s == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (!s->started || s->disconnected || s->closing) {
        return ESP_PEER_ERR_NONE;
    }
    if (s->failed) {
        return ESP_PEER_ERR_FAIL;
    }

    uint32_t wait_ms = 5u;
    if (s->extra.agent_recv_timeout > 0 &&
        s->extra.agent_recv_timeout < wait_ms) {
        wait_ms = s->extra.agent_recv_timeout;
    }
    if ((s->dtls_started && s->dtls.state == PEER_DTLS_STATE_HANDSHAKING) ||
        (s->sctp_started && (s->sctp.out_count > 0 || s->sctp.sack_needed))) {
        wait_ms = 1u;
    }

    if (peer_ice_step(&s->ice, wait_ms, on_ice_dtls_rx, on_ice_rtp_rx, s) != 0) {
        s->disconnected = 1u;
        emit_state(s, ESP_PEER_STATE_DISCONNECTED);
        return ESP_PEER_ERR_NONE;
    }
    if (s->disconnected || s->closing) {
        return ESP_PEER_ERR_NONE;
    }

    if (s->ice.nominated && s->remote_sdp_set && !s->dtls_started) {
        if (ensure_dtls_started(s) != 0) {
            return s->failed ? ESP_PEER_ERR_FAIL : ESP_PEER_ERR_NONE;
        }
    }

    if (s->dtls_started) {
        int rc = peer_dtls_step(&s->dtls, on_dtls_app_rx, s);
        if (s->disconnected || s->closing) {
            return ESP_PEER_ERR_NONE;
        }
        if (rc != 0 || s->dtls.state == PEER_DTLS_STATE_FAILED) {
            s->failed = 1u;
            emit_state(s, ESP_PEER_STATE_CONNECT_FAILED);
            return ESP_PEER_ERR_FAIL;
        }
        if (s->dtls.state == PEER_DTLS_STATE_CLOSED) {
            s->disconnected = 1u;
            emit_state(s, ESP_PEER_STATE_DISCONNECTED);
            return ESP_PEER_ERR_NONE;
        }
        if (s->dtls.state == PEER_DTLS_STATE_CONNECTED &&
            !s->dtls_connected_emitted) {
            s->dtls_connected_emitted = 1u;
            if (s->cfg.enable_data_channel && !s->sctp_started) {
                s->sctp_started = 1u;
                if (peer_sctp_start(&s->sctp, s->is_dtls_client,
                                    PEER_SCTP_DEFAULT_PORT,
                                    s->remote_sctp_port,
                                    s->remote_max_msg,
                                    peer_dtls_max_out_payload(&s->dtls)) != 0) {
                    s->failed = 1u;
                    emit_state(s, ESP_PEER_STATE_CONNECT_FAILED);
                    return ESP_PEER_ERR_FAIL;
                }
            }
            emit_state(s, ESP_PEER_STATE_CONNECTED);
            if (s->disconnected || s->closing) {
                return ESP_PEER_ERR_NONE;
            }
            /* Drain any SCTP chunks bundled right behind DTLS Finished. */
            (void)peer_dtls_step(&s->dtls, on_dtls_app_rx, s);
        }
    }

    if (s->sctp_started && !s->disconnected && !s->closing && !s->failed) {
        if (peer_sctp_step(&s->sctp, peer_pal_time_ms()) != 0 ||
            s->sctp.state == PEER_SCTP_STATE_FAILED) {
            s->failed = 1u;
            emit_state(s, ESP_PEER_STATE_CONNECT_FAILED);
            return ESP_PEER_ERR_FAIL;
        }
    }

    return ESP_PEER_ERR_NONE;
}

static void notify_remote_close(peer_default_session_t *s)
{
    if (s->sctp_started && s->dtls.state == PEER_DTLS_STATE_CONNECTED) {
        peer_sctp_send_shutdown_or_abort(&s->sctp);
    }
    /* Synchronous teardown cannot wait for a SHUTDOWN_ACK. An independent
     * DTLS close alert lets the peer stop even if SHUTDOWN was lost. */
    peer_dtls_close_notify(&s->dtls);
}

static int peer_default_disconnect(esp_peer_handle_t handle)
{
    peer_default_session_t *s = as_session(handle);
    if (s == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (!s->disconnected) {
        notify_remote_close(s);
        s->disconnected = 1u;
        peer_pal_wakeup_signal(&s->wakeup);
        emit_state(s, ESP_PEER_STATE_DISCONNECTED);
    }
    return ESP_PEER_ERR_NONE;
}

static void peer_default_query(esp_peer_handle_t handle)
{
    peer_default_session_t *s = as_session(handle);
    if (s == NULL) {
        return;
    }
    PEER_LOGI(TAG,
              "ice_nom=%u dtls=%d sctp=%d queued=%uB delivered=%u drops=%u",
              (unsigned)s->ice.nominated,
              (int)s->dtls.state,
              (int)s->sctp.state,
              (unsigned)s->sctp.queued_bytes,
              (unsigned)s->sctp.messages_delivered,
              (unsigned)s->sctp.oversized_drops);
}

static int peer_default_close(esp_peer_handle_t handle)
{
    peer_default_session_t *s = as_session(handle);
    if (s == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    s->closing = 1u;
    if (!s->disconnected) {
        notify_remote_close(s);
    }
    s->disconnected = 1u;
    peer_pal_wakeup_signal(&s->wakeup);

    peer_sctp_deinit(&s->sctp);
    peer_dtls_deinit(&s->dtls);
    peer_ice_deinit(&s->ice);
    peer_pal_wakeup_deinit(&s->wakeup);
    free_copied_servers(s);
    s->magic = 0;
    peer_pal_zeroize(s, sizeof(*s));
    peer_pal_free(s);
    return ESP_PEER_ERR_NONE;
}

static int peer_default_set_rtp_transformer(
    esp_peer_handle_t handle, esp_peer_rtp_transform_role_t role,
    esp_peer_rtp_transform_cb_t *transform_cb, void *ctx)
{
    (void)handle;
    (void)role;
    (void)transform_cb;
    (void)ctx;
    return ESP_PEER_ERR_NOT_SUPPORT;
}

int peer_default_wait_event(esp_peer_handle_t handle, uint32_t timeout_ms)
{
    peer_default_session_t *s = as_session(handle);
    if (s == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    int rc = peer_pal_wakeup_wait(&s->wakeup, timeout_ms);
    return rc < 0 ? ESP_PEER_ERR_FAIL : ESP_PEER_ERR_NONE;
}

int peer_default_get_paired_addr(esp_peer_handle_t handle,
                                 esp_peer_addr_t *addr)
{
    peer_default_session_t *s = as_session(handle);
    if (s == NULL || addr == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (!s->ice.nominated || !s->ice.selected_pair.remote_addr.valid) {
        return ESP_PEER_ERR_WRONG_STATE;
    }
    memset(addr, 0, sizeof(*addr));
    addr->family = 4u;
    addr->port = s->ice.selected_pair.remote_addr.port;
    memcpy(addr->ipv4, &s->ice.selected_pair.remote_addr.ip_be, 4u);
    return ESP_PEER_ERR_NONE;
}

static const esp_peer_ops_t kDefaultOps = {
    .open                 = peer_default_open,
    .new_connection       = peer_default_new_connection,
    .update_ice_info      = peer_default_update_ice_info,
    .send_msg             = peer_default_send_msg,
    .send_video           = peer_default_send_video,
    .send_audio           = peer_default_send_audio,
    .send_data            = peer_default_send_data,
    .create_data_channel  = peer_default_create_data_channel,
    .close_data_channel   = peer_default_close_data_channel,
    .main_loop            = peer_default_main_loop,
    .disconnect           = peer_default_disconnect,
    .query                = peer_default_query,
    .close                = peer_default_close,
    .set_rtp_transformer  = peer_default_set_rtp_transformer,
};

const esp_peer_ops_t *esp_peer_get_default_impl(void)
{
    return &kDefaultOps;
}

int esp_peer_set_dtls_cipher_pref(esp_peer_dtls_cipher_pref_t pref)
{
    if (pref < ESP_PEER_DTLS_CIPHER_AUTO ||
        pref > ESP_PEER_DTLS_CIPHER_CHACHA) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    peer_dtls_set_cipher_pref(pref);
    return ESP_PEER_ERR_NONE;
}

void esp_peer_set_local_ipv4_override(const char *ipv4_dotted)
{
    peer_pal_set_local_ipv4_override(ipv4_dotted);
}
