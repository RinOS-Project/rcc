/* SPDX-License-Identifier: Apache-2.0 */

namespace std {
template<class Promise = void> struct coroutine_handle;

template<> struct coroutine_handle<void> {
    void* frame;
};

template<class Promise> struct coroutine_handle : coroutine_handle<void> {};

template<class Return, class... Args> struct coroutine_traits;
}

extern "C" {
void* rcc_coroutine_reference_last_frame;
int rcc_coroutine_reference_local_result;
int rcc_coroutine_reference_parameter_result;
int rcc_coroutine_reference_local_destroy_count;
int rcc_coroutine_reference_union_result;
int rcc_coroutine_reference_throwing_destructor_started;
}

extern "C" void* rin_coro_handle_from_promise(void* promise);

struct rcc_coroutine_reference_ready_awaiter {
    bool await_ready() const noexcept { return true; }
    template<class Promise>
    void await_suspend(std::coroutine_handle<Promise>) const noexcept {}
    void await_resume() const noexcept {}
};

struct rcc_coroutine_reference_value_awaiter {
    int value;
    bool await_ready() const noexcept { return false; }
    template<class Promise>
    void await_suspend(std::coroutine_handle<Promise>) const noexcept {}
    int await_resume() const noexcept { return value; }
};

struct rcc_coroutine_reference_tracked_local {
    int* destroy_count;
    ~rcc_coroutine_reference_tracked_local() noexcept {
        ++*destroy_count;
    }
};

struct rcc_coroutine_reference_throwing_local {
    ~rcc_coroutine_reference_throwing_local() noexcept(false) {
        rcc_coroutine_reference_throwing_destructor_started = 1;
        throw 91;
    }
};

union rcc_coroutine_reference_union {
    unsigned long long wide;
    int small;
};

struct rcc_coroutine_reference_promise {
    void get_return_object() noexcept {
        rcc_coroutine_reference_last_frame =
            rin_coro_handle_from_promise(this);
    }
    rcc_coroutine_reference_ready_awaiter initial_suspend() noexcept {
        return {};
    }
    rcc_coroutine_reference_ready_awaiter final_suspend() noexcept {
        return {};
    }
    void return_void() noexcept {}
    void unhandled_exception() noexcept {}
};

namespace std {
template<class Return, class... Args>
struct coroutine_traits {
    using promise_type = rcc_coroutine_reference_promise;
};
}

extern "C" void rcc_coroutine_reference_to_local() {
    int local = 10;
    int& alias = local;
    co_await rcc_coroutine_reference_value_awaiter{1};
    co_await rcc_coroutine_reference_value_awaiter{2};
    alias += 7;
    rcc_coroutine_reference_local_result = local;
}

extern "C" void rcc_coroutine_reference_to_parameter(int& output) {
    int& alias = output;
    co_await rcc_coroutine_reference_value_awaiter{3};
    alias = 73;
    rcc_coroutine_reference_parameter_result = output;
}

extern "C" void rcc_coroutine_reference_local_lifetime() {
    rcc_coroutine_reference_tracked_local local{
        &rcc_coroutine_reference_local_destroy_count};
    co_await rcc_coroutine_reference_value_awaiter{4};
    co_await rcc_coroutine_reference_value_awaiter{5};
}

extern "C" void rcc_coroutine_reference_union_lifetime() {
    rcc_coroutine_reference_union local{};
    local.wide = 0x1122334455667788ULL;
    co_await rcc_coroutine_reference_value_awaiter{6};
    local.small = 73;
    co_await rcc_coroutine_reference_value_awaiter{7};
    rcc_coroutine_reference_union_result = local.small;
}

extern "C" void rcc_coroutine_reference_throwing_destructor() {
    rcc_coroutine_reference_throwing_local local{};
    co_await rcc_coroutine_reference_value_awaiter{8};
    throw 92;
    co_return;
}
