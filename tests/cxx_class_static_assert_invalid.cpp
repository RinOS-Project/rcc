template <int Value>
struct DependentClassScopeAssertion {
    static_assert(Value > 0, "Value must be positive");
};

DependentClassScopeAssertion<0> invalid_instance;
