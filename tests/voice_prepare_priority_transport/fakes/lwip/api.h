#pragma once
// Models ESP-IDF 6.0.2 LwIP with LWIP_NETCONN_SEM_PER_THREAD=1 (port/include/lwipopts.h:944 and
// :1720-1722, port/freertos/sys_arch.c:486-552). GET reads the calling task's TLS and calls init
// when it is empty; init allocates and registers. deinit (the FREE macro) frees only a registered
// semaphore, clears the TLS entry and allocates nothing. sdk_runtime.cc keys the TLS by the host
// task identity that xTaskGetCurrentTaskHandle() reports.
#define LWIP_NETCONN_SEM_PER_THREAD 1
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { unsigned char storage[80]; } sys_sem_t;
sys_sem_t* sys_thread_sem_get(void);
sys_sem_t* sys_thread_sem_init(void);
void sys_thread_sem_deinit(void);
#ifdef __cplusplus
}
#endif
#define LWIP_NETCONN_THREAD_SEM_GET() sys_thread_sem_get()
#define LWIP_NETCONN_THREAD_SEM_ALLOC() sys_thread_sem_init()
#define LWIP_NETCONN_THREAD_SEM_FREE() sys_thread_sem_deinit()
