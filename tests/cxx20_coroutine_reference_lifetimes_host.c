/* SPDX-License-Identifier: Apache-2.0 */

extern void* rcc_coroutine_reference_last_frame;
extern int rcc_coroutine_reference_local_result;
extern int rcc_coroutine_reference_parameter_result;
extern int rcc_coroutine_reference_local_destroy_count;
extern int rcc_coroutine_reference_union_result;
extern int rcc_coroutine_reference_throwing_destructor_started;
extern void rcc_coroutine_reference_to_local(void);
extern void rcc_coroutine_reference_to_parameter(int* output);
extern void rcc_coroutine_reference_local_lifetime(void);
extern void rcc_coroutine_reference_union_lifetime(void);
extern void rcc_coroutine_reference_throwing_destructor(void);
extern void rin_coro_resume(void* frame);
extern void rin_coro_destroy(void* frame);

#define CHECK(condition, failure_code) \
    do { if (!(condition)) return (failure_code); } while (0)

static void finish_reference_coroutine(unsigned resume_count)
{
    void* frame = rcc_coroutine_reference_last_frame;
    for (unsigned index = 0u; index < resume_count; ++index) {
        rin_coro_resume(frame);
    }
    rin_coro_destroy(frame);
    rcc_coroutine_reference_last_frame = 0;
}

int main(int argc, char** argv)
{
    int output = 0;
    if (argc > 1 && argv && argv[1] && argv[1][0] == 't') {
        rcc_coroutine_reference_throwing_destructor_started = 0;
        rcc_coroutine_reference_throwing_destructor();
        if (rcc_coroutine_reference_last_frame) {
            rin_coro_resume(rcc_coroutine_reference_last_frame);
        }
        return rcc_coroutine_reference_throwing_destructor_started ? 99 : 98;
    }
    rcc_coroutine_reference_last_frame = 0;
    rcc_coroutine_reference_local_result = -1;
    rcc_coroutine_reference_to_local();
    CHECK(rcc_coroutine_reference_last_frame != 0, 1);
    finish_reference_coroutine(2u);
    CHECK(rcc_coroutine_reference_local_result == 17, 2);

    rcc_coroutine_reference_last_frame = 0;
    rcc_coroutine_reference_parameter_result = -1;
    rcc_coroutine_reference_to_parameter(&output);
    CHECK(rcc_coroutine_reference_last_frame != 0, 3);
    finish_reference_coroutine(2u);
    CHECK(output == 73, 4);
    CHECK(rcc_coroutine_reference_parameter_result == 73, 5);

    rcc_coroutine_reference_last_frame = 0;
    rcc_coroutine_reference_local_destroy_count = 0;
    rcc_coroutine_reference_local_lifetime();
    CHECK(rcc_coroutine_reference_last_frame != 0, 6);
    CHECK(rcc_coroutine_reference_local_destroy_count == 0, 7);
    rin_coro_resume(rcc_coroutine_reference_last_frame);
    CHECK(rcc_coroutine_reference_local_destroy_count == 0, 8);
    rin_coro_resume(rcc_coroutine_reference_last_frame);
    CHECK(rcc_coroutine_reference_local_destroy_count == 1, 9);
    rin_coro_destroy(rcc_coroutine_reference_last_frame);
    rcc_coroutine_reference_last_frame = 0;

    rcc_coroutine_reference_last_frame = 0;
    rcc_coroutine_reference_union_result = -1;
    rcc_coroutine_reference_union_lifetime();
    CHECK(rcc_coroutine_reference_last_frame != 0, 10);
    rin_coro_resume(rcc_coroutine_reference_last_frame);
    rin_coro_resume(rcc_coroutine_reference_last_frame);
    CHECK(rcc_coroutine_reference_union_result == 73, 11);
    rin_coro_destroy(rcc_coroutine_reference_last_frame);
    rcc_coroutine_reference_last_frame = 0;
    return 0;
}
