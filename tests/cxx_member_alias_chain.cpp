/* Regression: a member alias whose target is a dependent nested type
 * (typename step_h<T>::type) keeps the whole member chain when a
 * further nested name is taken from it (typename step::remainder);
 * flattening the chain onto the intermediate alias loses the ::type
 * segment. */
template<typename A, typename B> struct is_same_h {
    static constexpr bool value = false;
};
template<typename A> struct is_same_h<A, A> {
    static constexpr bool value = true;
};

template<typename T> struct impl_b { using remainder = T; };
template<typename T> struct step_h { using type = impl_b<T>; };

template<typename T> struct bits_h {
    using step = typename step_h<T>::type;
    using r = typename step::remainder;
    using type = r;
};

static_assert(is_same_h<typename bits_h<int>::type, int>::value,
              "bits type is int");
static_assert(is_same_h<typename bits_h<int>::step, impl_b<int>>::value,
              "bits step");

int main() { return 0; }
