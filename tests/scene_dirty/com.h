/* What r10.h needs of android/host/com.h, for tests/test_scene_dirty.c on the PC */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct void_com_class void_com_class;
typedef struct void_com_object { void_com_class *cls; uint32_t guest; int refs; void (*destroy)(struct void_com_object *); } void_com_object;
void void_log(const char *format, ...);
extern uint8_t *test_memory;
#define GPTR(va) ((void *)(test_memory + (va)))
