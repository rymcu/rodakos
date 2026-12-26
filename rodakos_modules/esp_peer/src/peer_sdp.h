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

#define PEER_SDP_MAX_BYTES           8192u
#define PEER_SDP_MAX_LINE            1023u
#define PEER_SDP_FINGERPRINT_CHARS   95u
#define PEER_SDP_MAX_CANDIDATES      64u
#define PEER_DCEP_MAX_MESSAGE_BYTES  65536u

typedef enum {
    PEER_SDP_SETUP_NONE    = 0,
    PEER_SDP_SETUP_ACTIVE  = 1,
    PEER_SDP_SETUP_PASSIVE = 2,
    PEER_SDP_SETUP_ACTPASS = 3,
} peer_sdp_setup_t;

typedef enum {
    PEER_ICE_CAND_HOST  = 0,
    PEER_ICE_CAND_SRFLX = 1,
    PEER_ICE_CAND_PRFLX = 2,
    PEER_ICE_CAND_RELAY = 3,
} peer_ice_cand_type_t;

typedef struct {
    peer_addr4_t         addr;
    uint32_t             priority;
    peer_ice_cand_type_t type;
} peer_ice_candidate_t;

typedef struct {
    char                 ufrag[257];
    char                 pwd[257];
    char                 fingerprint[PEER_SDP_FINGERPRINT_CHARS + 1u];
    char                 mid[64];
    peer_sdp_setup_t     setup;
    uint16_t             sctp_port;
    uint32_t             max_message_size;
    uint8_t              has_application;
    uint8_t              ice_lite;
    size_t               candidate_count;
    peer_ice_candidate_t candidates[PEER_SDP_MAX_CANDIDATES];
} peer_sdp_desc_t;

/*
 * Parse a single ICE candidate string (`candidate:...` or `a=candidate:...`).
 * Returns:
 *   0  on valid IPv4 UDP component-1 candidate written to `out`
 *   1  on syntactically valid candidate skipped cleanly (TCP, IPv6, mDNS .local, component != 1)
 *  -1  on malformed input
 */
int peer_sdp_parse_candidate(const char *line, size_t len, peer_ice_candidate_t *out);

int peer_sdp_parse(const char *sdp, size_t len, peer_sdp_desc_t *out);

int peer_sdp_build(char *out, size_t cap, size_t *out_len,
                   const char *ufrag, const char *pwd,
                   const char *fingerprint,
                   peer_sdp_setup_t setup,
                   const char *mid,
                   uint16_t sctp_port,
                   const peer_ice_candidate_t *local_cands,
                   size_t local_cand_count);

#ifdef __cplusplus
}
#endif
