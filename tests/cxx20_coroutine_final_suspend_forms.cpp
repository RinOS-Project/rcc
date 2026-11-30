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
int rcc_coroutine_final_void_resume_count;
int rcc_coroutine_final_void_destroy_count;
void* rcc_coroutine_final_void_last_frame;
int rcc_coroutine_final_handle_resume_count;
int rcc_coroutine_final_handle_destroy_count;
void* rcc_coroutine_final_handle_last_frame;
void* rin_coro_handle_from_promise(void* promise);
void* rin_coro_noop_frame_address(void);
}

static std::coroutine_handle<void> rcc_coroutine_final_handle_from_address(
    void* address) noexcept {
    std::coroutine_handle<void> handle;
    handle.frame = address;
    return handle;
}

struct rcc_coroutine_final_initial_awaiter {
    bool await_ready() const noexcept { return false; }
    template<class Promise>
    std::coroutine_handle<void> await_suspend(
        std::coroutine_handle<Promise>) const noexcept {
        return rcc_coroutine_final_handle_from_address(
            rin_coro_noop_frame_address());
    }
    void await_resume() const noexcept {}
};

struct rcc_coroutine_final_void_task;
struct rcc_coroutine_final_handle_task;

struct rcc_coroutine_final_void_awaiter {
    ~rcc_coroutine_final_void_awaiter() noexcept {
        ++rcc_coroutine_final_void_destroy_count;
    }
    bool await_ready() const noexcept { return false; }
    template<class Promise>
    void await_suspend(std::coroutine_handle<Promise>) const noexcept {}
    void await_resume() const noexcept {
        ++rcc_coroutine_final_void_resume_count;
    }
};

struct rcc_coroutine_final_handle_awaiter {
    ~rcc_coroutine_final_handle_awaiter() noexcept {
        ++rcc_coroutine_final_handle_destroy_count;
    }
    bool await_ready() const noexcept { return false; }
    template<class Promise>
    std::coroutine_handle<void> await_suspend(
        std::coroutine_handle<Promise>) const noexcept {
        return rcc_coroutine_final_handle_from_address(
            rin_coro_noop_frame_address());
    }
    void await_resume() const noexcept {
        ++rcc_coroutine_final_handle_resume_count;
    }
};

struct rcc_coroutine_final_void_promise {
    rcc_coroutine_final_void_task get_return_object() noexcept;
    rcc_coroutine_final_initial_awaiter initial_suspend() noexcept {
        return {};
    }
    rcc_coroutine_final_void_awaiter final_suspend() noexcept { return {}; }
    void return_void() noexcept {}
    void unhandled_exception() noexcept {}
};

struct rcc_coroutine_final_handle_promise {
    rcc_coroutine_final_handle_task get_return_object() noexcept;
    rcc_coroutine_final_initial_awaiter initial_suspend() noexcept {
        return {};
    }
    rcc_coroutine_final_handle_awaiter final_suspend() noexcept {
        return {};
    }
    void return_void() noexcept {}
    void unhandled_exception() noexcept {}
};

struct rcc_coroutine_final_void_task {
    using promise_type = rcc_coroutine_final_void_promise;
    int value;
};

struct rcc_coroutine_final_handle_task {
    using promise_type = rcc_coroutine_final_handle_promise;
    int value;
};

rcc_coroutine_final_void_task
rcc_coroutine_final_void_promise::get_return_object() noexcept {
    rcc_coroutine_final_void_last_frame =
        rin_coro_handle_from_promise(this);
    return {0};
}

rcc_coroutine_final_handle_task
rcc_coroutine_final_handle_promise::get_return_object() noexcept {
    rcc_coroutine_final_handle_last_frame =
        rin_coro_handle_from_promise(this);
    return {0};
}

namespace std {
template<class Return, class... Args>
struct coroutine_traits {
    using promise_type = typename Return::promise_type;
};
}

extern "C" rcc_coroutine_final_void_task
rcc_coroutine_final_suspend_void(int) {
    co_return;
}

extern "C" rcc_coroutine_final_handle_task
rcc_coroutine_final_suspend_handle() {
    co_return;
}
