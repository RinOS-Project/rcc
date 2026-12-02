/* Freestanding host hooks for the libc++ allocation runtime (new_runtime.c).
 * The test start files usually provide rin_malloc, rin_free and abort; they
 * are declared weak here so a start file's strong definition takes precedence
 * and a start file without them still links.  The remaining services are
 * required by the runtime. */
#include <stddef.h>

extern void abort(void) __attribute__((noreturn));

/* A small arena for links that have no allocator of their own.  The runtime
 * allocations these tests make are few and small. */
static unsigned char hook_arena[1u << 16];
static size_t hook_arena_used;

__attribute__((weak)) void* rin_malloc(size_t size)
{
    size_t aligned = (size + 15u) & ~(size_t)15u;
    void* result;
    if (aligned == 0u) aligned = 16u;
    if (aligned > sizeof(hook_arena) - hook_arena_used) return 0;
    result = hook_arena + hook_arena_used;
    hook_arena_used += aligned;
    return result;
}

__attribute__((weak)) void rin_free(void* pointer)
{
    (void)pointer;
}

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
