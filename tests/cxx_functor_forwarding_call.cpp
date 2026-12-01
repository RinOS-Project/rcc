/* Regression: calling a functor through a forwarding-reference
 * function parameter must unwrap the reference before looking for
 * operator() on the parameter's type. */
struct functor {
    int v = 0;
    bool operator()() { v = 1; return true; }
};

template<class P>
void wait_it(P&& p) noexcept {
    while (p()) {
    }
}

int main() {
    functor f;
    wait_it(f);
    return f.v;
}
