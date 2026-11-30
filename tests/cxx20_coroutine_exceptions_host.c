/* SPDX-License-Identifier: Apache-2.0 */

#include <stddef.h>
#include <string.h>

extern int rcc_coroutine_exception_unhandled_count;
extern int rcc_coroutine_exception_caught_value;
extern int rcc_coroutine_exception_local_destroy_count;
extern int rcc_coroutine_exception_payload_destroy_count;
extern int rcc_coroutine_exception_protocol_stage;
extern int rcc_coroutine_exception_throw_from_awaiter_destructor;
extern int rcc_coroutine_exception_caught_after_suspend;
extern int rcc_coroutine_exception_awaiter_destroy_count;
extern int rcc_coroutine_exception_tracked_awaiter_destroy_count;
extern void* rcc_coroutine_exception_last_frame;

extern void rcc_coroutine_body_throw(void)
    __asm__("_Z24rcc_coroutine_body_throwv");
extern void rcc_coroutine_initializer_throw(void)
    __asm__("_Z31rcc_coroutine_initializer_throwv");
extern void rcc_coroutine_caught_throw(void)
    __asm__("_Z26rcc_coroutine_caught_throwv");
extern void rcc_coroutine_throw_after_suspend(void)
    __asm__("_Z33rcc_coroutine_throw_after_suspendv");
extern void rcc_coroutine_throw_class_after_suspend(void)
    __asm__("_Z39rcc_coroutine_throw_class_after_suspendv");
extern void rcc_coroutine_protocol_throw(void)
    __asm__("_Z28rcc_coroutine_protocol_throwv");
extern void rcc_coroutine_try_across_suspend(void)
    __asm__("_Z32rcc_coroutine_try_across_suspendv");
extern void rcc_coroutine_try_co_return(void);
extern void rcc_coroutine_nested_try_across_suspend(void);
extern void rcc_coroutine_try_cleanup_across_suspend(void);
extern void rcc_coroutine_throwing_awaiter_initializer(void)
    __asm__("_Z42rcc_coroutine_throwing_awaiter_initializerv");
extern void rcc_coroutine_throwing_awaiter_constructor(void)
    __asm__("_Z42rcc_coroutine_throwing_awaiter_constructorv");
extern void rcc_coroutine_throwing_second_awaiter_initializer(void);

extern void rin_coro_resume(void* frame);

#define CHECK(condition, failure_code) \
    do { if (!(condition)) return (failure_code); } while (0)

int main(int argc, char** argv)
{
    int expected_unhandled = 0;
    if (argc > 1 && argv && argv[1] && argv[1][0] == 't') {
        rcc_coroutine_exception_protocol_stage = 1;
        rcc_coroutine_exception_throw_from_awaiter_destructor = 1;
        rcc_coroutine_protocol_throw();
        return 98;
    }

    rcc_coroutine_exception_unhandled_count = 0;
    rcc_coroutine_exception_caught_value = 0;
    rcc_coroutine_exception_local_destroy_count = 0;
    rcc_coroutine_exception_payload_destroy_count = 0;
    rcc_coroutine_exception_protocol_stage = 0;
    rcc_coroutine_exception_throw_from_awaiter_destructor = 0;
    rcc_coroutine_exception_awaiter_destroy_count = 0;
    rcc_coroutine_exception_last_frame = NULL;

    rcc_coroutine_body_throw();
    CHECK(++expected_unhandled == rcc_coroutine_exception_unhandled_count, 11);

    rcc_coroutine_initializer_throw();
    CHECK(++expected_unhandled == rcc_coroutine_exception_unhandled_count, 12);

    rcc_coroutine_caught_throw();
    CHECK(rcc_coroutine_exception_caught_value == 8, 13);
    CHECK(expected_unhandled == rcc_coroutine_exception_unhandled_count, 14);

    rcc_coroutine_throw_after_suspend();
    CHECK(rcc_coroutine_exception_last_frame != NULL, 15);
    CHECK(rcc_coroutine_exception_local_destroy_count == 0, 16);
    rin_coro_resume(rcc_coroutine_exception_last_frame);
    rcc_coroutine_exception_last_frame = NULL;
    CHECK(++expected_unhandled == rcc_coroutine_exception_unhandled_count, 17);
    CHECK(rcc_coroutine_exception_local_destroy_count == 1, 18);

    rcc_coroutine_throw_class_after_suspend();
    CHECK(rcc_coroutine_exception_last_frame != NULL, 19);
    CHECK(rcc_coroutine_exception_payload_destroy_count == 0, 20);
    rin_coro_resume(rcc_coroutine_exception_last_frame);
    rcc_coroutine_exception_last_frame = NULL;
    CHECK(++expected_unhandled == rcc_coroutine_exception_unhandled_count, 21);
    CHECK(rcc_coroutine_exception_payload_destroy_count == 1, 22);

    for (int stage = 1; stage <= 3; ++stage) {
        int previous_destroy_count =
            rcc_coroutine_exception_awaiter_destroy_count;
        rcc_coroutine_exception_protocol_stage = stage;
        rcc_coroutine_protocol_throw();
        CHECK(++expected_unhandled == rcc_coroutine_exception_unhandled_count,
              23 + stage);
        CHECK(rcc_coroutine_exception_awaiter_destroy_count ==
                  previous_destroy_count + 1,
              26 + stage);
    }

    rcc_coroutine_exception_protocol_stage = 0;
    rcc_coroutine_exception_throw_from_awaiter_destructor = 0;
    rcc_coroutine_exception_caught_after_suspend = 0;
    rcc_coroutine_try_across_suspend();
    CHECK(rcc_coroutine_exception_last_frame != NULL, 32);
    rin_coro_resume(rcc_coroutine_exception_last_frame);
    rcc_coroutine_exception_last_frame = NULL;
    CHECK(rcc_coroutine_exception_caught_after_suspend == 97, 33);
    CHECK(expected_unhandled == rcc_coroutine_exception_unhandled_count, 34);

    rcc_coroutine_exception_last_frame = NULL;
    rcc_coroutine_exception_caught_after_suspend = 0;
    rcc_coroutine_try_co_return();
    CHECK(rcc_coroutine_exception_last_frame != NULL, 35);
    rin_coro_resume(rcc_coroutine_exception_last_frame);
    rcc_coroutine_exception_last_frame = NULL;
    CHECK(rcc_coroutine_exception_caught_after_suspend == 0, 36);
    CHECK(expected_unhandled == rcc_coroutine_exception_unhandled_count, 37);

    rcc_coroutine_exception_last_frame = NULL;
    rcc_coroutine_exception_caught_after_suspend = 0;
    rcc_coroutine_nested_try_across_suspend();
    CHECK(rcc_coroutine_exception_last_frame != NULL, 38);
    rin_coro_resume(rcc_coroutine_exception_last_frame);
    rin_coro_resume(rcc_coroutine_exception_last_frame);
    rin_coro_resume(rcc_coroutine_exception_last_frame);
    rcc_coroutine_exception_last_frame = NULL;
    CHECK(rcc_coroutine_exception_caught_after_suspend == 98, 39);
    CHECK(expected_unhandled == rcc_coroutine_exception_unhandled_count, 40);

    rcc_coroutine_exception_last_frame = NULL;
    rcc_coroutine_exception_caught_after_suspend = 0;
    rcc_coroutine_exception_local_destroy_count = 0;
    rcc_coroutine_try_cleanup_across_suspend();
    CHECK(rcc_coroutine_exception_last_frame != NULL, 41);
    CHECK(rcc_coroutine_exception_local_destroy_count == 0, 42);
    rin_coro_resume(rcc_coroutine_exception_last_frame);
    rcc_coroutine_exception_last_frame = NULL;
    CHECK(rcc_coroutine_exception_caught_after_suspend == 99, 43);
    CHECK(rcc_coroutine_exception_local_destroy_count == 1, 44);
    CHECK(expected_unhandled == rcc_coroutine_exception_unhandled_count, 45);

    rcc_coroutine_throwing_awaiter_initializer();
    CHECK(++expected_unhandled == rcc_coroutine_exception_unhandled_count, 30);

    rcc_coroutine_throwing_awaiter_constructor();
    CHECK(++expected_unhandled == rcc_coroutine_exception_unhandled_count, 31);

    rcc_coroutine_exception_last_frame = NULL;
    rcc_coroutine_exception_tracked_awaiter_destroy_count = 0;
    rcc_coroutine_throwing_second_awaiter_initializer();
    CHECK(rcc_coroutine_exception_last_frame != NULL, 46);
    CHECK(rcc_coroutine_exception_tracked_awaiter_destroy_count == 0, 47);
    rin_coro_resume(rcc_coroutine_exception_last_frame);
    rcc_coroutine_exception_last_frame = NULL;
    CHECK(++expected_unhandled == rcc_coroutine_exception_unhandled_count, 48);
    CHECK(rcc_coroutine_exception_tracked_awaiter_destroy_count == 1, 49);
    return 0;
}
