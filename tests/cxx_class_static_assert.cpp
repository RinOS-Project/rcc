struct ClassScopeAssertion {
    static_assert(sizeof(int) == 4, "RinOS int has a 32-bit ABI");
    int value;
};

struct ClassScopeConstantAssertion {
    static constexpr int value = 7;
    static_assert(value == 7, "previous class member is visible");
};

template <int Value>
struct DependentClassScopeAssertion {
    static_assert(Value > 0, "Value must be positive");
    int value;
};

template <typename T>
struct DependentTypeClassScopeAssertion {
    static_assert(sizeof(T) > 0, "T must be complete");
};

ClassScopeAssertion class_scope_assertion;
DependentClassScopeAssertion<1> dependent_class_scope_assertion;
DependentTypeClassScopeAssertion<int> dependent_type_class_scope_assertion;

int main() {
    return class_scope_assertion.value +
           dependent_class_scope_assertion.value +
           ClassScopeConstantAssertion::value;
}
