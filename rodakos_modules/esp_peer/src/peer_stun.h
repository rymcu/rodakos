/*
 * SPDX-FileCopyrightText: 2026 RodakOS Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "peer_pal.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PEER_STUN_HEADER_BYTES      20u
#define PEER_STUN_MAGIC_COOKIE      0x2112A442u
#define PEER_STUN_FINGERPRINT_XOR   0x5354554Eu
#define PEER_STUN_TX_ID_BYTES       12u

#define PEER_STUN_BINDING_REQUEST        0x0001u
#define PEER_STUN_BINDING_INDICATION     0x0011u
#define PEER_STUN_BINDING_RESPONSE       0x0101u
#define PEER_STUN_BINDING_ERROR_RESPONSE 0x0111u

#define PEER_STUN_ATTR_MAPPED_ADDRESS     0x0001u
#define PEER_STUN_ATTR_USERNAME           0x0006u
#define PEER_STUN_ATTR_MESSAGE_INTEGRITY        0x0008u
#define PEER_STUN_ATTR_ERROR_CODE               0x0009u
#define PEER_STUN_ATTR_MESSAGE_INTEGRITY_SHA256 0x001Cu
#define PEER_STUN_ATTR_XOR_MAPPED_ADDRESS       0x0020u
#define PEER_STUN_ATTR_PRIORITY           0x0024u
#define PEER_STUN_ATTR_USE_CANDIDATE      0x0025u
#define PEER_STUN_ATTR_SOFTWARE           0x8022u
#define PEER_STUN_ATTR_FINGERPRINT        0x8028u
#define PEER_STUN_ATTR_ICE_CONTROLLED     0x8029u
#define PEER_STUN_ATTR_ICE_CONTROLLING    0x802Au

typedef enum {
    PEER_PKT_UNKNOWN = 0,
    PEER_PKT_STUN    = 1,
    PEER_PKT_DTLS    = 2,
    PEER_PKT_RTP     = 3,
} peer_rfc7983_kind_t;

typedef struct {
    uint16_t     msg_type;
    uint16_t     msg_length;
    uint8_t      tx_id[PEER_STUN_TX_ID_BYTES];
    char         username[514];
    uint32_t     priority;
    uint64_t     tie_breaker;
    uint16_t     error_code;
    peer_addr4_t mapped_addr;
    uint8_t      message_integrity[20];
    uint32_t     fingerprint;
    size_t       integrity_offset;
    size_t       fingerprint_offset;
    uint8_t      has_username;
    uint8_t      has_priority;
    uint8_t      has_use_candidate;
    uint8_t      has_controlling;
    uint8_t      has_controlled;
    uint8_t      has_xor_mapped;
    uint8_t      has_mapped;
    uint8_t      has_integrity;
    uint8_t      has_fingerprint;
    uint8_t      has_error_code;
} peer_stun_msg_t;

/* RFC 7983 §7 strict first-byte demultiplexing on a single BUNDLE UDP port. */
static inline peer_rfc7983_kind_t peer_rfc7983_classify(uint8_t first_byte)
{
    if (first_byte <= 3u) {
        return PEER_PKT_STUN;
    }
    if (first_byte >= 20u && first_byte <= 63u) {
        return PEER_PKT_DTLS;
    }
    if (first_byte >= 128u && first_byte <= 191u) {
        return PEER_PKT_RTP;
    }
    return PEER_PKT_UNKNOWN;
}

uint32_t peer_stun_crc32(const uint8_t *data, size_t len);
int      peer_stun_hmac_sha1(const uint8_t *data, size_t data_len,
                             const char *key, size_t key_len,
                             uint8_t out_hmac[20]);

int peer_stun_parse(const uint8_t *buf, size_t len, peer_stun_msg_t *out);
int peer_stun_verify(const uint8_t *buf, size_t len,
                     const peer_stun_msg_t *parsed,
                     const char *password);

int peer_stun_build_binding_request(uint8_t *out, size_t cap, size_t *out_len,
                                    uint8_t out_tx_id[PEER_STUN_TX_ID_BYTES],
                                    const char *username,
                                    const char *remote_password,
                                    uint32_t priority,
                                    bool controlling,
                                    uint64_t tie_breaker,
                                    bool use_candidate);

int peer_stun_build_binding_response(uint8_t *out, size_t cap, size_t *out_len,
                                     const uint8_t tx_id[PEER_STUN_TX_ID_BYTES],
                                     const peer_addr4_t *mapped_src,
                                     const char *local_password);

#ifdef __cplusplus
}
#endif
