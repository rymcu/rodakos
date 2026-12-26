/*
 * SPDX-FileCopyrightText: 2026 RodakOS Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ESP_PEER_ERR_NONE         = 0,
    ESP_PEER_ERR_INVALID_ARG  = -1,
    ESP_PEER_ERR_NO_MEM       = -2,
    ESP_PEER_ERR_WRONG_STATE  = -3,
    ESP_PEER_ERR_NOT_SUPPORT  = -4,
    ESP_PEER_ERR_NOT_EXISTS   = -5,
    ESP_PEER_ERR_FAIL         = -6,
    ESP_PEER_ERR_OVER_LIMITED = -7,
    ESP_PEER_ERR_BAD_DATA     = -8,
    ESP_PEER_ERR_WOULD_BLOCK  = -9,
} esp_peer_err_t;

typedef struct {
    char *stun_url;
    char *user;
    char *psw;
} esp_peer_ice_server_cfg_t;

typedef enum {
    ESP_PEER_ROLE_CONTROLLING = 0,
    ESP_PEER_ROLE_CONTROLLED  = 1,
} esp_peer_role_t;

typedef struct {
    uint8_t  family;
    uint16_t port;
    union {
        uint8_t ipv4[4];
        uint8_t ipv6[16];
    };
} esp_peer_addr_t;

typedef struct {
    uint8_t *orig_data;
    uint32_t orig_size;
    uint8_t *encoded_data;
    uint32_t encoded_size;
    uint8_t  payload_type;
} esp_peer_rtp_frame_t;

typedef struct {
    int (*get_encoded_size)(esp_peer_rtp_frame_t *frame, bool *in_place, void *ctx);
    int (*transform)(esp_peer_rtp_frame_t *frame, void *ctx);
} esp_peer_rtp_transform_cb_t;

#ifdef __cplusplus
}
#endif
