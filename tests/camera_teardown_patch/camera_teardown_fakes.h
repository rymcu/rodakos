#pragma once

#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "camera-teardown-diagnostics.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int esp_err_t;
typedef void *gdma_channel_handle_t;
typedef void *esp_cam_ctlr_handle_t;
typedef int cam_hal_context_t;
typedef struct { uint32_t words[4]; } dma_descriptor_t;
typedef void* TaskHandle_t;
typedef int portMUX_TYPE;
typedef struct { int type; } dvp_cam_event_t;
typedef enum {
    DVP_CAM_FSM_INIT = 1,
    DVP_CAM_FSM_STARTED,
    DVP_CAM_FSM_RXING,
} dvp_cam_fsm_t;
#define DVP_CAM_EVENT_SHUTDOWN 2
#define portENTER_CRITICAL(p) ((void)(p))
#define portEXIT_CRITICAL(p) ((void)(p))
typedef struct dvp_cam_ctlr {
    void *task_handle;
    int vsync_pin;
    gdma_channel_handle_t dma_chan;
    cam_hal_context_t hal;
    void *dma_desc;
    void *dma_buffer;
    size_t dma_buffer_size;
    size_t dma_buffer_hsize;
    size_t dma_desc_size;
    size_t dma_desc_hcnt;
    void *event_queue;
    portMUX_TYPE spinlock;
    dvp_cam_fsm_t dvp_fsm;
    bool teardown_started;
    bool teardown_task_deleted;
    bool teardown_gpio_disabled;
    bool teardown_capture_stopped;
    bool teardown_hal_deinitialized;
    bool teardown_gpio_removed;
    bool teardown_dma_disconnected;
    bool teardown_dma_deleted;
    bool teardown_task_marked;
    bool teardown_gpio_disable_marked;
    bool teardown_capture_marked;
    bool teardown_gpio_remove_marked;
    bool teardown_dma_disconnect_marked;
    bool teardown_dma_delete_marked;
    bool stream_stop_requested;
    uint32_t stream_generation;
    bool shutdown_requested;
    bool worker_quiesced;
} dvp_cam_ctlr_t;
typedef enum {
    ESP_CAM_SENSOR_DVP = 0,
    ESP_CAM_SENSOR_MIPI_CSI = 1,
    ESP_CAM_SENSOR_SPI = 2,
} esp_cam_sensor_port_t;
typedef struct {
    esp_cam_sensor_port_t sensor_port;
} esp_cam_sensor_device_t;
typedef struct {
    void *on_get_new_trans;
    void *on_trans_finished;
} esp_cam_ctlr_evt_cbs_t;
typedef struct esp_video_device_common esp_video_device_common_t;
typedef struct {
    esp_err_t (*start)(esp_video_device_common_t *, esp_cam_ctlr_handle_t *);
    esp_err_t (*stop)(esp_video_device_common_t *);
} fake_interface_t;
struct esp_video_device_common {
    struct { esp_cam_sensor_device_t *sensor; } cam;
    fake_interface_t *intf;
    esp_cam_ctlr_handle_t cam_ctrl_handle;
    bool use_backup_element;
};
struct esp_video {
    esp_video_device_common_t *common;
    uint32_t buf_count;
};
#define VIDEO_DEVICE_COMMON(video) ((video)->common)
#define CAPTURE_VIDEO_BUF_COUNT(video) ((video)->buf_count)
#define ESP_OK 0
#define ESP_ERR_NO_MEM 257
#define ESP_ERR_INVALID_ARG 258
#define ESP_ERR_INVALID_STATE 259
#define ESP_CAM_SENSOR_IOC_S_STREAM 123
#define ESP_RETURN_ON_ERROR(call, tag, message) do { \
    esp_err_t fake_return = (call); \
    if (fake_return != ESP_OK) { fake_log(); return fake_return; } \
} while (0)
#define ESP_GOTO_ON_ERROR(call, label, tag, message) do { \
    ret = (call); \
    if (ret != ESP_OK) { fake_log(); goto label; } \
} while (0)
#define ESP_LOGE(...) fake_log()
#define ESP_EARLY_LOGE(...) fake_log()
#define ESP_LOGI(tag, ...) fake_dma_log(__VA_ARGS__)
#define ESP_LOGW(tag, ...) fake_dma_fault_log(__VA_ARGS__)
#define TAG "dvp_ext"
#define DVP_CAM_BUFFER_COUNT 2
#define DVP_CAM_DMA_BUFFER_SIZE 8192
#define DVP_CAM_UP_ALIGN(x, align) (((x) + (align) - 1) & ~((align) - 1))
#define MALLOC_CAP_DMA 1
#define MALLOC_CAP_INTERNAL 2

void fake_log(void);
void fake_dma_log(const char *, ...);
void fake_dma_fault_log(const char *, ...);
uint32_t xPortGetCoreID(void);
void esp_video_device_common_on_get_new_trans(void);
void esp_video_device_common_on_trans_finished(void);
esp_err_t esp_cam_ctlr_register_event_callbacks(esp_cam_ctlr_handle_t, const esp_cam_ctlr_evt_cbs_t *, void *);
esp_err_t esp_cam_ctlr_enable(esp_cam_ctlr_handle_t);
esp_err_t esp_cam_ctlr_start(esp_cam_ctlr_handle_t);
esp_err_t esp_cam_sensor_ioctl(esp_cam_sensor_device_t *, int, int *);
esp_err_t esp_cam_ctlr_stop(esp_cam_ctlr_handle_t);
esp_err_t esp_cam_ctlr_disable(esp_cam_ctlr_handle_t);
esp_err_t esp_cam_ctlr_del(esp_cam_ctlr_handle_t);
esp_err_t gdma_disconnect(gdma_channel_handle_t);
esp_err_t gdma_del_channel(gdma_channel_handle_t);
esp_err_t gdma_stop(gdma_channel_handle_t);
void vTaskDelete(void *);
void vTaskDeleteWithCaps(void *);
TaskHandle_t xTaskGetCurrentTaskHandle(void);
int xQueueSendToFront(void *,const void *,unsigned);
void vTaskDelay(unsigned);
esp_err_t gpio_intr_disable(int);
esp_err_t gpio_isr_handler_remove(int);
void cam_hal_stop_streaming(cam_hal_context_t *);
void cam_hal_deinit(cam_hal_context_t *);
void heap_caps_free(void *);
void *heap_caps_aligned_alloc(size_t, size_t, uint32_t);
void vQueueDelete(void *);
esp_err_t run_common_start(struct esp_video *);
esp_err_t run_common_stop(struct esp_video *);
esp_err_t run_dvp_del(dvp_cam_ctlr_t *);
esp_err_t run_dvp_stop(dvp_cam_ctlr_t *);
esp_err_t run_dma_deinit(gdma_channel_handle_t, bool);
esp_err_t run_dma_allocate(dvp_cam_ctlr_t *, size_t, size_t, bool);

#ifdef __cplusplus
}
#endif
