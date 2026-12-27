/*
 * SPDX-FileCopyrightText: 2026 RodakOS Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "peer_sctp.h"

#include <mbedtls/version.h>
#if MBEDTLS_VERSION_MAJOR >= 4
#include <psa/crypto.h>
#else
#include <mbedtls/md.h>
#endif
#include <string.h>

static const char *TAG = "peer_sctp";

#define SCTP_CHUNK_DATA              0u
#define SCTP_CHUNK_INIT              1u
#define SCTP_CHUNK_INIT_ACK          2u
#define SCTP_CHUNK_SACK              3u
#define SCTP_CHUNK_HEARTBEAT         4u
#define SCTP_CHUNK_HEARTBEAT_ACK     5u
#define SCTP_CHUNK_ABORT             6u
#define SCTP_CHUNK_SHUTDOWN          7u
#define SCTP_CHUNK_SHUTDOWN_ACK      8u
#define SCTP_CHUNK_ERROR             9u
#define SCTP_CHUNK_COOKIE_ECHO       10u
#define SCTP_CHUNK_COOKIE_ACK        11u
#define SCTP_CHUNK_SHUTDOWN_COMPLETE 14u
#define SCTP_CHUNK_RECONFIG          130u
#define SCTP_CHUNK_FORWARD_TSN       192u

#define SCTP_CAUSE_USER_INITIATED_ABORT 12u

#define SCTP_DATA_FLAG_E 0x01u
#define SCTP_DATA_FLAG_B 0x02u
#define SCTP_DATA_FLAG_U 0x04u

#define SCTP_PARAM_STATE_COOKIE       0x0007u
#define SCTP_PARAM_OUT_SSN_RESET_REQ  0x000Du
#define SCTP_PARAM_RECONFIG_RESP      0x0010u
#define SCTP_PARAM_SUPPORTED_EXT      0x8008u
#define SCTP_PARAM_FWD_TSN_SUPPORTED  0xC000u

#define DCEP_MSG_ACK  0x02u
#define DCEP_MSG_OPEN 0x03u

#define SCTP_HEADER_BYTES      12u
#define SCTP_DATA_HEADER_BYTES 16u
/* One poll must fit the default ESP-IDF UDP receive mailbox. */
#define SCTP_MAX_BURST         6u

static inline bool tsn_lt(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) < 0;
}

static inline bool tsn_le(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) <= 0;
}

static inline bool tsn_gt(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) > 0;
}

static inline bool tsn_ge(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) >= 0;
}

static inline bool ssn_gt(uint16_t a, uint16_t b)
{
    return (int16_t)(a - b) > 0;
}

static inline void sctp_mark_in_flight(peer_sctp_t *sctp,
                                       peer_sctp_out_chunk_t *c)
{
    if (!c->in_flight) {
        c->in_flight = 1u;
        sctp->flight_bytes += c->len;
    }
}

static inline void sctp_clear_in_flight(peer_sctp_t *sctp,
                                        peer_sctp_out_chunk_t *c)
{
    if (c->in_flight) {
        c->in_flight = 0u;
        if (sctp->flight_bytes >= c->len) {
            sctp->flight_bytes -= c->len;
        } else {
            sctp->flight_bytes = 0u;
        }
    }
}

static uint32_t crc32c_update(uint32_t crc, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; ++b) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0x82F63B78u & mask);
        }
    }
    return crc;
}

uint32_t peer_sctp_crc32c(const uint8_t *data, size_t len)
{
    return ~crc32c_update(0xFFFFFFFFu, data, len);
}

static void sctp_write_header_and_crc(uint8_t *pkt, size_t len,
                                      uint16_t src_port, uint16_t dst_port,
                                      uint32_t vtag)
{
    peer_put16_be(pkt, src_port);
    peer_put16_be(pkt + 2u, dst_port);
    peer_put32_be(pkt + 4u, vtag);
    memset(pkt + 8u, 0, 4u);
    uint32_t crc = peer_sctp_crc32c(pkt, len);
    /* RFC 4960 §6.8 / Appendix B: CRC-32c checksum bytes in little-endian order. */
    pkt[8] = (uint8_t)(crc & 0xFFu);
    pkt[9] = (uint8_t)((crc >> 8) & 0xFFu);
    pkt[10] = (uint8_t)((crc >> 16) & 0xFFu);
    pkt[11] = (uint8_t)((crc >> 24) & 0xFFu);
}

static bool sctp_verify_crc(const uint8_t *pkt, size_t len)
{
    if (pkt == NULL || len < 16u || len > PEER_MAX_MTU) {
        return false;
    }
    uint32_t expected = (uint32_t)pkt[8] |
                        ((uint32_t)pkt[9] << 8) |
                        ((uint32_t)pkt[10] << 16) |
                        ((uint32_t)pkt[11] << 24);
    static const uint8_t kZeros[4] = {0u, 0u, 0u, 0u};
    uint32_t crc = 0xFFFFFFFFu;
    crc = crc32c_update(crc, pkt, 8u);
    crc = crc32c_update(crc, kZeros, sizeof(kZeros));
    crc = crc32c_update(crc, pkt + 12u, len - 12u);
    return (~crc) == expected;
}

static int hmac_sha256(const uint8_t key[32], const uint8_t *data, size_t len,
                       uint8_t out[32])
{
#if MBEDTLS_VERSION_MAJOR >= 4
    if (psa_crypto_init() != PSA_SUCCESS) {
        return -1;
    }
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_HMAC);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_set_key_algorithm(&attr, PSA_ALG_HMAC(PSA_ALG_SHA_256));
    mbedtls_svc_key_id_t key_id = MBEDTLS_SVC_KEY_ID_INIT;
    if (psa_import_key(&attr, key, 32u, &key_id) != PSA_SUCCESS) {
        return -1;
    }
    size_t mac_len = 0;
    psa_status_t st = psa_mac_compute(key_id, PSA_ALG_HMAC(PSA_ALG_SHA_256),
                                      data, len, out, 32u, &mac_len);
    psa_destroy_key(key_id);
    return (st == PSA_SUCCESS && mac_len == 32u) ? 0 : -1;
#else
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (md == NULL) {
        return -1;
    }
    return mbedtls_md_hmac(md, key, 32u, data, len, out) == 0 ? 0 : -1;
#endif
}

/* Returns >0 bytes sent, 0 on WANT_WRITE/backpressure, <0 on fatal error. */
static int sctp_send_packet(peer_sctp_t *sctp, uint32_t vtag,
                            uint8_t *pkt, size_t len)
{
    if (sctp == NULL || sctp->state == PEER_SCTP_STATE_FAILED) {
        return -1;
    }
    if (sctp->cbs.tx_pkt == NULL || len < 16u || len > sctp->max_packet_bytes) {
        sctp->state = PEER_SCTP_STATE_FAILED;
        return -1;
    }
    sctp_write_header_and_crc(pkt, len, sctp->local_port, sctp->remote_port, vtag);
    int rc = sctp->cbs.tx_pkt(sctp->cbs.cb_ctx, pkt, len);
    /* Zero is transient DTLS backpressure. A hard failure must stop retries. */
    if (rc < 0) {
        sctp->state = PEER_SCTP_STATE_FAILED;
    }
    return rc;
}

static void clear_channel_reasm(peer_sctp_channel_t *ch)
{
    if (ch->reasm_buf != NULL) {
        peer_pal_free(ch->reasm_buf);
        ch->reasm_buf = NULL;
    }
    ch->reasm_cap = 0;
    ch->reasm_len = 0;
    ch->reasm_active = 0;
    ch->reasm_dropping = 0;
}

static void free_ring_and_slots(peer_sctp_t *sctp)
{
    if (sctp->out_ring != NULL) {
        for (size_t i = 0; i < PEER_SCTP_OUT_RING_CAP; ++i) {
            if (sctp->out_ring[i].data != NULL) {
                peer_pal_free(sctp->out_ring[i].data);
                sctp->out_ring[i].data = NULL;
            }
            sctp->out_ring[i].in_use = 0;
        }
    }
    sctp->out_head = 0;
    sctp->out_count = 0;
    sctp->queued_bytes = 0;
    sctp->flight_bytes = 0;

    if (sctp->in_slots != NULL) {
        for (size_t i = 0; i < PEER_SCTP_REORDER_SLOTS; ++i) {
            if (sctp->in_slots[i].data != NULL) {
                peer_pal_free(sctp->in_slots[i].data);
                sctp->in_slots[i].data = NULL;
            }
            sctp->in_slots[i].in_use = 0;
        }
    }

    if (sctp->saved_cookie != NULL) {
        peer_pal_free(sctp->saved_cookie);
        sctp->saved_cookie = NULL;
    }
    sctp->saved_cookie_len = 0;

    for (size_t i = 0; i < PEER_SCTP_MAX_CHANNELS; ++i) {
        clear_channel_reasm(&sctp->channels[i]);
        memset(&sctp->channels[i], 0, sizeof(sctp->channels[i]));
    }
}

int peer_sctp_init(peer_sctp_t *sctp, uint32_t send_cache_size,
                   uint32_t recv_cache_size,
                   const peer_sctp_callbacks_t *cbs)
{
    if (sctp == NULL || cbs == NULL) {
        return -1;
    }
    memset(sctp, 0, sizeof(*sctp));
    sctp->cbs = *cbs;
    sctp->send_cache_cap = (send_cache_size == 0) ? (160u * 1024u) : send_cache_size;
    sctp->recv_cache_cap = (recv_cache_size == 0) ? PEER_DCEP_MAX_MESSAGE_BYTES
                                                  : recv_cache_size;
    if (sctp->recv_cache_cap > PEER_DCEP_MAX_MESSAGE_BYTES) {
        sctp->recv_cache_cap = PEER_DCEP_MAX_MESSAGE_BYTES;
    }
    sctp->max_message_bytes = sctp->recv_cache_cap;

    sctp->out_ring = (peer_sctp_out_chunk_t *)peer_pal_calloc(
        PEER_SCTP_OUT_RING_CAP, sizeof(peer_sctp_out_chunk_t));
    sctp->in_slots = (peer_sctp_in_slot_t *)peer_pal_calloc(
        PEER_SCTP_REORDER_SLOTS, sizeof(peer_sctp_in_slot_t));
    if (sctp->out_ring == NULL || sctp->in_slots == NULL) {
        peer_sctp_deinit(sctp);
        return -1;
    }
    peer_sctp_reset(sctp);
    return 0;
}

void peer_sctp_reset(peer_sctp_t *sctp)
{
    if (sctp == NULL) {
        return;
    }
    free_ring_and_slots(sctp);
    sctp->state = PEER_SCTP_STATE_CLOSED;
    sctp->max_packet_bytes = sizeof(sctp->tx_scratch);
    sctp->local_port = PEER_SCTP_DEFAULT_PORT;
    sctp->remote_port = PEER_SCTP_DEFAULT_PORT;
    sctp->remote_vtag = 0;
    sctp->has_peer_cum_ack = 0;
    sctp->has_adv_peer_ack_point = 0;
    sctp->fwd_tsn_stream_count = 0;
    sctp->fwd_tsn_last_tx_ms = 0;
    sctp->has_remote_tsn = 0;
    sctp->sack_needed = 0;
    sctp->burst_packets = 0;
    sctp->rx_packets_since_sack = 0;
    sctp->sack_deadline_ms = 0;
    sctp->peer_rwnd = 65536u;
    sctp->cwnd = 8u * PEER_SCTP_MAX_DATA_PAYLOAD;
    sctp->ssthresh = 65536u;
    sctp->rto_ms = 200u;
    sctp->t1_deadline_ms = 0;
    sctp->t3_deadline_ms = 0;
    sctp->server_init_fallback_ms = 0;
    sctp->next_heartbeat_ms = 0;
    sctp->t1_retries = 0;
    sctp->t3_retries = 0;
    sctp->next_msg_id = 1u;

    uint8_t rnd[8] = {0};
    (void)peer_pal_random_bytes(rnd, sizeof(rnd));
    (void)peer_pal_random_bytes(sctp->cookie_secret, sizeof(sctp->cookie_secret));
    sctp->local_vtag = peer_u32_be(rnd);
    if (sctp->local_vtag == 0) {
        sctp->local_vtag = 0x524F444B;
    }
    sctp->local_init_tsn = peer_u32_be(rnd + 4u);
    sctp->next_tsn = sctp->local_init_tsn;
    sctp->adv_peer_ack_point = sctp->local_init_tsn - 1u;
    /* RFC 6525 §4.1: initial Re-configuration Request SN MUST equal initial TSN. */
    sctp->reconfig_req_sn = sctp->local_init_tsn;
}

void peer_sctp_deinit(peer_sctp_t *sctp)
{
    if (sctp == NULL) {
        return;
    }
    free_ring_and_slots(sctp);
    if (sctp->out_ring != NULL) {
        peer_pal_free(sctp->out_ring);
        sctp->out_ring = NULL;
    }
    if (sctp->in_slots != NULL) {
        peer_pal_free(sctp->in_slots);
        sctp->in_slots = NULL;
    }
    peer_pal_zeroize(sctp, sizeof(*sctp));
}

static peer_sctp_channel_t *find_channel_by_stream(peer_sctp_t *sctp,
                                                   uint16_t stream_id)
{
    for (size_t i = 0; i < PEER_SCTP_MAX_CHANNELS; ++i) {
        if (sctp->channels[i].in_use &&
            sctp->channels[i].stream_id == stream_id) {
            return &sctp->channels[i];
        }
    }
    return NULL;
}

static peer_sctp_channel_t *find_channel_by_label(peer_sctp_t *sctp,
                                                  const char *label)
{
    if (label == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < PEER_SCTP_MAX_CHANNELS; ++i) {
        if (sctp->channels[i].in_use &&
            strcmp(sctp->channels[i].label, label) == 0) {
            return &sctp->channels[i];
        }
    }
    return NULL;
}

static peer_sctp_channel_t *alloc_channel_slot(peer_sctp_t *sctp,
                                               uint16_t stream_id)
{
    peer_sctp_channel_t *existing = find_channel_by_stream(sctp, stream_id);
    if (existing != NULL) {
        return existing;
    }
    for (size_t i = 0; i < PEER_SCTP_MAX_CHANNELS; ++i) {
        if (!sctp->channels[i].in_use) {
            memset(&sctp->channels[i], 0, sizeof(sctp->channels[i]));
            sctp->channels[i].in_use = 1u;
            sctp->channels[i].stream_id = stream_id;
            sctp->channels[i].ordered = true;
            return &sctp->channels[i];
        }
    }
    return NULL;
}

static int send_init_chunk(peer_sctp_t *sctp, uint64_t now_ms)
{
    uint8_t pkt[64];
    memset(pkt, 0, sizeof(pkt));
    size_t pos = 12u;
    /*
     * RFC 4960 §3.2.1: Chunk Length excludes the 2-byte trailing zero padding of
     * the final Supported-Extensions TLV (20 + 4 + 6 = 30), while the packet on
     * the wire is padded to a 4-byte boundary (12 + 32 = 44 bytes).
     */
    pkt[pos + 0u] = SCTP_CHUNK_INIT;
    pkt[pos + 1u] = 0u;
    peer_put16_be(pkt + pos + 2u, 30u);
    peer_put32_be(pkt + pos + 4u, sctp->local_vtag);
    peer_put32_be(pkt + pos + 8u, sctp->recv_cache_cap);
    peer_put16_be(pkt + pos + 12u, 64u);
    peer_put16_be(pkt + pos + 14u, 64u);
    peer_put32_be(pkt + pos + 16u, sctp->local_init_tsn);
    /* Forward-TSN-Supported TLV (0xC000, len 4) */
    peer_put16_be(pkt + pos + 20u, SCTP_PARAM_FWD_TSN_SUPPORTED);
    peer_put16_be(pkt + pos + 22u, 4u);
    /* Supported-Extensions TLV (0x8008, len 6, padded to 8 on wire) */
    peer_put16_be(pkt + pos + 24u, SCTP_PARAM_SUPPORTED_EXT);
    peer_put16_be(pkt + pos + 26u, 6u);
    pkt[pos + 28u] = SCTP_CHUNK_FORWARD_TSN;
    pkt[pos + 29u] = SCTP_CHUNK_RECONFIG;
    pos += 32u;

    sctp->state = PEER_SCTP_STATE_COOKIE_WAIT;
    sctp->t1_deadline_ms = now_ms + sctp->rto_ms;
    return sctp_send_packet(sctp, 0u, pkt, pos) < 0 ? -1 : 0;
}

static int send_cookie_echo_chunk(peer_sctp_t *sctp, uint64_t now_ms)
{
    if (sctp->saved_cookie == NULL || sctp->saved_cookie_len == 0 ||
        sctp->saved_cookie_len > 1024u) {
        return -1;
    }
    size_t chunk_len = 4u + sctp->saved_cookie_len;
    size_t padded = (chunk_len + 3u) & ~(size_t)3u;
    if (12u + padded > sizeof(sctp->tx_scratch)) {
        return -1;
    }
    uint8_t *pkt = sctp->tx_scratch;
    memset(pkt, 0, 12u + padded);
    pkt[12] = SCTP_CHUNK_COOKIE_ECHO;
    pkt[13] = 0u;
    peer_put16_be(pkt + 14u, (uint16_t)chunk_len);
    memcpy(pkt + 16u, sctp->saved_cookie, sctp->saved_cookie_len);

    sctp->state = PEER_SCTP_STATE_COOKIE_ECHOED;
    sctp->t1_deadline_ms = now_ms + sctp->rto_ms;
    return sctp_send_packet(sctp, sctp->remote_vtag, pkt, 12u + padded) < 0 ? -1 : 0;
}

static int enqueue_raw_chunks(peer_sctp_t *sctp, uint16_t stream_id,
                              uint32_t ppid, bool ordered,
                              esp_peer_data_channel_reliable_type_t rtype,
                              uint16_t rparam, uint16_t *io_ssn,
                              const uint8_t *data, size_t len,
                              bool count_towards_user_cache)
{
    if (data == NULL || len == 0) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    size_t payload = sctp->max_packet_bytes - SCTP_HEADER_BYTES - SCTP_DATA_HEADER_BYTES;
    if (payload > PEER_SCTP_MAX_DATA_PAYLOAD) {
        payload = PEER_SCTP_MAX_DATA_PAYLOAD;
    }
    size_t needed = (len + payload - 1u) / payload;
    if (sctp->out_count + needed > PEER_SCTP_OUT_RING_CAP) {
        return ESP_PEER_ERR_WOULD_BLOCK;
    }
    if (count_towards_user_cache &&
        sctp->queued_bytes + len > sctp->send_cache_cap) {
        return ESP_PEER_ERR_WOULD_BLOCK;
    }

    /* Small DTLS records can require more than 64 fragments. Keep them
     * outside out_count until all allocations succeed. */
    size_t tail = sctp->out_head + sctp->out_count;
    uint16_t ssn = (ordered && io_ssn != NULL) ? *io_ssn : 0u;
    uint64_t now_ms = peer_pal_time_ms();
    size_t offset = 0;
    for (size_t i = 0; i < needed; ++i) {
        size_t clen = len - offset;
        if (clen > payload) {
            clen = payload;
        }
        size_t idx = (tail + i) % PEER_SCTP_OUT_RING_CAP;
        peer_sctp_out_chunk_t *slot = &sctp->out_ring[idx];
        memset(slot, 0, sizeof(*slot));
        slot->data = (uint8_t *)peer_pal_malloc(clen);
        if (slot->data == NULL) {
            for (size_t k = 0; k < i; ++k) {
                size_t prev_idx = (tail + k) % PEER_SCTP_OUT_RING_CAP;
                peer_sctp_out_chunk_t *prev = &sctp->out_ring[prev_idx];
                peer_pal_free(prev->data);
                memset(prev, 0, sizeof(*prev));
            }
            return ESP_PEER_ERR_NO_MEM;
        }
        memcpy(slot->data, data + offset, clen);
        slot->in_use = 1u;
        slot->flags = (uint8_t)((i == 0 ? SCTP_DATA_FLAG_B : 0u) |
                                (i + 1u == needed ? SCTP_DATA_FLAG_E : 0u) |
                                (!ordered ? SCTP_DATA_FLAG_U : 0u));
        slot->stream_id = stream_id;
        slot->ssn = ssn;
        slot->tsn = sctp->next_tsn + (uint32_t)i;
        slot->ppid = ppid;
        slot->msg_id = sctp->next_msg_id;
        slot->enqueue_ms = now_ms;
        slot->reliable_type = rtype;
        slot->reliability_param = rparam;
        slot->len = (uint16_t)clen;
        offset += clen;
    }
    if (ordered && io_ssn != NULL) {
        (*io_ssn)++;
    }
    sctp->next_msg_id++;
    sctp->next_tsn += (uint32_t)needed;
    sctp->out_count += needed;
    sctp->queued_bytes += (uint32_t)len;
    return ESP_PEER_ERR_NONE;
}

static int send_dcep_open_for_channel(peer_sctp_t *sctp,
                                      peer_sctp_channel_t *ch)
{
    if (ch == NULL || ch->open_sent) {
        return 0;
    }
    uint8_t ch_type = 0x00u;
    uint32_t rel_param = 0u;
    if (ch->reliable_type == ESP_PEER_DATA_CHANNEL_PARTIAL_RELIABLE_RETX) {
        ch_type = 0x01u;
        rel_param = ch->reliability_param;
    } else if (ch->reliable_type == ESP_PEER_DATA_CHANNEL_PARTIAL_RELIABLE_TIMEOUT) {
        ch_type = 0x02u;
        rel_param = ch->reliability_param;
    }
    if (!ch->ordered) {
        ch_type |= 0x80u;
    }

    size_t label_len = strlen(ch->label);
    uint8_t open_msg[12u + sizeof(ch->label)];
    open_msg[0] = DCEP_MSG_OPEN;
    open_msg[1] = ch_type;
    peer_put16_be(open_msg + 2u, 256u); /* normal priority */
    peer_put32_be(open_msg + 4u, rel_param);
    peer_put16_be(open_msg + 8u, (uint16_t)label_len);
    peer_put16_be(open_msg + 10u, 0u);
    if (label_len > 0) {
        memcpy(open_msg + 12u, ch->label, label_len);
    }

    int rc = enqueue_raw_chunks(sctp, ch->stream_id, PEER_SCTP_PPID_DCEP,
                                true, ESP_PEER_DATA_CHANNEL_RELIABLE, 0,
                                &ch->next_ssn, open_msg, 12u + label_len, false);
    if (rc == ESP_PEER_ERR_NONE) {
        ch->open_sent = 1u;
    }
    return rc;
}

static int send_dcep_ack(peer_sctp_t *sctp, peer_sctp_channel_t *ch)
{
    uint8_t ack = DCEP_MSG_ACK;
    return enqueue_raw_chunks(sctp, ch->stream_id, PEER_SCTP_PPID_DCEP,
                              true, ESP_PEER_DATA_CHANNEL_RELIABLE, 0,
                              &ch->next_ssn, &ack, 1u, false);
}

static void commit_flushed_chunks(peer_sctp_t *sctp, const size_t *packed_idx,
                                  size_t npacked, uint64_t now_ms)
{
    for (size_t k = 0; k < npacked; ++k) {
        peer_sctp_out_chunk_t *pc = &sctp->out_ring[packed_idx[k]];
        pc->sent_once = 1u;
        sctp_mark_in_flight(sctp, pc);
        pc->retransmit_due = 0u;
        pc->missing_reports = 0u;
        if (pc->tx_count < 255u) {
            pc->tx_count++;
        }
        pc->last_tx_ms = now_ms;
    }
    if (sctp->t3_deadline_ms == 0) {
        sctp->t3_deadline_ms = now_ms + sctp->rto_ms;
    }
    sctp->burst_packets++;
}

static void flush_outbound_data(peer_sctp_t *sctp, uint64_t now_ms)
{
    if (sctp->state != PEER_SCTP_STATE_ESTABLISHED || sctp->out_count == 0 ||
        sctp->burst_packets >= SCTP_MAX_BURST) {
        return;
    }

    uint32_t eff_wnd = (sctp->cwnd < sctp->peer_rwnd) ? sctp->cwnd : sctp->peer_rwnd;
    if (eff_wnd < PEER_SCTP_MAX_DATA_PAYLOAD) {
        eff_wnd = PEER_SCTP_MAX_DATA_PAYLOAD;
    }

    uint8_t *pkt = sctp->tx_scratch;
    const size_t max_pkt = sctp->max_packet_bytes;
    size_t pos = SCTP_HEADER_BYTES;
    size_t packed_idx[16];
    size_t npacked = 0;
    uint32_t pending_flight = sctp->flight_bytes;

    for (size_t i = 0; i < sctp->out_count; ++i) {
        size_t idx = (sctp->out_head + i) % PEER_SCTP_OUT_RING_CAP;
        peer_sctp_out_chunk_t *c = &sctp->out_ring[idx];
        if (!c->in_use || c->acked || c->abandoned) {
            continue;
        }
        bool needs_tx = (!c->sent_once) || (c->retransmit_due != 0);
        if (!needs_tx) {
            continue;
        }
        if (pending_flight >= eff_wnd && pending_flight > 0) {
            if (!c->retransmit_due || sctp->burst_packets > 0 || npacked > 0) {
                break;
            }
        }

        size_t chunk_len = SCTP_DATA_HEADER_BYTES + (size_t)c->len;
        size_t padded = (chunk_len + 3u) & ~(size_t)3u;
        if (npacked > 0 && (pos + padded > max_pkt || npacked >= 16u)) {
            if (sctp_send_packet(sctp, sctp->remote_vtag, pkt, pos) <= 0) {
                return;
            }
            commit_flushed_chunks(sctp, packed_idx, npacked, now_ms);
            pos = SCTP_HEADER_BYTES;
            npacked = 0;
            if (sctp->burst_packets >= SCTP_MAX_BURST) {
                return;
            }
            if (pending_flight >= eff_wnd && pending_flight > 0) {
                return;
            }
        }
        if (pos + padded > max_pkt) {
            sctp->state = PEER_SCTP_STATE_FAILED;
            return;
        }

        memset(pkt + pos, 0, padded);
        pkt[pos + 0u] = SCTP_CHUNK_DATA;
        pkt[pos + 1u] = c->flags;
        peer_put16_be(pkt + pos + 2u, (uint16_t)chunk_len);
        peer_put32_be(pkt + pos + 4u, c->tsn);
        peer_put16_be(pkt + pos + 8u, c->stream_id);
        peer_put16_be(pkt + pos + 10u, c->ssn);
        peer_put32_be(pkt + pos + 12u, c->ppid);
        memcpy(pkt + pos + SCTP_DATA_HEADER_BYTES, c->data, c->len);
        pos += padded;
        packed_idx[npacked++] = idx;
        if (!c->in_flight) {
            pending_flight += c->len;
        }
    }

    if (npacked > 0) {
        if (sctp_send_packet(sctp, sctp->remote_vtag, pkt, pos) > 0) {
            commit_flushed_chunks(sctp, packed_idx, npacked, now_ms);
        }
    }
}

static void send_sack_now(peer_sctp_t *sctp)
{
    if (sctp->state != PEER_SCTP_STATE_ESTABLISHED || !sctp->has_remote_tsn) {
        return;
    }
    /* Collect up to 8 Gap Ack Blocks from reorder slots. */
    uint16_t gaps[8][2];
    size_t ngaps = 0;
    uint16_t off = 2u;
    while (off <= PEER_SCTP_REORDER_SLOTS && ngaps < 8u) {
        bool present = false;
        uint32_t target = sctp->cum_tsn_ack + off;
        for (size_t i = 0; i < PEER_SCTP_REORDER_SLOTS; ++i) {
            if (sctp->in_slots[i].in_use && sctp->in_slots[i].tsn == target) {
                present = true;
                break;
            }
        }
        if (!present) {
            ++off;
            continue;
        }
        uint16_t start_off = off;
        uint16_t end_off = off;
        ++off;
        while (off <= PEER_SCTP_REORDER_SLOTS) {
            bool next_present = false;
            uint32_t next_t = sctp->cum_tsn_ack + off;
            for (size_t i = 0; i < PEER_SCTP_REORDER_SLOTS; ++i) {
                if (sctp->in_slots[i].in_use && sctp->in_slots[i].tsn == next_t) {
                    next_present = true;
                    break;
                }
            }
            if (!next_present) {
                break;
            }
            end_off = off;
            ++off;
        }
        gaps[ngaps][0] = start_off;
        gaps[ngaps][1] = end_off;
        ++ngaps;
    }

    uint8_t pkt[12u + 16u + 32u];
    memset(pkt, 0, sizeof(pkt));
    uint16_t chunk_len = (uint16_t)(16u + ngaps * 4u);
    pkt[12] = SCTP_CHUNK_SACK;
    pkt[13] = 0u;
    peer_put16_be(pkt + 14u, chunk_len);
    peer_put32_be(pkt + 16u, sctp->cum_tsn_ack);
    peer_put32_be(pkt + 20u, sctp->recv_cache_cap);
    peer_put16_be(pkt + 24u, (uint16_t)ngaps);
    peer_put16_be(pkt + 26u, 0u);
    for (size_t i = 0; i < ngaps; ++i) {
        peer_put16_be(pkt + 28u + i * 4u, gaps[i][0]);
        peer_put16_be(pkt + 30u + i * 4u, gaps[i][1]);
    }
    sctp->sack_needed = 0;
    sctp->rx_packets_since_sack = 0;
    sctp->sack_deadline_ms = 0;
    (void)sctp_send_packet(sctp, sctp->remote_vtag, pkt, 12u + chunk_len);
}

int peer_sctp_start(peer_sctp_t *sctp, bool is_dtls_client,
                    uint16_t local_port, uint16_t remote_port,
                    uint32_t remote_max_message_size, size_t max_packet_bytes)
{
    /* DTLS can back off to a 508-byte MTU during handshake retransmits.
     * Even then a maximum-size message must fit in the outbound ring. */
    const size_t min_payload = (PEER_DCEP_MAX_MESSAGE_BYTES + PEER_SCTP_OUT_RING_CAP - 1u) /
                               PEER_SCTP_OUT_RING_CAP;
    max_packet_bytes &= ~(size_t)3u;
    if (sctp == NULL ||
        max_packet_bytes < SCTP_HEADER_BYTES + SCTP_DATA_HEADER_BYTES + min_payload) {
        return -1;
    }
    if (max_packet_bytes > sizeof(sctp->tx_scratch)) {
        max_packet_bytes = sizeof(sctp->tx_scratch);
    }
    sctp->max_packet_bytes = max_packet_bytes;
    sctp->is_dtls_client = is_dtls_client;
    sctp->local_port = (local_port != 0) ? local_port : PEER_SCTP_DEFAULT_PORT;
    sctp->remote_port = (remote_port != 0) ? remote_port : PEER_SCTP_DEFAULT_PORT;
    sctp->next_local_stream_id = is_dtls_client ? 0u : 1u;
    if (remote_max_message_size > 0 &&
        remote_max_message_size < PEER_DCEP_MAX_MESSAGE_BYTES) {
        sctp->max_message_bytes = remote_max_message_size;
    } else {
        sctp->max_message_bytes = PEER_DCEP_MAX_MESSAGE_BYTES;
    }

    /* Re-assign stream IDs to any channels created prior to DTLS role negotiation. */
    for (size_t i = 0; i < PEER_SCTP_MAX_CHANNELS; ++i) {
        if (sctp->channels[i].in_use && sctp->channels[i].local_initiated &&
            !sctp->channels[i].open_sent) {
            sctp->channels[i].stream_id = sctp->next_local_stream_id;
            sctp->next_local_stream_id = (uint16_t)(sctp->next_local_stream_id + 2u);
        }
    }

    uint64_t now = peer_pal_time_ms();
    if (is_dtls_client) {
        return send_init_chunk(sctp, now);
    }
    /* DTLS server waits briefly for client INIT, then falls back to initiating INIT. */
    sctp->server_init_fallback_ms = now + 120u;
    return 0;
}

int peer_sctp_create_channel(peer_sctp_t *sctp,
                             const esp_peer_data_channel_cfg_t *cfg,
                             uint16_t *out_stream_id)
{
    if (sctp == NULL || cfg == NULL || cfg->label == NULL ||
        cfg->label[0] == '\0' || strlen(cfg->label) >= 64u ||
        !peer_utf8_valid((const uint8_t *)cfg->label, strlen(cfg->label))) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (find_channel_by_label(sctp, cfg->label) != NULL) {
        return ESP_PEER_ERR_OVER_LIMITED;
    }
    uint16_t sid = sctp->next_local_stream_id;
    peer_sctp_channel_t *ch = alloc_channel_slot(sctp, sid);
    if (ch == NULL) {
        return ESP_PEER_ERR_OVER_LIMITED;
    }
    sctp->next_local_stream_id = (uint16_t)(sctp->next_local_stream_id + 2u);

    ch->local_initiated = 1u;
    ch->ordered = cfg->ordered;
    ch->reliable_type = cfg->type;
    ch->reliability_param =
        (cfg->type == ESP_PEER_DATA_CHANNEL_PARTIAL_RELIABLE_TIMEOUT)
            ? cfg->max_packet_lifetime
        : (cfg->type == ESP_PEER_DATA_CHANNEL_PARTIAL_RELIABLE_RETX)
            ? cfg->max_retransmit_count
            : 0u;
    strcpy(ch->label, cfg->label);
    if (out_stream_id != NULL) {
        *out_stream_id = ch->stream_id;
    }

    if (sctp->state == PEER_SCTP_STATE_ESTABLISHED) {
        int rc = send_dcep_open_for_channel(sctp, ch);
        if (rc != ESP_PEER_ERR_NONE) {
            memset(ch, 0, sizeof(*ch));
            return rc;
        }
        flush_outbound_data(sctp, peer_pal_time_ms());
        if (sctp->state == PEER_SCTP_STATE_FAILED) {
            return ESP_PEER_ERR_FAIL;
        }
    }
    return ESP_PEER_ERR_NONE;
}

int peer_sctp_close_channel(peer_sctp_t *sctp, const char *label)
{
    if (sctp == NULL || label == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    peer_sctp_channel_t *ch = find_channel_by_label(sctp, label);
    if (ch == NULL) {
        return ESP_PEER_ERR_NOT_EXISTS;
    }
    uint16_t sid = ch->stream_id;
    char saved_label[64];
    strcpy(saved_label, ch->label);

    if (sctp->state == PEER_SCTP_STATE_ESTABLISHED) {
        /* RFC 6525 Outgoing SSN Reset Request parameter (0x000D) inside RE-CONFIG (130). */
        uint8_t pkt[12u + 24u];
        memset(pkt, 0, sizeof(pkt));
        pkt[12] = SCTP_CHUNK_RECONFIG;
        pkt[13] = 0u;
        peer_put16_be(pkt + 14u, 22u);
        peer_put16_be(pkt + 16u, SCTP_PARAM_OUT_SSN_RESET_REQ);
        peer_put16_be(pkt + 18u, 18u);
        peer_put32_be(pkt + 20u, sctp->reconfig_req_sn++);
        peer_put32_be(pkt + 24u, 0u);
        peer_put32_be(pkt + 28u, sctp->next_tsn - 1u);
        peer_put16_be(pkt + 32u, sid);
        (void)sctp_send_packet(sctp, sctp->remote_vtag, pkt, sizeof(pkt));
    }

    clear_channel_reasm(ch);
    memset(ch, 0, sizeof(*ch));
    if (sctp->cbs.on_channel_close != NULL) {
        sctp->cbs.on_channel_close(sctp->cbs.cb_ctx, saved_label, sid);
    }
    return ESP_PEER_ERR_NONE;
}

int peer_sctp_resolve_send_stream(const peer_sctp_t *sctp,
                                  uint16_t requested_stream_id,
                                  uint16_t *out_stream_id)
{
    if (sctp == NULL || out_stream_id == NULL) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < PEER_SCTP_MAX_CHANNELS; ++i) {
        if (sctp->channels[i].in_use && sctp->channels[i].is_open &&
            sctp->channels[i].stream_id == requested_stream_id) {
            *out_stream_id = requested_stream_id;
            return ESP_PEER_ERR_NONE;
        }
    }
    /*
     * Single-channel default routing (`WebRtcCameraService` compatibility):
     * When caller leaves `frame.stream_id == 0` and stream 0 is not open (for
     * example when Offerer acts as DTLS Server and RFC 8832 assigns odd stream 1),
     * route to the sole open DataChannel if and only if exactly one channel is open.
     */
    if (requested_stream_id == 0u) {
        size_t open_count = 0;
        uint16_t sole_sid = 0;
        for (size_t i = 0; i < PEER_SCTP_MAX_CHANNELS; ++i) {
            if (sctp->channels[i].in_use && sctp->channels[i].is_open) {
                sole_sid = sctp->channels[i].stream_id;
                open_count++;
            }
        }
        if (open_count == 1u) {
            *out_stream_id = sole_sid;
            return ESP_PEER_ERR_NONE;
        }
    }
    return ESP_PEER_ERR_NOT_EXISTS;
}

int peer_sctp_send_data(peer_sctp_t *sctp, uint16_t stream_id,
                        esp_peer_data_channel_type_t type,
                        const uint8_t *data, size_t len)
{
    if (sctp == NULL || (data == NULL && len > 0)) {
        return ESP_PEER_ERR_INVALID_ARG;
    }
    if (sctp->state != PEER_SCTP_STATE_ESTABLISHED) {
        return ESP_PEER_ERR_WRONG_STATE;
    }
    if (len > PEER_DCEP_MAX_MESSAGE_BYTES || len > sctp->max_message_bytes) {
        return ESP_PEER_ERR_OVER_LIMITED;
    }

    uint16_t actual_sid = 0;
    int rrc = peer_sctp_resolve_send_stream(sctp, stream_id, &actual_sid);
    if (rrc != ESP_PEER_ERR_NONE) {
        return rrc;
    }
    peer_sctp_channel_t *ch = find_channel_by_stream(sctp, actual_sid);
    if (ch == NULL || !ch->is_open) {
        return ESP_PEER_ERR_WRONG_STATE;
    }

    bool is_string = (type == ESP_PEER_DATA_CHANNEL_STRING);
    if (is_string && len > 0 && !peer_utf8_valid(data, len)) {
        return ESP_PEER_ERR_BAD_DATA;
    }

    uint8_t zero_byte = 0u;
    uint32_t ppid = (len == 0)
                        ? (is_string ? PEER_SCTP_PPID_STRING_EMPTY
                                     : PEER_SCTP_PPID_BINARY_EMPTY)
                        : (is_string ? PEER_SCTP_PPID_STRING
                                     : PEER_SCTP_PPID_BINARY);
    const uint8_t *payload = (len == 0) ? &zero_byte : data;
    size_t payload_len = (len == 0) ? 1u : len;

    int rc = enqueue_raw_chunks(sctp, ch->stream_id, ppid, ch->ordered,
                                ch->reliable_type, ch->reliability_param,
                                &ch->next_ssn, payload, payload_len, true);
    if (rc == ESP_PEER_ERR_NONE) {
        flush_outbound_data(sctp, peer_pal_time_ms());
        if (sctp->state == PEER_SCTP_STATE_FAILED) {
            return ESP_PEER_ERR_FAIL;
        }
    }
    return rc;
}

static void handle_dcep_control_message(peer_sctp_t *sctp, uint16_t stream_id,
                                        uint8_t flags, const uint8_t *data,
                                        size_t len)
{
    /* Reject fragmented or empty DCEP control messages (PPID=50 must be single B|E chunk). */
    if ((flags & (SCTP_DATA_FLAG_B | SCTP_DATA_FLAG_E)) !=
            (SCTP_DATA_FLAG_B | SCTP_DATA_FLAG_E) ||
        len == 0) {
        sctp->dcep_protocol_errors++;
        peer_sctp_channel_t *ch = find_channel_by_stream(sctp, stream_id);
        if (ch != NULL && (flags & SCTP_DATA_FLAG_E) == 0) {
            ch->reasm_active = 0;
            ch->reasm_len = 0;
            ch->reasm_dropping = 1u;
        }
        return;
    }

    uint8_t msg_type = data[0];
    if (msg_type == DCEP_MSG_ACK) {
        /* Accept RFC 8832 1-byte ACK and 4-byte padded ACK. */
        if (len > 4u) {
            sctp->dcep_protocol_errors++;
            return;
        }
        peer_sctp_channel_t *ch = find_channel_by_stream(sctp, stream_id);
        if (ch != NULL && ch->local_initiated && !ch->is_open) {
            ch->is_open = 1u;
            if (sctp->cbs.on_channel_open != NULL) {
                sctp->cbs.on_channel_open(sctp->cbs.cb_ctx, ch->label,
                                          ch->stream_id);
            }
        }
        return;
    }

    if (msg_type == DCEP_MSG_OPEN) {
        if (len < 12u) {
            sctp->dcep_protocol_errors++;
            return;
        }
        uint8_t ch_type = data[1];
        uint32_t rel_param = peer_u32_be(data + 4u);
        uint16_t label_len = peer_u16_be(data + 8u);
        uint16_t proto_len = peer_u16_be(data + 10u);
        if (12u + (size_t)label_len + (size_t)proto_len > len ||
            label_len >= 64u) {
            sctp->dcep_protocol_errors++;
            return;
        }
        const uint8_t *label_ptr = data + 12u;
        const uint8_t *proto_ptr = label_ptr + label_len;
        if (!peer_utf8_valid(label_ptr, label_len) ||
            !peer_utf8_valid(proto_ptr, proto_len)) {
            sctp->dcep_protocol_errors++;
            return;
        }

        peer_sctp_channel_t *ch = alloc_channel_slot(sctp, stream_id);
        if (ch == NULL) {
            sctp->dcep_protocol_errors++;
            return;
        }
        bool was_open = (ch->is_open != 0);
        ch->local_initiated = 0u;
        ch->ordered = ((ch_type & 0x80u) == 0u);
        uint8_t base_type = (uint8_t)(ch_type & 0x7Fu);
        ch->reliable_type =
            (base_type == 0x01u) ? ESP_PEER_DATA_CHANNEL_PARTIAL_RELIABLE_RETX
          : (base_type == 0x02u) ? ESP_PEER_DATA_CHANNEL_PARTIAL_RELIABLE_TIMEOUT
                                 : ESP_PEER_DATA_CHANNEL_RELIABLE;
        ch->reliability_param = (rel_param > 65535u) ? 65535u : (uint16_t)rel_param;
        memcpy(ch->label, label_ptr, label_len);
        ch->label[label_len] = '\0';
        ch->is_open = 1u;

        (void)send_dcep_ack(sctp, ch);
        flush_outbound_data(sctp, peer_pal_time_ms());

        if (!was_open && sctp->cbs.on_channel_open != NULL) {
            sctp->cbs.on_channel_open(sctp->cbs.cb_ctx, ch->label,
                                      ch->stream_id);
        }
        return;
    }

    sctp->dcep_protocol_errors++;
}

static void deliver_dcep_user_message(peer_sctp_t *sctp, uint16_t stream_id,
                                      uint32_t ppid, const uint8_t *data,
                                      size_t len)
{
    esp_peer_data_channel_type_t dtype = ESP_PEER_DATA_CHANNEL_DATA;
    if (ppid == PEER_SCTP_PPID_STRING || ppid == PEER_SCTP_PPID_STRING_EMPTY) {
        dtype = ESP_PEER_DATA_CHANNEL_STRING;
        if (ppid == PEER_SCTP_PPID_STRING && !peer_utf8_valid(data, len)) {
            sctp->dcep_protocol_errors++;
            return;
        }
    } else if (ppid != PEER_SCTP_PPID_BINARY &&
               ppid != PEER_SCTP_PPID_BINARY_EMPTY) {
        sctp->dcep_protocol_errors++;
        return;
    }

    if (ppid == PEER_SCTP_PPID_STRING_EMPTY ||
        ppid == PEER_SCTP_PPID_BINARY_EMPTY) {
        len = 0;
    }

    sctp->messages_delivered++;
    if (sctp->cbs.on_data != NULL) {
        sctp->cbs.on_data(sctp->cbs.cb_ctx, dtype, stream_id, data, len);
    }
}

static void process_ordered_in_data(peer_sctp_t *sctp, uint32_t tsn,
                                    uint16_t stream_id, uint32_t ppid,
                                    uint8_t flags, const uint8_t *payload,
                                    size_t len)
{
    if (ppid == PEER_SCTP_PPID_DCEP) {
        handle_dcep_control_message(sctp, stream_id, flags, payload, len);
        return;
    }

    peer_sctp_channel_t *ch = find_channel_by_stream(sctp, stream_id);
    if (ch == NULL) {
        /* Allocate passive stream tracking so drop-until-EOR still functions. */
        ch = alloc_channel_slot(sctp, stream_id);
        if (ch == NULL) {
            return;
        }
    }

    bool is_begin = ((flags & SCTP_DATA_FLAG_B) != 0);
    bool is_end = ((flags & SCTP_DATA_FLAG_E) != 0);

    if (is_begin && is_end) {
        /* Unfragmented message resets any stale partial drop state on this stream. */
        ch->reasm_active = 0;
        ch->reasm_dropping = 0;
        ch->reasm_len = 0;
        if (len > PEER_DCEP_MAX_MESSAGE_BYTES || len > sctp->recv_cache_cap) {
            sctp->oversized_drops++;
            return;
        }
        deliver_dcep_user_message(sctp, stream_id, ppid, payload, len);
        return;
    }

    if (is_begin) {
        ch->reasm_len = 0;
        ch->reasm_active = 0;
        ch->reasm_dropping = 0;
        if (len > PEER_DCEP_MAX_MESSAGE_BYTES || len > sctp->recv_cache_cap) {
            sctp->oversized_drops++;
            ch->reasm_dropping = 1u;
            return;
        }
        size_t want_cap = (len < 4096u) ? 4096u : len;
        if (want_cap > sctp->recv_cache_cap) {
            want_cap = sctp->recv_cache_cap;
        }
        if (ch->reasm_cap < want_cap) {
            uint8_t *nb = (uint8_t *)peer_pal_realloc(ch->reasm_buf, want_cap);
            if (nb == NULL) {
                ch->reasm_dropping = 1u;
                return;
            }
            ch->reasm_buf = nb;
            ch->reasm_cap = want_cap;
        }
        memcpy(ch->reasm_buf, payload, len);
        ch->reasm_len = len;
        ch->reasm_ppid = ppid;
        ch->reasm_expected_tsn = tsn + 1u;
        ch->reasm_active = 1u;
        return;
    }

    /* Middle (B=0,E=0) or End (B=0,E=1) fragment. */
    if (ch->reasm_dropping) {
        if (is_end) {
            /* Automatic recovery at EOR! */
            ch->reasm_dropping = 0u;
            ch->reasm_active = 0u;
            ch->reasm_len = 0u;
        }
        return;
    }

    if (!ch->reasm_active || tsn != ch->reasm_expected_tsn ||
        ppid != ch->reasm_ppid) {
        ch->reasm_active = 0u;
        ch->reasm_len = 0u;
        if (!is_end) {
            ch->reasm_dropping = 1u;
        }
        return;
    }

    if (len > PEER_DCEP_MAX_MESSAGE_BYTES - ch->reasm_len ||
        ch->reasm_len + len > sctp->recv_cache_cap) {
        /* > 64 KiB oversized message detected: discard buffer and drop until EOR. */
        sctp->oversized_drops++;
        ch->reasm_active = 0u;
        ch->reasm_len = 0u;
        ch->reasm_dropping = is_end ? 0u : 1u;
        return;
    }

    if (ch->reasm_len + len > ch->reasm_cap) {
        size_t new_cap = ch->reasm_cap * 2u;
        if (new_cap < ch->reasm_len + len) {
            new_cap = ch->reasm_len + len;
        }
        if (new_cap > sctp->recv_cache_cap) {
            new_cap = sctp->recv_cache_cap;
        }
        uint8_t *nb = (uint8_t *)peer_pal_realloc(ch->reasm_buf, new_cap);
        if (nb == NULL) {
            ch->reasm_active = 0u;
            ch->reasm_len = 0u;
            ch->reasm_dropping = is_end ? 0u : 1u;
            return;
        }
        ch->reasm_buf = nb;
        ch->reasm_cap = new_cap;
    }

    memcpy(ch->reasm_buf + ch->reasm_len, payload, len);
    ch->reasm_len += len;
    ch->reasm_expected_tsn = tsn + 1u;

    if (is_end) {
        size_t total_len = ch->reasm_len;
        uint32_t msg_ppid = ch->reasm_ppid;
        ch->reasm_active = 0u;
        ch->reasm_len = 0u;
        deliver_dcep_user_message(sctp, stream_id, msg_ppid,
                                  ch->reasm_buf, total_len);
    }
}

static void drain_contiguous_in_slots(peer_sctp_t *sctp)
{
    bool progressed = true;
    while (progressed) {
        progressed = false;
        uint32_t next_expected = sctp->cum_tsn_ack + 1u;
        for (size_t i = 0; i < PEER_SCTP_REORDER_SLOTS; ++i) {
            peer_sctp_in_slot_t *s = &sctp->in_slots[i];
            if (s->in_use && s->tsn == next_expected) {
                uint8_t *buf = s->data;
                uint16_t len = s->len;
                uint16_t sid = s->stream_id;
                uint32_t ppid = s->ppid;
                uint8_t flags = s->flags;
                s->data = NULL;
                s->in_use = 0;
                sctp->cum_tsn_ack = next_expected;
                process_ordered_in_data(sctp, next_expected, sid, ppid, flags,
                                        buf, len);
                peer_pal_free(buf);
                progressed = true;
                break;
            }
        }
    }
}

static void handle_inbound_data_chunk(peer_sctp_t *sctp, const uint8_t *chunk,
                                      size_t chunk_len, uint64_t now_ms)
{
    if (sctp->state != PEER_SCTP_STATE_ESTABLISHED || !sctp->has_remote_tsn ||
        chunk_len <= 16u) {
        /* RFC 4960 §6.3: DATA chunk with 0 bytes of user data is invalid. */
        sctp->dcep_protocol_errors++;
        return;
    }

    uint8_t flags = chunk[1];
    uint32_t tsn = peer_u32_be(chunk + 4u);
    uint16_t sid = peer_u16_be(chunk + 8u);
    uint16_t ssn = peer_u16_be(chunk + 10u);
    uint32_t ppid = peer_u32_be(chunk + 12u);
    const uint8_t *payload = chunk + 16u;
    size_t payload_len = chunk_len - 16u;

    sctp->sack_needed = 1u;
    sctp->rx_packets_since_sack++;
    if (sctp->sack_deadline_ms == 0) {
        sctp->sack_deadline_ms = now_ms + 20u;
    }

    if (tsn_le(tsn, sctp->cum_tsn_ack)) {
        /* Duplicate TSN: acknowledge immediately. */
        sctp->rx_packets_since_sack = 2u;
        return;
    }

    uint32_t dist = tsn - sctp->cum_tsn_ack;
    if (dist > PEER_SCTP_REORDER_SLOTS) {
        sctp->rx_packets_since_sack = 2u;
        return;
    }

    if (dist == 1u) {
        sctp->cum_tsn_ack = tsn;
        process_ordered_in_data(sctp, tsn, sid, ppid, flags,
                                payload, payload_len);
        drain_contiguous_in_slots(sctp);
        return;
    }

    /* Out-of-order TSN: store in reorder window and trigger immediate SACK. */
    sctp->rx_packets_since_sack = 2u;
    for (size_t i = 0; i < PEER_SCTP_REORDER_SLOTS; ++i) {
        if (sctp->in_slots[i].in_use && sctp->in_slots[i].tsn == tsn) {
            return;
        }
    }
    for (size_t i = 0; i < PEER_SCTP_REORDER_SLOTS; ++i) {
        if (!sctp->in_slots[i].in_use) {
            uint8_t *copy = (uint8_t *)peer_pal_malloc(payload_len);
            if (copy == NULL) {
                return;
            }
            memcpy(copy, payload, payload_len);
            sctp->in_slots[i].in_use = 1u;
            sctp->in_slots[i].flags = flags;
            sctp->in_slots[i].stream_id = sid;
            sctp->in_slots[i].ssn = ssn;
            sctp->in_slots[i].len = (uint16_t)payload_len;
            sctp->in_slots[i].tsn = tsn;
            sctp->in_slots[i].ppid = ppid;
            sctp->in_slots[i].data = copy;
            return;
        }
    }
}

static void record_fwd_tsn_stream(peer_sctp_t *sctp, uint16_t stream_id,
                                  uint16_t ssn)
{
    for (size_t k = 0; k < sctp->fwd_tsn_stream_count; ++k) {
        if (sctp->fwd_tsn_streams[k][0] == stream_id) {
            if (ssn_gt(ssn, sctp->fwd_tsn_streams[k][1])) {
                sctp->fwd_tsn_streams[k][1] = ssn;
            }
            return;
        }
    }
    if (sctp->fwd_tsn_stream_count < PEER_SCTP_MAX_CHANNELS) {
        sctp->fwd_tsn_streams[sctp->fwd_tsn_stream_count][0] = stream_id;
        sctp->fwd_tsn_streams[sctp->fwd_tsn_stream_count][1] = ssn;
        sctp->fwd_tsn_stream_count++;
    }
}

static void send_forward_tsn_now(peer_sctp_t *sctp, uint64_t now_ms)
{
    if (sctp->state != PEER_SCTP_STATE_ESTABLISHED ||
        !sctp->has_adv_peer_ack_point) {
        return;
    }
    size_t nstreams = sctp->fwd_tsn_stream_count;
    if (nstreams > PEER_SCTP_MAX_CHANNELS) {
        nstreams = PEER_SCTP_MAX_CHANNELS;
    }
    uint8_t pkt[12u + 8u + PEER_SCTP_MAX_CHANNELS * 4u];
    memset(pkt, 0, sizeof(pkt));
    uint16_t chunk_len = (uint16_t)(8u + nstreams * 4u);
    pkt[12] = SCTP_CHUNK_FORWARD_TSN;
    pkt[13] = 0u;
    peer_put16_be(pkt + 14u, chunk_len);
    peer_put32_be(pkt + 16u, sctp->adv_peer_ack_point);
    for (size_t i = 0; i < nstreams; ++i) {
        peer_put16_be(pkt + 20u + i * 4u, sctp->fwd_tsn_streams[i][0]);
        peer_put16_be(pkt + 22u + i * 4u, sctp->fwd_tsn_streams[i][1]);
    }
    if (sctp_send_packet(sctp, sctp->remote_vtag, pkt, 12u + chunk_len) > 0) {
        sctp->forward_tsn_sent++;
        sctp->fwd_tsn_last_tx_ms = now_ms;
    }
    if (sctp->t3_deadline_ms == 0) {
        sctp->t3_deadline_ms = now_ms + sctp->rto_ms;
    }
}

static void advance_peer_ack_point_and_pop(peer_sctp_t *sctp, uint64_t now_ms)
{
    bool newly_abandoned = false;

    while (sctp->out_count > 0) {
        peer_sctp_out_chunk_t *head = &sctp->out_ring[sctp->out_head];
        if (!head->in_use) {
            break;
        }
        bool cum_acked = (head->acked && sctp->has_peer_cum_ack &&
                          tsn_le(head->tsn, sctp->peer_cum_tsn_ack));
        if (!cum_acked && !head->abandoned) {
            break;
        }
        if (tsn_gt(head->tsn, sctp->adv_peer_ack_point)) {
            sctp->adv_peer_ack_point = head->tsn;
        }
        if (head->abandoned) {
            sctp->has_adv_peer_ack_point = 1u;
            newly_abandoned = true;
            if ((head->flags & SCTP_DATA_FLAG_U) == 0u) {
                record_fwd_tsn_stream(sctp, head->stream_id, head->ssn);
            }
        }
        sctp_clear_in_flight(sctp, head);
        if (sctp->queued_bytes >= head->len) {
            sctp->queued_bytes -= head->len;
        } else {
            sctp->queued_bytes = 0u;
        }
        if (head->data != NULL) {
            peer_pal_free(head->data);
            head->data = NULL;
        }
        head->in_use = 0u;
        sctp->out_head = (sctp->out_head + 1u) % PEER_SCTP_OUT_RING_CAP;
        sctp->out_count--;
    }

    if (sctp->has_adv_peer_ack_point && sctp->has_peer_cum_ack &&
        tsn_ge(sctp->peer_cum_tsn_ack, sctp->adv_peer_ack_point)) {
        sctp->has_adv_peer_ack_point = 0u;
        sctp->fwd_tsn_stream_count = 0u;
    } else if (newly_abandoned && sctp->state == PEER_SCTP_STATE_ESTABLISHED) {
        send_forward_tsn_now(sctp, now_ms);
    }
}

static void check_prsctp_expiry(peer_sctp_t *sctp, uint64_t now_ms)
{
    for (size_t i = 0; i < sctp->out_count; ++i) {
        size_t idx = (sctp->out_head + i) % PEER_SCTP_OUT_RING_CAP;
        peer_sctp_out_chunk_t *c = &sctp->out_ring[idx];
        if (!c->in_use || c->acked || c->abandoned) {
            continue;
        }
        bool expired = false;
        if (c->reliable_type == ESP_PEER_DATA_CHANNEL_PARTIAL_RELIABLE_TIMEOUT) {
            if (now_ms >= c->enqueue_ms &&
                now_ms - c->enqueue_ms >= (uint64_t)c->reliability_param) {
                expired = true;
            }
        } else if (c->reliable_type == ESP_PEER_DATA_CHANNEL_PARTIAL_RELIABLE_RETX) {
            if (c->retransmit_due && c->tx_count > c->reliability_param) {
                expired = true;
            }
        }
        if (expired) {
            uint32_t target_msg = c->msg_id;
            for (size_t j = 0; j < sctp->out_count; ++j) {
                size_t jdx = (sctp->out_head + j) % PEER_SCTP_OUT_RING_CAP;
                peer_sctp_out_chunk_t *mc = &sctp->out_ring[jdx];
                if (mc->in_use && mc->msg_id == target_msg && !mc->acked &&
                    !mc->abandoned) {
                    mc->abandoned = 1u;
                    mc->retransmit_due = 0u;
                    sctp_clear_in_flight(sctp, mc);
                }
            }
        }
    }
    advance_peer_ack_point_and_pop(sctp, now_ms);
}

static void handle_sack_chunk(peer_sctp_t *sctp, const uint8_t *chunk,
                              size_t chunk_len, uint64_t now_ms)
{
    if (sctp->state != PEER_SCTP_STATE_ESTABLISHED || chunk_len < 16u) {
        return;
    }
    uint32_t cum_ack = peer_u32_be(chunk + 4u);
    uint32_t arwnd = peer_u32_be(chunk + 8u);
    uint16_t ngaps = peer_u16_be(chunk + 12u);
    if (16u + (size_t)ngaps * 4u > chunk_len) {
        return;
    }

    /* Ignore out-of-range SACK acknowledging TSNs we have not even assigned yet. */
    if (tsn_gt(cum_ack, sctp->next_tsn - 1u)) {
        return;
    }
    if (sctp->has_peer_cum_ack && tsn_lt(cum_ack, sctp->peer_cum_tsn_ack)) {
        return;
    }

    sctp->peer_rwnd = arwnd;
    bool cum_advanced = (!sctp->has_peer_cum_ack ||
                         tsn_gt(cum_ack, sctp->peer_cum_tsn_ack));
    sctp->peer_cum_tsn_ack = cum_ack;
    sctp->has_peer_cum_ack = 1u;

    uint32_t acked_bytes = 0;
    uint32_t highest_acked = cum_ack;

    for (size_t i = 0; i < sctp->out_count; ++i) {
        size_t idx = (sctp->out_head + i) % PEER_SCTP_OUT_RING_CAP;
        peer_sctp_out_chunk_t *c = &sctp->out_ring[idx];
        if (!c->in_use) {
            continue;
        }
        bool now_acked = tsn_le(c->tsn, cum_ack);
        if (!now_acked && ngaps > 0) {
            for (uint16_t g = 0; g < ngaps; ++g) {
                uint16_t gs = peer_u16_be(chunk + 16u + (size_t)g * 4u);
                uint16_t ge = peer_u16_be(chunk + 18u + (size_t)g * 4u);
                if (gs == 0 || ge < gs) {
                    continue;
                }
                uint32_t s_tsn = cum_ack + gs;
                uint32_t e_tsn = cum_ack + ge;
                if (tsn_gt(e_tsn, highest_acked) &&
                    tsn_le(e_tsn, sctp->next_tsn - 1u)) {
                    highest_acked = e_tsn;
                }
                if (tsn_le(s_tsn, c->tsn) && tsn_le(c->tsn, e_tsn)) {
                    now_acked = true;
                    break;
                }
            }
        }
        if (now_acked && !c->acked && !c->abandoned) {
            c->acked = 1u;
            c->retransmit_due = 0u;
            if (c->in_flight) {
                acked_bytes += c->len;
                sctp_clear_in_flight(sctp, c);
            }
        }
    }

    if (acked_bytes > 0) {
        if (sctp->cwnd < sctp->ssthresh) {
            sctp->cwnd += acked_bytes;
        } else {
            sctp->cwnd += PEER_SCTP_MAX_DATA_PAYLOAD;
        }
        if (sctp->cwnd > 262144u) {
            sctp->cwnd = 262144u;
        }
    }
    if (acked_bytes > 0 || cum_advanced) {
        sctp->t3_retries = 0;
        sctp->rto_ms = 200u;
    }

    if (sctp->has_adv_peer_ack_point &&
        tsn_ge(cum_ack, sctp->adv_peer_ack_point)) {
        sctp->has_adv_peer_ack_point = 0u;
        sctp->fwd_tsn_stream_count = 0u;
        sctp->t3_retries = 0;
        sctp->rto_ms = 200u;
    }

    /* Gap-Ack fast retransmit after 3 missing reports. */
    if (ngaps > 0) {
        for (size_t i = 0; i < sctp->out_count; ++i) {
            size_t idx = (sctp->out_head + i) % PEER_SCTP_OUT_RING_CAP;
            peer_sctp_out_chunk_t *c = &sctp->out_ring[idx];
            if (c->in_use && c->in_flight && !c->acked && !c->abandoned &&
                tsn_lt(c->tsn, highest_acked)) {
                c->missing_reports++;
                if (c->missing_reports >= 3u) {
                    c->retransmit_due = 1u;
                    c->missing_reports = 0u;
                    sctp_clear_in_flight(sctp, c);
                }
            }
        }
    }

    uint32_t prev_fwd = sctp->forward_tsn_sent;
    check_prsctp_expiry(sctp, now_ms);

    /* RFC 3758 §3.5 C4: retransmit FORWARD-TSN while peer cumulative TSN still lags. */
    if (sctp->has_adv_peer_ack_point &&
        tsn_lt(cum_ack, sctp->adv_peer_ack_point) &&
        sctp->forward_tsn_sent == prev_fwd &&
        (ngaps > 0 || now_ms >= sctp->fwd_tsn_last_tx_ms + 20u)) {
        send_forward_tsn_now(sctp, now_ms);
    }

    bool any_in_flight = false;
    for (size_t i = 0; i < sctp->out_count; ++i) {
        size_t idx = (sctp->out_head + i) % PEER_SCTP_OUT_RING_CAP;
        if (sctp->out_ring[idx].in_use && sctp->out_ring[idx].in_flight &&
            !sctp->out_ring[idx].acked && !sctp->out_ring[idx].abandoned) {
            any_in_flight = true;
            break;
        }
    }
    if (!any_in_flight && !sctp->has_adv_peer_ack_point) {
        sctp->t3_deadline_ms = 0;
    } else if (cum_advanced || sctp->t3_deadline_ms == 0) {
        sctp->t3_deadline_ms = now_ms + sctp->rto_ms;
    }
}

static void on_association_established(peer_sctp_t *sctp, uint64_t now_ms)
{
    bool first_establish = (sctp->state != PEER_SCTP_STATE_ESTABLISHED);
    sctp->state = PEER_SCTP_STATE_ESTABLISHED;
    sctp->t1_deadline_ms = 0;
    sctp->t1_retries = 0;
    sctp->rto_ms = 200u;
    sctp->server_init_fallback_ms = 0;
    sctp->next_heartbeat_ms = now_ms + 15000u;

    if (first_establish && sctp->cbs.on_connected != NULL) {
        sctp->cbs.on_connected(sctp->cbs.cb_ctx);
    }

    for (size_t i = 0; i < PEER_SCTP_MAX_CHANNELS; ++i) {
        if (sctp->channels[i].in_use && sctp->channels[i].local_initiated &&
            !sctp->channels[i].open_sent) {
            (void)send_dcep_open_for_channel(sctp, &sctp->channels[i]);
        }
    }
    flush_outbound_data(sctp, now_ms);
}

void peer_sctp_feed_packet(peer_sctp_t *sctp, const uint8_t *pkt, size_t len)
{
    if (sctp == NULL || pkt == NULL || len < 16u || len > PEER_MAX_MTU ||
        sctp->state == PEER_SCTP_STATE_FAILED) {
        return;
    }
    if (!sctp_verify_crc(pkt, len)) {
        sctp->crc_errors++;
        return;
    }

    uint16_t src_port = peer_u16_be(pkt);
    uint16_t dst_port = peer_u16_be(pkt + 2u);
    uint32_t pkt_vtag = peer_u32_be(pkt + 4u);
    if (dst_port != sctp->local_port || src_port == 0) {
        return;
    }

    uint64_t now_ms = peer_pal_time_ms();
    size_t pos = 12u;
    size_t chunk_index = 0;

    while (pos < len) {
        if (len - pos < 4u) {
            return;
        }
        uint8_t ctype = pkt[pos];
        uint16_t clen = peer_u16_be(pkt + pos + 2u);
        if (clen < 4u || clen > len - pos) {
            return;
        }
        size_t padded = ((size_t)clen + 3u) & ~(size_t)3u;
        if (padded > len - pos) {
            /* Final chunk may omit trailing padding only if clen == len - pos. */
            if ((size_t)clen != len - pos) {
                return;
            }
            padded = clen;
        }

        const uint8_t *chunk = pkt + pos;

        if (ctype == SCTP_CHUNK_INIT) {
            /* RFC 4960 §8.5.1: INIT must carry vtag == 0 and be the only chunk. */
            if (pkt_vtag != 0u || chunk_index != 0u || pos + padded != len ||
                clen < 20u) {
                sctp->vtag_errors++;
                return;
            }
            uint32_t peer_tag = peer_u32_be(chunk + 4u);
            uint32_t peer_arwnd = peer_u32_be(chunk + 8u);
            uint16_t peer_os = peer_u16_be(chunk + 12u);
            uint16_t peer_mis = peer_u16_be(chunk + 14u);
            uint32_t peer_tsn = peer_u32_be(chunk + 16u);
            if (peer_tag == 0u || peer_arwnd < 1500u ||
                peer_os == 0u || peer_mis == 0u) {
                return;
            }

            uint8_t cookie[52];
            peer_put32_be(cookie + 0u, peer_tag);
            peer_put32_be(cookie + 4u, peer_tsn);
            peer_put32_be(cookie + 8u, sctp->local_vtag);
            peer_put32_be(cookie + 12u, sctp->local_init_tsn);
            peer_put32_be(cookie + 16u, peer_arwnd);
            if (hmac_sha256(sctp->cookie_secret, cookie, 20u, cookie + 20u) != 0) {
                return;
            }

            uint8_t resp[12u + 20u + 56u + 12u];
            memset(resp, 0, sizeof(resp));
            size_t rpos = 12u;
            /*
             * RFC 4960 §3.2.1: exclude trailing 2-byte parameter padding of
             * Supported-Extensions from Chunk Length (20 + 56 + 4 + 6 = 86),
             * while sending the 4-byte padded packet (12 + 88 = 100 bytes).
             */
            uint16_t ack_clen = 20u + 56u + 4u + 6u;
            size_t ack_padded = ((size_t)ack_clen + 3u) & ~(size_t)3u;
            resp[rpos + 0u] = SCTP_CHUNK_INIT_ACK;
            resp[rpos + 1u] = 0u;
            peer_put16_be(resp + rpos + 2u, ack_clen);
            peer_put32_be(resp + rpos + 4u, sctp->local_vtag);
            peer_put32_be(resp + rpos + 8u, sctp->recv_cache_cap);
            peer_put16_be(resp + rpos + 12u, 64u);
            peer_put16_be(resp + rpos + 14u, 64u);
            peer_put32_be(resp + rpos + 16u, sctp->local_init_tsn);
            /* STATE-COOKIE parameter (type 7, len 56) */
            peer_put16_be(resp + rpos + 20u, SCTP_PARAM_STATE_COOKIE);
            peer_put16_be(resp + rpos + 22u, 56u);
            memcpy(resp + rpos + 24u, cookie, sizeof(cookie));
            /* Forward-TSN-Supported (type 0xC000, len 4) + Supported-Extensions (len 6 padded 8) */
            peer_put16_be(resp + rpos + 76u, SCTP_PARAM_FWD_TSN_SUPPORTED);
            peer_put16_be(resp + rpos + 78u, 4u);
            peer_put16_be(resp + rpos + 80u, SCTP_PARAM_SUPPORTED_EXT);
            peer_put16_be(resp + rpos + 82u, 6u);
            resp[rpos + 84u] = SCTP_CHUNK_FORWARD_TSN;
            resp[rpos + 85u] = SCTP_CHUNK_RECONFIG;

            sctp->remote_port = src_port;
            (void)sctp_send_packet(sctp, peer_tag, resp, 12u + ack_padded);
            return;
        }

        /* Every non-INIT chunk MUST carry our local verification tag. */
        if (pkt_vtag != sctp->local_vtag) {
            sctp->vtag_errors++;
            return;
        }

        switch (ctype) {
            case SCTP_CHUNK_INIT_ACK: {
                if (sctp->state != PEER_SCTP_STATE_COOKIE_WAIT || clen < 20u) {
                    break;
                }
                uint32_t peer_tag = peer_u32_be(chunk + 4u);
                uint32_t peer_arwnd = peer_u32_be(chunk + 8u);
                uint16_t peer_os = peer_u16_be(chunk + 12u);
                uint16_t peer_mis = peer_u16_be(chunk + 14u);
                uint32_t peer_tsn = peer_u32_be(chunk + 16u);
                if (peer_tag == 0u || peer_arwnd < 1500u ||
                    peer_os == 0u || peer_mis == 0u) {
                    break;
                }
                const uint8_t *cookie_val = NULL;
                size_t cookie_len = 0;
                size_t ppos = 20u;
                while (ppos + 4u <= clen) {
                    uint16_t ptype = peer_u16_be(chunk + ppos);
                    uint16_t plen = peer_u16_be(chunk + ppos + 2u);
                    if (plen < 4u || ppos + plen > clen) {
                        cookie_val = NULL;
                        break;
                    }
                    if (ptype == SCTP_PARAM_STATE_COOKIE && plen > 4u &&
                        plen - 4u <= 1024u) {
                        cookie_val = chunk + ppos + 4u;
                        cookie_len = (size_t)plen - 4u;
                    }
                    size_t ppad = ((size_t)plen + 3u) & ~(size_t)3u;
                    ppos += ppad;
                }
                if (cookie_val == NULL || cookie_len == 0) {
                    break;
                }
                uint8_t *cbuf = (uint8_t *)peer_pal_malloc(cookie_len);
                if (cbuf == NULL) {
                    break;
                }
                memcpy(cbuf, cookie_val, cookie_len);
                if (sctp->saved_cookie != NULL) {
                    peer_pal_free(sctp->saved_cookie);
                }
                sctp->saved_cookie = cbuf;
                sctp->saved_cookie_len = cookie_len;
                sctp->remote_vtag = peer_tag;
                sctp->peer_rwnd = peer_arwnd;
                sctp->cum_tsn_ack = peer_tsn - 1u;
                sctp->has_remote_tsn = 1u;
                (void)send_cookie_echo_chunk(sctp, now_ms);
                break;
            }

            case SCTP_CHUNK_COOKIE_ECHO: {
                if (clen != 4u + 52u) {
                    break;
                }
                const uint8_t *cookie = chunk + 4u;
                uint8_t mac[32];
                if (hmac_sha256(sctp->cookie_secret, cookie, 20u, mac) != 0 ||
                    !peer_pal_ct_equal(mac, cookie + 20u, 32u) ||
                    peer_u32_be(cookie + 8u) != sctp->local_vtag) {
                    break;
                }
                uint32_t peer_tag = peer_u32_be(cookie + 0u);
                uint32_t peer_tsn = peer_u32_be(cookie + 4u);
                uint32_t peer_arwnd = peer_u32_be(cookie + 16u);
                if (sctp->state != PEER_SCTP_STATE_ESTABLISHED) {
                    sctp->remote_vtag = peer_tag;
                    sctp->peer_rwnd = peer_arwnd;
                    sctp->cum_tsn_ack = peer_tsn - 1u;
                    sctp->has_remote_tsn = 1u;
                }

                uint8_t ack_pkt[16];
                memset(ack_pkt, 0, sizeof(ack_pkt));
                ack_pkt[12] = SCTP_CHUNK_COOKIE_ACK;
                ack_pkt[13] = 0u;
                peer_put16_be(ack_pkt + 14u, 4u);
                (void)sctp_send_packet(sctp, sctp->remote_vtag, ack_pkt,
                                       sizeof(ack_pkt));
                on_association_established(sctp, now_ms);
                break;
            }

            case SCTP_CHUNK_COOKIE_ACK:
                if (sctp->state == PEER_SCTP_STATE_COOKIE_ECHOED) {
                    if (sctp->saved_cookie != NULL) {
                        peer_pal_free(sctp->saved_cookie);
                        sctp->saved_cookie = NULL;
                        sctp->saved_cookie_len = 0;
                    }
                    on_association_established(sctp, now_ms);
                }
                break;

            case SCTP_CHUNK_DATA:
                handle_inbound_data_chunk(sctp, chunk, clen, now_ms);
                break;

            case SCTP_CHUNK_SACK:
                handle_sack_chunk(sctp, chunk, clen, now_ms);
                break;

            case SCTP_CHUNK_HEARTBEAT: {
                if (clen <= 1024u && sctp->remote_vtag != 0) {
                    size_t hpad = ((size_t)clen + 3u) & ~(size_t)3u;
                    if (12u + hpad <= sizeof(sctp->tx_scratch)) {
                        uint8_t *hb_ack = sctp->tx_scratch;
                        memset(hb_ack, 0, 12u + hpad);
                        memcpy(hb_ack + 12u, chunk, clen);
                        hb_ack[12] = SCTP_CHUNK_HEARTBEAT_ACK;
                        (void)sctp_send_packet(sctp, sctp->remote_vtag, hb_ack,
                                               12u + hpad);
                    }
                }
                break;
            }

            case SCTP_CHUNK_FORWARD_TSN: {
                if (sctp->state != PEER_SCTP_STATE_ESTABLISHED ||
                    !sctp->has_remote_tsn || clen < 8u) {
                    break;
                }
                uint32_t new_cum = peer_u32_be(chunk + 4u);
                if (tsn_gt(new_cum, sctp->cum_tsn_ack) &&
                    (new_cum - sctp->cum_tsn_ack) <= 65536u) {
                    for (size_t s = 8u; s + 4u <= clen; s += 4u) {
                        uint16_t rsid = peer_u16_be(chunk + s);
                        peer_sctp_channel_t *rch =
                            find_channel_by_stream(sctp, rsid);
                        if (rch != NULL && rch->reasm_active &&
                            tsn_le(rch->reasm_expected_tsn, new_cum)) {
                            rch->reasm_active = 0u;
                            rch->reasm_len = 0u;
                            rch->reasm_dropping = 1u;
                        }
                    }
                    /*
                     * RFC 3758 §3.6: deliver any already-received slots <= new_cum
                     * on streams not skipped by this FORWARD-TSN, then drop skipped
                     * fragments before advancing cum_tsn_ack.
                     */
                    while (true) {
                        size_t best_idx = PEER_SCTP_REORDER_SLOTS;
                        uint32_t best_tsn = 0;
                        for (size_t i = 0; i < PEER_SCTP_REORDER_SLOTS; ++i) {
                            if (sctp->in_slots[i].in_use &&
                                tsn_le(sctp->in_slots[i].tsn, new_cum)) {
                                if (best_idx == PEER_SCTP_REORDER_SLOTS ||
                                    tsn_lt(sctp->in_slots[i].tsn, best_tsn)) {
                                    best_idx = i;
                                    best_tsn = sctp->in_slots[i].tsn;
                                }
                            }
                        }
                        if (best_idx == PEER_SCTP_REORDER_SLOTS) {
                            break;
                        }
                        peer_sctp_in_slot_t *slot = &sctp->in_slots[best_idx];
                        uint8_t *buf = slot->data;
                        uint16_t slen = slot->len;
                        uint16_t sid = slot->stream_id;
                        uint16_t ssn = slot->ssn;
                        uint32_t ppid = slot->ppid;
                        uint8_t flags = slot->flags;
                        slot->data = NULL;
                        slot->in_use = 0;

                        bool skipped = false;
                        if ((flags & SCTP_DATA_FLAG_U) == 0u) {
                            for (size_t s = 8u; s + 4u <= clen; s += 4u) {
                                uint16_t rsid = peer_u16_be(chunk + s);
                                uint16_t rssn = peer_u16_be(chunk + s + 2u);
                                if (rsid == sid && !ssn_gt(ssn, rssn)) {
                                    skipped = true;
                                    break;
                                }
                            }
                        }
                        if (!skipped) {
                            process_ordered_in_data(sctp, best_tsn, sid, ppid,
                                                    flags, buf, slen);
                        }
                        peer_pal_free(buf);
                    }
                    sctp->cum_tsn_ack = new_cum;
                    drain_contiguous_in_slots(sctp);
                    sctp->sack_needed = 1u;
                    sctp->rx_packets_since_sack = 2u;
                } else if (tsn_le(new_cum, sctp->cum_tsn_ack)) {
                    /* Acknowledge duplicate FORWARD-TSN so sender clears Adv.Peer.Ack.Point. */
                    sctp->sack_needed = 1u;
                    sctp->rx_packets_since_sack = 2u;
                }
                break;
            }

            case SCTP_CHUNK_RECONFIG: {
                if (sctp->state != PEER_SCTP_STATE_ESTABLISHED || clen < 8u) {
                    break;
                }
                size_t ppos = 4u;
                while (ppos + 4u <= clen) {
                    uint16_t ptype = peer_u16_be(chunk + ppos);
                    uint16_t plen = peer_u16_be(chunk + ppos + 2u);
                    if (plen < 4u || ppos + plen > clen) {
                        break;
                    }
                    if (ptype == SCTP_PARAM_OUT_SSN_RESET_REQ && plen >= 16u) {
                        uint32_t req_sn = peer_u32_be(chunk + ppos + 4u);
                        for (size_t k = 16u; k + 2u <= plen; k += 2u) {
                            uint16_t rsid = peer_u16_be(chunk + ppos + k);
                            peer_sctp_channel_t *rch =
                                find_channel_by_stream(sctp, rsid);
                            if (rch != NULL) {
                                char clabel[64];
                                strcpy(clabel, rch->label);
                                clear_channel_reasm(rch);
                                memset(rch, 0, sizeof(*rch));
                                if (sctp->cbs.on_channel_close != NULL) {
                                    sctp->cbs.on_channel_close(sctp->cbs.cb_ctx,
                                                               clabel, rsid);
                                }
                            }
                        }
                        uint8_t rpkt[12u + 16u];
                        memset(rpkt, 0, sizeof(rpkt));
                        rpkt[12] = SCTP_CHUNK_RECONFIG;
                        peer_put16_be(rpkt + 14u, 16u);
                        peer_put16_be(rpkt + 16u, SCTP_PARAM_RECONFIG_RESP);
                        peer_put16_be(rpkt + 18u, 12u);
                        peer_put32_be(rpkt + 20u, req_sn);
                        peer_put32_be(rpkt + 24u, 1u); /* Success - Performed */
                        (void)sctp_send_packet(sctp, sctp->remote_vtag, rpkt,
                                               sizeof(rpkt));
                    }
                    ppos += ((size_t)plen + 3u) & ~(size_t)3u;
                }
                break;
            }

            case SCTP_CHUNK_SHUTDOWN: {
                uint8_t sa[16];
                memset(sa, 0, sizeof(sa));
                sa[12] = SCTP_CHUNK_SHUTDOWN_ACK;
                peer_put16_be(sa + 14u, 4u);
                (void)sctp_send_packet(sctp, sctp->remote_vtag, sa, sizeof(sa));
                sctp->state = PEER_SCTP_STATE_CLOSED;
                return;
            }

            case SCTP_CHUNK_SHUTDOWN_ACK: {
                uint8_t sc[16];
                memset(sc, 0, sizeof(sc));
                sc[12] = SCTP_CHUNK_SHUTDOWN_COMPLETE;
                peer_put16_be(sc + 14u, 4u);
                (void)sctp_send_packet(sctp, sctp->remote_vtag, sc, sizeof(sc));
                sctp->state = PEER_SCTP_STATE_CLOSED;
                return;
            }

            case SCTP_CHUNK_ABORT:
                /* Chromium closes a live DataChannel association with RFC 9260
                 * cause 12. Its separate DTLS alert can arrive in a later poll. */
                if (sctp->state == PEER_SCTP_STATE_ESTABLISHED && clen >= 8u &&
                    peer_u16_be(chunk + 4u) == SCTP_CAUSE_USER_INITIATED_ABORT) {
                    size_t cause_len = peer_u16_be(chunk + 6u);
                    if (cause_len >= 4u && (clen == 4u + cause_len ||
                                            clen == 4u + ((cause_len + 3u) & ~(size_t)3u))) {
                        sctp->state = PEER_SCTP_STATE_CLOSED;
                        return;
                    }
                }
                sctp->state = PEER_SCTP_STATE_FAILED;
                return;

            default:
                break;
        }

        pos += padded;
        chunk_index++;
    }

    if (sctp->sack_needed && sctp->rx_packets_since_sack >= 2u) {
        send_sack_now(sctp);
    }
}

int peer_sctp_step(peer_sctp_t *sctp, uint64_t now_ms)
{
    if (sctp == NULL) {
        return -1;
    }
    if (sctp->state == PEER_SCTP_STATE_FAILED) {
        return -1;
    }

    if (sctp->state == PEER_SCTP_STATE_CLOSED &&
        sctp->server_init_fallback_ms != 0 &&
        now_ms >= sctp->server_init_fallback_ms) {
        sctp->server_init_fallback_ms = 0;
        (void)send_init_chunk(sctp, now_ms);
    }

    if ((sctp->state == PEER_SCTP_STATE_COOKIE_WAIT ||
         sctp->state == PEER_SCTP_STATE_COOKIE_ECHOED) &&
        sctp->t1_deadline_ms != 0 && now_ms >= sctp->t1_deadline_ms) {
        if (sctp->t1_retries >= 8u) {
            PEER_LOGE(TAG, "SCTP handshake timed out");
            sctp->state = PEER_SCTP_STATE_FAILED;
            return -1;
        }
        sctp->t1_retries++;
        if (sctp->rto_ms < 2000u) {
            sctp->rto_ms *= 2u;
        }
        if (sctp->state == PEER_SCTP_STATE_COOKIE_WAIT) {
            (void)send_init_chunk(sctp, now_ms);
        } else {
            (void)send_cookie_echo_chunk(sctp, now_ms);
        }
    }

    if (sctp->state == PEER_SCTP_STATE_ESTABLISHED) {
        if (sctp->sack_needed && sctp->sack_deadline_ms != 0 &&
            now_ms >= sctp->sack_deadline_ms) {
            send_sack_now(sctp);
        }

        check_prsctp_expiry(sctp, now_ms);

        if (sctp->t3_deadline_ms != 0 && now_ms >= sctp->t3_deadline_ms) {
            if (sctp->t3_retries >= 10u) {
                PEER_LOGE(TAG, "SCTP T3 retransmit exhausted");
                sctp->state = PEER_SCTP_STATE_FAILED;
                return -1;
            }
            sctp->t3_retries++;
            sctp->burst_packets = 0;
            sctp->rto_ms = (sctp->rto_ms < 1500u) ? (sctp->rto_ms * 2u) : 3000u;
            uint32_t half = sctp->cwnd / 2u;
            sctp->ssthresh = (half > 4u * PEER_SCTP_MAX_DATA_PAYLOAD)
                                 ? half
                                 : (4u * PEER_SCTP_MAX_DATA_PAYLOAD);
            sctp->cwnd = 2u * PEER_SCTP_MAX_DATA_PAYLOAD;

            for (size_t i = 0; i < sctp->out_count; ++i) {
                size_t idx = (sctp->out_head + i) % PEER_SCTP_OUT_RING_CAP;
                peer_sctp_out_chunk_t *c = &sctp->out_ring[idx];
                if (c->in_use && c->in_flight && !c->acked && !c->abandoned) {
                    c->retransmit_due = 1u;
                    sctp_clear_in_flight(sctp, c);
                }
            }

            uint32_t prev_fwd = sctp->forward_tsn_sent;
            check_prsctp_expiry(sctp, now_ms);
            if (sctp->has_adv_peer_ack_point &&
                sctp->forward_tsn_sent == prev_fwd) {
                send_forward_tsn_now(sctp, now_ms);
            }

            bool still_pending = (sctp->has_adv_peer_ack_point != 0u);
            for (size_t i = 0; !still_pending && i < sctp->out_count; ++i) {
                size_t idx = (sctp->out_head + i) % PEER_SCTP_OUT_RING_CAP;
                peer_sctp_out_chunk_t *c = &sctp->out_ring[idx];
                if (c->in_use && !c->acked && !c->abandoned &&
                    (c->retransmit_due || c->in_flight)) {
                    still_pending = true;
                }
            }
            sctp->t3_deadline_ms = still_pending ? (now_ms + sctp->rto_ms) : 0u;
        }

        /* Drain once per poll. Flushing on each SACK in the same receive
         * burst could fill the UDP queue before SHUTDOWN can be delivered. */
        flush_outbound_data(sctp, now_ms);
        sctp->burst_packets = 0;

        if (sctp->state == PEER_SCTP_STATE_FAILED) {
            return -1;
        }
        if (sctp->next_heartbeat_ms != 0 && now_ms >= sctp->next_heartbeat_ms) {
            uint8_t hb[12u + 16u];
            memset(hb, 0, sizeof(hb));
            hb[12] = SCTP_CHUNK_HEARTBEAT;
            peer_put16_be(hb + 14u, 16u);
            peer_put16_be(hb + 16u, 1u); /* Heartbeat Info TLV */
            peer_put16_be(hb + 18u, 12u);
            peer_put32_be(hb + 20u, (uint32_t)(now_ms >> 32));
            peer_put32_be(hb + 24u, (uint32_t)(now_ms & 0xFFFFFFFFu));
            (void)sctp_send_packet(sctp, sctp->remote_vtag, hb, sizeof(hb));
            sctp->next_heartbeat_ms = now_ms + 15000u;
        }
    }

    return 0;
}

void peer_sctp_send_shutdown_or_abort(peer_sctp_t *sctp)
{
    if (sctp == NULL || sctp->remote_vtag == 0 ||
        sctp->state == PEER_SCTP_STATE_CLOSED) {
        return;
    }
    uint8_t pkt[20];
    memset(pkt, 0, sizeof(pkt));
    if (sctp->state == PEER_SCTP_STATE_ESTABLISHED && sctp->has_remote_tsn) {
        pkt[12] = SCTP_CHUNK_SHUTDOWN;
        peer_put16_be(pkt + 14u, 8u);
        peer_put32_be(pkt + 16u, sctp->cum_tsn_ack);
        (void)sctp_send_packet(sctp, sctp->remote_vtag, pkt, 20u);
    } else {
        pkt[12] = SCTP_CHUNK_ABORT;
        peer_put16_be(pkt + 14u, 4u);
        (void)sctp_send_packet(sctp, sctp->remote_vtag, pkt, 16u);
    }
    sctp->state = PEER_SCTP_STATE_CLOSED;
}
