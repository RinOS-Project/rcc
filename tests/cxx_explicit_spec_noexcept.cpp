/* Regression: an explicit specialization may tighten the exception
 * specification of a member function relative to the primary template
 * (coroutine_handle<noop_coroutine_promise>::promise() is noexcept
 * while the primary's promise() is not).  Instantiating the primary
 * for the specialized arguments registers its members under the same
 * mangled names; those registrations are counterparts of the
 * specialization's own members, not redeclarations of them. */
extern "C" void* handle_promise_stub(void* handle);

namespace std {

struct noop_promise_h {};

template<typename Promise>
struct handle_h;

template<>
struct handle_h<void> {
    void* handle_ = nullptr;
    handle_h() noexcept = default;
    handle_h(void* h) noexcept : handle_(h) {}
};

template<typename Promise>
struct handle_h : handle_h<void> {
    using handle_h<void>::handle_h;

    static handle_h from_promise(Promise& promise) noexcept {
        handle_h h;
        h.handle_ = &promise;
        return h;
    }

    Promise& promise() const {
        return *static_cast<Promise*>(::handle_promise_stub(handle_));
    }
};

template<>
struct handle_h<noop_promise_h> : handle_h<void> {
    using promise_type = noop_promise_h;

    constexpr explicit operator bool() const noexcept { return true; }
    constexpr bool done() const noexcept { return false; }
    constexpr void resume() const noexcept {}
    constexpr void destroy() const noexcept {}

    noop_promise_h& promise() const noexcept {
        static noop_promise_h promise;
        return promise;
    }

    constexpr void* address() const noexcept { return handle_; }

    handle_h() noexcept { handle_ = nullptr; }
};

} // namespace std

int main() {
    std::handle_h<std::noop_promise_h> h;
    (void)h.promise();
    return h.done() ? 1 : 0;
}
