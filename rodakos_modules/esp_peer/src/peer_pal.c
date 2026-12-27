/*
 * SPDX-FileCopyrightText: 2026 RodakOS Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef ESP_PLATFORM
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#endif

#include "peer_pal.h"

#include <errno.h>
#include <mbedtls/platform_util.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "sdkconfig.h"
#include <fcntl.h>
#include <sys/select.h>
#include <unistd.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/random.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#endif

static uint32_t g_override_ipv4_be = 0;
static int      g_has_override_ipv4 = 0;

void *peer_pal_malloc(size_t size)
{
    if (size == 0) {
        return NULL;
    }
#ifdef ESP_PLATFORM
#if defined(CONFIG_SPIRAM) && CONFIG_SPIRAM
    void *p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p != NULL) {
        return p;
    }
#endif
    return heap_caps_malloc(size, MALLOC_CAP_DEFAULT | MALLOC_CAP_8BIT);
#else
    return malloc(size);
#endif
}

void *peer_pal_calloc(size_t nmemb, size_t size)
{
    if (nmemb == 0 || size == 0) {
        return NULL;
    }
#ifdef ESP_PLATFORM
#if defined(CONFIG_SPIRAM) && CONFIG_SPIRAM
    void *p = heap_caps_calloc(nmemb, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p != NULL) {
        return p;
    }
#endif
    return heap_caps_calloc(nmemb, size, MALLOC_CAP_DEFAULT | MALLOC_CAP_8BIT);
#else
    return calloc(nmemb, size);
#endif
}

void *peer_pal_realloc(void *ptr, size_t size)
{
    if (size == 0) {
        peer_pal_free(ptr);
        return NULL;
    }
#ifdef ESP_PLATFORM
#if defined(CONFIG_SPIRAM) && CONFIG_SPIRAM
    void *p = heap_caps_realloc(ptr, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p != NULL) {
        return p;
    }
#endif
    return heap_caps_realloc(ptr, size, MALLOC_CAP_DEFAULT | MALLOC_CAP_8BIT);
#else
    return realloc(ptr, size);
#endif
}

void peer_pal_free(void *ptr)
{
    if (ptr == NULL) {
        return;
    }
#ifdef ESP_PLATFORM
    heap_caps_free(ptr);
#else
    free(ptr);
#endif
}

void peer_pal_zeroize(void *ptr, size_t size)
{
    if (ptr != NULL && size > 0) {
        mbedtls_platform_zeroize(ptr, size);
    }
}

uint64_t peer_pal_time_ms(void)
{
#ifdef ESP_PLATFORM
    int64_t us = esp_timer_get_time();
    return us > 0 ? (uint64_t)(us / 1000) : 0u;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0u;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
#endif
}

int peer_pal_random_bytes(uint8_t *out, size_t len)
{
    if (out == NULL && len > 0) {
        return -1;
    }
    if (len == 0) {
        return 0;
    }
#ifdef ESP_PLATFORM
    esp_fill_random(out, len);
    return 0;
#else
    size_t offset = 0;
    while (offset < len) {
        ssize_t r = getrandom(out + offset, len - offset, 0);
        if (r > 0) {
            offset += (size_t)r;
            continue;
        }
        if (r < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
    if (offset == len) {
        return 0;
    }
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    while (offset < len) {
        ssize_t r = read(fd, out + offset, len - offset);
        if (r > 0) {
            offset += (size_t)r;
        } else if (r < 0 && errno == EINTR) {
            continue;
        } else {
            close(fd);
            return -1;
        }
    }
    close(fd);
    return 0;
#endif
}

int peer_pal_random_alnum(char *out, size_t len)
{
    static const char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    if (out == NULL) {
        return -1;
    }
    /* Rejection limit: 248 is the largest multiple of 62 <= 256. */
    size_t pos = 0;
    uint8_t batch[64];
    while (pos < len) {
        if (peer_pal_random_bytes(batch, sizeof(batch)) != 0) {
            peer_pal_zeroize(batch, sizeof(batch));
            out[0] = '\0';
            return -1;
        }
        for (size_t i = 0; i < sizeof(batch) && pos < len; ++i) {
            if (batch[i] < 248u) {
                out[pos++] = kAlphabet[batch[i] % 62u];
            }
        }
    }
    peer_pal_zeroize(batch, sizeof(batch));
    out[len] = '\0';
    return 0;
}

bool peer_pal_ct_equal(const void *a, const void *b, size_t len)
{
    if (a == NULL || b == NULL) {
        return false;
    }
    const volatile uint8_t *pa = (const volatile uint8_t *)a;
    const volatile uint8_t *pb = (const volatile uint8_t *)b;
    uint8_t diff = 0;
    for (size_t i = 0; i < len; ++i) {
        diff |= (uint8_t)(pa[i] ^ pb[i]);
    }
    return diff == 0;
}

bool peer_utf8_valid(const uint8_t *data, size_t len)
{
    if (data == NULL && len > 0) {
        return false;
    }
    size_t i = 0;
    while (i < len) {
        uint8_t b0 = data[i];
        if (b0 < 0x80u) {
            ++i;
            continue;
        }
        if (b0 >= 0xC2u && b0 <= 0xDFu) {
            if (i + 1 >= len || (data[i + 1] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 2;
            continue;
        }
        if (b0 >= 0xE0u && b0 <= 0xEFu) {
            if (i + 2 >= len) {
                return false;
            }
            uint8_t b1 = data[i + 1];
            uint8_t b2 = data[i + 2];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) {
                return false;
            }
            if ((b0 == 0xE0u && b1 < 0xA0u) || (b0 == 0xEDu && b1 >= 0xA0u)) {
                return false;
            }
            i += 3;
            continue;
        }
        if (b0 >= 0xF0u && b0 <= 0xF4u) {
            if (i + 3 >= len) {
                return false;
            }
            uint8_t b1 = data[i + 1];
            uint8_t b2 = data[i + 2];
            uint8_t b3 = data[i + 3];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u ||
                (b3 & 0xC0u) != 0x80u) {
                return false;
            }
            if ((b0 == 0xF0u && b1 < 0x90u) || (b0 == 0xF4u && b1 >= 0x90u)) {
                return false;
            }
            i += 4;
            continue;
        }
        return false;
    }
    return true;
}

int peer_pal_wakeup_init(peer_pal_wakeup_t *w)
{
    if (w == NULL) {
        return -1;
    }
    memset(w, 0, sizeof(*w));
#ifdef ESP_PLATFORM
    w->sem = xSemaphoreCreateBinary();
    return w->sem != NULL ? 0 : -1;
#else
    pthread_condattr_t attr;
    if (pthread_mutex_init(&w->mutex, NULL) != 0) {
        return -1;
    }
    if (pthread_condattr_init(&attr) != 0) {
        pthread_mutex_destroy(&w->mutex);
        return -1;
    }
    if (pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) != 0 ||
        pthread_cond_init(&w->cond, &attr) != 0) {
        pthread_condattr_destroy(&attr);
        pthread_mutex_destroy(&w->mutex);
        return -1;
    }
    pthread_condattr_destroy(&attr);
    w->initialized = 1;
    return 0;
#endif
}

void peer_pal_wakeup_deinit(peer_pal_wakeup_t *w)
{
    if (w == NULL) {
        return;
    }
#ifdef ESP_PLATFORM
    if (w->sem != NULL) {
        vSemaphoreDelete(w->sem);
        w->sem = NULL;
    }
#else
    if (w->initialized) {
        pthread_cond_destroy(&w->cond);
        pthread_mutex_destroy(&w->mutex);
        w->initialized = 0;
        w->signaled = 0;
    }
#endif
}

void peer_pal_wakeup_signal(peer_pal_wakeup_t *w)
{
    if (w == NULL) {
        return;
    }
#ifdef ESP_PLATFORM
    if (w->sem != NULL) {
        (void)xSemaphoreGive(w->sem);
    }
#else
    if (w->initialized) {
        pthread_mutex_lock(&w->mutex);
        w->signaled = 1;
        pthread_cond_signal(&w->cond);
        pthread_mutex_unlock(&w->mutex);
    }
#endif
}

int peer_pal_wakeup_wait(peer_pal_wakeup_t *w, uint32_t timeout_ms)
{
    if (w == NULL) {
        return -1;
    }
#ifdef ESP_PLATFORM
    if (w->sem == NULL) {
        return -1;
    }
    TickType_t ticks = timeout_ms == 0 ? 0 : pdMS_TO_TICKS(timeout_ms);
    if (timeout_ms > 0 && ticks == 0) {
        ticks = 1;
    }
    return xSemaphoreTake(w->sem, ticks) == pdTRUE ? 1 : 0;
#else
    if (!w->initialized) {
        return -1;
    }
    pthread_mutex_lock(&w->mutex);
    if (w->signaled) {
        w->signaled = 0;
        pthread_mutex_unlock(&w->mutex);
        return 1;
    }
    if (timeout_ms == 0) {
        pthread_mutex_unlock(&w->mutex);
        return 0;
    }
    struct timespec deadline;
    if (clock_gettime(CLOCK_MONOTONIC, &deadline) != 0) {
        pthread_mutex_unlock(&w->mutex);
        return -1;
    }
    deadline.tv_sec += (time_t)(timeout_ms / 1000u);
    deadline.tv_nsec += (long)(timeout_ms % 1000u) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec += 1;
        deadline.tv_nsec -= 1000000000L;
    }
    while (!w->signaled) {
        int rc = pthread_cond_timedwait(&w->cond, &w->mutex, &deadline);
        if (rc == ETIMEDOUT) {
            break;
        }
        if (rc != 0 && rc != EINTR) {
            pthread_mutex_unlock(&w->mutex);
            return -1;
        }
    }
    int woke = w->signaled;
    w->signaled = 0;
    pthread_mutex_unlock(&w->mutex);
    return woke ? 1 : 0;
#endif
}

int peer_pal_udp_open(peer_pal_udp_t *sock, uint32_t bind_ip_be, uint16_t bind_port)
{
    if (sock == NULL) {
        return -1;
    }
    memset(sock, 0, sizeof(*sock));
    sock->fd = -1;

    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        return -1;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fd);
        return -1;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = bind_ip_be;
    addr.sin_port = htons(bind_port);

    if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }

    struct sockaddr_in actual;
    socklen_t actual_len = sizeof(actual);
    memset(&actual, 0, sizeof(actual));
    if (getsockname(fd, (struct sockaddr *)&actual, &actual_len) != 0) {
        close(fd);
        return -1;
    }

    sock->fd = fd;
    sock->bound_ip_be = actual.sin_addr.s_addr;
    sock->bound_port = ntohs(actual.sin_port);
    return 0;
}

void peer_pal_udp_close(peer_pal_udp_t *sock)
{
    if (sock != NULL && sock->fd >= 0) {
        close(sock->fd);
        sock->fd = -1;
    }
}

int peer_pal_udp_sendto(peer_pal_udp_t *sock, const peer_addr4_t *dst,
                        const uint8_t *data, size_t len)
{
    if (sock == NULL || sock->fd < 0 || dst == NULL || !dst->valid ||
        dst->port == 0 || data == NULL || len == 0 || len > PEER_MAX_MTU) {
        return -1;
    }
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = dst->ip_be;
    sin.sin_port = htons(dst->port);

    ssize_t sent = sendto(sock->fd, data, len, 0,
                          (const struct sockaddr *)&sin, sizeof(sin));
    if (sent == (ssize_t)len) {
        return (int)sent;
    }
    int err = errno;
    sock->last_errno = err;
    sock->send_errors++;
    if (err == EAGAIN || err == EWOULDBLOCK || err == ENOBUFS || err == ENOMEM) {
        return 0;
    }
    return -1;
}

int peer_pal_udp_recvfrom(peer_pal_udp_t *sock, uint8_t *buf, size_t cap,
                          peer_addr4_t *src)
{
    if (sock == NULL || sock->fd < 0 || buf == NULL || cap == 0 || src == NULL) {
        return -1;
    }
    memset(src, 0, sizeof(*src));
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));

#ifdef ESP_PLATFORM
    socklen_t slen = sizeof(sin);
    ssize_t n = recvfrom(sock->fd, buf, cap, MSG_DONTWAIT,
                         (struct sockaddr *)&sin, &slen);
    if (n < 0) {
        int err = errno;
        if (err == EAGAIN || err == EWOULDBLOCK || err == EINTR) {
            return 0;
        }
        sock->last_errno = err;
        return -1;
    }
    if (n == 0 || (size_t)n > cap || sin.sin_family != AF_INET) {
        return 0;
    }
#else
    struct iovec iov;
    iov.iov_base = buf;
    iov.iov_len = cap;
    struct msghdr hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.msg_name = &sin;
    hdr.msg_namelen = sizeof(sin);
    hdr.msg_iov = &iov;
    hdr.msg_iovlen = 1;
    ssize_t n = recvmsg(sock->fd, &hdr, MSG_DONTWAIT | MSG_TRUNC);
    if (n < 0) {
        int err = errno;
        if (err == EAGAIN || err == EWOULDBLOCK || err == EINTR) {
            return 0;
        }
        sock->last_errno = err;
        return -1;
    }
    if ((hdr.msg_flags & MSG_TRUNC) != 0 || n == 0 ||
        (size_t)n > cap || sin.sin_family != AF_INET) {
        return 0;
    }
#endif
    src->ip_be = sin.sin_addr.s_addr;
    src->port = ntohs(sin.sin_port);
    src->valid = 1;
    return (int)n;
}

int peer_pal_udp_wait_readable(const peer_pal_udp_t *sock, uint32_t timeout_ms)
{
    if (sock == NULL || sock->fd < 0 || sock->fd >= FD_SETSIZE) {
        return -1;
    }
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(sock->fd, &rfds);
    struct timeval tv;
    tv.tv_sec = (long)(timeout_ms / 1000u);
    tv.tv_usec = (long)(timeout_ms % 1000u) * 1000L;
    int rc = select(sock->fd + 1, &rfds, NULL, NULL, &tv);
    if (rc < 0) {
        return errno == EINTR ? 0 : -1;
    }
    return rc > 0 ? 1 : 0;
}

bool peer_pal_parse_ipv4(const char *text, uint32_t *out_ip_be)
{
    if (text == NULL || out_ip_be == NULL) {
        return false;
    }
    /* Strict dotted-quad decimal parser (rejects octal/hex/short inet_aton forms). */
    uint32_t octets[4] = {0, 0, 0, 0};
    size_t idx = 0;
    const char *p = text;
    if (*p == '\0') {
        return false;
    }
    while (*p != '\0') {
        if (idx >= 4 || *p < '0' || *p > '9') {
            return false;
        }
        if (*p == '0' && p[1] >= '0' && p[1] <= '9') {
            return false;
        }
        uint32_t val = 0;
        while (*p >= '0' && *p <= '9') {
            val = val * 10u + (uint32_t)(*p - '0');
            if (val > 255u) {
                return false;
            }
            ++p;
        }
        octets[idx++] = val;
        if (*p == '.') {
            ++p;
            if (*p == '\0' || idx >= 4) {
                return false;
            }
        }
    }
    if (idx != 4) {
        return false;
    }
    uint32_t host_order = (octets[0] << 24) | (octets[1] << 16) |
                          (octets[2] << 8) | octets[3];
    *out_ip_be = htonl(host_order);
    return true;
}

void peer_pal_format_ipv4(uint32_t ip_be, char out[16])
{
    uint32_t h = ntohl(ip_be);
    snprintf(out, 16, "%u.%u.%u.%u",
             (unsigned)((h >> 24) & 0xffu),
             (unsigned)((h >> 16) & 0xffu),
             (unsigned)((h >> 8) & 0xffu),
             (unsigned)(h & 0xffu));
}

void peer_pal_set_local_ipv4_override(const char *ipv4_dotted)
{
    if (ipv4_dotted == NULL || ipv4_dotted[0] == '\0') {
        g_has_override_ipv4 = 0;
        g_override_ipv4_be = 0;
        return;
    }
    uint32_t ip_be = 0;
    if (peer_pal_parse_ipv4(ipv4_dotted, &ip_be)) {
        g_override_ipv4_be = ip_be;
        g_has_override_ipv4 = 1;
    }
}

size_t peer_pal_get_local_ipv4s(uint32_t *out_ips_be, size_t max_ips)
{
    if (out_ips_be == NULL || max_ips == 0) {
        return 0;
    }
    if (g_has_override_ipv4) {
        out_ips_be[0] = g_override_ipv4_be;
        return 1;
    }
    size_t count = 0;
#ifdef ESP_PLATFORM
    esp_netif_t *candidates[4] = {
        esp_netif_get_default_netif(),
        esp_netif_get_handle_from_ifkey("WIFI_STA_DEF"),
        esp_netif_get_handle_from_ifkey("ETH_DEF"),
        esp_netif_get_handle_from_ifkey("WIFI_AP_DEF"),
    };
    for (size_t idx = 0; idx < 4u && count < max_ips; ++idx) {
        esp_netif_t *netif = candidates[idx];
        esp_netif_ip_info_t ip_info;
        if (netif != NULL && esp_netif_is_netif_up(netif) &&
            esp_netif_get_ip_info(netif, &ip_info) == ESP_OK &&
            ip_info.ip.addr != 0) {
            bool dup = false;
            for (size_t i = 0; i < count; ++i) {
                if (out_ips_be[i] == ip_info.ip.addr) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                out_ips_be[count++] = ip_info.ip.addr;
            }
        }
    }
    if (count == 0) {
        out_ips_be[count++] = htonl(0x7f000001u);
    }
#else
    struct ifaddrs *ifaddr = NULL;
    if (getifaddrs(&ifaddr) == 0 && ifaddr != NULL) {
        for (struct ifaddrs *ifa = ifaddr; ifa != NULL && count < max_ips;
             ifa = ifa->ifa_next) {
            if (ifa->ifa_addr == NULL || ifa->ifa_addr->sa_family != AF_INET) {
                continue;
            }
            if ((ifa->ifa_flags & IFF_UP) == 0 ||
                (ifa->ifa_flags & IFF_LOOPBACK) != 0) {
                continue;
            }
            const struct sockaddr_in *sin = (const struct sockaddr_in *)ifa->ifa_addr;
            uint32_t addr = sin->sin_addr.s_addr;
            if (addr == 0) {
                continue;
            }
            bool dup = false;
            for (size_t i = 0; i < count; ++i) {
                if (out_ips_be[i] == addr) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                out_ips_be[count++] = addr;
            }
        }
        freeifaddrs(ifaddr);
    }
    if (count < max_ips) {
        uint32_t lo = htonl(0x7f000001u);
        bool dup = false;
        for (size_t i = 0; i < count; ++i) {
            if (out_ips_be[i] == lo) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            out_ips_be[count++] = lo;
        }
    }
#endif
    return count;
}

int peer_pal_resolve_ipv4(const char *hostname, uint32_t *out_ip_be)
{
    if (hostname == NULL || hostname[0] == '\0' || out_ip_be == NULL) {
        return -1;
    }
    if (peer_pal_parse_ipv4(hostname, out_ip_be)) {
        return 0;
    }
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(hostname, NULL, &hints, &res) != 0 || res == NULL) {
        return -1;
    }
    const struct sockaddr_in *sin = (const struct sockaddr_in *)res->ai_addr;
    *out_ip_be = sin->sin_addr.s_addr;
    freeaddrinfo(res);
    return 0;
}

#ifndef ESP_PLATFORM
void peer_pal_host_log(int level, const char *tag, const char *fmt, ...)
{
    const char *verbose = getenv("PEER_HOST_VERBOSE");
    if (level > 1 && (verbose == NULL || verbose[0] == '\0' || verbose[0] == '0')) {
        return;
    }
    static const char kLevels[4] = {'E', 'W', 'I', 'D'};
    char ch = (level >= 0 && level < 4) ? kLevels[level] : 'I';
    fprintf(stderr, "[%c][%s] ", ch, tag ? tag : "PEER");
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}
#endif
