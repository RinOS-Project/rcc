/* Regression: a qualified call to a static member function template
 * (ops::load(...)) must deduce/substitute the member template instead
 * of binding the call to the unsubstituted pattern declaration.  Covers
 * a plain class owner, a namespace-nested owner, and a class template
 * specialization owner spelled through a dependent non-type argument
 * (ops<sizeof(T*)>), as in the atomic storage operations. */
struct ops {
    template<typename T> static T load(T p) noexcept { return p; }
};

namespace d {
template<unsigned long N> struct spec_ops;
template<> struct spec_ops<4> {
    template<typename T> static T load(const volatile T* p) noexcept { return T(); }
    template<typename T> static T exchange(volatile T* p, T v) noexcept { return v; }
};
template<> struct spec_ops<8> {
    template<typename T> static T load(const volatile T* p) noexcept { return T(); }
    template<typename T> static T exchange(volatile T* p, T v) noexcept { return v; }
};
} // namespace d

template<typename T>
struct atom_ptr {
    alignas(sizeof(T*)) unsigned char storage_[sizeof(T*)];
    T* load() const noexcept {
        unsigned long raw = d::spec_ops<sizeof(T*)>::load(
            reinterpret_cast<const volatile unsigned long*>(storage_));
        return reinterpret_cast<T*>(raw);
    }
    T* exchange(T* desired) noexcept {
        return reinterpret_cast<T*>(
            d::spec_ops<sizeof(T*)>::exchange(
                reinterpret_cast<volatile unsigned long*>(storage_),
                reinterpret_cast<unsigned long>(desired)));
    }
};

int main() {
    unsigned long raw = ops::load(42ul);
    atom_ptr<int> a;
    int x = 0;
    int* p = a.exchange(&x);
    int* q = a.load();
    return (int)raw + ((p == q) ? 0 : 1);
}
