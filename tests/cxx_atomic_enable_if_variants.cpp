/* Regression: the three enable_if variants of a member function template (integral lock-free, integral non-lock-free, floating) must stay distinct through speculative instantiation.  A variant first instantiated inside a suppressed probe must not poison the instance cache and become viable at the real call. */
namespace std {
template<typename T, T v> struct integral_constant_h {
    static constexpr T value = v;
    using type = integral_constant_h;
};
using true_h = integral_constant_h<bool, true>;
using false_h = integral_constant_h<bool, false>;

template<bool C, typename T = void> struct enable_if_h {};
template<typename T> struct enable_if_h<true, T> { using type = T; };

template<typename T> struct is_integral_h : false_h {};
template<> struct is_integral_h<int> : true_h {};
template<> struct is_integral_h<unsigned long> : true_h {};

template<typename T, typename U> struct is_same_h : false_h {};
template<typename T> struct is_same_h<T, T> : true_h {};

template<typename T> struct is_floating_h : false_h {};
template<> struct is_floating_h<double> : true_h {};

template<typename T>
struct is_trivially_copyable_h
    : integral_constant_h<bool, __is_trivially_copyable(T)> {};

template<typename T>
struct is_lock_free_size_h
    : integral_constant_h<bool, sizeof(T) == 1 || sizeof(T) == 2 ||
                                     sizeof(T) == 4 || sizeof(T) == 8> {};

template<typename T>
struct is_lock_free_type_h
    : integral_constant_h<bool, is_trivially_copyable_h<T>::value &&
                                     is_lock_free_size_h<T>::value> {};

template<typename T> struct atomic_h {
    T value_{};
    template<typename U>
    typename enable_if_h<is_integral_h<U>::value && !is_same_h<U, bool>::value &&
                             is_lock_free_type_h<U>::value,
                         T>::type
    fetch_add(U arg) {
        return (T)(value_ + (T)arg);
    }
    template<typename U>
    typename enable_if_h<is_integral_h<U>::value && !is_same_h<U, bool>::value &&
                             !is_lock_free_type_h<U>::value,
                         U>::type
    fetch_add(U arg) {
        return arg;
    }
    template<typename U>
    typename enable_if_h<is_floating_h<U>::value, U>::type
    fetch_add(U arg) {
        return arg;
    }
};
} // namespace std

int main() {
    std::atomic_h<unsigned long> a;
    return (int)a.fetch_add(1);
}
