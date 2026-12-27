/*
 * SPDX-FileCopyrightText: 2026 RodakOS Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "peer_ice.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "peer_ice";

static uint32_t calc_local_cand_priority(peer_ice_cand_type_t type, size_t index)
{
    uint32_t type_pref = (type == PEER_ICE_CAND_HOST)  ? 126u
                       : (type == PEER_ICE_CAND_PRFLX) ? 110u
                       : (type == PEER_ICE_CAND_SRFLX) ? 100u
                                                       : 0u;
    uint32_t local_pref = (index < 65535u) ? (uint32_t)(65535u - index) : 0u;
    return (type_pref << 24) | (local_pref << 8) | 255u;
}

static uint64_t calc_pair_priority(esp_peer_role_t role, uint32_t local_prio,
                                   uint32_t remote_prio)
{
    uint64_t g = (role == ESP_PEER_ROLE_CONTROLLING) ? local_prio : remote_prio;
    uint64_t d = (role == ESP_PEER_ROLE_CONTROLLING) ? remote_prio : local_prio;
    uint64_t min_p = (g < d) ? g : d;
    uint64_t max_p = (g > d) ? g : d;
    return (min_p << 32) + (2ULL * max_p) + ((g > d) ? 1ULL : 0ULL);
}

static uint32_t best_local_priority_for_remote(const peer_ice_t *ice,
                                               const peer_addr4_t *remote)
{
    if (ice->local_cand_count == 0) {
        return calc_local_cand_priority(PEER_ICE_CAND_HOST, 0);
    }
    uint32_t rem_h = peer_u32_be((const uint8_t *)&remote->ip_be);
    bool rem_loop = ((rem_h >> 24) == 127u);
    for (size_t i = 0; i < ice->local_cand_count; ++i) {
        uint32_t loc_h = peer_u32_be((const uint8_t *)&ice->local_cands[i].addr.ip_be);
        bool loc_loop = ((loc_h >> 24) == 127u);
        if (rem_loop == loc_loop && ice->local_cands[i].type == PEER_ICE_CAND_HOST) {
            return ice->local_cands[i].priority;
        }
    }
    return ice->local_cands[0].priority;
}

static void sort_pairs_desc(peer_ice_t *ice)
{
    for (size_t i = 1; i < ice->pair_count; ++i) {
        peer_ice_pair_t key = ice->pairs[i];
        size_t j = i;
        while (j > 0 && ice->pairs[j - 1u].pair_priority < key.pair_priority) {
            ice->pairs[j] = ice->pairs[j - 1u];
            --j;
        }
        ice->pairs[j] = key;
    }
}

static peer_ice_pair_t *find_pair_by_addr(peer_ice_t *ice, const peer_addr4_t *addr)
{
    for (size_t i = 0; i < ice->pair_count; ++i) {
        if (peer_addr4_equal(&ice->pairs[i].remote_addr, addr)) {
            return &ice->pairs[i];
        }
    }
    return NULL;
}

static peer_ice_pair_t *upsert_pair(peer_ice_t *ice, const peer_addr4_t *remote_addr,
                                    uint32_t remote_prio)
{
    peer_ice_pair_t *existing = find_pair_by_addr(ice, remote_addr);
    if (existing != NULL) {
        if (remote_prio > existing->remote_priority) {
            existing->remote_priority = remote_prio;
            existing->pair_priority = calc_pair_priority(
                ice->role, existing->local_priority, existing->remote_priority);
        }
        return existing;
    }
    if (ice->pair_count >= PEER_ICE_MAX_PAIRS) {
        return NULL;
    }
    peer_ice_pair_t p;
    memset(&p, 0, sizeof(p));
    p.remote_addr = *remote_addr;
    p.local_priority = best_local_priority_for_remote(ice, remote_addr);
    p.remote_priority = remote_prio;
    p.pair_priority = calc_pair_priority(ice->role, p.local_priority, p.remote_priority);
    ice->pairs[ice->pair_count++] = p;
    sort_pairs_desc(ice);
    return find_pair_by_addr(ice, remote_addr);
}

static uint32_t next_consent_interval_ms(void)
{
    uint8_t rnd[2] = {0, 0};
    (void)peer_pal_random_bytes(rnd, sizeof(rnd));
    uint32_t jitter = (uint32_t)peer_u16_be(rnd) % 2001u;
    return 4000u + jitter; /* RFC 7675 §5.1: 0.8..1.2 * 5000 ms */
}

int peer_ice_init(peer_ice_t *ice, esp_peer_role_t role, bool keep_role,
                  bool ice_lite, uint8_t max_candidates,
                  uint8_t alive_binding_retries)
{
    if (ice == NULL) {
        return -1;
    }
    memset(ice, 0, sizeof(*ice));
    ice->sock.fd = -1;
    ice->role = role;
    ice->keep_role = keep_role;
    ice->ice_lite = ice_lite;
    ice->max_remote_cands = (max_candidates == 0) ? 32u
                          : (max_candidates > PEER_ICE_MAX_REMOTE_CANDS)
                              ? (uint8_t)PEER_ICE_MAX_REMOTE_CANDS
                              : max_candidates;
    ice->alive_binding_retries = (alive_binding_retries == 0) ? 6u : alive_binding_retries;
    peer_ice_reset_session(ice);
    return 0;
}

void peer_ice_reset_session(peer_ice_t *ice)
{
    if (ice == NULL) {
        return;
    }
    peer_pal_udp_close(&ice->sock);
    peer_pal_zeroize(ice->local_ufrag, sizeof(ice->local_ufrag));
    peer_pal_zeroize(ice->local_upwd, sizeof(ice->local_upwd));
    peer_pal_zeroize(ice->remote_ufrag, sizeof(ice->remote_ufrag));
    peer_pal_zeroize(ice->remote_pwd, sizeof(ice->remote_pwd));
    peer_pal_zeroize(ice->early_hellos, sizeof(ice->early_hellos));

    ice->has_remote_creds = 0;
    ice->remote_ice_lite = 0;
    ice->local_cand_count = 0;
    ice->remote_cand_count = 0;
    ice->pair_count = 0;
    ice->nominated = 0;
    ice->consent_failed = 0;
    memset(&ice->selected_pair, 0, sizeof(ice->selected_pair));
    ice->next_check_ms = 0;
    ice->next_consent_ms = 0;
    ice->last_consent_ok_ms = 0;
    ice->unanswered_consent_probes = 0;
    ice->early_hello_count = 0;

    (void)peer_pal_random_alnum(ice->local_ufrag, PEER_ICE_UFRAG_LEN);
    (void)peer_pal_random_alnum(ice->local_upwd, PEER_ICE_UPWD_LEN);
    uint8_t tb[8] = {0};
    (void)peer_pal_random_bytes(tb, sizeof(tb));
    ice->tie_breaker = ((uint64_t)peer_u32_be(tb) << 32) | (uint64_t)peer_u32_be(tb + 4u);
    if (ice->tie_breaker == 0) {
        ice->tie_breaker = 1u;
    }
}

void peer_ice_deinit(peer_ice_t *ice)
{
    if (ice == NULL) {
        return;
    }
    peer_pal_udp_close(&ice->sock);
    peer_pal_zeroize(ice, sizeof(*ice));
    ice->sock.fd = -1;
}

static int parse_stun_server_url(const char *url, char *out_host, size_t host_cap,
                                 uint16_t *out_port)
{
    if (url == NULL || out_host == NULL || out_port == NULL) {
        return -1;
    }
    const char *p = NULL;
    if (strncmp(url, "stun:", 5) == 0) {
        p = url + 5;
    } else {
        return -1; /* Only plain UDP STUN URLs are queried here. */
    }
    while (*p == '/') {
        ++p;
    }
    if (*p == '\0') {
        return -1;
    }
    const char *colon = strchr(p, ':');
    const char *query = strchr(p, '?');
    const char *host_end = (colon != NULL && (query == NULL || colon < query))
                               ? colon
                               : (query != NULL ? query : p + strlen(p));
    size_t hlen = (size_t)(host_end - p);
    if (hlen == 0 || hlen >= host_cap) {
        return -1;
    }
    memcpy(out_host, p, hlen);
    out_host[hlen] = '\0';

    uint16_t port = 3478u;
    if (colon != NULL && (query == NULL || colon < query)) {
        unsigned long v = 0;
        const char *cp = colon + 1;
        if (*cp == '\0' || cp == query) {
            return -1;
        }
        for (; *cp != '\0' && cp != query; ++cp) {
            if (*cp < '0' || *cp > '9') {
                return -1;
            }
            v = v * 10ul + (unsigned long)(*cp - '0');
            if (v > 65535ul) {
                return -1;
            }
        }
        if (v == 0) {
            return -1;
        }
        port = (uint16_t)v;
    }
    *out_port = port;
    return 0;
}

int peer_ice_gather_candidates(peer_ice_t *ice,
                               const esp_peer_ice_server_cfg_t *servers,
                               size_t server_num,
                               uint32_t stun_timeout_ms)
{
    if (ice == NULL) {
        return -1;
    }
    if (ice->sock.fd < 0) {
        if (peer_pal_udp_open(&ice->sock, 0, 0) != 0) {
            return -1;
        }
    }

    ice->local_cand_count = 0;
    uint32_t ips[PEER_ICE_MAX_LOCAL_CANDS];
    size_t n_ips = peer_pal_get_local_ipv4s(ips, PEER_ICE_MAX_LOCAL_CANDS - 1u);
    for (size_t i = 0; i < n_ips && ice->local_cand_count < PEER_ICE_MAX_LOCAL_CANDS; ++i) {
        peer_ice_candidate_t c;
        memset(&c, 0, sizeof(c));
        c.addr.ip_be = ips[i];
        c.addr.port = ice->sock.bound_port;
        c.addr.valid = 1;
        c.type = PEER_ICE_CAND_HOST;
        c.priority = calc_local_cand_priority(PEER_ICE_CAND_HOST, i);
        ice->local_cands[ice->local_cand_count++] = c;
    }

    if (servers != NULL && server_num > 0 &&
        ice->local_cand_count < PEER_ICE_MAX_LOCAL_CANDS) {
        uint32_t budget_ms = (stun_timeout_ms == 0 || stun_timeout_ms > 300u)
                                 ? 240u
                                 : stun_timeout_ms;
        for (size_t s = 0; s < server_num &&
                           ice->local_cand_count < PEER_ICE_MAX_LOCAL_CANDS; ++s) {
            char host[128];
            uint16_t port = 3478u;
            if (parse_stun_server_url(servers[s].stun_url, host, sizeof(host), &port) != 0) {
                continue;
            }
            uint32_t srv_ip = 0;
            if (peer_pal_resolve_ipv4(host, &srv_ip) != 0) {
                continue;
            }
            peer_addr4_t srv = {.ip_be = srv_ip, .port = port, .valid = 1};
            uint8_t req[64];
            size_t req_len = 0;
            uint8_t tx_id[PEER_STUN_TX_ID_BYTES];
            if (peer_stun_build_binding_request(req, sizeof(req), &req_len, tx_id,
                                                NULL, NULL, 0, false, 0, false) != 0) {
                continue;
            }
            (void)peer_pal_udp_sendto(&ice->sock, &srv, req, req_len);
            uint64_t deadline = peer_pal_time_ms() + budget_ms;
            bool got_srflx = false;
            while (!got_srflx) {
                uint64_t now = peer_pal_time_ms();
                if (now >= deadline) {
                    break;
                }
                uint32_t wait_ms = (uint32_t)(deadline - now);
                if (wait_ms > 40u) {
                    wait_ms = 40u;
                }
                if (peer_pal_udp_wait_readable(&ice->sock, wait_ms) <= 0) {
                    continue;
                }
                peer_addr4_t src;
                int n = peer_pal_udp_recvfrom(&ice->sock, ice->rx_buf,
                                              sizeof(ice->rx_buf), &src);
                if (n <= 0) {
                    continue;
                }
                peer_stun_msg_t msg;
                if (peer_stun_parse(ice->rx_buf, (size_t)n, &msg) == 0 &&
                    msg.msg_type == PEER_STUN_BINDING_RESPONSE &&
                    memcmp(msg.tx_id, tx_id, PEER_STUN_TX_ID_BYTES) == 0 &&
                    msg.mapped_addr.valid) {
                    bool dup = false;
                    for (size_t k = 0; k < ice->local_cand_count; ++k) {
                        if (peer_addr4_equal(&ice->local_cands[k].addr, &msg.mapped_addr)) {
                            dup = true;
                            break;
                        }
                    }
                    if (!dup) {
                        peer_ice_candidate_t srflx;
                        memset(&srflx, 0, sizeof(srflx));
                        srflx.addr = msg.mapped_addr;
                        srflx.type = PEER_ICE_CAND_SRFLX;
                        srflx.priority = calc_local_cand_priority(PEER_ICE_CAND_SRFLX, 0);
                        ice->local_cands[ice->local_cand_count++] = srflx;
                    }
                    got_srflx = true;
                }
            }
            if (got_srflx) {
                break;
            }
        }
    }
    return ice->local_cand_count > 0 ? 0 : -1;
}

int peer_ice_set_remote_credentials(peer_ice_t *ice, const char *ufrag,
                                    const char *pwd, bool remote_ice_lite)
{
    if (ice == NULL || ufrag == NULL || pwd == NULL) {
        return -1;
    }
    size_t ulen = strlen(ufrag);
    size_t plen = strlen(pwd);
    if (ulen < 4u || ulen >= sizeof(ice->remote_ufrag) ||
        plen < 22u || plen >= sizeof(ice->remote_pwd)) {
        return -1;
    }
    memcpy(ice->remote_ufrag, ufrag, ulen + 1u);
    memcpy(ice->remote_pwd, pwd, plen + 1u);
    ice->remote_ice_lite = remote_ice_lite ? 1u : 0u;
    ice->has_remote_creds = 1u;
    ice->next_check_ms = 0; /* Trigger immediate connectivity checks. */
    return 0;
}

int peer_ice_add_remote_candidate(peer_ice_t *ice,
                                  const peer_ice_candidate_t *cand)
{
    if (ice == NULL || cand == NULL || !cand->addr.valid || cand->addr.port == 0) {
        return -1;
    }
    for (size_t i = 0; i < ice->remote_cand_count; ++i) {
        if (peer_addr4_equal(&ice->remote_cands[i].addr, &cand->addr)) {
            if (cand->priority > ice->remote_cands[i].priority) {
                ice->remote_cands[i].priority = cand->priority;
            }
            (void)upsert_pair(ice, &cand->addr, ice->remote_cands[i].priority);
            return 0;
        }
    }
    if (ice->remote_cand_count >= ice->max_remote_cands) {
        ice->dropped_candidates++;
        return 0;
    }
    ice->remote_cands[ice->remote_cand_count++] = *cand;
    (void)upsert_pair(ice, &cand->addr, cand->priority);
    ice->next_check_ms = 0;
    return 0;
}

bool peer_ice_is_EarlyClientHello(const uint8_t *buf, size_t len)
{
    if (buf == NULL || len < 25u || len > PEER_MAX_MTU) {
        return false;
    }
    /* DTLS Handshake ContentType (22), DTLS 1.0/1.2 record version (0xFEFF / 0xFEFD), epoch 0 */
    if (buf[0] != 22u || buf[1] != 0xFEu ||
        (buf[2] != 0xFFu && buf[2] != 0xFDu) ||
        buf[3] != 0u || buf[4] != 0u) {
        return false;
    }
    uint16_t rec_len = peer_u16_be(buf + 11u);
    if (rec_len < 12u || (size_t)rec_len + 13u > len) {
        return false;
    }
    /* HandshakeType == client_hello (1) */
    return buf[13] == 1u;
}

static bool pair_matches_tx_id(const peer_ice_pair_t *pair,
                               const uint8_t tx_id[PEER_STUN_TX_ID_BYTES])
{
    if (pair == NULL || !pair->has_pending_tx) {
        return false;
    }
    if (memcmp(tx_id, pair->last_tx_id, PEER_STUN_TX_ID_BYTES) == 0) {
        return true;
    }
    size_t max_prev = PEER_ICE_PAIR_TX_HISTORY - 1u;
    size_t nprev = (pair->prev_tx_count < max_prev) ? pair->prev_tx_count : max_prev;
    for (size_t i = 0; i < nprev; ++i) {
        if (memcmp(tx_id, pair->prev_tx_ids[i], PEER_STUN_TX_ID_BYTES) == 0) {
            return true;
        }
    }
    return false;
}

static uint32_t pair_retry_interval_ms(uint8_t attempts)
{
    if (attempts <= 2u) {
        return 50u;
    }
    if (attempts <= 4u) {
        return 100u;
    }
    if (attempts <= 8u) {
        return 200u;
    }
    return 400u;
}

static int send_pair_binding_check(peer_ice_t *ice, peer_ice_pair_t *pair,
                                   uint64_t now_ms)
{
    if (!ice->has_remote_creds || ice->sock.fd < 0 || pair == NULL) {
        return -1;
    }
    char username[520];
    int ulen = snprintf(username, sizeof(username), "%s:%s",
                        ice->remote_ufrag, ice->local_ufrag);
    if (ulen <= 0 || (size_t)ulen >= sizeof(username)) {
        return -1;
    }
    bool controlling = (ice->role == ESP_PEER_ROLE_CONTROLLING);
    bool use_cand = controlling;
    uint8_t pkt[256];
    size_t pkt_len = 0;
    uint8_t new_tx_id[PEER_STUN_TX_ID_BYTES];
    if (peer_stun_build_binding_request(pkt, sizeof(pkt), &pkt_len,
                                        new_tx_id,
                                        username,
                                        ice->remote_pwd,
                                        pair->local_priority,
                                        controlling,
                                        ice->tie_breaker,
                                        use_cand) != 0) {
        return -1;
    }
    if (peer_pal_udp_sendto(&ice->sock, &pair->remote_addr, pkt, pkt_len) <= 0) {
        return -1;
    }
    if (pair->has_pending_tx) {
        /* Retain prior in-flight transaction IDs so responses on RTT >= 50 ms links still match. */
        size_t max_prev = PEER_ICE_PAIR_TX_HISTORY - 1u;
        for (size_t k = max_prev - 1u; k > 0; --k) {
            memcpy(pair->prev_tx_ids[k], pair->prev_tx_ids[k - 1u],
                   PEER_STUN_TX_ID_BYTES);
        }
        memcpy(pair->prev_tx_ids[0], pair->last_tx_id, PEER_STUN_TX_ID_BYTES);
        if (pair->prev_tx_count < max_prev) {
            pair->prev_tx_count++;
        }
    }
    memcpy(pair->last_tx_id, new_tx_id, PEER_STUN_TX_ID_BYTES);
    pair->has_pending_tx = 1u;
    pair->tx_sent_use_cand = use_cand ? 1u : 0u;
    pair->last_tx_ms = now_ms;
    if (pair->tx_attempts < 255u) {
        pair->tx_attempts++;
    }
    return 0;
}

static void drain_early_hellos_on_nomination(peer_ice_t *ice,
                                             peer_ice_dtls_rx_cb_t on_dtls,
                                             void *cb_ctx)
{
    for (size_t i = 0; i < ice->early_hello_count; ++i) {
        if (peer_addr4_equal(&ice->early_hellos[i].src,
                             &ice->selected_pair.remote_addr)) {
            ice->early_hellos_drained++;
            if (on_dtls != NULL) {
                on_dtls(cb_ctx, ice->early_hellos[i].data, ice->early_hellos[i].len);
            }
        } else {
            ice->early_hellos_dropped++;
        }
    }
    peer_pal_zeroize(ice->early_hellos, sizeof(ice->early_hellos));
    ice->early_hello_count = 0;
}

static void try_complete_nomination(peer_ice_t *ice, peer_ice_pair_t *pair,
                                    uint64_t now_ms,
                                    peer_ice_dtls_rx_cb_t on_dtls,
                                    void *cb_ctx)
{
    if (ice->nominated || pair == NULL) {
        return;
    }
    /*
     * Enforce mutual HMAC verification on full-ICE peers:
     *  - `tx_succeeded`: remote peer signed a STUN Binding Response to our 96-bit
     *    CSPRNG transaction ID using `remote_pwd`.
     *  - `rx_valid_request` (or `remote_ice_lite`): remote peer signed an inbound
     *    STUN Binding Request using `local_upwd`.
     */
    bool mutual_hmac = pair->tx_succeeded &&
                       (pair->rx_valid_request || ice->remote_ice_lite);
    if (!mutual_hmac) {
        return;
    }
    bool nominated_ok = (ice->role == ESP_PEER_ROLE_CONTROLLING)
                            ? (pair->tx_sent_use_cand != 0)
                            : (pair->remote_nominated != 0 || ice->remote_ice_lite != 0);
    if (!nominated_ok) {
        return;
    }
    ice->nominated = 1u;
    ice->selected_pair = *pair;
    ice->last_consent_ok_ms = now_ms;
    ice->next_consent_ms = now_ms + next_consent_interval_ms();
    ice->unanswered_consent_probes = 0;

    char ip_str[16];
    peer_pal_format_ipv4(pair->remote_addr.ip_be, ip_str);
    PEER_LOGI(TAG, "ICE nominated remote %s:%u", ip_str,
              (unsigned)pair->remote_addr.port);

    drain_early_hellos_on_nomination(ice, on_dtls, cb_ctx);
}

static void handle_stun_packet(peer_ice_t *ice, const uint8_t *buf, size_t len,
                               const peer_addr4_t *src, uint64_t now_ms,
                               peer_ice_dtls_rx_cb_t on_dtls, void *cb_ctx)
{
    peer_stun_msg_t msg;
    if (peer_stun_parse(buf, len, &msg) != 0) {
        ice->stun_auth_failures++;
        return;
    }

    if (msg.msg_type == PEER_STUN_BINDING_REQUEST) {
        if (!msg.has_username || !msg.has_integrity) {
            ice->stun_auth_failures++;
            return;
        }
        size_t local_ulen = strlen(ice->local_ufrag);
        if (strncmp(msg.username, ice->local_ufrag, local_ulen) != 0 ||
            msg.username[local_ulen] != ':') {
            ice->stun_auth_failures++;
            return;
        }
        const char *rem_part = msg.username + local_ulen + 1u;
        if (rem_part[0] == '\0') {
            ice->stun_auth_failures++;
            return;
        }
        if (ice->has_remote_creds && strcmp(rem_part, ice->remote_ufrag) != 0) {
            ice->stun_auth_failures++;
            return;
        }
        if (peer_stun_verify(buf, len, &msg, ice->local_upwd) != 0) {
            ice->stun_auth_failures++;
            return;
        }

        /* Role conflict resolution (RFC 8445 §7.3.1.1). */
        if (!ice->keep_role) {
            if (ice->role == ESP_PEER_ROLE_CONTROLLING && msg.has_controlling &&
                ice->tie_breaker < msg.tie_breaker) {
                ice->role = ESP_PEER_ROLE_CONTROLLED;
            } else if (ice->role == ESP_PEER_ROLE_CONTROLLED && msg.has_controlled &&
                       ice->tie_breaker >= msg.tie_breaker) {
                ice->role = ESP_PEER_ROLE_CONTROLLING;
            }
        }

        uint8_t resp[128];
        size_t resp_len = 0;
        if (peer_stun_build_binding_response(resp, sizeof(resp), &resp_len,
                                             msg.tx_id, src, ice->local_upwd) == 0) {
            (void)peer_pal_udp_sendto(&ice->sock, src, resp, resp_len);
        }

        uint32_t rem_prio = msg.has_priority
                                ? msg.priority
                                : calc_local_cand_priority(PEER_ICE_CAND_PRFLX, 0);
        peer_ice_pair_t *pair = upsert_pair(ice, src, rem_prio);
        if (pair != NULL) {
            pair->rx_valid_request = 1u;
            pair->last_rx_ms = now_ms;
            if (msg.has_use_candidate) {
                pair->remote_nominated = 1u;
            }
            /* Trigger immediate outbound check if mutual HMAC is not yet complete. */
            if (!pair->tx_succeeded && ice->has_remote_creds &&
                (!pair->has_pending_tx || now_ms - pair->last_tx_ms >= 25u)) {
                (void)send_pair_binding_check(ice, pair, now_ms);
            }
            try_complete_nomination(ice, pair, now_ms, on_dtls, cb_ctx);
        }

        if (ice->nominated &&
            peer_addr4_equal(src, &ice->selected_pair.remote_addr)) {
            ice->last_consent_ok_ms = now_ms;
            ice->selected_pair.last_rx_ms = now_ms;
        }
        return;
    }

    if (msg.msg_type == PEER_STUN_BINDING_RESPONSE) {
        if (!ice->has_remote_creds || !msg.has_integrity) {
            ice->stun_auth_failures++;
            return;
        }
        /* Match transaction ID against nominated pair or active candidate pairs. */
        if (ice->nominated &&
            peer_addr4_equal(src, &ice->selected_pair.remote_addr) &&
            pair_matches_tx_id(&ice->selected_pair, msg.tx_id)) {
            if (peer_stun_verify(buf, len, &msg, ice->remote_pwd) != 0) {
                ice->stun_auth_failures++;
                return;
            }
            ice->selected_pair.has_pending_tx = 0;
            ice->selected_pair.prev_tx_count = 0;
            ice->selected_pair.last_rx_ms = now_ms;
            ice->last_consent_ok_ms = now_ms;
            ice->unanswered_consent_probes = 0;
            return;
        }

        peer_ice_pair_t *pair = find_pair_by_addr(ice, src);
        if (pair == NULL || !pair_matches_tx_id(pair, msg.tx_id)) {
            ice->stun_auth_failures++;
            return;
        }
        if (peer_stun_verify(buf, len, &msg, ice->remote_pwd) != 0) {
            ice->stun_auth_failures++;
            return;
        }
        pair->has_pending_tx = 0;
        pair->prev_tx_count = 0;
        pair->tx_succeeded = 1u;
        pair->last_rx_ms = now_ms;
        try_complete_nomination(ice, pair, now_ms, on_dtls, cb_ctx);
        return;
    }
}

void peer_ice_process_datagram(peer_ice_t *ice, const uint8_t *buf, size_t len,
                               const peer_addr4_t *src, uint64_t now_ms,
                               peer_ice_dtls_rx_cb_t on_dtls,
                               peer_ice_rtp_rx_cb_t on_rtp,
                               void *cb_ctx)
{
    if (ice == NULL || buf == NULL || len == 0 || len > PEER_MAX_MTU ||
        src == NULL || !src->valid) {
        return;
    }

    peer_rfc7983_kind_t kind = peer_rfc7983_classify(buf[0]);
    if (kind == PEER_PKT_UNKNOWN) {
        ice->dropped_unknown_demux++;
        return;
    }

    if (kind == PEER_PKT_STUN) {
        handle_stun_packet(ice, buf, len, src, now_ms, on_dtls, cb_ctx);
        return;
    }

    if (!ice->nominated) {
        if (kind == PEER_PKT_DTLS && peer_ice_is_EarlyClientHello(buf, len) &&
            ice->early_hello_count < PEER_ICE_MAX_EARLY_HELLOS) {
            /* Deduplicate identical early ClientHello retransmits from the same source. */
            for (size_t i = 0; i < ice->early_hello_count; ++i) {
                if (peer_addr4_equal(&ice->early_hellos[i].src, src) &&
                    ice->early_hellos[i].len == len &&
                    memcmp(ice->early_hellos[i].data, buf, len) == 0) {
                    return;
                }
            }
            peer_early_hello_t *slot = &ice->early_hellos[ice->early_hello_count++];
            slot->src = *src;
            slot->len = len;
            memcpy(slot->data, buf, len);
            ice->early_hellos_buffered++;
            return;
        }
        ice->dropped_pre_nomination++;
        return;
    }

    if (!peer_addr4_equal(src, &ice->selected_pair.remote_addr)) {
        ice->dropped_pre_nomination++;
        return;
    }

    if (kind == PEER_PKT_DTLS) {
        if (on_dtls != NULL) {
            on_dtls(cb_ctx, buf, len);
        }
    } else if (kind == PEER_PKT_RTP) {
        if (on_rtp != NULL) {
            on_rtp(cb_ctx, buf, len);
        }
    }
}

int peer_ice_step(peer_ice_t *ice, uint32_t wait_timeout_ms,
                  peer_ice_dtls_rx_cb_t on_dtls,
                  peer_ice_rtp_rx_cb_t on_rtp,
                  void *cb_ctx)
{
    if (ice == NULL || ice->sock.fd < 0) {
        return -1;
    }

    uint64_t now = peer_pal_time_ms();
    if (!ice->nominated && ice->has_remote_creds && ice->pair_count > 0 &&
        now >= ice->next_check_ms) {
        for (size_t i = 0; i < ice->pair_count; ++i) {
            peer_ice_pair_t *p = &ice->pairs[i];
            uint32_t interval_ms = pair_retry_interval_ms(p->tx_attempts);
            if (p->tx_attempts < 24u &&
                (p->last_tx_ms == 0 || now - p->last_tx_ms >= interval_ms)) {
                (void)send_pair_binding_check(ice, p, now);
            }
        }
        ice->next_check_ms = now + 25u;
    }

    if (ice->nominated && !ice->consent_failed) {
        if (now - ice->last_consent_ok_ms >= PEER_ICE_CONSENT_EXPIRY_MS) {
            ice->consent_failed = 1u;
            return -1;
        }
        if (now >= ice->next_consent_ms) {
            if (ice->selected_pair.has_pending_tx) {
                ice->unanswered_consent_probes++;
                if (ice->unanswered_consent_probes >= ice->alive_binding_retries &&
                    now - ice->last_consent_ok_ms >= 15000u) {
                    ice->consent_failed = 1u;
                    return -1;
                }
            }
            (void)send_pair_binding_check(ice, &ice->selected_pair, now);
            ice->next_consent_ms = now + next_consent_interval_ms();
        }
    }

    if (wait_timeout_ms > 0) {
        (void)peer_pal_udp_wait_readable(&ice->sock, wait_timeout_ms);
    }

    for (size_t burst = 0; burst < 32u; ++burst) {
        peer_addr4_t src;
        int n = peer_pal_udp_recvfrom(&ice->sock, ice->rx_buf,
                                      sizeof(ice->rx_buf), &src);
        if (n <= 0) {
            break;
        }
        now = peer_pal_time_ms();
        peer_ice_process_datagram(ice, ice->rx_buf, (size_t)n, &src, now,
                                  on_dtls, on_rtp, cb_ctx);
    }
    return ice->consent_failed ? -1 : 0;
}

int peer_ice_send_nominated(peer_ice_t *ice, const uint8_t *data, size_t len)
{
    if (ice == NULL || !ice->nominated || ice->consent_failed ||
        ice->sock.fd < 0 || data == NULL || len == 0 || len > PEER_MAX_MTU) {
        return -1;
    }
    return peer_pal_udp_sendto(&ice->sock, &ice->selected_pair.remote_addr,
                               data, len);
}
