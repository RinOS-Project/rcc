/* Regression: instantiating a class template whose base is a dependent
 * class-template-id must SFINAE-reject a partial specialization whose
 * argument list mentions enable_if<false>::type, not hard-error while
 * substituting the dependent pattern.  Naming the same specialization
 * with concrete arguments directly always worked; the dependent-base
 * path did not. */
template<bool C, typename T = void> struct enable_if_h {};
template<typename T> struct enable_if_h<true, T> { using type = T; };
template<bool C, typename T = void>
using enable_if_t_h = typename enable_if_h<C, T>::type;

template<typename T, typename U> struct is_same_h {
    static constexpr bool value = false;
};
template<typename T> struct is_same_h<T, T> {
    static constexpr bool value = true;
};

template<typename T, typename U, typename = void> struct cdi_h {
    using type = T;
};
template<typename T, typename U>
struct cdi_h<T, U, enable_if_t_h<!is_same_h<T, U>::value>> {
    using type = U;
};

template<typename T, typename U> struct wrap3_h : cdi_h<T, U> {};

using same_t = typename wrap3_h<int, int>::type;
using diff_t = typename wrap3_h<int, long>::type;
static_assert(is_same_h<same_t, int>::value, "same picks primary");
static_assert(is_same_h<diff_t, long>::value, "diff picks spec");

int main() { return 0; }
