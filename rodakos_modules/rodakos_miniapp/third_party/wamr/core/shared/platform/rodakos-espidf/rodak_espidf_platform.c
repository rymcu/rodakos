/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "platform_api_vmcore.h"
#include "platform_api_extension.h"

static portMUX_TYPE g_rodak_wamr_mutex_init_lock = portMUX_INITIALIZER_UNLOCKED;

int
bh_platform_init(void)
{
    return 0;
}

void
bh_platform_destroy(void)
{}

void *
os_malloc(unsigned size)
{
    void *origin = heap_caps_malloc((size_t)size + 8 + sizeof(uintptr_t),
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!origin) {
        return NULL;
    }
    uintptr_t aligned = ((uintptr_t)origin + sizeof(uintptr_t) + 7u) & ~(uintptr_t)7u;
    *((uintptr_t *)(aligned - sizeof(uintptr_t))) = (uintptr_t)origin;
    return (void *)aligned;
}

void *
os_realloc(void *ptr, unsigned size)
{
    if (!ptr) {
        return os_malloc(size);
    }
    void *origin = (void *)(*((uintptr_t *)((uintptr_t)ptr - sizeof(uintptr_t))));
    size_t prefix = (size_t)((uintptr_t)ptr - (uintptr_t)origin);
    void *grown = heap_caps_realloc(origin, (size_t)size + 8 + sizeof(uintptr_t),
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!grown) {
        return NULL;
    }
    uintptr_t aligned = ((uintptr_t)grown + sizeof(uintptr_t) + 7u) & ~(uintptr_t)7u;
    size_t new_prefix = (size_t)(aligned - (uintptr_t)grown);
    if (new_prefix != prefix) {
        memmove((void *)aligned, (const uint8_t *)grown + prefix, size);
    }
    *((uintptr_t *)(aligned - sizeof(uintptr_t))) = (uintptr_t)grown;
    return (void *)aligned;
}

void
os_free(void *ptr)
{
    if (ptr) {
        void *origin = (void *)(*((uintptr_t *)((uintptr_t)ptr - sizeof(uintptr_t))));
        heap_caps_free(origin);
    }
}

int
os_dumps_proc_mem_info(char *out, unsigned int size)
{
    (void)out;
    (void)size;
    return -1;
}

int
os_printf(const char *format, ...)
{
    int ret;
    va_list ap;
    va_start(ap, format);
    ret = vprintf(format, ap);
    va_end(ap);
    return ret;
}

int
os_vprintf(const char *format, va_list ap)
{
    return vprintf(format, ap);
}

uint64
os_time_get_boot_us(void)
{
    return (uint64)esp_timer_get_time();
}

uint64
os_time_thread_cputime_us(void)
{
    return (uint64)esp_timer_get_time();
}

korp_tid
os_self_thread(void)
{
    return xTaskGetCurrentTaskHandle();
}

uint8 *
os_thread_get_stack_boundary(void)
{
    return NULL;
}

void
os_thread_jit_write_protect_np(bool enabled)
{
    (void)enabled;
}

int
os_usleep(uint32 usec)
{
    return usleep(usec);
}

static int
ensure_mutex_handle(korp_mutex *mutex)
{
    if (!mutex) {
        return BHT_ERROR;
    }
    if (mutex->handle != NULL) {
        return BHT_OK;
    }
    SemaphoreHandle_t created = mutex->recursive
                                    ? xSemaphoreCreateRecursiveMutex()
                                    : xSemaphoreCreateMutex();
    if (!created) {
        return BHT_ERROR;
    }
    bool discard = false;
    portENTER_CRITICAL(&g_rodak_wamr_mutex_init_lock);
    if (mutex->handle == NULL) {
        mutex->handle = created;
    }
    else {
        discard = true;
    }
    portEXIT_CRITICAL(&g_rodak_wamr_mutex_init_lock);
    if (discard) {
        vSemaphoreDelete(created);
    }
    return BHT_OK;
}

int
os_mutex_init(korp_mutex *mutex)
{
    if (!mutex) {
        return BHT_ERROR;
    }
    mutex->recursive = false;
    mutex->handle = xSemaphoreCreateMutex();
    return mutex->handle ? BHT_OK : BHT_ERROR;
}

int
os_recursive_mutex_init(korp_mutex *mutex)
{
    if (!mutex) {
        return BHT_ERROR;
    }
    mutex->recursive = true;
    mutex->handle = xSemaphoreCreateRecursiveMutex();
    return mutex->handle ? BHT_OK : BHT_ERROR;
}

int
os_mutex_destroy(korp_mutex *mutex)
{
    if (!mutex) {
        return BHT_ERROR;
    }
    if (mutex->handle) {
        vSemaphoreDelete(mutex->handle);
        mutex->handle = NULL;
    }
    return BHT_OK;
}

int
os_mutex_lock(korp_mutex *mutex)
{
    if (ensure_mutex_handle(mutex) != BHT_OK) {
        return BHT_ERROR;
    }
    BaseType_t ok = mutex->recursive
                        ? xSemaphoreTakeRecursive(mutex->handle, portMAX_DELAY)
                        : xSemaphoreTake(mutex->handle, portMAX_DELAY);
    return ok == pdTRUE ? BHT_OK : BHT_ERROR;
}

int
os_mutex_unlock(korp_mutex *mutex)
{
    if (!mutex || !mutex->handle) {
        return BHT_ERROR;
    }
    BaseType_t ok = mutex->recursive
                        ? xSemaphoreGiveRecursive(mutex->handle)
                        : xSemaphoreGive(mutex->handle);
    return ok == pdTRUE ? BHT_OK : BHT_ERROR;
}

int
os_cond_init(korp_cond *cond)
{
    if (!cond) {
        return BHT_ERROR;
    }
    *cond = xSemaphoreCreateBinary();
    return *cond ? BHT_OK : BHT_ERROR;
}

int
os_cond_destroy(korp_cond *cond)
{
    if (!cond) {
        return BHT_ERROR;
    }
    if (*cond) {
        vSemaphoreDelete(*cond);
        *cond = NULL;
    }
    return BHT_OK;
}

int
os_cond_wait(korp_cond *cond, korp_mutex *mutex)
{
    if (!cond || !*cond || !mutex) {
        return BHT_ERROR;
    }
    if (os_mutex_unlock(mutex) != BHT_OK) {
        return BHT_ERROR;
    }
    BaseType_t waited = xSemaphoreTake(*cond, portMAX_DELAY);
    if (os_mutex_lock(mutex) != BHT_OK) {
        return BHT_ERROR;
    }
    return waited == pdTRUE ? BHT_OK : BHT_ERROR;
}

int
os_cond_reltimedwait(korp_cond *cond, korp_mutex *mutex, uint64 useconds)
{
    if (!cond || !*cond || !mutex) {
        return BHT_ERROR;
    }
    if (os_mutex_unlock(mutex) != BHT_OK) {
        return BHT_ERROR;
    }
    TickType_t ticks = (useconds == BHT_WAIT_FOREVER)
                           ? portMAX_DELAY
                           : pdMS_TO_TICKS((uint32_t)((useconds + 999ULL) / 1000ULL));
    BaseType_t waited = xSemaphoreTake(*cond, ticks);
    if (os_mutex_lock(mutex) != BHT_OK) {
        return BHT_ERROR;
    }
    return waited == pdTRUE ? BHT_OK : BHT_TIMED_OUT;
}

int
os_cond_signal(korp_cond *cond)
{
    if (!cond || !*cond) {
        return BHT_ERROR;
    }
    xSemaphoreGive(*cond);
    return BHT_OK;
}

int
os_cond_broadcast(korp_cond *cond)
{
    return os_cond_signal(cond);
}

void *
os_mmap(void *hint, size_t size, int prot, int flags, os_file_handle file)
{
    (void)hint;
    (void)flags;
    (void)file;
    /* Executable pages are forbidden unconditionally on RodakOS MCUs. */
    if ((prot & MMAP_PROT_EXEC) != 0 || size == 0) {
        return NULL;
    }
    void *ptr = os_malloc((unsigned)size);
    if (ptr) {
        memset(ptr, 0, size);
    }
    return ptr;
}

void
os_munmap(void *addr, size_t size)
{
    (void)size;
    os_free(addr);
}

int
os_mprotect(void *addr, size_t size, int prot)
{
    (void)addr;
    (void)size;
    return (prot & MMAP_PROT_EXEC) != 0 ? -1 : 0;
}

void *
os_mremap(void *old_addr, size_t old_size, size_t new_size)
{
    return os_mremap_slow(old_addr, old_size, new_size);
}

void
os_dcache_flush(void)
{}

void
os_icache_flush(void *start, size_t len)
{
    (void)start;
    (void)len;
}
