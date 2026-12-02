#if defined(_WIN32) && defined(__x86_64__)
#define RIN_SYSV __attribute__((sysv_abi))
#else
#define RIN_SYSV
#endif

#include <stddef.h>
#include <stdlib.h>

extern int RIN_SYSV _rcc_entry(void);
extern void RIN_SYSV __rcc_global_init(void) __attribute__((weak));

/* Host hooks for the libc++ allocation runtime (new_runtime.c) that operator
 * new reaches when a test supplies its own rin_malloc. */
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
    (void)status;
    abort();
}

int main(void)
{
#if defined(_WIN32)
    if (__rcc_global_init) __rcc_global_init();
#endif
    return _rcc_entry();
}
