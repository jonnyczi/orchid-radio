#pragma once
// Just enough of the FreeRTOS queue API for src/bridge/core.cpp on Linux.
#include "freertosinc.h"
#include <cstring>
#include <deque>
#include <mutex>
#include <unistd.h>
#include <vector>
#define pdTRUE 1
#define pdMS_TO_TICKS(ms) (ms)
struct ShimQueue {
    std::mutex mutex;
    std::deque<std::vector<char>> items;
    size_t length, size;
};
typedef ShimQueue *QueueHandle_t;
inline QueueHandle_t xQueueCreate(size_t length, size_t size)
{
    auto *q = new ShimQueue;
    q->length = length;
    q->size = size;
    return q;
}
inline int xQueueSend(QueueHandle_t q, const void *item, uint32_t)
{
    std::lock_guard<std::mutex> g(q->mutex);
    if (q->items.size() >= q->length)
        return 0;
    q->items.emplace_back((const char *)item, (const char *)item + q->size);
    return pdTRUE;
}
inline int xQueueReceive(QueueHandle_t q, void *item, uint32_t)
{
    std::lock_guard<std::mutex> g(q->mutex);
    if (q->items.empty())
        return 0;
    memcpy(item, q->items.front().data(), q->size);
    q->items.pop_front();
    return pdTRUE;
}
inline size_t uxQueueMessagesWaiting(QueueHandle_t q)
{
    std::lock_guard<std::mutex> g(q->mutex);
    return q->items.size();
}
inline void vTaskDelay(uint32_t ms) { usleep(ms * 1000); }
