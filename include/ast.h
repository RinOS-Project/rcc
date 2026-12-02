/*
 * RCC - RinOS C Compiler
 * Abstract Syntax Tree (AST) definitions
 */

#ifndef AST_H
#define AST_H

#include "rcc.h"

/* Forward declarations */
typedef struct Type Type;
typedef struct Expr Expr;
typedef struct CxxCoroutineAwaitPlan CxxCoroutineAwaitPlan;
typedef struct CxxCoroutineLoweringPlan CxxCoroutineLoweringPlan;
typedef struct CxxCoroutineFrameField CxxCoroutineFrameField;
typedef struct Stmt Stmt;
typedef struct Decl Decl;
typedef struct DeclList DeclList;
typedef struct TypeList TypeList;
typedef struct CxxCompoundRequirement CxxCompoundRequirement;
typedef struct GenericAssociation GenericAssociation;
typedef struct TypeMethod TypeMethod;
typedef struct CxxCatch CxxCatch;
typedef struct CxxCleanupPlan CxxCleanupPlan;
typedef struct CxxConditionalXvaluePlan CxxConditionalXvaluePlan;
typedef struct CxxParsedTemplateArgument CxxParsedTemplateArgument;
typedef struct CxxDependentFunctionTemplateCall
    CxxDependentFunctionTemplateCall;
typedef struct TypeOffsetofDesignator TypeOffsetofDesignator;
struct ExprList;
struct Token;
struct CxxClass;
struct CxxMethod;
struct CxxConstructorInfo;
struct CxxNamespace;
struct CxxTemplate;

struct CxxParsedTemplateArgument {
    bool is_type;
    Type* type;
    int64_t value;
    bool value_valid;
    Expr* value_expression;
};

struct CxxDependentFunctionTemplateCall {
    struct CxxTemplate** candidates;
    int candidate_count;
    CxxParsedTemplateArgument** candidate_explicit_arguments;
    int* candidate_explicit_argument_counts;
    bool* candidate_explicit_arguments_valid;
    bool explicit_arguments_specified;
    /* A dependent call whose callee had not been declared yet when the
     * call was parsed (the callee is declared later in the translation
     * unit) has no snapshotted candidates.  Its name and its generically
     * parsed explicit arguments are retained instead; candidates are
     * collected by name when the call is resolved. */
    const char* unresolved_name;
    CxxParsedTemplateArgument* unresolved_explicit_arguments;
    int unresolved_explicit_argument_count;
};

typedef enum {
    TYPE_OFFSETOF_MEMBER,
    TYPE_OFFSETOF_INDEX,
} TypeOffsetofDesignatorKind;

struct TypeOffsetofDesignator {
    TypeOffsetofDesignatorKind kind;
    const char* member_name;
    int64_t index;
    SourceLoc loc;
    TypeOffsetofDesignator* next;
};

/* ═══════════════════════════════════════
 * Type System
 * ═══════════════════════════════════════ */

typedef enum {
    TYPE_VOID,
    TYPE_BOOL,
    TYPE_CHAR,
    TYPE_SHORT,
    TYPE_INT,
    TYPE_LONG,
    TYPE_LLONG,
    TYPE_FLOAT,
    TYPE_DOUBLE,
    TYPE_PTR,
    TYPE_ARRAY,
    TYPE_VECTOR,
    TYPE_FUNC,
    TYPE_STRUCT,
    TYPE_UNION,
    TYPE_ENUM,
    TYPE_NULLPTR,
} TypeKind;

typedef struct TypeField {
    const char* name;
    Type* type;
    int offset;
    /* C bit-field storage metadata.  An unnamed bit-field is represented by
     * layout only and is intentionally absent from the named field list. */
    bool is_bitfield;
    unsigned bit_width;
    unsigned bit_offset;
    /* True when this field is exposed from a virtual-base subobject. */
    bool from_virtual_base;
    /* Origin and in-subobject displacement for fields exposed through a
     * virtual base.  `offset` remains the complete-class layout offset; these
     * fields let member access use the current most-derived vbtable instead. */
    struct CxxClass* virtual_base_owner;
    int virtual_base_member_offset;
    /* C++ default member initializer, if one was declared in the class. */
    Expr* initializer;
    bool is_deprecated;          /* C++ deprecated data member. */
    const char* deprecated_message;
    bool c23_is_maybe_unused;
    /* C++20 [[no_unique_address]] on a non-static data member. */
    bool cxx_no_unique_address;
    /* 0 public/C, 1 protected, 2 private.  Kept numeric here so the common
     * C AST does not depend on the C++ extension header. */
    unsigned char cxx_access;
    /* Class that declared this non-static C++ data member.  Inherited
     * TypeFields retain this owner so `&Derived::inherited_member` has the
     * standard pointer-to-member owner type. */
    struct CxxClass* cxx_declaring_class;
    struct TypeField* next;
} TypeField;

typedef struct TypeParam {
    const char* name;
    Type* type;
    /* Function-type template parameter packs are retained in the type tree. */
    bool is_pack;
    bool is_bitfield;
    unsigned bit_width;
    bool is_static;
    /* Used by C++ class fields; function parameters set this to false. */
    Expr* initializer;
    bool is_deprecated;          /* C++ deprecated data member. */
    const char* deprecated_message;
    /* C++20 [[no_unique_address]] on a class field. */
    bool cxx_no_unique_address;
    /* Promoted member of an anonymous struct/union: the member is
     * named as if it belonged to the enclosing class, but its storage
     * is inside the preceding anonymous-aggregate anchor field. */
    bool cxx_from_anonymous_aggregate;
    unsigned char cxx_access;
    struct TypeParam* next;
} TypeParam;

typedef struct EnumConstantInfo {
    const char* name;
    int64_t value;
    bool is_unsigned;
    bool is_deprecated;
    const char* deprecated_message;
    bool c23_is_maybe_unused;
} EnumConstantInfo;

typedef enum {
    TYPE_METHOD_FIELD,
    TYPE_METHOD_FIELD_EQ_CONSTANT,
    TYPE_METHOD_FIELD_NE_CONSTANT,
    TYPE_METHOD_FIELD_RELEASE,
    TYPE_METHOD_FIELD_CLOSE,
    TYPE_METHOD_FUNCTION,
} TypeMethodKind;

/* C++ ref-qualifiers affect member overload viability and ABI naming. */
typedef enum {
    CXX_REF_QUAL_NONE,
    CXX_REF_QUAL_LVALUE,
    CXX_REF_QUAL_RVALUE,
} CxxRefQualifier;

/* A structurally validated C++ zero-argument method that can be expanded by
 * the common backend without exposing private representation as a member. */
struct TypeMethod {
    const char* name;
    Type* return_type;
    TypeField* field;
    Decl* function_decl; /* Non-NULL for a lowered ordinary C++ method. */
    /* Source declaration for a validated inline lowering.  Inline accessors
     * have no emitted function declaration, but their exception
     * specification still has to be resolved at the call site. */
    Decl* source_decl;
    TypeMethodKind kind;
    int64_t constant;
    const char* cleanup_function;
    TypeField* result_field;
    int64_t success_constant;
    unsigned char cxx_access;
    /* Class whose inheritance path determines the effective access of an
     * inherited method; NULL keeps the source declaration's owner. */
    struct CxxClass* cxx_access_owner;
    bool is_explicit;
    struct CxxTemplate* cxx_member_template;
    struct CxxConstructorInfo* cxx_constructor_info;
    /* Preserve declaration status on a materialized member-function-template
     * candidate so semantic probes can apply deleted/defaulted rules without
     * re-reading the dependent source declaration. */
    bool is_deleted;
    bool is_defaulted;
    bool is_noexcept;
    CxxRefQualifier ref_qualifier;
    /* For a lowered member function, identify the object type expected by
     * the ABI and the byte adjustment needed to reach it from the lookup
     * object's address.  Ordinary methods use adjustment zero; inherited
     * methods retain their base owner here. */
    Type* this_owner;
    int this_adjustment;
    bool is_virtual;
    int vtable_index;
    const char* vtable_symbol;
    TypeMethod* next;
};

struct Type {
    TypeKind kind;
    int size;           /* Size in bytes */
    int align;          /* Alignment */
    /* C99 complex values use a two-member aggregate for storage and ABI
     * classification while retaining their arithmetic type identity. */
    bool is_complex;
    /* RinOS gives long double double's binary64 representation and calling
     * convention while retaining a distinct C type and rank. */
    bool is_long_double;
    Type* complex_component_type;
    bool has_explicit_alignment;
    /* GCC __may_alias__ type attribute: accesses through this type may alias
     * objects with otherwise incompatible effective types. */
    bool may_alias;
    /* Deferred C++ alignas expression in a class-template field type. */
    Expr* cxx_dependent_alignment_expr;
    bool is_unsigned;
    /* C23 bit-precise integer types keep their semantic width separately
     * from the byte-sized storage and ABI alignment selected by RinCompiler. */
    bool is_bit_precise;
    unsigned bit_width;
    /* Integer character types retain distinct C/C++ identities despite
     * sharing their underlying integer representation. */
    bool is_plain_char;
    bool is_char8;
    bool is_wchar;
    bool is_char16;
    bool is_char32;
    bool is_const;
    bool is_volatile;
    bool is_atomic;          /* C17 _Atomic-qualified scalar object type. */
    bool is_nodiscard;       /* C23/C++ nodiscard return-type attribute. */
    const char* nodiscard_message;
    bool c23_tag_is_maybe_unused;
    bool c23_tag_is_deprecated;
    const char* c23_tag_deprecated_message;
    bool is_restrict;
    bool is_reference;        /* C++ lvalue/rvalue reference ABI carrier. */
    bool is_rvalue_reference;
    /* Function-type qualifiers retained for C++ member-function pointers. */
    bool function_is_noexcept;
    /* C23 function-type properties; compatible-type checks ignore them. */
    bool c23_function_is_reproducible;
    bool c23_function_is_unsequenced;
    CxxRefQualifier function_ref_qualifier;
    bool cxx_is_member_pointer;
    Type* cxx_member_pointer_owner;
    bool cxx_is_class;
    bool cxx_nontrivial;
    bool cxx_dependent;
    /* Deferred GNU __underlying_type(T) when T is a template parameter. */
    bool cxx_dependent_underlying_type;
    Type* cxx_underlying_type_operand;
    /* Retain a dependent decltype expression until class-template partial
     * specialization matching can recheck its calls after substitution. */
    Expr* cxx_dependent_decltype_expr;
    bool cxx_dependent_decltype_parenthesized;
    /* C23 typeof expression operands are parsed before their value types are
     * known and resolved by semantic analysis. */
    Expr* c_typeof_expression;
    /* The recursive C typeof resolver visits shared type graphs from many
     * declarations. Keep completed nodes memoized to avoid rescanning them. */
    bool c_typeof_resolution_cached;
    bool c_typeof_unqual_expression;
    /* A typeof expression whose resulting type is variably modified is
     * evaluated at runtime at the declaration/sizeof use site. */
    Expr* c_typeof_runtime_expression;
    /* Original expression type preserves its runtime VLA-extent identity
     * when typeof creates a qualified or otherwise copied Type node. */
    Type* c_typeof_operand_type;
    /* C++ fixed-underlying-type enums retain the actual integer type so the
     * parser can validate every enumerator against its signedness and width. */
    bool enum_has_fixed_underlying;
    Type* enum_underlying_type;
    struct CxxClass* cxx_class;
    /* Lowerable C++ constructor arities remain attached to the type so
     * template instances survive parser-scope restoration. */
    uint32_t cxx_constructor_arity_mask;
    struct CxxTemplate* cxx_template;
    int cxx_template_param_index;
    /* For a lambda function type: how many of the leading parameters
     * are captures (bound by the closure value, not supplied by a
     * call through the value).  Zero for ordinary function types. */
    int cxx_lambda_capture_count;
    /* Scope that owns cxx_template_param_index for dependent type patterns. */
    struct CxxTemplate* cxx_template_param_context;
    /* Dependent nested type name such as `T::value_type`.  The owner
     * parameter is identified by cxx_template_param_index and is resolved
     * only after template substitution. */
    const char* cxx_dependent_member_name;
    /* A dependent `T::template alias<...>` type-id retains its explicit
     * specialization arguments until T is known. */
    bool cxx_dependent_alias_template;
    /* A copy of a class type whose method list is the assignment-trait
     * view (defaulted and deleted assignment operators lowered for
     * __is_assignable and friends).  Overload lookup through it must see
     * that list rather than the canonical class's list. */
    bool cxx_assignment_lookup_copy;
    /* A member type of a dependent template-id, such as the `::other` in
     * `T::template rebind<U>::other`: cxx_dependent_alias_owner holds the
     * dependent owner type-id and cxx_dependent_member_name the member
     * (a nested template-id when cxx_template_args are present). */
    bool cxx_dependent_member_chain;
    /* A dependent nested alias template used as a template-template argument
     * retains its owner until that class-template specialization is known. */
    bool cxx_dependent_template_template_argument;
    /* Keep a substituted dependent owner expression when an alias resolves
     * to another dependent nested alias, so later instantiation can continue
     * the owner chain instead of reusing an out-of-scope parameter index. */
    Type* cxx_dependent_alias_owner;
    /* A dependent or deduced nested class-template-id such as
     * `Outer<T>::Inner<U>` retains its owner separately from the nested
     * template's own argument list, including after Outer<T> is specialized. */
    Type* cxx_dependent_class_template_owner;
    Type** cxx_template_args;
    int cxx_template_arg_count;
    /* SFINAE annotation on a folded alias-template-id whose target
     * ignores its arguments (the void_t idiom): the alias template and
     * its dependent argument types, retained so class partial
     * specialization selection can validate the arguments by
     * substitution.  Inert for every other consumer. */
    struct CxxTemplate* cxx_alias_sfinae_template;
    Type** cxx_alias_sfinae_args;
    int cxx_alias_sfinae_arg_count;
    /* A dependent template-id argument can be a type-pack expansion (for
     * example `Box<Head, Tail...>`).  This parallel bitmap is present only
     * for pattern types and remains clear on concrete specializations. */
    bool* cxx_template_arg_pack_expansions;
    /* Dependent class/template-template specializations may carry integral
     * arguments such as `Owner<N>` even though their type carriers are all
     * represented in cxx_template_args. Keep the source expressions in a
     * parallel bounded array so outer template substitution can evaluate
     * them before class instantiation. */
    Expr** cxx_template_value_args;
    /* Fully qualified namespace owning a C++ class type, or NULL for the
     * global namespace and non-class C types. */
    const char* cxx_namespace;
    /* Unique translation-unit identity for local or unnamed tag types. */
    const char* cxx_scope_identity;
    int cxx_vtable_size;
    const char* cxx_vtable_symbol;
    /* Stable translation-unit identity used by the bounded C++ RTTI table. */
    const char* cxx_typeinfo_symbol;
    /* Structurally validated C++ scope cleanup.  NULL for ordinary types. */
    const char* cleanup_function;
    TypeField* cleanup_field;
    int64_t cleanup_invalid;
    /* Ownership-transfer constructor lowered through a validated release
     * accessor.  NULL unless parser_cxx.c proved the exact move pattern. */
    TypeMethod* move_constructor_method;
    /* Ownership-transfer assignment lowered through the same validated
     * release accessor.  The frontend additionally proves the SDK close and
     * self-assignment-guard bodies before setting this metadata. */
    TypeMethod* move_assignment_method;

    union {
        /* TYPE_PTR, TYPE_ARRAY, TYPE_VECTOR */
        struct {
            Type* base;
            int array_len;      /* -1 for flexible array */
            Expr* array_bound;  /* non-NULL for a runtime VLA bound */
            bool array_unspecified_bound; /* C prototype-scope `[*]` */
            bool array_parameter_static;
            bool array_parameter_const;
            bool array_parameter_volatile;
            bool array_parameter_restrict;
        };
        /* TYPE_FUNC */
        struct {
            Type* ret_type;
            TypeParam* params;
            bool variadic;
            bool has_prototype;
        };
        /* TYPE_STRUCT, TYPE_UNION */
        struct {
            const char* tag;
            TypeField* fields;
            TypeMethod* methods;
            bool is_complete;
        };
        /* TYPE_ENUM */
        struct {
            const char* enum_tag;
            bool enum_is_scoped;  /* C++ enum class/enum struct. */
            EnumConstantInfo* enum_constants;
            int enum_constant_count;
        };
    };
};

/* Built-in types */
extern Type* type_void;
extern Type* type_bool;
extern Type* type_char;
extern Type* type_schar;
extern Type* type_char8;
extern Type* type_wchar;
extern Type* type_char16;
extern Type* type_char32;
extern Type* type_short;
extern Type* type_int;
extern Type* type_long;
extern Type* type_llong;
extern Type* type_uchar;
extern Type* type_ushort;
extern Type* type_uint;
extern Type* type_ulong;
extern Type* type_ullong;
extern Type* type_float;
extern Type* type_double;
extern Type* type_long_double;
extern Type* type_nullptr;

/* Configure target-dependent fundamental widths after option parsing and
 * before lexing/parsing a translation unit. */
void type_configure_target(TargetArch architecture);
void rcc_parser_set_cxx_mode(bool enabled);
void rcc_parser_initialize_builtin_va_list_type(void);
Type* rcc_parser_builtin_va_list_type(void);
bool rcc_parser_is_cxx_mode(void);
void rcc_parser_set_cxx_standard(int standard);
bool rcc_parser_cxx_standard_at_least(int standard);
void rcc_parser_function_scope_push(const char* name);
const char* rcc_parser_current_function_name(void);
void rcc_parser_function_scope_pop(void);
bool rcc_parser_in_function_scope(void);
void rcc_parser_reset_type_scopes(void);
const char* rcc_parser_new_local_type_identity(void);
void rcc_parser_apply_pragma_pack(struct Token* directive);
void rcc_parser_set_module_reachable_record(bool is_private,
                                            bool allow_private_lookup);
bool rcc_parser_module_reachable_lookup_enabled(void);
void rcc_parser_set_module_imported_record(bool is_imported);
bool rcc_parser_module_imported_record(void);
bool rcc_parser_module_reachable_current_record_private(void);
bool rcc_parser_module_entity_lookup_visible(bool is_private);
int rcc_parser_pack_alignment(void);
int rcc_parser_parse_explicit_alignment(void);
Type* rcc_parser_apply_explicit_alignment(Type* type, int alignment,
                                           SourceLoc loc);
Type* rcc_parser_lookup_type(const char* name);
Type* rcc_parser_cxx_find_class_type(const char* name);
Type* rcc_parser_cxx_find_instance_class_type(const char* name);
Type* rcc_parser_cxx_find_template_class_type(const char* name);
Type* rcc_parser_cxx_template_parameter_type(const char* name);
void rcc_parser_define_type(const char* name, Type* type);
void* rcc_parser_type_scope_mark(void);
void rcc_parser_type_scope_restore(void* mark);
bool rcc_parser_import_enum_constants(Type* enum_type, SourceLoc loc);
bool rcc_parser_lookup_enum_constant(const char* name, int64_t* value,
                                    Type** type, Type** expression_type,
                                    bool* is_deprecated,
                                    const char** deprecated_message);
void* rcc_parser_enum_scope_mark(void);
void rcc_parser_enum_scope_restore(void* mark);
Type* rcc_parser_parse_cxx_declarator(Type* base_type, const char** name,
                                      DeclList** parameters);
void rcc_parser_define_cxx_constructor_type(const char* name, Type* type,
                                            uint32_t arity_mask);
uint32_t rcc_parser_cxx_constructor_arity_mask(Type* type);
bool rcc_parser_cxx_has_constructor_template(Type* type);
void rcc_parser_validate_cxx_constructor_initializer(Type* type,
                                                     Expr* initializer);
Type* rcc_parse_cxx_direct_list_type(void);
Type* rcc_parse_cxx_type_name(void);
bool rcc_parse_cxx_type_start(void);
Expr* rcc_parse_cxx_template_call(void);
void rcc_parser_cxx_materialize_conversion_templates(
    Type* aggregate, Type* target);
int rcc_parser_cxx_materialize_member_function_templates(
    Type* aggregate, const char* name, struct ExprList* arguments,
    const CxxParsedTemplateArgument* explicit_arguments,
    int explicit_argument_count, bool explicit_arguments_specified,
    TypeMethod*** candidates,
    bool* constraint_unsupported);
int rcc_parser_cxx_materialize_constructor_templates(
    Type* aggregate, struct ExprList* arguments, bool defer_body,
    TypeMethod*** candidates, bool* constraint_unsupported);
int rcc_parser_cxx_materialize_operator_function_templates(
    struct CxxNamespace* scope, const char* name,
    struct ExprList* arguments, Decl** candidates, int candidate_capacity,
    bool* constraint_unsupported);
bool rcc_parser_cxx_normalize_constructor_body(
    struct CxxClass* cls, struct CxxConstructorInfo* constructor);
bool rcc_parser_cxx_complete_inherited_constructor_member_initializers(
    Type* owner_type, struct CxxConstructorInfo* constructor);
Expr* rcc_parse_cxx_concept_expression(void);
Expr* rcc_parse_cxx_dependent_member(void);
Expr* rcc_parse_cxx_qualified_template_member(void);
Expr* rcc_parse_cxx_alias_qualified_member(void);
Expr* rcc_parse_cxx_decltype_member(void);
const char* rcc_parse_cxx_operator_member_name(void);
Expr* rcc_parse_cxx_operator_call_expression(void);
Expr* rcc_parse_cxx_operator_function_id(void);
Stmt* rcc_parse_cxx_auto_local_declaration(void);
Stmt* rcc_parse_cxx_class_local_declaration(Type* base_type,
                                            int storage, bool is_inline,
                                            bool is_constexpr,
                                            bool is_constinit,
                                            bool is_thread_local,
                                            SourceLoc loc);
void rcc_parser_validate_cxx_object_type(Type* type, SourceLoc loc);
Expr* rcc_parse_cxx_special_expression(void);
Stmt* rcc_parse_cxx_statement(void);
void* rcc_parser_cxx_using_scope_mark(void);
void rcc_parser_cxx_using_scope_restore(void* mark);
const char* rcc_parser_cxx_resolve_local_using(const char* name,
                                               SourceLoc loc);

/* Translation-unit lifetime storage. AST/parser nodes are bulk-released at
 * process exit by the single-shot host compiler. */
void* ast_arena_alloc(size_t size);
void* ast_arena_grow(void* pointer, size_t old_size, size_t new_size);
char* ast_arena_strdup(const char* text);

/* Type constructors */
Type* type_ptr(Type* base);
/* Mark a pointer type as a C++ pointer-to-member and assign its target ABI
 * size. Data-member pointers are one target word; Itanium member-function
 * pointers are a function address/virtual-slot word plus `this` adjustment. */
void type_cxx_member_pointer(Type* pointer, Type* owner);
bool type_is_cxx_member_function_pointer(const Type* type);
/* Construct a C++ reference type and apply the standard reference-collapse
 * rule when `base` is already a reference type. */
Type* type_reference(Type* base, bool rvalue_reference);
/* Strip C++ reference wrappers when an operation is defined on the referred
 * object type (for example sizeof/alignof of a reference type-id). */
Type* type_remove_reference(Type* type);
bool rcc_type_value_byte_mask(const Type* type, size_t byte_index,
                              uint8_t* mask);
Type* type_array(Type* base, int len);
Type* type_vector(Type* base, int lanes, int vector_size);
Type* type_func(Type* ret, TypeParam* params, bool variadic);
Type* type_struct(const char* tag);
Type* type_union(const char* tag);
Type* type_complex(Type* component_type);
Type* type_enum(const char* tag);
Type* type_bitint(unsigned width, bool is_unsigned);
Type* rcc_cxx_type_info_type(void);

/* Type utilities */
bool type_is_integer(Type* t);
unsigned type_integer_width(const Type* type);
bool type_is_floating(Type* t);
bool type_is_complex(const Type* t);
bool type_is_arithmetic(Type* t);
bool type_is_scalar(Type* t);
bool type_is_pointer(Type* t);
bool type_is_array(Type* t);
bool type_is_vector(Type* t);
bool type_is_function(Type* t);
bool type_is_complete(Type* t);
bool type_is_compatible(Type* a, Type* b);
bool type_is_compatible_qualified(Type* a, Type* b);
/* C's effective-type access rule for two source access types.  This is an
 * alias relation, not a general type-compatibility predicate. */
bool type_c_effective_alias_compatible(const Type* a, const Type* b);
Type* type_generic_selection_control(Type* type);
/* Returns the value-range-sensitive promotion for a C++ integral bit-field
 * or C unsigned-int bit-field, or NULL when ordinary promotion applies. */
Type* type_bitfield_integer_promotion(const TypeField* field);
/* Exact type identity for C++ type template arguments. Unlike general
 * compatibility, this retains cv qualification at every nested type level. */
bool type_is_same_template_argument(Type* a, Type* b);
bool ast_cxx_is_aggregate(const Type* type);
int ast_cxx_aggregate_element_count(const Type* type);
bool ast_cxx_aggregate_element(const Type* type, int index,
                              Type** element_type, int* element_offset,
                              TypeField** member_field);
TypeField* ast_cxx_aggregate_member(const Type* type, const char* name);
Type* type_common(Type* a, Type* b);

/* ═══════════════════════════════════════
 * Expressions
 * ═══════════════════════════════════════ */

typedef enum {
    /* Literals */
    EXPR_INT_LIT,
    EXPR_FLOAT_LIT,
    EXPR_CHAR_LIT,
    EXPR_STRING_LIT,

    /* Primary */
    EXPR_IDENT,
    EXPR_CXX_THIS,         /* Synthetic current object for constructor calls. */

    /* Unary */
    EXPR_POS,           /* +x */
    EXPR_NEG,           /* -x */
    EXPR_NOT,           /* !x */
    EXPR_BITNOT,        /* ~x */
    EXPR_ADDR,          /* &x */
    EXPR_DEREF,         /* *x */
    EXPR_PREINC,        /* ++x */
    EXPR_PREDEC,        /* --x */
    EXPR_POSTINC,       /* x++ */
    EXPR_POSTDEC,       /* x-- */
    EXPR_SIZEOF,        /* sizeof(x) */
    EXPR_ALIGNOF,       /* _Alignof(x) */
    EXPR_NOEXCEPT,      /* noexcept(x) */
    EXPR_CXX_TYPEID,    /* typeid(T) / typeid(non-polymorphic-expression) */
    EXPR_CAST,          /* (type)x */

    /* Binary */
    EXPR_ADD,           /* x + y */
    EXPR_SUB,           /* x - y */
    EXPR_MUL,           /* x * y */
    EXPR_DIV,           /* x / y */
    EXPR_MOD,           /* x % y */
    EXPR_BITAND,        /* x & y */
    EXPR_BITOR,         /* x | y */
    EXPR_BITXOR,        /* x ^ y */
    EXPR_LSHIFT,        /* x << y */
    EXPR_RSHIFT,        /* x >> y */
    EXPR_EQ,            /* x == y */
    EXPR_NE,            /* x != y */
    EXPR_LT,            /* x < y */
    EXPR_GT,            /* x > y */
    EXPR_LE,            /* x <= y */
    EXPR_GE,            /* x >= y */
    EXPR_SPACESHIP,     /* x <=> y (C++20 user-defined comparison) */
    EXPR_AND,           /* x && y */
    EXPR_OR,            /* x || y */

    /* Assignment */
    EXPR_ASSIGN,        /* x = y */
    EXPR_ADD_ASSIGN,    /* x += y */
    EXPR_SUB_ASSIGN,    /* x -= y */
    EXPR_MUL_ASSIGN,    /* x *= y */
    EXPR_DIV_ASSIGN,    /* x /= y */
    EXPR_MOD_ASSIGN,    /* x %= y */
    EXPR_AND_ASSIGN,    /* x &= y */
    EXPR_OR_ASSIGN,     /* x |= y */
    EXPR_XOR_ASSIGN,    /* x ^= y */
    EXPR_LSHIFT_ASSIGN, /* x <<= y */
    EXPR_RSHIFT_ASSIGN, /* x >>= y */

    /* Other */
    EXPR_COND,          /* x ? y : z */
    EXPR_COMMA,         /* x, y */
    EXPR_CALL,          /* f(args) */
    EXPR_INDEX,         /* a[i] */
    EXPR_MEMBER,        /* s.m */
    EXPR_PTR_MEMBER,    /* p->m */
    EXPR_CXX_MEMBER_PTR_DOT,   /* object .* member-pointer */
    EXPR_CXX_MEMBER_PTR_ARROW, /* pointer ->* member-pointer */

    /* Compound literal */
    EXPR_COMPOUND,      /* (type){...} */
    EXPR_GENERIC,       /* _Generic(control, type: expression, ...) */
    EXPR_CXX_FOLD,      /* C++ unary fold over a type function-parameter pack */
    EXPR_CXX_REQUIRES,  /* bounded C++20 requires-expression */
    EXPR_CXX_TYPE_TRAIT, /* C++ type trait with deferred dependent operands */
    EXPR_BUILTIN_TYPES_COMPAT, /* deferred __builtin_types_compatible_p */
    EXPR_BUILTIN_OFFSETOF, /* deferred __builtin_offsetof */
    EXPR_VA_START,      /* __builtin_va_start(list, last) */
    EXPR_VA_END,        /* __builtin_va_end(list) */
    EXPR_VA_COPY,       /* __builtin_va_copy(destination, source) */
    EXPR_VA_ARG,        /* __builtin_va_arg(list, type) */
    EXPR_CXX_CO_AWAIT,  /* C++20 await-expression before coroutine lowering. */
    EXPR_CXX_CO_YIELD,  /* C++20 yield-expression before coroutine lowering. */
} ExprKind;

typedef enum {
    CXX_TYPE_TRAIT_POD,
    CXX_TYPE_TRAIT_STANDARD_LAYOUT,
    CXX_TYPE_TRAIT_TRIVIAL,
    CXX_TYPE_TRAIT_TRIVIALLY_COPYABLE,
    CXX_TYPE_TRAIT_TRIVIALLY_DESTRUCTIBLE,
    CXX_TYPE_TRAIT_HAS_TRIVIAL_DESTRUCTOR,
    CXX_TYPE_TRAIT_HAS_TRIVIAL_CONSTRUCTOR,
    CXX_TYPE_TRAIT_HAS_TRIVIAL_COPY,
    CXX_TYPE_TRAIT_HAS_TRIVIAL_ASSIGN,
    CXX_TYPE_TRAIT_TRIVIALLY_CONSTRUCTIBLE,
    CXX_TYPE_TRAIT_HAS_VIRTUAL_DESTRUCTOR,
    CXX_TYPE_TRAIT_AGGREGATE,
    CXX_TYPE_TRAIT_IMPLICIT_LIFETIME,
    CXX_TYPE_TRAIT_BASE_OF,
    CXX_TYPE_TRAIT_ENUM,
    CXX_TYPE_TRAIT_CLASS,
    CXX_TYPE_TRAIT_UNION,
    CXX_TYPE_TRAIT_FINAL,
    CXX_TYPE_TRAIT_ABSTRACT,
    CXX_TYPE_TRAIT_POLYMORPHIC,
    CXX_TYPE_TRAIT_EMPTY,
    CXX_TYPE_TRAIT_FUNCTION,
    CXX_TYPE_TRAIT_CONSTRUCTIBLE,
    CXX_TYPE_TRAIT_NOTHROW_CONSTRUCTIBLE,
    CXX_TYPE_TRAIT_ASSIGNABLE,
    CXX_TYPE_TRAIT_NOTHROW_ASSIGNABLE,
    CXX_TYPE_TRAIT_TRIVIALLY_ASSIGNABLE,
    CXX_TYPE_TRAIT_HAS_NOTHROW_CONSTRUCTOR,
    CXX_TYPE_TRAIT_HAS_NOTHROW_ASSIGN,
    CXX_TYPE_TRAIT_HAS_NOTHROW_COPY,
} CxxTypeTraitKind;

typedef enum {
    CXX_CAST_NONE,
    CXX_CAST_STATIC,
    CXX_CAST_REINTERPRET,
    CXX_CAST_CONST,
    CXX_CAST_DYNAMIC,
} CxxCastKind;

typedef enum {
    INIT_DESIGNATOR_NONE,
    INIT_DESIGNATOR_INDEX,
    INIT_DESIGNATOR_FIELD,
} InitDesignatorKind;

typedef struct ExprList {
    Expr* expr;
    InitDesignatorKind designator_kind;
    int64_t designator_index;
    const char* designator_field;
    /* A class prvalue bound to a reference parameter or parenthesized
     * aggregate reference member, or the source of a derived-to-base value
     * argument, lives through the containing full-expression. The synthetic
     * owner holds its complete-object address so conditional paths can skip
     * inactive cleanups. */
    Decl* cxx_temporary_owner;
    CxxCleanupPlan* cxx_temporary_cleanups;
    /* A prvalue bound to a reference member by braced aggregate
     * initialization lives as long as the containing automatic object. */
    bool cxx_temporary_lifetime_extended;
    /* Static-duration aggregate reference members use a named data object. */
    bool cxx_temporary_static_storage;
    /* A temporary created for a non-trivial by-value parameter transfers
     * lifetime responsibility to the callee immediately before the call. */
    bool cxx_temporary_is_parameter_object;
    /* Stack slot used to evaluate a scalar constructor argument once before
     * it is reused by member-initializer lowering and the constructor call. */
    int cxx_constructor_argument_offset;
    struct ExprList* cxx_temporary_next;
    struct ExprList* next;
} ExprList;

/* Semantic plan retained for a C++20 await-expression.  The initializer is
 * evaluated once into awaiter_storage before the protocol calls execute. */
struct CxxCoroutineAwaitPlan {
    Expr* awaiter_initializer;
    Expr* await_ready_call;
    Expr* await_ready_condition;
    Expr* await_suspend_call;
    Expr* await_resume_call;
    Decl* awaiter_storage;
    Decl* awaiter_object_storage;
    Decl* coroutine_handle_storage;
    Type* awaiter_type;
    Type* coroutine_handle_type;
    Type* result_type;
    unsigned suspend_index;
    bool awaiter_initializer_is_lvalue;
    bool awaiter_initializer_is_xvalue;
    bool awaiter_initializer_is_reference;
    bool from_yield;
    bool is_initial_suspend;
    bool is_final_suspend;
    bool await_suspend_returns_handle;
    CxxCoroutineAwaitPlan* next;
};

typedef enum {
    CXX_COROUTINE_FRAME_PARAMETER,
    CXX_COROUTINE_FRAME_THIS,
    CXX_COROUTINE_FRAME_LOCAL,
    CXX_COROUTINE_FRAME_PROMISE,
    CXX_COROUTINE_FRAME_AWAITER,
    CXX_COROUTINE_FRAME_AWAITER_OBJECT,
    CXX_COROUTINE_FRAME_HANDLE,
} CxxCoroutineFrameFieldKind;

struct CxxCoroutineFrameField {
    Decl* declaration;
    Type* type;
    size_t offset;
    size_t cleanup_active_offset;
    size_t size;
    size_t alignment;
    CxxCoroutineFrameFieldKind kind;
    CxxCoroutineFrameField* next;
};

/* Function-level operations needed before and after a coroutine frame's
 * lifetime.  The plan is resolved from the promise type and is consumed by
 * coroutine lowering. */
struct CxxCoroutineLoweringPlan {
    Decl* allocation_function;
    Expr* allocation_call;
    Decl* deallocation_function;
    Expr* deallocation_call;
    Expr* allocation_failure_return_call;
    CxxCoroutineAwaitPlan* await_plans;
    CxxCoroutineFrameField* frame_fields;
    size_t frame_field_count;
    size_t frame_size;
    size_t frame_alignment;
    size_t promise_offset;
    size_t expression_spill_offset;
    size_t expression_spill_size;
    size_t expression_spill_count;
    bool has_allocation_failure_return;
    bool allocation_checked;
    bool frame_layout_checked;
    bool frame_layout_supported;
};

typedef enum {
    CXX_CLEANUP_EXPRESSION,
    CXX_CLEANUP_ARRAY_LOOP,
    CXX_CLEANUP_CONDITIONAL,
} CxxCleanupPlanKind;

/* Validated automatic-object cleanup actions.  Array nodes execute their
 * body once per element with index_decl holding the current element index. */
struct CxxCleanupPlan {
    CxxCleanupPlanKind kind;
    Expr* expression;
    Decl* index_decl;
    int element_count;
    CxxCleanupPlan* body;
    CxxCleanupPlan* alternate_body;
    CxxCleanupPlan* next;
};

/* Semantic analysis assigns one branch/leaf plan for a conditional xvalue
 * lifetime extension. Cleanup generation, typed IR, and both native code
 * generators consume these same selected sources and variant tags. */
typedef enum {
    CXX_CONDITIONAL_XVALUE_PLAN_LEAF,
    CXX_CONDITIONAL_XVALUE_PLAN_BRANCH,
    CXX_CONDITIONAL_XVALUE_PLAN_WRAPPER,
} CxxConditionalXvaluePlanKind;
struct CxxConditionalXvaluePlan {
    CxxConditionalXvaluePlanKind kind;
    Expr* expression;
    Expr* source;
    Type* type;
    struct CxxConditionalXvaluePlan* then_plan;
    struct CxxConditionalXvaluePlan* else_plan;
    struct CxxConditionalXvaluePlan* wrapped_plan;
    unsigned tag;
    unsigned leaf_count;
    bool contains_temporary;
};

typedef struct TypeList {
    Type* type;
    SourceLoc loc;
    struct TypeList* next;
} TypeList;

typedef struct CxxTypeTraitArgument {
    Type* type;
    SourceLoc loc;
    bool is_pack_expansion;
    struct CxxTypeTraitArgument* next;
} CxxTypeTraitArgument;

struct CxxCompoundRequirement {
    Expr* expr;
    bool is_noexcept;
    Type* return_type;
    bool return_type_convertible;
    struct CxxTemplate* return_type_concept;
    ExprList* return_type_concept_arguments;
    SourceLoc loc;
    CxxCompoundRequirement* next;
};

struct GenericAssociation {
    Type* type;                 /* NULL for default */
    Expr* expr;
    SourceLoc loc;
    struct GenericAssociation* next;
};

typedef struct CxxMoveAssignment {
    Expr* source;
    Expr* cleanup;
    Expr* release;
} CxxMoveAssignment;

typedef struct CxxCloseCall {
    Expr* object;
    Expr* handle;
    Expr* cleanup;
} CxxCloseCall;

struct Expr {
    ExprKind kind;
    Type* type;
    SourceLoc loc;
    /* Deferred expressions in exported module records retain the private
     * lookup context in which the declaration was written. */
    bool has_module_reachable_lookup_context;
    bool module_reachable_private_context;
    /* Constant rounding mode active at this source expression, or dynamic. */
    RccFenvRoundMode fenv_round_mode;
    const char* float_literal_spelling;
    /* Semantic analysis may revisit an expression; deprecation diagnostics
     * should still be emitted only once for this source-level use. */
    bool deprecated_warning_emitted;
    /* Overload resolution may revisit a failed call while propagating its
     * error type. Emit the call's primary overload diagnostic only once. */
    bool cxx_overload_failure_diagnostic_emitted;
    /* List-initialization analysis can revisit one narrowing conversion while
     * resolving constructor candidates. Report that source-level error once. */
    bool cxx_list_narrowing_diagnostic_emitted;
    bool is_deprecated_enumerator;
    const char* deprecated_enumerator_name;
    const char* deprecated_enumerator_message;
    /* Marks the literal spelling of C++ nullptr so it remains excluded from
     * integer constant expressions.  Its semantic type is TYPE_NULLPTR. */
    bool is_cxx_nullptr;
    /* Parentheses change decltype(auto) lvalue deduction, even though they
     * do not change ordinary expression lowering. */
    bool cxx_parenthesized;
    /* Synthetic operands used by C++ type traits model value categories;
     * they are not untyped braced-init-list expressions. */
    bool cxx_type_trait_argument_probe;
    /* C++ conditional expressions preserve glvalue category only when both
     * operands have the same category and the same cv-qualified type. */
    bool cxx_conditional_lvalue;
    bool cxx_conditional_xvalue;
    /* Coroutine semantic rewrites are idempotent across sema revisits. */
    bool cxx_coroutine_from_yield;
    bool cxx_coroutine_yield_value_expanded;
    bool cxx_coroutine_await_transform_checked;
    bool cxx_coroutine_operator_co_await_checked;
    bool cxx_coroutine_awaiter_protocol_checked;
    CxxCoroutineAwaitPlan* cxx_coroutine_await_plan;
    /* A defaulted assignment expanded to generated operations. */
    bool cxx_synthesized_defaulted_assignment;
    /* A large defaulted array assignment of plain scalars is lowered as a
     * runtime byte-copy loop instead of one synthesized assignment per item. */
    bool cxx_synthesized_defaulted_array_copy;
    /* A large defaulted array whose elements need typed assignment semantics
     * is lowered as a runtime loop around one synthesized element assignment. */
    bool cxx_synthesized_defaulted_array_loop;
    Decl* cxx_defaulted_array_loop_index;
    int cxx_defaulted_array_loop_count;
    /* A stable lvalue subobject synthesized from a named assignment operand. */
    bool cxx_synthesized_assignment_subobject;
    /* A non-reference data member selected through a C++ dot-expression on
     * an xvalue object is itself an xvalue. */
    bool cxx_member_xvalue;
    /* Semantic analysis caches the complete temporary behind this xvalue
     * expression so IR lowering does not rediscover it from the AST. */
    Expr* cxx_reference_temporary_source;
    /* The left side of a class-qualified member expression names a type,
     * not a runtime object. */
    bool cxx_member_qualified_type;
    /* C++20 u8 character/string literal mapped to the RinOS byte ABI. */
    bool is_cxx_utf8_literal;
    /* L-prefixed literal. RinOS wide literals use 32-bit UTF-32 code units. */
    bool is_wide_literal;
    /* EXPR_CHAR_LIT width: 1 for ordinary/u8, 2 for char16_t, 4 for char32_t.
     * Wider code-unit values are stored in the int_val union member. */
    uint8_t char_element_width;
    /* EXPR_STRING_LIT code units, excluding its required terminator. */
    size_t str_length;
    /* Encoded bytes exclude the terminator; element width is 1, 2, or 4. */
    size_t str_byte_length;
    uint8_t str_element_width;
    /* C++ public non-virtual derived-to-base pointer conversion.  The
     * semantic pass records the fixed subobject displacement on the source
     * expression so both initializer and call lowering use the adjusted
     * pointer value. */
    bool cxx_pointer_adjustment_valid;
    int32_t cxx_pointer_adjustment;
    /* Synthetic defaulted-comparison base casts carry an adjustment selected
     * directly from the completed class layout, including for reference
     * parameters whose implicit-reference type would otherwise hide it. */
    bool cxx_synthesized_base_conversion;
    /* Converting a data-member pointer from a base owner to a derived owner
     * adds the base-subobject offset to the stored member displacement. */
    bool cxx_member_pointer_adjustment_valid;
    int32_t cxx_member_pointer_adjustment;
    /* Automatic frame slots for Itanium member-function-pointer calls. */
    int call_member_pointer_value_offset;
    int call_member_pointer_this_offset;
    /* The parser records the declaring/access classes for a bounded
     * `&Class::member` expression so sema can apply private/protected access
     * rules after the enclosing function context is known. */
    bool cxx_member_pointer_form;
    bool cxx_member_pointer_form_overload_set;
    /* A member address in a class-template body is resolved after the class
     * specialization has its final field layout. */
    bool cxx_member_pointer_form_deferred;
    const char* cxx_member_pointer_form_name;
    unsigned char cxx_member_pointer_form_access;
    struct CxxClass* cxx_member_pointer_form_declaring_class;
    struct CxxClass* cxx_member_pointer_form_designating_class;
    /* Selected member-function designator for Itanium PMF encoding. */
    TypeMethod* cxx_member_function_pointer_method;
    /* A bounded dynamic_cast downcast carries the expected complete-object
     * vtable identity.  Code generation returns a null pointer when the
     * source subobject does not contain that exact table. */
    bool cxx_dynamic_cast_checked;
    const char* cxx_dynamic_cast_vtable_symbol;
    /* Runtime RTTI search for public downcast/cross-cast relationships. */
    bool cxx_dynamic_cast_runtime;
    const char* cxx_dynamic_cast_typeinfo_symbol;
    /* A static/implicit conversion through a virtual base reads the
     * most-derived offset from the source subobject's hidden vbptr. */
    bool cxx_virtual_base_adjustment;
    /* The virtual-base adjustment is part of forming a data-member address,
     * so it must run before applying the field's in-base displacement. */
    bool cxx_virtual_base_member_access;
    int cxx_virtual_base_index;
    int32_t cxx_virtual_base_nested_adjustment;
    int32_t cxx_virtual_base_pointer_offset;
    struct CxxClass* cxx_virtual_base_source_class;
    /* Non-NULL only for a semantically validated C++ ownership transfer. */
    CxxMoveAssignment* cxx_move_assignment;
    /* Non-NULL only for the structurally validated SDK close operation. */
    CxxCloseCall* cxx_close_call;
    /* Semantic value of the C++ noexcept operator.  The value is kept
     * outside the expression union so a constexpr call folded during sema
     * cannot erase the call's exception specification before the enclosing
     * noexcept expression is evaluated. */
    bool cxx_noexcept_value_valid;
    bool cxx_noexcept_value;
    /* Stack-frame slot holding a VLA bound captured by a block-scope
     * typedef declaration. Negative offsets are relative to the frame
     * pointer; zero means the bound is evaluated at its use site. */
    int c_vla_saved_bound_offset;
    /* The typedef declaration that owns evaluation of this captured bound.
     * Later typedef aliases reuse the slot but must not reevaluate it. */
    Decl* c_vla_typedef_owner;
    /* Type copies can share one typeof operand expression. Its runtime
     * evaluation site is emitted once even when declaration processing
     * creates distinct Type nodes for multiple declarators. */
    bool c_typeof_runtime_evaluation_emitted;
    /* A VLA bound inside a typeof(type-name) declaration specifier is shared
     * by every declarator in that declaration. Cache its computed extent in
     * the first declarator's VLA slots for later declarators to reuse. */
    bool c_vla_shared_typeof_bound;
    Decl* c_vla_shared_bound_owner;
    int c_vla_shared_bound_index;
    /* `typeid(expr)` on a glvalue of polymorphic class type resolves through
     * the most-derived vtable metadata at runtime. */
    bool cxx_typeid_dynamic;
    /* Bounded `type_info::hash_code()` call lowered from a typeid result. */
    bool cxx_typeinfo_hash_code;
    /* Bounded `type_info::name()` call lowered from a typeid result. */
    bool cxx_typeinfo_name;
    /* Bounded `type_info::before()` call lowered from two typeid identities. */
    bool cxx_typeinfo_before;
    /* Set after direct call resolution; false also covers function pointers
     * and unresolved/external calls whose exception specification is unknown. */
    bool cxx_call_is_noexcept;
    /* Lexical namespace of an unqualified call. Some semantic checks revisit
     * initializer calls after parser namespace scopes have been restored. */
    struct CxxNamespace* cxx_lookup_namespace;
    /* The parser resolves function-template argument deduction before
     * sema, but ordinary overloads must remain candidates until argument
     * conversions and non-template tie breakers have been compared. */
    Decl* cxx_template_overload_candidate;
    /* A class prvalue used as a member-call receiver is destroyed at the end
     * of the containing full-expression.  The source keeps the caller-frame
     * slot used by the cleanup plan. */
    Expr* cxx_temporary_source;
    Decl* cxx_temporary_owner;
    CxxCleanupPlan* cxx_temporary_cleanups;
    /* Frame slot selecting the active arm's deferred receiver cleanup in a
     * class-valued conditional full-expression. */
    int cxx_conditional_cleanup_selector_offset;
    /* Captures for a C++ lambda that are spliced into an immediate call. */
    ExprList* cxx_lambda_captures;
    /* A generic lambda keeps its dependent call operator until the call site
     * supplies concrete argument types.  The semantic pass replaces the
     * expression with the cached, fully substituted function instance. */
    struct CxxTemplate* cxx_lambda_template;
    /* A bounded named C++20 concept call is evaluated only while checking a
     * template constraint; it is never lowered as a runtime function call. */
    struct CxxTemplate* cxx_concept_template;
    /* Lexical template scope for dependent non-type arguments in a nested
     * class-template-id. Enclosing-class substitution must retain references
     * that belong to a member template until that member is specialized. */
    struct CxxTemplate* cxx_template_context;
    /* A function-template call whose overload depends on an enclosing
     * template argument is retained until substitution can select it. */
    CxxDependentFunctionTemplateCall* cxx_dependent_function_template_call;
    /* A fold instantiated before a nested member-template pack is available
     * keeps the corresponding expansion element on dependent sizeof/alignof
     * expressions until that member template is specialized. */
    bool cxx_pack_substitution_index_valid;
    int cxx_pack_substitution_index;
    int cxx_pack_substitution_count;
    /* C++ `sizeof...(Pack)` is retained until a function-template
     * specialization supplies the pack length. */
    const char* sizeof_pack_name;
    const char* cxx_fold_pack_name;
    ExprKind cxx_fold_operator;
    bool cxx_fold_left;
    Expr* cxx_fold_init;
    /* The pack operand before `...` for a fold pattern such as
     * `((args + 1) + ...)`; NULL retains the identifier-only form. */
    Expr* cxx_fold_pattern;
    /* `args...` in a call is expanded while cloning a function-template
     * specialization.  The marker prevents the parser from treating it as a
     * single scalar argument. */
    bool cxx_pack_expansion;
    const char* cxx_pack_expansion_name;
    /* The complete expression before `...` for a call-argument pack
     * expansion such as `(args + 1)...`.  A NULL pattern means the legacy
     * named-pack form `args...`. */
    Expr* cxx_pack_expansion_pattern;
    /* Automatic storage used to materialize an aggregate rvalue.  A zero
     * value means that codegen has not assigned a slot; negative values are
     * frame-relative displacements, matching the other expression spills. */
    int aggregate_offset;
    /* Synthetic constructor this argument.  The offset is relative to the
     * active call's temporary/argument area and is set only by codegen. */
    int cxx_this_stack_offset;
    /* Address-of generated for the implicit object parameter of a C++ member
     * call.  It may materialize a class prvalue receiver in its aggregate
     * result slot; source-written unary & remains restricted to lvalues. */
    bool cxx_implicit_object_address;
    /* Set only for source-written unary `&`; synthesized address expressions
     * must not participate in overloaded operator& resolution. */
    bool cxx_overloadable_address_of;

    union {
        /* EXPR_INT_LIT */
        int64_t int_val;

        /* EXPR_FLOAT_LIT */
        double float_val;

        /* EXPR_CHAR_LIT */
        char char_val;

        /* EXPR_STRING_LIT */
        const char* str_val;

        /* EXPR_IDENT */
        struct {
            const char* ident_name;
            Decl* ident_decl;       /* Resolved during sema */
        };

        /* Unary expressions */
        struct {
            Expr* unary_operand;
            Type* sizeof_type;      /* For EXPR_SIZEOF/EXPR_ALIGNOF type */
        };

        /* Binary expressions */
        struct {
            Expr* binary_lhs;
            Expr* binary_rhs;
        };

        /* EXPR_COND */
        struct {
            Expr* cond_test;
            Expr* cond_then;
            Expr* cond_else;
        };

        /* EXPR_CALL */
        struct {
            Expr* call_func;
            ExprList* call_args;
            int call_result_offset;  /* Aggregate return spill/sret slot. */
            /* ABI signature for calls through a C++ pointer-to-member
             * function.  The source-level member-function type omits the
             * implicit object parameter; this call-local copy prepends it. */
            Type* call_abi_function_type;
            Expr* call_member_pointer_application;
            TypeMethod* call_method; /* Validated inline C++ accessor. */
            TypeMethod* cxx_selected_method; /* Selected C++ member function. */
            bool call_is_virtual;
            bool call_is_explicit_destructor;
            int call_virtual_index;
            Expr* call_virtual_object;
            /* C++ new-expression metadata.  The ordinary call fields retain
             * the allocation call so existing ABI lowering can be reused;
             * these fields describe the post-allocation initialization. */
            bool call_is_new;
            bool call_new_value_init;
            bool call_new_is_array;
            bool call_new_brace_init;
            bool call_new_array_cookie;
            bool call_new_default_member_initializers;
            bool call_new_copy_init;
            Type* call_new_type;
            Expr* call_new_count;
            ExprList* call_new_args;
            Decl* call_new_deallocation_function;
            Decl* call_new_placement_deallocation_function;
            struct CxxConstructorInfo* call_new_constructor;
            struct CxxConstructorInfo* call_new_default_constructor;
            ExprList* call_new_default_args;
            /* C++ delete-expression metadata.  The ordinary call fields
             * retain the RinOS free call; these fields describe a validated
             * scalar destructor cleanup that must run before freeing. */
            bool call_is_delete;
            bool call_delete_is_array;
            Decl* call_delete_deallocation_function;
            Decl* call_delete_cleanup;
            Decl* call_delete_destructor;
            Decl* call_delete_array_cleanup;
            Decl* call_delete_array_destructor;
            TypeField* call_delete_cleanup_field;
            TypeField* call_delete_array_cleanup_field;
            int64_t call_delete_cleanup_invalid;
            int64_t call_delete_array_cleanup_invalid;
            /* Complete object type for recursively destroying member
             * subobjects when no single top-level destructor is available. */
            Type* call_delete_object_type;
        };

        /* EXPR_INDEX */
        struct {
            Expr* index_base;
            Expr* index_expr;
        };

        /* EXPR_MEMBER, EXPR_PTR_MEMBER */
        struct {
            Expr* member_base;
            const char* member_name;
            TypeField* member_field; /* Resolved during sema */
            bool member_is_explicit_destructor;
            const char* member_destructor_name;
            Type* member_destructor_type;
            bool member_has_template_arguments;
            CxxParsedTemplateArgument* member_template_arguments;
            int member_template_argument_count;
        };

        /* EXPR_CAST */
        struct {
            Expr* cast_expr;
            Type* cast_type;
            CxxCastKind cxx_cast_kind;
        };

        /* EXPR_CXX_TYPEID.  The expression is an lvalue-like reference to
         * the compiler's stable RinOS RTTI identity object.  Polymorphic
         * glvalues use the most-derived identity from their vtable metadata;
         * unsupported polymorphic prvalues remain a semantic diagnostic. */
        struct {
            Type* cxx_typeid_operand_type;
            Expr* cxx_typeid_operand;
            const char* cxx_typeid_symbol;
            bool cxx_typeid_is_type;
        };

        /* EXPR_COMPOUND */
        struct {
            Type* compound_type;
            ExprList* compound_init;
            /* Implicit default initialization of the complete object may
             * initialize virtual bases before direct bases and members. */
            ExprList* compound_cxx_virtual_base_initializers;
            int compound_offset;     /* Assigned automatic-storage slot. */
            bool compound_value_init; /* Spelled as an empty C++ {} list. */
            /* The literal is the operand of unary &: it names an object, so a
             * scalar literal keeps its compound node rather than collapsing
             * to its element (C17 6.5.2.5 makes it an lvalue). */
            bool compound_address_taken;
            bool compound_copy_init;  /* C++ copy-initialization (`T t = x`). */
            bool compound_copy_list_init; /* C++ copy-list initialization. */
            bool compound_paren_init; /* C++20 aggregate `T t(a, b)`. */
            bool compound_direct_list_init; /* C++ direct-list initialization. */
            /* True only for a list synthesized for remaining levels of a
             * C aggregate designator. */
            bool compound_designator_wrapper;
            bool compound_cxx_default_member_normalized;
            /* A null source initializer is default-initialization: omitted
             * scalar subobjects remain indeterminate. */
            bool compound_cxx_default_member_init_only;
            /* This expression initializes a base subobject, so its
             * constructor must not initialize the most-derived virtual
             * bases. */
            bool compound_cxx_is_base_subobject;
            /* Compiler-created list passed as the single argument to a
             * std::initializer_list constructor. */
            bool compound_cxx_initializer_list_argument;
            /* The compiler has lowered std::initializer_list backing-array
             * and ABI-field initialization for this compound expression. */
            bool compound_cxx_initializer_list_materialized;
            /* Caller-frame backing array paired with the initializer_list
             * ABI object, retained for its required destruction lifetime. */
            struct Expr* compound_cxx_initializer_list_array;
            bool is_complex_constructor; /* Synthesized real/imag pair. */
            /* True when C++ default member initializers rewrote this list
             * into compiler-generated designated clauses. */
            const char* compound_static_symbol;
            struct CxxConstructorInfo* compound_constructor;
        };

        /* EXPR_GENERIC */
        struct {
            Expr* generic_control;
            GenericAssociation* generic_associations;
        };

        /* EXPR_CXX_REQUIRES */
        struct {
            ExprList* cxx_requires_items;
            DeclList* cxx_requires_params;
            TypeList* cxx_requires_types;
            ExprList* cxx_requires_nested;
            CxxCompoundRequirement* cxx_requires_compound;
        };

        /* EXPR_CXX_TYPE_TRAIT */
        struct {
            CxxTypeTraitKind cxx_type_trait_kind;
            Type* cxx_type_trait_type;
            Type* cxx_type_trait_other_type;
            CxxTypeTraitArgument* cxx_type_trait_arguments;
        };

        /* EXPR_BUILTIN_TYPES_COMPAT */
        struct {
            Type* builtin_types_compatible_left;
            Type* builtin_types_compatible_right;
        };

        /* EXPR_BUILTIN_OFFSETOF */
        struct {
            Type* builtin_offsetof_type;
            TypeOffsetofDesignator* builtin_offsetof_designators;
        };

        /* EXPR_VA_START/END/COPY/ARG */
        struct {
            Expr* va_list_operand;
            Expr* va_second_operand;
            Type* va_arg_type;
            int va_arg_result_offset; /* Aggregate va_arg spill slot. */
        };
    };
};

/* Expression constructors */
Expr* expr_int(int64_t val, SourceLoc loc);
Expr* expr_integer_literal(uint64_t val, unsigned base,
                           bool unsigned_suffix, unsigned long_suffix,
                           SourceLoc loc);
Expr* expr_bitint_literal(uint64_t val, bool is_unsigned, SourceLoc loc);
Expr* expr_float(double val, SourceLoc loc);
Expr* expr_char(char val, SourceLoc loc);
Expr* expr_char_encoded(uint32_t val, uint8_t element_width, SourceLoc loc);
uint32_t expr_char_code_unit(const Expr* expr);
Expr* expr_string(const char* val, SourceLoc loc);
Expr* expr_string_n(const char* val, size_t length, SourceLoc loc);
Expr* expr_string_encoded_n(const char* val, size_t byte_length,
                            uint8_t element_width, SourceLoc loc);
Expr* expr_ident(const char* name, SourceLoc loc);
Expr* expr_cxx_this(SourceLoc loc);
Expr* expr_unary(ExprKind kind, Expr* operand, SourceLoc loc);
Expr* expr_binary(ExprKind kind, Expr* lhs, Expr* rhs, SourceLoc loc);
Expr* expr_cond(Expr* test, Expr* then_expr, Expr* else_expr, SourceLoc loc);
Expr* expr_call(Expr* func, ExprList* args, SourceLoc loc);
Expr* expr_index(Expr* base, Expr* index, SourceLoc loc);
Expr* expr_member(Expr* base, const char* name, SourceLoc loc);
Expr* expr_cast(Type* type, Expr* expr, SourceLoc loc);
Expr* expr_cxx_typeid(Type* operand_type, Expr* operand,
                      bool operand_is_type, SourceLoc loc);
Expr* expr_sizeof_expr(Expr* expr, SourceLoc loc);
Expr* expr_sizeof_type(Type* type, SourceLoc loc);
Expr* expr_sizeof_pack(const char* name, SourceLoc loc);
Expr* expr_cxx_fold(const char* pack_name, ExprKind operator_kind,
                    bool left_fold, SourceLoc loc);
Expr* expr_alignof_type(Type* type, SourceLoc loc);
Expr* expr_initializer_list(ExprList* items, SourceLoc loc);
Expr* expr_generic(Expr* control, GenericAssociation* associations,
                   SourceLoc loc);
Expr* expr_cxx_requires(ExprList* requirements, SourceLoc loc);
Expr* expr_vararg(ExprKind kind, Expr* list, Expr* second, Type* type,
                  SourceLoc loc);
void generic_association_append(GenericAssociation** list, Type* type,
                                Expr* expr, SourceLoc loc);
bool expr_eval_integer_constant(Expr* expr, int64_t* value);
bool expr_eval_integer_constant_u64(Expr* expr, uint64_t* value);
/* Evaluate a resolved constexpr integer function call without running the
 * full translation-unit semantic pass. */
bool rcc_sema_eval_constexpr_integer_call(Decl* declaration,
                                          ExprList* arguments,
                                          int64_t* value);
/* Check that an expression is a constant integer or floating-point value. */
bool rcc_sema_eval_constexpr_arithmetic_constant(Expr* expression);
/* Check that an expression is a constant object/function pointer value. */
bool rcc_sema_eval_constexpr_pointer_constant(Expr* expression);
/* Evaluate a constant pointer expression and return its static target and
 * byte offset. Optionally return the originating address expression so a
 * caller can retain subobject provenance through a constexpr function call.
 * A null pointer is reported as a null target at offset zero. */
bool rcc_sema_eval_constexpr_pointer_location(
    Expr* expression, Decl** declaration_out, int64_t* byte_offset_out,
    Expr** provenance_expression_out);
/* Check a non-null or null data/member-function-pointer constant expression. */
bool rcc_sema_eval_constexpr_member_pointer_constant(Expr* expression);
/* Evaluate a resolved constexpr integer expression and return its target-width
 * bit pattern and signedness. */
bool rcc_sema_eval_constexpr_integer_value(Expr* expression,
                                           uint64_t* bits,
                                           bool* is_unsigned);
/* Evaluate a floating constant expression using its resolved result type. */
bool rcc_sema_eval_constexpr_floating_constant(Expr* expression,
                                               double* value,
                                               Type** type);
/* Check that a trivial aggregate expression can be materialized as a
 * constant-expression argument. */
bool rcc_sema_eval_constexpr_aggregate_constant(Expr* expression,
                                                Type* type);
/* Materialize a constexpr class expression and rebuild it as initialized
 * member values for structural non-type template argument evaluation. */
Expr* rcc_sema_eval_constexpr_aggregate_initializer(Expr* expression,
                                                    Type* type);

/* ═══════════════════════════════════════
 * Statements
 * ═══════════════════════════════════════ */

/* A C++ catch handler.  Scalar and pointer payloads are materialized by the
 * current target-width exception ABI; aggregate/object payloads remain
 * explicit so the backend never treats an unsupported handler as empty. */
struct CxxCatch {
    Type* type;                 /* NULL for `catch (...)` */
    const char* name;           /* NULL for an unnamed handler */
    Decl* parameter;            /* Synthetic catch parameter, if named */
    Stmt* body;
    bool is_ellipsis;
    /* Additional class tags known in this translation unit that publicly
     * derive from the handler type.  Lowering ORs these exact tags into the
     * dispatch condition; no handler is silently widened.  Each offset is
     * the base-subobject displacement within the thrown derived object. */
    uint64_t* compatible_tags;
    int32_t* compatible_tag_offsets;
    size_t compatible_tag_count;
    CxxCatch* next;
};

typedef enum {
    STMT_EXPR,          /* expr; */
    STMT_BLOCK,         /* { ... } */
    STMT_IF,            /* if (cond) then [else] */
    STMT_WHILE,         /* while (cond) body */
    STMT_DO,            /* do body while (cond) */
    STMT_FOR,           /* for (init; cond; inc) body */
    STMT_SWITCH,        /* switch (expr) body */
    STMT_CASE,          /* case val: */
    STMT_DEFAULT,       /* default: */
    STMT_BREAK,         /* break; */
    STMT_CONTINUE,      /* continue; */
    STMT_RETURN,        /* return [expr]; */
    STMT_GOTO,          /* goto label; */
    STMT_LABEL,         /* label: stmt */
    STMT_DECL,          /* declaration */
    STMT_NULL,          /* ; (empty) */
    STMT_ASM,           /* asm("...") */
    STMT_TRY,           /* try { ... } catch (...) { ... } */
    STMT_THROW,         /* throw expression; */
} StmtKind;

/* Inline assembly operand */
typedef struct AsmOperand {
    const char* constraint;     /* e.g., "=a", "r", "m" */
    Expr* expr;                 /* The C expression */
    int assigned_gpr;           /* Semantic assignment for bounded GPR outputs */
    struct AsmOperand* next;
} AsmOperand;

/* Inline assembly clobber */
typedef struct AsmClobber {
    const char* reg;            /* e.g., "memory", "eax" */
    struct AsmClobber* next;
} AsmClobber;

typedef struct StmtList {
    Stmt* stmt;
    struct StmtList* next;
} StmtList;

typedef struct StmtDebugRange {
    uint32_t start;
    uint32_t end;
    struct StmtDebugRange* next;
} StmtDebugRange;

struct Stmt {
    StmtKind kind;
    SourceLoc loc;
    /* Fixed-frame slot used to restore RSP when a VLA-owning scope ends. */
    int vla_stack_offset;
    /* Codegen-populated half-open statement range.  Lexical blocks use it
     * for their scope DIE; local declarations also use the end PC as the
     * point where initialization has completed.  Offsets are module .text
     * positions consumed only by the relocatable DWARF emitter. */
    uint32_t debug_code_start;
    uint32_t debug_code_end;
    /* Verified lowering can eliminate every instruction for a declaration.
     * In that case the first following instruction in its lexical scope is
     * the earliest PC at which its storage can be described. */
    uint32_t debug_location_start;
    bool debug_location_start_valid;
    /* Legacy code generators record the first emitted text offset for each
     * statement so DWARF line tables can map non-block statements as well. */
    uint32_t debug_line_offset;
    bool debug_line_valid;
    /* Exact encoded instruction envelopes for this statement.  The legacy
     * start/end pair remains the enclosing range used by lexical blocks;
     * this list preserves holes introduced by control flow for line tables. */
    StmtDebugRange* debug_code_ranges;
    /* C++ `if constexpr` is selected after semantic constant evaluation, so
     * the discarded branch is never analyzed or lowered. */
    bool if_is_constexpr;
    /* Structured bindings are represented as a parser-generated statement
     * list, but their names belong to the surrounding scope. */
    bool block_no_scope;
    /* A reference-return statement has pointer ABI lowering.  A scalar
     * prvalue operand needs temporary storage to form that pointer, even
     * though C++ does not extend the temporary beyond the return full-expression. */
    bool return_reference_result;
    /* Keep `co_return` distinct after sema binds return_value/return_void so
     * coroutine lowering emits final suspension instead of a normal return. */
    bool cxx_is_co_return;
    bool cxx_coroutine_return_semantics_processed;
    int return_reference_temporary_offset;
    bool c23_is_maybe_unused;
    bool c23_is_fallthrough;

    union {
        /* STMT_EXPR */
        Expr* expr;

        /* STMT_BLOCK */
        StmtList* block_stmts;

        /* STMT_IF */
        struct {
            Expr* if_cond;
            Stmt* if_then;
            Stmt* if_else;
        };

        /* STMT_WHILE, STMT_DO */
        struct {
            Expr* while_cond;
            Stmt* while_body;
        };

        /* STMT_FOR */
        struct {
            Stmt* for_init;         /* Can be expr or decl */
            Expr* for_cond;
            Expr* for_inc;
            Stmt* for_body;
        };

        /* STMT_SWITCH */
        struct {
            Expr* switch_expr;
            Stmt* switch_body;
        };

        /* STMT_CASE */
        struct {
            Expr* case_val;
            Stmt* case_stmt;
        };

        /* STMT_DEFAULT */
        Stmt* default_stmt;

        /* STMT_RETURN */
        Expr* return_val;

        /* STMT_GOTO */
        struct {
            const char* goto_label;
            unsigned goto_cleanup_count;
            unsigned goto_vla_count;
        };

        /* STMT_LABEL */
        struct {
            const char* label_name;
            Stmt* label_stmt;
        };

        /* STMT_DECL */
        Decl* decl;

        /* STMT_ASM */
        struct {
            const char* asm_template;   /* Assembly template string */
            AsmOperand* asm_outputs;    /* Output operands */
            AsmOperand* asm_inputs;     /* Input operands */
            AsmClobber* asm_clobbers;   /* Clobbered registers */
            bool asm_volatile;          /* __volatile__ flag */
            bool asm_basic;             /* No GNU operand/clobber sections */
        };

        /* STMT_TRY */
        struct {
            Stmt* try_body;
            CxxCatch* try_catches;
            int try_frame_offset;
            int try_frame_size;
            size_t try_coroutine_frame_offset;
            bool try_coroutine_frame_offset_valid;
        };

        /* STMT_THROW */
        Expr* throw_expr;
    };
};

/* Statement constructors */
Stmt* stmt_expr(Expr* expr, SourceLoc loc);
Stmt* stmt_block(StmtList* stmts, SourceLoc loc);
Stmt* stmt_if(Expr* cond, Stmt* then_stmt, Stmt* else_stmt, SourceLoc loc);
Stmt* stmt_while(Expr* cond, Stmt* body, SourceLoc loc);
Stmt* stmt_do(Stmt* body, Expr* cond, SourceLoc loc);
Stmt* stmt_for(Stmt* init, Expr* cond, Expr* inc, Stmt* body, SourceLoc loc);
Stmt* stmt_switch(Expr* expr, Stmt* body, SourceLoc loc);
Stmt* stmt_case(Expr* val, Stmt* stmt, SourceLoc loc);
Stmt* stmt_default(Stmt* stmt, SourceLoc loc);
Stmt* stmt_break(SourceLoc loc);
Stmt* stmt_continue(SourceLoc loc);
Stmt* stmt_return(Expr* val, SourceLoc loc);
Stmt* stmt_goto(const char* label, SourceLoc loc);
Stmt* stmt_label(const char* name, Stmt* stmt, SourceLoc loc);
Stmt* stmt_decl(Decl* decl, SourceLoc loc);
Stmt* stmt_null(SourceLoc loc);
Stmt* stmt_asm(const char* templ, AsmOperand* outputs, AsmOperand* inputs,
               AsmClobber* clobbers, bool is_volatile, bool is_basic,
               SourceLoc loc);
Stmt* stmt_try(Stmt* body, CxxCatch* catches, SourceLoc loc);
Stmt* stmt_throw(Expr* expression, SourceLoc loc);

/* Asm operand/clobber constructors */
AsmOperand* asm_operand_new(const char* constraint, Expr* expr);
AsmClobber* asm_clobber_new(const char* reg);

/* ═══════════════════════════════════════
 * Declarations
 * ═══════════════════════════════════════ */

typedef enum {
    DECL_VAR,           /* Variable */
    DECL_FUNC,          /* Function */
    DECL_PARAM,         /* Function parameter */
    DECL_TYPEDEF,       /* Typedef */
    DECL_STRUCT,        /* Struct definition */
    DECL_UNION,         /* Union definition */
    DECL_ENUM,          /* Enum definition */
    DECL_ENUM_CONST,    /* Enum constant */
    DECL_STATIC_ASSERT, /* Translation-unit static assertion */
} DeclKind;

typedef enum {
    STORAGE_NONE,
    STORAGE_EXTERN,
    STORAGE_STATIC,
    STORAGE_REGISTER,
    STORAGE_AUTO,
} StorageClass;

typedef struct DeclList {
    Decl* decl;
    struct DeclList* next;
} DeclList;

typedef struct CxxFriendAccess {
    struct CxxClass* owner;
    struct CxxFriendAccess* next;
} CxxFriendAccess;

struct Decl {
    DeclKind kind;
    const char* name;
    /* Source-level lookup name and ABI symbol spelling are deliberately
     * separate.  They are identical for C declarations; C++ namespaces and
     * overloads retain a readable qualified name while code generation uses
     * the Itanium ABI spelling. */
    const char* link_name;
    Type* type;
    SourceLoc loc;
    bool is_module_reachable_private;
    bool is_module_semantic_record;
    /* Imported BMI declarations are visible to semantic analysis, but their
     * owning module emits their definitions. */
    bool is_module_imported_record;
    StorageClass storage;
    /* GNU weak declarations retain external linkage but may be replaced by
     * a strong definition at link time.  Keep this source property on the
     * declaration so both native code generators and the verified backend
     * emit the same .ro binding. */
    bool is_weak;
    /* C++ default arguments belong to parameter declarations rather than
     * function types.  This remains outside the declaration union because
     * parameters reuse variable-layout fields for stack code generation. */
    Expr* param_default;
    /* Original array declarator before C parameter adjustment. */
    Type* param_array_type;
    /* C++ function parameter pack marker.  Supported type packs are expanded
     * during template instantiation before semantic analysis/codegen. */
    bool param_is_pack;
    /* Deprecated parameter declarations warn when the parameter is used. */
    bool param_is_deprecated;
    const char* param_deprecated_message;
    bool typedef_is_deprecated;
    const char* typedef_deprecated_message;
    bool c23_is_maybe_unused;
    /* Itanium ABI passes a non-trivial by-value class parameter as an
     * invisible pointer to the caller-created parameter object. */
    bool param_is_cxx_indirect;

    union {
        /* DECL_VAR */
        struct {
            Expr* var_init;
            /* GNU/C++ init_priority for namespace-scope dynamic
             * initialization. Zero selects the default priority. */
            uint16_t var_init_priority;
            /* Source constant retained for DWARF if optimization removes an
             * immutable scalar object's storage and initializer. */
            int64_t var_debug_const_value;
            uint64_t var_debug_const_unsigned_value;
            uint64_t var_debug_const_float_bits;
            uint8_t var_debug_const_float_size;
            bool var_debug_const_value_float;
            bool var_debug_const_value_unsigned;
            bool var_debug_const_value_valid;
            int var_offset;         /* Stack offset (set during codegen) */
            const char* var_register_name; /* GNU register variable asm name */
            int var_reference_temporary_offset; /* Lifetime-extended object */
            Decl* var_reference_temporary_owner; /* Complete-object cleanup */
            Expr* var_reference_temporary_source; /* Complete object for subobject binding */
            Type* var_reference_temporary_alternate_type; /* Other conditional xvalue arm */
            CxxConditionalXvaluePlan* var_reference_temporary_plan;
            int var_reference_temporary_variant_offset; /* Selector byte offset in owner storage */
            int var_reference_temporary_storage_size; /* Includes conditional selector storage */
            int var_reference_temporary_storage_align;
            Decl* var_reference_temporary_guard; /* Static/TLS init guard */
            bool var_dynamic_initializer; /* Initialize on first use */
            int var_vla_size_offset; /* Saved runtime VLA byte size */
            int var_vla_extent_offset; /* First saved VLA dimension extent */
            int var_vla_extent_count;  /* Number of saved VLA dimensions */
            int var_vla_scope_offset; /* Owning scope's saved stack slot */
            bool var_is_global;
            bool var_is_static_local;
            bool var_is_block_extern;
            bool var_is_thread_local;
            bool var_is_vla;
            bool var_is_auto;       /* C++ placeholder type, deduced in sema. */
            bool var_is_decltype_auto; /* C++14 decltype(auto) variable. */
            bool var_is_auto_reference;
            bool var_is_auto_rvalue_reference;
            bool var_is_auto_pointer;
            bool var_is_auto_const;
            /* A captureless generic lambda stored in an `auto` variable keeps
             * its dependent call operator until each call site supplies the
             * concrete arguments.  The bounded ABI still materializes the
             * selected function instance as the initializer value. */
            struct CxxTemplate* var_cxx_lambda_template;
            bool var_cxx_lambda_specialized;
            bool var_is_constexpr;  /* C++ constexpr variable declaration. */
            bool var_is_being_constant_evaluated;
            bool var_is_constinit;  /* C++20 constant-initialized variable. */
            bool var_is_inline;     /* C++17 inline variable definition. */
            /* Named catch parameter: its object is the thrown object, so it
             * is never default-initialized. */
            bool var_is_cxx_catch_parameter;
            bool var_is_cxx_static_member_declaration;
                                      /* Class declaration is not a definition. */
            /* Owning class for a published static data member.  Sema
             * analyzes the member's initializer in the owner's scope;
             * recovering the owner from the qualified name alone cannot
             * distinguish explicit specializations of one template. */
            struct CxxClass* var_cxx_owner_class;
            bool var_is_deprecated; /* C++17 deprecated variable declaration. */
            const char* var_deprecated_message;
            Expr* var_cleanup;       /* Validated C++ scope-exit expression. */
            CxxCleanupPlan* var_cleanups; /* Validated object cleanup plan. */
        };

        /* DECL_FUNC */
        struct {
            DeclList* func_params;
            Stmt* func_body;        /* NULL for declaration only */
            Decl* func_this_param;  /* Implicit object parameter for C++ methods. */
            Type* func_method_owner; /* Owning class type for C++ methods. */
            CxxFriendAccess* func_friend_access; /* Classes granting friendship. */
            bool func_is_hidden_friend; /* Lookup only through ADL. */
            bool func_is_deleted; /* Deleted free/hidden-friend function. */
            bool func_is_inline;
            bool func_is_naked;
            bool func_is_defined;
            /* Set when C++20 coroutine syntax occurs in this function. */
            bool func_is_coroutine;
            bool func_coroutine_fallthrough_return_added;
            bool func_coroutine_return_overloads_checked;
            unsigned func_coroutine_next_suspend_index;
            /* Resolved from the coroutine return type's promise_type. */
            Type* func_coroutine_promise_type;
            /* Stable semantic object used by generated promise calls. */
            Decl* func_coroutine_promise_object;
            CxxCoroutineLoweringPlan* func_coroutine_lowering_plan;
            /* Resolved once and converted to the coroutine return type. */
            Expr* func_coroutine_get_return_object_call;
            bool func_coroutine_get_return_object_checked;
            CxxCoroutineAwaitPlan* func_coroutine_initial_suspend_plan;
            CxxCoroutineAwaitPlan* func_coroutine_final_suspend_plan;
            bool func_coroutine_final_suspend_nothrow_checked;
            Expr* func_coroutine_unhandled_exception_call;
            /* Avoid repeating a failed, non-dependent traits lookup at each
             * coroutine expression; dependent lookups remain retryable. */
            bool func_coroutine_promise_lookup_attempted;
            bool func_is_template_instance;
            bool func_is_explicit_template_specialization;
            /* Member-function template candidates defer body substitution
             * until overload selection chooses the specialization. */
            bool func_template_body_deferred;
            /* A non-template member body from a class-template
             * specialization is substituted only when that member is used. */
            struct CxxMethod* func_class_template_body_source_method;
            bool func_template_body_queued_for_sema;
            bool func_template_body_sema_analyzed;
            struct CxxTemplate* func_template_owner;
            Type** func_template_args;
            int func_template_arg_count;
            int64_t* func_template_value_args;
            bool* func_template_value_present;
            Type** func_template_pack_args;
            int64_t* func_template_pack_values;
            bool* func_template_pack_value_present;
            int func_template_pack_count;
            int* func_template_pack_offsets;
            int* func_template_pack_counts;
            /* Preserve whether the source signature ends in a C-style `...`.
             * Function parameter packs are tracked separately but currently
             * share Type::variadic in some deduction paths. */
            bool func_has_explicit_variadic_ellipsis;
            bool func_has_cxx_linkage;
            bool func_has_local_linkage;
            bool func_is_cxx_method;
            bool func_is_cxx_constructor;
            bool func_is_cxx_destructor;
            bool func_is_user_provided; /* C++ first-declaration classification. */
            bool func_cxx_constraint_unsatisfied;
            Expr* func_cxx_constraint;
            struct CxxTemplate* func_cxx_constraint_context;
            bool func_is_constexpr;
            bool func_is_consteval;
            bool func_is_noreturn;
            bool func_is_nodiscard;
            const char* func_nodiscard_message;
            bool func_is_deprecated; /* C++14 deprecated function declaration. */
            const char* func_deprecated_message;
            bool func_is_noexcept;
            Expr* func_noexcept_expr;
            bool func_is_auto_return;
    bool func_is_decltype_auto_return;
            /* Defining namespace retained for deferred template-body
             * semantic analysis.  Ordinary C++ declarations already encode
             * this in their qualified name; instantiated function templates
             * keep the source name for ABI mangling and need this sideband. */
            const char* func_cxx_namespace;
            struct CxxNamespace* func_cxx_namespace_scope;
            Decl* func_overload_next;
        };

        /* DECL_PARAM */
        struct {
            int param_index;
        };

        /* DECL_TYPEDEF */
        struct {
            Type* typedef_type;
        };

        /* DECL_STRUCT, DECL_UNION */
        struct {
            DeclList* struct_fields;
        };

        /* DECL_ENUM */
        struct {
            DeclList* enum_consts;
        };

        /* DECL_ENUM_CONST */
        struct {
            int64_t enum_val;
        };

        /* DECL_STATIC_ASSERT */
        struct {
            Expr* static_assert_expr;
            const char* static_assert_message;
        };
    };
};

/* Declaration constructors */
Decl* decl_var(const char* name, Type* type, Expr* init, SourceLoc loc);
Decl* decl_func(const char* name, Type* type, DeclList* params, Stmt* body, SourceLoc loc);
Decl* decl_param(const char* name, Type* type, int index, SourceLoc loc);
Decl* decl_typedef(const char* name, Type* type, SourceLoc loc);
Decl* decl_struct(const char* name, DeclList* fields, SourceLoc loc);
Decl* decl_union(const char* name, DeclList* fields, SourceLoc loc);
Decl* decl_enum(const char* name, DeclList* consts, SourceLoc loc);
Decl* decl_enum_const(const char* name, int64_t val, SourceLoc loc);
Decl* decl_static_assert(Expr* expression, const char* message,
                         SourceLoc loc);
const char* decl_link_name(const Decl* decl);

/* ═══════════════════════════════════════
 * AST (Translation Unit)
 * ═══════════════════════════════════════ */

typedef struct AST {
    DeclList* decls;        /* Top-level declarations */
} AST;

AST* ast_new(void);
void ast_add_decl(AST* ast, Decl* decl);

/* ═══════════════════════════════════════
 * List utilities
 * ═══════════════════════════════════════ */

ExprList* exprlist_new(Expr* expr);
void exprlist_append(ExprList** list, Expr* expr);
void exprlist_append_designated(ExprList** list, Expr* expr,
                                InitDesignatorKind kind, int64_t index,
                                const char* field);
int exprlist_len(ExprList* list);

StmtList* stmtlist_new(Stmt* stmt);
void stmtlist_append(StmtList** list, Stmt* stmt);

DeclList* decllist_new(Decl* decl);
void decllist_append(DeclList** list, Decl* decl);

#endif /* AST_H */
