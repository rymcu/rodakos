#pragma once
// Models ESP-IDF 6.0.2 LwIP with LWIP_NETCONN_SEM_PER_THREAD=1 (port/include/lwipopts.h
// and port/freertos/sys_arch.c). GET reads the thread's pthread TLS and calls init when
// it is empty. init allocates from internal RAM and returns null on OOM; it then ignores
// a pthread_setspecific() failure (sys_arch.c:541), so the semaphore it returns can be
// unregistered. deinit (the FREE macro) frees only a registered semaphore and allocates
// nothing. netconn_thread_cleanup() calls GET first, so it can allocate.
#define LWIP_NETCONN_SEM_PER_THREAD 1
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { unsigned char storage[80]; } sys_sem_t;
sys_sem_t* sys_thread_sem_get(void);
sys_sem_t* sys_thread_sem_init(void);
void sys_thread_sem_deinit(void);
void netconn_thread_cleanup(void);
#ifdef __cplusplus
}
#endif
#define LWIP_NETCONN_THREAD_SEM_GET() sys_thread_sem_get()
#define LWIP_NETCONN_THREAD_SEM_ALLOC() sys_thread_sem_init()
#define LWIP_NETCONN_THREAD_SEM_FREE() sys_thread_sem_deinit()
