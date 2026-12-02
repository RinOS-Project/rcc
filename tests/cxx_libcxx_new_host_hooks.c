/* Host hooks for the libc++ allocation runtime (new_runtime.c) in POSIX
 * host links that have no RinOS C runtime.  new_runtime.c provides
 * rin_malloc and rin_free itself; the remaining services come from the host. */
#include <stddef.h>
#include <stdlib.h>

void* rin_aligned_alloc(size_t size, size_t alignment)
{
    void* result = NULL;
    if (alignment < sizeof(void*)) alignment = sizeof(void*);
    if (size == 0u) size = 1u;
    if (posix_memalign(&result, alignment, size) != 0) return NULL;
    return result;
}

void rin_log(const char* message)
{
    (void)message;
}

__attribute__((noreturn)) void rin_exit(int status)
{
    exit(status);
}
