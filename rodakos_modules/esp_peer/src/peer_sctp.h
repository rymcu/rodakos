/*
 * SPDX-FileCopyrightText: 2026 RodakOS Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_peer.h"
#include "peer_pal.h"
#include "peer_sdp.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PEER_SCTP_DEFAULT_PORT     5000u
#define PEER_SCTP_MAX_CHANNELS     8u
#define PEER_SCTP_OUT_RING_CAP     512u
#define PEER_SCTP_REORDER_SLOTS    64u
#define PEER_SCTP_MAX_DATA_PAYLOAD 1120u

/* WebRTC DataChannel SCTP Payload Protocol Identifiers (RFC 8831 / RFC 8832). */
#define PEER_SCTP_PPID_DCEP         50u
#define PEER_SCTP_PPID_STRING       51u
#define PEER_SCTP_PPID_BINARY       53u
#define PEER_SCTP_PPID_STRING_EMPTY 56u
#define PEER_SCTP_PPID_BINARY_EMPTY 57u

typedef enum {
    PEER_SCTP_STATE_CLOSED        = 0,
    PEER_SCTP_STATE_COOKIE_WAIT   = 1,
    PEER_SCTP_STATE_COOKIE_ECHOED = 2,
    PEER_SCTP_STATE_ESTABLISHED   = 3,
    PEER_SCTP_STATE_FAILED        = 4,
} peer_sctp_state_t;

typedef struct {
    uint8_t                               in_use;
    uint8_t                               local_initiated;
    uint8_t                               open_sent;
    uint8_t                               is_open;
    uint8_t                               closing;
    bool                                  ordered;
    esp_peer_data_channel_reliable_type_t reliable_type;
    uint16_t                              reliability_param;
    uint16_t                              stream_id;
    uint16_t                              next_ssn;
    char                                  label[64];

    /* Bounded <= 64 KiB DCEP message reassembly + automatic drop-until-EOR state. */
    uint8_t                              *reasm_buf;
    size_t                                reasm_cap;
    size_t                                reasm_len;
    uint32_t                              reasm_expected_tsn;
    uint32_t                              reasm_ppid;
    uint8_t                               reasm_active;
    uint8_t                               reasm_dropping;
} peer_sctp_channel_t;

typedef struct {
    uint8_t  in_use;
    uint8_t  sent_once;
    uint8_t  in_flight;
    uint8_t  acked;
    uint8_t  abandoned;
    uint8_t  retransmit_due;
    uint8_t  missing_reports;
    uint8_t  tx_count;
    uint8_t  flags; /* bit 1 = B (0x02), bit 0 = E (0x01), bit 2 = U (0x04) */
    uint16_t stream_id;
    uint16_t ssn;
    uint32_t tsn;
    uint32_t ppid;
    uint32_t msg_id;
    uint64_t enqueue_ms;
    uint64_t last_tx_ms;
    esp_peer_data_channel_reliable_type_t reliable_type;
    uint16_t reliability_param;
    uint16_t len;
    uint8_t *data;
} peer_sctp_out_chunk_t;

typedef struct {
    uint8_t  in_use;
    uint8_t  flags;
    uint16_t stream_id;
    uint16_t ssn;
    uint16_t len;
    uint32_t tsn;
    uint32_t ppid;
    uint8_t *data;
} peer_sctp_in_slot_t;

typedef int  (*peer_sctp_tx_cb_t)(void *ctx, const uint8_t *pkt, size_t len);
typedef void (*peer_sctp_connected_cb_t)(void *ctx);
typedef void (*peer_sctp_ch_event_cb_t)(void *ctx, const char *label, uint16_t stream_id);
typedef void (*peer_sctp_data_cb_t)(void *ctx, esp_peer_data_channel_type_t type,
                                    uint16_t stream_id, const uint8_t *data, size_t len);

typedef struct {
    peer_sctp_tx_cb_t        tx_pkt;
    peer_sctp_connected_cb_t on_connected;
    peer_sctp_ch_event_cb_t  on_channel_open;
    peer_sctp_ch_event_cb_t  on_channel_close;
    peer_sctp_data_cb_t      on_data;
    void                    *cb_ctx;
} peer_sctp_callbacks_t;

typedef struct {
    peer_sctp_state_t      state;
    bool                   is_dtls_client;
    uint16_t               local_port;
    uint16_t               remote_port;
    uint32_t               local_vtag;
    uint32_t               remote_vtag;
    uint32_t               local_init_tsn;
    uint32_t               next_tsn;
    uint32_t               next_msg_id;
    uint32_t               peer_cum_tsn_ack;
    uint8_t                has_peer_cum_ack;
    uint32_t               peer_rwnd;

    /* RFC 3758 §3.5 Advanced.Peer.Ack.Point + persistent stream skip list for FORWARD-TSN retransmit. */
    uint32_t               adv_peer_ack_point;
    uint8_t                has_adv_peer_ack_point;
    uint16_t               fwd_tsn_streams[PEER_SCTP_MAX_CHANNELS][2];
    size_t                 fwd_tsn_stream_count;
    uint64_t               fwd_tsn_last_tx_ms;

    uint32_t               cum_tsn_ack;
    uint8_t                has_remote_tsn;
    uint8_t                sack_needed;
    uint8_t                rx_packets_since_sack;
    uint8_t                burst_packets;
    uint64_t               sack_deadline_ms;

    uint32_t               send_cache_cap;
    uint32_t               recv_cache_cap;
    uint32_t               max_message_bytes;
    size_t                 max_packet_bytes;
    uint32_t               queued_bytes;
    uint32_t               flight_bytes;
    uint32_t               cwnd;
    uint32_t               ssthresh;
    uint32_t               rto_ms;
    uint64_t               t1_deadline_ms;
    uint64_t               t3_deadline_ms;
    uint64_t               server_init_fallback_ms;
    uint64_t               next_heartbeat_ms;
    uint8_t                t1_retries;
    uint8_t                t3_retries;

    uint8_t                cookie_secret[32];
    uint8_t               *saved_cookie;
    size_t                 saved_cookie_len;
    uint32_t               reconfig_req_sn;

    uint16_t               next_local_stream_id;
    peer_sctp_channel_t    channels[PEER_SCTP_MAX_CHANNELS];

    peer_sctp_out_chunk_t *out_ring;
    size_t                 out_head;
    size_t                 out_count;

    peer_sctp_in_slot_t   *in_slots;

    uint8_t                tx_scratch[PEER_MAX_MTU];

    peer_sctp_callbacks_t  cbs;

    /* Diagnostic counters for Host ASan / negative-security assertions. */
    uint32_t               crc_errors;
    uint32_t               vtag_errors;
    uint32_t               dcep_protocol_errors;
    uint32_t               oversized_drops;
    uint32_t               forward_tsn_sent;
    uint32_t               messages_delivered;
} peer_sctp_t;

uint32_t peer_sctp_crc32c(const uint8_t *data, size_t len);

int  peer_sctp_init(peer_sctp_t *sctp, uint32_t send_cache_size,
                    uint32_t recv_cache_size,
                    const peer_sctp_callbacks_t *cbs);
void peer_sctp_deinit(peer_sctp_t *sctp);
void peer_sctp_reset(peer_sctp_t *sctp);

int  peer_sctp_start(peer_sctp_t *sctp, bool is_dtls_client,
                     uint16_t local_port, uint16_t remote_port,
                     uint32_t remote_max_message_size, size_t max_packet_bytes);

int  peer_sctp_create_channel(peer_sctp_t *sctp,
                              const esp_peer_data_channel_cfg_t *cfg,
                              uint16_t *out_stream_id);
int  peer_sctp_close_channel(peer_sctp_t *sctp, const char *label);

int  peer_sctp_resolve_send_stream(const peer_sctp_t *sctp,
                                   uint16_t requested_stream_id,
                                   uint16_t *out_stream_id);

int  peer_sctp_send_data(peer_sctp_t *sctp, uint16_t stream_id,
                         esp_peer_data_channel_type_t type,
                         const uint8_t *data, size_t len);

void peer_sctp_feed_packet(peer_sctp_t *sctp, const uint8_t *pkt, size_t len);
int  peer_sctp_step(peer_sctp_t *sctp, uint64_t now_ms);
void peer_sctp_send_shutdown_or_abort(peer_sctp_t *sctp);

#ifdef __cplusplus
}
#endif
