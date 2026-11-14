#pragma once

#include <freertos/FreeRTOS.h>

// Native simulator: the opportunistic image cache falls back to its synchronous path.
using QueueHandle_t = void*;
inline QueueHandle_t xQueueCreate(unsigned, unsigned) { return nullptr; }
inline BaseType_t xQueueSend(QueueHandle_t, const void*, TickType_t) { return 0; }
inline BaseType_t xQueueReceive(QueueHandle_t, void*, TickType_t) { return 0; }
