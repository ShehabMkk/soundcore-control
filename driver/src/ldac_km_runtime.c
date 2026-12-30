#include <ntddk.h>
#include <stddef.h>

/* Required by MSVC linker when any translation unit touches floating-point
 * constants; all libldac calls run inside KeSaveExtendedProcessorState. */
int _fltused = 0;

/* Minimal kernel CRT stubs for inline memcpy_s bounds-check hooks */
static int g_km_errno = 0;
int* __cdecl _errno(void)
{
    return &g_km_errno;
}

void __cdecl _invalid_parameter_noinfo(void)
{
    /* No-op in kernel mode */
}

#define LDAC_KM_POOL_TAG 'CADL'

void* l4nc_km_malloc(size_t size)
{
    if (size == 0) {
        size = 1;
    }
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, size, LDAC_KM_POOL_TAG);
}

void* l4nc_km_calloc(size_t nmemb, size_t size)
{
    size_t total = nmemb * size;
    if (total == 0) {
        total = 1;
    }
    /* ExAllocatePool2 zero-initializes memory automatically */
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, total, LDAC_KM_POOL_TAG);
}

void l4nc_km_free(void* ptr)
{
    if (ptr != NULL) {
        ExFreePoolWithTag(ptr, LDAC_KM_POOL_TAG);
    }
}
