/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef SG_TEST_TASK_H
#define SG_TEST_TASK_H
#include "freertos/FreeRTOS.h"
typedef void *TaskHandle_t;
BaseType_t xTaskCreate(void (*fn)(void *), const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *out);
void vTaskDelay(TickType_t ticks);
void vTaskDelete(TaskHandle_t t);
#endif
