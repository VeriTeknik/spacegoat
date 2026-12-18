/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host stand-in for FreeRTOS: only what setup_net.c uses. The test defines the functions; a task runs to its end
 * inside the call that makes it. */
#ifndef SG_TEST_FREERTOS_H
#define SG_TEST_FREERTOS_H
#include <stdint.h>
typedef uint32_t TickType_t;
typedef int BaseType_t;
typedef unsigned UBaseType_t;
#define pdPASS 1
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define portMAX_DELAY ((TickType_t)0xffffffffu)
#endif
