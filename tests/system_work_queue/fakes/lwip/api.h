#pragma once
// Models ESP-IDF 6.0.2 LwIP with LWIP_NETCONN_SEM_PER_THREAD=1 (port/include/lwipopts.h):
// the getter allocates a per-thread semaphore from internal RAM on first use and
// returns null on OOM; netconn_thread_cleanup() calls the getter, then frees.
#define LWIP_NETCONN_SEM_PER_THREAD 1
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { unsigned char storage[80]; } sys_sem_t;
sys_sem_t* sys_thread_sem_get(void);
void netconn_thread_cleanup(void);
#ifdef __cplusplus
}
#endif
#define LWIP_NETCONN_THREAD_SEM_GET() sys_thread_sem_get()
