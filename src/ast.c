/*
 * RCC - RinOS C Compiler
 * AST construction utilities
 */

#include "rcc.h"
#include "ast.h"
#include "ast_cxx.h"
#include <errno.h>
#include <limits.h>
#include <stdlib.h>

#define AST_ARENA_BLOCK_SIZE (64u * 1024u)

typedef struct AstArenaBlock {
    struct AstArenaBlock* next;
    size_t used;
    size_t capacity;
    max_align_t alignment;
    unsigned char data[];
} AstArenaBlock;

static AstArenaBlock* ast_arena_blocks;
static bool ast_arena_exit_registered;

static void ast_arena_reset(void) {
    AstArenaBlock* block = ast_arena_blocks;
    while (block) {
        AstArenaBlock* next = block->next;
        rcc_free(block);
        block = next;
    }
    ast_arena_blocks = NULL;
}

static void ast_arena_reset_at_exit(void) {
    ast_arena_reset();
}

void* ast_arena_alloc(size_t size) {
    const size_t alignment = _Alignof(max_align_t);
    AstArenaBlock* block = ast_arena_blocks;
    size_t aligned_used;
    size_t capacity;
    if (size == 0u) size = 1u;
    if (size > SIZE_MAX - alignment) rcc_fatal("AST allocation is too large");
    aligned_used = block ? (block->used + alignment - 1u) & ~(alignment - 1u)
                         : 0u;
    if (!block || aligned_used > block->capacity ||
        size > block->capacity - aligned_used) {
        capacity = size > AST_ARENA_BLOCK_SIZE ? size : AST_ARENA_BLOCK_SIZE;
        if (capacity > SIZE_MAX - sizeof(*block)) {
            rcc_fatal("AST arena block is too large");
        }
        block = rcc_alloc(sizeof(*block) + capacity);
        block->next = ast_arena_blocks;
        block->capacity = capacity;
        ast_arena_blocks = block;
        aligned_used = 0u;
        if (!ast_arena_exit_registered) {
            if (atexit(ast_arena_reset_at_exit) != 0) {
                rcc_fatal("cannot register AST arena cleanup");
            }
            ast_arena_exit_registered = true;
        }
    }
    block->used = aligned_used + size;
    return block->data + aligned_used;
}

void* ast_arena_grow(void* pointer, size_t old_size, size_t new_size) {
    void* replacement = ast_arena_alloc(new_size);
    if (pointer && old_size != 0u) {
        memcpy(replacement, pointer, old_size < new_size ? old_size : new_size);
    }
    return replacement;
}

char* ast_arena_strdup(const char* text) {
    size_t length;
    char* copy;
    if (!text) return NULL;
    length = strlen(text) + 1u;
    copy = ast_arena_alloc(length);
    memcpy(copy, text, length);
    return copy;
}

/* Every allocation below belongs to the current translation unit. */
#define rcc_alloc ast_arena_alloc

/* ═══════════════════════════════════════
 * Built-in Types
 * ═══════════════════════════════════════ */

#define BUILTIN_TYPE(type_kind, type_size, type_align, unsigned_type) \
    { .kind = (type_kind), .size = (type_size), .align = (type_align), \
      .has_explicit_alignment = false, \
      .is_unsigned = (unsigned_type), .is_plain_char = false, \
      .is_char8 = false, .is_wchar = false, \
      .is_char16 = false, .is_char32 = false, \
      .is_const = false, \
      .is_volatile = false, .is_atomic = false, .cxx_is_class = false, \
      .cxx_nontrivial = false, .cxx_class = NULL, \
      .cxx_namespace = NULL, .cxx_scope_identity = NULL, \
      .cxx_vtable_size = 0, \
      .cxx_vtable_symbol = NULL, .cxx_typeinfo_symbol = NULL }

static Type builtin_void   = BUILTIN_TYPE(TYPE_VOID,   0, 1, false);
static Type builtin_bool   = BUILTIN_TYPE(TYPE_BOOL,   1, 1, true);
static Type builtin_char   = {
    .kind = TYPE_CHAR, .size = 1, .align = 1, .is_plain_char = true
};
static Type builtin_schar  = BUILTIN_TYPE(TYPE_CHAR,   1, 1, false);
static Type builtin_char8  = {
    .kind = TYPE_CHAR, .size = 1, .align = 1, .is_unsigned = true,
    .is_char8 = true
};
static Type builtin_wchar = {
    .kind = TYPE_INT, .size = 4, .align = 4, .is_wchar = true
};
static Type builtin_char16 = {
    .kind = TYPE_SHORT, .size = 2, .align = 2, .is_unsigned = true,
    .is_char16 = true
};
static Type builtin_char32 = {
    .kind = TYPE_INT, .size = 4, .align = 4, .is_unsigned = true,
    .is_char32 = true
};
static Type builtin_short  = BUILTIN_TYPE(TYPE_SHORT,  2, 2, false);
static Type builtin_int    = BUILTIN_TYPE(TYPE_INT,    4, 4, false);
static Type builtin_long   = BUILTIN_TYPE(TYPE_LONG,   4, 4, false); /* ILP32/LP64 */
static Type builtin_llong  = BUILTIN_TYPE(TYPE_LLONG,  8, 8, false);
static Type builtin_uchar  = BUILTIN_TYPE(TYPE_CHAR,   1, 1, true);
static Type builtin_ushort = BUILTIN_TYPE(TYPE_SHORT,  2, 2, true);
static Type builtin_uint   = BUILTIN_TYPE(TYPE_INT,    4, 4, true);
static Type builtin_ulong  = BUILTIN_TYPE(TYPE_LONG,   4, 4, true);
static Type builtin_ullong = BUILTIN_TYPE(TYPE_LLONG,  8, 8, true);
static Type builtin_float  = BUILTIN_TYPE(TYPE_FLOAT,  4, 4, false);
static Type builtin_double = BUILTIN_TYPE(TYPE_DOUBLE, 8, 8, false);
static Type builtin_long_double = {
    .kind = TYPE_DOUBLE, .size = 8, .align = 8, .is_long_double = true
};
static Type builtin_nullptr = BUILTIN_TYPE(TYPE_NULLPTR, 4, 4, false);

#undef BUILTIN_TYPE

Type* type_void   = &builtin_void;
Type* type_bool   = &builtin_bool;
Type* type_char   = &builtin_char;
Type* type_schar  = &builtin_schar;
Type* type_char8  = &builtin_char8;
Type* type_wchar = &builtin_wchar;
Type* type_char16 = &builtin_char16;
Type* type_char32 = &builtin_char32;
Type* type_short  = &builtin_short;
Type* type_int    = &builtin_int;
Type* type_long   = &builtin_long;
Type* type_llong  = &builtin_llong;
Type* type_uchar  = &builtin_uchar;
Type* type_ushort = &builtin_ushort;
Type* type_uint   = &builtin_uint;
Type* type_ulong  = &builtin_ulong;
Type* type_ullong = &builtin_ullong;
Type* type_float  = &builtin_float;
Type* type_double = &builtin_double;
Type* type_long_double = &builtin_long_double;
Type* type_nullptr = &builtin_nullptr;
static Type* builtin_cxx_type_info;

void type_configure_target(TargetArch architecture) {
    int long_size = architecture == ARCH_X64 ? 8 : 4;
    builtin_long.size = long_size;
    builtin_long.align = long_size;
    builtin_ulong.size = long_size;
    builtin_ulong.align = long_size;
    builtin_nullptr.size = long_size;
    builtin_nullptr.align = long_size;
    if (builtin_cxx_type_info) {
        builtin_cxx_type_info->size = long_size;
        builtin_cxx_type_info->align = long_size;
    }
}

Type* rcc_cxx_type_info_type(void) {
    if (!builtin_cxx_type_info) {
        builtin_cxx_type_info = type_struct("__rcc_type_info");
        builtin_cxx_type_info->size = g_opts.target_arch == ARCH_X64 ? 8 : 4;
        builtin_cxx_type_info->align = builtin_cxx_type_info->size;
        builtin_cxx_type_info->is_complete = true;
        builtin_cxx_type_info->is_const = true;
    }
    return builtin_cxx_type_info;
}

/* ═══════════════════════════════════════
 * Type Constructors
 * ═══════════════════════════════════════ */

Type* type_ptr(Type* base) {
    Type* t = rcc_alloc(sizeof(Type));
    memset(t, 0, sizeof(*t));
    t->kind = TYPE_PTR;
    t->size = g_opts.target_arch == ARCH_X64 ? 8 : 4;
    t->align = t->size;
    t->has_explicit_alignment = false;
    t->is_atomic = false;
    t->cxx_is_member_pointer = false;
    t->cxx_member_pointer_owner = NULL;
    t->base = base;
    t->array_bound = NULL;
    t->array_unspecified_bound = false;
    t->array_parameter_static = false;
    t->array_parameter_const = false;
    t->array_parameter_volatile = false;
    t->array_parameter_restrict = false;
    t->cxx_is_class = false;
    t->cxx_nontrivial = false;
    t->cxx_dependent = false;
    t->cxx_dependent_alias_template = false;
    t->cxx_dependent_member_chain = false;
    t->cxx_alias_sfinae_template = NULL;
    t->cxx_alias_sfinae_args = NULL;
    t->cxx_alias_sfinae_arg_count = 0;
    t->cxx_class = NULL;
    t->cxx_namespace = NULL;
    t->cxx_scope_identity = NULL;
    t->cxx_vtable_size = 0;
    t->cxx_vtable_symbol = NULL;
    t->cxx_typeinfo_symbol = NULL;
    return t;
}

void type_cxx_member_pointer(Type* pointer, Type* owner) {
    int word_size = g_opts.target_arch == ARCH_X64 ? 8 : 4;
    if (!pointer || pointer->kind != TYPE_PTR || !owner) return;
    pointer->cxx_is_member_pointer = true;
    pointer->cxx_member_pointer_owner = owner;
    pointer->size = pointer->base && pointer->base->kind == TYPE_FUNC
        ? word_size * 2 : word_size;
    pointer->align = word_size;
}

bool type_is_cxx_member_function_pointer(const Type* type) {
    return type && type->kind == TYPE_PTR &&
           type->cxx_is_member_pointer && type->base &&
           type->base->kind == TYPE_FUNC;
}

Type* type_reference(Type* base, bool rvalue_reference) {
    Type* reference;
    while (base && base->kind == TYPE_PTR && base->is_reference) {
        /* `&` dominates `&&`; only && combined with && remains &&. */
        rvalue_reference = rvalue_reference && base->is_rvalue_reference;
        base = base->base;
    }
    if (base == NULL) return NULL;
    reference = type_ptr(base);
    reference->is_reference = true;
    reference->is_rvalue_reference = rvalue_reference;
    return reference;
}

Type* type_remove_reference(Type* type) {
    while (type && type->kind == TYPE_PTR && type->is_reference) {
        type = type->base;
    }
    return type;
}

Type* type_array(Type* base, int len) {
    Type* t = rcc_alloc(sizeof(Type));
    memset(t, 0, sizeof(*t));
    t->kind = TYPE_ARRAY;
    t->size = len > 0 ? base->size * len : 0;
    t->align = base->align;
    t->has_explicit_alignment = false;
    t->is_atomic = false;
    t->base = base;
    t->array_len = len;
    t->array_bound = NULL;
    t->array_unspecified_bound = false;
    t->array_parameter_static = false;
    t->array_parameter_const = false;
    t->array_parameter_volatile = false;
    t->array_parameter_restrict = false;
    t->cxx_is_class = false;
    t->cxx_nontrivial = false;
    t->cxx_dependent = false;
    t->cxx_dependent_alias_template = false;
    t->cxx_dependent_member_chain = false;
    t->cxx_alias_sfinae_template = NULL;
    t->cxx_alias_sfinae_args = NULL;
    t->cxx_alias_sfinae_arg_count = 0;
    t->cxx_class = NULL;
    t->cxx_namespace = NULL;
    t->cxx_scope_identity = NULL;
    t->cxx_vtable_size = 0;
    t->cxx_vtable_symbol = NULL;
    t->cxx_typeinfo_symbol = NULL;
    return t;
}

Type* type_vector(Type* base, int lanes, int vector_size) {
    Type* t = rcc_alloc(sizeof(Type));
    memset(t, 0, sizeof(*t));
    t->kind = TYPE_VECTOR;
    t->size = vector_size;
    t->align = vector_size >= 16 ? 16 : vector_size;
    t->has_explicit_alignment = false;
    t->is_atomic = false;
    t->base = base;
    t->array_len = lanes;
    t->array_bound = NULL;
    t->array_unspecified_bound = false;
    t->array_parameter_static = false;
    t->array_parameter_const = false;
    t->array_parameter_volatile = false;
    t->array_parameter_restrict = false;
    t->cxx_is_class = false;
    t->cxx_nontrivial = false;
    t->cxx_dependent = false;
    t->cxx_class = NULL;
    t->cxx_namespace = NULL;
    t->cxx_scope_identity = NULL;
    t->cxx_vtable_size = 0;
    t->cxx_vtable_symbol = NULL;
    t->cxx_typeinfo_symbol = NULL;
    return t;
}

Type* type_func(Type* ret, TypeParam* params, bool variadic) {
    Type* t = rcc_alloc(sizeof(Type));
    memset(t, 0, sizeof(*t));
    t->kind = TYPE_FUNC;
    t->size = 0;
    t->align = 1;
    t->has_explicit_alignment = false;
    t->is_atomic = false;
    t->function_is_noexcept = false;
    t->function_ref_qualifier = CXX_REF_QUAL_NONE;
    t->ret_type = ret;
    t->params = params;
    t->variadic = variadic;
    t->has_prototype = true;
    t->cxx_is_class = false;
    t->cxx_nontrivial = false;
    t->cxx_dependent = false;
    t->cxx_class = NULL;
    t->cxx_namespace = NULL;
    t->cxx_scope_identity = NULL;
    t->cxx_vtable_size = 0;
    t->cxx_vtable_symbol = NULL;
    t->cxx_typeinfo_symbol = NULL;
    return t;
}

Type* type_struct(const char* tag) {
    Type* t = rcc_alloc(sizeof(Type));
    memset(t, 0, sizeof(*t));
    t->kind = TYPE_STRUCT;
    t->size = 0;
    t->align = 1;
    t->has_explicit_alignment = false;
    t->is_atomic = false;
    t->tag = tag;
    t->fields = NULL;
    t->is_complete = false;
    t->cxx_is_class = false;
    t->cxx_nontrivial = false;
    t->cxx_dependent = false;
    t->cxx_dependent_alias_template = false;
    t->cxx_dependent_member_chain = false;
    t->cxx_alias_sfinae_template = NULL;
    t->cxx_alias_sfinae_args = NULL;
    t->cxx_alias_sfinae_arg_count = 0;
    t->cxx_class = NULL;
    t->cxx_namespace = NULL;
    t->cxx_scope_identity = NULL;
    t->cxx_vtable_size = 0;
    t->cxx_vtable_symbol = NULL;
    t->cxx_typeinfo_symbol = NULL;
    return t;
}

Type* type_union(const char* tag) {
    Type* t = rcc_alloc(sizeof(Type));
    memset(t, 0, sizeof(*t));
    t->kind = TYPE_UNION;
    t->size = 0;
    t->align = 1;
    t->has_explicit_alignment = false;
    t->is_atomic = false;
    t->tag = tag;
    t->fields = NULL;
    t->is_complete = false;
    t->cxx_is_class = false;
    t->cxx_nontrivial = false;
    t->cxx_dependent = false;
    t->cxx_dependent_alias_template = false;
    t->cxx_dependent_member_chain = false;
    t->cxx_alias_sfinae_template = NULL;
    t->cxx_alias_sfinae_args = NULL;
    t->cxx_alias_sfinae_arg_count = 0;
    t->cxx_class = NULL;
    t->cxx_namespace = NULL;
    t->cxx_scope_identity = NULL;
    t->cxx_vtable_size = 0;
    t->cxx_vtable_symbol = NULL;
    t->cxx_typeinfo_symbol = NULL;
    return t;
}

Type* type_complex(Type* component_type) {
    Type* type;
    TypeField* real_field;
    TypeField* imaginary_field;
    if (!type_is_floating(component_type)) return NULL;
    type = type_struct(NULL);
    real_field = rcc_alloc(sizeof(*real_field));
    imaginary_field = rcc_alloc(sizeof(*imaginary_field));
    if (!type || !real_field || !imaginary_field) return NULL;
    type->is_complex = true;
    type->complex_component_type = component_type;
    type->size = component_type->size * 2;
    type->align = component_type->align;
    type->is_complete = true;
    real_field->name = "__real__";
    real_field->type = component_type;
    real_field->offset = 0;
    real_field->next = imaginary_field;
    imaginary_field->name = "__imag__";
    imaginary_field->type = component_type;
    imaginary_field->offset = component_type->size;
    type->fields = real_field;
    return type;
}

Type* type_enum(const char* tag) {
    Type* t = rcc_alloc(sizeof(Type));
    memset(t, 0, sizeof(*t));
    t->kind = TYPE_ENUM;
    t->size = 4;
    t->align = 4;
    t->has_explicit_alignment = false;
    t->is_atomic = false;
    t->enum_tag = tag;
    t->enum_is_scoped = false;
    t->enum_has_fixed_underlying = false;
    t->enum_underlying_type = NULL;
    t->enum_constants = NULL;
    t->enum_constant_count = 0;
    t->cxx_is_class = false;
    t->cxx_nontrivial = false;
    t->cxx_class = NULL;
    t->cxx_namespace = NULL;
    t->cxx_scope_identity = NULL;
    t->cxx_vtable_size = 0;
    t->cxx_vtable_symbol = NULL;
    t->cxx_typeinfo_symbol = NULL;
    return t;
}

Type* type_bitint(unsigned width, bool is_unsigned) {
    static Type* bitint_types[65][2];
    Type* type;
    unsigned storage_bytes;
    unsigned alignment;
    unsigned sign_index = is_unsigned ? 1u : 0u;
    if (width == 0u || width > 64u || (!is_unsigned && width < 2u)) {
        return NULL;
    }
    if (bitint_types[width][sign_index]) {
        return bitint_types[width][sign_index];
    }
    storage_bytes = (width + 7u) / 8u;
    alignment = 1u;
    while (alignment < storage_bytes) alignment <<= 1u;
    type = rcc_alloc(sizeof(*type));
    memset(type, 0, sizeof(*type));
    type->kind = TYPE_INT;
    type->size = (int)alignment;
    type->align = (int)alignment;
    type->is_unsigned = is_unsigned;
    type->is_bit_precise = true;
    type->bit_width = width;
    bitint_types[width][sign_index] = type;
    return type;
}

/* ═══════════════════════════════════════
 * Type Utilities
 * ═══════════════════════════════════════ */

bool type_is_integer(Type* t) {
    return t && t->kind >= TYPE_BOOL && t->kind <= TYPE_LLONG;
}

unsigned type_integer_width(const Type* type) {
    if (!type) return 0u;
    if (type->is_bit_precise) return type->bit_width;
    if (type->kind == TYPE_ENUM) {
        if (type->enum_underlying_type) {
            return type_integer_width(type->enum_underlying_type);
        }
        return type->size > 0 ? (unsigned)type->size * 8u : 0u;
    }
    if (!type_is_integer((Type*)type)) return 0u;
    if (type->kind == TYPE_BOOL) return 1u;
    return type->size > 0 ? (unsigned)type->size * 8u : 0u;
}

Type* type_bitfield_integer_promotion(const TypeField* field) {
    Type* field_type;
    unsigned field_width;
    unsigned int_width;
    if (!field || !field->is_bitfield || !field->type ||
        field->type->is_bit_precise) {
        return NULL;
    }
    field_type = field->type;
    if (field_type->kind == TYPE_ENUM || !type_is_integer(field_type)) {
        return NULL;
    }

    int_width = type_integer_width(type_int);
    if (rcc_parser_is_cxx_mode()) {
        unsigned declared_width = type_integer_width(field_type);
        unsigned uint_width = type_integer_width(type_uint);
        field_width = field->bit_width;
        if (declared_width > 0u && field_width > declared_width) {
            field_width = declared_width;
        }
        if (field_type->kind == TYPE_BOOL) return type_int;
        if (!field_type->is_unsigned) {
            return int_width > 0u && field_width <= int_width
                ? type_int : NULL;
        }
        if (int_width > 0u && field_width < int_width) return type_int;
        return uint_width > 0u && field_width <= uint_width
            ? type_uint : NULL;
    }

    if (field_type->kind == TYPE_INT && field_type->is_unsigned &&
        int_width > 0u && field->bit_width < int_width) {
        return type_int;
    }
    return NULL;
}

bool type_is_floating(Type* t) {
    return t && (t->kind == TYPE_FLOAT || t->kind == TYPE_DOUBLE);
}

static uint8_t type_value_byte_mask_impl(
    const Type* type, size_t byte_index) {
    const TypeField* field;
    uint8_t mask = 0u;
    if (!type || type->size <= 0 || byte_index >= (size_t)type->size) {
        return 0u;
    }
    if (type->is_complex && type->complex_component_type &&
        type->complex_component_type->size > 0) {
        const size_t component_size =
            (size_t)type->complex_component_type->size;
        if (byte_index < component_size * 2u) {
            return type_value_byte_mask_impl(
                type->complex_component_type, byte_index % component_size);
        }
        return 0u;
    }
    if (type->kind == TYPE_ARRAY) {
        const Type* element = type->base;
        size_t element_size;
        if (!element || element->size <= 0) return 0u;
        element_size = (size_t)element->size;
        return type_value_byte_mask_impl(element, byte_index % element_size);
    }
    if (type->kind == TYPE_STRUCT || type->kind == TYPE_UNION) {
        bool has_union_member = false;
        if (type->kind == TYPE_UNION) mask = 0xffu;
        for (field = type->fields; field; field = field->next) {
            uint8_t field_mask = 0u;
            if (field->offset < 0 || !field->type ||
                field->type->size <= 0) {
                continue;
            }
            if (type->kind == TYPE_UNION &&
                byte_index >= (size_t)field->offset &&
                byte_index - (size_t)field->offset >=
                    (size_t)field->type->size) {
                /* Bytes outside a smaller union member are not padding bits
                 * in that member's object representation.  Preserve them so
                 * an active larger member is never damaged. */
                field_mask = 0xffu;
            } else if (field->is_bitfield) {
                unsigned value_width = field->bit_width;
                const unsigned declared_width =
                    type_integer_width(field->type);
                if (declared_width != 0u && value_width > declared_width) {
                    value_width = declared_width;
                }
                const uint64_t first_bit =
                    (uint64_t)(unsigned)field->offset * 8u +
                    field->bit_offset;
                const uint64_t last_bit = first_bit + value_width;
                const uint64_t byte_first = (uint64_t)byte_index * 8u;
                for (unsigned bit = 0u; bit < 8u; ++bit) {
                    const uint64_t absolute_bit = byte_first + bit;
                    if (absolute_bit >= first_bit && absolute_bit < last_bit) {
                        field_mask |= (uint8_t)(1u << bit);
                    }
                }
            } else if (byte_index >= (size_t)field->offset &&
                       byte_index - (size_t)field->offset <
                           (size_t)field->type->size) {
                field_mask = type_value_byte_mask_impl(
                    field->type, byte_index - (size_t)field->offset);
            }
            if (type->kind == TYPE_UNION) {
                has_union_member = true;
                mask &= field_mask;
            } else {
                mask |= field_mask;
            }
        }
        if (type->kind == TYPE_UNION && !has_union_member) mask = 0u;
        if (type->kind == TYPE_STRUCT && type->cxx_class) {
            const size_t pointer_size = g_opts.target_arch == ARCH_X64
                ? 8u : 4u;
            if (type->cxx_class->virtual_base_pointer_offset >= 0 &&
                byte_index >= (size_t)type->cxx_class->virtual_base_pointer_offset &&
                byte_index -
                    (size_t)type->cxx_class->virtual_base_pointer_offset <
                    pointer_size) {
                mask = 0xffu;
            }
            if (type->cxx_class->vtable_size > 0) {
                if (byte_index < pointer_size) mask = 0xffu;
                for (int index = 0;
                     index < type->cxx_class->secondary_vtable_count; ++index) {
                    const CxxSecondaryVtable* secondary =
                        &type->cxx_class->secondary_vtables[index];
                    int offset = -1;
                    if (secondary->is_virtual_base) {
                        const int base_index = secondary->virtual_base_index;
                        if (base_index >= 0 && base_index <
                                type->cxx_class->virtual_base_count) {
                            offset = type->cxx_class->virtual_bases[base_index].offset;
                        }
                    } else {
                        const int base_index = secondary->base_index;
                        if (base_index >= 0 && base_index <
                                type->cxx_class->base_count &&
                            type->cxx_class->base_offsets) {
                            offset = type->cxx_class->base_offsets[base_index];
                        }
                    }
                    if (offset >= 0 && byte_index >= (size_t)offset &&
                        byte_index - (size_t)offset < pointer_size) {
                        mask = 0xffu;
                    }
                }
            }
        }
        return mask;
    }
    if (type->kind == TYPE_ENUM && type->enum_underlying_type) {
        return type_value_byte_mask_impl(type->enum_underlying_type,
                                         byte_index);
    }
    if (type->kind == TYPE_BOOL) return byte_index == 0u ? 0x01u : 0u;
    if (type->is_bit_precise && type->bit_width > 0u) {
        const size_t bit_start = byte_index * 8u;
        const unsigned remaining = type->bit_width > bit_start
            ? (unsigned)(type->bit_width - bit_start) : 0u;
        if (remaining >= 8u) return 0xffu;
        if (remaining == 0u) return 0u;
        return (uint8_t)((1u << remaining) - 1u);
    }
    if (type->kind == TYPE_STRUCT || type->kind == TYPE_UNION) return mask;
    return 0xffu;
}

bool rcc_type_value_byte_mask(const Type* type, size_t byte_index,
                              uint8_t* mask) {
    if (!type || !mask || type->size <= 0 ||
        byte_index >= (size_t)type->size) {
        return false;
    }
    *mask = type_value_byte_mask_impl(type, byte_index);
    return true;
}

bool type_is_complex(const Type* t) {
    return t && t->is_complex && t->complex_component_type;
}

bool type_is_arithmetic(Type* t) {
    return type_is_integer(t) || type_is_floating(t) || type_is_complex(t);
}

bool type_is_scalar(Type* t) {
    return t && (type_is_arithmetic(t) || t->kind == TYPE_PTR ||
           t->kind == TYPE_NULLPTR);
}

bool type_is_pointer(Type* t) {
    return t && t->kind == TYPE_PTR && !t->cxx_is_member_pointer;
}

bool type_is_array(Type* t) {
    return t && t->kind == TYPE_ARRAY;
}

bool type_is_vector(Type* t) {
    return t && t->kind == TYPE_VECTOR;
}

bool type_is_function(Type* t) {
    return t && t->kind == TYPE_FUNC;
}

bool type_is_complete(Type* t) {
    if (!t) return false;
    if (t->kind == TYPE_VOID) return false;
    if (t->kind == TYPE_ARRAY && t->array_len < 0 &&
        !t->array_bound) return false;
    if ((t->kind == TYPE_STRUCT || t->kind == TYPE_UNION) && !t->is_complete) return false;
    return true;
}

static bool cxx_template_class_instances_compatible(
    const CxxClass* left, const CxxClass* right) {
    const CxxTemplate* left_template;
    const CxxTemplate* right_template;
    Type** left_arguments;
    Type** right_arguments;
    int left_argument_count;
    int right_argument_count;
    int64_t* left_values;
    int64_t* right_values;
    bool* left_value_present;
    bool* right_value_present;
    if (!left || !right) return false;
    left_template = left->template_identity_tmpl
        ? left->template_identity_tmpl : left->templ;
    right_template = right->template_identity_tmpl
        ? right->template_identity_tmpl : right->templ;
    if (!left_template || left_template != right_template) return false;
    left_arguments = left->template_identity_tmpl
        ? left->template_identity_args : left->template_args;
    right_arguments = right->template_identity_tmpl
        ? right->template_identity_args : right->template_args;
    left_argument_count = left->template_identity_tmpl
        ? left->template_identity_arg_count : left->template_arg_count;
    right_argument_count = right->template_identity_tmpl
        ? right->template_identity_arg_count : right->template_arg_count;
    left_values = left->template_identity_tmpl
        ? left->template_identity_value_args : left->template_value_args;
    right_values = right->template_identity_tmpl
        ? right->template_identity_value_args : right->template_value_args;
    left_value_present = left->template_identity_tmpl
        ? left->template_identity_value_present : left->template_value_present;
    right_value_present = right->template_identity_tmpl
        ? right->template_identity_value_present : right->template_value_present;
    if (left_argument_count < 0 ||
        left_argument_count != right_argument_count) {
        return false;
    }
    for (int index = 0; index < left_argument_count; ++index) {
        int parameter_index = index < left_template->param_count
            ? index : left_template->param_count - 1;
        const TemplateParam* parameter;
        if (parameter_index < 0 || !left_template->params) return false;
        parameter = &left_template->params[parameter_index];
        if (index >= left_template->param_count && !parameter->is_pack) {
            return false;
        }
        if (parameter->kind == TPARAM_TYPE) {
            if (!left_arguments || !right_arguments ||
                !type_is_same_template_argument(left_arguments[index],
                                                right_arguments[index])) {
                return false;
            }
        } else if (parameter->kind == TPARAM_NONTYPE) {
            if (!left_values || !right_values || !left_value_present ||
                !right_value_present || !left_value_present[index] ||
                !right_value_present[index] ||
                left_values[index] != right_values[index]) {
                return false;
            }
        } else if (parameter->kind == TPARAM_TEMPLATE) {
            if (!left_arguments || !right_arguments ||
                !left_arguments[index] || !right_arguments[index] ||
                left_arguments[index]->cxx_template !=
                    right_arguments[index]->cxx_template) {
                return false;
            }
        } else {
            return false;
        }
    }
    return true;
}

bool type_is_compatible(Type* a, Type* b) {
    TypeParam* ap;
    TypeParam* bp;
    if (!a || !b) return false;
    if (a == b) return true;
    if (a->kind != b->kind) return false;
    if (a->is_long_double != b->is_long_double ||
        a->is_plain_char != b->is_plain_char ||
        a->is_char8 != b->is_char8 ||
        a->is_wchar != b->is_wchar ||
        a->is_char16 != b->is_char16 ||
        a->is_char32 != b->is_char32) return false;
    if (a->is_bit_precise != b->is_bit_precise ||
        (a->is_bit_precise && a->bit_width != b->bit_width)) return false;
    if (a->is_complex != b->is_complex) return false;
    if (a->is_complex) {
        return type_is_compatible(a->complex_component_type,
                                  b->complex_component_type);
    }
    if (a->is_reference != b->is_reference ||
        a->is_rvalue_reference != b->is_rvalue_reference) {
        return false;
    }
    if (type_is_integer(a) && a->is_unsigned != b->is_unsigned) return false;
    if (a->kind == TYPE_PTR) {
        return a->cxx_is_member_pointer == b->cxx_is_member_pointer &&
               (!a->cxx_is_member_pointer ||
                type_is_compatible(a->cxx_member_pointer_owner,
                                   b->cxx_member_pointer_owner)) &&
               type_is_compatible(a->base, b->base);
    }
    if (a->kind == TYPE_ARRAY) {
        return (a->array_len < 0 || b->array_len < 0 ||
                a->array_len == b->array_len) &&
               type_is_compatible(a->base, b->base);
    }
    if (a->kind == TYPE_VECTOR) {
        return a->size == b->size && a->array_len == b->array_len &&
               type_is_compatible(a->base, b->base);
    }
    if (a->kind == TYPE_FUNC) {
        /* C23 function-type properties are compatible when either
         * declaration omits them; sema merges visible properties separately. */
        /* C++ pointer-to-member function types retain the member function's
         * cv qualification on this function-type carrier. */
        if (a->is_const != b->is_const ||
            a->is_volatile != b->is_volatile ||
            a->function_is_noexcept != b->function_is_noexcept ||
            a->function_ref_qualifier != b->function_ref_qualifier) {
            return false;
        }
        if (!type_is_compatible(a->ret_type, b->ret_type)) return false;
        if (!a->has_prototype || !b->has_prototype) {
            Type* prototype = a->has_prototype ? a : b;
            if (prototype->variadic) return false;
            for (TypeParam* parameter = prototype->params; parameter;
                 parameter = parameter->next) {
                Type* promoted = parameter->type;
                if (promoted->kind == TYPE_FLOAT) promoted = type_double;
                if (promoted->kind == TYPE_ENUM || promoted->kind < TYPE_INT) {
                    promoted = type_int;
                }
                if (!type_is_compatible(promoted, parameter->type)) {
                    return false;
                }
            }
            return true;
        }
        if (a->variadic != b->variadic) return false;
        ap = a->params;
        bp = b->params;
        while (ap && bp) {
            if (ap->is_pack != bp->is_pack ||
                !type_is_compatible(ap->type, bp->type)) return false;
            ap = ap->next;
            bp = bp->next;
        }
        return ap == NULL && bp == NULL;
    }
    if (a->kind == TYPE_STRUCT || a->kind == TYPE_UNION) {
        /* C++ class identity is declaration-based.  Comparing only the tag
         * merges unrelated classes with the same spelling in different
         * namespaces (and can then incorrectly reuse a class-template
         * specialization).  A typedef or declaration parsed before the tag
         * is adopted by the C++ class registry can retain a tag-only Type
         * view; when exactly one side has the registry link, the complete
         * tag and its lexical/namespace identities still identify that same
         * declaration. */
        if (a->cxx_class || b->cxx_class) {
            if (a->cxx_class && b->cxx_class) {
                return a->cxx_class == b->cxx_class ||
                       cxx_template_class_instances_compatible(
                           a->cxx_class, b->cxx_class);
            }
            {
                const char* a_scope = a->cxx_scope_identity &&
                                              a->cxx_scope_identity[0]
                    ? a->cxx_scope_identity : NULL;
                const char* b_scope = b->cxx_scope_identity &&
                                              b->cxx_scope_identity[0]
                    ? b->cxx_scope_identity : NULL;
                const char* a_namespace = a->cxx_namespace &&
                                                  a->cxx_namespace[0]
                    ? a->cxx_namespace : NULL;
                const char* b_namespace = b->cxx_namespace &&
                                                  b->cxx_namespace[0]
                    ? b->cxx_namespace : NULL;
                bool same_tag = a->tag && b->tag &&
                                strcmp(a->tag, b->tag) == 0;
                bool same_scope =
                    (!a_scope && !b_scope) ||
                    (a_scope && b_scope &&
                     strcmp(a_scope, b_scope) == 0);
                bool same_namespace =
                    (!a_namespace && !b_namespace) ||
                    (a_namespace && b_namespace &&
                     strcmp(a_namespace, b_namespace) == 0);
                return same_tag && same_scope && same_namespace;
            }
        }
        if (a->tag || b->tag) {
            return a->tag && b->tag && strcmp(a->tag, b->tag) == 0 &&
                   ((!a->cxx_scope_identity && !b->cxx_scope_identity) ||
                    (a->cxx_scope_identity && b->cxx_scope_identity &&
                     strcmp(a->cxx_scope_identity,
                            b->cxx_scope_identity) == 0)) &&
                   ((!a->cxx_namespace && !b->cxx_namespace) ||
                    (a->cxx_namespace && b->cxx_namespace &&
                     strcmp(a->cxx_namespace, b->cxx_namespace) == 0));
        }
        /* A qualified copy of an anonymous aggregate retains the same field
         * graph even though it has no tag to compare. */
        return a->fields == b->fields;
    }
    if (a->kind == TYPE_ENUM) {
        return a->enum_tag && b->enum_tag &&
               strcmp(a->enum_tag, b->enum_tag) == 0 &&
               ((!a->cxx_scope_identity && !b->cxx_scope_identity) ||
                (a->cxx_scope_identity && b->cxx_scope_identity &&
                 strcmp(a->cxx_scope_identity,
                        b->cxx_scope_identity) == 0)) &&
               ((!a->cxx_namespace && !b->cxx_namespace) ||
                (a->cxx_namespace && b->cxx_namespace &&
                 strcmp(a->cxx_namespace, b->cxx_namespace) == 0));
    }
    return true;
}

static bool type_c_effective_alias_character_type(const Type* type) {
    return type && type->kind == TYPE_CHAR && !type->is_char8;
}

static bool type_c_effective_alias_compatible_impl(
    const Type* a, const Type* b, unsigned depth) {
    const TypeField* field;
    if (!a || !b || depth >= 128u) return true;
    if (a->may_alias || b->may_alias ||
        type_c_effective_alias_character_type(a) ||
        type_c_effective_alias_character_type(b) ||
        type_is_compatible((Type*)a, (Type*)b)) {
        return true;
    }
    /* Keep equal-rank, equal-storage integer identities in one may-alias
     * class.  Some C implementation typedefs (notably wchar_t and the
     * extended character integer typedefs) retain front-end identity flags
     * even when their effective type is the underlying integer type. */
    if (type_is_integer((Type*)a) && type_is_integer((Type*)b) &&
        a->kind == b->kind && a->size == b->size) {
        return true;
    }
    if (a->kind == TYPE_ENUM && a->enum_underlying_type &&
        type_c_effective_alias_compatible_impl(
            a->enum_underlying_type, b, depth + 1u)) {
        return true;
    }
    if (b->kind == TYPE_ENUM && b->enum_underlying_type &&
        type_c_effective_alias_compatible_impl(
            a, b->enum_underlying_type, depth + 1u)) {
        return true;
    }
    if (a->kind == TYPE_ARRAY) {
        if (!a->base) return true;
        if (type_c_effective_alias_compatible_impl(
                a->base, b, depth + 1u)) {
            return true;
        }
    }
    if (b->kind == TYPE_ARRAY) {
        if (!b->base) return true;
        if (type_c_effective_alias_compatible_impl(
                a, b->base, depth + 1u)) {
            return true;
        }
    }
    if (a->kind == TYPE_STRUCT || a->kind == TYPE_UNION) {
        if (!a->fields && a->size <= 0) return true;
        for (field = a->fields; field; field = field->next) {
            if (type_c_effective_alias_compatible_impl(
                    field->type, b, depth + 1u)) {
                return true;
            }
        }
    }
    if (b->kind == TYPE_STRUCT || b->kind == TYPE_UNION) {
        if (!b->fields && b->size <= 0) return true;
        for (field = b->fields; field; field = field->next) {
            if (type_c_effective_alias_compatible_impl(
                    a, field->type, depth + 1u)) {
                return true;
            }
        }
    }
    return false;
}

bool type_c_effective_alias_compatible(const Type* a, const Type* b) {
    return type_c_effective_alias_compatible_impl(a, b, 0u);
}

/* Generic-association matching needs the C-compatible type relation with
 * qualifiers retained at nested pointer/array/function layers. The general
 * compatibility predicate intentionally erases those qualifiers for other
 * semantic contexts. */
static bool type_is_compatible_qualified_impl(
    Type* a, Type* b, bool ignore_top_qualifiers, unsigned depth) {
    if (!a || !b || depth >= 128u || !type_is_compatible(a, b)) {
        return false;
    }
    if (a->kind != TYPE_FUNC && !ignore_top_qualifiers &&
        (a->is_const != b->is_const ||
         a->is_volatile != b->is_volatile ||
         a->is_atomic != b->is_atomic ||
         a->is_restrict != b->is_restrict)) {
        return false;
    }
    switch (a->kind) {
        case TYPE_PTR:
        case TYPE_ARRAY:
        case TYPE_VECTOR:
            return type_is_compatible_qualified_impl(
                a->base, b->base, false, depth + 1u);
        case TYPE_FUNC: {
            TypeParam* left;
            TypeParam* right;
            if (!type_is_compatible_qualified_impl(
                    a->ret_type, b->ret_type, false, depth + 1u)) {
                return false;
            }
            if (!a->has_prototype || !b->has_prototype) return true;
            left = a->params;
            right = b->params;
            while (left && right) {
                if (left->is_pack != right->is_pack ||
                    !type_is_compatible_qualified_impl(
                        left->type, right->type, true, depth + 1u)) {
                    return false;
                }
                left = left->next;
                right = right->next;
            }
            return left == NULL && right == NULL;
        }
        default:
            return true;
    }
}

bool type_is_compatible_qualified(Type* a, Type* b) {
    return type_is_compatible_qualified_impl(a, b, false, 0u);
}

Type* type_generic_selection_control(Type* type) {
    Type* adjusted;
    if (!type) return NULL;
    if (type->kind == TYPE_ARRAY) return type_ptr(type->base);
    if (type->kind == TYPE_FUNC) return type_ptr(type);
    if (!type->is_const && !type->is_volatile && !type->is_atomic &&
        !type->is_restrict) {
        return type;
    }
    adjusted = rcc_alloc(sizeof(*adjusted));
    *adjusted = *type;
    adjusted->is_const = false;
    adjusted->is_volatile = false;
    adjusted->is_atomic = false;
    adjusted->is_restrict = false;
    return adjusted;
}

bool type_is_same_template_argument(Type* a, Type* b) {
    TypeParam* left_parameter;
    TypeParam* right_parameter;
    if (!a || !b || a->kind != b->kind ||
        a->is_const != b->is_const || a->is_volatile != b->is_volatile ||
        a->is_atomic != b->is_atomic || a->is_restrict != b->is_restrict ||
        a->is_reference != b->is_reference ||
        a->is_rvalue_reference != b->is_rvalue_reference ||
        a->is_unsigned != b->is_unsigned ||
        a->is_plain_char != b->is_plain_char || a->is_char8 != b->is_char8 ||
        a->is_wchar != b->is_wchar ||
        a->is_char16 != b->is_char16 || a->is_char32 != b->is_char32 ||
        a->cxx_is_member_pointer != b->cxx_is_member_pointer ||
        a->cxx_dependent_underlying_type !=
            b->cxx_dependent_underlying_type ||
        a->cxx_dependent_alias_template !=
            b->cxx_dependent_alias_template ||
        a->cxx_dependent_member_chain !=
            b->cxx_dependent_member_chain) {
        return false;
    }
    if (a == b) return true;
    if (!!a->cxx_dependent_class_template_owner !=
            !!b->cxx_dependent_class_template_owner ||
        (a->cxx_dependent_class_template_owner &&
         !type_is_same_template_argument(
             a->cxx_dependent_class_template_owner,
             b->cxx_dependent_class_template_owner))) {
        return false;
    }
    if (a->cxx_dependent_underlying_type &&
        !type_is_same_template_argument(a->cxx_underlying_type_operand,
                                        b->cxx_underlying_type_operand)) {
        return false;
    }
    switch (a->kind) {
        case TYPE_PTR:
            return (!a->cxx_is_member_pointer ||
                    type_is_same_template_argument(
                        a->cxx_member_pointer_owner,
                        b->cxx_member_pointer_owner)) &&
                   type_is_same_template_argument(a->base, b->base);
        case TYPE_ARRAY:
            return a->array_len == b->array_len &&
                   a->array_unspecified_bound ==
                       b->array_unspecified_bound &&
                   type_is_same_template_argument(a->base, b->base);
        case TYPE_VECTOR:
            return a->size == b->size && a->array_len == b->array_len &&
                   type_is_same_template_argument(a->base, b->base);
        case TYPE_FUNC:
            if (a->function_is_noexcept != b->function_is_noexcept ||
                a->function_ref_qualifier != b->function_ref_qualifier ||
                a->variadic != b->variadic ||
                a->has_prototype != b->has_prototype ||
                !type_is_same_template_argument(a->ret_type, b->ret_type)) {
                return false;
            }
            left_parameter = a->params;
            right_parameter = b->params;
            while (left_parameter && right_parameter) {
                if (left_parameter->is_pack != right_parameter->is_pack ||
                    !type_is_same_template_argument(left_parameter->type,
                                                    right_parameter->type)) {
                    return false;
                }
                left_parameter = left_parameter->next;
                right_parameter = right_parameter->next;
            }
            return !left_parameter && !right_parameter;
        case TYPE_STRUCT:
        case TYPE_UNION:
            {
                bool has_pack_expansion = false;
                if (a->cxx_template_arg_pack_expansions ||
                    b->cxx_template_arg_pack_expansions) {
                    if (!a->cxx_template_arg_pack_expansions ||
                        !b->cxx_template_arg_pack_expansions ||
                        a->cxx_template != b->cxx_template ||
                        a->cxx_template_arg_count !=
                            b->cxx_template_arg_count) {
                        return false;
                    }
                    for (int index = 0; index < a->cxx_template_arg_count;
                         ++index) {
                        if (a->cxx_template_arg_pack_expansions[index] !=
                            b->cxx_template_arg_pack_expansions[index]) {
                            return false;
                        }
                        has_pack_expansion = has_pack_expansion ||
                            a->cxx_template_arg_pack_expansions[index];
                    }
                    if (has_pack_expansion) {
                        if (a->cxx_template_arg_count > 0 &&
                            (!a->cxx_template_args ||
                             !b->cxx_template_args)) {
                            return false;
                        }
                        for (int index = 0;
                             index < a->cxx_template_arg_count; ++index) {
                            if (!type_is_same_template_argument(
                                    a->cxx_template_args[index],
                                    b->cxx_template_args[index])) {
                                return false;
                            }
                        }
                        return true;
                    }
                }
            }
            if (a->cxx_class || b->cxx_class) {
                return a->cxx_class && b->cxx_class &&
                       (a->cxx_class == b->cxx_class ||
                        cxx_template_class_instances_compatible(
                            a->cxx_class, b->cxx_class));
            }
            return type_is_compatible(a, b);
        default:
            return type_is_compatible(a, b);
    }
}

bool ast_cxx_is_aggregate(const Type* type) {
    const CxxClass* cls;
    if (!type || (type->kind != TYPE_STRUCT && type->kind != TYPE_UNION) ||
        !type->is_complete) {
        return false;
    }
    cls = type->cxx_class;
    /* Plain C++ unions use the shared C aggregate type representation and do
     * not have a CxxClass node.  They have no bases or access-controlled
     * members in that representation, so their single active member follows
     * the aggregate path below. */
    if (type->kind == TYPE_UNION && !cls) return true;
    if (!cls) return false;
    if (type->kind == TYPE_UNION && cls->base_count != 0) return false;
    /* Aggregate classes acquired base subobjects in C++17.  Keep the older
     * standard's class aggregate rules when shared initializer code asks. */
    if (cls->base_count > 0 && !rcc_parser_cxx_standard_at_least(17)) {
        return false;
    }
    if (cls->has_user_constructor || cls->has_nonpublic_field ||
        cls->vtable_size != 0 || cls->virtual_base_count != 0) {
        return false;
    }
    for (int index = 0; index < cls->base_count; ++index) {
        if (!cls->bases[index].base || cls->bases[index].is_virtual ||
            cls->bases[index].access != ACCESS_PUBLIC) {
            return false;
        }
    }
    return true;
}

int ast_cxx_aggregate_element_count(const Type* type) {
    const CxxClass* cls;
    int count;
    if (!ast_cxx_is_aggregate(type)) return 0;
    cls = type->cxx_class;
    if (type->kind == TYPE_UNION) {
        for (const TypeField* field = type->fields; field;
             field = field->next) {
            if (field->cxx_declaring_class == cls) return 1;
        }
        return 0;
    }
    count = cls->base_count;
    for (const TypeField* field = type->fields; field; field = field->next) {
        if (field->cxx_declaring_class == cls) {
            if (count == INT_MAX) return 0;
            ++count;
        }
    }
    return count;
}

bool ast_cxx_aggregate_element(const Type* type, int index,
                               Type** element_type, int* element_offset,
                               TypeField** member_field) {
    const CxxClass* cls;
    int member_index;
    if (element_type) *element_type = NULL;
    if (element_offset) *element_offset = 0;
    if (member_field) *member_field = NULL;
    if (index < 0 || !ast_cxx_is_aggregate(type)) return false;
    cls = type->cxx_class;
    if (type->kind == TYPE_UNION) {
        if (index != 0) return false;
        for (TypeField* field = type->fields; field; field = field->next) {
            if (field->cxx_declaring_class != cls) continue;
            if (element_type) *element_type = field->type;
            if (element_offset) *element_offset = field->offset;
            if (member_field) *member_field = field;
            return field->type != NULL;
        }
        return false;
    }
    if (index < cls->base_count) {
        const CxxClass* base = cls->bases[index].base;
        if (!base || !base->type || !cls->base_offsets ||
            cls->base_offsets[index] < 0) {
            return false;
        }
        if (element_type) *element_type = base->type;
        if (element_offset) *element_offset = cls->base_offsets[index];
        return true;
    }
    member_index = cls->base_count;
    for (TypeField* field = type->fields; field; field = field->next) {
        if (field->cxx_declaring_class != cls) continue;
        if (member_index == index) {
            if (element_type) *element_type = field->type;
            if (element_offset) *element_offset = field->offset;
            if (member_field) *member_field = field;
            return field->type != NULL;
        }
        ++member_index;
    }
    return false;
}

TypeField* ast_cxx_aggregate_member(const Type* type, const char* name) {
    const CxxClass* cls;
    if (!name || !ast_cxx_is_aggregate(type)) return NULL;
    cls = type->cxx_class;
    for (TypeField* field = type->fields; field; field = field->next) {
        if (field->cxx_declaring_class == cls && field->name &&
            strcmp(field->name, name) == 0) {
            return field;
        }
    }
    return NULL;
}

static int type_integer_rank_compare(const Type* left, const Type* right) {
    if (left->is_bit_precise && right->is_bit_precise) {
        if (left->bit_width < right->bit_width) return -1;
        if (left->bit_width > right->bit_width) return 1;
        return 0;
    }
    if (left->is_bit_precise != right->is_bit_precise) {
        const Type* bitint = left->is_bit_precise ? left : right;
        const Type* standard = left->is_bit_precise ? right : left;
        unsigned standard_width = type_integer_width(standard);
        int bitint_rank = bitint->bit_width <= standard_width ? -1 : 1;
        return left->is_bit_precise ? bitint_rank : -bitint_rank;
    }
    if (left->kind < right->kind) return -1;
    if (left->kind > right->kind) return 1;
    return 0;
}

static bool type_signed_can_represent_all(const Type* signed_type,
                                          const Type* unsigned_type) {
    unsigned signed_width = type_integer_width(signed_type);
    unsigned unsigned_width = type_integer_width(unsigned_type);
    return signed_width > 0u && signed_width - 1u >= unsigned_width;
}

Type* type_common(Type* a, Type* b) {
    Type* signed_type;
    Type* unsigned_type;
    Type* a_real;
    Type* b_real;

    /* Usual arithmetic conversions */
    a_real = type_is_complex(a) ? a->complex_component_type : a;
    b_real = type_is_complex(b) ? b->complex_component_type : b;
    if (type_is_floating(a_real) || type_is_floating(b_real)) {
        Type* real_common = a_real->is_long_double ||
                            b_real->is_long_double
            ? type_long_double
            : (a_real->kind == TYPE_DOUBLE ||
               b_real->kind == TYPE_DOUBLE) ? type_double : type_float;
        if (type_is_complex(a) || type_is_complex(b))
            return type_complex(real_common);
        return real_common;
    }

    /* Integer promotions */
    if (a->kind < TYPE_INT) a = type_int;
    if (b->kind < TYPE_INT) b = type_int;

    /* Same type */
    if (type_is_compatible(a, b)) return a;

    if (a->is_unsigned == b->is_unsigned) {
        return type_integer_rank_compare(a, b) > 0 ? a : b;
    }

    unsigned_type = a->is_unsigned ? a : b;
    signed_type = a->is_unsigned ? b : a;
    if (type_integer_rank_compare(unsigned_type, signed_type) >= 0)
        return unsigned_type;
    if (type_signed_can_represent_all(signed_type, unsigned_type))
        return signed_type;

    if (signed_type->is_bit_precise)
        return type_bitint(signed_type->bit_width, true);

    switch (signed_type->kind) {
        case TYPE_INT: return type_uint;
        case TYPE_LONG: return type_ulong;
        case TYPE_LLONG: return type_ullong;
        default: return unsigned_type;
    }
}

/* ═══════════════════════════════════════
 * Expression Constructors
 * ═══════════════════════════════════════ */

static Expr* expr_allocate(SourceLoc loc) {
    Expr* expression = rcc_alloc(sizeof(*expression));
    expression->loc = loc;
    expression->has_module_reachable_lookup_context =
        rcc_parser_module_reachable_lookup_enabled();
    expression->module_reachable_private_context =
        rcc_parser_module_reachable_current_record_private();
    expression->fenv_round_mode = g_opts.fenv_round_mode;
    expression->float_literal_spelling = NULL;
    return expression;
}

bool rcc_fenv_parse_float_literal(const char* spelling,
                                  RccFenvRoundMode mode,
                                  bool single_precision,
                                  double* value_out) {
    unsigned short saved_cw;
    unsigned short rounded_cw;
    unsigned int saved_mxcsr;
    unsigned int rounded_mxcsr;
    unsigned int encoding;
    unsigned char saved_x87_environment[28];
    char* end = NULL;
    int saved_errno = errno;
    bool parsed = false;
    if (!spelling || !spelling[0] || !value_out) return false;
    switch (mode) {
        case RCC_FENV_ROUND_TONEAREST: encoding = 0u; break;
        case RCC_FENV_ROUND_DOWNWARD: encoding = 1u; break;
        case RCC_FENV_ROUND_UPWARD: encoding = 2u; break;
        case RCC_FENV_ROUND_TOWARDZERO: encoding = 3u; break;
        default:
            errno = saved_errno;
            return false;
    }
#if (defined(__GNUC__) || defined(__clang__)) && \
    (defined(__i386__) || defined(__x86_64__))
    __asm__ volatile("fnstcw %0\n\tstmxcsr %1\n\tfnstenv %2"
                     : "=m"(saved_cw), "=m"(saved_mxcsr),
                       "=m"(saved_x87_environment)
                     : : "memory");
    rounded_cw = (unsigned short)((saved_cw & ~0x0c00u) |
                                 (encoding << 10));
    rounded_mxcsr = (saved_mxcsr & ~0x6000u) | (encoding << 13);
    __asm__ volatile("fldcw %0\n\tldmxcsr %1"
                     : : "m"(rounded_cw), "m"(rounded_mxcsr)
                     : "memory");
#else
    if (mode != RCC_FENV_ROUND_TONEAREST) {
        errno = saved_errno;
        return false;
    }
#endif
    errno = 0;
    if (single_precision) {
        float parsed_float = strtof(spelling, &end);
        parsed = end && end != spelling;
        *value_out = (double)parsed_float;
    } else {
        double parsed_double = strtod(spelling, &end);
        parsed = end && end != spelling;
        *value_out = parsed_double;
    }
#if (defined(__GNUC__) || defined(__clang__)) && \
    (defined(__i386__) || defined(__x86_64__))
    __asm__ volatile("fldenv %0\n\tldmxcsr %1"
                     : : "m"(saved_x87_environment), "m"(saved_mxcsr)
                     : "memory");
#endif
    errno = saved_errno;
    return parsed;
}

bool rcc_fenv_eval_binary_constant(int operation, double lhs, double rhs,
                                  RccFenvRoundMode mode,
                                  bool single_precision,
                                  double* value_out) {
    unsigned short saved_cw;
    unsigned short rounded_cw;
    unsigned int saved_mxcsr;
    unsigned int rounded_mxcsr;
    unsigned int encoding;
    unsigned char saved_x87_environment[28];
    bool evaluated = false;
    if (!value_out || operation < 0 || operation > 3) return false;
    switch (mode) {
        case RCC_FENV_ROUND_TONEAREST: encoding = 0u; break;
        case RCC_FENV_ROUND_DOWNWARD: encoding = 1u; break;
        case RCC_FENV_ROUND_UPWARD: encoding = 2u; break;
        case RCC_FENV_ROUND_TOWARDZERO: encoding = 3u; break;
        default: return false;
    }
#if (defined(__GNUC__) || defined(__clang__)) && \
    (defined(__i386__) || defined(__x86_64__))
    __asm__ volatile("fnstcw %0\n\tstmxcsr %1\n\tfnstenv %2"
                     : "=m"(saved_cw), "=m"(saved_mxcsr),
                       "=m"(saved_x87_environment)
                     : : "memory");
    rounded_cw = (unsigned short)((saved_cw & ~0x0c00u) |
                                 (encoding << 10));
    rounded_mxcsr = (saved_mxcsr & ~0x6000u) | (encoding << 13);
    __asm__ volatile("fldcw %0\n\tldmxcsr %1"
                     : : "m"(rounded_cw), "m"(rounded_mxcsr)
                     : "memory");
#else
    if (mode != RCC_FENV_ROUND_TONEAREST) return false;
#endif
    if (single_precision) {
        volatile float left = (float)lhs;
        volatile float right = (float)rhs;
        volatile float result;
        switch (operation) {
            case 0: result = left + right; break;
            case 1: result = left - right; break;
            case 2: result = left * right; break;
            case 3: result = left / right; break;
            default: result = 0.0f; break;
        }
        *value_out = (double)result;
        evaluated = true;
    } else {
        volatile double left = lhs;
        volatile double right = rhs;
        volatile double result;
        switch (operation) {
            case 0: result = left + right; break;
            case 1: result = left - right; break;
            case 2: result = left * right; break;
            case 3: result = left / right; break;
            default: result = 0.0; break;
        }
        *value_out = result;
        evaluated = true;
    }
#if (defined(__GNUC__) || defined(__clang__)) && \
    (defined(__i386__) || defined(__x86_64__))
    __asm__ volatile("fldenv %0\n\tldmxcsr %1"
                     : : "m"(saved_x87_environment), "m"(saved_mxcsr)
                     : "memory");
#endif
    return evaluated;
}

bool rcc_fenv_convert_constant(double floating_value,
                               uint64_t integer_bits,
                               int64_t integer_signed,
                               bool source_is_floating,
                               bool source_is_unsigned,
                               RccFenvRoundMode mode,
                               bool single_precision,
                               double* value_out) {
    unsigned short saved_cw;
    unsigned short rounded_cw;
    unsigned int saved_mxcsr;
    unsigned int rounded_mxcsr;
    unsigned int encoding;
    unsigned char saved_x87_environment[28];
    if (!value_out) return false;
    switch (mode) {
        case RCC_FENV_ROUND_TONEAREST: encoding = 0u; break;
        case RCC_FENV_ROUND_DOWNWARD: encoding = 1u; break;
        case RCC_FENV_ROUND_UPWARD: encoding = 2u; break;
        case RCC_FENV_ROUND_TOWARDZERO: encoding = 3u; break;
        default: return false;
    }
#if (defined(__GNUC__) || defined(__clang__)) && \
    (defined(__i386__) || defined(__x86_64__))
    __asm__ volatile("fnstcw %0\n\tstmxcsr %1\n\tfnstenv %2"
                     : "=m"(saved_cw), "=m"(saved_mxcsr),
                       "=m"(saved_x87_environment)
                     : : "memory");
    rounded_cw = (unsigned short)((saved_cw & ~0x0c00u) |
                                 (encoding << 10));
    rounded_mxcsr = (saved_mxcsr & ~0x6000u) | (encoding << 13);
    __asm__ volatile("fldcw %0\n\tldmxcsr %1"
                     : : "m"(rounded_cw), "m"(rounded_mxcsr)
                     : "memory");
#else
    if (mode != RCC_FENV_ROUND_TONEAREST) return false;
#endif
    if (single_precision) {
        volatile float converted;
        if (source_is_floating) {
            volatile double source = floating_value;
            converted = (float)source;
        } else if (source_is_unsigned) {
            volatile uint64_t source = integer_bits;
            converted = (float)source;
        } else {
            volatile int64_t source = integer_signed;
            converted = (float)source;
        }
        *value_out = (double)converted;
    } else {
        volatile double converted;
        if (source_is_floating) {
            volatile double source = floating_value;
            converted = source;
        } else if (source_is_unsigned) {
            volatile uint64_t source = integer_bits;
            converted = (double)source;
        } else {
            volatile int64_t source = integer_signed;
            converted = (double)source;
        }
        *value_out = converted;
    }
#if (defined(__GNUC__) || defined(__clang__)) && \
    (defined(__i386__) || defined(__x86_64__))
    __asm__ volatile("fldenv %0\n\tldmxcsr %1"
                     : : "m"(saved_x87_environment), "m"(saved_mxcsr)
                     : "memory");
#endif
    return true;
}

Expr* expr_int(int64_t val, SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = EXPR_INT_LIT;
    e->loc = loc;
    e->int_val = val;
    e->type = type_int;
    return e;
}

static bool integer_literal_fits(Type* type, uint64_t value) {
    unsigned bits;
    uint64_t maximum;
    if (!type || !type_is_integer(type) || type->size <= 0) return false;
    bits = type_integer_width(type);
    if (bits > 64u) return false;
    if (type->is_unsigned) {
        maximum = bits == 64u ? UINT64_MAX : (UINT64_C(1) << bits) - 1u;
    } else {
        maximum = bits == 64u ? (uint64_t)INT64_MAX
                              : (UINT64_C(1) << (bits - 1u)) - 1u;
    }
    return value <= maximum;
}

Expr* expr_integer_literal(uint64_t val, unsigned base,
                           bool unsigned_suffix, unsigned long_suffix,
                           SourceLoc loc) {
    Type* candidates[6];
    size_t count = 0u;
    bool decimal = base == 10u;
    Type* selected = NULL;

#define ADD_LITERAL_CANDIDATE(candidate) candidates[count++] = (candidate)
    if (unsigned_suffix) {
        if (long_suffix == 0u) {
            ADD_LITERAL_CANDIDATE(type_uint);
            ADD_LITERAL_CANDIDATE(type_ulong);
            ADD_LITERAL_CANDIDATE(type_ullong);
        } else if (long_suffix == 1u) {
            ADD_LITERAL_CANDIDATE(type_ulong);
            ADD_LITERAL_CANDIDATE(type_ullong);
        } else {
            ADD_LITERAL_CANDIDATE(type_ullong);
        }
    } else if (long_suffix == 0u) {
        ADD_LITERAL_CANDIDATE(type_int);
        if (!decimal) ADD_LITERAL_CANDIDATE(type_uint);
        ADD_LITERAL_CANDIDATE(type_long);
        if (!decimal) ADD_LITERAL_CANDIDATE(type_ulong);
        ADD_LITERAL_CANDIDATE(type_llong);
        if (!decimal) ADD_LITERAL_CANDIDATE(type_ullong);
    } else if (long_suffix == 1u) {
        ADD_LITERAL_CANDIDATE(type_long);
        if (!decimal) ADD_LITERAL_CANDIDATE(type_ulong);
        ADD_LITERAL_CANDIDATE(type_llong);
        if (!decimal) ADD_LITERAL_CANDIDATE(type_ullong);
    } else {
        ADD_LITERAL_CANDIDATE(type_llong);
        if (!decimal) ADD_LITERAL_CANDIDATE(type_ullong);
    }
#undef ADD_LITERAL_CANDIDATE

    for (size_t i = 0u; i < count; ++i) {
        if (integer_literal_fits(candidates[i], val)) {
            selected = candidates[i];
            break;
        }
    }
    if (!selected) {
        rcc_error(loc, "integer literal has no representable C17 type");
        selected = type_ullong;
    }

    {
        Expr* expression = expr_int((int64_t)val, loc);
        expression->type = selected;
        return expression;
    }
}

Expr* expr_float(double val, SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = EXPR_FLOAT_LIT;
    e->loc = loc;
    e->float_val = val;
    e->type = type_double;
    return e;
}

Expr* expr_bitint_literal(uint64_t value, bool is_unsigned, SourceLoc loc) {
    unsigned width = 0u;
    uint64_t remaining = value;
    Type* type;
    Expr* expression;
    while (remaining != 0u) {
        ++width;
        remaining >>= 1u;
    }
    if (is_unsigned) {
        if (width == 0u) width = 1u;
    } else {
        if (width >= 64u) {
            if (value > (uint64_t)INT64_MAX) return NULL;
            width = 64u;
        } else {
            ++width;
            if (width < 2u) width = 2u;
        }
    }
    type = type_bitint(width, is_unsigned);
    if (!type) return NULL;
    expression = expr_int((int64_t)value, loc);
    expression->type = type;
    return expression;
}

Expr* expr_char(char val, SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = EXPR_CHAR_LIT;
    e->loc = loc;
    e->char_val = val;
    e->char_element_width = 1u;
    e->type = type_int;  /* char literals have type int in C */
    return e;
}

Expr* expr_char_encoded(uint32_t val, uint8_t element_width, SourceLoc loc) {
    Expr* e;
    if ((element_width != 2u && element_width != 4u) ||
        (element_width == 2u && val > UINT16_MAX) ||
        (element_width == 4u && val > UINT32_MAX)) {
        rcc_fatal("invalid encoded character literal value");
    }
    e = expr_allocate(loc);
    e->kind = EXPR_CHAR_LIT;
    e->loc = loc;
    e->int_val = (int64_t)val;
    e->char_element_width = element_width;
    e->type = element_width == 2u ? type_char16 : type_char32;
    return e;
}

uint32_t expr_char_code_unit(const Expr* expr) {
    if (!expr || expr->kind != EXPR_CHAR_LIT) return 0u;
    if (expr->char_element_width == 2u ||
        expr->char_element_width == 4u) {
        return (uint32_t)expr->int_val;
    }
    if (expr->type == type_int && !expr->is_cxx_utf8_literal) {
        /* In C, an ordinary character constant has type int after the
         * execution byte is converted through RinOS's signed plain char. */
        return (uint32_t)(int32_t)(int8_t)(uint8_t)expr->char_val;
    }
    return (uint8_t)expr->char_val;
}

Expr* expr_string(const char* val, SourceLoc loc) {
    return expr_string_n(val, strlen(val), loc);
}

Expr* expr_string_n(const char* val, size_t length, SourceLoc loc) {
    return expr_string_encoded_n(val, length, 1u, loc);
}

Expr* expr_string_encoded_n(const char* val, size_t byte_length,
                            uint8_t element_width, SourceLoc loc) {
    Type* element_type;
    size_t code_unit_count;
    Expr* e = expr_allocate(loc);
    if (element_width != 1u && element_width != 2u &&
        element_width != 4u) {
        rcc_fatal("invalid string literal code-unit width %u",
                  (unsigned)element_width);
    }
    if (byte_length % element_width != 0u ||
        byte_length > SIZE_MAX - element_width) {
        rcc_fatal("invalid encoded string literal size");
    }
    code_unit_count = byte_length / element_width;
    if (code_unit_count >= INT_MAX) {
        rcc_fatal("string literal exceeds array length limit");
    }
    e->kind = EXPR_STRING_LIT;
    e->loc = loc;
    e->str_val = rcc_alloc(byte_length + element_width);
    memcpy((void*)e->str_val, val, byte_length);
    memset((char*)e->str_val + byte_length, 0, element_width);
    e->str_length = code_unit_count;
    e->str_byte_length = byte_length;
    e->str_element_width = element_width;
    element_type = element_width == 1u ? type_char
                 : element_width == 2u ? type_ushort : type_uint;
    e->type = type_array(element_type, (int)code_unit_count + 1);
    return e;
}

Expr* expr_ident(const char* name, SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = EXPR_IDENT;
    e->loc = loc;
    e->ident_name = name;
    e->ident_decl = NULL;
    e->type = NULL;  /* Set during sema */
    return e;
}

Expr* expr_cxx_this(SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = EXPR_CXX_THIS;
    e->loc = loc;
    e->type = NULL;
    e->cxx_this_stack_offset = -1;
    return e;
}

Expr* expr_unary(ExprKind kind, Expr* operand, SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = kind;
    e->loc = loc;
    e->unary_operand = operand;
    e->cxx_noexcept_value_valid = false;
    e->cxx_noexcept_value = false;
    e->cxx_member_pointer_form = false;
    e->cxx_member_pointer_form_overload_set = false;
    e->cxx_member_pointer_form_access = 0u;
    e->cxx_member_pointer_form_declaring_class = NULL;
    e->cxx_member_pointer_form_designating_class = NULL;
    e->cxx_overloadable_address_of = false;
    e->type = NULL;  /* Set during sema */
    return e;
}

Expr* expr_binary(ExprKind kind, Expr* lhs, Expr* rhs, SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = kind;
    e->loc = loc;
    e->binary_lhs = lhs;
    e->binary_rhs = rhs;
    e->type = NULL;  /* Set during sema */
    return e;
}

Expr* expr_cond(Expr* test, Expr* then_expr, Expr* else_expr, SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = EXPR_COND;
    e->loc = loc;
    e->cond_test = test;
    e->cond_then = then_expr;
    e->cond_else = else_expr;
    e->type = NULL;
    return e;
}

Expr* expr_call(Expr* func, ExprList* args, SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = EXPR_CALL;
    e->loc = loc;
    e->call_func = func;
    e->call_args = args;
    e->call_result_offset = 0;
    e->call_abi_function_type = NULL;
    e->call_member_pointer_application = NULL;
    e->call_method = NULL;
    e->cxx_selected_method = NULL;
    e->cxx_call_is_noexcept = false;
    e->cxx_temporary_source = NULL;
    e->cxx_temporary_owner = NULL;
    e->cxx_temporary_cleanups = NULL;
    e->cxx_typeinfo_hash_code = false;
    e->cxx_typeinfo_name = false;
    e->cxx_typeinfo_before = false;
    e->call_is_virtual = false;
    e->call_virtual_index = -1;
    e->call_virtual_object = NULL;
    e->call_is_new = false;
    e->call_new_value_init = false;
    e->call_new_is_array = false;
    e->call_new_brace_init = false;
    e->call_new_array_cookie = false;
    e->call_new_default_member_initializers = false;
    e->call_new_type = NULL;
    e->call_new_count = NULL;
    e->call_new_args = NULL;
    e->call_new_deallocation_function = NULL;
    e->call_new_placement_deallocation_function = NULL;
    e->call_new_constructor = NULL;
    e->call_new_default_constructor = NULL;
    e->call_new_default_args = NULL;
    e->call_is_delete = false;
    e->call_delete_is_array = false;
    e->call_delete_deallocation_function = NULL;
    e->call_delete_cleanup = NULL;
    e->call_delete_destructor = NULL;
    e->call_delete_array_cleanup = NULL;
    e->call_delete_array_destructor = NULL;
    e->call_delete_cleanup_field = NULL;
    e->call_delete_array_cleanup_field = NULL;
    e->call_delete_cleanup_invalid = 0;
    e->call_delete_array_cleanup_invalid = 0;
    e->call_delete_object_type = NULL;
    e->type = NULL;
    return e;
}

Expr* expr_index(Expr* base, Expr* index, SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = EXPR_INDEX;
    e->loc = loc;
    e->index_base = base;
    e->index_expr = index;
    e->type = NULL;
    return e;
}

Expr* expr_member(Expr* base, const char* name, SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = EXPR_MEMBER;
    e->loc = loc;
    e->member_base = base;
    e->member_name = name;
    e->member_field = NULL;
    e->type = NULL;
    return e;
}

Expr* expr_cast(Type* type, Expr* expr, SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = EXPR_CAST;
    e->loc = loc;
    e->cast_expr = expr;
    e->cast_type = type;
    if (expr) e->fenv_round_mode = expr->fenv_round_mode;
    e->type = type;
    return e;
}

Expr* expr_cxx_typeid(Type* operand_type, Expr* operand,
                      bool operand_is_type, SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = EXPR_CXX_TYPEID;
    e->loc = loc;
    e->cxx_typeid_operand_type = operand_type;
    e->cxx_typeid_operand = operand;
    e->cxx_typeid_symbol = NULL;
    e->cxx_typeid_is_type = operand_is_type;
    e->cxx_typeid_dynamic = false;
    e->type = NULL;
    return e;
}

Expr* expr_sizeof_expr(Expr* expr, SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = EXPR_SIZEOF;
    e->loc = loc;
    e->unary_operand = expr;
    e->sizeof_type = NULL;
    e->type = type_uint;
    return e;
}

Expr* expr_sizeof_type(Type* type, SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = EXPR_SIZEOF;
    e->loc = loc;
    e->unary_operand = NULL;
    e->sizeof_type = type;
    e->type = type_uint;
    return e;
}

Expr* expr_sizeof_pack(const char* name, SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = EXPR_SIZEOF;
    e->loc = loc;
    e->unary_operand = NULL;
    e->sizeof_type = NULL;
    e->sizeof_pack_name = name;
    e->type = type_uint;
    return e;
}

Expr* expr_cxx_fold(const char* pack_name, ExprKind operator_kind,
                    bool left_fold, SourceLoc loc) {
    Expr* e = rcc_alloc(sizeof(*e));
    e->kind = EXPR_CXX_FOLD;
    e->loc = loc;
    e->cxx_fold_pack_name = pack_name;
    e->cxx_fold_operator = operator_kind;
    e->cxx_fold_left = left_fold;
    e->cxx_fold_init = NULL;
    e->cxx_fold_pattern = NULL;
    e->type = NULL;
    return e;
}

Expr* expr_alignof_type(Type* type, SourceLoc loc) {
    Expr* expression = rcc_alloc(sizeof(*expression));
    expression->kind = EXPR_ALIGNOF;
    expression->loc = loc;
    expression->unary_operand = NULL;
    expression->sizeof_type = type;
    expression->type = type_uint;
    return expression;
}

Expr* expr_generic(Expr* control, GenericAssociation* associations,
                   SourceLoc loc) {
    Expr* expression = rcc_alloc(sizeof(*expression));
    expression->kind = EXPR_GENERIC;
    expression->loc = loc;
    expression->generic_control = control;
    expression->generic_associations = associations;
    return expression;
}

Expr* expr_cxx_requires(ExprList* requirements, SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = EXPR_CXX_REQUIRES;
    e->loc = loc;
    e->cxx_requires_items = requirements;
    e->cxx_requires_params = NULL;
    e->cxx_requires_types = NULL;
    e->cxx_requires_nested = NULL;
    e->cxx_requires_compound = NULL;
    e->type = NULL;
    return e;
}

Expr* expr_vararg(ExprKind kind, Expr* list, Expr* second, Type* type,
                  SourceLoc loc) {
    Expr* expression = rcc_alloc(sizeof(*expression));
    expression->kind = kind;
    expression->loc = loc;
    expression->va_list_operand = list;
    expression->va_second_operand = second;
    expression->va_arg_type = type;
    expression->va_arg_result_offset = 0;
    expression->type = kind == EXPR_VA_ARG ? type : type_void;
    return expression;
}

void generic_association_append(GenericAssociation** list, Type* type,
                                Expr* expression, SourceLoc loc) {
    GenericAssociation* association = rcc_alloc(sizeof(*association));
    GenericAssociation** tail = list;
    association->type = type;
    association->expr = expression;
    association->loc = loc;
    while (*tail) tail = &(*tail)->next;
    *tail = association;
}

Expr* expr_initializer_list(ExprList* items, SourceLoc loc) {
    Expr* e = expr_allocate(loc);
    e->kind = EXPR_COMPOUND;
    e->loc = loc;
    e->compound_type = NULL;
    e->compound_init = items;
    e->compound_offset = 0;
    e->compound_value_init = false;
    e->compound_address_taken = false;
    e->compound_copy_init = false;
    e->compound_copy_list_init = false;
    e->compound_paren_init = false;
    e->compound_direct_list_init = false;
    e->compound_designator_wrapper = false;
    e->compound_cxx_default_member_normalized = false;
    e->compound_cxx_default_member_init_only = false;
    e->compound_cxx_initializer_list_argument = false;
    e->compound_cxx_initializer_list_materialized = false;
    e->compound_cxx_initializer_list_array = NULL;
    e->compound_static_symbol = NULL;
    e->compound_constructor = NULL;
    e->type = NULL;
    return e;
}

/* ═══════════════════════════════════════
 * Statement Constructors
 * ═══════════════════════════════════════ */

Stmt* stmt_expr(Expr* expr, SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_EXPR;
    s->loc = loc;
    s->expr = expr;
    return s;
}

Stmt* stmt_block(StmtList* stmts, SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_BLOCK;
    s->loc = loc;
    s->block_no_scope = false;
    s->block_stmts = stmts;
    return s;
}

Stmt* stmt_if(Expr* cond, Stmt* then_stmt, Stmt* else_stmt, SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_IF;
    s->loc = loc;
    s->if_is_constexpr = false;
    s->if_cond = cond;
    s->if_then = then_stmt;
    s->if_else = else_stmt;
    return s;
}

Stmt* stmt_while(Expr* cond, Stmt* body, SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_WHILE;
    s->loc = loc;
    s->while_cond = cond;
    s->while_body = body;
    return s;
}

Stmt* stmt_do(Stmt* body, Expr* cond, SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_DO;
    s->loc = loc;
    s->while_body = body;
    s->while_cond = cond;
    return s;
}

Stmt* stmt_for(Stmt* init, Expr* cond, Expr* inc, Stmt* body, SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_FOR;
    s->loc = loc;
    s->for_init = init;
    s->for_cond = cond;
    s->for_inc = inc;
    s->for_body = body;
    return s;
}

Stmt* stmt_switch(Expr* expr, Stmt* body, SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_SWITCH;
    s->loc = loc;
    s->switch_expr = expr;
    s->switch_body = body;
    return s;
}

Stmt* stmt_case(Expr* val, Stmt* stmt, SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_CASE;
    s->loc = loc;
    s->case_val = val;
    s->case_stmt = stmt;
    return s;
}

Stmt* stmt_default(Stmt* stmt, SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_DEFAULT;
    s->loc = loc;
    s->default_stmt = stmt;
    return s;
}

Stmt* stmt_break(SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_BREAK;
    s->loc = loc;
    return s;
}

Stmt* stmt_continue(SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_CONTINUE;
    s->loc = loc;
    return s;
}

Stmt* stmt_return(Expr* val, SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_RETURN;
    s->loc = loc;
    s->return_reference_result = false;
    s->return_reference_temporary_offset = 0;
    s->return_val = val;
    return s;
}

Stmt* stmt_goto(const char* label, SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_GOTO;
    s->loc = loc;
    s->goto_label = label;
    return s;
}

Stmt* stmt_label(const char* name, Stmt* stmt, SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_LABEL;
    s->loc = loc;
    s->label_name = name;
    s->label_stmt = stmt;
    return s;
}

Stmt* stmt_decl(Decl* decl, SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_DECL;
    s->loc = loc;
    s->decl = decl;
    return s;
}

Stmt* stmt_null(SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_NULL;
    s->loc = loc;
    return s;
}

Stmt* stmt_asm(const char* templ, AsmOperand* outputs, AsmOperand* inputs,
               AsmClobber* clobbers, bool is_volatile, bool is_basic,
               SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_ASM;
    s->loc = loc;
    s->asm_template = templ;
    s->asm_outputs = outputs;
    s->asm_inputs = inputs;
    s->asm_clobbers = clobbers;
    s->asm_volatile = is_volatile || is_basic;
    s->asm_basic = is_basic;
    return s;
}

Stmt* stmt_try(Stmt* body, CxxCatch* catches, SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_TRY;
    s->loc = loc;
    s->try_body = body;
    s->try_catches = catches;
    s->try_frame_offset = 0;
    s->try_frame_size = 0;
    s->try_coroutine_frame_offset = 0u;
    s->try_coroutine_frame_offset_valid = false;
    return s;
}

Stmt* stmt_throw(Expr* expression, SourceLoc loc) {
    Stmt* s = rcc_alloc(sizeof(Stmt));
    s->kind = STMT_THROW;
    s->loc = loc;
    s->throw_expr = expression;
    return s;
}

AsmOperand* asm_operand_new(const char* constraint, Expr* expr) {
    AsmOperand* op = rcc_alloc(sizeof(AsmOperand));
    op->constraint = constraint;
    op->expr = expr;
    op->assigned_gpr = -1;
    op->next = NULL;
    return op;
}

AsmClobber* asm_clobber_new(const char* reg) {
    AsmClobber* cl = rcc_alloc(sizeof(AsmClobber));
    cl->reg = reg;
    cl->next = NULL;
    return cl;
}

/* ═══════════════════════════════════════
 * Declaration Constructors
 * ═══════════════════════════════════════ */

Decl* decl_var(const char* name, Type* type, Expr* init, SourceLoc loc) {
    Decl* d = rcc_alloc(sizeof(Decl));
    d->kind = DECL_VAR;
    d->name = name;
    d->link_name = name;
    d->type = type;
    d->loc = loc;
    d->is_module_imported_record = false;
    d->is_weak = false;
    d->param_default = NULL;
    d->var_init = init;
    d->var_init_priority = 0u;
    d->var_debug_const_value = 0;
    d->var_debug_const_unsigned_value = 0u;
    d->var_debug_const_float_bits = 0u;
    d->var_debug_const_float_size = 0u;
    d->var_debug_const_value_float = false;
    d->var_debug_const_value_unsigned = false;
    d->var_debug_const_value_valid = false;
    d->var_offset = 0;
    d->var_register_name = NULL;
    d->var_reference_temporary_offset = 0;
    d->var_reference_temporary_owner = NULL;
    d->var_reference_temporary_source = NULL;
    d->var_reference_temporary_alternate_type = NULL;
    d->var_reference_temporary_plan = NULL;
    d->var_reference_temporary_variant_offset = 0;
    d->var_reference_temporary_storage_size = 0;
    d->var_reference_temporary_storage_align = 0;
    d->var_reference_temporary_guard = NULL;
    d->var_dynamic_initializer = false;
    d->var_vla_size_offset = 0;
    d->var_vla_extent_offset = 0;
    d->var_vla_extent_count = 0;
    d->var_vla_scope_offset = 0;
    d->var_is_global = false;
    d->var_is_static_local = false;
    d->var_is_block_extern = false;
    d->var_is_thread_local = false;
    d->var_is_auto = false;
    d->var_is_decltype_auto = false;
    d->var_is_auto_reference = false;
    d->var_is_auto_rvalue_reference = false;
    d->var_is_auto_pointer = false;
    d->var_is_auto_const = false;
    d->var_is_constexpr = false;
    d->var_is_constinit = false;
    d->var_is_inline = false;
    d->var_is_deprecated = false;
    d->var_deprecated_message = NULL;
    d->var_cleanup = NULL;
    d->var_cleanups = NULL;
    return d;
}

Decl* decl_func(const char* name, Type* type, DeclList* params, Stmt* body, SourceLoc loc) {
    Decl* d = rcc_alloc(sizeof(Decl));
    d->kind = DECL_FUNC;
    d->name = name;
    d->link_name = name;
    d->type = type;
    d->loc = loc;
    d->is_module_imported_record = false;
    d->is_weak = false;
    d->param_default = NULL;
    d->func_params = params;
    d->func_body = body;
    d->func_this_param = NULL;
    d->func_method_owner = NULL;
    d->func_friend_access = NULL;
    d->func_is_hidden_friend = false;
    d->func_is_deleted = false;
    d->func_is_inline = false;
    d->func_is_naked = false;
    d->func_is_defined = (body != NULL);
    d->func_is_coroutine = false;
    d->func_coroutine_fallthrough_return_added = false;
    d->func_coroutine_return_overloads_checked = false;
    d->func_coroutine_next_suspend_index = 1u;
    d->func_coroutine_promise_type = NULL;
    d->func_coroutine_promise_object = NULL;
    d->func_coroutine_get_return_object_call = NULL;
    d->func_coroutine_get_return_object_checked = false;
    d->func_coroutine_initial_suspend_plan = NULL;
    d->func_coroutine_final_suspend_plan = NULL;
    d->func_coroutine_final_suspend_nothrow_checked = false;
    d->func_coroutine_unhandled_exception_call = NULL;
    d->func_coroutine_promise_lookup_attempted = false;
    d->func_is_template_instance = false;
    d->func_is_explicit_template_specialization = false;
    d->func_template_owner = NULL;
    d->func_template_args = NULL;
    d->func_template_arg_count = 0;
    d->func_template_value_args = NULL;
    d->func_template_value_present = NULL;
    d->func_template_pack_args = NULL;
    d->func_template_pack_values = NULL;
    d->func_template_pack_value_present = NULL;
    d->func_template_pack_count = -1;
    d->func_template_pack_offsets = NULL;
    d->func_template_pack_counts = NULL;
    d->func_has_explicit_variadic_ellipsis = false;
    d->func_has_cxx_linkage = false;
    d->func_has_local_linkage = false;
    d->func_is_cxx_method = false;
    d->func_is_cxx_constructor = false;
    d->func_is_cxx_destructor = false;
    d->func_is_user_provided = false;
    d->func_cxx_constraint_unsatisfied = false;
    d->func_cxx_constraint = NULL;
    d->func_cxx_constraint_context = NULL;
    d->func_is_constexpr = false;
    d->func_is_consteval = false;
    d->func_is_noreturn = false;
    d->func_is_noexcept = false;
    d->func_is_deprecated = false;
    d->func_deprecated_message = NULL;
    d->func_noexcept_expr = NULL;
    d->func_is_auto_return = false;
    d->func_is_decltype_auto_return = false;
    d->func_cxx_namespace = NULL;
    d->func_cxx_namespace_scope = NULL;
    d->func_overload_next = NULL;
    return d;
}

Decl* decl_param(const char* name, Type* type, int index, SourceLoc loc) {
    Decl* d = rcc_alloc(sizeof(Decl));
    d->kind = DECL_PARAM;
    d->name = name;
    d->link_name = name;
    d->type = type;
    d->loc = loc;
    d->is_weak = false;
    d->param_default = NULL;
    d->param_index = index;
    d->param_array_type = NULL;
    d->param_is_pack = false;
    d->param_is_deprecated = false;
    d->param_deprecated_message = NULL;
    d->param_is_cxx_indirect = false;
    return d;
}

Decl* decl_typedef(const char* name, Type* type, SourceLoc loc) {
    Decl* d = rcc_alloc(sizeof(Decl));
    d->kind = DECL_TYPEDEF;
    d->name = name;
    d->link_name = name;
    d->type = type;
    d->loc = loc;
    d->is_weak = false;
    d->param_default = NULL;
    d->typedef_is_deprecated = false;
    d->typedef_deprecated_message = NULL;
    d->typedef_type = type;
    return d;
}

Decl* decl_struct(const char* name, DeclList* fields, SourceLoc loc) {
    Decl* d = rcc_alloc(sizeof(Decl));
    d->kind = DECL_STRUCT;
    d->name = name;
    d->link_name = name;
    d->loc = loc;
    d->is_weak = false;
    d->param_default = NULL;
    d->struct_fields = fields;
    return d;
}

Decl* decl_union(const char* name, DeclList* fields, SourceLoc loc) {
    Decl* d = rcc_alloc(sizeof(Decl));
    d->kind = DECL_UNION;
    d->name = name;
    d->link_name = name;
    d->loc = loc;
    d->is_weak = false;
    d->param_default = NULL;
    d->struct_fields = fields;
    return d;
}

Decl* decl_enum(const char* name, DeclList* consts, SourceLoc loc) {
    Decl* d = rcc_alloc(sizeof(Decl));
    d->kind = DECL_ENUM;
    d->name = name;
    d->link_name = name;
    d->loc = loc;
    d->is_weak = false;
    d->param_default = NULL;
    d->enum_consts = consts;
    return d;
}

Decl* decl_enum_const(const char* name, int64_t val, SourceLoc loc) {
    Decl* d = rcc_alloc(sizeof(Decl));
    d->kind = DECL_ENUM_CONST;
    d->name = name;
    d->link_name = name;
    d->loc = loc;
    d->is_weak = false;
    d->type = type_int;
    d->param_default = NULL;
    d->enum_val = val;
    return d;
}

Decl* decl_static_assert(Expr* expression, const char* message,
                         SourceLoc loc) {
    Decl* d = rcc_alloc(sizeof(Decl));
    d->kind = DECL_STATIC_ASSERT;
    d->name = NULL;
    d->link_name = NULL;
    d->type = type_int;
    d->loc = loc;
    d->is_weak = false;
    d->param_default = NULL;
    d->static_assert_expr = expression;
    d->static_assert_message = message;
    return d;
}

const char* decl_link_name(const Decl* decl) {
    if (!decl) return NULL;
    return decl->link_name ? decl->link_name : decl->name;
}

/* ═══════════════════════════════════════
 * AST
 * ═══════════════════════════════════════ */

AST* ast_new(void) {
    AST* ast = rcc_alloc(sizeof(AST));
    ast->decls = NULL;
    return ast;
}

void ast_add_decl(AST* ast, Decl* decl) {
    decllist_append(&ast->decls, decl);
}

/* ═══════════════════════════════════════
 * List Utilities
 * ═══════════════════════════════════════ */

ExprList* exprlist_new(Expr* expr) {
    ExprList* list = rcc_alloc(sizeof(ExprList));
    list->expr = expr;
    list->cxx_temporary_owner = NULL;
    list->cxx_temporary_cleanups = NULL;
    list->cxx_temporary_lifetime_extended = false;
    list->cxx_temporary_static_storage = false;
    list->cxx_temporary_is_parameter_object = false;
    list->cxx_constructor_argument_offset = 0;
    list->cxx_temporary_next = NULL;
    list->next = NULL;
    return list;
}

void exprlist_append(ExprList** list, Expr* expr) {
    ExprList* node = exprlist_new(expr);
    if (!*list) {
        *list = node;
    } else {
        ExprList* p = *list;
        while (p->next) p = p->next;
        p->next = node;
    }
}

void exprlist_append_designated(ExprList** list, Expr* expr,
                                InitDesignatorKind kind, int64_t index,
                                const char* field) {
    ExprList* node = exprlist_new(expr);
    node->designator_kind = kind;
    node->designator_index = index;
    node->designator_field = field;
    if (!*list) {
        *list = node;
    } else {
        ExprList* item = *list;
        while (item->next) item = item->next;
        item->next = node;
    }
}

int exprlist_len(ExprList* list) {
    int n = 0;
    while (list) {
        n++;
        list = list->next;
    }
    return n;
}

StmtList* stmtlist_new(Stmt* stmt) {
    StmtList* list = rcc_alloc(sizeof(StmtList));
    list->stmt = stmt;
    list->next = NULL;
    return list;
}

void stmtlist_append(StmtList** list, Stmt* stmt) {
    StmtList* node = stmtlist_new(stmt);
    if (!*list) {
        *list = node;
    } else {
        StmtList* p = *list;
        while (p->next) p = p->next;
        p->next = node;
    }
}

DeclList* decllist_new(Decl* decl) {
    DeclList* list = rcc_alloc(sizeof(DeclList));
    list->decl = decl;
    list->next = NULL;
    return list;
}

void decllist_append(DeclList** list, Decl* decl) {
    DeclList* node = decllist_new(decl);
    if (!*list) {
        *list = node;
    } else {
        DeclList* p = *list;
        while (p->next) p = p->next;
        p->next = node;
    }
}
