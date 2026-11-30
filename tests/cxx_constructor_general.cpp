class GeneralConstructor {
public:
    int value;

    GeneralConstructor(int input) : value(input) {
        int delta = input + 1;
        if (delta > 0) {
            value += delta;
        } else {
            value = 0;
        }
    }
};

class TemplateConstructor {
public:
    int value;

    template <typename T>
    TemplateConstructor(T input) {
        int adjusted = input + 2;
        if (adjusted > 0) {
            value = adjusted;
        } else {
            value = 0;
        }
    }
};

class NormalizedTemplateConstructor {
public:
    int value;

    template <typename T>
    NormalizedTemplateConstructor(T input) {
        value = input;
    }
};

class TemplateMemberInitializer {
public:
    int value;

    template <typename T>
    TemplateMemberInitializer(T input) : value(input + sizeof(T)) {}
};

class TemplateBaseInitializerBase {
public:
    int value;

    explicit TemplateBaseInitializerBase(int input) : value(input) {}
};

class TemplateBaseInitializerDerived : public TemplateBaseInitializerBase {
public:
    template <typename T>
    TemplateBaseInitializerDerived(T input)
        : TemplateBaseInitializerBase(input + sizeof(T)) {}
};

template<typename T>
class ExplicitSpecializationBase {
public:
    int value;

    ExplicitSpecializationBase() : value(1) {}
};

template<>
class ExplicitSpecializationBase<void> {
public:
    int value;

    ExplicitSpecializationBase() : value(40) {}
};

template<typename T>
class DerivedFromExplicitSpecialization
    : public ExplicitSpecializationBase<void> {
public:
    int own_value;

    explicit DerivedFromExplicitSpecialization(int input)
        : ExplicitSpecializationBase<void>(), own_value(input) {}

    int total() const {
        return value + own_value;
    }
};

static_assert(__is_constructible(TemplateConstructor, int),
              "constructor-template body does not affect viability");
static_assert(__is_constructible(TemplateMemberInitializer, int),
              "constructor-template member initializer does not affect viability");
static_assert(__is_constructible(TemplateBaseInitializerDerived, int),
              "constructor-template base initializer does not affect viability");
static_assert(__is_constructible(DerivedFromExplicitSpecialization<int>, int),
              "class-template bases use constructors from explicit specializations");

int main() {
    GeneralConstructor object(3);
    TemplateConstructor templated{5};
    NormalizedTemplateConstructor normalized{9};
    TemplateConstructor parenthesized(4);
    NormalizedTemplateConstructor normalized_parenthesized(11);
    TemplateConstructor functional_cast = TemplateConstructor(2);
    TemplateMemberInitializer member_initializer{13};
    TemplateMemberInitializer member_initializer_parenthesized(17);
    TemplateMemberInitializer member_initializer_char{'A'};
    TemplateBaseInitializerDerived base_initializer{23};
    TemplateBaseInitializerDerived base_initializer_char('A');
    DerivedFromExplicitSpecialization<int> explicit_specialization_base(2);
    return object.value == 7 && templated.value == 7 &&
                   normalized.value == 9 && parenthesized.value == 6 &&
                   normalized_parenthesized.value == 11 &&
                   functional_cast.value == 4 &&
                   member_initializer.value == 17 &&
                   member_initializer_parenthesized.value == 21 &&
                   member_initializer_char.value == 66 &&
                   base_initializer.value == 27 &&
                   base_initializer_char.value == 66 &&
                   explicit_specialization_base.total() == 42
        ? 0
        : 1;
}
