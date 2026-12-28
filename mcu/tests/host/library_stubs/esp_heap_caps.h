#pragma once
#include <stddef.h>
#define MALLOC_CAP_8BIT 0
size_t heap_caps_get_free_size(unsigned Caps);
size_t heap_caps_get_largest_free_block(unsigned Caps);
