/* SPDX-License-Identifier: Apache-2.0 */

extern int rcc_coroutine_final_suspend_should_suspend;
extern int rcc_coroutine_final_suspend_await_resume_count;
extern int rcc_coroutine_final_suspend_awaiter_destroy_count;
extern void* rcc_coroutine_final_suspend_last_frame;
extern void rcc_coroutine_final_suspend_bool(void)
    __asm__("_Z32rcc_coroutine_final_suspend_boolv");
extern void rin_coro_destroy(void* frame);

int main(void)
{
    rcc_coroutine_final_suspend_last_frame = 0;
    rcc_coroutine_final_suspend_await_resume_count = 0;
    rcc_coroutine_final_suspend_awaiter_destroy_count = 0;
    rcc_coroutine_final_suspend_should_suspend = 0;
    rcc_coroutine_final_suspend_bool();
    if (rcc_coroutine_final_suspend_await_resume_count != 1 ||
        rcc_coroutine_final_suspend_awaiter_destroy_count != 1) {
        return 11;
    }

    rcc_coroutine_final_suspend_last_frame = 0;
    rcc_coroutine_final_suspend_await_resume_count = 0;
    rcc_coroutine_final_suspend_awaiter_destroy_count = 0;
    rcc_coroutine_final_suspend_should_suspend = 1;
    rcc_coroutine_final_suspend_bool();
    if (!rcc_coroutine_final_suspend_last_frame ||
        rcc_coroutine_final_suspend_await_resume_count != 0 ||
        rcc_coroutine_final_suspend_awaiter_destroy_count != 0) {
        return 12;
    }
    rin_coro_destroy(rcc_coroutine_final_suspend_last_frame);
    if (rcc_coroutine_final_suspend_awaiter_destroy_count != 1) {
        return 13;
    }
    return 0;
}
