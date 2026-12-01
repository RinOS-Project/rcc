/* Regression: a temporary produced by a converting constructor --
 * plain or a constructor template -- may bind to a const lvalue
 * reference parameter.  The user-defined conversion sequence (rank 3)
 * must be accepted by the reference-binding conversion rank, and
 * constructor templates must participate in the converting-constructor
 * search.
 *
 * Syntax-only in the Makefile target: code generation for a
 * preselected construction node with a non-template constructor
 * segfaults in codegen64 (pre-existing on the by-value conversion
 * path as well; the constructor-template case compiles). */
template<typename Rep> struct dur {
    Rep rep_;
    constexpr dur() : rep_(0) {}
    constexpr explicit dur(Rep r) : rep_(r) {}
    template<typename Rep2>
    constexpr dur(const dur<Rep2>& d) : rep_(static_cast<Rep>(d.count())) {}
    constexpr Rep count() const { return rep_; }
};

void take_tmpl(const dur<long long>& d) { (void)d.count(); }

struct dur_s {
    long long rep_;
    constexpr dur_s() : rep_(0) {}
    constexpr explicit dur_s(long long r) : rep_(r) {}
    constexpr long long count() const { return rep_; }
};

struct dur_m {
    long long rep_;
    constexpr dur_m() : rep_(0) {}
    constexpr dur_m(dur_s d) : rep_(d.count() * 1000) {}
    constexpr long long count() const { return rep_; }
};

void take_plain(const dur_m& d) { (void)d.count(); }

int main() {
    dur<int> x(3);
    take_tmpl(x);
    dur_s y(3);
    take_plain(y);
    return 0;
}
