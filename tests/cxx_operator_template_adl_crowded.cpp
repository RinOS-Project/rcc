/* Regression: a binary operator expression whose non-member overload
 * set mixes several concrete declarations (found by ordinary lookup
 * and ADL) with exactly one viable function template instance must
 * still resolve to the instance.  Template instances are invisible to
 * the lookup that call analysis repeats on a bare identifier, so the
 * operator rewrite has to bind the call to the instance it selected;
 * with a crowded overload set it previously emitted a bare identifier
 * and the call failed with "no matching overload". */
namespace crowded {
struct a1 {}; struct a2 {}; struct a3 {};
struct a4 {}; struct a5 {}; struct a6 {};
int operator-(a1, a1);
int operator-(a2, a2);
int operator-(a3, a3);
int operator-(a4, a4);
int operator-(a5, a5);
int operator-(a6, a6);

template<typename T> struct wrap_h { T value; };
template<typename T>
wrap_h<T> operator-(wrap_h<T> lhs, wrap_h<T> rhs) {
    return wrap_h<T>{lhs.value - rhs.value};
}
} // namespace crowded

int main() {
    crowded::wrap_h<int> x{7}, y{2};
    auto z = x - y;
    return z.value == 5 ? 0 : 1;
}
