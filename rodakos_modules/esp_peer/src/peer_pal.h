/*
 * SPDX-FileCopyrightText: 2026 RodakOS Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#else
#include <pthread.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define PEER_MAX_MTU 1536u

typedef struct {
    uint32_t ip_be; /* IPv4 address in network byte order */
    uint16_t port;  /* UDP port in host byte order */
    uint8_t  valid;
} peer_addr4_t;

typedef struct {
    int      fd;
    uint32_t bound_ip_be;
    uint16_t bound_port;
    int      last_errno;
    uint32_t send_errors;
} peer_pal_udp_t;

/*
 * Dedicated owner-loop wakeup primitive.
 * On ESP-IDF FreeRTOS this uses an isolated binary semaphore and NEVER touches
 * FreeRTOS Task Notification Slot 0 (which ESP-IDF pthread_join reserves).
 * On POSIX hosts this uses a CLOCK_MONOTONIC condition variable.
 */
typedef struct {
#ifdef ESP_PLATFORM
    SemaphoreHandle_t sem;
#else
    pthread_mutex_t mutex;
    pthread_cond_t  cond;
    int             signaled;
    int             initialized;
#endif
} peer_pal_wakeup_t;

void *peer_pal_malloc(size_t size);
void *peer_pal_calloc(size_t nmemb, size_t size);
void *peer_pal_realloc(void *ptr, size_t size);
void  peer_pal_free(void *ptr);
void  peer_pal_zeroize(void *ptr, size_t size);

uint64_t peer_pal_time_ms(void);
int      peer_pal_random_bytes(uint8_t *out, size_t len);
int      peer_pal_random_alnum(char *out, size_t len);
bool     peer_pal_ct_equal(const void *a, const void *b, size_t len);
bool     peer_utf8_valid(const uint8_t *data, size_t len);

int  peer_pal_wakeup_init(peer_pal_wakeup_t *w);
void peer_pal_wakeup_deinit(peer_pal_wakeup_t *w);
void peer_pal_wakeup_signal(peer_pal_wakeup_t *w);
int  peer_pal_wakeup_wait(peer_pal_wakeup_t *w, uint32_t timeout_ms);

int    peer_pal_udp_open(peer_pal_udp_t *sock, uint32_t bind_ip_be, uint16_t bind_port);
void   peer_pal_udp_close(peer_pal_udp_t *sock);
int    peer_pal_udp_sendto(peer_pal_udp_t *sock, const peer_addr4_t *dst,
                           const uint8_t *data, size_t len);
int    peer_pal_udp_recvfrom(peer_pal_udp_t *sock, uint8_t *buf, size_t cap,
                             peer_addr4_t *src);
int    peer_pal_udp_wait_readable(const peer_pal_udp_t *sock, uint32_t timeout_ms);

void   peer_pal_set_local_ipv4_override(const char *ipv4_dotted);
size_t peer_pal_get_local_ipv4s(uint32_t *out_ips_be, size_t max_ips);
bool   peer_pal_parse_ipv4(const char *text, uint32_t *out_ip_be);
void   peer_pal_format_ipv4(uint32_t ip_be, char out[16]);
int    peer_pal_resolve_ipv4(const char *hostname, uint32_t *out_ip_be);

static inline bool peer_addr4_equal(const peer_addr4_t *a, const peer_addr4_t *b)
{
    return a != NULL && b != NULL && a->valid && b->valid &&
           a->ip_be == b->ip_be && a->port == b->port;
}

static inline uint16_t peer_u16_be(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t peer_u32_be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void peer_put16_be(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)((v >> 8) & 0xffu);
    p[1] = (uint8_t)(v & 0xffu);
}

static inline void peer_put32_be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xffu);
    p[1] = (uint8_t)((v >> 16) & 0xffu);
    p[2] = (uint8_t)((v >> 8) & 0xffu);
    p[3] = (uint8_t)(v & 0xffu);
}

#ifdef ESP_PLATFORM
#define PEER_LOGI(tag, fmt, ...) ESP_LOGI(tag, fmt, ##__VA_ARGS__)
#define PEER_LOGW(tag, fmt, ...) ESP_LOGW(tag, fmt, ##__VA_ARGS__)
#define PEER_LOGE(tag, fmt, ...) ESP_LOGE(tag, fmt, ##__VA_ARGS__)
#define PEER_LOGD(tag, fmt, ...) ESP_LOGD(tag, fmt, ##__VA_ARGS__)
#else
void peer_pal_host_log(int level, const char *tag, const char *fmt, ...);
#define PEER_LOGE(tag, fmt, ...) peer_pal_host_log(0, tag, fmt, ##__VA_ARGS__)
#define PEER_LOGW(tag, fmt, ...) peer_pal_host_log(1, tag, fmt, ##__VA_ARGS__)
#define PEER_LOGI(tag, fmt, ...) peer_pal_host_log(2, tag, fmt, ##__VA_ARGS__)
#define PEER_LOGD(tag, fmt, ...) peer_pal_host_log(3, tag, fmt, ##__VA_ARGS__)
#endif

#ifdef __cplusplus
}
#endif
