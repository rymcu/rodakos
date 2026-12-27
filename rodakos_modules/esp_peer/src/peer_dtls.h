/*
 * SPDX-FileCopyrightText: 2026 RodakOS Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_peer_default.h"
#include "peer_pal.h"
#include "peer_sdp.h"

#include <mbedtls/pk.h>
#include <mbedtls/ssl.h>
#include <mbedtls/ssl_cookie.h>
#include <mbedtls/version.h>
#include <mbedtls/x509_crt.h>

#if MBEDTLS_VERSION_MAJOR >= 4
#include <psa/crypto.h>
#else
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PEER_DTLS_RX_QUEUE_CAP 16u
#define PEER_DTLS_MTU          1200u

typedef enum {
    PEER_DTLS_STATE_IDLE        = 0,
    PEER_DTLS_STATE_HANDSHAKING = 1,
    PEER_DTLS_STATE_CONNECTED   = 2,
    PEER_DTLS_STATE_CLOSED      = 3,
    PEER_DTLS_STATE_FAILED      = 4,
} peer_dtls_state_t;

typedef struct {
    uint64_t start_ms;
    uint32_t int_ms;
    uint32_t fin_ms;
} peer_dtls_timer_t;

typedef struct {
    size_t  len;
    uint8_t data[PEER_MAX_MTU];
} peer_dtls_pkt_t;

typedef int  (*peer_dtls_tx_cb_t)(void *ctx, const uint8_t *data, size_t len);
typedef void (*peer_dtls_rx_app_cb_t)(void *ctx, const uint8_t *data, size_t len);

typedef struct {
    mbedtls_x509_crt      own_cert;
    mbedtls_pk_context    own_key;
#if MBEDTLS_VERSION_MAJOR >= 4
    mbedtls_svc_key_id_t  psa_key_id;
    uint8_t               has_psa_key;
#else
    mbedtls_entropy_context  entropy;
    mbedtls_ctr_drbg_context ctr_drbg;
    uint8_t                  rng_ready;
#endif
    char                  local_fingerprint[PEER_SDP_FINGERPRINT_CHARS + 1u];
    uint8_t               cert_ready;

    mbedtls_ssl_context    ssl;
    mbedtls_ssl_config     conf;
    mbedtls_ssl_cookie_ctx cookie_ctx;
    peer_dtls_timer_t      timer;
    int                    ciphersuites[4];
    uint8_t                ssl_ready;

    bool                  is_client;
    bool                  enable_srtp;
    uint8_t               client_id[6];
    peer_dtls_state_t     state;
    char                  expected_remote_fp[PEER_SDP_FINGERPRINT_CHARS + 1u];
    uint8_t               peer_cert_verified;
    uint8_t               fingerprint_failed;

    peer_dtls_pkt_t      *rx_queue;
    size_t                rx_head;
    size_t                rx_count;
    uint8_t               app_buf[PEER_MAX_MTU];

    peer_dtls_tx_cb_t     tx_cb;
    void                 *tx_ctx;

    uint32_t              rx_records_fed;
    uint32_t              app_packets_delivered;
} peer_dtls_t;

int  peer_dtls_pre_generate_cert(void);
void peer_dtls_set_cipher_pref(esp_peer_dtls_cipher_pref_t pref);

int  peer_dtls_init(peer_dtls_t *dtls);
void peer_dtls_close_notify(peer_dtls_t *dtls);
void peer_dtls_deinit(peer_dtls_t *dtls);
void peer_dtls_reset_session(peer_dtls_t *dtls);

int  peer_dtls_set_expected_fingerprint(peer_dtls_t *dtls,
                                        const char *fingerprint);

int  peer_dtls_start(peer_dtls_t *dtls, bool is_client, bool enable_srtp,
                     const peer_addr4_t *remote_addr,
                     peer_dtls_tx_cb_t tx_cb, void *tx_ctx);

int  peer_dtls_feed_packet(peer_dtls_t *dtls, const uint8_t *data, size_t len);
int  peer_dtls_step(peer_dtls_t *dtls, peer_dtls_rx_app_cb_t on_app,
                    void *app_ctx);
size_t peer_dtls_max_out_payload(const peer_dtls_t *dtls);
int  peer_dtls_send(peer_dtls_t *dtls, const uint8_t *data, size_t len);

int  peer_dtls_compute_sha256_fp(const uint8_t *der, size_t der_len,
                                 char out_fp[PEER_SDP_FINGERPRINT_CHARS + 1u]);

#ifdef __cplusplus
}
#endif
