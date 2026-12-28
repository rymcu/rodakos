/*
 * SPDX-FileCopyrightText: 2026 RodakOS Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "peer_sdp.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    char             ufrag[257];
    char             pwd[257];
    char             fingerprint[PEER_SDP_FINGERPRINT_CHARS + 1u];
    peer_sdp_setup_t setup;
    uint8_t          fingerprint_seen;
} sdp_scope_t;

static int ascii_strcasecmp(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) {
            return ca - cb;
        }
        ++a;
        ++b;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

static bool is_sdp_token(const char *s)
{
    if (s == NULL || *s == '\0') {
        return false;
    }
    for (; *s != '\0'; ++s) {
        unsigned char c = (unsigned char)*s;
        bool ok = (c == '!' || (c >= '#' && c <= '\'') || c == '*' || c == '+' ||
                   c == '-' || c == '.' || (c >= '0' && c <= '9') ||
                   (c >= 'A' && c <= 'Z') || (c >= '^' && c <= '~'));
        if (!ok) {
            return false;
        }
    }
    return true;
}

static bool is_ice_char_string(const char *s, size_t min_len, size_t max_len)
{
    if (s == NULL) {
        return false;
    }
    size_t n = strlen(s);
    if (n < min_len || n > max_len) {
        return false;
    }
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '+' || c == '/' || c == '-' || c == '_')) {
            return false;
        }
    }
    return true;
}

static bool parse_u32_strict(const char *s, uint32_t max_val, uint32_t *out)
{
    if (s == NULL || *s == '\0' || out == NULL) {
        return false;
    }
    uint32_t v = 0;
    for (; *s != '\0'; ++s) {
        if (*s < '0' || *s > '9') {
            return false;
        }
        uint32_t d = (uint32_t)(*s - '0');
        if (v > (max_val - d) / 10u) {
            return false;
        }
        v = v * 10u + d;
    }
    *out = v;
    return true;
}

static bool is_valid_hostname_syntax(const char *s)
{
    if (s == NULL || *s == '\0') {
        return false;
    }
    size_t len = strlen(s);
    if (len > 253u || s[0] == '.' || s[0] == '-' || s[len - 1] == '-') {
        return false;
    }
    size_t label_len = 0;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c == '.') {
            if (label_len == 0 || label_len > 63u || s[i - 1] == '-') {
                return false;
            }
            label_len = 0;
        } else if (isalnum(c) || c == '-') {
            if (label_len == 0 && c == '-') {
                return false;
            }
            ++label_len;
        } else {
            return false;
        }
    }
    return label_len > 0 && label_len <= 63u;
}

static bool is_valid_ipv6_syntax(const char *s)
{
    if (s == NULL || strchr(s, ':') == NULL) {
        return false;
    }
    for (const char *p = s; *p != '\0'; ++p) {
        unsigned char c = (unsigned char)*p;
        if (!(isxdigit(c) || c == ':' || c == '.')) {
            return false;
        }
    }
    return true;
}

static size_t split_spaces(char *buf, char **tokens, size_t max_tokens)
{
    size_t count = 0;
    char *p = buf;
    while (*p != '\0') {
        while (*p == ' ') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        if (count >= max_tokens) {
            return count + 1u;
        }
        tokens[count++] = p;
        while (*p != '\0' && *p != ' ') {
            ++p;
        }
        if (*p == ' ') {
            *p++ = '\0';
        }
    }
    return count;
}

int peer_sdp_parse_candidate(const char *line, size_t len, peer_ice_candidate_t *out)
{
    if (line == NULL || out == NULL) {
        return -1;
    }
    /* Trim trailing CR/LF whitespace. */
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n')) {
        --len;
    }
    if (len == 0) {
        return 1; /* Empty trickle end-of-candidates marker. */
    }
    if (len > PEER_SDP_MAX_LINE || memchr(line, 0, len) != NULL ||
        !peer_utf8_valid((const uint8_t *)line, len)) {
        return -1;
    }

    char small_copy[256];
    char *heap_copy = NULL;
    char *copy = small_copy;
    if (len >= sizeof(small_copy)) {
        heap_copy = (char *)peer_pal_malloc(len + 1u);
        if (heap_copy == NULL) {
            return -1;
        }
        copy = heap_copy;
    }
    memcpy(copy, line, len);
    copy[len] = '\0';

    int rc = -1;
    if (strcmp(copy, "a=end-of-candidates") == 0 ||
        strcmp(copy, "end-of-candidates") == 0) {
        rc = 1;
        goto cleanup;
    }

    char *body = copy;
    if (strncmp(body, "a=candidate:", 12) == 0) {
        body += 12;
    } else if (strncmp(body, "candidate:", 10) == 0) {
        body += 10;
    } else {
        goto cleanup;
    }

    char *tok[32];
    size_t ntok = split_spaces(body, tok, 32);
    /* RFC 8839 §5.1: <foundation> <component-id> <transport> <priority> <addr> <port> typ <cand-type> ... */
    if (ntok < 8 || ntok > 32) {
        goto cleanup;
    }
    if (!is_ice_char_string(tok[0], 1, 32)) {
        goto cleanup;
    }
    uint32_t component = 0;
    uint32_t priority = 0;
    uint32_t port = 0;
    if (!parse_u32_strict(tok[1], 256u, &component) || component == 0 ||
        !is_sdp_token(tok[2]) ||
        !parse_u32_strict(tok[3], UINT32_MAX, &priority) || priority == 0 ||
        !parse_u32_strict(tok[5], 65535u, &port) || port == 0 ||
        strcmp(tok[6], "typ") != 0) {
        goto cleanup;
    }

    peer_ice_cand_type_t ctype = PEER_ICE_CAND_HOST;
    if (strcmp(tok[7], "host") == 0) {
        ctype = PEER_ICE_CAND_HOST;
    } else if (strcmp(tok[7], "srflx") == 0) {
        ctype = PEER_ICE_CAND_SRFLX;
    } else if (strcmp(tok[7], "prflx") == 0) {
        ctype = PEER_ICE_CAND_PRFLX;
    } else if (strcmp(tok[7], "relay") == 0) {
        ctype = PEER_ICE_CAND_RELAY;
    } else {
        goto cleanup;
    }

    /* Extension attributes come in key/value pairs. */
    if (((ntok - 8u) & 1u) != 0) {
        goto cleanup;
    }

    if (component != 1u) {
        rc = 1;
        goto cleanup;
    }
    if (ascii_strcasecmp(tok[2], "udp") != 0) {
        rc = 1; /* Skip TCP/unsupported transports cleanly. */
        goto cleanup;
    }

    uint32_t ip_be = 0;
    if (!peer_pal_parse_ipv4(tok[4], &ip_be)) {
        if (is_valid_ipv6_syntax(tok[4]) || is_valid_hostname_syntax(tok[4])) {
            rc = 1; /* Skip IPv6 or mDNS .local without DNS lookup. */
        }
        goto cleanup;
    }

    uint32_t ip_host = peer_u32_be((const uint8_t *)&ip_be);
    /* Reject 0.0.0.0/8, broadcast, and multicast (>= 224.0.0.0). */
    if ((ip_host >> 24) == 0u || (ip_host >> 28) >= 0xEu) {
        rc = 1;
        goto cleanup;
    }

    memset(out, 0, sizeof(*out));
    out->addr.ip_be = ip_be;
    out->addr.port = (uint16_t)port;
    out->addr.valid = 1;
    out->priority = priority;
    out->type = ctype;
    rc = 0;

cleanup:
    if (heap_copy != NULL) {
        peer_pal_free(heap_copy);
    }
    return rc;
}

static int parse_fingerprint_attr(sdp_scope_t *scope, char *val)
{
    char *tok[3];
    size_t n = split_spaces(val, tok, 3);
    if (n != 2 || !is_sdp_token(tok[0])) {
        return -1;
    }
    size_t flen = strlen(tok[1]);
    if (flen < 2 || ((flen + 1u) % 3u) != 0) {
        return -1;
    }
    for (size_t i = 0; i < flen; ++i) {
        if ((i % 3u) == 2u) {
            if (tok[1][i] != ':') {
                return -1;
            }
        } else if (!isxdigit((unsigned char)tok[1][i])) {
            return -1;
        }
    }
    scope->fingerprint_seen = 1;
    if (ascii_strcasecmp(tok[0], "sha-256") != 0) {
        return 0;
    }
    if (flen != PEER_SDP_FINGERPRINT_CHARS) {
        return -1;
    }
    char canon[PEER_SDP_FINGERPRINT_CHARS + 1u];
    for (size_t i = 0; i < PEER_SDP_FINGERPRINT_CHARS; ++i) {
        canon[i] = (char)toupper((unsigned char)tok[1][i]);
    }
    canon[PEER_SDP_FINGERPRINT_CHARS] = '\0';
    if (scope->fingerprint[0] != '\0' && strcmp(scope->fingerprint, canon) != 0) {
        return -1;
    }
    memcpy(scope->fingerprint, canon, sizeof(canon));
    return 0;
}

typedef struct {
    sdp_scope_t session_scope;
    sdp_scope_t app_scope;
    char        bundle_line[128];
    char        line[PEER_SDP_MAX_LINE + 1u];
    char        fp_copy[PEER_SDP_MAX_LINE + 1u];
} sdp_parse_scratch_t;

int peer_sdp_parse(const char *sdp, size_t len, peer_sdp_desc_t *out)
{
    if (sdp == NULL || out == NULL || len < 5u || len >= PEER_SDP_MAX_BYTES ||
        memchr(sdp, 0, len) != NULL) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->max_message_size = PEER_DCEP_MAX_MESSAGE_BYTES;

    sdp_parse_scratch_t *sc =
        (sdp_parse_scratch_t *)peer_pal_calloc(1u, sizeof(sdp_parse_scratch_t));
    if (sc == NULL) {
        return -1;
    }

    int rc = -1;
    int header_stage = 0;
    int current_section = 0; /* 0 = session, 1 = application, 2 = other media */
    bool sctp_port_seen = false;
    bool max_msg_seen = false;
    bool bundle_seen = false;

    size_t pos = 0;
    while (pos < len) {
        size_t line_start = pos;
        const char *nl = (const char *)memchr(sdp + pos, '\n', len - pos);
        size_t line_len = (nl != NULL) ? (size_t)(nl - (sdp + pos)) : (len - pos);
        pos = (nl != NULL) ? (pos + line_len + 1u) : len;
        if (line_len > 0 && sdp[line_start + line_len - 1u] == '\r') {
            --line_len;
        }

        if (line_len == 0) {
            continue;
        }
        if (line_len < 2u || line_len > PEER_SDP_MAX_LINE) {
            goto cleanup;
        }

        const char *raw_line = sdp + line_start;
        if (!peer_utf8_valid((const uint8_t *)raw_line, line_len)) {
            goto cleanup;
        }
        for (size_t i = 0; i < line_len; ++i) {
            unsigned char ch = (unsigned char)raw_line[i];
            if (ch < 32u || ch == 127u) {
                goto cleanup;
            }
        }
        memcpy(sc->line, raw_line, line_len);
        sc->line[line_len] = '\0';

        if (sc->line[1] != '=' || strchr("vosiuepcbtrzkam", sc->line[0]) == NULL) {
            goto cleanup;
        }

        if (sc->line[0] == 'v') {
            if (header_stage != 0 || strcmp(sc->line, "v=0") != 0) {
                goto cleanup;
            }
            header_stage = 1;
            continue;
        }
        if (sc->line[0] == 'o') {
            if (header_stage != 1 || current_section != 0) {
                goto cleanup;
            }
            header_stage = 2;
            continue;
        }
        if (sc->line[0] == 's') {
            if (header_stage != 2 || current_section != 0) {
                goto cleanup;
            }
            header_stage = 3;
            continue;
        }
        if (header_stage < 3) {
            goto cleanup;
        }
        if (sc->line[0] == 't') {
            if (current_section != 0) {
                goto cleanup;
            }
            header_stage = 4;
            continue;
        }

        if (sc->line[0] == 'm') {
            if (header_stage < 4) {
                goto cleanup;
            }
            char *tok[8];
            size_t ntok = split_spaces(sc->line + 2, tok, 8);
            if (ntok < 4) {
                goto cleanup;
            }
            uint32_t mport = 0;
            if (!parse_u32_strict(tok[1], 65535u, &mport)) {
                goto cleanup;
            }
            if (strcmp(tok[0], "application") == 0) {
                if (out->has_application || mport == 0) {
                    goto cleanup;
                }
                if (strcmp(tok[2], "UDP/DTLS/SCTP") == 0 &&
                    strcmp(tok[3], "webrtc-datachannel") == 0) {
                    out->has_application = 1;
                    current_section = 1;
                } else if (strcmp(tok[2], "DTLS/SCTP") == 0) {
                    uint32_t legacy_port = 0;
                    if (!parse_u32_strict(tok[3], 65535u, &legacy_port) || legacy_port == 0) {
                        goto cleanup;
                    }
                    out->has_application = 1;
                    out->sctp_port = (uint16_t)legacy_port;
                    sctp_port_seen = true;
                    current_section = 1;
                } else {
                    goto cleanup;
                }
            } else {
                current_section = 2;
            }
            continue;
        }

        if (sc->line[0] != 'a') {
            continue;
        }

        sdp_scope_t *scope = (current_section == 0) ? &sc->session_scope
                           : (current_section == 1) ? &sc->app_scope
                                                    : NULL;
        const char *attr = sc->line + 2;
        if (strcmp(attr, "ice-mismatch") == 0) {
            goto cleanup;
        }
        if (strcmp(attr, "ice-lite") == 0) {
            out->ice_lite = 1;
            continue;
        }
        if (strncmp(attr, "group:BUNDLE", 12) == 0 &&
            (attr[12] == '\0' || attr[12] == ' ')) {
            if (current_section != 0 || bundle_seen) {
                goto cleanup;
            }
            bundle_seen = true;
            if (attr[12] == ' ') {
                size_t blen = strlen(attr + 13);
                if (blen >= sizeof(sc->bundle_line)) {
                    goto cleanup;
                }
                memcpy(sc->bundle_line, attr + 13, blen + 1u);
            }
            continue;
        }

        if (scope == NULL) {
            continue;
        }

        if (strncmp(attr, "ice-ufrag:", 10) == 0) {
            const char *v = attr + 10;
            if (!is_ice_char_string(v, 4, 256) ||
                (scope->ufrag[0] != '\0' && strcmp(scope->ufrag, v) != 0)) {
                goto cleanup;
            }
            strcpy(scope->ufrag, v);
        } else if (strncmp(attr, "ice-pwd:", 8) == 0) {
            const char *v = attr + 8;
            if (!is_ice_char_string(v, 22, 256) ||
                (scope->pwd[0] != '\0' && strcmp(scope->pwd, v) != 0)) {
                goto cleanup;
            }
            strcpy(scope->pwd, v);
        } else if (strncmp(attr, "fingerprint:", 12) == 0) {
            strcpy(sc->fp_copy, attr + 12);
            if (parse_fingerprint_attr(scope, sc->fp_copy) != 0) {
                goto cleanup;
            }
        } else if (strncmp(attr, "setup:", 6) == 0) {
            const char *v = attr + 6;
            peer_sdp_setup_t st = PEER_SDP_SETUP_NONE;
            if (strcmp(v, "active") == 0) {
                st = PEER_SDP_SETUP_ACTIVE;
            } else if (strcmp(v, "passive") == 0) {
                st = PEER_SDP_SETUP_PASSIVE;
            } else if (strcmp(v, "actpass") == 0) {
                st = PEER_SDP_SETUP_ACTPASS;
            } else {
                goto cleanup;
            }
            if (scope->setup != PEER_SDP_SETUP_NONE && scope->setup != st) {
                goto cleanup;
            }
            scope->setup = st;
        } else if (current_section == 1 && strncmp(attr, "mid:", 4) == 0) {
            const char *v = attr + 4;
            if (out->mid[0] != '\0' || !is_sdp_token(v) || strlen(v) >= sizeof(out->mid)) {
                goto cleanup;
            }
            strcpy(out->mid, v);
        } else if (current_section == 1 && strncmp(attr, "sctp-port:", 10) == 0) {
            uint32_t sp = 0;
            if (sctp_port_seen || !parse_u32_strict(attr + 10, 65535u, &sp) || sp == 0) {
                goto cleanup;
            }
            out->sctp_port = (uint16_t)sp;
            sctp_port_seen = true;
        } else if (current_section == 1 && strncmp(attr, "max-message-size:", 17) == 0) {
            uint32_t mm = 0;
            if (max_msg_seen || !parse_u32_strict(attr + 17, UINT32_MAX, &mm)) {
                goto cleanup;
            }
            max_msg_seen = true;
            if (mm > 0 && mm < PEER_DCEP_MAX_MESSAGE_BYTES) {
                out->max_message_size = mm;
            }
        } else if (current_section == 1 && strncmp(attr, "candidate:", 10) == 0) {
            peer_ice_candidate_t cand;
            int crc = peer_sdp_parse_candidate(sc->line, strlen(sc->line), &cand);
            if (crc < 0) {
                goto cleanup;
            }
            if (crc == 0) {
                bool dup = false;
                for (size_t i = 0; i < out->candidate_count; ++i) {
                    if (peer_addr4_equal(&out->candidates[i].addr, &cand.addr)) {
                        dup = true;
                        break;
                    }
                }
                if (!dup && out->candidate_count < PEER_SDP_MAX_CANDIDATES) {
                    out->candidates[out->candidate_count++] = cand;
                }
            }
        }
    }

    if (header_stage < 4 || !out->has_application) {
        goto cleanup;
    }
    if (!sctp_port_seen) {
        out->sctp_port = 5000u;
    }

    const char *ufrag = sc->app_scope.ufrag[0] ? sc->app_scope.ufrag : sc->session_scope.ufrag;
    const char *pwd = sc->app_scope.pwd[0] ? sc->app_scope.pwd : sc->session_scope.pwd;
    /* RFC 8122: media-level fingerprint attributes override the entire session fingerprint set. */
    const char *fp = sc->app_scope.fingerprint_seen ? sc->app_scope.fingerprint
                                                    : sc->session_scope.fingerprint;
    peer_sdp_setup_t setup = (sc->app_scope.setup != PEER_SDP_SETUP_NONE)
                                 ? sc->app_scope.setup
                                 : sc->session_scope.setup;

    if (ufrag[0] == '\0' || pwd[0] == '\0' || fp[0] == '\0' ||
        setup == PEER_SDP_SETUP_NONE) {
        goto cleanup;
    }
    if (out->mid[0] == '\0') {
        strcpy(out->mid, "0");
    }
    if (bundle_seen && sc->bundle_line[0] != '\0') {
        char *mids[16];
        size_t nmids = split_spaces(sc->bundle_line, mids, 16);
        bool mid_in_bundle = false;
        for (size_t i = 0; i < nmids && i < 16u; ++i) {
            if (strcmp(mids[i], out->mid) == 0) {
                mid_in_bundle = true;
                break;
            }
        }
        if (!mid_in_bundle) {
            goto cleanup;
        }
    }

    strcpy(out->ufrag, ufrag);
    strcpy(out->pwd, pwd);
    strcpy(out->fingerprint, fp);
    out->setup = setup;
    rc = 0;

cleanup:
    peer_pal_zeroize(sc, sizeof(*sc));
    peer_pal_free(sc);
    return rc;
}

static int sdp_appendf(char *out, size_t cap, size_t *used, const char *fmt, ...)
{
    if (*used >= cap) {
        return -1;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + *used, cap - *used, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - *used) {
        out[0] = '\0';
        return -1;
    }
    *used += (size_t)n;
    return 0;
}

int peer_sdp_build(char *out, size_t cap, size_t *out_len,
                   const char *ufrag, const char *pwd,
                   const char *fingerprint,
                   peer_sdp_setup_t setup,
                   const char *mid,
                   uint16_t sctp_port,
                   const peer_ice_candidate_t *local_cands,
                   size_t local_cand_count)
{
    if (out == NULL || cap == 0 || ufrag == NULL || pwd == NULL ||
        fingerprint == NULL || strlen(fingerprint) != PEER_SDP_FINGERPRINT_CHARS ||
        setup == PEER_SDP_SETUP_NONE) {
        return -1;
    }
    const char *setup_str = (setup == PEER_SDP_SETUP_ACTIVE)  ? "active"
                          : (setup == PEER_SDP_SETUP_PASSIVE) ? "passive"
                                                              : "actpass";
    const char *use_mid = (mid != NULL && mid[0] != '\0') ? mid : "0";
    uint16_t use_port = (sctp_port != 0) ? sctp_port : 5000u;

    uint8_t sess_rand[8];
    if (peer_pal_random_bytes(sess_rand, sizeof(sess_rand)) != 0) {
        return -1;
    }
    uint64_t sess_id = (((uint64_t)peer_u32_be(sess_rand) << 32) |
                        (uint64_t)peer_u32_be(sess_rand + 4u)) &
                       0x7FFFFFFFFFFFFFFFULL;
    if (sess_id == 0) {
        sess_id = 1u;
    }

    size_t used = 0;
    out[0] = '\0';
    if (sdp_appendf(out, cap, &used,
                    "v=0\r\n"
                    "o=- %" PRIu64 " 2 IN IP4 127.0.0.1\r\n"
                    "s=-\r\n"
                    "t=0 0\r\n"
                    "a=group:BUNDLE %s\r\n"
                    "a=msid-semantic: WMS\r\n"
                    "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n"
                    "c=IN IP4 0.0.0.0\r\n"
                    "a=ice-ufrag:%s\r\n"
                    "a=ice-pwd:%s\r\n"
                    "a=ice-options:trickle\r\n"
                    "a=fingerprint:sha-256 %s\r\n"
                    "a=setup:%s\r\n"
                    "a=mid:%s\r\n"
                    "a=sctp-port:%u\r\n"
                    "a=max-message-size:%u\r\n",
                    sess_id, use_mid, ufrag, pwd, fingerprint, setup_str,
                    use_mid, (unsigned)use_port,
                    (unsigned)PEER_DCEP_MAX_MESSAGE_BYTES) != 0) {
        return -1;
    }

    char rel_ip_str[16] = "0.0.0.0";
    uint16_t rel_port = 0u;
    for (size_t i = 0; i < local_cand_count; ++i) {
        if (local_cands[i].addr.valid &&
            local_cands[i].type == PEER_ICE_CAND_HOST) {
            peer_pal_format_ipv4(local_cands[i].addr.ip_be, rel_ip_str);
            rel_port = local_cands[i].addr.port;
            break;
        }
    }

    for (size_t i = 0; i < local_cand_count; ++i) {
        if (!local_cands[i].addr.valid) {
            continue;
        }
        char ip_str[16];
        peer_pal_format_ipv4(local_cands[i].addr.ip_be, ip_str);
        if (local_cands[i].type == PEER_ICE_CAND_HOST) {
            if (sdp_appendf(out, cap, &used,
                            "a=candidate:%u 1 udp %u %s %u typ host\r\n",
                            (unsigned)(i + 1u),
                            (unsigned)local_cands[i].priority,
                            ip_str,
                            (unsigned)local_cands[i].addr.port) != 0) {
                return -1;
            }
        } else {
            const char *typ = (local_cands[i].type == PEER_ICE_CAND_SRFLX) ? "srflx"
                            : (local_cands[i].type == PEER_ICE_CAND_PRFLX) ? "prflx"
                                                                           : "relay";
            /* RFC 8839 §5.1: non-host candidates MUST carry raddr and rport. */
            if (sdp_appendf(out, cap, &used,
                            "a=candidate:%u 1 udp %u %s %u typ %s raddr %s rport %u\r\n",
                            (unsigned)(i + 1u),
                            (unsigned)local_cands[i].priority,
                            ip_str,
                            (unsigned)local_cands[i].addr.port,
                            typ,
                            rel_ip_str,
                            (unsigned)rel_port) != 0) {
                return -1;
            }
        }
    }
    if (sdp_appendf(out, cap, &used, "a=end-of-candidates\r\n") != 0) {
        return -1;
    }
    if (out_len != NULL) {
        *out_len = used;
    }
    return 0;
}
