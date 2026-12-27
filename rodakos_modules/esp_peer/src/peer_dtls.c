/*
 * SPDX-FileCopyrightText: 2026 RodakOS Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "peer_dtls.h"

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "sdkconfig.h"
#endif

#include <ctype.h>
#include <mbedtls/ssl_ciphersuites.h>
#include <mbedtls/x509.h>
#if MBEDTLS_VERSION_MAJOR < 4
#include <mbedtls/ecp.h>
#include <mbedtls/sha256.h>
#endif
#include <stdio.h>
#include <string.h>

static const char *TAG = "peer_dtls";

static esp_peer_dtls_cipher_pref_t g_cipher_pref = ESP_PEER_DTLS_CIPHER_AUTO;

/*
 * Optional static pre-generated certificate cache for `esp_peer_pre_generate_cert()`.
 * Placed in external PSRAM .bss on SPIRAM-enabled ESP targets so idle firmware
 * does not pin ~1.4 KiB of internal DIRAM when pre-generation is unused.
 */
typedef struct {
    uint8_t cert_der[1024];
    size_t  cert_der_len;
    uint8_t key_der[256];
    size_t  key_der_len;
    char    fingerprint[PEER_SDP_FINGERPRINT_CHARS + 1u];
    uint8_t ready;
} peer_cached_cert_t;

#if defined(ESP_PLATFORM) && defined(CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY) && \
    CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY && defined(EXT_RAM_BSS_ATTR)
static EXT_RAM_BSS_ATTR peer_cached_cert_t g_cached_cert;
#else
static peer_cached_cert_t g_cached_cert;
#endif

void peer_dtls_set_cipher_pref(esp_peer_dtls_cipher_pref_t pref)
{
    g_cipher_pref = pref;
}

int peer_dtls_compute_sha256_fp(const uint8_t *der, size_t der_len,
                                char out_fp[PEER_SDP_FINGERPRINT_CHARS + 1u])
{
    if (der == NULL || der_len == 0 || out_fp == NULL) {
        return -1;
    }
    uint8_t digest[32];
#if MBEDTLS_VERSION_MAJOR >= 4
    if (psa_crypto_init() != PSA_SUCCESS) {
        return -1;
    }
    size_t hash_len = 0;
    if (psa_hash_compute(PSA_ALG_SHA_256, der, der_len,
                         digest, sizeof(digest), &hash_len) != PSA_SUCCESS ||
        hash_len != 32u) {
        return -1;
    }
#else
    if (mbedtls_sha256(der, der_len, digest, 0) != 0) {
        return -1;
    }
#endif
    static const char kHex[] = "0123456789ABCDEF";
    size_t pos = 0;
    for (size_t i = 0; i < 32u; ++i) {
        out_fp[pos++] = kHex[(digest[i] >> 4) & 0x0Fu];
        out_fp[pos++] = kHex[digest[i] & 0x0Fu];
        if (i + 1u < 32u) {
            out_fp[pos++] = ':';
        }
    }
    out_fp[pos] = '\0';
    peer_pal_zeroize(digest, sizeof(digest));
    return 0;
}

static int canonicalize_fp(const char *in,
                           char out[PEER_SDP_FINGERPRINT_CHARS + 1u])
{
    if (in == NULL || strlen(in) != PEER_SDP_FINGERPRINT_CHARS) {
        return -1;
    }
    for (size_t i = 0; i < PEER_SDP_FINGERPRINT_CHARS; ++i) {
        if ((i % 3u) == 2u) {
            if (in[i] != ':') {
                return -1;
            }
            out[i] = ':';
        } else {
            if (!isxdigit((unsigned char)in[i])) {
                return -1;
            }
            out[i] = (char)toupper((unsigned char)in[i]);
        }
    }
    out[PEER_SDP_FINGERPRINT_CHARS] = '\0';
    return 0;
}

static int generate_ephemeral_ecdsa_cert(
    mbedtls_x509_crt *out_crt,
    mbedtls_pk_context *out_pk,
#if MBEDTLS_VERSION_MAJOR >= 4
    mbedtls_svc_key_id_t *out_psa_key,
    uint8_t *out_has_psa_key,
#else
    mbedtls_ctr_drbg_context *ctr_drbg,
#endif
    char out_fp[PEER_SDP_FINGERPRINT_CHARS + 1u],
    uint8_t *opt_cert_der_out, size_t *opt_cert_der_len,
    uint8_t *opt_key_der_out, size_t *opt_key_der_len)
{
#if MBEDTLS_VERSION_MAJOR >= 4
    if (psa_crypto_init() != PSA_SUCCESS) {
        return -1;
    }
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr, 256);
    psa_set_key_usage_flags(&attr,
                            PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_SIGN_MESSAGE |
                            PSA_KEY_USAGE_VERIFY_HASH | PSA_KEY_USAGE_VERIFY_MESSAGE |
                            PSA_KEY_USAGE_EXPORT);
    /* TLS checks the PSA key policy against the PK layer's configured
     * ECDSA variant, which is deterministic on ESP-IDF 6.0.2. */
    psa_set_key_algorithm(&attr, MBEDTLS_PK_ALG_ECDSA(PSA_ALG_ANY_HASH));

    mbedtls_svc_key_id_t key_id = MBEDTLS_SVC_KEY_ID_INIT;
    if (psa_generate_key(&attr, &key_id) != PSA_SUCCESS) {
        return -1;
    }
    if (mbedtls_pk_wrap_psa(out_pk, key_id) != 0) {
        (void)psa_destroy_key(key_id);
        return -1;
    }
    *out_psa_key = key_id;
    *out_has_psa_key = 1u;

    if (opt_key_der_out != NULL && opt_key_der_len != NULL) {
        size_t raw_len = 0;
        if (psa_export_key(key_id, opt_key_der_out, 32u, &raw_len) == PSA_SUCCESS &&
            raw_len == 32u) {
            *opt_key_der_len = 32u;
        }
    }
#else
    if (mbedtls_pk_setup(out_pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) != 0) {
        return -1;
    }
    if (mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(*out_pk),
                            mbedtls_ctr_drbg_random, ctr_drbg) != 0) {
        return -1;
    }
    if (opt_key_der_out != NULL && opt_key_der_len != NULL) {
        int klen = mbedtls_pk_write_key_der(out_pk, opt_key_der_out, 256u);
        if (klen > 0) {
            memmove(opt_key_der_out, opt_key_der_out + (256u - (size_t)klen),
                    (size_t)klen);
            *opt_key_der_len = (size_t)klen;
        }
    }
#endif

    mbedtls_x509write_cert writer;
    mbedtls_x509write_crt_init(&writer);
    mbedtls_x509write_crt_set_version(&writer, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&writer, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&writer, out_pk);
    mbedtls_x509write_crt_set_issuer_key(&writer, out_pk);

    uint8_t serial[16];
    if (peer_pal_random_bytes(serial, sizeof(serial)) != 0) {
        mbedtls_x509write_crt_free(&writer);
        return -1;
    }
    serial[0] &= 0x7Fu;
    if (serial[0] == 0) {
        serial[0] = 1u;
    }

    char subject_dn[48];
    snprintf(subject_dn, sizeof(subject_dn),
             "CN=RodakOS-%02X%02X%02X%02X%02X%02X",
             serial[1], serial[2], serial[3], serial[4], serial[5], serial[6]);

    int sret = mbedtls_x509write_crt_set_serial_raw(&writer, serial, sizeof(serial));
    if (sret != 0 ||
        mbedtls_x509write_crt_set_subject_name(&writer, subject_dn) != 0 ||
        mbedtls_x509write_crt_set_issuer_name(&writer, subject_dn) != 0 ||
        mbedtls_x509write_crt_set_validity(&writer, "20240101000000",
                                           "20361231235959") != 0 ||
        mbedtls_x509write_crt_set_basic_constraints(&writer, 0, -1) != 0) {
        mbedtls_x509write_crt_free(&writer);
        return -1;
    }

    const size_t der_cap = 1024u;
    uint8_t *der_buf = (uint8_t *)peer_pal_malloc(der_cap);
    if (der_buf == NULL) {
        mbedtls_x509write_crt_free(&writer);
        return -1;
    }
#if MBEDTLS_VERSION_MAJOR >= 4
    int der_len = mbedtls_x509write_crt_der(&writer, der_buf, der_cap);
#else
    int der_len = mbedtls_x509write_crt_der(&writer, der_buf, der_cap,
                                            mbedtls_ctr_drbg_random, ctr_drbg);
#endif
    mbedtls_x509write_crt_free(&writer);
    if (der_len <= 0 || (size_t)der_len > der_cap) {
        peer_pal_free(der_buf);
        return -1;
    }

    const uint8_t *der_start = der_buf + (der_cap - (size_t)der_len);
    int rc = 0;
    if (mbedtls_x509_crt_parse_der(out_crt, der_start, (size_t)der_len) != 0 ||
        peer_dtls_compute_sha256_fp(der_start, (size_t)der_len, out_fp) != 0) {
        rc = -1;
    } else if (opt_cert_der_out != NULL && opt_cert_der_len != NULL) {
        memcpy(opt_cert_der_out, der_start, (size_t)der_len);
        *opt_cert_der_len = (size_t)der_len;
    }
    peer_pal_free(der_buf);
    return rc;
}

int peer_dtls_pre_generate_cert(void)
{
    if (g_cached_cert.ready) {
        return 0;
    }
    mbedtls_x509_crt crt;
    mbedtls_pk_context pk;
    mbedtls_x509_crt_init(&crt);
    mbedtls_pk_init(&pk);

    int rc = -1;
#if MBEDTLS_VERSION_MAJOR >= 4
    mbedtls_svc_key_id_t key_id = MBEDTLS_SVC_KEY_ID_INIT;
    uint8_t has_key = 0;
    rc = generate_ephemeral_ecdsa_cert(&crt, &pk, &key_id, &has_key,
                                       g_cached_cert.fingerprint,
                                       g_cached_cert.cert_der,
                                       &g_cached_cert.cert_der_len,
                                       g_cached_cert.key_der,
                                       &g_cached_cert.key_der_len);
    mbedtls_pk_free(&pk);
    if (has_key) {
        (void)psa_destroy_key(key_id);
    }
#else
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    static const uint8_t kPers[] = "rodakos-webrtc-precert";
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
                              kPers, sizeof(kPers) - 1u) == 0) {
        rc = generate_ephemeral_ecdsa_cert(&crt, &pk, &drbg,
                                           g_cached_cert.fingerprint,
                                           g_cached_cert.cert_der,
                                           &g_cached_cert.cert_der_len,
                                           g_cached_cert.key_der,
                                           &g_cached_cert.key_der_len);
    }
    mbedtls_pk_free(&pk);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
#endif
    mbedtls_x509_crt_free(&crt);

    if (rc == 0 && g_cached_cert.cert_der_len > 0 && g_cached_cert.key_der_len > 0) {
        g_cached_cert.ready = 1u;
        return 0;
    }
    peer_pal_zeroize(&g_cached_cert, sizeof(g_cached_cert));
    return -1;
}

static void dtls_timer_set(void *data, uint32_t int_ms, uint32_t fin_ms)
{
    peer_dtls_timer_t *t = (peer_dtls_timer_t *)data;
    t->int_ms = int_ms;
    t->fin_ms = fin_ms;
    if (fin_ms != 0) {
        t->start_ms = peer_pal_time_ms();
    }
}

static int dtls_timer_get(void *data)
{
    const peer_dtls_timer_t *t = (const peer_dtls_timer_t *)data;
    if (t->fin_ms == 0) {
        return -1;
    }
    uint64_t elapsed = peer_pal_time_ms() - t->start_ms;
    if (elapsed >= t->fin_ms) {
        return 2;
    }
    if (elapsed >= t->int_ms) {
        return 1;
    }
    return 0;
}

static int dtls_bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    peer_dtls_t *dtls = (peer_dtls_t *)ctx;
    if (dtls == NULL || dtls->tx_cb == NULL) {
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    int sent = dtls->tx_cb(dtls->tx_ctx, buf, len);
    if (sent > 0) {
        return sent;
    }
    if (sent == 0) {
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    }
    return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int dtls_bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    peer_dtls_t *dtls = (peer_dtls_t *)ctx;
    if (dtls == NULL || dtls->rx_queue == NULL || dtls->rx_count == 0) {
        return MBEDTLS_ERR_SSL_WANT_READ;
    }
    const peer_dtls_pkt_t *pkt = &dtls->rx_queue[dtls->rx_head];
    size_t copy_len = (pkt->len <= len) ? pkt->len : len;
    memcpy(buf, pkt->data, copy_len);
    dtls->rx_head = (dtls->rx_head + 1u) % PEER_DTLS_RX_QUEUE_CAP;
    dtls->rx_count--;
    return (int)copy_len;
}

static int peer_dtls_verify_cb(void *ctx, mbedtls_x509_crt *crt,
                               int depth, uint32_t *flags)
{
    peer_dtls_t *dtls = (peer_dtls_t *)ctx;
    if (dtls == NULL || crt == NULL || flags == NULL) {
        return MBEDTLS_ERR_X509_FATAL_ERROR;
    }
    if (depth > 0) {
        *flags = 0;
        return 0;
    }
    if (dtls->expected_remote_fp[0] == '\0' || crt->raw.p == NULL ||
        crt->raw.len == 0) {
        dtls->fingerprint_failed = 1u;
        dtls->peer_cert_verified = 0u;
        *flags |= MBEDTLS_X509_BADCERT_NOT_TRUSTED;
        return MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;
    }

    char actual_fp[PEER_SDP_FINGERPRINT_CHARS + 1u];
    if (peer_dtls_compute_sha256_fp(crt->raw.p, crt->raw.len, actual_fp) != 0 ||
        !peer_pal_ct_equal(actual_fp, dtls->expected_remote_fp,
                           PEER_SDP_FINGERPRINT_CHARS)) {
        PEER_LOGE(TAG, "DTLS remote certificate SHA-256 fingerprint mismatch");
        dtls->fingerprint_failed = 1u;
        dtls->peer_cert_verified = 0u;
        *flags |= MBEDTLS_X509_BADCERT_NOT_TRUSTED;
        return MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;
    }

    /*
     * RFC 8827 §6.5: WebRTC authenticates ephemeral self-signed certificates via
     * exact SDP SHA-256 fingerprint match rather than X.509 CA PKI or wall-clock.
     */
    *flags = 0;
    dtls->peer_cert_verified = 1u;
    return 0;
}

static void free_ssl_session_only(peer_dtls_t *dtls)
{
    if (dtls->ssl_ready) {
        mbedtls_ssl_free(&dtls->ssl);
        mbedtls_ssl_config_free(&dtls->conf);
        mbedtls_ssl_cookie_free(&dtls->cookie_ctx);
        dtls->ssl_ready = 0;
    }
    dtls->rx_head = 0;
    dtls->rx_count = 0;
    dtls->peer_cert_verified = 0;
    dtls->fingerprint_failed = 0;
    memset(&dtls->timer, 0, sizeof(dtls->timer));
}

int peer_dtls_init(peer_dtls_t *dtls)
{
    if (dtls == NULL) {
        return -1;
    }
    memset(dtls, 0, sizeof(*dtls));
    dtls->rx_queue = (peer_dtls_pkt_t *)peer_pal_calloc(
        PEER_DTLS_RX_QUEUE_CAP, sizeof(peer_dtls_pkt_t));
    if (dtls->rx_queue == NULL) {
        return -1;
    }

    mbedtls_x509_crt_init(&dtls->own_cert);
    mbedtls_pk_init(&dtls->own_key);

#if MBEDTLS_VERSION_MAJOR < 4
    mbedtls_entropy_init(&dtls->entropy);
    mbedtls_ctr_drbg_init(&dtls->ctr_drbg);
    static const uint8_t kPers[] = "rodakos-webrtc-dtls";
    if (mbedtls_ctr_drbg_seed(&dtls->ctr_drbg, mbedtls_entropy_func,
                              &dtls->entropy, kPers,
                              sizeof(kPers) - 1u) != 0) {
        peer_dtls_deinit(dtls);
        return -1;
    }
    dtls->rng_ready = 1u;
#endif

    int rc = -1;
    if (g_cached_cert.ready) {
        /* Consume one-shot pre-warmed cert so concurrent peers never share keys. */
        g_cached_cert.ready = 0u;
#if MBEDTLS_VERSION_MAJOR >= 4
        if (psa_crypto_init() == PSA_SUCCESS) {
            psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
            psa_set_key_type(&attr,
                             PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
            psa_set_key_bits(&attr, 256);
            psa_set_key_usage_flags(&attr,
                                    PSA_KEY_USAGE_SIGN_HASH |
                                    PSA_KEY_USAGE_SIGN_MESSAGE |
                                    PSA_KEY_USAGE_VERIFY_HASH |
                                    PSA_KEY_USAGE_VERIFY_MESSAGE);
            psa_set_key_algorithm(&attr, MBEDTLS_PK_ALG_ECDSA(PSA_ALG_ANY_HASH));
            mbedtls_svc_key_id_t kid = MBEDTLS_SVC_KEY_ID_INIT;
            if (psa_import_key(&attr, g_cached_cert.key_der,
                               g_cached_cert.key_der_len, &kid) == PSA_SUCCESS) {
                if (mbedtls_pk_wrap_psa(&dtls->own_key, kid) == 0 &&
                    mbedtls_x509_crt_parse_der(&dtls->own_cert,
                                               g_cached_cert.cert_der,
                                               g_cached_cert.cert_der_len) == 0) {
                    dtls->psa_key_id = kid;
                    dtls->has_psa_key = 1u;
                    memcpy(dtls->local_fingerprint, g_cached_cert.fingerprint,
                           sizeof(dtls->local_fingerprint));
                    rc = 0;
                } else {
                    (void)psa_destroy_key(kid);
                }
            }
        }
#else
        if (mbedtls_pk_parse_key(&dtls->own_key, g_cached_cert.key_der,
                                 g_cached_cert.key_der_len, NULL, 0,
                                 mbedtls_ctr_drbg_random,
                                 &dtls->ctr_drbg) == 0 &&
            mbedtls_x509_crt_parse_der(&dtls->own_cert,
                                       g_cached_cert.cert_der,
                                       g_cached_cert.cert_der_len) == 0) {
            memcpy(dtls->local_fingerprint, g_cached_cert.fingerprint,
                   sizeof(dtls->local_fingerprint));
            rc = 0;
        }
#endif
    }

    if (rc != 0) {
        mbedtls_x509_crt_free(&dtls->own_cert);
        mbedtls_pk_free(&dtls->own_key);
        mbedtls_x509_crt_init(&dtls->own_cert);
        mbedtls_pk_init(&dtls->own_key);
#if MBEDTLS_VERSION_MAJOR >= 4
        rc = generate_ephemeral_ecdsa_cert(&dtls->own_cert, &dtls->own_key,
                                           &dtls->psa_key_id, &dtls->has_psa_key,
                                           dtls->local_fingerprint,
                                           NULL, NULL, NULL, NULL);
#else
        rc = generate_ephemeral_ecdsa_cert(&dtls->own_cert, &dtls->own_key,
                                           &dtls->ctr_drbg,
                                           dtls->local_fingerprint,
                                           NULL, NULL, NULL, NULL);
#endif
    }

    if (rc != 0) {
        peer_dtls_deinit(dtls);
        return -1;
    }
    dtls->cert_ready = 1u;
    dtls->state = PEER_DTLS_STATE_IDLE;
    return 0;
}

void peer_dtls_reset_session(peer_dtls_t *dtls)
{
    if (dtls == NULL) {
        return;
    }
    free_ssl_session_only(dtls);
    peer_pal_zeroize(dtls->expected_remote_fp, sizeof(dtls->expected_remote_fp));
    dtls->state = PEER_DTLS_STATE_IDLE;
}

void peer_dtls_close_notify(peer_dtls_t *dtls)
{
    if (dtls == NULL || !dtls->ssl_ready || dtls->state != PEER_DTLS_STATE_CONNECTED) {
        return;
    }
    (void)mbedtls_ssl_close_notify(&dtls->ssl);
    dtls->state = PEER_DTLS_STATE_CLOSED;
}

void peer_dtls_deinit(peer_dtls_t *dtls)
{
    if (dtls == NULL) {
        return;
    }
    free_ssl_session_only(dtls);
    mbedtls_x509_crt_free(&dtls->own_cert);
    mbedtls_pk_free(&dtls->own_key);
#if MBEDTLS_VERSION_MAJOR >= 4
    if (dtls->has_psa_key) {
        (void)psa_destroy_key(dtls->psa_key_id);
        dtls->has_psa_key = 0;
    }
#else
    if (dtls->rng_ready) {
        mbedtls_ctr_drbg_free(&dtls->ctr_drbg);
        mbedtls_entropy_free(&dtls->entropy);
        dtls->rng_ready = 0;
    }
#endif
    if (dtls->rx_queue != NULL) {
        peer_pal_zeroize(dtls->rx_queue,
                         PEER_DTLS_RX_QUEUE_CAP * sizeof(peer_dtls_pkt_t));
        peer_pal_free(dtls->rx_queue);
        dtls->rx_queue = NULL;
    }
    peer_pal_zeroize(dtls, sizeof(*dtls));
}

int peer_dtls_set_expected_fingerprint(peer_dtls_t *dtls,
                                       const char *fingerprint)
{
    if (dtls == NULL || fingerprint == NULL) {
        return -1;
    }
    return canonicalize_fp(fingerprint, dtls->expected_remote_fp);
}

int peer_dtls_start(peer_dtls_t *dtls, bool is_client, bool enable_srtp,
                    const peer_addr4_t *remote_addr,
                    peer_dtls_tx_cb_t tx_cb, void *tx_ctx)
{
    if (dtls == NULL || !dtls->cert_ready ||
        dtls->expected_remote_fp[0] == '\0' || tx_cb == NULL) {
        return -1;
    }
    free_ssl_session_only(dtls);

    dtls->is_client = is_client;
    dtls->enable_srtp = enable_srtp;
    dtls->tx_cb = tx_cb;
    dtls->tx_ctx = tx_ctx;

    mbedtls_ssl_init(&dtls->ssl);
    mbedtls_ssl_config_init(&dtls->conf);
    mbedtls_ssl_cookie_init(&dtls->cookie_ctx);
    dtls->ssl_ready = 1u;

    int endpoint = is_client ? MBEDTLS_SSL_IS_CLIENT : MBEDTLS_SSL_IS_SERVER;
    if (mbedtls_ssl_config_defaults(&dtls->conf, endpoint,
                                    MBEDTLS_SSL_TRANSPORT_DATAGRAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        free_ssl_session_only(dtls);
        dtls->state = PEER_DTLS_STATE_FAILED;
        return -1;
    }

#if MBEDTLS_VERSION_MAJOR < 4
    mbedtls_ssl_conf_rng(&dtls->conf, mbedtls_ctr_drbg_random, &dtls->ctr_drbg);
#endif

    mbedtls_ssl_conf_min_tls_version(&dtls->conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&dtls->conf, MBEDTLS_SSL_VERSION_TLS1_2);

    size_t cs_idx = 0;
#if defined(MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256)
    if (g_cipher_pref == ESP_PEER_DTLS_CIPHER_CHACHA) {
        dtls->ciphersuites[cs_idx++] =
            MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256;
    }
#endif
    dtls->ciphersuites[cs_idx++] =
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256;
#if defined(MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384)
    dtls->ciphersuites[cs_idx++] =
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384;
#endif
#if defined(MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256)
    if (g_cipher_pref != ESP_PEER_DTLS_CIPHER_CHACHA) {
        dtls->ciphersuites[cs_idx++] =
            MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256;
    }
#endif
    dtls->ciphersuites[cs_idx] = 0;
    mbedtls_ssl_conf_ciphersuites(&dtls->conf, dtls->ciphersuites);

    /*
     * Configure mutual certificate verification on BOTH Client and Server:
     *  - `ca_chain = &own_cert` + `VERIFY_OPTIONAL` prompts Server to send
     *    CertificateRequest while `CERT_REQ_CA_LIST_DISABLED` omits CA DN hints
     *    so browsers always present their self-signed WebRTC client certificate.
     *  - `peer_dtls_verify_cb` enforces exact SDP SHA-256 fingerprint match and
     *    post-handshake `peer_cert_verified == 1` rejects empty 0-cert chains.
     */
    mbedtls_ssl_conf_authmode(&dtls->conf, MBEDTLS_SSL_VERIFY_OPTIONAL);
    mbedtls_ssl_conf_ca_chain(&dtls->conf, &dtls->own_cert, NULL);
    mbedtls_ssl_conf_verify(&dtls->conf, peer_dtls_verify_cb, dtls);
#if defined(MBEDTLS_SSL_SRV_C)
    if (!is_client) {
        mbedtls_ssl_conf_cert_req_ca_list(&dtls->conf,
                                          MBEDTLS_SSL_CERT_REQ_CA_LIST_DISABLED);
    }
#endif

    if (mbedtls_ssl_conf_own_cert(&dtls->conf, &dtls->own_cert,
                                  &dtls->own_key) != 0) {
        free_ssl_session_only(dtls);
        dtls->state = PEER_DTLS_STATE_FAILED;
        return -1;
    }

#if defined(MBEDTLS_SSL_DTLS_ANTI_REPLAY)
    mbedtls_ssl_conf_dtls_anti_replay(&dtls->conf,
                                      MBEDTLS_SSL_ANTI_REPLAY_ENABLED);
#endif
#if defined(MBEDTLS_SSL_RENEGOTIATION)
    mbedtls_ssl_conf_renegotiation(&dtls->conf,
                                   MBEDTLS_SSL_RENEGOTIATION_DISABLED);
#endif
    mbedtls_ssl_conf_handshake_timeout(&dtls->conf, 250u, 4000u);

#if defined(MBEDTLS_SSL_DTLS_HELLO_VERIFY) && defined(MBEDTLS_SSL_SRV_C)
    if (!is_client) {
#if MBEDTLS_VERSION_MAJOR >= 4
        int ck_rc = mbedtls_ssl_cookie_setup(&dtls->cookie_ctx);
#else
        int ck_rc = mbedtls_ssl_cookie_setup(&dtls->cookie_ctx,
                                             mbedtls_ctr_drbg_random,
                                             &dtls->ctr_drbg);
#endif
        if (ck_rc != 0) {
            free_ssl_session_only(dtls);
            dtls->state = PEER_DTLS_STATE_FAILED;
            return -1;
        }
        mbedtls_ssl_conf_dtls_cookies(&dtls->conf, mbedtls_ssl_cookie_write,
                                      mbedtls_ssl_cookie_check,
                                      &dtls->cookie_ctx);
    }
#endif

#if defined(MBEDTLS_SSL_DTLS_SRTP)
    if (enable_srtp) {
        static const mbedtls_ssl_srtp_profile kSrtpProfiles[] = {
            MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80,
            MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_32,
            MBEDTLS_TLS_SRTP_UNSET,
        };
        (void)mbedtls_ssl_conf_dtls_srtp_protection_profiles(&dtls->conf,
                                                             kSrtpProfiles);
    }
#endif

    if (mbedtls_ssl_setup(&dtls->ssl, &dtls->conf) != 0) {
        free_ssl_session_only(dtls);
        dtls->state = PEER_DTLS_STATE_FAILED;
        return -1;
    }

    mbedtls_ssl_set_mtu(&dtls->ssl, PEER_DTLS_MTU);
    mbedtls_ssl_set_bio(&dtls->ssl, dtls, dtls_bio_send, dtls_bio_recv, NULL);
    mbedtls_ssl_set_timer_cb(&dtls->ssl, &dtls->timer,
                             dtls_timer_set, dtls_timer_get);

#if defined(MBEDTLS_SSL_DTLS_HELLO_VERIFY) && defined(MBEDTLS_SSL_SRV_C)
    if (!is_client) {
        memset(dtls->client_id, 0, sizeof(dtls->client_id));
        if (remote_addr != NULL) {
            memcpy(dtls->client_id, &remote_addr->ip_be, 4u);
            peer_put16_be(dtls->client_id + 4u, remote_addr->port);
        }
        if (mbedtls_ssl_set_client_transport_id(&dtls->ssl, dtls->client_id,
                                                sizeof(dtls->client_id)) != 0) {
            free_ssl_session_only(dtls);
            dtls->state = PEER_DTLS_STATE_FAILED;
            return -1;
        }
    }
#else
    (void)remote_addr;
#endif

    dtls->state = PEER_DTLS_STATE_HANDSHAKING;
    return 0;
}

int peer_dtls_feed_packet(peer_dtls_t *dtls, const uint8_t *data, size_t len)
{
    if (dtls == NULL || dtls->rx_queue == NULL || data == NULL ||
        len == 0 || len > PEER_MAX_MTU) {
        return -1;
    }
    if (dtls->state != PEER_DTLS_STATE_HANDSHAKING &&
        dtls->state != PEER_DTLS_STATE_CONNECTED) {
        return -1;
    }
    if (dtls->rx_count >= PEER_DTLS_RX_QUEUE_CAP) {
        return -1;
    }
    size_t tail = (dtls->rx_head + dtls->rx_count) % PEER_DTLS_RX_QUEUE_CAP;
    memcpy(dtls->rx_queue[tail].data, data, len);
    dtls->rx_queue[tail].len = len;
    dtls->rx_count++;
    dtls->rx_records_fed++;
    return 0;
}

int peer_dtls_step(peer_dtls_t *dtls, peer_dtls_rx_app_cb_t on_app,
                   void *app_ctx)
{
    if (dtls == NULL || !dtls->ssl_ready) {
        return -1;
    }
    if (dtls->state == PEER_DTLS_STATE_FAILED) {
        return -1;
    }
    if (dtls->state == PEER_DTLS_STATE_CLOSED ||
        dtls->state == PEER_DTLS_STATE_IDLE) {
        return 0;
    }

    for (size_t iter = 0; iter < 64u && dtls->state == PEER_DTLS_STATE_HANDSHAKING; ++iter) {
        int rc = mbedtls_ssl_handshake(&dtls->ssl);
        if (rc == 0) {
            if (!dtls->peer_cert_verified || dtls->fingerprint_failed) {
                PEER_LOGE(TAG, "DTLS handshake rejected: missing or mismatched peer certificate");
                (void)mbedtls_ssl_close_notify(&dtls->ssl);
                dtls->state = PEER_DTLS_STATE_FAILED;
                return -1;
            }
            dtls->state = PEER_DTLS_STATE_CONNECTED;
            PEER_LOGI(TAG, "DTLS 1.2 connected (%s, cipher=%s)",
                      dtls->is_client ? "client" : "server",
                      mbedtls_ssl_get_ciphersuite(&dtls->ssl));
            /* Return before draining application records so caller starts SCTP first. */
            return 0;
        }
        if (rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            return 0;
        }
        if (rc == MBEDTLS_ERR_SSL_WANT_READ) {
            if (dtls->rx_count == 0) {
                return 0;
            }
            continue;
        }
#if defined(MBEDTLS_SSL_DTLS_HELLO_VERIFY) && defined(MBEDTLS_SSL_SRV_C)
        if (rc == MBEDTLS_ERR_SSL_HELLO_VERIFY_REQUIRED && !dtls->is_client) {
            /* Preserve exact client transport ID across stateless HelloVerifyRequest reset. */
            if (mbedtls_ssl_session_reset(&dtls->ssl) != 0 ||
                mbedtls_ssl_set_client_transport_id(&dtls->ssl, dtls->client_id,
                                                    sizeof(dtls->client_id)) != 0) {
                dtls->state = PEER_DTLS_STATE_FAILED;
                return -1;
            }
            dtls->peer_cert_verified = 0;
            dtls->fingerprint_failed = 0;
            continue;
        }
#endif
        PEER_LOGE(TAG, "DTLS handshake failed: -0x%04x", (unsigned)(-rc));
        dtls->state = PEER_DTLS_STATE_FAILED;
        return -1;
    }

    if (dtls->state == PEER_DTLS_STATE_CONNECTED) {
        for (size_t iter = 0;
             iter < 64u && (dtls->rx_count > 0 || mbedtls_ssl_check_pending(&dtls->ssl));
             ++iter) {
            int n = mbedtls_ssl_read(&dtls->ssl, dtls->app_buf, sizeof(dtls->app_buf));
            if (n > 0) {
                dtls->app_packets_delivered++;
                if (on_app != NULL) {
                    on_app(app_ctx, dtls->app_buf, (size_t)n);
                    if (dtls->state == PEER_DTLS_STATE_FAILED) {
                        return -1;
                    }
                }
                continue;
            }
            if (n == MBEDTLS_ERR_SSL_WANT_WRITE) {
                break;
            }
            if (n == MBEDTLS_ERR_SSL_WANT_READ) {
                if (dtls->rx_count == 0) {
                    break;
                }
                continue;
            }
            if (n == 0 || n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
                dtls->state = PEER_DTLS_STATE_CLOSED;
                return 0;
            }
            /* Drop non-fatal corrupted/unexpected DTLS datagrams cleanly. */
            if (n == MBEDTLS_ERR_SSL_INVALID_MAC ||
                n == MBEDTLS_ERR_SSL_INVALID_RECORD ||
                n == MBEDTLS_ERR_SSL_UNEXPECTED_MESSAGE) {
                continue;
            }
            dtls->state = PEER_DTLS_STATE_FAILED;
            return -1;
        }
    }
    return 0;
}

size_t peer_dtls_max_out_payload(const peer_dtls_t *dtls)
{
    if (dtls == NULL || !dtls->ssl_ready || dtls->state != PEER_DTLS_STATE_CONNECTED) {
        return 0;
    }
    /* Record expansion depends on the negotiated cipher suite. */
    int limit = mbedtls_ssl_get_max_out_record_payload(&dtls->ssl);
    return limit > 0 ? (size_t)limit : 0u;
}

int peer_dtls_send(peer_dtls_t *dtls, const uint8_t *data, size_t len)
{
    if (dtls == NULL || !dtls->ssl_ready ||
        dtls->state != PEER_DTLS_STATE_CONNECTED ||
        !dtls->peer_cert_verified || dtls->fingerprint_failed ||
        data == NULL || len == 0 || len > PEER_MAX_MTU) {
        return -1;
    }
    int rc = mbedtls_ssl_write(&dtls->ssl, data, len);
    if (rc == (int)len) {
        return rc;
    }
    if (rc == MBEDTLS_ERR_SSL_WANT_WRITE || rc == MBEDTLS_ERR_SSL_WANT_READ) {
        return 0;
    }
    dtls->state = PEER_DTLS_STATE_FAILED;
    return -1;
}
