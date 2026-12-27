/*
 * SPDX-FileCopyrightText: 2026 RodakOS Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_peer_types.h"
#include "peer_pal.h"
#include "peer_sdp.h"
#include "peer_stun.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PEER_ICE_UFRAG_LEN         16u
#define PEER_ICE_UPWD_LEN          32u
#define PEER_ICE_MAX_LOCAL_CANDS   8u
#define PEER_ICE_MAX_REMOTE_CANDS  64u
#define PEER_ICE_MAX_PAIRS         64u
#define PEER_ICE_MAX_EARLY_HELLOS  2u
#define PEER_ICE_CONSENT_EXPIRY_MS 30000u
#define PEER_ICE_PAIR_TX_HISTORY   4u

typedef struct {
    peer_addr4_t remote_addr;
    uint32_t     local_priority;
    uint32_t     remote_priority;
    uint64_t     pair_priority;
    uint8_t      last_tx_id[PEER_STUN_TX_ID_BYTES];
    uint8_t      prev_tx_ids[PEER_ICE_PAIR_TX_HISTORY - 1u][PEER_STUN_TX_ID_BYTES];
    uint64_t     last_tx_ms;
    uint64_t     last_rx_ms;
    uint8_t      prev_tx_count;
    uint8_t      has_pending_tx;
    uint8_t      tx_sent_use_cand;
    uint8_t      tx_succeeded;
    uint8_t      rx_valid_request;
    uint8_t      remote_nominated;
    uint8_t      tx_attempts;
} peer_ice_pair_t;

typedef struct {
    peer_addr4_t src;
    size_t       len;
    uint8_t      data[PEER_MAX_MTU];
} peer_early_hello_t;

typedef void (*peer_ice_dtls_rx_cb_t)(void *ctx, const uint8_t *data, size_t len);
typedef void (*peer_ice_rtp_rx_cb_t)(void *ctx, const uint8_t *data, size_t len);

typedef struct {
    peer_pal_udp_t        sock;
    esp_peer_role_t       role;
    bool                  keep_role;
    bool                  ice_lite;
    uint8_t               max_remote_cands;
    uint8_t               alive_binding_retries;
    uint64_t              tie_breaker;

    char                  local_ufrag[PEER_ICE_UFRAG_LEN + 1u];
    char                  local_upwd[PEER_ICE_UPWD_LEN + 1u];

    char                  remote_ufrag[257];
    char                  remote_pwd[257];
    uint8_t               has_remote_creds;
    uint8_t               remote_ice_lite;

    size_t                local_cand_count;
    peer_ice_candidate_t  local_cands[PEER_ICE_MAX_LOCAL_CANDS];

    size_t                remote_cand_count;
    peer_ice_candidate_t  remote_cands[PEER_ICE_MAX_REMOTE_CANDS];

    size_t                pair_count;
    peer_ice_pair_t       pairs[PEER_ICE_MAX_PAIRS];

    uint8_t               nominated;
    uint8_t               consent_failed;
    peer_ice_pair_t       selected_pair;
    uint64_t              next_check_ms;
    uint64_t              next_consent_ms;
    uint64_t              last_consent_ok_ms;
    uint8_t               unanswered_consent_probes;

    size_t                early_hello_count;
    peer_early_hello_t    early_hellos[PEER_ICE_MAX_EARLY_HELLOS];
    uint8_t               rx_buf[PEER_MAX_MTU];

    /* Diagnostic counters for verification and host tests. */
    uint32_t              stun_auth_failures;
    uint32_t              dropped_pre_nomination;
    uint32_t              dropped_unknown_demux;
    uint32_t              dropped_candidates;
    uint32_t              early_hellos_buffered;
    uint32_t              early_hellos_drained;
    uint32_t              early_hellos_dropped;
} peer_ice_t;

int  peer_ice_init(peer_ice_t *ice, esp_peer_role_t role, bool keep_role,
                   bool ice_lite, uint8_t max_candidates,
                   uint8_t alive_binding_retries);
void peer_ice_deinit(peer_ice_t *ice);
void peer_ice_reset_session(peer_ice_t *ice);

int  peer_ice_gather_candidates(peer_ice_t *ice,
                                const esp_peer_ice_server_cfg_t *servers,
                                size_t server_num,
                                uint32_t stun_timeout_ms);

int  peer_ice_set_remote_credentials(peer_ice_t *ice, const char *ufrag,
                                     const char *pwd, bool remote_ice_lite);
int  peer_ice_add_remote_candidate(peer_ice_t *ice,
                                   const peer_ice_candidate_t *cand);

int  peer_ice_step(peer_ice_t *ice, uint32_t wait_timeout_ms,
                   peer_ice_dtls_rx_cb_t on_dtls,
                   peer_ice_rtp_rx_cb_t on_rtp,
                   void *cb_ctx);

/* Feed a raw UDP datagram directly (also used by deterministic security tests). */
void peer_ice_process_datagram(peer_ice_t *ice, const uint8_t *buf, size_t len,
                               const peer_addr4_t *src, uint64_t now_ms,
                               peer_ice_dtls_rx_cb_t on_dtls,
                               peer_ice_rtp_rx_cb_t on_rtp,
                               void *cb_ctx);

int  peer_ice_send_nominated(peer_ice_t *ice, const uint8_t *data, size_t len);
bool peer_ice_is_EarlyClientHello(const uint8_t *buf, size_t len);

#ifdef __cplusplus
}
#endif
