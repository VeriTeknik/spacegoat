/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef SG_TEST_ESP_HEAP_CAPS_H
#define SG_TEST_ESP_HEAP_CAPS_H
#include <stddef.h>
#include <stdint.h>
#define MALLOC_CAP_INTERNAL 1u
#define MALLOC_CAP_SPIRAM 2u
size_t heap_caps_get_free_size(uint32_t caps);
size_t heap_caps_get_largest_free_block(uint32_t caps);
#endif
