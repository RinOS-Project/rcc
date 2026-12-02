/* Regression: a template-id spelled with fewer arguments than the
 * template has parameters carries the trailing default in its stored
 * argument list.  The default (here `Overflow`) is written in the
 * nested template's own context and must be evaluated with the nested
 * arguments already substituted, not with the outer template's
 * bindings, when the outer template's member initializer is cloned.
 * Otherwise the member's class stays dependent and reading its static
 * value as a non-type argument fails. */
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

template<unsigned long long A, unsigned long long B> struct lcm_h {
    static constexpr unsigned long long value =
        product_h<A / gcd_u_h<A, B>::value, B>::value;
};

template<long long N, unsigned long long D> struct ratio_h {
    static constexpr long long num = N;
    static constexpr unsigned long long den = D;
};

using one = ratio_h<86400, lcm_h<1, 1>::value>;
static_assert(one::den == 1, "lcm 1 1");
using twelve = ratio_h<1, lcm_h<4, 6>::value>;
static_assert(twelve::den == 12, "lcm 4 6");

int main() { return (int)one::den; }
