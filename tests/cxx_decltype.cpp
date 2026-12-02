struct DecltypePair {
    int left;
    int right;
};

extern "C" int decltype_factory(void) {
    return 42;
}

template <typename T> struct DependentBox { T item; T* ptr; };
template <typename T> struct DependentHolder { DependentBox<T> box; };

template <typename T> int dependent_member_item_size() {
    DependentBox<T> b;
    decltype(b.item) x = 1;
    return (int)sizeof(x);
}

template <typename T> int dependent_member_pointer_size() {
    DependentBox<T> b;
    decltype(b.ptr) p = nullptr;
    return (int)sizeof(p);
}

template <typename T> int dependent_member_through_pointer_size() {
    DependentBox<T>* pb = nullptr;
    using member_type = decltype(pb->item);
    return (int)sizeof(member_type);
}

template <typename T> int dependent_member_chain_size() {
    DependentHolder<T> h;
    decltype(h.box.item) x = 1;
    return (int)sizeof(x);
}

template <typename T> int dependent_member_class_size() {
    DependentHolder<T> h;
    using box_type = decltype(h.box);
    return (int)sizeof(box_type);
}

template <typename T> int dependent_member_parenthesized_size() {
    DependentBox<T> b;
    decltype((b.item)) r = b.item;
    return (int)sizeof(r);
}

template <typename T> struct DependentGetter {
    T value;
    T get() const { return value; }
    T* pointer() const { return const_cast<T*>(&value); }
};

template <typename T> int dependent_member_call_size() {
    DependentGetter<T> g{};
    decltype(g.get()) x = 1;
    return (int)sizeof(x);
}

template <typename T> int dependent_member_call_pointer_size() {
    DependentGetter<T> g{};
    decltype(g.pointer()) p = nullptr;
    return (int)sizeof(p);
}

template <typename T> struct DependentConverter {
    T value;
    template <typename U> U as() const { return (U)value; }
};

template <typename T> int dependent_member_template_call_size() {
    DependentConverter<T> c{};
    decltype(c.template as<long>()) x = 1;
    return (int)sizeof(x);
}

static int dependent_member_decltype_probe(void) {
    return dependent_member_item_size<short>() == (int)sizeof(short) &&
           dependent_member_pointer_size<short>() == (int)sizeof(short*) &&
           dependent_member_through_pointer_size<short>() == (int)sizeof(short) &&
           dependent_member_chain_size<short>() == (int)sizeof(short) &&
           dependent_member_class_size<short>() == (int)sizeof(DependentBox<short>) &&
           dependent_member_parenthesized_size<short>() == (int)sizeof(short) &&
           dependent_member_call_size<short>() == (int)sizeof(short) &&
           dependent_member_call_pointer_size<short>() == (int)sizeof(short*) &&
           dependent_member_template_call_size<short>() == (int)sizeof(long)
               ? 0
               : 1;
}

extern "C" int probe_decltype(void) {
    if (dependent_member_decltype_probe() != 0) return 1;
    int value = 41;
    int* pointer = &value;
    DecltypePair pair = { 7, 9 };
    decltype(value) copy = value + 1;
    decltype((value)) reference = copy;
    decltype(*pointer) dereferenced = value;
    decltype(pair.left) member = pair.right;
    decltype(decltype_factory()) returned = decltype_factory();
    decltype((decltype_factory())) grouped_return = decltype_factory();
    decltype(value + 1) arithmetic = value + 1;
    decltype(value == 41) comparison = false;
    decltype(value ? value : copy) conditional = value;
    reference += 1;
    dereferenced += 1;
    member += 2;
    return value == 42 && copy == 43 && member == 11 && dereferenced == 42 &&
                   arithmetic == 42 && !comparison && conditional == 42 &&
                   pair.right == 9 && returned == 42 && grouped_return == 42
               ? 0
               : 1;
}
