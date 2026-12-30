#pragma once
#include <ntddk.h>
#include <stddef.h>

#ifndef __attribute__
#define __attribute__(x)
#endif

#ifdef __cplusplus
extern "C" {
#endif

void* l4nc_km_malloc(size_t size);
void* l4nc_km_calloc(size_t nmemb, size_t size);
void  l4nc_km_free(void* ptr);

#define malloc(sz)        l4nc_km_malloc(sz)
#define calloc(n, sz)     l4nc_km_calloc(n, sz)
#define free(p)           l4nc_km_free(p)

#ifdef __cplusplus
}
#endif
