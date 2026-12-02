/* Regression (end to end): duration - duration through a chrono-style
 * common_type specialization.  The operator's trailing return type
 * instantiates common_type<duration, duration>, whose specialization
 * builds a ratio from gcd/lcm member values; every layer of that
 * chain previously failed in a different place (dependent-base
 * partial-spec substitution, defaulted non-type argument evaluation,
 * own-static member folding, and operator candidate binding). */
template<long long A, long long B> struct gcd_h {
    static constexpr long long value = gcd_h<B, A % B>::value;
};
template<long long A> struct gcd_h<A, 0> {
    static constexpr long long value = A < 0 ? -A : A;
};
template<long long B> struct gcd_h<0, B> {
    static constexpr long long value = B < 0 ? -B : B;
};
template<> struct gcd_h<0, 0> { static constexpr long long value = 1; };

template<unsigned long long A, unsigned long long B> struct gcd_u_h {
    static constexpr unsigned long long value = gcd_u_h<B, A % B>::value;
};
template<unsigned long long A> struct gcd_u_h<A, 0> {
    static constexpr unsigned long long value = A;
};
template<unsigned long long Left, unsigned long long Right,
         bool Overflow = (Right != 0 &&
                          Left > 18446744073709551615ull / Right)>
struct product_h;
template<unsigned long long Left, unsigned long long Right>
struct product_h<Left, Right, false> {
    static constexpr unsigned long long value = Left * Right;
};
template<long long A, long long B> struct lcm_h {
    static constexpr long long value = (long long)product_h<
        (unsigned long long)(A < 0 ? -A : A) /
            (unsigned long long)gcd_h<A, B>::value,
        (unsigned long long)(B < 0 ? -B : B)>::value;
};

template<long long N, long long D> struct ratio_h {
    static constexpr long long na = N < 0 ? -N : N;
    static constexpr long long da = D < 0 ? -D : D;
    static constexpr long long g = gcd_h<na, da>::value;
    static constexpr long long num = na / g;
    static constexpr long long den = da / g;
    using type = ratio_h<num, den>;
};

template<typename T, typename U> struct is_same_h {
    static constexpr bool value = false;
};
template<typename T> struct is_same_h<T, T> {
    static constexpr bool value = true;
};

template<typename... Ts> struct common_type_h;
template<typename T> struct common_type_h<T> { using type = T; };
template<typename T, typename U> struct common_type_h<T, U> {
    using type = decltype(true ? T() : U());
};
template<typename... Ts>
using common_type_t_h = typename common_type_h<Ts...>::type;

template<typename Rep, typename Period> struct duration_h {
    using rep = Rep;
    Rep rep_;
    constexpr duration_h() : rep_(0) {}
    constexpr duration_h(Rep r) : rep_(r) {}
    constexpr Rep count() const { return rep_; }
};

template<typename Rep1, typename Period1, typename Rep2, typename Period2>
struct common_type_h<duration_h<Rep1, Period1>, duration_h<Rep2, Period2>> {
    using type = duration_h<
        common_type_t_h<Rep1, Rep2>,
        typename ratio_h<gcd_h<Period1::num, Period2::num>::value,
                         lcm_h<Period1::den, Period2::den>::value>::type>;
};

template<typename Rep1, typename Period1, typename Rep2, typename Period2>
constexpr common_type_t_h<duration_h<Rep1, Period1>,
                          duration_h<Rep2, Period2>>
operator-(const duration_h<Rep1, Period1>& lhs,
          const duration_h<Rep2, Period2>& rhs) {
    using result = common_type_t_h<duration_h<Rep1, Period1>,
                                   duration_h<Rep2, Period2>>;
    return result{static_cast<typename result::rep>(
        lhs.count() - rhs.count())};
}

using days_h = duration_h<long long, ratio_h<86400, 1>>;
static_assert(is_same_h<common_type_t_h<days_h, days_h>, days_h>::value,
              "common_type of days with itself");

int main() {
    auto left = days_h{5};
    auto right = days_h{2};
    auto diff = left - right;
    return diff.count() == 3 ? 0 : 1;
}
