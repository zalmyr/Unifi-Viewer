#pragma once
#include <stddef.h>
#include <stdint.h>
/* provided by the program */
uint64_t port_ms(void);
void port_panic(const char *why);
/* provided by libc.c */
void heap_init(void *base, size_t size);
size_t heap_used(void);
size_t heap_free(void);
