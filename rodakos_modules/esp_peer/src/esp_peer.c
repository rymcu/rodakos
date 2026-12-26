/*
 * SPDX-FileCopyrightText: 2026 RodakOS Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "esp_peer.h"
#include "esp_peer_default.h"
#include "peer_default.h"
#include "peer_dtls.h"
#include "peer_pal.h"

#define ESP_PEER_HANDLE_MAGIC 0x45505248u /* 'EPRH' */

typedef struct {
    uint32_t              magic;
    const esp_peer_ops_t *ops;
    esp_peer_handle_t     impl;
} esp_peer_wrapper_t;

static esp_peer_wrapper_t *unwrap_peer(esp_peer_handle_t peer)
{
    esp_peer_wrapper_t *w = (esp_peer_wrapper_t *)peer;
    if (w == NULL || w->magic != ESP_PEER_HANDLE_MAGIC || w->ops == NULL) {
        return NULL;
    }
    return w;
}

int esp_peer_open(esp_peer_cfg_t *cfg, const esp_peer_ops_t *ops,
                  esp_peer_handle_t *peer)
{
    if (cfg == NULL || ops == NULL || ops->open == NULL || peer == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    *peer = NULL;
    esp_peer_wrapper_t *w =
        (esp_peer_wrapper_t *)peer_pal_calloc(1u, sizeof(esp_peer_wrapper_t));
    if (w == NULL) {
        return ESP_PEER_ERR_NO_MEM;
    }
    int rc = ops->open(cfg, &w->impl);
    if (rc != ESP_PEER_ERR_NONE) {
        peer_pal_free(w);
        return rc;
    }
    w->magic = ESP_PEER_HANDLE_MAGIC;
    w->ops = ops;
    *peer = (esp_peer_handle_t)w;
    return ESP_PEER_ERR_NONE;
}

int esp_peer_new_connection(esp_peer_handle_t peer)
{
    esp_peer_wrapper_t *w = unwrap_peer(peer);
    if (w == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (w->ops->new_connection == NULL) {
        return ESP_PEER_ERR_NOT_SUPPORT;
    }
    return w->ops->new_connection(w->impl);
}

int esp_peer_create_data_channel(esp_peer_handle_t peer,
                                 esp_peer_data_channel_cfg_t *ch_cfg)
{
    esp_peer_wrapper_t *w = unwrap_peer(peer);
    if (w == NULL || ch_cfg == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (w->ops->create_data_channel == NULL) {
        return ESP_PEER_ERR_NOT_SUPPORT;
    }
    return w->ops->create_data_channel(w->impl, ch_cfg);
}

int esp_peer_close_data_channel(esp_peer_handle_t peer, const char *label)
{
    esp_peer_wrapper_t *w = unwrap_peer(peer);
    if (w == NULL || label == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (w->ops->close_data_channel == NULL) {
        return ESP_PEER_ERR_NOT_SUPPORT;
    }
    return w->ops->close_data_channel(w->impl, label);
}

int esp_peer_update_ice_info(esp_peer_handle_t peer, esp_peer_role_t role,
                             esp_peer_ice_server_cfg_t *server, int server_num)
{
    esp_peer_wrapper_t *w = unwrap_peer(peer);
    if (w == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (w->ops->update_ice_info == NULL) {
        return ESP_PEER_ERR_NOT_SUPPORT;
    }
    return w->ops->update_ice_info(w->impl, role, server, server_num);
}

int esp_peer_set_rtp_transformer(esp_peer_handle_t handle,
                                 esp_peer_rtp_transform_role_t role,
                                 esp_peer_rtp_transform_cb_t *transform_cb,
                                 void *ctx)
{
    esp_peer_wrapper_t *w = unwrap_peer(handle);
    if (w == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (w->ops->set_rtp_transformer == NULL) {
        return ESP_PEER_ERR_NOT_SUPPORT;
    }
    return w->ops->set_rtp_transformer(w->impl, role, transform_cb, ctx);
}

int esp_peer_send_msg(esp_peer_handle_t peer, esp_peer_msg_t *msg)
{
    esp_peer_wrapper_t *w = unwrap_peer(peer);
    if (w == NULL || msg == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (w->ops->send_msg == NULL) {
        return ESP_PEER_ERR_NOT_SUPPORT;
    }
    return w->ops->send_msg(w->impl, msg);
}

int esp_peer_send_video(esp_peer_handle_t peer, esp_peer_video_frame_t *frame)
{
    esp_peer_wrapper_t *w = unwrap_peer(peer);
    if (w == NULL || frame == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (w->ops->send_video == NULL) {
        return ESP_PEER_ERR_NOT_SUPPORT;
    }
    return w->ops->send_video(w->impl, frame);
}

int esp_peer_send_audio(esp_peer_handle_t peer, esp_peer_audio_frame_t *info)
{
    esp_peer_wrapper_t *w = unwrap_peer(peer);
    if (w == NULL || info == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (w->ops->send_audio == NULL) {
        return ESP_PEER_ERR_NOT_SUPPORT;
    }
    return w->ops->send_audio(w->impl, info);
}

int esp_peer_send_data(esp_peer_handle_t peer, esp_peer_data_frame_t *frame)
{
    esp_peer_wrapper_t *w = unwrap_peer(peer);
    if (w == NULL || frame == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (w->ops->send_data == NULL) {
        return ESP_PEER_ERR_NOT_SUPPORT;
    }
    return w->ops->send_data(w->impl, frame);
}

int esp_peer_main_loop(esp_peer_handle_t peer)
{
    esp_peer_wrapper_t *w = unwrap_peer(peer);
    if (w == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (w->ops->main_loop == NULL) {
        return ESP_PEER_ERR_NOT_SUPPORT;
    }
    return w->ops->main_loop(w->impl);
}

int esp_peer_wait_event(esp_peer_handle_t peer, uint32_t timeout_ms)
{
    esp_peer_wrapper_t *w = unwrap_peer(peer);
    if (w == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (w->ops == esp_peer_get_default_impl()) {
        return peer_default_wait_event(w->impl, timeout_ms);
    }
    return ESP_PEER_ERR_NOT_SUPPORT;
}

int esp_peer_disconnect(esp_peer_handle_t peer)
{
    esp_peer_wrapper_t *w = unwrap_peer(peer);
    if (w == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (w->ops->disconnect == NULL) {
        return ESP_PEER_ERR_NOT_SUPPORT;
    }
    return w->ops->disconnect(w->impl);
}

int esp_peer_query(esp_peer_handle_t peer)
{
    esp_peer_wrapper_t *w = unwrap_peer(peer);
    if (w == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (w->ops->query == NULL) {
        return ESP_PEER_ERR_NOT_SUPPORT;
    }
    w->ops->query(w->impl);
    return ESP_PEER_ERR_NONE;
}

int esp_peer_get_paired_addr(esp_peer_handle_t handle, esp_peer_addr_t *addr)
{
    esp_peer_wrapper_t *w = unwrap_peer(handle);
    if (w == NULL || addr == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (w->ops == esp_peer_get_default_impl()) {
        return peer_default_get_paired_addr(w->impl, addr);
    }
    return ESP_PEER_ERR_NOT_SUPPORT;
}

int esp_peer_close(esp_peer_handle_t peer)
{
    esp_peer_wrapper_t *w = unwrap_peer(peer);
    if (w == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    int rc = ESP_PEER_ERR_NONE;
    if (w->ops->close != NULL) {
        rc = w->ops->close(w->impl);
    }
    w->magic = 0;
    peer_pal_zeroize(w, sizeof(*w));
    peer_pal_free(w);
    return rc;
}

int esp_peer_pre_generate_cert(void)
{
    return peer_dtls_pre_generate_cert() == 0 ? ESP_PEER_ERR_NONE
                                              : ESP_PEER_ERR_FAIL;
}
