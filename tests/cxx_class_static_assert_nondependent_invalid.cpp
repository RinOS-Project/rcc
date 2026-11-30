struct InvalidClassScopeAssertion {
    static_assert(sizeof(int) == 8, "RinOS int is not 64 bits");
};
