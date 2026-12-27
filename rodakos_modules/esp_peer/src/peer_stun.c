/*
 * SPDX-FileCopyrightText: 2026 RodakOS Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "peer_stun.h"

#include <mbedtls/version.h>
#if MBEDTLS_VERSION_MAJOR >= 4
#include <psa/crypto.h>
#else
#include <mbedtls/md.h>
#endif
#include <string.h>

uint32_t peer_stun_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; ++b) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

int peer_stun_hmac_sha1(const uint8_t *data, size_t data_len,
                        const char *key, size_t key_len,
                        uint8_t out_hmac[20])
{
    if (data == NULL || key == NULL || key_len == 0 || out_hmac == NULL) {
        return -1;
    }
#if MBEDTLS_VERSION_MAJOR >= 4
    if (psa_crypto_init() != PSA_SUCCESS) {
        return -1;
    }
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_HMAC);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_set_key_algorithm(&attr, PSA_ALG_HMAC(PSA_ALG_SHA_1));
    mbedtls_svc_key_id_t key_id = MBEDTLS_SVC_KEY_ID_INIT;
    if (psa_import_key(&attr, (const uint8_t *)key, key_len, &key_id) != PSA_SUCCESS) {
        return -1;
    }
    size_t mac_len = 0;
    psa_status_t st = psa_mac_compute(key_id, PSA_ALG_HMAC(PSA_ALG_SHA_1),
                                      data, data_len, out_hmac, 20u, &mac_len);
    psa_destroy_key(key_id);
    return (st == PSA_SUCCESS && mac_len == 20u) ? 0 : -1;
#else
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
    if (md == NULL) {
        return -1;
    }
    return mbedtls_md_hmac(md, (const unsigned char *)key, key_len,
                           data, data_len, out_hmac) == 0 ? 0 : -1;
#endif
}

int peer_stun_parse(const uint8_t *buf, size_t len, peer_stun_msg_t *out)
{
    if (buf == NULL || out == NULL || len < PEER_STUN_HEADER_BYTES ||
        len > PEER_MAX_MTU || peer_rfc7983_classify(buf[0]) != PEER_PKT_STUN) {
        return -1;
    }
    uint16_t msg_type = peer_u16_be(buf);
    uint16_t msg_len = peer_u16_be(buf + 2);
    uint32_t cookie = peer_u32_be(buf + 4);
    if ((msg_type & 0xC000u) != 0 || (msg_len & 3u) != 0 ||
        (size_t)msg_len + PEER_STUN_HEADER_BYTES != len ||
        cookie != PEER_STUN_MAGIC_COOKIE) {
        return -1;
    }

    memset(out, 0, sizeof(*out));
    out->msg_type = msg_type;
    out->msg_length = msg_len;
    memcpy(out->tx_id, buf + 8, PEER_STUN_TX_ID_BYTES);

    size_t pos = PEER_STUN_HEADER_BYTES;
    while (pos < len) {
        if (len - pos < 4u) {
            return -1;
        }
        uint16_t attr_type = peer_u16_be(buf + pos);
        uint16_t attr_len = peer_u16_be(buf + pos + 2);
        size_t padded_len = ((size_t)attr_len + 3u) & ~(size_t)3u;
        if (padded_len > len - pos - 4u) {
            return -1;
        }
        /* RFC 8489 §14.5 & §14.7: FINGERPRINT must be final; only MI-SHA256 or FINGERPRINT may follow MESSAGE-INTEGRITY. */
        if (out->has_fingerprint) {
            return -1;
        }
        if (out->has_integrity &&
            attr_type != PEER_STUN_ATTR_FINGERPRINT &&
            attr_type != PEER_STUN_ATTR_MESSAGE_INTEGRITY_SHA256) {
            return -1;
        }

        const uint8_t *val = buf + pos + 4u;
        switch (attr_type) {
            case PEER_STUN_ATTR_USERNAME:
                if (out->has_username || attr_len == 0 ||
                    attr_len >= sizeof(out->username) ||
                    memchr(val, 0, attr_len) != NULL ||
                    !peer_utf8_valid(val, attr_len)) {
                    return -1;
                }
                memcpy(out->username, val, attr_len);
                out->username[attr_len] = '\0';
                out->has_username = 1;
                break;

            case PEER_STUN_ATTR_MESSAGE_INTEGRITY:
                if (out->has_integrity || attr_len != 20u) {
                    return -1;
                }
                memcpy(out->message_integrity, val, 20u);
                out->integrity_offset = pos;
                out->has_integrity = 1;
                break;

            case PEER_STUN_ATTR_MESSAGE_INTEGRITY_SHA256:
                if (attr_len < 16u || attr_len > 32u || (attr_len & 3u) != 0) {
                    return -1;
                }
                break;

            case PEER_STUN_ATTR_FINGERPRINT: {
                if (attr_len != 4u || pos + 8u != len) {
                    return -1;
                }
                uint32_t actual_fp = peer_u32_be(val);
                uint32_t expected_fp = peer_stun_crc32(buf, pos) ^ PEER_STUN_FINGERPRINT_XOR;
                if (actual_fp != expected_fp) {
                    return -1;
                }
                out->fingerprint = actual_fp;
                out->fingerprint_offset = pos;
                out->has_fingerprint = 1;
                break;
            }

            case PEER_STUN_ATTR_XOR_MAPPED_ADDRESS:
            case PEER_STUN_ATTR_MAPPED_ADDRESS: {
                bool is_xor = (attr_type == PEER_STUN_ATTR_XOR_MAPPED_ADDRESS);
                if ((is_xor && out->has_xor_mapped) || (!is_xor && out->has_mapped)) {
                    return -1;
                }
                if (attr_len < 4u || val[0] != 0u) {
                    return -1;
                }
                if (val[1] == 0x01u) {
                    if (attr_len != 8u) {
                        return -1;
                    }
                    uint16_t port = peer_u16_be(val + 2);
                    uint8_t ip_bytes[4];
                    memcpy(ip_bytes, val + 4, 4);
                    if (is_xor) {
                        port ^= (uint16_t)(PEER_STUN_MAGIC_COOKIE >> 16);
                        for (size_t k = 0; k < 4; ++k) {
                            ip_bytes[k] ^= buf[4 + k];
                        }
                    }
                    if (is_xor || !out->has_xor_mapped) {
                        memcpy(&out->mapped_addr.ip_be, ip_bytes, 4);
                        out->mapped_addr.port = port;
                        out->mapped_addr.valid = (port != 0) ? 1u : 0u;
                    }
                } else if (val[1] == 0x02u) {
                    if (attr_len != 20u) {
                        return -1;
                    }
                } else {
                    return -1;
                }
                if (is_xor) {
                    out->has_xor_mapped = 1;
                } else {
                    out->has_mapped = 1;
                }
                break;
            }

            case PEER_STUN_ATTR_PRIORITY:
                if (out->has_priority || attr_len != 4u) {
                    return -1;
                }
                out->priority = peer_u32_be(val);
                out->has_priority = 1;
                break;

            case PEER_STUN_ATTR_USE_CANDIDATE:
                if (out->has_use_candidate || attr_len != 0u) {
                    return -1;
                }
                out->has_use_candidate = 1;
                break;

            case PEER_STUN_ATTR_ICE_CONTROLLING:
            case PEER_STUN_ATTR_ICE_CONTROLLED:
                if (attr_len != 8u || out->has_controlling || out->has_controlled) {
                    return -1;
                }
                out->tie_breaker = ((uint64_t)peer_u32_be(val) << 32) |
                                   (uint64_t)peer_u32_be(val + 4);
                if (attr_type == PEER_STUN_ATTR_ICE_CONTROLLING) {
                    out->has_controlling = 1;
                } else {
                    out->has_controlled = 1;
                }
                break;

            case PEER_STUN_ATTR_ERROR_CODE:
                if (out->has_error_code || attr_len < 4u ||
                    val[0] != 0 || val[1] != 0 ||
                    val[2] < 3u || val[2] > 6u || val[3] > 99u) {
                    return -1;
                }
                out->error_code = (uint16_t)(val[2] * 100u + val[3]);
                out->has_error_code = 1;
                break;

            default:
                /* RFC 8489 §14.1: reject unknown comprehension-required (< 0x8000)
                 * attributes on requests only; ignore them on responses/indications. */
                if ((msg_type & 0x0110u) == 0x0000u && (attr_type & 0x8000u) == 0) {
                    return -1;
                }
                break;
        }
        pos += 4u + padded_len;
    }
    return 0;
}

static int stun_hmac_sha1_two_parts(const uint8_t *p1, size_t n1,
                                    const uint8_t *p2, size_t n2,
                                    const char *key, size_t key_len,
                                    uint8_t out_hmac[20])
{
#if MBEDTLS_VERSION_MAJOR >= 4
    if (psa_crypto_init() != PSA_SUCCESS) {
        return -1;
    }
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_HMAC);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_set_key_algorithm(&attr, PSA_ALG_HMAC(PSA_ALG_SHA_1));
    mbedtls_svc_key_id_t key_id = MBEDTLS_SVC_KEY_ID_INIT;
    if (psa_import_key(&attr, (const uint8_t *)key, key_len, &key_id) != PSA_SUCCESS) {
        return -1;
    }
    psa_mac_operation_t op = PSA_MAC_OPERATION_INIT;
    size_t mac_len = 0;
    psa_status_t st = psa_mac_sign_setup(&op, key_id, PSA_ALG_HMAC(PSA_ALG_SHA_1));
    if (st == PSA_SUCCESS && n1 > 0) {
        st = psa_mac_update(&op, p1, n1);
    }
    if (st == PSA_SUCCESS && n2 > 0) {
        st = psa_mac_update(&op, p2, n2);
    }
    if (st == PSA_SUCCESS) {
        st = psa_mac_sign_finish(&op, out_hmac, 20u, &mac_len);
    } else {
        (void)psa_mac_abort(&op);
    }
    psa_destroy_key(key_id);
    return (st == PSA_SUCCESS && mac_len == 20u) ? 0 : -1;
#else
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
    if (md == NULL) {
        return -1;
    }
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    int rc = mbedtls_md_setup(&ctx, md, 1);
    if (rc == 0) {
        rc = mbedtls_md_hmac_starts(&ctx, (const unsigned char *)key, key_len);
    }
    if (rc == 0 && n1 > 0) {
        rc = mbedtls_md_hmac_update(&ctx, p1, n1);
    }
    if (rc == 0 && n2 > 0) {
        rc = mbedtls_md_hmac_update(&ctx, p2, n2);
    }
    if (rc == 0) {
        rc = mbedtls_md_hmac_finish(&ctx, out_hmac);
    }
    mbedtls_md_free(&ctx);
    return rc == 0 ? 0 : -1;
#endif
}

int peer_stun_verify(const uint8_t *buf, size_t len,
                     const peer_stun_msg_t *parsed,
                     const char *password)
{
    if (buf == NULL || parsed == NULL || password == NULL || password[0] == '\0' ||
        !parsed->has_integrity || parsed->integrity_offset < PEER_STUN_HEADER_BYTES ||
        parsed->integrity_offset + 24u > len) {
        return -1;
    }

    uint8_t hdr4[4];
    hdr4[0] = buf[0];
    hdr4[1] = buf[1];
    peer_put16_be(hdr4 + 2u,
                  (uint16_t)(parsed->integrity_offset + 24u - PEER_STUN_HEADER_BYTES));

    uint8_t expected[20];
    int rc = stun_hmac_sha1_two_parts(hdr4, sizeof(hdr4),
                                      buf + 4u, parsed->integrity_offset - 4u,
                                      password, strlen(password), expected);
    if (rc != 0) {
        return -1;
    }
    bool ok = peer_pal_ct_equal(expected, parsed->message_integrity, 20u);
    peer_pal_zeroize(expected, sizeof(expected));
    return ok ? 0 : -1;
}

static int stun_append_attr(uint8_t *buf, size_t cap, size_t *len,
                            uint16_t type, const uint8_t *val, uint16_t val_len)
{
    size_t padded = ((size_t)val_len + 3u) & ~(size_t)3u;
    if (*len < PEER_STUN_HEADER_BYTES || 4u + padded > cap - *len) {
        return -1;
    }
    peer_put16_be(buf + *len, type);
    peer_put16_be(buf + *len + 2u, val_len);
    memset(buf + *len + 4u, 0, padded);
    if (val_len > 0 && val != NULL) {
        memcpy(buf + *len + 4u, val, val_len);
    }
    *len += 4u + padded;
    peer_put16_be(buf + 2u, (uint16_t)(*len - PEER_STUN_HEADER_BYTES));
    return 0;
}

static int stun_finalize_short_term(uint8_t *buf, size_t cap, size_t *len,
                                    const char *password)
{
    if (password == NULL || password[0] == '\0' || *len + 32u > cap) {
        return -1;
    }
    /* Compute MESSAGE-INTEGRITY with header length covering the 24-byte MI TLV. */
    peer_put16_be(buf + 2u, (uint16_t)(*len + 24u - PEER_STUN_HEADER_BYTES));
    uint8_t hmac[20];
    if (peer_stun_hmac_sha1(buf, *len, password, strlen(password), hmac) != 0) {
        return -1;
    }
    if (stun_append_attr(buf, cap, len, PEER_STUN_ATTR_MESSAGE_INTEGRITY, hmac, 20u) != 0) {
        peer_pal_zeroize(hmac, sizeof(hmac));
        return -1;
    }
    peer_pal_zeroize(hmac, sizeof(hmac));

    /* Compute FINGERPRINT with header length covering the final 8-byte FP TLV. */
    peer_put16_be(buf + 2u, (uint16_t)(*len + 8u - PEER_STUN_HEADER_BYTES));
    uint32_t fp = peer_stun_crc32(buf, *len) ^ PEER_STUN_FINGERPRINT_XOR;
    uint8_t fp_bytes[4];
    peer_put32_be(fp_bytes, fp);
    return stun_append_attr(buf, cap, len, PEER_STUN_ATTR_FINGERPRINT, fp_bytes, 4u);
}

int peer_stun_build_binding_request(uint8_t *out, size_t cap, size_t *out_len,
                                    uint8_t out_tx_id[PEER_STUN_TX_ID_BYTES],
                                    const char *username,
                                    const char *remote_password,
                                    uint32_t priority,
                                    bool controlling,
                                    uint64_t tie_breaker,
                                    bool use_candidate)
{
    if (out == NULL || out_len == NULL || cap < 128u) {
        return -1;
    }
    uint8_t tx_id[PEER_STUN_TX_ID_BYTES];
    if (peer_pal_random_bytes(tx_id, sizeof(tx_id)) != 0) {
        return -1;
    }
    peer_put16_be(out, PEER_STUN_BINDING_REQUEST);
    peer_put16_be(out + 2u, 0u);
    peer_put32_be(out + 4u, PEER_STUN_MAGIC_COOKIE);
    memcpy(out + 8u, tx_id, sizeof(tx_id));
    if (out_tx_id != NULL) {
        memcpy(out_tx_id, tx_id, sizeof(tx_id));
    }
    size_t len = PEER_STUN_HEADER_BYTES;

    /* Bare STUN server binding request when username/remote_password are omitted. */
    if (username == NULL || remote_password == NULL) {
        if (len + 8u > cap) {
            return -1;
        }
        peer_put16_be(out + 2u, (uint16_t)(len + 8u - PEER_STUN_HEADER_BYTES));
        uint32_t fp = peer_stun_crc32(out, len) ^ PEER_STUN_FINGERPRINT_XOR;
        uint8_t fp_bytes[4];
        peer_put32_be(fp_bytes, fp);
        if (stun_append_attr(out, cap, &len, PEER_STUN_ATTR_FINGERPRINT, fp_bytes, 4u) != 0) {
            return -1;
        }
        *out_len = len;
        return 0;
    }

    size_t ulen = strlen(username);
    if (ulen == 0 || ulen > 512u ||
        stun_append_attr(out, cap, &len, PEER_STUN_ATTR_USERNAME,
                         (const uint8_t *)username, (uint16_t)ulen) != 0) {
        return -1;
    }
    uint8_t prio_bytes[4];
    peer_put32_be(prio_bytes, priority);
    if (stun_append_attr(out, cap, &len, PEER_STUN_ATTR_PRIORITY, prio_bytes, 4u) != 0) {
        return -1;
    }
    uint8_t tie_bytes[8];
    peer_put32_be(tie_bytes, (uint32_t)(tie_breaker >> 32));
    peer_put32_be(tie_bytes + 4u, (uint32_t)(tie_breaker & 0xFFFFFFFFu));
    uint16_t role_attr = controlling ? PEER_STUN_ATTR_ICE_CONTROLLING
                                     : PEER_STUN_ATTR_ICE_CONTROLLED;
    if (stun_append_attr(out, cap, &len, role_attr, tie_bytes, 8u) != 0) {
        return -1;
    }
    if (controlling && use_candidate) {
        if (stun_append_attr(out, cap, &len, PEER_STUN_ATTR_USE_CANDIDATE, NULL, 0u) != 0) {
            return -1;
        }
    }
    if (stun_finalize_short_term(out, cap, &len, remote_password) != 0) {
        return -1;
    }
    *out_len = len;
    return 0;
}

int peer_stun_build_binding_response(uint8_t *out, size_t cap, size_t *out_len,
                                     const uint8_t tx_id[PEER_STUN_TX_ID_BYTES],
                                     const peer_addr4_t *mapped_src,
                                     const char *local_password)
{
    if (out == NULL || out_len == NULL || tx_id == NULL ||
        mapped_src == NULL || !mapped_src->valid ||
        local_password == NULL || cap < 96u) {
        return -1;
    }
    peer_put16_be(out, PEER_STUN_BINDING_RESPONSE);
    peer_put16_be(out + 2u, 0u);
    peer_put32_be(out + 4u, PEER_STUN_MAGIC_COOKIE);
    memcpy(out + 8u, tx_id, PEER_STUN_TX_ID_BYTES);
    size_t len = PEER_STUN_HEADER_BYTES;

    uint8_t xmap[8];
    xmap[0] = 0u;
    xmap[1] = 0x01u;
    uint16_t xport = (uint16_t)(mapped_src->port ^ (uint16_t)(PEER_STUN_MAGIC_COOKIE >> 16));
    peer_put16_be(xmap + 2u, xport);
    uint8_t ip_bytes[4];
    memcpy(ip_bytes, &mapped_src->ip_be, 4);
    for (size_t i = 0; i < 4; ++i) {
        xmap[4u + i] = (uint8_t)(ip_bytes[i] ^ out[4u + i]);
    }

    if (stun_append_attr(out, cap, &len, PEER_STUN_ATTR_XOR_MAPPED_ADDRESS, xmap, 8u) != 0) {
        return -1;
    }
    if (stun_finalize_short_term(out, cap, &len, local_password) != 0) {
        return -1;
    }
    *out_len = len;
    return 0;
}
