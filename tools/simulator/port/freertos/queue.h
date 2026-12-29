#pragma once
#include "FreeRTOS.h"
#include <cstring>
#include <deque>
#include <memory>
#include <vector>

struct SimQueue {
    unsigned capacity = 0;
    unsigned item_size = 0;
    std::deque<std::vector<unsigned char>> items;
};

inline std::vector<std::unique_ptr<SimQueue>>& SimQueues() {
    static std::vector<std::unique_ptr<SimQueue>> pool;
    return pool;
}

inline QueueHandle_t xQueueCreate(unsigned length, unsigned item_size) {
    if (length == 0 || item_size == 0) return nullptr;
    SimQueues().push_back(std::make_unique<SimQueue>(SimQueue{length, item_size, {}}));
    return SimQueues().back().get();
}

inline void vQueueDelete(QueueHandle_t handle) {
    auto& pool = SimQueues();
    std::erase_if(pool, [handle](const auto& q) { return q.get() == handle; });
}

inline int xQueueSend(QueueHandle_t handle, const void* item, TickType_t) {
    auto* queue = static_cast<SimQueue*>(handle);
    if (!queue || !item || queue->items.size() >= queue->capacity) return pdFAIL;
    const auto* bytes = static_cast<const unsigned char*>(item);
    queue->items.emplace_back(bytes, bytes + queue->item_size);
    return pdPASS;
}

inline int xQueueReceive(QueueHandle_t handle, void* item, TickType_t) {
    auto* queue = static_cast<SimQueue*>(handle);
    if (!queue || !item || queue->items.empty()) return pdFAIL;
    std::memcpy(item, queue->items.front().data(), queue->item_size);
    queue->items.pop_front();
    return pdPASS;
}
