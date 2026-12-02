/* Freestanding host hooks for the libc++ allocation runtime (new_runtime.c)
 * in the new-delete tests.  rin_malloc, rin_free and abort come from the test's
 * start file; this file supplies the remaining services the runtime calls. */
#include <stddef.h>

extern void abort(void) __attribute__((noreturn));

void* rin_aligned_alloc(size_t size, size_t alignment)
{
    (void)size;
    (void)alignment;
    return 0;
}

void rin_log(const char* message)
{
    (void)message;
}

__attribute__((noreturn)) void rin_exit(int status)
{
    (void)status;
    abort();
}
