#include "ir_pass.h"
#include "ast.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

/* The IR-only executable links the production C effective-alias relation
 * from ast.c without constructing the parser or its module state. */
bool rcc_parser_is_cxx_mode(void) { return false; }
bool rcc_parser_cxx_standard_at_least(int standard)
{
    (void)standard;
    return false;
}
bool rcc_parser_module_reachable_lookup_enabled(void) { return false; }
bool rcc_parser_module_reachable_current_record_private(void) { return false; }

static size_t count_opcode(const RccIrFunction* function,
                           RccIrOpcode opcode);
static void assert_returned_constant(const RccIrFunction* function,
                                     uint64_t expected);

static RccIrValue append_const(RccIrBlock* block, RccIrType type,
                               uint64_t value)
{
    RccIrInstruction* instruction = rcc_ir_append(
        block, RCC_IR_CONST_INT, type, NULL, 0u, NULL, 0u);
    assert(instruction != NULL);
    rcc_ir_set_immediate(instruction, value);
    return instruction->result;
}

static RccIrValue append_binary(RccIrBlock* block, RccIrOpcode opcode,
                                RccIrType type, RccIrValue left,
                                RccIrValue right)
{
    RccIrValue operands[] = {left, right};
    RccIrInstruction* instruction = rcc_ir_append(
        block, opcode, type, operands, 2u, NULL, 0u);
    assert(instruction != NULL);
    return instruction->result;
}

static RccIrValue append_alloca(RccIrBlock* block, uint64_t size)
{
    RccIrInstruction* instruction = rcc_ir_append(
        block, RCC_IR_ALLOCA, rcc_ir_type_pointer(0u), NULL, 0u,
        NULL, 0u);
    assert(instruction != NULL);
    rcc_ir_set_immediate(instruction, size);
    return instruction->result;
}

static RccIrValue append_symbol_address(RccIrBlock* block,
                                        const char* symbol)
{
    RccIrInstruction* instruction = rcc_ir_append(
        block, RCC_IR_SYMBOL_ADDRESS, rcc_ir_type_pointer(0u), NULL, 0u,
        NULL, 0u);
    assert(instruction != NULL);
    rcc_ir_set_callee(instruction, symbol);
    return instruction->result;
}

static void append_store(RccIrBlock* block, RccIrValue value,
                         RccIrValue address)
{
    RccIrValue operands[] = {value, address};
    assert(rcc_ir_append(block, RCC_IR_STORE, rcc_ir_type_void(),
                         operands, 2u, NULL, 0u) != NULL);
}

static RccIrValue append_load(RccIrBlock* block, RccIrType type,
                              RccIrValue address)
{
    RccIrInstruction* instruction = rcc_ir_append(
        block, RCC_IR_LOAD, type, &address, 1u, NULL, 0u);
    assert(instruction != NULL);
    return instruction->result;
}

static void append_branch(RccIrBlock* block, RccIrBlockId target)
{
    assert(rcc_ir_append(block, RCC_IR_BRANCH, rcc_ir_type_void(),
                         NULL, 0u, &target, 1u) != NULL);
}

static void append_cond_branch(RccIrBlock* block, RccIrValue condition,
                               RccIrBlockId then_target,
                               RccIrBlockId else_target)
{
    RccIrBlockId targets[] = {then_target, else_target};
    assert(rcc_ir_append(block, RCC_IR_COND_BRANCH, rcc_ir_type_void(),
                         &condition, 1u, targets, 2u) != NULL);
}

static RccIrValue append_select(RccIrBlock* block, RccIrType type,
                                RccIrValue condition, RccIrValue when_true,
                                RccIrValue when_false)
{
    RccIrValue operands[] = {condition, when_true, when_false};
    RccIrInstruction* instruction = rcc_ir_append(
        block, RCC_IR_SELECT, type, operands, 3u, NULL, 0u);
    assert(instruction != NULL);
    return instruction->result;
}

static void append_return(RccIrBlock* block, RccIrValue value)
{
    assert(rcc_ir_append(block, RCC_IR_RETURN, rcc_ir_type_void(),
                         &value, 1u, NULL, 0u) != NULL);
}

static void verify_c_effective_alias_compatibility(void)
{
    Type integer = {0};
    Type character = {0};
    Type floating = {0};
    Type aggregate = {0};
    TypeField member = {0};
    Type may_alias = {0};

    integer.kind = TYPE_INT;
    integer.size = 4;
    integer.align = 4;
    character.kind = TYPE_CHAR;
    character.size = 1;
    character.align = 1;
    floating.kind = TYPE_FLOAT;
    floating.size = 4;
    floating.align = 4;
    member.type = &integer;
    aggregate.kind = TYPE_STRUCT;
    aggregate.size = 4;
    aggregate.align = 4;
    aggregate.fields = &member;
    may_alias = floating;
    may_alias.may_alias = true;

    assert(type_c_effective_alias_compatible(&integer, &integer));
    assert(type_c_effective_alias_compatible(&character, &floating));
    assert(type_c_effective_alias_compatible(&aggregate, &integer));
    assert(type_c_effective_alias_compatible(&may_alias, &integer));
    assert(!type_c_effective_alias_compatible(&integer, &floating));
    assert(!type_c_effective_alias_compatible(&aggregate, &floating));
}

static void verify_dominator_memory_facts_reach_single_predecessor(void)
{
    static Type integer = {
        .kind = TYPE_INT,
        .size = 4,
        .align = 4,
    };
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType pointer = rcc_ir_type_pointer(0u);
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "dominator_memory_fact", i32, NULL, 0u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrBlock* continuation = rcc_ir_block_add(function, "continuation");
    RccIrValue size = append_const(entry, i32, 4u);
    RccIrInstruction* allocation = rcc_ir_append(
        entry, RCC_IR_CALL, pointer, &size, 1u, NULL, 0u);
    RccIrValue stored = append_const(entry, i32, 0x13579bdfu);
    RccIrInstruction* store;
    RccIrInstruction* load;
    RccIrOptimizationStats stats;
    size_t load_count = 0u;
    RccIrBlock* block;
    char error[256];

    assert(allocation != NULL);
    rcc_ir_set_callee(allocation, "malloc");
    store = rcc_ir_append(
        entry, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){stored, allocation->result}, 2u, NULL, 0u);
    assert(store != NULL);
    store->source_access_type = &integer;
    append_branch(entry, continuation->id);

    load = rcc_ir_append(
        continuation, RCC_IR_LOAD, i32, &allocation->result,
        1u, NULL, 0u);
    assert(load != NULL);
    load->source_access_type = &integer;
    append_return(continuation, load->result);

    assert(rcc_ir_optimize_function(
        function, 2u, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    (void)load;
    for (block = function->first_block; block; block = block->next) {
        RccIrInstruction* instruction;
        for (instruction = block->first; instruction;
             instruction = instruction->next) {
            if (instruction->opcode == RCC_IR_LOAD) ++load_count;
        }
    }
    assert(load_count == 0u);
    assert_returned_constant(function, 0x13579bdfu);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_dominator_memory_facts_at_join(void)
{
    static Type integer = {
        .kind = TYPE_INT,
        .size = 4,
        .align = 4,
    };
    static Type character = {
        .kind = TYPE_CHAR,
        .size = 1,
        .align = 1,
    };
    RccIrType i8 = rcc_ir_type_integer(8u);
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType i1 = rcc_ir_type_integer(1u);
    RccIrType pointer = rcc_ir_type_pointer(0u);
    RccIrType parameters[] = {i1};

    for (unsigned char_write = 0u; char_write < 3u; ++char_write) {
        RccIrModule* module = rcc_ir_module_create();
        RccIrFunction* function = rcc_ir_function_add(
            module, char_write ? "join_fact_invalidated" : "join_fact_kept",
            i32, parameters, 1u);
        RccIrBlock* entry = rcc_ir_block_add(function, "entry");
        RccIrBlock* left = rcc_ir_block_add(function, "left");
        RccIrBlock* right = rcc_ir_block_add(function, "right");
        RccIrBlock* merge = rcc_ir_block_add(function, "merge");
        RccIrValue size = append_const(entry, i32, 4u);
        RccIrInstruction* allocation = rcc_ir_append(
            entry, RCC_IR_CALL, pointer, &size, 1u, NULL, 0u);
        RccIrValue stored = append_const(entry, i32, 0x13579bdfu);
        RccIrInstruction* store;
        RccIrInstruction* load;
        RccIrOptimizationStats stats;
        char error[256];

        assert(allocation != NULL);
        rcc_ir_set_callee(allocation, "malloc");
        store = rcc_ir_append(
            entry, RCC_IR_STORE, rcc_ir_type_void(),
            (RccIrValue[]){stored, allocation->result}, 2u, NULL, 0u);
        assert(store != NULL);
        store->source_access_type = &integer;
        append_cond_branch(entry, function->parameters[0],
                           left->id, right->id);
        if (char_write == 1u) {
            RccIrValue offset = append_const(left, i32, 1u);
            RccIrInstruction* byte_address = rcc_ir_append(
                left, RCC_IR_GEP, pointer,
                (RccIrValue[]){allocation->result, offset},
                2u, NULL, 0u);
            RccIrValue replacement = append_const(left, i8, 0xabu);
            RccIrInstruction* byte_store;
            assert(byte_address != NULL);
            rcc_ir_set_immediate(byte_address, 1u);
            byte_store = rcc_ir_append(
                left, RCC_IR_STORE, rcc_ir_type_void(),
                (RccIrValue[]){replacement, byte_address->result},
                2u, NULL, 0u);
            assert(byte_store != NULL);
            byte_store->source_access_type = &character;
        } else if (char_write == 2u) {
            RccIrBlock* predecessors[] = {left, right};
            for (size_t predecessor = 0u; predecessor < 2u;
                 ++predecessor) {
                RccIrInstruction* branch_store = rcc_ir_append(
                    predecessors[predecessor], RCC_IR_STORE,
                    rcc_ir_type_void(),
                    (RccIrValue[]){stored, allocation->result},
                    2u, NULL, 0u);
                assert(branch_store != NULL);
                branch_store->source_access_type = &integer;
            }
        }
        append_branch(left, merge->id);
        append_branch(right, merge->id);
        load = rcc_ir_append(
            merge, RCC_IR_LOAD, i32, &allocation->result,
            1u, NULL, 0u);
        assert(load != NULL);
        load->source_access_type = &integer;
        append_return(merge, load->result);

        assert(rcc_ir_optimize_function(
            function, 2u, &stats, error, sizeof(error)));
        assert(error[0] == '\0');
        assert(count_opcode(function, RCC_IR_LOAD) ==
               (char_write == 1u ? 1u : 0u));
        if (char_write != 1u) {
            assert_returned_constant(function, 0x13579bdfu);
        }
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }
}

static void verify_join_load_uses_memory_phi(void)
{
    static Type integer = {
        .kind = TYPE_INT,
        .size = 4,
        .align = 4,
    };
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType i1 = rcc_ir_type_integer(1u);
    RccIrType pointer = rcc_ir_type_pointer(0u);
    RccIrType parameters[] = {i1};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "join_load_memory_phi", i32, parameters, 1u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrBlock* left = rcc_ir_block_add(function, "left");
    RccIrBlock* right = rcc_ir_block_add(function, "right");
    RccIrBlock* merge = rcc_ir_block_add(function, "merge");
    RccIrValue size = append_const(entry, i32, 4u);
    RccIrInstruction* allocation = rcc_ir_append(
        entry, RCC_IR_CALL, pointer, &size, 1u, NULL, 0u);
    RccIrValue left_value = append_const(left, i32, 11u);
    RccIrValue right_value = append_const(right, i32, 29u);
    RccIrInstruction* left_store;
    RccIrInstruction* right_store;
    RccIrInstruction* load;
    RccIrOptimizationStats stats;
    char error[256];

    assert(allocation != NULL);
    rcc_ir_set_callee(allocation, "malloc");
    append_cond_branch(entry, function->parameters[0],
                       left->id, right->id);
    left_store = rcc_ir_append(
        left, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){left_value, allocation->result}, 2u, NULL, 0u);
    right_store = rcc_ir_append(
        right, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){right_value, allocation->result}, 2u, NULL, 0u);
    assert(left_store != NULL && right_store != NULL);
    left_store->source_access_type = &integer;
    right_store->source_access_type = &integer;
    append_branch(left, merge->id);
    append_branch(right, merge->id);
    load = rcc_ir_append(
        merge, RCC_IR_LOAD, i32, &allocation->result, 1u, NULL, 0u);
    assert(load != NULL);
    load->source_access_type = &integer;
    append_return(merge, load->result);

    assert(rcc_ir_optimize_function(
        function, 2u, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(count_opcode(function, RCC_IR_LOAD) == 0u);
    assert(count_opcode(function, RCC_IR_PHI) == 1u);
    assert(merge->first != NULL && merge->first->opcode == RCC_IR_PHI);
    assert(merge->first->operand_count == 2u);
    assert(merge->first->operands[0] != merge->first->operands[1]);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_join_load_uses_copy_memory_phi(void)
{
    static Type integer = {
        .kind = TYPE_INT,
        .size = 4,
        .align = 4,
    };
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType i1 = rcc_ir_type_integer(1u);
    RccIrType pointer = rcc_ir_type_pointer(0u);
    RccIrType parameters[] = {i1};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "join_copy_memory_phi", i32, parameters, 1u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrBlock* left = rcc_ir_block_add(function, "left");
    RccIrBlock* right = rcc_ir_block_add(function, "right");
    RccIrBlock* merge = rcc_ir_block_add(function, "merge");
    RccIrValue size = append_const(entry, i32, 4u);
    RccIrInstruction* first = rcc_ir_append(
        entry, RCC_IR_CALL, pointer, &size, 1u, NULL, 0u);
    RccIrInstruction* second = rcc_ir_append(
        entry, RCC_IR_CALL, pointer, &size, 1u, NULL, 0u);
    RccIrInstruction* destination = rcc_ir_append(
        entry, RCC_IR_CALL, pointer, &size, 1u, NULL, 0u);
    RccIrValue first_value = append_const(entry, i32, 0x10203040u);
    RccIrValue second_value = append_const(entry, i32, 0x50607080u);
    RccIrInstruction* first_store;
    RccIrInstruction* second_store;
    RccIrInstruction* left_copy;
    RccIrInstruction* right_copy;
    RccIrInstruction* load;
    RccIrOptimizationStats stats;
    char error[256];

    assert(first != NULL && second != NULL && destination != NULL);
    rcc_ir_set_callee(first, "malloc");
    rcc_ir_set_callee(second, "malloc");
    rcc_ir_set_callee(destination, "malloc");
    first_store = rcc_ir_append(
        entry, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){first_value, first->result}, 2u, NULL, 0u);
    second_store = rcc_ir_append(
        entry, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){second_value, second->result}, 2u, NULL, 0u);
    assert(first_store != NULL && second_store != NULL);
    first_store->source_access_type = &integer;
    second_store->source_access_type = &integer;
    append_cond_branch(entry, function->parameters[0],
                       left->id, right->id);
    RccIrValue left_copy_operands[] = {
        destination->result, first->result, size,
    };
    RccIrValue right_copy_operands[] = {
        destination->result, second->result, size,
    };
    left_copy = rcc_ir_append(
        left, RCC_IR_CALL, rcc_ir_type_void(),
        left_copy_operands, 3u, NULL, 0u);
    right_copy = rcc_ir_append(
        right, RCC_IR_CALL, rcc_ir_type_void(),
        right_copy_operands, 3u, NULL, 0u);
    assert(left_copy != NULL && right_copy != NULL);
    rcc_ir_set_callee(left_copy, "memcpy");
    rcc_ir_set_callee(right_copy, "memcpy");
    append_branch(left, merge->id);
    append_branch(right, merge->id);
    load = rcc_ir_append(
        merge, RCC_IR_LOAD, i32, &destination->result, 1u, NULL, 0u);
    assert(load != NULL);
    load->source_access_type = &integer;
    append_return(merge, load->result);

    assert(rcc_ir_optimize_function(
        function, 2u, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(count_opcode(function, RCC_IR_LOAD) == 0u);
    assert(count_opcode(function, RCC_IR_PHI) == 1u);
    assert(merge->first != NULL && merge->first->opcode == RCC_IR_PHI);
    assert(merge->first->operand_count == 2u);
    assert(merge->first->operands[0] != merge->first->operands[1]);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_indirect_restrict_pointer_update_keeps_origin(void)
{
    Type integer = {0};
    Type restricted_pointer = {0};
    Decl left_declaration = {0};
    Decl right_declaration = {0};
    Decl local_declaration = {0};
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType pointer = rcc_ir_type_pointer(0u);
    RccIrType parameters[] = {pointer, pointer};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "indirect_restrict_origin", i32, parameters, 2u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue slot = append_alloca(
        entry, g_opts.target_arch == ARCH_X64 ? 8u : 4u);
    RccIrValue zero = append_const(entry, i32, 0u);
    RccIrInstruction* slot_alias = rcc_ir_append(
        entry, RCC_IR_GEP, pointer, (RccIrValue[]){slot, zero},
        2u, NULL, 0u);
    RccIrInstruction* initialize;
    RccIrInstruction* indirect_update;
    RccIrInstruction* selected;
    RccIrValue assigned = append_const(entry, i32, 7u);
    RccIrInstruction* selected_store;
    RccIrInstruction* before;
    RccIrInstruction* after;
    RccIrValue sum;
    RccIrOptimizationStats stats;
    size_t left_loads = 0u;
    char error[256];

    integer.kind = TYPE_INT;
    integer.size = 4;
    integer.align = 4;
    restricted_pointer.kind = TYPE_PTR;
    restricted_pointer.size =
        g_opts.target_arch == ARCH_X64 ? 8 : 4;
    restricted_pointer.align = restricted_pointer.size;
    restricted_pointer.base = &integer;
    restricted_pointer.is_restrict = true;
    left_declaration.kind = DECL_PARAM;
    left_declaration.type = &restricted_pointer;
    right_declaration.kind = DECL_PARAM;
    right_declaration.type = &restricted_pointer;
    local_declaration.kind = DECL_VAR;
    local_declaration.type = &restricted_pointer;
    function->parameter_source_declarations[0] = &left_declaration;
    function->parameter_source_declarations[1] = &right_declaration;
    assert(slot_alias != NULL);
    rcc_ir_set_immediate(slot_alias, 1u);
    for (RccIrInstruction* instruction = entry->first; instruction;
         instruction = instruction->next) {
        if (instruction->result == slot) {
            instruction->source_declaration = &local_declaration;
            break;
        }
    }
    initialize = rcc_ir_append(
        entry, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){function->parameters[0], slot}, 2u, NULL, 0u);
    indirect_update = rcc_ir_append(
        entry, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){function->parameters[1], slot_alias->result},
        2u, NULL, 0u);
    assert(initialize != NULL && indirect_update != NULL);
    initialize->source_access_type = &restricted_pointer;
    indirect_update->source_access_type = &restricted_pointer;
    selected = rcc_ir_append(
        entry, RCC_IR_LOAD, pointer, &slot, 1u, NULL, 0u);
    assert(selected != NULL);
    selected->source_access_type = &restricted_pointer;
    selected_store = rcc_ir_append(
        entry, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){assigned, selected->result}, 2u, NULL, 0u);
    before = rcc_ir_append(
        entry, RCC_IR_LOAD, i32, &function->parameters[0], 1u, NULL, 0u);
    after = rcc_ir_append(
        entry, RCC_IR_LOAD, i32, &function->parameters[0], 1u, NULL, 0u);
    assert(selected_store != NULL && before != NULL && after != NULL);
    selected_store->source_access_type = &integer;
    before->source_access_type = &integer;
    after->source_access_type = &integer;
    sum = append_binary(entry, RCC_IR_ADD, i32,
                        before->result, after->result);
    append_return(entry, sum);
    assert(rcc_ir_optimize_function(
        function, 2u, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    for (RccIrInstruction* instruction = entry->first; instruction;
         instruction = instruction->next) {
        if (instruction->opcode == RCC_IR_LOAD &&
            instruction->type.kind == RCC_IR_TYPE_INTEGER &&
            instruction->operand_count == 1u &&
            instruction->operands[0] == function->parameters[0]) {
            ++left_loads;
        }
    }
    assert(left_loads == 1u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_joined_indirect_restrict_pointer_origin(void)
{
    Type integer = {0};
    Type restricted_pointer = {0};
    Decl first_parameter = {0};
    Decl second_parameter = {0};
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType i1 = rcc_ir_type_integer(1u);
    RccIrType pointer = rcc_ir_type_pointer(0u);
    RccIrType parameters[] = {pointer, pointer, i1};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "joined_indirect_restrict_origin", i32, parameters, 3u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrBlock* left = rcc_ir_block_add(function, "left");
    RccIrBlock* right = rcc_ir_block_add(function, "right");
    RccIrBlock* merge = rcc_ir_block_add(function, "merge");
    RccIrValue slot = append_alloca(
        entry, g_opts.target_arch == ARCH_X64 ? 8u : 4u);
    RccIrValue zero = append_const(entry, i32, 0u);
    RccIrInstruction* slot_alias = rcc_ir_append(
        entry, RCC_IR_GEP, pointer, (RccIrValue[]){slot, zero},
        2u, NULL, 0u);
    RccIrInstruction* right_offset;
    RccIrInstruction* right_pointer;
    RccIrInstruction* left_store;
    RccIrInstruction* right_store;
    RccIrInstruction* before;
    RccIrInstruction* selected;
    RccIrInstruction* selected_store;
    RccIrInstruction* after;
    RccIrValue assigned;
    RccIrValue sum;
    RccIrOptimizationStats stats;
    size_t second_parameter_loads = 0u;
    char error[256];

    integer.kind = TYPE_INT;
    integer.size = 4;
    integer.align = 4;
    restricted_pointer.kind = TYPE_PTR;
    restricted_pointer.size =
        g_opts.target_arch == ARCH_X64 ? 8 : 4;
    restricted_pointer.align = restricted_pointer.size;
    restricted_pointer.base = &integer;
    restricted_pointer.is_restrict = true;
    first_parameter.kind = DECL_PARAM;
    first_parameter.type = &restricted_pointer;
    second_parameter.kind = DECL_PARAM;
    second_parameter.type = &restricted_pointer;
    function->parameter_source_declarations[0] = &first_parameter;
    function->parameter_source_declarations[1] = &second_parameter;
    assert(slot_alias != NULL);
    rcc_ir_set_immediate(slot_alias, 1u);
    append_cond_branch(entry, function->parameters[2],
                       left->id, right->id);

    right_offset = rcc_ir_append(
        right, RCC_IR_CONST_INT, i32, NULL, 0u, NULL, 0u);
    assert(right_offset != NULL);
    rcc_ir_set_immediate(right_offset, 1u);
    right_pointer = rcc_ir_append(
        right, RCC_IR_GEP, pointer,
        (RccIrValue[]){function->parameters[0], right_offset->result},
        2u, NULL, 0u);
    assert(right_pointer != NULL);
    rcc_ir_set_immediate(right_pointer, 4u);
    left_store = rcc_ir_append(
        left, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){function->parameters[0], slot_alias->result},
        2u, NULL, 0u);
    right_store = rcc_ir_append(
        right, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){right_pointer->result, slot_alias->result},
        2u, NULL, 0u);
    assert(left_store != NULL && right_store != NULL);
    left_store->source_access_type = &restricted_pointer;
    right_store->source_access_type = &restricted_pointer;
    append_branch(left, merge->id);
    append_branch(right, merge->id);

    before = rcc_ir_append(
        merge, RCC_IR_LOAD, i32, &function->parameters[1], 1u,
        NULL, 0u);
    selected = rcc_ir_append(
        merge, RCC_IR_LOAD, pointer, &slot, 1u, NULL, 0u);
    assert(selected != NULL);
    assigned = append_const(merge, i32, 7u);
    selected_store = rcc_ir_append(
        merge, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){assigned, selected->result}, 2u, NULL, 0u);
    after = rcc_ir_append(
        merge, RCC_IR_LOAD, i32, &function->parameters[1], 1u,
        NULL, 0u);
    assert(before != NULL && selected != NULL &&
           selected_store != NULL && after != NULL);
    before->source_access_type = &integer;
    selected->source_access_type = &restricted_pointer;
    selected_store->source_access_type = &integer;
    after->source_access_type = &integer;
    sum = append_binary(merge, RCC_IR_ADD, i32,
                        before->result, after->result);
    append_return(merge, sum);

    assert(rcc_ir_optimize_function(
        function, 2u, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    for (RccIrBlock* block = function->first_block; block;
         block = block->next) {
        for (RccIrInstruction* instruction = block->first; instruction;
             instruction = instruction->next) {
            if (instruction->opcode == RCC_IR_LOAD &&
                instruction->type.kind == RCC_IR_TYPE_INTEGER &&
                instruction->operand_count == 1u &&
                instruction->operands[0] == function->parameters[1]) {
                ++second_parameter_loads;
            }
        }
    }
    assert(second_parameter_loads == 1u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_unknown_size_realloc_preserves_defined_prefix(void)
{
    static Type integer = {
        .kind = TYPE_INT,
        .size = 4,
        .align = 4,
    };
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType pointer = rcc_ir_type_pointer(0u);
    RccIrType parameter_types[] = {i32};
    RccIrValue size;
    RccIrValue stored;
    RccIrValue realloc_operands[2];
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "unknown_size_realloc_prefix", i32,
        parameter_types, 1u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrInstruction* allocation;
    RccIrInstruction* store;
    RccIrInstruction* realloc_call;
    RccIrInstruction* load;
    RccIrOptimizationStats stats;
    size_t load_count = 0u;
    char error[256];

    size = append_const(entry, i32, 4u);
    allocation = rcc_ir_append(
        entry, RCC_IR_CALL, pointer, &size, 1u, NULL, 0u);
    assert(allocation != NULL);
    rcc_ir_set_callee(allocation, "malloc");
    stored = append_const(entry, i32, 0x2468ace0u);
    store = rcc_ir_append(
        entry, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){stored, allocation->result}, 2u, NULL, 0u);
    assert(store != NULL);
    store->source_access_type = &integer;

    realloc_operands[0] = allocation->result;
    realloc_operands[1] = function->parameters[0];
    realloc_call = rcc_ir_append(
        entry, RCC_IR_CALL, pointer, realloc_operands, 2u, NULL, 0u);
    assert(realloc_call != NULL);
    rcc_ir_set_callee(realloc_call, "realloc");
    load = rcc_ir_append(
        entry, RCC_IR_LOAD, i32, &realloc_call->result, 1u, NULL, 0u);
    assert(load != NULL);
    load->source_access_type = &integer;
    append_return(entry, load->result);

    assert(rcc_ir_optimize_function(
        function, 2u, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    for (RccIrInstruction* instruction = entry->first; instruction;
         instruction = instruction->next) {
        if (instruction->opcode == RCC_IR_LOAD) ++load_count;
    }
    assert(load_count == 0u);
    assert_returned_constant(function, 0x2468ace0u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_character_representation_load_from_allocated_storage(void)
{
    static Type integer = {
        .kind = TYPE_INT,
        .size = 4,
        .align = 4,
    };
    static Type character = {
        .kind = TYPE_CHAR,
        .size = 1,
        .align = 1,
    };
    RccIrType i8 = rcc_ir_type_integer(8u);
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType pointer = rcc_ir_type_pointer(0u);
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "allocated_character_representation", i8, NULL, 0u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue size = append_const(entry, i32, 4u);
    RccIrInstruction* allocation = rcc_ir_append(
        entry, RCC_IR_CALL, pointer, &size, 1u, NULL, 0u);
    RccIrValue stored = append_const(entry, i32, 0x13579bdfu);
    RccIrInstruction* store;
    RccIrInstruction* load;
    RccIrOptimizationStats stats;
    char error[256];

    assert(allocation != NULL);
    rcc_ir_set_callee(allocation, "malloc");
    store = rcc_ir_append(
        entry, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){stored, allocation->result}, 2u, NULL, 0u);
    assert(store != NULL);
    store->source_access_type = &integer;
    (void)append_const(entry, i8, 0xdfu);
    load = rcc_ir_append(
        entry, RCC_IR_LOAD, i8, &allocation->result, 1u, NULL, 0u);
    assert(load != NULL);
    load->source_access_type = &character;
    append_return(entry, load->result);

    assert(rcc_ir_optimize_function(
        function, 2u, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(count_opcode(function, RCC_IR_LOAD) == 0u);
    assert_returned_constant(function, 0xdfu);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_partial_memcpy_character_representation(void)
{
    static Type integer = {
        .kind = TYPE_INT,
        .size = 4,
        .align = 4,
    };
    static Type character = {
        .kind = TYPE_CHAR,
        .size = 1,
        .align = 1,
    };
    RccIrType i8 = rcc_ir_type_integer(8u);
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType pointer = rcc_ir_type_pointer(0u);
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "partial_memcpy_character_representation", i8,
        NULL, 0u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue size = append_const(entry, i32, 4u);
    RccIrInstruction* source = rcc_ir_append(
        entry, RCC_IR_CALL, pointer, &size, 1u, NULL, 0u);
    RccIrInstruction* destination = rcc_ir_append(
        entry, RCC_IR_CALL, pointer, &size, 1u, NULL, 0u);
    RccIrValue source_value = append_const(entry, i32, 0x12345678u);
    RccIrInstruction* source_store;
    RccIrInstruction* destination_store;
    RccIrValue one = append_const(entry, i32, 1u);
    RccIrValue two = append_const(entry, i32, 2u);
    RccIrInstruction* source_byte;
    RccIrInstruction* destination_byte;
    RccIrValue copy_length = append_const(entry, i32, 1u);
    RccIrValue copy_operands[3];
    RccIrInstruction* copy;
    RccIrInstruction* load;
    RccIrOptimizationStats stats;
    char error[256];

    assert(source != NULL && destination != NULL);
    rcc_ir_set_callee(source, "malloc");
    rcc_ir_set_callee(destination, "malloc");
    source_store = rcc_ir_append(
        entry, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){source_value, source->result}, 2u, NULL, 0u);
    destination_store = rcc_ir_append(
        entry, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){source_value, destination->result}, 2u, NULL, 0u);
    assert(source_store != NULL && destination_store != NULL);
    source_store->source_access_type = &integer;
    destination_store->source_access_type = &integer;

    source_byte = rcc_ir_append(
        entry, RCC_IR_GEP, pointer,
        (RccIrValue[]){source->result, two}, 2u, NULL, 0u);
    destination_byte = rcc_ir_append(
        entry, RCC_IR_GEP, pointer,
        (RccIrValue[]){destination->result, one}, 2u, NULL, 0u);
    assert(source_byte != NULL && destination_byte != NULL);
    rcc_ir_set_immediate(source_byte, 1u);
    rcc_ir_set_immediate(destination_byte, 1u);
    copy_operands[0] = destination_byte->result;
    copy_operands[1] = source_byte->result;
    copy_operands[2] = copy_length;
    copy = rcc_ir_append(
        entry, RCC_IR_CALL, rcc_ir_type_void(),
        copy_operands, 3u, NULL, 0u);
    assert(copy != NULL);
    rcc_ir_set_callee(copy, "memcpy");
    (void)append_const(entry, i8, 0x34u);
    load = rcc_ir_append(
        entry, RCC_IR_LOAD, i8, &destination_byte->result, 1u, NULL, 0u);
    assert(load != NULL);
    load->source_access_type = &character;
    append_return(entry, load->result);

    assert(rcc_ir_optimize_function(
        function, 2u, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(count_opcode(function, RCC_IR_LOAD) == 0u);
    assert_returned_constant(function, 0x34u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_unknown_size_memcpy_preserves_other_objects(void)
{
    static Type integer = {
        .kind = TYPE_INT,
        .size = 4,
        .align = 4,
    };
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType pointer = rcc_ir_type_pointer(0u);
    RccIrType parameter_types[] = {pointer, i32};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "unknown_size_memcpy_disjoint_object", i32,
        parameter_types, 2u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue size = append_const(entry, i32, 4u);
    RccIrInstruction* destination = rcc_ir_append(
        entry, RCC_IR_CALL, pointer, &size, 1u, NULL, 0u);
    RccIrInstruction* unrelated = rcc_ir_append(
        entry, RCC_IR_CALL, pointer, &size, 1u, NULL, 0u);
    RccIrValue stored = append_const(entry, i32, 0x31415926u);
    RccIrInstruction* store;
    RccIrValue copy_operands[3];
    RccIrInstruction* copy;
    RccIrInstruction* load;
    RccIrOptimizationStats stats;
    char error[256];

    assert(destination != NULL && unrelated != NULL);
    rcc_ir_set_callee(destination, "malloc");
    rcc_ir_set_callee(unrelated, "malloc");
    store = rcc_ir_append(
        entry, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){stored, unrelated->result}, 2u, NULL, 0u);
    assert(store != NULL);
    store->source_access_type = &integer;
    copy_operands[0] = destination->result;
    copy_operands[1] = function->parameters[0];
    copy_operands[2] = function->parameters[1];
    copy = rcc_ir_append(
        entry, RCC_IR_CALL, rcc_ir_type_void(),
        copy_operands, 3u, NULL, 0u);
    assert(copy != NULL);
    rcc_ir_set_callee(copy, "memcpy");
    load = rcc_ir_append(
        entry, RCC_IR_LOAD, i32, &unrelated->result, 1u, NULL, 0u);
    assert(load != NULL);
    load->source_access_type = &integer;
    append_return(entry, load->result);

    assert(rcc_ir_optimize_function(
        function, 2u, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(count_opcode(function, RCC_IR_LOAD) == 0u);
    assert_returned_constant(function, 0x31415926u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_unknown_size_copy_invalidates_destination(void)
{
    static Type integer = {
        .kind = TYPE_INT,
        .size = 4,
        .align = 4,
    };
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType pointer = rcc_ir_type_pointer(0u);
    RccIrType parameter_types[] = {i32};
    for (unsigned move = 0u; move < 2u; ++move) {
        RccIrModule* module = rcc_ir_module_create();
        RccIrFunction* function = rcc_ir_function_add(
            module, move ? "unknown_size_memmove_invalidates" :
                           "unknown_size_memcpy_invalidates",
            i32, parameter_types, 1u);
        RccIrBlock* entry = rcc_ir_block_add(function, "entry");
        RccIrValue allocation_size = append_const(entry, i32, 4u);
        RccIrInstruction* source = rcc_ir_append(
            entry, RCC_IR_CALL, pointer, &allocation_size, 1u, NULL, 0u);
        RccIrInstruction* destination = rcc_ir_append(
            entry, RCC_IR_CALL, pointer, &allocation_size, 1u, NULL, 0u);
        RccIrValue source_value = append_const(entry, i32, 0x2468ace0u);
        RccIrValue destination_value = append_const(entry, i32, 0x13579bdfu);
        RccIrInstruction* source_store;
        RccIrInstruction* destination_store;
        RccIrValue copy_operands[3];
        RccIrInstruction* copy;
        RccIrInstruction* load;
        RccIrOptimizationStats stats;
        char error[256];

        assert(source != NULL && destination != NULL);
        rcc_ir_set_callee(source, "malloc");
        rcc_ir_set_callee(destination, "malloc");
        source_store = rcc_ir_append(
            entry, RCC_IR_STORE, rcc_ir_type_void(),
            (RccIrValue[]){source_value, source->result}, 2u, NULL, 0u);
        destination_store = rcc_ir_append(
            entry, RCC_IR_STORE, rcc_ir_type_void(),
            (RccIrValue[]){destination_value, destination->result},
            2u, NULL, 0u);
        assert(source_store != NULL && destination_store != NULL);
        source_store->source_access_type = &integer;
        destination_store->source_access_type = &integer;
        copy_operands[0] = destination->result;
        copy_operands[1] = source->result;
        copy_operands[2] = function->parameters[0];
        copy = rcc_ir_append(
            entry, RCC_IR_CALL, rcc_ir_type_void(),
            copy_operands, 3u, NULL, 0u);
        assert(copy != NULL);
        rcc_ir_set_callee(copy, move ? "memmove" : "memcpy");
        load = rcc_ir_append(
            entry, RCC_IR_LOAD, i32, &destination->result,
            1u, NULL, 0u);
        assert(load != NULL);
        load->source_access_type = &integer;
        append_return(entry, load->result);

        assert(rcc_ir_optimize_function(
            function, 2u, &stats, error, sizeof(error)));
        assert(error[0] == '\0');
        assert(count_opcode(function, RCC_IR_LOAD) == 1u);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }
}

static void verify_character_write_invalidates_overlapping_typed_load(void)
{
    static Type integer = {
        .kind = TYPE_INT,
        .size = 4,
        .align = 4,
    };
    static Type character = {
        .kind = TYPE_CHAR,
        .size = 1,
        .align = 1,
    };
    RccIrType i8 = rcc_ir_type_integer(8u);
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType pointer = rcc_ir_type_pointer(0u);
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "character_write_invalidates_integer", i32, NULL, 0u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue size = append_const(entry, i32, 4u);
    RccIrInstruction* allocation = rcc_ir_append(
        entry, RCC_IR_CALL, pointer, &size, 1u, NULL, 0u);
    RccIrValue original = append_const(entry, i32, 0x12345678u);
    RccIrInstruction* integer_store;
    RccIrValue byte_offset = append_const(entry, i32, 1u);
    RccIrInstruction* byte_address;
    RccIrValue replacement = append_const(entry, i8, 0xabu);
    RccIrInstruction* character_store;
    RccIrInstruction* load;
    RccIrOptimizationStats stats;
    char error[256];

    assert(allocation != NULL);
    rcc_ir_set_callee(allocation, "malloc");
    integer_store = rcc_ir_append(
        entry, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){original, allocation->result}, 2u, NULL, 0u);
    assert(integer_store != NULL);
    integer_store->source_access_type = &integer;
    byte_address = rcc_ir_append(
        entry, RCC_IR_GEP, pointer,
        (RccIrValue[]){allocation->result, byte_offset}, 2u, NULL, 0u);
    assert(byte_address != NULL);
    rcc_ir_set_immediate(byte_address, 1u);
    character_store = rcc_ir_append(
        entry, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){replacement, byte_address->result}, 2u,
        NULL, 0u);
    assert(character_store != NULL);
    character_store->source_access_type = &character;
    load = rcc_ir_append(
        entry, RCC_IR_LOAD, i32, &allocation->result, 1u, NULL, 0u);
    assert(load != NULL);
    load->source_access_type = &integer;
    append_return(entry, load->result);

    assert(rcc_ir_optimize_function(
        function, 2u, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(count_opcode(function, RCC_IR_LOAD) == 1u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static size_t count_opcode(const RccIrFunction* function,
                           RccIrOpcode opcode)
{
    size_t count = 0u;
    const RccIrBlock* block;
    for (block = function->first_block; block; block = block->next) {
        const RccIrInstruction* instruction;
        for (instruction = block->first; instruction;
             instruction = instruction->next) {
            if (instruction->opcode == opcode) ++count;
        }
    }
    return count;
}

static const RccIrBlock* find_opcode_block(const RccIrFunction* function,
                                           RccIrOpcode opcode)
{
    const RccIrBlock* block;
    for (block = function->first_block; block; block = block->next) {
        const RccIrInstruction* instruction;
        for (instruction = block->first; instruction;
             instruction = instruction->next) {
            if (instruction->opcode == opcode) return block;
        }
    }
    return NULL;
}

static void assert_returned_constant(const RccIrFunction* function,
                                     uint64_t expected)
{
    const RccIrInstruction* returned;
    const RccIrBlock* block;
    assert(function != NULL && function->last_block != NULL);
    returned = function->last_block->last;
    assert(returned != NULL && returned->opcode == RCC_IR_RETURN &&
           returned->operand_count == 1u);
    for (block = function->first_block; block; block = block->next) {
        const RccIrInstruction* instruction;
        for (instruction = block->first; instruction;
             instruction = instruction->next) {
            if (instruction->result == returned->operands[0] &&
                instruction->opcode == RCC_IR_CONST_INT) {
                assert(instruction->immediate == expected);
                return;
            }
        }
    }
    assert(!"return value is not the expected integer constant");
}

static RccIrModule* build_optimization_pipeline_fixture(
    RccIrFunction** function_out)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType parameters[] = {i32, i32};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "optimization_pipeline", i32, parameters, 2u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue address = append_alloca(entry, 4u);
    RccIrValue loaded;
    RccIrValue operands[2];
    RccIrInstruction* first;
    RccIrInstruction* duplicate;
    RccIrInstruction* product;
    append_store(entry, function->parameters[0], address);
    loaded = append_load(entry, i32, address);
    operands[0] = loaded;
    operands[1] = function->parameters[1];
    first = rcc_ir_append(entry, RCC_IR_ADD, i32,
                          operands, 2u, NULL, 0u);
    operands[0] = function->parameters[1];
    operands[1] = loaded;
    duplicate = rcc_ir_append(entry, RCC_IR_ADD, i32,
                              operands, 2u, NULL, 0u);
    assert(first != NULL && duplicate != NULL);
    operands[0] = first->result;
    operands[1] = duplicate->result;
    product = rcc_ir_append(entry, RCC_IR_MUL, i32,
                            operands, 2u, NULL, 0u);
    assert(product != NULL);
    append_return(entry, product->result);
    *function_out = function;
    return module;
}

static void verify_optimization_level_pipeline(void)
{
    RccIrModule* module;
    RccIrFunction* function;
    RccIrOptimizationStats stats;
    char error[256];

    module = build_optimization_pipeline_fixture(&function);
    assert(rcc_ir_optimize_function(function, 0u, &stats,
                                    error, sizeof(error)));
    assert(stats.level == 0u && stats.simplify_rounds == 0u);
    assert(count_opcode(function, RCC_IR_ALLOCA) == 1u);
    assert(count_opcode(function, RCC_IR_LOAD) == 1u);
    assert(count_opcode(function, RCC_IR_STORE) == 1u);
    assert(count_opcode(function, RCC_IR_ADD) == 2u);
    rcc_ir_module_destroy(module);

    module = build_optimization_pipeline_fixture(&function);
    assert(rcc_ir_optimize_function(function, 1u, &stats,
                                    error, sizeof(error)));
    assert(stats.level == 1u && stats.simplify_rounds == 1u);
    assert(stats.mem2reg.promoted_allocas == 1u);
    assert(stats.simplify.commoned_instructions == 0u);
    assert(count_opcode(function, RCC_IR_ALLOCA) == 0u);
    assert(count_opcode(function, RCC_IR_LOAD) == 0u);
    assert(count_opcode(function, RCC_IR_STORE) == 0u);
    assert(count_opcode(function, RCC_IR_ADD) == 2u);
    rcc_ir_module_destroy(module);

    module = build_optimization_pipeline_fixture(&function);
    assert(rcc_ir_optimize_function(function, 2u, &stats,
                                    error, sizeof(error)));
    assert(stats.level == 2u && stats.simplify_rounds == 1u);
    assert(stats.mem2reg.promoted_allocas == 1u);
    assert(stats.simplify.commoned_instructions == 1u);
    assert(count_opcode(function, RCC_IR_ADD) == 1u);
    rcc_ir_module_destroy(module);

    module = build_optimization_pipeline_fixture(&function);
    assert(rcc_ir_optimize_function(function, 3u, &stats,
                                    error, sizeof(error)));
    assert(stats.level == 3u && stats.simplify_rounds == 2u);
    assert(stats.mem2reg.promoted_allocas == 1u);
    assert(stats.simplify.commoned_instructions == 1u);
    assert(count_opcode(function, RCC_IR_ADD) == 1u);
    assert(!rcc_ir_optimize_function(function, 4u, &stats,
                                     error, sizeof(error)));
    assert(strstr(error, "invalid SSA optimization level 4") != NULL);
    rcc_ir_module_destroy(module);
}

static void verify_debug_local_promotion_policy(void)
{
    static const int source_declaration_marker = 0;
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType parameters[] = {i32, i32};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "debug_local_promotion", i32, parameters, 2u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrInstruction* source_allocation = rcc_ir_append(
        entry, RCC_IR_ALLOCA, rcc_ir_type_pointer(0u), NULL, 0u,
        NULL, 0u);
    RccIrValue temporary_address = append_alloca(entry, 4u);
    RccIrValue source_value;
    RccIrValue temporary_value;
    RccIrValue result;
    RccIrOptimizationStats stats;
    RccIrInstruction* instruction;
    size_t retained_source_allocas = 0u;
    char error[256];

    assert(source_allocation != NULL);
    rcc_ir_set_immediate(source_allocation, 4u);
    source_allocation->source_declaration = &source_declaration_marker;
    append_store(entry, function->parameters[0], source_allocation->result);
    append_store(entry, function->parameters[1], temporary_address);
    source_value = append_load(entry, i32, source_allocation->result);
    temporary_value = append_load(entry, i32, temporary_address);
    result = append_binary(entry, RCC_IR_ADD, i32,
                           source_value, temporary_value);
    append_return(entry, result);

    assert(rcc_ir_optimize_function_preserving_source_declarations(
        function, 1u, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(stats.mem2reg.promoted_allocas == 1u);
    assert(count_opcode(function, RCC_IR_ALLOCA) == 1u);
    assert(count_opcode(function, RCC_IR_LOAD) == 1u);
    assert(count_opcode(function, RCC_IR_STORE) == 1u);
    for (instruction = entry->first; instruction;
         instruction = instruction->next) {
        if (instruction->opcode != RCC_IR_ALLOCA) continue;
        assert(instruction->source_declaration ==
               &source_declaration_marker);
        ++retained_source_allocas;
    }
    assert(retained_source_allocas == 1u);
    rcc_ir_module_destroy(module);
}

static void verify_diamond_promotion(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType i1 = rcc_ir_type_integer(1u);
    RccIrType parameters[] = {i1};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "diamond", i32, parameters, 1u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrBlock* left = rcc_ir_block_add(function, "left");
    RccIrBlock* right = rcc_ir_block_add(function, "right");
    RccIrBlock* merge = rcc_ir_block_add(function, "merge");
    RccIrValue address = append_alloca(entry, 4u);
    RccIrValue zero = append_const(entry, i32, 0u);
    RccIrValue one;
    RccIrValue two;
    RccIrValue result;
    RccIrMem2RegStats stats;
    char error[256];
    append_store(entry, zero, address);
    append_cond_branch(entry, function->parameters[0], left->id, right->id);
    one = append_const(left, i32, 1u);
    append_store(left, one, address);
    append_branch(left, merge->id);
    two = append_const(right, i32, 2u);
    append_store(right, two, address);
    append_branch(right, merge->id);
    result = append_load(merge, i32, address);
    append_return(merge, result);
    if (!rcc_ir_mem2reg(function, &stats, error, sizeof(error))) {
        fprintf(stderr, "diamond mem2reg failed: %s\n", error);
        assert(0);
    }
    assert(error[0] == '\0');
    assert(stats.promoted_allocas == 1u);
    assert(stats.removed_loads == 1u);
    assert(stats.removed_stores == 3u);
    assert(stats.inserted_phis == 1u);
    assert(count_opcode(function, RCC_IR_ALLOCA) == 0u);
    assert(count_opcode(function, RCC_IR_LOAD) == 0u);
    assert(count_opcode(function, RCC_IR_STORE) == 0u);
    assert(count_opcode(function, RCC_IR_PHI) == 1u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_loop_promotion(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "loop", i32, NULL, 0u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrBlock* condition = rcc_ir_block_add(function, "condition");
    RccIrBlock* body = rcc_ir_block_add(function, "body");
    RccIrBlock* exit = rcc_ir_block_add(function, "exit");
    RccIrValue address = append_alloca(entry, 4u);
    RccIrValue zero = append_const(entry, i32, 0u);
    RccIrValue current;
    RccIrValue limit;
    RccIrValue compare_operands[2];
    RccIrInstruction* compare;
    RccIrValue one;
    RccIrValue add_operands[2];
    RccIrInstruction* add;
    RccIrValue result;
    RccIrMem2RegStats stats;
    char error[256];
    append_store(entry, zero, address);
    append_branch(entry, condition->id);
    current = append_load(condition, i32, address);
    limit = append_const(condition, i32, 4u);
    compare_operands[0] = current;
    compare_operands[1] = limit;
    compare = rcc_ir_append(condition, RCC_IR_ICMP,
                            rcc_ir_type_integer(1u), compare_operands, 2u,
                            NULL, 0u);
    assert(compare != NULL);
    rcc_ir_set_predicate(compare, RCC_IR_ICMP_SLT);
    append_cond_branch(condition, compare->result, body->id, exit->id);
    current = append_load(body, i32, address);
    one = append_const(body, i32, 1u);
    add_operands[0] = current;
    add_operands[1] = one;
    add = rcc_ir_append(body, RCC_IR_ADD, i32, add_operands, 2u,
                        NULL, 0u);
    assert(add != NULL);
    append_store(body, add->result, address);
    append_branch(body, condition->id);
    result = append_load(exit, i32, address);
    append_return(exit, result);
    if (!rcc_ir_mem2reg(function, &stats, error, sizeof(error))) {
        fprintf(stderr, "loop mem2reg failed: %s\n", error);
        assert(0);
    }
    assert(error[0] == '\0');
    assert(stats.promoted_allocas == 1u);
    assert(stats.removed_loads == 3u);
    assert(stats.removed_stores == 2u);
    assert(stats.inserted_phis == 1u);
    assert(count_opcode(function, RCC_IR_ALLOCA) == 0u);
    assert(count_opcode(function, RCC_IR_LOAD) == 0u);
    assert(count_opcode(function, RCC_IR_STORE) == 0u);
    assert(count_opcode(function, RCC_IR_PHI) == 1u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_escape_is_not_promoted(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "escape", i32, NULL, 0u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue address = append_alloca(entry, 4u);
    RccIrValue zero = append_const(entry, i32, 0u);
    RccIrInstruction* call;
    RccIrMem2RegStats stats;
    char error[256];
    append_store(entry, zero, address);
    call = rcc_ir_append(entry, RCC_IR_CALL, rcc_ir_type_void(),
                         &address, 1u, NULL, 0u);
    assert(call != NULL);
    rcc_ir_set_callee(call, "capture");
    append_return(entry, zero);
    assert(rcc_ir_mem2reg(function, &stats, error, sizeof(error)));
    assert(stats.promoted_allocas == 0u);
    assert(count_opcode(function, RCC_IR_ALLOCA) == 1u);
    assert(count_opcode(function, RCC_IR_STORE) == 1u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_integer_simplification(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "simplify", i32, NULL, 0u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue two = append_const(entry, i32, 2u);
    RccIrValue three = append_const(entry, i32, 3u);
    RccIrValue add_operands[] = {two, three};
    RccIrInstruction* add = rcc_ir_append(
        entry, RCC_IR_ADD, i32, add_operands, 2u, NULL, 0u);
    RccIrValue four = append_const(entry, i32, 4u);
    RccIrValue multiply_operands[2];
    RccIrInstruction* multiply;
    RccIrSimplifyStats stats;
    char error[256];
    assert(add != NULL);
    multiply_operands[0] = add->result;
    multiply_operands[1] = four;
    multiply = rcc_ir_append(entry, RCC_IR_MUL, i32,
                             multiply_operands, 2u, NULL, 0u);
    assert(multiply != NULL);
    append_return(entry, multiply->result);
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(stats.folded_instructions == 2u);
    assert(stats.removed_instructions == 4u);
    assert(count_opcode(function, RCC_IR_CONST_INT) == 1u);
    assert(count_opcode(function, RCC_IR_ADD) == 0u);
    assert(count_opcode(function, RCC_IR_MUL) == 0u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_self_compare_simplification(void)
{
    static const RccIrIntPredicate predicates[] = {
        RCC_IR_ICMP_EQ, RCC_IR_ICMP_NE,
        RCC_IR_ICMP_ULT, RCC_IR_ICMP_ULE,
        RCC_IR_ICMP_UGT, RCC_IR_ICMP_UGE,
        RCC_IR_ICMP_SLT, RCC_IR_ICMP_SLE,
        RCC_IR_ICMP_SGT, RCC_IR_ICMP_SGE,
    };
    static const uint64_t expected[] = {
        1u, 0u, 0u, 1u, 0u, 1u, 0u, 1u, 0u, 1u,
    };
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType parameters[] = {i32};
    size_t index;

    for (index = 0u; index < sizeof(predicates) / sizeof(predicates[0]);
         ++index) {
        RccIrModule* module = rcc_ir_module_create();
        RccIrFunction* function = rcc_ir_function_add(
            module, "self_compare", rcc_ir_type_integer(1u),
            parameters, 1u);
        RccIrBlock* entry = rcc_ir_block_add(function, "entry");
        RccIrValue operands[] = {
            function->parameters[0], function->parameters[0],
        };
        RccIrInstruction* compare;
        RccIrSimplifyStats stats;
        char error[256];

        assert(function != NULL && entry != NULL);
        compare = rcc_ir_append(entry, RCC_IR_ICMP,
                                rcc_ir_type_integer(1u),
                                operands, 2u, NULL, 0u);
        assert(compare != NULL);
        rcc_ir_set_predicate(compare, predicates[index]);
        append_return(entry, compare->result);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(error[0] == '\0');
        assert(stats.folded_instructions >= 1u);
        assert(count_opcode(function, RCC_IR_ICMP) == 0u);
        assert(count_opcode(function, RCC_IR_CONST_INT) == 1u);
        assert(entry->first != NULL &&
               entry->first->opcode == RCC_IR_CONST_INT);
        assert(entry->first->immediate == expected[index]);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }
}

static void verify_self_binary_simplification(void)
{
    static const RccIrOpcode opcodes[] = {
        RCC_IR_SUB, RCC_IR_AND, RCC_IR_OR, RCC_IR_XOR,
    };
    static const uint16_t widths[] = {8u, 16u, 32u, 64u};
    size_t opcode_index;
    size_t width_index;

    for (opcode_index = 0u;
         opcode_index < sizeof(opcodes) / sizeof(opcodes[0]);
         ++opcode_index) {
        for (width_index = 0u;
             width_index < sizeof(widths) / sizeof(widths[0]);
             ++width_index) {
            RccIrType integer = rcc_ir_type_integer(widths[width_index]);
            RccIrType parameters[] = {integer};
            RccIrModule* module = rcc_ir_module_create();
            RccIrFunction* function = rcc_ir_function_add(
                module, "self_binary", integer, parameters, 1u);
            RccIrBlock* entry = rcc_ir_block_add(function, "entry");
            RccIrValue operands[] = {
                function->parameters[0], function->parameters[0],
            };
            RccIrInstruction* operation;
            RccIrSimplifyStats stats;
            char error[256];

            assert(function != NULL && entry != NULL);
            operation = rcc_ir_append(entry, opcodes[opcode_index],
                                      integer, operands, 2u, NULL, 0u);
            assert(operation != NULL);
            append_return(entry, operation->result);
            assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
            assert(error[0] == '\0');
            assert(stats.folded_instructions >= 1u);
            assert(count_opcode(function, opcodes[opcode_index]) == 0u);
            if (opcodes[opcode_index] == RCC_IR_SUB ||
                opcodes[opcode_index] == RCC_IR_XOR) {
                assert(count_opcode(function, RCC_IR_CONST_INT) == 1u);
                assert(entry->first != NULL &&
                       entry->first->opcode == RCC_IR_CONST_INT);
                assert(entry->first->immediate == 0u);
            }
            assert(rcc_ir_verify_function(function, error, sizeof(error)));
            rcc_ir_module_destroy(module);
        }
    }
}

static void verify_modulo_one_simplification(void)
{
    static const RccIrOpcode opcodes[] = {RCC_IR_UREM, RCC_IR_SREM};
    static const uint16_t widths[] = {8u, 16u, 32u, 64u};
    size_t opcode_index;
    size_t width_index;

    for (opcode_index = 0u;
         opcode_index < sizeof(opcodes) / sizeof(opcodes[0]);
         ++opcode_index) {
        for (width_index = 0u;
             width_index < sizeof(widths) / sizeof(widths[0]);
             ++width_index) {
            RccIrType integer = rcc_ir_type_integer(widths[width_index]);
            RccIrType parameters[] = {integer};
            RccIrModule* module = rcc_ir_module_create();
            RccIrFunction* function = rcc_ir_function_add(
                module, "modulo_one", integer, parameters, 1u);
            RccIrBlock* entry = rcc_ir_block_add(function, "entry");
            RccIrValue one = append_const(entry, integer, 1u);
            RccIrValue operands[] = {function->parameters[0], one};
            RccIrInstruction* operation;
            RccIrSimplifyStats stats;
            char error[256];

            assert(function != NULL && entry != NULL);
            operation = rcc_ir_append(entry, opcodes[opcode_index],
                                      integer, operands, 2u, NULL, 0u);
            assert(operation != NULL);
            append_return(entry, operation->result);
            assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
            assert(error[0] == '\0');
            assert(stats.folded_instructions >= 1u);
            assert(count_opcode(function, opcodes[opcode_index]) == 0u);
            assert(count_opcode(function, RCC_IR_CONST_INT) == 1u);
            assert(entry->first != NULL &&
                   entry->first->opcode == RCC_IR_CONST_INT);
            assert(entry->first->immediate == 0u);
            assert(rcc_ir_verify_function(function, error, sizeof(error)));
            rcc_ir_module_destroy(module);
        }
    }
}

static void verify_constant_branch_pruning(void)
{
    RccIrType i1 = rcc_ir_type_integer(1u);
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "constant_branch", i32, NULL, 0u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrBlock* dead = rcc_ir_block_add(function, "dead");
    RccIrBlock* live = rcc_ir_block_add(function, "live");
    RccIrValue condition = append_const(entry, i1, 0u);
    RccIrValue dead_value = append_const(dead, i32, 99u);
    RccIrValue live_value = append_const(live, i32, 7u);
    RccIrSimplifyStats stats;
    char error[256];

    append_cond_branch(entry, condition, dead->id, live->id);
    append_return(dead, dead_value);
    append_return(live, live_value);
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(stats.folded_instructions == 1u);
    assert(stats.removed_blocks == 1u);
    assert(function->block_count == 2u);
    assert(function->first_block->last->opcode == RCC_IR_BRANCH);
    assert(function->first_block->last->targets[0] == 1u);
    assert(count_opcode(function, RCC_IR_COND_BRANCH) == 0u);
    assert(count_opcode(function, RCC_IR_RETURN) == 1u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_equal_branch_target_simplification(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType parameters[] = {rcc_ir_type_integer(1u)};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "equal_branch_targets", i32, parameters, 1u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrBlock* target = rcc_ir_block_add(function, "target");
    RccIrValue value;
    RccIrSimplifyStats stats;
    char error[256];

    assert(function != NULL && entry != NULL && target != NULL);
    append_cond_branch(entry, function->parameters[0], target->id,
                       target->id);
    value = append_const(target, i32, 23u);
    append_return(target, value);
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(stats.folded_instructions >= 1u);
    assert(count_opcode(function, RCC_IR_COND_BRANCH) == 0u);
    assert(entry->last != NULL && entry->last->opcode == RCC_IR_BRANCH);
    assert(entry->last->target_count == 1u);
    assert(entry->last->targets[0] == target->id);
    assert(function->block_count == 2u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_constant_phi_and_select_folding(void)
{
    RccIrType i1 = rcc_ir_type_integer(1u);
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType parameters[] = {i1};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "constant_phi", i32, parameters, 1u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrBlock* left = rcc_ir_block_add(function, "left");
    RccIrBlock* right = rcc_ir_block_add(function, "right");
    RccIrBlock* merge = rcc_ir_block_add(function, "merge");
    RccIrValue left_value;
    RccIrValue right_value;
    RccIrValue incoming[2];
    RccIrBlockId targets[] = {left->id, right->id};
    RccIrInstruction* phi;
    RccIrSimplifyStats stats;
    char error[256];
    assert(function != NULL && entry != NULL && left != NULL &&
           right != NULL && merge != NULL);
    append_cond_branch(entry, function->parameters[0], left->id, right->id);
    left_value = append_const(left, i32, 7u);
    append_branch(left, merge->id);
    right_value = append_const(right, i32, 7u);
    append_branch(right, merge->id);
    incoming[0] = left_value;
    incoming[1] = right_value;
    phi = rcc_ir_append(merge, RCC_IR_PHI, i32, incoming, 2u,
                        targets, 2u);
    assert(phi != NULL);
    append_return(merge, phi->result);
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(stats.folded_instructions >= 1u);
    assert(count_opcode(function, RCC_IR_PHI) == 0u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);

    module = rcc_ir_module_create();
    function = rcc_ir_function_add(module, "constant_select", i32,
                                   NULL, 0u);
    entry = rcc_ir_block_add(function, "entry");
    assert(function != NULL && entry != NULL);
    {
        RccIrValue condition = append_const(entry, i1, 1u);
        RccIrValue when_true = append_const(entry, i32, 9u);
        RccIrValue when_false = append_const(entry, i32, 11u);
        RccIrValue selected = append_select(
            entry, i32, condition, when_true, when_false);
        RccIrSimplifyStats select_stats;
        append_return(entry, selected);
        assert(rcc_ir_simplify(function, &select_stats,
                               error, sizeof(error)));
        assert(select_stats.folded_instructions >= 1u);
        assert(count_opcode(function, RCC_IR_SELECT) == 0u);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
    }
    rcc_ir_module_destroy(module);
}

static void verify_trivial_phi_simplification(void)
{
    RccIrType i1 = rcc_ir_type_integer(1u);
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType parameters[] = {i32, i1};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "trivial_phi", i32, parameters, 2u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrBlock* left = rcc_ir_block_add(function, "left");
    RccIrBlock* right = rcc_ir_block_add(function, "right");
    RccIrBlock* merge = rcc_ir_block_add(function, "merge");
    RccIrValue incoming[2];
    RccIrBlockId targets[2];
    RccIrInstruction* phi;
    RccIrSimplifyStats stats;
    char error[256];

    assert(function != NULL && entry != NULL && left != NULL &&
           right != NULL && merge != NULL);
    append_cond_branch(entry, function->parameters[1], left->id, right->id);
    append_branch(left, merge->id);
    append_branch(right, merge->id);
    incoming[0] = function->parameters[0];
    incoming[1] = function->parameters[0];
    targets[0] = left->id;
    targets[1] = right->id;
    phi = rcc_ir_append(merge, RCC_IR_PHI, i32, incoming, 2u,
                        targets, 2u);
    assert(phi != NULL);
    append_return(merge, phi->result);
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(stats.folded_instructions >= 1u);
    assert(count_opcode(function, RCC_IR_PHI) == 0u);
    assert(merge->first != NULL && merge->first->opcode == RCC_IR_RETURN);
    assert(merge->first->operands[0] == function->parameters[0]);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_trivial_select_simplification(void)
{
    RccIrType i1 = rcc_ir_type_integer(1u);
    RccIrType pointer = rcc_ir_type_pointer(0u);
    RccIrType parameters[] = {i1, pointer};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "trivial_select", pointer, parameters, 2u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue selected;
    RccIrSimplifyStats stats;
    char error[256];

    assert(function != NULL && entry != NULL);
    selected = append_select(entry, pointer, function->parameters[0],
                             function->parameters[1], function->parameters[1]);
    append_return(entry, selected);
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(stats.folded_instructions >= 1u);
    assert(count_opcode(function, RCC_IR_SELECT) == 0u);
    assert(entry->first != NULL && entry->first->opcode == RCC_IR_RETURN);
    assert(entry->first->operands[0] == function->parameters[1]);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_constant_condition_select_simplification(void)
{
    RccIrType i1 = rcc_ir_type_integer(1u);
    RccIrType pointer = rcc_ir_type_pointer(0u);
    RccIrType parameters[] = {pointer, pointer};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "constant_condition_select", pointer, parameters, 2u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue condition;
    RccIrValue selected;
    RccIrSimplifyStats stats;
    char error[256];

    assert(function != NULL && entry != NULL);
    condition = append_const(entry, i1, 1u);
    selected = append_select(entry, pointer, condition,
                             function->parameters[0], function->parameters[1]);
    append_return(entry, selected);
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(stats.folded_instructions >= 1u);
    assert(count_opcode(function, RCC_IR_SELECT) == 0u);
    assert(entry->last != NULL && entry->last->opcode == RCC_IR_RETURN);
    assert(entry->last->operands[0] == function->parameters[0]);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_undefined_folds_are_preserved(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "preserve_undefined", i32, NULL, 0u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue minimum = append_const(entry, i32, UINT32_C(0x80000000));
    RccIrValue negative_one = append_const(entry, i32, UINT32_MAX);
    RccIrValue operands[] = {minimum, negative_one};
    RccIrInstruction* divide = rcc_ir_append(
        entry, RCC_IR_SDIV, i32, operands, 2u, NULL, 0u);
    RccIrSimplifyStats stats;
    char error[256];
    assert(divide != NULL);
    append_return(entry, divide->result);
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(stats.folded_instructions == 0u);
    assert(stats.removed_instructions == 0u);
    assert(count_opcode(function, RCC_IR_SDIV) == 1u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static uint64_t ir_test_integer_mask(uint16_t width)
{
    return width == 64u ? UINT64_MAX : (UINT64_C(1) << width) - 1u;
}

static uint64_t ir_test_arithmetic_shift_right(
    uint64_t value, uint16_t width, unsigned shift)
{
    uint64_t mask = ir_test_integer_mask(width);
    uint64_t result = (value & mask) >> shift;
    if (shift != 0u && ((value >> (width - 1u)) & 1u) != 0u) {
        uint64_t low_mask = (UINT64_C(1) << (width - shift)) - 1u;
        result |= mask ^ low_mask;
    }
    return result & mask;
}

static int64_t ir_test_signed_value(uint64_t value, uint16_t width)
{
    uint64_t mask = ir_test_integer_mask(width);
    uint64_t magnitude;
    value &= mask;
    if (width == 64u) {
        int64_t result;
        memcpy(&result, &value, sizeof(result));
        return result;
    }
    if (((value >> (width - 1u)) & 1u) == 0u) return (int64_t)value;
    magnitude = ((~value) & mask) + 1u;
    return -(int64_t)magnitude;
}

static uint64_t evaluate_reduced_integer_function(
    const RccIrFunction* function, uint64_t input)
{
    uint64_t values[64] = {0u};
    const RccIrBlock* block;
    uint16_t width = function->return_type.bit_width;
    uint64_t mask = ir_test_integer_mask(width);
    assert(function->parameter_count == 1u &&
           function->value_count <= sizeof(values) / sizeof(values[0]));
    values[function->parameters[0]] = input & mask;
    for (block = function->first_block; block; block = block->next) {
        const RccIrInstruction* instruction;
        for (instruction = block->first; instruction;
             instruction = instruction->next) {
            uint64_t left;
            uint64_t right;
            if (instruction->opcode == RCC_IR_RETURN) {
                assert(instruction->operand_count == 1u);
                return values[instruction->operands[0]] & mask;
            }
            assert(instruction->result != RCC_IR_VALUE_NONE);
            if (instruction->opcode == RCC_IR_CONST_INT) {
                values[instruction->result] = instruction->immediate & mask;
                continue;
            }
            assert(instruction->operand_count == 2u);
            left = values[instruction->operands[0]];
            right = values[instruction->operands[1]];
            switch (instruction->opcode) {
                case RCC_IR_ADD:
                    values[instruction->result] = (left + right) & mask;
                    break;
                case RCC_IR_SUB:
                    values[instruction->result] = (left - right) & mask;
                    break;
                case RCC_IR_AND:
                    values[instruction->result] = left & right;
                    break;
                case RCC_IR_SHL:
                    values[instruction->result] = (left << right) & mask;
                    break;
                case RCC_IR_ASHR:
                    values[instruction->result] =
                        ir_test_arithmetic_shift_right(
                            left, width, (unsigned)right);
                    break;
                case RCC_IR_LSHR:
                    values[instruction->result] = left >> right;
                    break;
                default:
                    assert(!"unexpected opcode in integer division reduction");
                    return 0u;
            }
        }
    }
    assert(!"reduced signed integer function has no return");
    return 0u;
}

static void verify_signed_power_of_two_reduction_case(
    uint16_t width, int64_t divisor, RccIrOpcode operation)
{
    RccIrType type = rcc_ir_type_integer(width);
    RccIrType parameters[] = {type};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "signed_power_of_two_reduction", type, parameters, 1u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    uint64_t mask = ir_test_integer_mask(width);
    uint64_t encoded_divisor = (uint64_t)divisor & mask;
    RccIrValue divisor_value = append_const(entry, type, encoded_divisor);
    RccIrValue operands[] = {function->parameters[0], divisor_value};
    RccIrInstruction* arithmetic = rcc_ir_append(
        entry, operation, type, operands, 2u, NULL, 0u);
    RccIrOptimizationStats stats;
    char error[256];
    assert(arithmetic != NULL);
    append_return(entry, arithmetic->result);
    assert(rcc_ir_optimize_function(
        function, 1u, &stats, error, sizeof(error)));
    assert(error[0] == '\0' &&
           stats.simplify.folded_instructions >= 1u);
    assert(count_opcode(function, RCC_IR_SDIV) == 0u);
    assert(count_opcode(function, RCC_IR_SREM) == 0u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));

    if (width == 8u) {
        for (uint64_t input = 0u; input <= UINT8_MAX; ++input) {
            int64_t signed_input = ir_test_signed_value(input, width);
            int64_t expected = operation == RCC_IR_SDIV
                ? signed_input / divisor : signed_input % divisor;
            assert(ir_test_signed_value(
                       evaluate_reduced_integer_function(
                           function, input), width) == expected);
        }
    } else {
        static const uint64_t edges[] = {
            0u, 1u, 2u, UINT64_MAX, UINT64_C(0x7fffffffffffffff),
            UINT64_C(0x8000000000000000),
            UINT64_C(0x8000000000000001), UINT64_C(0x123456789abcdef0),
        };
        uint64_t seed = UINT64_C(0x9e3779b97f4a7c15);
        for (size_t index = 0u; index < sizeof(edges) / sizeof(edges[0]);
             ++index) {
            uint64_t input = edges[index] & mask;
            int64_t signed_input = ir_test_signed_value(input, width);
            int64_t expected = operation == RCC_IR_SDIV
                ? signed_input / divisor : signed_input % divisor;
            assert(ir_test_signed_value(
                       evaluate_reduced_integer_function(
                           function, input), width) == expected);
        }
        for (unsigned iteration = 0u; iteration < 4096u; ++iteration) {
            uint64_t input;
            int64_t signed_input;
            int64_t expected;
            seed = seed * UINT64_C(6364136223846793005) +
                UINT64_C(1442695040888963407);
            input = seed & mask;
            signed_input = ir_test_signed_value(input, width);
            expected = operation == RCC_IR_SDIV
                ? signed_input / divisor : signed_input % divisor;
            assert(ir_test_signed_value(
                       evaluate_reduced_integer_function(
                           function, input), width) == expected);
        }
    }
    rcc_ir_module_destroy(module);
}

static void verify_signed_divisor_is_not_reduced(
    uint16_t width, int64_t divisor)
{
    RccIrType type = rcc_ir_type_integer(width);
    RccIrType parameters[] = {type};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "preserve_signed_divisor", type, parameters, 1u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    uint64_t encoded_divisor =
        (uint64_t)divisor & ir_test_integer_mask(width);
    RccIrValue divisor_value = append_const(entry, type, encoded_divisor);
    RccIrValue operands[] = {function->parameters[0], divisor_value};
    RccIrInstruction* division = rcc_ir_append(
        entry, RCC_IR_SDIV, type, operands, 2u, NULL, 0u);
    char error[256];
    assert(division != NULL);
    append_return(entry, division->result);
    assert(rcc_ir_simplify(function, NULL, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(count_opcode(function, RCC_IR_SDIV) == 1u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_signed_power_of_two_reduction(void)
{
    static const uint16_t widths[] = {8u, 16u, 32u, 64u};
    for (size_t index = 0u; index < sizeof(widths) / sizeof(widths[0]);
         ++index) {
        uint16_t width = widths[index];
        int64_t signed_minimum = width == 64u
            ? INT64_MIN : -(INT64_C(1) << (width - 1u));
        verify_signed_power_of_two_reduction_case(
            width, 2, RCC_IR_SDIV);
        verify_signed_power_of_two_reduction_case(
            width, -8, RCC_IR_SDIV);
        verify_signed_power_of_two_reduction_case(
            width, 2, RCC_IR_SREM);
        verify_signed_power_of_two_reduction_case(
            width, -8, RCC_IR_SREM);
        verify_signed_power_of_two_reduction_case(
            width, signed_minimum, RCC_IR_SDIV);
        verify_signed_power_of_two_reduction_case(
            width, signed_minimum, RCC_IR_SREM);
    }
    verify_signed_divisor_is_not_reduced(32u, 0);
    verify_signed_divisor_is_not_reduced(32u, 3);
    verify_signed_divisor_is_not_reduced(32u, -1);
}

static void verify_unsigned_power_of_two_reduction_case(
    uint16_t width, uint64_t divisor, RccIrOpcode operation)
{
    RccIrType type = rcc_ir_type_integer(width);
    RccIrType parameters[] = {type};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "unsigned_power_of_two_reduction", type, parameters, 1u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    uint64_t mask = ir_test_integer_mask(width);
    RccIrValue divisor_value = append_const(entry, type, divisor & mask);
    RccIrValue operands[] = {function->parameters[0], divisor_value};
    RccIrInstruction* arithmetic = rcc_ir_append(
        entry, operation, type, operands, 2u, NULL, 0u);
    RccIrOptimizationStats stats;
    char error[256];
    assert(arithmetic != NULL);
    append_return(entry, arithmetic->result);
    assert(rcc_ir_optimize_function(
        function, 1u, &stats, error, sizeof(error)));
    assert(error[0] == '\0' &&
           stats.simplify.folded_instructions >= 1u);
    assert(count_opcode(function, RCC_IR_UDIV) == 0u);
    assert(count_opcode(function, RCC_IR_UREM) == 0u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));

    if (width == 8u) {
        for (uint64_t input = 0u; input <= UINT8_MAX; ++input) {
            uint64_t expected = operation == RCC_IR_UDIV
                ? input / divisor : input % divisor;
            assert(evaluate_reduced_integer_function(
                       function, input) == expected);
        }
    } else {
        static const uint64_t edges[] = {
            0u, 1u, 2u, UINT64_MAX, UINT64_C(0x7fffffffffffffff),
            UINT64_C(0x8000000000000000),
            UINT64_C(0x8000000000000001), UINT64_C(0x123456789abcdef0),
        };
        uint64_t seed = UINT64_C(0x9e3779b97f4a7c15);
        for (size_t index = 0u; index < sizeof(edges) / sizeof(edges[0]);
             ++index) {
            uint64_t input = edges[index] & mask;
            uint64_t expected = operation == RCC_IR_UDIV
                ? input / divisor : input % divisor;
            assert(evaluate_reduced_integer_function(
                       function, input) == expected);
        }
        for (unsigned iteration = 0u; iteration < 4096u; ++iteration) {
            uint64_t input;
            uint64_t expected;
            seed = seed * UINT64_C(6364136223846793005) +
                UINT64_C(1442695040888963407);
            input = seed & mask;
            expected = operation == RCC_IR_UDIV
                ? input / divisor : input % divisor;
            assert(evaluate_reduced_integer_function(
                       function, input) == expected);
        }
    }
    rcc_ir_module_destroy(module);
}

static void verify_unsigned_divisor_is_not_reduced(
    uint16_t width, uint64_t divisor, RccIrOpcode operation)
{
    RccIrType type = rcc_ir_type_integer(width);
    RccIrType parameters[] = {type};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "preserve_unsigned_divisor", type, parameters, 1u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue divisor_value = append_const(
        entry, type, divisor & ir_test_integer_mask(width));
    RccIrValue operands[] = {function->parameters[0], divisor_value};
    RccIrInstruction* division = rcc_ir_append(
        entry, operation, type, operands, 2u, NULL, 0u);
    char error[256];
    assert(division != NULL);
    append_return(entry, division->result);
    assert(rcc_ir_simplify(function, NULL, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(count_opcode(function, operation) == 1u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_unsigned_power_of_two_reduction(void)
{
    static const uint16_t widths[] = {8u, 16u, 32u, 64u};
    for (size_t index = 0u; index < sizeof(widths) / sizeof(widths[0]);
         ++index) {
        uint16_t width = widths[index];
        verify_unsigned_power_of_two_reduction_case(
            width, 2u, RCC_IR_UDIV);
        verify_unsigned_power_of_two_reduction_case(
            width, 8u, RCC_IR_UDIV);
        verify_unsigned_power_of_two_reduction_case(
            width, UINT64_C(1) << (width - 1u), RCC_IR_UDIV);
        verify_unsigned_power_of_two_reduction_case(
            width, 2u, RCC_IR_UREM);
        verify_unsigned_power_of_two_reduction_case(
            width, 8u, RCC_IR_UREM);
        verify_unsigned_power_of_two_reduction_case(
            width, UINT64_C(1) << (width - 1u), RCC_IR_UREM);
    }
    verify_unsigned_divisor_is_not_reduced(32u, 0u, RCC_IR_UDIV);
    verify_unsigned_divisor_is_not_reduced(32u, 0u, RCC_IR_UREM);
    verify_unsigned_divisor_is_not_reduced(32u, 3u, RCC_IR_UDIV);
    verify_unsigned_divisor_is_not_reduced(32u, 3u, RCC_IR_UREM);
}

static void verify_integer_identities(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType parameters[] = {i32};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "integer_identities", i32, parameters, 1u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue zero = append_const(entry, i32, 0u);
    RccIrValue one = append_const(entry, i32, 1u);
    RccIrValue all_bits = append_const(entry, i32, UINT32_MAX);
    RccIrValue operands[2];
    RccIrInstruction* value;
    RccIrSimplifyStats stats;
    char error[256];

    operands[0] = function->parameters[0];
    operands[1] = zero;
    value = rcc_ir_append(entry, RCC_IR_ADD, i32, operands, 2u, NULL, 0u);
    assert(value != NULL);
    operands[0] = one;
    operands[1] = value->result;
    value = rcc_ir_append(entry, RCC_IR_MUL, i32, operands, 2u, NULL, 0u);
    assert(value != NULL);
    operands[0] = value->result;
    operands[1] = all_bits;
    value = rcc_ir_append(entry, RCC_IR_AND, i32, operands, 2u, NULL, 0u);
    assert(value != NULL);
    operands[0] = zero;
    operands[1] = value->result;
    value = rcc_ir_append(entry, RCC_IR_XOR, i32, operands, 2u, NULL, 0u);
    assert(value != NULL);
    operands[0] = value->result;
    operands[1] = zero;
    value = rcc_ir_append(entry, RCC_IR_SHL, i32, operands, 2u, NULL, 0u);
    assert(value != NULL);
    operands[0] = value->result;
    operands[1] = one;
    value = rcc_ir_append(entry, RCC_IR_SDIV, i32, operands, 2u, NULL, 0u);
    assert(value != NULL);
    append_return(entry, value->result);
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(stats.folded_instructions >= 6u);
    assert(count_opcode(function, RCC_IR_ADD) == 0u);
    assert(count_opcode(function, RCC_IR_MUL) == 0u);
    assert(count_opcode(function, RCC_IR_AND) == 0u);
    assert(count_opcode(function, RCC_IR_XOR) == 0u);
    assert(count_opcode(function, RCC_IR_SHL) == 0u);
    assert(count_opcode(function, RCC_IR_SDIV) == 0u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_block_local_cse(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType parameters[] = {i32, i32};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "block_cse", i32, parameters, 2u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue first_operands[] = {
        function->parameters[0], function->parameters[1],
    };
    RccIrValue reversed_operands[] = {
        function->parameters[1], function->parameters[0],
    };
    RccIrInstruction* first = rcc_ir_append(
        entry, RCC_IR_ADD, i32, first_operands, 2u, NULL, 0u);
    RccIrInstruction* duplicate = rcc_ir_append(
        entry, RCC_IR_ADD, i32, reversed_operands, 2u, NULL, 0u);
    RccIrValue product_operands[2];
    RccIrInstruction* product;
    RccIrSimplifyStats stats;
    char error[256];
    assert(first != NULL && duplicate != NULL);
    product_operands[0] = first->result;
    product_operands[1] = duplicate->result;
    product = rcc_ir_append(entry, RCC_IR_MUL, i32,
                            product_operands, 2u, NULL, 0u);
    assert(product != NULL);
    append_return(entry, product->result);
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(stats.folded_instructions == 0u);
    assert(stats.commoned_instructions == 1u);
    assert(stats.removed_instructions == 1u);
    assert(count_opcode(function, RCC_IR_ADD) == 1u);
    assert(count_opcode(function, RCC_IR_MUL) == 1u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_store_to_load_forwarding_after_write(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "store_to_load_write_barrier", i32, NULL, 0u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue address = append_alloca(entry, 4u);
    RccIrValue replacement = append_const(entry, i32, 23u);
    RccIrValue first;
    RccIrValue second;
    RccIrValue operands[2];
    RccIrInstruction* sum;
    RccIrSimplifyStats stats;
    char error[256];
    first = append_load(entry, i32, address);
    append_store(entry, replacement, address);
    second = append_load(entry, i32, address);
    operands[0] = first;
    operands[1] = second;
    sum = rcc_ir_append(entry, RCC_IR_ADD, i32,
                        operands, 2u, NULL, 0u);
    assert(sum != NULL);
    append_return(entry, sum->result);
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(stats.commoned_instructions == 1u);
    assert(count_opcode(function, RCC_IR_LOAD) == 1u);
    assert(count_opcode(function, RCC_IR_STORE) == 1u);
    assert(sum->operands[0] == first);
    assert(sum->operands[1] == replacement);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_dead_store_elimination(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "dead_store_elimination", i32, NULL, 0u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue address = append_alloca(entry, 4u);
    RccIrValue first = append_const(entry, i32, 7u);
    RccIrValue last = append_const(entry, i32, 19u);
    RccIrSimplifyStats stats;
    char error[256];

    append_store(entry, first, address);
    append_store(entry, last, address);
    append_return(entry, append_load(entry, i32, address));
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(count_opcode(function, RCC_IR_STORE) == 1u);
    assert(count_opcode(function, RCC_IR_LOAD) == 0u);
    assert(stats.removed_instructions >= 2u);
    assert_returned_constant(function, 19u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_dead_store_elimination_preserves_forwarded_read(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "dead_store_after_forwarded_read", i32, NULL, 0u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue address = append_alloca(entry, 4u);
    RccIrValue first = append_const(entry, i32, 23u);
    RccIrValue last = append_const(entry, i32, 41u);
    RccIrValue observed;
    RccIrSimplifyStats stats;
    char error[256];

    append_store(entry, first, address);
    observed = append_load(entry, i32, address);
    append_store(entry, last, address);
    append_return(entry, observed);
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(count_opcode(function, RCC_IR_STORE) == 1u);
    assert(count_opcode(function, RCC_IR_LOAD) == 0u);
    assert_returned_constant(function, 23u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_dead_store_elimination_preserves_indirect_read(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType pointer = rcc_ir_type_pointer(0u);
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "dead_store_indirect_read", i32, NULL, 0u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue address = append_alloca(entry, 4u);
    RccIrValue first = append_const(entry, i32, 3u);
    RccIrValue last = append_const(entry, i32, 5u);
    RccIrValue zero = append_const(entry, i32, 0u);
    RccIrValue gep_operands[] = {address, zero};
    RccIrInstruction* derived = rcc_ir_append(
        entry, RCC_IR_GEP, pointer, gep_operands, 2u, NULL, 0u);
    RccIrSimplifyStats stats;
    char error[256];

    assert(derived != NULL);
    rcc_ir_set_immediate(derived, 4u);
    append_store(entry, first, address);
    (void)append_load(entry, i32, derived->result);
    append_store(entry, last, address);
    append_return(entry, append_load(entry, i32, address));
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(count_opcode(function, RCC_IR_STORE) == 2u);
    assert(count_opcode(function, RCC_IR_LOAD) == 1u);
    assert_returned_constant(function, 5u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_dead_store_elimination_preserves_volatile_read(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "dead_store_volatile_read", i32, NULL, 0u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue address = append_alloca(entry, 4u);
    RccIrValue first = append_const(entry, i32, 31u);
    RccIrValue last = append_const(entry, i32, 47u);
    RccIrInstruction* observed;
    RccIrSimplifyStats stats;
    char error[256];

    append_store(entry, first, address);
    observed = rcc_ir_append(entry, RCC_IR_LOAD, i32, &address, 1u,
                             NULL, 0u);
    assert(observed != NULL);
    rcc_ir_set_volatile_access(observed, true);
    append_store(entry, last, address);
    append_return(entry, observed->result);
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(count_opcode(function, RCC_IR_STORE) == 2u);
    assert(count_opcode(function, RCC_IR_LOAD) == 1u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_dead_store_elimination_preserves_unknown_write(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType pointer = rcc_ir_type_pointer(0u);
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "dead_store_unknown_write", i32, NULL, 0u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue address = append_alloca(entry, 4u);
    RccIrValue first = append_const(entry, i32, 11u);
    RccIrValue indirect = append_const(entry, i32, 13u);
    RccIrValue last = append_const(entry, i32, 17u);
    RccIrValue zero = append_const(entry, i32, 0u);
    RccIrValue gep_operands[] = {address, zero};
    RccIrInstruction* derived = rcc_ir_append(
        entry, RCC_IR_GEP, pointer, gep_operands, 2u, NULL, 0u);
    RccIrSimplifyStats stats;
    char error[256];

    assert(derived != NULL);
    rcc_ir_set_immediate(derived, 4u);
    append_store(entry, first, address);
    append_store(entry, indirect, derived->result);
    append_store(entry, last, address);
    append_return(entry, append_load(entry, i32, address));
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(count_opcode(function, RCC_IR_STORE) == 3u);
    assert_returned_constant(function, 17u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_dead_store_elimination_preserves_call_observation(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "dead_store_call_observation", i32, NULL, 0u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue address = append_alloca(entry, 4u);
    RccIrValue first = append_const(entry, i32, 29u);
    RccIrValue last = append_const(entry, i32, 37u);
    RccIrInstruction* call;
    RccIrSimplifyStats stats;
    char error[256];

    append_store(entry, first, address);
    call = rcc_ir_append(entry, RCC_IR_CALL, rcc_ir_type_void(),
                         &address, 1u, NULL, 0u);
    assert(call != NULL);
    rcc_ir_set_callee(call, "mutate_stack_value");
    append_store(entry, last, address);
    append_return(entry, append_load(entry, i32, address));
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(count_opcode(function, RCC_IR_STORE) == 2u);
    assert(count_opcode(function, RCC_IR_CALL) == 1u);
    assert_returned_constant(function, 37u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_dead_store_elimination_requires_matching_value_type(void)
{
    RccIrType i8 = rcc_ir_type_integer(8u);
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "dead_store_type_mismatch", i32, NULL, 0u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue address = append_alloca(entry, 4u);
    RccIrValue wide = append_const(entry, i32, UINT32_C(0x12345678));
    RccIrValue first_narrow = append_const(entry, i8, 0x34u);
    RccIrValue last_narrow = append_const(entry, i8, 0x56u);
    RccIrSimplifyStats stats;
    char error[256];

    append_store(entry, wide, address);
    append_store(entry, first_narrow, address);
    append_store(entry, last_narrow, address);
    append_return(entry, append_load(entry, i32, address));
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(count_opcode(function, RCC_IR_STORE) == 2u);
    assert(count_opcode(function, RCC_IR_LOAD) == 1u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_block_local_load_cse(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType pointer = rcc_ir_type_pointer(0u);
    RccIrType one_pointer[] = {pointer};
    RccIrModule* module;
    RccIrFunction* function;
    RccIrBlock* entry;
    RccIrValue first;
    RccIrValue second;
    RccIrValue sum_operands[2];
    RccIrInstruction* sum;
    RccIrSimplifyStats stats;
    char error[256];

    {
        RccIrValue address;
        RccIrValue stored;
        RccIrValue loaded;
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "store_to_load_forwarding", i32, NULL, 0u);
        entry = rcc_ir_block_add(function, "entry");
        address = append_alloca(entry, 4u);
        stored = append_const(entry, i32, 37u);
        append_store(entry, stored, address);
        loaded = append_load(entry, i32, address);
        append_return(entry, loaded);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(stats.commoned_instructions == 1u);
        assert(count_opcode(function, RCC_IR_LOAD) == 0u);
        assert(function->first_block->last->operands[0] == stored);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }

    {
        RccIrValue address;
        RccIrValue stored;
        RccIrValue loaded;
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "global_store_to_load_forwarding", i32, NULL, 0u);
        entry = rcc_ir_block_add(function, "entry");
        address = append_symbol_address(entry, "global_value");
        stored = append_const(entry, i32, 37u);
        append_store(entry, stored, address);
        loaded = append_load(entry, i32, address);
        append_return(entry, loaded);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(stats.commoned_instructions == 1u);
        assert(count_opcode(function, RCC_IR_LOAD) == 0u);
        assert(function->first_block->last->operands[0] == stored);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }

    {
        RccIrType parameters[] = {pointer};
        RccIrValue address;
        RccIrValue stored;
        RccIrValue loaded;
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "global_store_unknown_alias_barrier", i32,
            parameters, 1u);
        entry = rcc_ir_block_add(function, "entry");
        address = append_symbol_address(entry, "global_value");
        stored = append_const(entry, i32, 41u);
        append_store(entry, stored, address);
        append_store(entry, stored, function->parameters[0]);
        loaded = append_load(entry, i32, address);
        append_return(entry, loaded);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(stats.commoned_instructions == 0u);
        assert(count_opcode(function, RCC_IR_LOAD) == 1u);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }

    {
        RccIrValue address;
        RccIrValue stored;
        RccIrInstruction* call;
        RccIrValue loaded;
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "global_store_call_barrier", i32, NULL, 0u);
        entry = rcc_ir_block_add(function, "entry");
        address = append_symbol_address(entry, "global_value");
        stored = append_const(entry, i32, 43u);
        append_store(entry, stored, address);
        call = rcc_ir_append(entry, RCC_IR_CALL, rcc_ir_type_void(),
                             &address, 1u, NULL, 0u);
        assert(call != NULL);
        rcc_ir_set_callee(call, "mutate_memory");
        loaded = append_load(entry, i32, address);
        append_return(entry, loaded);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(stats.commoned_instructions == 0u);
        assert(count_opcode(function, RCC_IR_LOAD) == 1u);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }

    {
        RccIrValue address;
        RccIrValue stored;
        RccIrInstruction* volatile_load;
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "global_store_volatile_load_barrier", i32, NULL, 0u);
        entry = rcc_ir_block_add(function, "entry");
        address = append_symbol_address(entry, "global_value");
        stored = append_const(entry, i32, 47u);
        append_store(entry, stored, address);
        volatile_load = rcc_ir_append(
            entry, RCC_IR_LOAD, i32, &address, 1u, NULL, 0u);
        assert(volatile_load != NULL);
        rcc_ir_set_volatile_access(volatile_load, true);
        append_return(entry, volatile_load->result);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(stats.commoned_instructions == 0u);
        assert(count_opcode(function, RCC_IR_LOAD) == 1u);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }

    {
        RccIrValue address;
        RccIrValue stored;
        RccIrValue store_operands[2];
        RccIrInstruction* volatile_store;
        RccIrValue loaded;
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "global_volatile_store_load_barrier", i32,
            NULL, 0u);
        entry = rcc_ir_block_add(function, "entry");
        address = append_symbol_address(entry, "global_value");
        stored = append_const(entry, i32, 53u);
        store_operands[0] = stored;
        store_operands[1] = address;
        volatile_store = rcc_ir_append(
            entry, RCC_IR_STORE, rcc_ir_type_void(), store_operands, 2u,
            NULL, 0u);
        assert(volatile_store != NULL);
        rcc_ir_set_volatile_access(volatile_store, true);
        loaded = append_load(entry, i32, address);
        append_return(entry, loaded);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(stats.commoned_instructions == 0u);
        assert(count_opcode(function, RCC_IR_LOAD) == 1u);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }

    {
        RccIrValue first_address;
        RccIrValue second_address;
        RccIrValue first_value;
        RccIrValue second_value;
        RccIrValue loaded;
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "store_forwarding_disjoint_allocas", i32, NULL, 0u);
        entry = rcc_ir_block_add(function, "entry");
        first_address = append_alloca(entry, 4u);
        second_address = append_alloca(entry, 4u);
        first_value = append_const(entry, i32, 13u);
        second_value = append_const(entry, i32, 31u);
        append_store(entry, first_value, first_address);
        append_store(entry, second_value, second_address);
        loaded = append_load(entry, i32, first_address);
        append_return(entry, loaded);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(stats.commoned_instructions == 1u);
        assert(count_opcode(function, RCC_IR_LOAD) == 0u);
        assert(function->first_block->last->operands[0] == first_value);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }

    {
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "block_local_load_cse", i32, one_pointer, 1u);
        entry = rcc_ir_block_add(function, "entry");
        first = append_load(entry, i32, function->parameters[0]);
        second = append_load(entry, i32, function->parameters[0]);
        sum_operands[0] = first;
        sum_operands[1] = second;
        sum = rcc_ir_append(entry, RCC_IR_ADD, i32, sum_operands, 2u,
                            NULL, 0u);
        assert(sum != NULL);
        append_return(entry, sum->result);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(error[0] == '\0');
        assert(stats.commoned_instructions == 1u);
        assert(count_opcode(function, RCC_IR_LOAD) == 1u);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }

    {
        RccIrType parameters[] = {pointer, pointer, i32};
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "load_cse_store_barrier", i32, parameters, 3u);
        entry = rcc_ir_block_add(function, "entry");
        first = append_load(entry, i32, function->parameters[0]);
        append_store(entry, function->parameters[2], function->parameters[1]);
        second = append_load(entry, i32, function->parameters[0]);
        sum_operands[0] = first;
        sum_operands[1] = second;
        sum = rcc_ir_append(entry, RCC_IR_ADD, i32, sum_operands, 2u,
                            NULL, 0u);
        assert(sum != NULL);
        append_return(entry, sum->result);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(stats.commoned_instructions == 0u);
        assert(count_opcode(function, RCC_IR_LOAD) == 2u);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }

    {
        RccIrValue first_address;
        RccIrValue second_address;
        RccIrValue first_value;
        RccIrValue second_value;
        RccIrInstruction* mutating_call;
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "load_cse_disjoint_allocas", i32, NULL, 0u);
        entry = rcc_ir_block_add(function, "entry");
        first_address = append_alloca(entry, 4u);
        second_address = append_alloca(entry, 4u);
        first_value = append_const(entry, i32, 11u);
        second_value = append_const(entry, i32, 29u);
        append_store(entry, first_value, first_address);
        mutating_call = rcc_ir_append(
            entry, RCC_IR_CALL, rcc_ir_type_void(), &first_address, 1u,
            NULL, 0u);
        assert(mutating_call != NULL);
        rcc_ir_set_callee(mutating_call, "mutate_memory");
        first = append_load(entry, i32, first_address);
        append_store(entry, second_value, second_address);
        second = append_load(entry, i32, first_address);
        sum_operands[0] = first;
        sum_operands[1] = second;
        sum = rcc_ir_append(entry, RCC_IR_ADD, i32, sum_operands, 2u,
                            NULL, 0u);
        assert(sum != NULL);
        append_return(entry, sum->result);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(stats.commoned_instructions == 1u);
        assert(count_opcode(function, RCC_IR_LOAD) == 1u);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }

    {
        RccIrType parameters[] = {pointer};
        RccIrValue address;
        RccIrValue stored;
        RccIrValue loaded;
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "store_forwarding_unknown_alias", i32, parameters, 1u);
        entry = rcc_ir_block_add(function, "entry");
        address = append_alloca(entry, 4u);
        stored = append_const(entry, i32, 17u);
        append_store(entry, stored, address);
        append_store(entry, stored, function->parameters[0]);
        loaded = append_load(entry, i32, address);
        append_return(entry, loaded);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(stats.commoned_instructions == 0u);
        assert(count_opcode(function, RCC_IR_LOAD) == 1u);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }

    {
        RccIrValue address;
        RccIrValue stored;
        RccIrInstruction* call;
        RccIrValue loaded;
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "store_forwarding_call_barrier", i32, NULL, 0u);
        entry = rcc_ir_block_add(function, "entry");
        address = append_alloca(entry, 4u);
        stored = append_const(entry, i32, 19u);
        append_store(entry, stored, address);
        call = rcc_ir_append(entry, RCC_IR_CALL, rcc_ir_type_void(),
                             &address, 1u, NULL, 0u);
        assert(call != NULL);
        rcc_ir_set_callee(call, "mutate_memory");
        loaded = append_load(entry, i32, address);
        append_return(entry, loaded);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(stats.commoned_instructions == 0u);
        assert(count_opcode(function, RCC_IR_LOAD) == 1u);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }

    {
        RccIrValue address;
        RccIrValue stored;
        RccIrInstruction* volatile_load;
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "store_forwarding_volatile_load", i32, NULL, 0u);
        entry = rcc_ir_block_add(function, "entry");
        address = append_alloca(entry, 4u);
        stored = append_const(entry, i32, 41u);
        append_store(entry, stored, address);
        volatile_load = rcc_ir_append(
            entry, RCC_IR_LOAD, i32, &address, 1u, NULL, 0u);
        assert(volatile_load != NULL);
        rcc_ir_set_volatile_access(volatile_load, true);
        append_return(entry, volatile_load->result);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(stats.commoned_instructions == 0u);
        assert(count_opcode(function, RCC_IR_LOAD) == 1u);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }

    {
        RccIrValue address;
        RccIrValue stored;
        RccIrInstruction* volatile_store;
        RccIrValue store_operands[2];
        RccIrValue loaded;
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "store_forwarding_volatile_store", i32, NULL, 0u);
        entry = rcc_ir_block_add(function, "entry");
        address = append_alloca(entry, 4u);
        stored = append_const(entry, i32, 43u);
        store_operands[0] = stored;
        store_operands[1] = address;
        volatile_store = rcc_ir_append(
            entry, RCC_IR_STORE, rcc_ir_type_void(), store_operands, 2u,
            NULL, 0u);
        assert(volatile_store != NULL);
        rcc_ir_set_volatile_access(volatile_store, true);
        loaded = append_load(entry, i32, address);
        append_return(entry, loaded);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(stats.commoned_instructions == 0u);
        assert(count_opcode(function, RCC_IR_LOAD) == 1u);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }

    {
        RccIrType parameters[] = {pointer, pointer};
        RccIrValue call_argument;
        RccIrInstruction* call;
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "load_cse_call_barrier", i32, parameters, 2u);
        entry = rcc_ir_block_add(function, "entry");
        first = append_load(entry, i32, function->parameters[0]);
        call_argument = function->parameters[1];
        call = rcc_ir_append(entry, RCC_IR_CALL, rcc_ir_type_void(),
                             &call_argument, 1u, NULL, 0u);
        assert(call != NULL);
        rcc_ir_set_callee(call, "mutate_memory");
        second = append_load(entry, i32, function->parameters[0]);
        sum_operands[0] = first;
        sum_operands[1] = second;
        sum = rcc_ir_append(entry, RCC_IR_ADD, i32, sum_operands, 2u,
                            NULL, 0u);
        assert(sum != NULL);
        append_return(entry, sum->result);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(stats.commoned_instructions == 0u);
        assert(count_opcode(function, RCC_IR_LOAD) == 2u);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }

    {
        RccIrType parameters[] = {pointer, pointer};
        RccIrInstruction* volatile_load;
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "load_cse_volatile_barrier", i32, parameters, 2u);
        entry = rcc_ir_block_add(function, "entry");
        first = append_load(entry, i32, function->parameters[0]);
        volatile_load = rcc_ir_append(
            entry, RCC_IR_LOAD, i32, &function->parameters[1], 1u,
            NULL, 0u);
        assert(volatile_load != NULL);
        rcc_ir_set_volatile_access(volatile_load, true);
        second = append_load(entry, i32, function->parameters[0]);
        sum_operands[0] = first;
        sum_operands[1] = second;
        sum = rcc_ir_append(entry, RCC_IR_ADD, i32, sum_operands, 2u,
                            NULL, 0u);
        assert(sum != NULL);
        append_return(entry, sum->result);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(stats.commoned_instructions == 0u);
        assert(count_opcode(function, RCC_IR_LOAD) == 3u);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }

    {
        RccIrType i8 = rcc_ir_type_integer(8u);
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "load_cse_type_barrier", i32, one_pointer, 1u);
        entry = rcc_ir_block_add(function, "entry");
        first = append_load(entry, i32, function->parameters[0]);
        (void)append_load(entry, i8, function->parameters[0]);
        append_return(entry, first);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(stats.commoned_instructions == 0u);
        assert(count_opcode(function, RCC_IR_LOAD) == 2u);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }

    {
        RccIrType parameters[] = {pointer};
        RccIrBlock* successor;
        module = rcc_ir_module_create();
        function = rcc_ir_function_add(
            module, "load_cse_block_barrier", i32, parameters, 1u);
        entry = rcc_ir_block_add(function, "entry");
        successor = rcc_ir_block_add(function, "successor");
        first = append_load(entry, i32, function->parameters[0]);
        append_branch(entry, successor->id);
        second = append_load(successor, i32, function->parameters[0]);
        sum_operands[0] = first;
        sum_operands[1] = second;
        sum = rcc_ir_append(successor, RCC_IR_ADD, i32, sum_operands, 2u,
                            NULL, 0u);
        assert(sum != NULL);
        append_return(successor, sum->result);
        assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
        assert(stats.commoned_instructions == 0u);
        assert(count_opcode(function, RCC_IR_LOAD) == 2u);
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }
}

static void verify_volatile_access_survives_mem2reg(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType parameters[] = {i32};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "volatile_access_survives_mem2reg", i32, parameters, 1u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrValue address = append_alloca(entry, 4u);
    RccIrValue first;
    RccIrValue second;
    RccIrInstruction* store;
    RccIrInstruction* load;
    RccIrValue sum_operands[2];
    RccIrInstruction* sum;
    RccIrMem2RegStats stats;
    char error[256];

    append_store(entry, function->parameters[0], address);
    load = rcc_ir_append(entry, RCC_IR_LOAD, i32, &address, 1u, NULL, 0u);
    assert(load != NULL);
    rcc_ir_set_volatile_access(load, true);
    first = load->result;
    store = rcc_ir_append(
        entry, RCC_IR_STORE, rcc_ir_type_void(),
        (RccIrValue[]){first, address}, 2u, NULL, 0u);
    assert(store != NULL);
    rcc_ir_set_volatile_access(store, true);
    load = rcc_ir_append(entry, RCC_IR_LOAD, i32, &address, 1u, NULL, 0u);
    assert(load != NULL);
    rcc_ir_set_volatile_access(load, true);
    second = load->result;
    sum_operands[0] = first;
    sum_operands[1] = second;
    sum = rcc_ir_append(entry, RCC_IR_ADD, i32, sum_operands, 2u,
                        NULL, 0u);
    assert(sum != NULL);
    append_return(entry, sum->result);

    assert(rcc_ir_mem2reg(function, &stats, error, sizeof(error)));
    assert(error[0] == '\0');
    assert(stats.promoted_allocas == 0u);
    assert(stats.removed_loads == 0u);
    assert(stats.removed_stores == 0u);
    assert(count_opcode(function, RCC_IR_ALLOCA) == 1u);
    assert(count_opcode(function, RCC_IR_LOAD) == 2u);
    assert(count_opcode(function, RCC_IR_STORE) == 2u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_dominator_scoped_gvn(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType i1 = rcc_ir_type_integer(1u);
    RccIrType parameters[] = {i32, i32, i1};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "dominator_gvn", i32, parameters, 3u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrBlock* left = rcc_ir_block_add(function, "left");
    RccIrBlock* right = rcc_ir_block_add(function, "right");
    RccIrValue operands[] = {
        function->parameters[0], function->parameters[1],
    };
    RccIrValue reversed[] = {
        function->parameters[1], function->parameters[0],
    };
    RccIrInstruction* dominating = rcc_ir_append(
        entry, RCC_IR_ADD, i32, operands, 2u, NULL, 0u);
    RccIrInstruction* left_duplicate;
    RccIrInstruction* right_duplicate;
    RccIrSimplifyStats stats;
    char error[256];
    assert(dominating != NULL);
    append_cond_branch(entry, function->parameters[2],
                       left->id, right->id);
    left_duplicate = rcc_ir_append(
        left, RCC_IR_ADD, i32, reversed, 2u, NULL, 0u);
    right_duplicate = rcc_ir_append(
        right, RCC_IR_ADD, i32, operands, 2u, NULL, 0u);
    assert(left_duplicate != NULL && right_duplicate != NULL);
    append_return(left, left_duplicate->result);
    append_return(right, right_duplicate->result);
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(stats.commoned_instructions == 2u);
    assert(count_opcode(function, RCC_IR_ADD) == 1u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_sibling_values_are_not_commoned(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType i1 = rcc_ir_type_integer(1u);
    RccIrType parameters[] = {i32, i32, i1};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "sibling_gvn", i32, parameters, 3u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrBlock* left = rcc_ir_block_add(function, "left");
    RccIrBlock* right = rcc_ir_block_add(function, "right");
    RccIrBlock* merge = rcc_ir_block_add(function, "merge");
    RccIrValue operands[] = {
        function->parameters[0], function->parameters[1],
    };
    RccIrInstruction* left_value;
    RccIrInstruction* right_value;
    RccIrValue incoming[2];
    RccIrBlockId targets[] = {left->id, right->id};
    RccIrInstruction* phi;
    RccIrSimplifyStats stats;
    char error[256];
    append_cond_branch(entry, function->parameters[2],
                       left->id, right->id);
    left_value = rcc_ir_append(
        left, RCC_IR_ADD, i32, operands, 2u, NULL, 0u);
    right_value = rcc_ir_append(
        right, RCC_IR_ADD, i32, operands, 2u, NULL, 0u);
    assert(left_value != NULL && right_value != NULL);
    append_branch(left, merge->id);
    append_branch(right, merge->id);
    incoming[0] = left_value->result;
    incoming[1] = right_value->result;
    phi = rcc_ir_append(merge, RCC_IR_PHI, i32,
                        incoming, 2u, targets, 2u);
    assert(phi != NULL);
    append_return(merge, phi->result);
    assert(rcc_ir_simplify(function, &stats, error, sizeof(error)));
    assert(stats.commoned_instructions == 0u);
    assert(count_opcode(function, RCC_IR_ADD) == 2u);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_loop_invariant_code_motion(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType i1 = rcc_ir_type_integer(1u);
    RccIrType parameters[] = {
        i32, i32, i32, rcc_ir_type_float(64u),
    };
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "loop_licm", i32, parameters, 4u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrBlock* header = rcc_ir_block_add(function, "header");
    RccIrBlock* body = rcc_ir_block_add(function, "body");
    RccIrBlock* exit = rcc_ir_block_add(function, "exit");
    RccIrValue zero = append_const(entry, i32, 0u);
    RccIrValue invariant;
    RccIrValue next;
    RccIrValue compare_operands[2];
    RccIrValue condition[1];
    RccIrValue phi_operands[2];
    RccIrBlockId phi_predecessors[2];
    RccIrBlockId branch_targets[2];
    RccIrInstruction* phi;
    RccIrInstruction* compare;
    RccIrInstruction* unsafe_division;
    RccIrInstruction* unsafe_shift;
    RccIrInstruction* unsafe_float_trunc;
    RccIrInstruction* unsafe_float_to_int;
    RccIrInstruction* safe_division;
    RccIrInstruction* safe_shift;
    RccIrInstruction* safe_left_shift;
    RccIrInstruction* out_of_range_left_shift;
    RccIrValue unsafe_operands[2];
    RccIrValue trunc_operand[1];
    RccIrValue conversion_operand[1];
    RccIrValue safe_operands[2];
    RccIrValue safe_divisor;
    RccIrValue safe_shift_count;
    RccIrValue out_of_range_shift_count;
    RccIrOptimizationStats stats;
    char error[256];

    safe_divisor = append_const(entry, i32, 3u);
    safe_shift_count = append_const(entry, i32, 2u);
    out_of_range_shift_count = append_const(entry, i32, 32u);
    append_branch(entry, header->id);
    phi_operands[0] = zero;
    phi_operands[1] = RCC_IR_VALUE_NONE;
    phi_predecessors[0] = entry->id;
    phi_predecessors[1] = body->id;
    phi = rcc_ir_append(header, RCC_IR_PHI, i32, phi_operands, 2u,
                        phi_predecessors, 2u);
    assert(phi != NULL);
    compare_operands[0] = phi->result;
    compare_operands[1] = function->parameters[2];
    compare = rcc_ir_append(header, RCC_IR_ICMP, i1,
                            compare_operands, 2u, NULL, 0u);
    assert(compare != NULL);
    rcc_ir_set_predicate(compare, RCC_IR_ICMP_SLT);
    condition[0] = compare->result;
    branch_targets[0] = body->id;
    branch_targets[1] = exit->id;
    assert(rcc_ir_append(header, RCC_IR_COND_BRANCH,
                         rcc_ir_type_void(), condition, 1u,
                         branch_targets, 2u) != NULL);

    invariant = append_binary(body, RCC_IR_ADD, i32,
                              function->parameters[0],
                              function->parameters[1]);
    unsafe_operands[0] = function->parameters[0];
    unsafe_operands[1] = function->parameters[1];
    unsafe_division = rcc_ir_append(
        body, RCC_IR_SDIV, i32, unsafe_operands, 2u, NULL, 0u);
    assert(unsafe_division != NULL);
    unsafe_shift = rcc_ir_append(
        body, RCC_IR_SHL, i32, unsafe_operands, 2u, NULL, 0u);
    assert(unsafe_shift != NULL);
    trunc_operand[0] = function->parameters[3];
    unsafe_float_trunc = rcc_ir_append(
        body, RCC_IR_FPTRUNC, rcc_ir_type_float(32u),
        trunc_operand, 1u, NULL, 0u);
    assert(unsafe_float_trunc != NULL);
    conversion_operand[0] = unsafe_float_trunc->result;
    unsafe_float_to_int = rcc_ir_append(
        body, RCC_IR_FPTOSI, i32, conversion_operand, 1u, NULL, 0u);
    assert(unsafe_float_to_int != NULL);
    safe_operands[0] = function->parameters[0];
    safe_operands[1] = safe_divisor;
    safe_division = rcc_ir_append(
        body, RCC_IR_SDIV, i32, safe_operands, 2u, NULL, 0u);
    assert(safe_division != NULL);
    safe_operands[1] = safe_shift_count;
    safe_shift = rcc_ir_append(
        body, RCC_IR_LSHR, i32, safe_operands, 2u, NULL, 0u);
    assert(safe_shift != NULL);
    safe_left_shift = rcc_ir_append(
        body, RCC_IR_SHL, i32, safe_operands, 2u, NULL, 0u);
    assert(safe_left_shift != NULL);
    safe_operands[1] = out_of_range_shift_count;
    out_of_range_left_shift = rcc_ir_append(
        body, RCC_IR_SHL, i32, safe_operands, 2u, NULL, 0u);
    assert(out_of_range_left_shift != NULL);
    next = append_binary(body, RCC_IR_ADD, i32,
                         phi->result, invariant);
    next = append_binary(body, RCC_IR_ADD, i32,
                         next, safe_division->result);
    next = append_binary(body, RCC_IR_ADD, i32,
                         next, safe_shift->result);
    next = append_binary(body, RCC_IR_ADD, i32,
                         next, safe_left_shift->result);
    next = append_binary(body, RCC_IR_ADD, i32,
                         next, out_of_range_left_shift->result);
    next = append_binary(body, RCC_IR_ADD, i32,
                         next, unsafe_division->result);
    next = append_binary(body, RCC_IR_ADD, i32,
                         next, unsafe_shift->result);
    next = append_binary(body, RCC_IR_ADD, i32,
                         next, unsafe_float_to_int->result);
    append_branch(body, header->id);
    phi->operands[1] = next;
    append_return(exit, phi->result);

    assert(rcc_ir_optimize_function(function, 2u, &stats,
                                    error, sizeof(error)));
    assert(error[0] == '\0');
    assert(stats.hoisted_instructions == 4u);
    {
        RccIrInstruction* entry_instruction;
        size_t entry_adds = 0u;
        for (entry_instruction = entry->first; entry_instruction;
             entry_instruction = entry_instruction->next) {
            if (entry_instruction->opcode == RCC_IR_ADD) ++entry_adds;
        }
        assert(entry_adds == 1u);
    }
    assert(safe_division->block == entry);
    assert(safe_shift->block == entry);
    assert(safe_left_shift->block == entry);
    assert(unsafe_division->block == body);
    assert(unsafe_shift->block == body);
    assert(unsafe_float_trunc->block == body);
    assert(unsafe_float_to_int->block == body);
    assert(out_of_range_left_shift->block == body);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static RccIrModule* build_loop_licm_local_load_fixture(
    RccIrFunction** function_out, RccIrInstruction** load_out,
    bool initialize, bool volatile_load, bool write_in_loop,
    bool escape_address, uint64_t allocation_size)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType i1 = rcc_ir_type_integer(1u);
    RccIrType parameters[] = {i32};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "loop_licm_local_load", i32, parameters, 1u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrBlock* header = rcc_ir_block_add(function, "header");
    RccIrBlock* body = rcc_ir_block_add(function, "body");
    RccIrBlock* exit = rcc_ir_block_add(function, "exit");
    RccIrValue address = append_alloca(entry, allocation_size);
    RccIrValue zero = append_const(entry, i32, 0u);
    RccIrValue one = append_const(entry, i32, 1u);
    RccIrValue initial = append_const(entry, i32, 7u);
    RccIrValue index_inputs[] = {zero, RCC_IR_VALUE_NONE};
    RccIrValue total_inputs[] = {zero, RCC_IR_VALUE_NONE};
    RccIrBlockId phi_predecessors[] = {entry->id, body->id};
    RccIrValue compare_operands[2];
    RccIrValue condition[1];
    RccIrBlockId branch_targets[] = {body->id, exit->id};
    RccIrInstruction* allocation;
    RccIrInstruction* index_phi;
    RccIrInstruction* total_phi;
    RccIrInstruction* compare;
    RccIrInstruction* load;
    RccIrValue total_next;
    RccIrValue index_next;

    allocation = entry->first;
    while (allocation && allocation->result != address) {
        allocation = allocation->next;
    }
    assert(allocation != NULL);
    allocation->source_declaration = function;
    if (initialize) append_store(entry, initial, address);
    append_branch(entry, header->id);
    index_phi = rcc_ir_append(header, RCC_IR_PHI, i32, index_inputs, 2u,
                              phi_predecessors, 2u);
    total_phi = rcc_ir_append(header, RCC_IR_PHI, i32, total_inputs, 2u,
                              phi_predecessors, 2u);
    assert(index_phi != NULL && total_phi != NULL);
    compare_operands[0] = index_phi->result;
    compare_operands[1] = function->parameters[0];
    compare = rcc_ir_append(header, RCC_IR_ICMP, i1,
                            compare_operands, 2u, NULL, 0u);
    assert(compare != NULL);
    rcc_ir_set_predicate(compare, RCC_IR_ICMP_SLT);
    condition[0] = compare->result;
    assert(rcc_ir_append(header, RCC_IR_COND_BRANCH, rcc_ir_type_void(),
                         condition, 1u, branch_targets, 2u) != NULL);

    load = rcc_ir_append(body, RCC_IR_LOAD, i32, &address, 1u, NULL, 0u);
    assert(load != NULL);
    load->volatile_access = volatile_load;
    total_next = append_binary(body, RCC_IR_ADD, i32,
                               total_phi->result, load->result);
    if (write_in_loop) append_store(body, index_phi->result, address);
    if (escape_address) {
        RccIrInstruction* call = rcc_ir_append(
            body, RCC_IR_CALL, rcc_ir_type_void(), &address, 1u,
            NULL, 0u);
        assert(call != NULL);
        rcc_ir_set_callee(call, "unknown_local_mutator");
    }
    index_next = append_binary(body, RCC_IR_ADD, i32,
                               index_phi->result, one);
    append_branch(body, header->id);
    index_phi->operands[1] = index_next;
    total_phi->operands[1] = total_next;
    append_return(exit, total_phi->result);
    *function_out = function;
    *load_out = load;
    return module;
}

static void verify_loop_invariant_initialized_local_load(void)
{
    for (unsigned mode = 0u; mode < 6u; ++mode) {
        RccIrModule* module;
        RccIrFunction* function;
        RccIrInstruction* load;
        RccIrOptimizationStats stats;
        char error[256];
        bool should_hoist = mode == 0u;
        module = build_loop_licm_local_load_fixture(
            &function, &load, mode != 1u, mode == 2u,
            mode == 3u, mode == 4u,
            mode == 5u ? 2u : sizeof(uint32_t));
        assert(rcc_ir_optimize_function_preserving_source_declarations(
            function, 2u, &stats, error, sizeof(error)));
        assert(error[0] == '\0');
        assert(stats.hoisted_instructions == (should_hoist ? 1u : 0u));
        if (should_hoist) {
            /* Simplification may fold the hoisted load to its dominating
             * store value and detach the now-dead instruction. */
            const RccIrBlock* load_block = find_opcode_block(
                function, RCC_IR_LOAD);
            assert(load_block == NULL ||
                   load_block == function->first_block);
        } else {
            assert(find_opcode_block(function, RCC_IR_LOAD) ==
                   function->first_block->next->next);
        }
        assert(rcc_ir_verify_function(function, error, sizeof(error)));
        rcc_ir_module_destroy(module);
    }
}

static RccIrModule* build_loop_licm_fixed_point_fixture(
    RccIrFunction** function_out, RccIrBlock** entry_out,
    RccIrBlock** body_out, RccIrInstruction** candidate_out)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType i1 = rcc_ir_type_integer(1u);
    RccIrType parameters[] = {i32, i32, i32, i1};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "loop_licm_fixed_point", i32, parameters, 4u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrBlock* header = rcc_ir_block_add(function, "header");
    RccIrBlock* body = rcc_ir_block_add(function, "body");
    RccIrBlock* exit = rcc_ir_block_add(function, "exit");
    RccIrValue zero = append_const(entry, i32, 0u);
    RccIrValue index_inputs[] = {zero, RCC_IR_VALUE_NONE};
    RccIrValue invariant_inputs[] = {
        function->parameters[0], function->parameters[0],
    };
    RccIrBlockId header_inputs[] = {entry->id, body->id};
    RccIrValue compare_operands[2];
    RccIrValue condition[1];
    RccIrValue candidate_operands[2];
    RccIrBlockId header_targets[] = {body->id, exit->id};
    RccIrInstruction* index_phi;
    RccIrInstruction* invariant_phi;
    RccIrInstruction* compare;
    RccIrInstruction* candidate;
    RccIrValue next_index;
    RccIrValue exit_values[2];
    RccIrBlockId exit_sources[] = {header->id, body->id};
    RccIrInstruction* exit_phi;

    append_branch(entry, header->id);
    index_phi = rcc_ir_append(header, RCC_IR_PHI, i32,
                              index_inputs, 2u, header_inputs, 2u);
    invariant_phi = rcc_ir_append(header, RCC_IR_PHI, i32,
                                  invariant_inputs, 2u, header_inputs, 2u);
    assert(index_phi != NULL && invariant_phi != NULL);
    compare_operands[0] = index_phi->result;
    compare_operands[1] = function->parameters[2];
    compare = rcc_ir_append(header, RCC_IR_ICMP, i1,
                            compare_operands, 2u, NULL, 0u);
    assert(compare != NULL);
    rcc_ir_set_predicate(compare, RCC_IR_ICMP_SLT);
    condition[0] = compare->result;
    assert(rcc_ir_append(header, RCC_IR_COND_BRANCH, rcc_ir_type_void(),
                         condition, 1u, header_targets, 2u) != NULL);

    candidate_operands[0] = invariant_phi->result;
    candidate_operands[1] = function->parameters[1];
    candidate = rcc_ir_append(body, RCC_IR_ADD, i32,
                              candidate_operands, 2u, NULL, 0u);
    assert(candidate != NULL);
    next_index = append_binary(body, RCC_IR_ADD, i32, index_phi->result,
                               append_const(body, i32, 1u));
    assert(rcc_ir_append(body, RCC_IR_COND_BRANCH, rcc_ir_type_void(),
                         &function->parameters[3], 1u,
                         (RccIrBlockId[]){exit->id, header->id}, 2u) != NULL);
    index_phi->operands[1] = next_index;
    exit_values[0] = function->parameters[0];
    exit_values[1] = candidate->result;
    exit_phi = rcc_ir_append(exit, RCC_IR_PHI, i32, exit_values, 2u,
                             exit_sources, 2u);
    assert(exit_phi != NULL);
    append_return(exit, exit_phi->result);

    *function_out = function;
    *entry_out = entry;
    *body_out = body;
    *candidate_out = candidate;
    return module;
}

static void verify_o3_repeats_licm_after_simplification(void)
{
    RccIrModule* module;
    RccIrFunction* function;
    RccIrBlock* entry;
    RccIrBlock* body;
    RccIrInstruction* candidate;
    RccIrOptimizationStats stats;
    char error[256];

    module = build_loop_licm_fixed_point_fixture(
        &function, &entry, &body, &candidate);
    assert(rcc_ir_optimize_function(function, 2u, &stats,
                                    error, sizeof(error)));
    assert(error[0] == '\0');
    assert(stats.hoisted_instructions == 0u);
    assert(candidate->block == body);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);

    module = build_loop_licm_fixed_point_fixture(
        &function, &entry, &body, &candidate);
    assert(rcc_ir_optimize_function(function, 3u, &stats,
                                    error, sizeof(error)));
    assert(error[0] == '\0');
    assert(stats.hoisted_instructions == 1u);
    assert(candidate->block == entry);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_loop_invariant_code_motion_with_multiple_entries(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType i1 = rcc_ir_type_integer(1u);
    RccIrType parameters[] = {i32, i32, i1, i1};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "loop_licm_multiple_entries", i32, parameters, 4u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrBlock* alternate = rcc_ir_block_add(function, "alternate");
    RccIrBlock* header = rcc_ir_block_add(function, "header");
    RccIrBlock* body = rcc_ir_block_add(function, "body");
    RccIrBlock* exit = rcc_ir_block_add(function, "exit");
    RccIrValue initial = append_const(entry, i32, 0u);
    RccIrValue incoming[] = {initial, RCC_IR_VALUE_NONE};
    RccIrBlockId incoming_blocks[] = {header->id, body->id};
    RccIrInstruction* invariant;
    RccIrInstruction* result_phi;
    RccIrOptimizationStats stats;
    char error[256];

    append_cond_branch(entry, function->parameters[2], header->id,
                       alternate->id);
    append_branch(alternate, header->id);
    append_cond_branch(header, function->parameters[3], body->id, exit->id);
    invariant = rcc_ir_append(
        body, RCC_IR_ADD, i32, function->parameters, 2u, NULL, 0u);
    assert(invariant != NULL);
    append_cond_branch(body, function->parameters[2], header->id, exit->id);
    incoming[1] = invariant->result;
    result_phi = rcc_ir_append(exit, RCC_IR_PHI, i32, incoming, 2u,
                               incoming_blocks, 2u);
    assert(result_phi != NULL);
    append_return(exit, result_phi->result);

    assert(rcc_ir_optimize_function(function, 2u, &stats,
                                    error, sizeof(error)));
    assert(error[0] == '\0');
    assert(stats.hoisted_instructions == 1u);
    assert(function->block_count == 6u);
    assert(function->last_block != NULL &&
           strcmp(function->last_block->name, "licm.preheader") == 0);
    assert(invariant->block == function->last_block);
    assert(function->last_block->last->opcode == RCC_IR_BRANCH &&
           function->last_block->last->targets[0] == header->id);
    assert(entry->last->targets[0] == function->last_block->id);
    assert(alternate->last->targets[0] == function->last_block->id);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

static void verify_loop_invariant_code_motion_preserves_entry_phi_values(void)
{
    RccIrType i32 = rcc_ir_type_integer(32u);
    RccIrType i1 = rcc_ir_type_integer(1u);
    RccIrType parameters[] = {i32, i32, i1, i1, i1};
    RccIrModule* module = rcc_ir_module_create();
    RccIrFunction* function = rcc_ir_function_add(
        module, "loop_licm_header_phi", i32, parameters, 5u);
    RccIrBlock* entry = rcc_ir_block_add(function, "entry");
    RccIrBlock* alternate = rcc_ir_block_add(function, "alternate");
    RccIrBlock* header = rcc_ir_block_add(function, "header");
    RccIrBlock* body = rcc_ir_block_add(function, "body");
    RccIrBlock* exit = rcc_ir_block_add(function, "exit");
    RccIrValue initial = append_const(entry, i32, 0u);
    RccIrValue alternate_initial = append_const(alternate, i32, 7u);
    RccIrValue header_inputs[] = {
        initial, alternate_initial, RCC_IR_VALUE_NONE,
    };
    RccIrBlockId header_sources[] = {entry->id, alternate->id, body->id};
    RccIrInstruction* header_phi;
    RccIrInstruction* invariant;
    RccIrValue increment;
    RccIrInstruction* exit_phi;
    RccIrOptimizationStats stats;
    char error[256];

    append_cond_branch(entry, function->parameters[2], header->id,
                       alternate->id);
    append_branch(alternate, header->id);
    header_phi = rcc_ir_append(header, RCC_IR_PHI, i32, header_inputs, 3u,
                               header_sources, 3u);
    assert(header_phi != NULL);
    append_cond_branch(header, function->parameters[3], body->id, exit->id);
    invariant = rcc_ir_append(
        body, RCC_IR_ADD, i32, function->parameters, 2u, NULL, 0u);
    increment = append_binary(body, RCC_IR_ADD, i32, header_phi->result,
                              append_const(body, i32, 1u));
    append_cond_branch(body, function->parameters[4], header->id, exit->id);
    header_phi->operands[2] = increment;
    {
        RccIrValue exit_values[] = {header_phi->result, invariant->result};
        RccIrBlockId exit_sources[] = {header->id, body->id};
        exit_phi = rcc_ir_append(exit, RCC_IR_PHI, i32, exit_values, 2u,
                                 exit_sources, 2u);
    }
    assert(exit_phi != NULL);
    append_return(exit, exit_phi->result);

    assert(rcc_ir_optimize_function(function, 2u, &stats,
                                    error, sizeof(error)));
    assert(error[0] == '\0');
    assert(stats.hoisted_instructions == 1u);
    assert(function->block_count == 6u);
    assert(function->last_block != NULL &&
           strcmp(function->last_block->name, "licm.preheader") == 0);
    assert(invariant->block == function->last_block);
    assert(function->last_block->first->opcode == RCC_IR_PHI);
    assert(function->last_block->first->target_count == 2u);
    assert(function->last_block->first->targets[0] == entry->id &&
           function->last_block->first->targets[1] == alternate->id);
    assert(entry->last->targets[0] == function->last_block->id);
    assert(alternate->last->targets[0] == function->last_block->id);
    assert(header_phi->target_count == 2u);
    assert(header_phi->targets[0] == function->last_block->id &&
           header_phi->targets[1] == body->id);
    assert(rcc_ir_verify_function(function, error, sizeof(error)));
    rcc_ir_module_destroy(module);
}

int main(void)
{
    g_opts.cxx_mode = false;
    verify_c_effective_alias_compatibility();
    verify_dominator_memory_facts_reach_single_predecessor();
    verify_dominator_memory_facts_at_join();
    verify_join_load_uses_memory_phi();
    verify_join_load_uses_copy_memory_phi();
    verify_indirect_restrict_pointer_update_keeps_origin();
    verify_joined_indirect_restrict_pointer_origin();
    verify_unknown_size_realloc_preserves_defined_prefix();
    verify_character_representation_load_from_allocated_storage();
    verify_partial_memcpy_character_representation();
    verify_unknown_size_memcpy_preserves_other_objects();
    verify_unknown_size_copy_invalidates_destination();
    verify_character_write_invalidates_overlapping_typed_load();
    verify_optimization_level_pipeline();
    verify_debug_local_promotion_policy();
    verify_diamond_promotion();
    verify_loop_promotion();
    verify_escape_is_not_promoted();
    verify_integer_simplification();
    verify_self_compare_simplification();
    verify_self_binary_simplification();
    verify_modulo_one_simplification();
    verify_signed_power_of_two_reduction();
    verify_unsigned_power_of_two_reduction();
    verify_constant_branch_pruning();
    verify_equal_branch_target_simplification();
    verify_constant_phi_and_select_folding();
    verify_trivial_phi_simplification();
    verify_trivial_select_simplification();
    verify_constant_condition_select_simplification();
    verify_undefined_folds_are_preserved();
    verify_integer_identities();
    verify_block_local_cse();
    verify_store_to_load_forwarding_after_write();
    verify_dead_store_elimination();
    verify_dead_store_elimination_preserves_forwarded_read();
    verify_dead_store_elimination_preserves_indirect_read();
    verify_dead_store_elimination_preserves_volatile_read();
    verify_dead_store_elimination_preserves_unknown_write();
    verify_dead_store_elimination_preserves_call_observation();
    verify_dead_store_elimination_requires_matching_value_type();
    verify_block_local_load_cse();
    verify_volatile_access_survives_mem2reg();
    verify_dominator_scoped_gvn();
    verify_sibling_values_are_not_commoned();
    verify_loop_invariant_code_motion();
    verify_loop_invariant_initialized_local_load();
    verify_o3_repeats_licm_after_simplification();
    verify_loop_invariant_code_motion_with_multiple_entries();
    verify_loop_invariant_code_motion_preserves_entry_phi_values();
    puts("Typed SSA mem2reg and simplification tests passed");
    return 0;
}
