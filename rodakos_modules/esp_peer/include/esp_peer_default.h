/*
 * SPDX-FileCopyrightText: 2026 RodakOS Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include "esp_peer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t cache_timeout;
    uint32_t send_cache_size;
    uint32_t recv_cache_size;
} esp_peer_default_data_ch_cfg_t;

typedef struct {
    uint16_t cache_timeout;
    uint16_t resend_delay;
    uint16_t pli_send_interval;
    uint32_t cache_size;
} esp_peer_default_jitter_cfg_t;

typedef struct {
    esp_peer_default_jitter_cfg_t audio_recv_jitter;
    esp_peer_default_jitter_cfg_t video_recv_jitter;
    uint32_t                      send_pool_size;
    uint32_t                      send_queue_num;
    uint16_t                      max_resend_count;
} esp_peer_default_rtp_cfg_t;

typedef struct {
    bool     enable;
    uint16_t send_period;
    uint16_t history_size;
} esp_peer_default_twcc_cfg_t;

typedef struct {
    uint16_t                       agent_recv_timeout;
    esp_peer_default_data_ch_cfg_t data_ch_cfg;
    esp_peer_default_rtp_cfg_t     rtp_cfg;
    bool                           keep_role;
    bool                           ipv6_support;
    bool                           tcp_support;
    uint8_t                        max_candidates;
    uint8_t                        max_tcp_connections;
    uint8_t                        alive_binding_retries;
    bool                           ice_use_lite_mode;
    bool                           insecure_skip_turn_cert_verify;
    esp_peer_default_twcc_cfg_t    twcc_cfg;
} esp_peer_default_cfg_t;

const esp_peer_ops_t *esp_peer_get_default_impl(void);

typedef enum {
    ESP_PEER_DTLS_CIPHER_AUTO    = 0,
    ESP_PEER_DTLS_CIPHER_AES_GCM = 1,
    ESP_PEER_DTLS_CIPHER_CHACHA  = 2,
} esp_peer_dtls_cipher_pref_t;

int esp_peer_set_dtls_cipher_pref(esp_peer_dtls_cipher_pref_t pref);

/* Host/diagnostic test hooks for overriding local host candidate IPv4 binding. */
void esp_peer_set_local_ipv4_override(const char *ipv4_dotted);

#ifdef __cplusplus
}
#endif
