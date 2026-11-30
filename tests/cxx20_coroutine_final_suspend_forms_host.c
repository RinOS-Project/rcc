/* SPDX-License-Identifier: Apache-2.0 */

struct rcc_coroutine_final_void_task { int value; };
struct rcc_coroutine_final_handle_task { int value; };

extern int rcc_coroutine_final_void_resume_count;
extern int rcc_coroutine_final_void_destroy_count;
extern void* rcc_coroutine_final_void_last_frame;
extern int rcc_coroutine_final_handle_resume_count;
extern int rcc_coroutine_final_handle_destroy_count;
extern void* rcc_coroutine_final_handle_last_frame;
extern struct rcc_coroutine_final_void_task
rcc_coroutine_final_suspend_void(int);
extern struct rcc_coroutine_final_handle_task
rcc_coroutine_final_suspend_handle(void);
extern void rin_coro_resume(void* frame);
extern void rin_coro_destroy(void* frame);

int main(void)
{
    rcc_coroutine_final_void_last_frame = 0;
    rcc_coroutine_final_void_resume_count = 0;
    rcc_coroutine_final_void_destroy_count = 0;
    (void)rcc_coroutine_final_suspend_void(0);
    if (rcc_coroutine_final_void_last_frame)
        rin_coro_resume(rcc_coroutine_final_void_last_frame);
    if (!rcc_coroutine_final_void_last_frame ||
        rcc_coroutine_final_void_resume_count != 0 ||
        rcc_coroutine_final_void_destroy_count != 0) {
        return 11;
    }
    rin_coro_destroy(rcc_coroutine_final_void_last_frame);
    if (rcc_coroutine_final_void_destroy_count != 1) return 12;

    rcc_coroutine_final_handle_last_frame = 0;
    rcc_coroutine_final_handle_resume_count = 0;
    rcc_coroutine_final_handle_destroy_count = 0;
    (void)rcc_coroutine_final_suspend_handle();
    if (rcc_coroutine_final_handle_last_frame)
        rin_coro_resume(rcc_coroutine_final_handle_last_frame);
    if (!rcc_coroutine_final_handle_last_frame ||
        rcc_coroutine_final_handle_resume_count != 0 ||
        rcc_coroutine_final_handle_destroy_count != 0) {
        return 21;
    }
    rin_coro_destroy(rcc_coroutine_final_handle_last_frame);
    if (rcc_coroutine_final_handle_destroy_count != 1) return 22;
    return 0;
}
