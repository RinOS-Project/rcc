/*
 * RCC - Target-independent typed SSA optimization passes
 */

#include "rcc.h"
#include "ir_pass.h"
#include "ast.h"

#include <stdarg.h>

typedef struct {
    RccIrValue object;
    const Decl* restrict_origin;
    uint64_t byte_offset;
    unsigned char state;
    bool valid;
    bool byte_offset_known;
    bool restrict_origin_is_restrict;
} RccIrCseMemoryLocation;

typedef struct {
    RccIrValue object;
    RccIrValue value;
    const Type* access_type;
    uint64_t byte_offset;
    uint64_t byte_count;
    uint64_t value_byte_offset;
} RccIrCseMemoryValueFact;

typedef struct {
    RccIrValue address;
    RccIrValue value;
    RccIrInstruction* instruction;
    const Type* access_type;
    uint64_t byte_count;
    uint64_t value_byte_offset;
    bool has_value;
    bool is_copy;
} RccIrCseStoreFactSnapshotEntry;

typedef struct {
    RccIrCseStoreFactSnapshotEntry* stores;
    size_t store_count;
    RccIrCseMemoryValueFact* memory_values;
    size_t memory_value_count;
    bool restrict_aliasing_valid;
} RccIrCseStoreFactSnapshot;

typedef struct {
    RccIrInstruction* allocation;
    RccIrInstruction* initial_store;
    RccIrValue address;
    RccIrType type;
} RccIrPromotedVariable;

typedef struct {
    RccIrFunction* function;
    RccIrBlock** blocks;
    size_t block_count;
    RccIrPromotedVariable* variables;
    size_t variable_count;
    size_t original_value_count;
    size_t* address_variables;
    bool* dominator_children;
    RccIrInstruction** phis;
    RccIrValue* current_values;
    RccIrValue* replacements;
    size_t replacement_count;
    RccIrMem2RegStats* stats;
    bool failed;
} RccIrRenameContext;

static bool ir_pass_error(char* error, size_t error_size,
                          const char* format, ...) {
    va_list arguments;
    if (error && error_size != 0u) {
        va_start(arguments, format);
        vsnprintf(error, error_size, format, arguments);
        va_end(arguments);
    }
    return false;
}

static bool ir_pass_c_declared_scalar_object(const Type* type) {
    if (!type || type->is_atomic || type->is_complex) return false;
    switch (type->kind) {
        case TYPE_BOOL:
        case TYPE_CHAR:
        case TYPE_SHORT:
        case TYPE_INT:
        case TYPE_LONG:
        case TYPE_LLONG:
        case TYPE_FLOAT:
        case TYPE_DOUBLE:
        case TYPE_PTR:
        case TYPE_ENUM:
            return true;
        default:
            return false;
    }
}

static bool ir_pass_checked_square(size_t count, size_t item_size) {
    if (count != 0u && count > SIZE_MAX / count) return false;
    return count * count <= SIZE_MAX / item_size;
}

static RccIrValue ir_pass_resolve(const RccIrValue* replacements,
                                  size_t replacement_count,
                                  RccIrValue value) {
    size_t steps = 0u;
    while (value != RCC_IR_VALUE_NONE && value < replacement_count &&
           replacements[value] != RCC_IR_VALUE_NONE &&
           replacements[value] != value) {
        value = replacements[value];
        if (++steps > replacement_count) return RCC_IR_VALUE_NONE;
    }
    return value;
}

static void ir_pass_unlink_instruction(RccIrInstruction* instruction) {
    RccIrBlock* block;
    if (!instruction || !instruction->block) return;
    block = instruction->block;
    if (instruction->previous) {
        instruction->previous->next = instruction->next;
    } else {
        block->first = instruction->next;
    }
    if (instruction->next) {
        instruction->next->previous = instruction->previous;
    } else {
        block->last = instruction->previous;
    }
    rcc_free(instruction->operands);
    rcc_free(instruction->targets);
    rcc_free(instruction->sysv_memory_arguments);
    rcc_free(instruction->callee);
    rcc_free(instruction);
}

static bool ir_pass_collect_blocks(RccIrFunction* function,
                                   RccIrBlock*** blocks_out,
                                   char* error, size_t error_size) {
    RccIrBlock** blocks;
    RccIrBlock* block;
    size_t index = 0u;
    if (!function || function->block_count == 0u) {
        return ir_pass_error(error, error_size,
                             "mem2reg requires a non-empty function");
    }
    blocks = rcc_alloc(function->block_count * sizeof(*blocks));
    for (block = function->first_block; block; block = block->next) {
        if (index >= function->block_count || block->id != index) {
            rcc_free(blocks);
            return ir_pass_error(error, error_size,
                                 "mem2reg requires canonical block IDs");
        }
        blocks[index++] = block;
    }
    if (index != function->block_count) {
        rcc_free(blocks);
        return ir_pass_error(error, error_size,
                             "mem2reg block table is inconsistent");
    }
    *blocks_out = blocks;
    return true;
}

static bool ir_pass_build_cfg(RccIrBlock** blocks, size_t block_count,
                              bool** predecessors_out,
                              char* error, size_t error_size) {
    bool* predecessors;
    size_t source;
    if (!ir_pass_checked_square(block_count, sizeof(bool))) {
        return ir_pass_error(error, error_size,
                             "mem2reg CFG is too large");
    }
    predecessors = rcc_alloc(block_count * block_count *
                             sizeof(*predecessors));
    for (source = 0u; source < block_count; ++source) {
        RccIrInstruction* terminator = blocks[source]->last;
        size_t target_index;
        if (!terminator) {
            rcc_free(predecessors);
            return ir_pass_error(error, error_size,
                                 "mem2reg found an unterminated block");
        }
        for (target_index = 0u; target_index < terminator->target_count;
             ++target_index) {
            RccIrBlockId target = terminator->targets[target_index];
            if (target >= block_count) {
                rcc_free(predecessors);
                return ir_pass_error(error, error_size,
                                     "mem2reg found an invalid CFG edge");
            }
            predecessors[(size_t)target * block_count + source] = true;
        }
    }
    *predecessors_out = predecessors;
    return true;
}

static bool ir_pass_compute_dominators(const bool* predecessors,
                                       size_t block_count,
                                       bool** dominators_out,
                                       size_t** immediate_out,
                                       bool** children_out,
                                       char* error, size_t error_size) {
    bool* dominators;
    bool* next;
    size_t* immediate;
    bool* children;
    bool changed = true;
    size_t block;
    if (!ir_pass_checked_square(block_count, sizeof(*dominators))) {
        return ir_pass_error(error, error_size,
                             "mem2reg dominator table is too large");
    }
    dominators = rcc_alloc(block_count * block_count *
                           sizeof(*dominators));
    next = rcc_alloc(block_count * sizeof(*next));
    immediate = rcc_alloc(block_count * sizeof(*immediate));
    children = rcc_alloc(block_count * block_count * sizeof(*children));
    dominators[0] = true;
    for (block = 1u; block < block_count; ++block) {
        size_t candidate;
        for (candidate = 0u; candidate < block_count; ++candidate) {
            dominators[block * block_count + candidate] = true;
        }
    }
    while (changed) {
        changed = false;
        for (block = 1u; block < block_count; ++block) {
            bool have_predecessor = false;
            size_t predecessor;
            size_t candidate;
            for (candidate = 0u; candidate < block_count; ++candidate) {
                next[candidate] = true;
            }
            for (predecessor = 0u; predecessor < block_count;
                 ++predecessor) {
                if (!predecessors[block * block_count + predecessor]) {
                    continue;
                }
                if (!have_predecessor) {
                    memcpy(next,
                           &dominators[predecessor * block_count],
                           block_count * sizeof(*next));
                    have_predecessor = true;
                } else {
                    for (candidate = 0u; candidate < block_count;
                         ++candidate) {
                        next[candidate] = next[candidate] &&
                            dominators[predecessor * block_count +
                                       candidate];
                    }
                }
            }
            if (!have_predecessor) {
                rcc_free(dominators);
                rcc_free(next);
                rcc_free(immediate);
                rcc_free(children);
                return ir_pass_error(error, error_size,
                                     "mem2reg found an unreachable block");
            }
            next[block] = true;
            for (candidate = 0u; candidate < block_count; ++candidate) {
                size_t offset = block * block_count + candidate;
                if (dominators[offset] != next[candidate]) {
                    dominators[offset] = next[candidate];
                    changed = true;
                }
            }
        }
    }
    immediate[0] = SIZE_MAX;
    for (block = 1u; block < block_count; ++block) {
        size_t candidate;
        size_t selected = SIZE_MAX;
        for (candidate = 0u; candidate < block_count; ++candidate) {
            size_t other;
            bool closest = true;
            if (candidate == block ||
                !dominators[block * block_count + candidate]) {
                continue;
            }
            for (other = 0u; other < block_count; ++other) {
                if (other == block || other == candidate ||
                    !dominators[block * block_count + other]) {
                    continue;
                }
                if (!dominators[candidate * block_count + other]) {
                    closest = false;
                    break;
                }
            }
            if (closest) {
                selected = candidate;
                break;
            }
        }
        if (selected == SIZE_MAX) {
            rcc_free(dominators);
            rcc_free(next);
            rcc_free(immediate);
            rcc_free(children);
            return ir_pass_error(error, error_size,
                                 "mem2reg could not form a dominator tree");
        }
        immediate[block] = selected;
        children[selected * block_count + block] = true;
    }
    rcc_free(next);
    *dominators_out = dominators;
    *immediate_out = immediate;
    *children_out = children;
    return true;
}

static bool ir_pass_value_type(const RccIrFunction* function,
                               RccIrValue value, RccIrType* type) {
    if (!function || value >= function->value_count || !type) return false;
    *type = function->value_types[value];
    return true;
}

static bool ir_pass_find_variable_type(
    RccIrFunction* function, RccIrInstruction* allocation,
    RccIrPromotedVariable* variable) {
    RccIrBlock* block;
    bool have_type = false;
    bool found_first_use = false;
    if (!function || !allocation || !variable) return false;
    variable->allocation = allocation;
    variable->address = allocation->result;
    for (block = function->first_block; block; block = block->next) {
        RccIrInstruction* instruction;
        for (instruction = block->first; instruction;
             instruction = instruction->next) {
            size_t operand_index;
            for (operand_index = 0u;
                 operand_index < instruction->operand_count;
                 ++operand_index) {
                RccIrType use_type;
                if (instruction->operands[operand_index] !=
                    variable->address) {
                    continue;
                }
                if (instruction->opcode == RCC_IR_LOAD &&
                    operand_index == 0u &&
                    !instruction->volatile_access) {
                    use_type = instruction->type;
                } else if (instruction->opcode == RCC_IR_STORE &&
                           operand_index == 1u &&
                           !instruction->volatile_access &&
                           ir_pass_value_type(function,
                                              instruction->operands[0],
                                              &use_type)) {
                } else {
                    return false;
                }
                if (!found_first_use) {
                    if (block != function->first_block ||
                        instruction->opcode != RCC_IR_STORE ||
                        operand_index != 1u) {
                        return false;
                    }
                    found_first_use = true;
                    variable->initial_store = instruction;
                }
                if (!have_type) {
                    variable->type = use_type;
                    have_type = true;
                } else if (!rcc_ir_type_equal(variable->type, use_type)) {
                    return false;
                }
            }
        }
    }
    return have_type && variable->initial_store != NULL;
}

static bool ir_pass_source_const_value_has_dwarf_representation(
    const void* source_declaration) {
    const Decl* declaration = (const Decl*)source_declaration;
    const Type* type;
    if (!declaration || declaration->kind != DECL_VAR ||
        declaration->var_is_global || declaration->var_is_static_local ||
        declaration->var_is_thread_local || !declaration->type ||
        !declaration->type->is_const || declaration->type->is_volatile ||
        declaration->type->is_atomic || declaration->type->is_reference ||
        !declaration->var_debug_const_value_valid) {
        return false;
    }
    type = declaration->type;
    return (type->kind >= TYPE_BOOL && type->kind <= TYPE_LLONG) ||
           type->kind == TYPE_ENUM || type->kind == TYPE_FLOAT ||
           type->kind == TYPE_DOUBLE;
}

static bool ir_pass_collect_variables(
    RccIrFunction* function, RccIrPromotedVariable** variables_out,
    size_t* variable_count_out, size_t** address_variables_out,
    bool preserve_source_declarations) {
    RccIrPromotedVariable* variables;
    size_t* address_variables;
    size_t count = 0u;
    RccIrInstruction* instruction;
    size_t index;
    if (function->value_count == 0u) {
        *variables_out = NULL;
        *variable_count_out = 0u;
        *address_variables_out = NULL;
        return true;
    }
    variables = rcc_alloc(function->value_count * sizeof(*variables));
    address_variables = rcc_alloc(function->value_count *
                                  sizeof(*address_variables));
    for (index = 0u; index < function->value_count; ++index) {
        address_variables[index] = SIZE_MAX;
    }
    for (instruction = function->first_block->first; instruction;
         instruction = instruction->next) {
        RccIrPromotedVariable variable;
        if (instruction->opcode != RCC_IR_ALLOCA) continue;
        if (preserve_source_declarations &&
            instruction->source_declaration &&
            !ir_pass_source_const_value_has_dwarf_representation(
                instruction->source_declaration)) continue;
        memset(&variable, 0, sizeof(variable));
        if (!ir_pass_find_variable_type(function, instruction, &variable)) {
            continue;
        }
        variables[count] = variable;
        address_variables[variable.address] = count;
        ++count;
    }
    *variables_out = variables;
    *variable_count_out = count;
    *address_variables_out = address_variables;
    return true;
}

static RccIrInstruction* ir_pass_insert_phi(
    RccIrBlock* block, RccIrType type, const bool* predecessors,
    size_t block_count) {
    RccIrValue* operands;
    RccIrBlockId* targets;
    RccIrInstruction* phi;
    RccIrInstruction* insertion;
    size_t count = 0u;
    size_t predecessor;
    for (predecessor = 0u; predecessor < block_count; ++predecessor) {
        if (predecessors[(size_t)block->id * block_count + predecessor]) {
            ++count;
        }
    }
    if (count == 0u) return NULL;
    operands = rcc_alloc(count * sizeof(*operands));
    targets = rcc_alloc(count * sizeof(*targets));
    count = 0u;
    for (predecessor = 0u; predecessor < block_count; ++predecessor) {
        if (predecessors[(size_t)block->id * block_count + predecessor]) {
            operands[count] = RCC_IR_VALUE_NONE;
            targets[count] = (RccIrBlockId)predecessor;
            ++count;
        }
    }
    phi = rcc_ir_append(block, RCC_IR_PHI, type, operands, count,
                        targets, count);
    rcc_free(operands);
    rcc_free(targets);
    if (!phi) return NULL;
    if (phi->previous) {
        phi->previous->next = NULL;
        block->last = phi->previous;
    } else {
        block->first = NULL;
        block->last = NULL;
    }
    insertion = block->first;
    while (insertion && insertion->opcode == RCC_IR_PHI) {
        insertion = insertion->next;
    }
    if (!insertion) {
        phi->previous = block->last;
        phi->next = NULL;
        if (block->last) block->last->next = phi;
        else block->first = phi;
        block->last = phi;
    } else {
        phi->previous = insertion->previous;
        phi->next = insertion;
        if (insertion->previous) insertion->previous->next = phi;
        else block->first = phi;
        insertion->previous = phi;
    }
    return phi;
}

static bool ir_pass_place_phis(
    RccIrFunction* function, RccIrBlock** blocks,
    RccIrPromotedVariable* variables,
    size_t variable_count, const bool* predecessors,
    const size_t* immediate, RccIrInstruction*** phis_out,
    RccIrMem2RegStats* stats, char* error, size_t error_size) {
    size_t block_count = function->block_count;
    bool* frontier;
    bool* definitions;
    bool* queued;
    size_t* queue;
    RccIrInstruction** phis;
    size_t block;
    size_t variable;
    if (!ir_pass_checked_square(block_count, sizeof(*frontier)) ||
        variable_count > SIZE_MAX / block_count) {
        return ir_pass_error(error, error_size,
                             "mem2reg phi tables are too large");
    }
    frontier = rcc_alloc(block_count * block_count * sizeof(*frontier));
    definitions = rcc_alloc(variable_count * block_count *
                            sizeof(*definitions));
    queued = rcc_alloc(block_count * sizeof(*queued));
    queue = rcc_alloc(block_count * sizeof(*queue));
    phis = rcc_alloc(variable_count * block_count * sizeof(*phis));
    for (block = 1u; block < block_count; ++block) {
        size_t predecessor_count = 0u;
        size_t predecessor;
        for (predecessor = 0u; predecessor < block_count; ++predecessor) {
            if (predecessors[block * block_count + predecessor]) {
                ++predecessor_count;
            }
        }
        if (predecessor_count < 2u) continue;
        for (predecessor = 0u; predecessor < block_count; ++predecessor) {
            size_t runner;
            if (!predecessors[block * block_count + predecessor]) continue;
            runner = predecessor;
            while (runner != immediate[block]) {
                if (runner == SIZE_MAX) break;
                frontier[runner * block_count + block] = true;
                runner = immediate[runner];
            }
        }
    }
    for (block = 0u; block < block_count; ++block) {
        RccIrInstruction* instruction;
        for (instruction = blocks[block]->first; instruction;
             instruction = instruction->next) {
            if (instruction->opcode == RCC_IR_STORE &&
                instruction->operand_count == 2u &&
                instruction->operands[1] < function->value_count) {
                for (variable = 0u; variable < variable_count; ++variable) {
                    if (variables[variable].address ==
                        instruction->operands[1]) {
                        definitions[variable * block_count + block] = true;
                        break;
                    }
                }
            }
        }
    }
    for (variable = 0u; variable < variable_count; ++variable) {
        size_t head = 0u;
        size_t tail = 0u;
        memset(queued, 0, block_count * sizeof(*queued));
        for (block = 0u; block < block_count; ++block) {
            if (definitions[variable * block_count + block]) {
                queue[tail++] = block;
                queued[block] = true;
            }
        }
        while (head < tail) {
            size_t source = queue[head++];
            size_t target;
            for (target = 0u; target < block_count; ++target) {
                size_t phi_index = variable * block_count + target;
                if (!frontier[source * block_count + target] ||
                    phis[phi_index]) {
                    continue;
                }
                phis[phi_index] = ir_pass_insert_phi(
                    blocks[target], variables[variable].type,
                    predecessors, block_count);
                if (!phis[phi_index]) {
                    rcc_free(frontier);
                    rcc_free(definitions);
                    rcc_free(queued);
                    rcc_free(queue);
                    rcc_free(phis);
                    return ir_pass_error(error, error_size,
                                         "mem2reg could not insert phi");
                }
                ++stats->inserted_phis;
                if (!queued[target]) {
                    queue[tail++] = target;
                    queued[target] = true;
                }
            }
        }
    }
    rcc_free(frontier);
    rcc_free(definitions);
    rcc_free(queued);
    rcc_free(queue);
    *phis_out = phis;
    return true;
}

static size_t ir_pass_address_variable(const RccIrRenameContext* context,
                                       RccIrValue address) {
    if (address >= context->original_value_count) return SIZE_MAX;
    return context->address_variables[address];
}

static void ir_pass_rename_block(RccIrRenameContext* context,
                                 size_t block_index) {
    RccIrValue* saved;
    RccIrBlock* block;
    RccIrInstruction* instruction;
    size_t variable;
    size_t successor;
    if (context->failed) return;
    saved = rcc_alloc(context->variable_count * sizeof(*saved));
    memcpy(saved, context->current_values,
           context->variable_count * sizeof(*saved));
    block = context->blocks[block_index];
    for (variable = 0u; variable < context->variable_count; ++variable) {
        RccIrInstruction* phi = context->phis[
            variable * context->block_count + block_index];
        if (phi) context->current_values[variable] = phi->result;
    }
    instruction = block->first;
    while (instruction) {
        RccIrInstruction* next = instruction->next;
        size_t mapped = SIZE_MAX;
        size_t operand;
        if (instruction->opcode == RCC_IR_PHI) {
            instruction = next;
            continue;
        }
        if (instruction->opcode == RCC_IR_ALLOCA) {
            mapped = ir_pass_address_variable(context,
                                              instruction->result);
            if (mapped != SIZE_MAX) {
                ir_pass_unlink_instruction(instruction);
                instruction = next;
                continue;
            }
        }
        if (instruction->opcode == RCC_IR_STORE &&
            instruction->operand_count == 2u) {
            mapped = ir_pass_address_variable(
                context, instruction->operands[1]);
            if (mapped != SIZE_MAX) {
                RccIrValue value = ir_pass_resolve(
                    context->replacements, context->replacement_count,
                    instruction->operands[0]);
                if (value == RCC_IR_VALUE_NONE) {
                    context->failed = true;
                    break;
                }
                context->current_values[mapped] = value;
                ++context->stats->removed_stores;
                ir_pass_unlink_instruction(instruction);
                instruction = next;
                continue;
            }
        }
        if (instruction->opcode == RCC_IR_LOAD &&
            instruction->operand_count == 1u) {
            mapped = ir_pass_address_variable(
                context, instruction->operands[0]);
            if (mapped != SIZE_MAX) {
                RccIrValue value = context->current_values[mapped];
                value = ir_pass_resolve(context->replacements,
                                        context->replacement_count, value);
                if (value == RCC_IR_VALUE_NONE ||
                    instruction->result >= context->replacement_count) {
                    context->failed = true;
                    break;
                }
                context->replacements[instruction->result] = value;
                ++context->stats->removed_loads;
                ir_pass_unlink_instruction(instruction);
                instruction = next;
                continue;
            }
        }
        for (operand = 0u; operand < instruction->operand_count; ++operand) {
            RccIrValue value = ir_pass_resolve(
                context->replacements, context->replacement_count,
                instruction->operands[operand]);
            if (value == RCC_IR_VALUE_NONE) {
                context->failed = true;
                break;
            }
            instruction->operands[operand] = value;
        }
        if (instruction->callee_value != RCC_IR_VALUE_NONE) {
            RccIrValue value = ir_pass_resolve(
                context->replacements, context->replacement_count,
                instruction->callee_value);
            if (value == RCC_IR_VALUE_NONE) {
                context->failed = true;
                break;
            }
            instruction->callee_value = value;
        }
        if (context->failed) break;
        instruction = next;
    }
    if (!context->failed) {
        RccIrInstruction* terminator = block->last;
        for (successor = 0u; successor < terminator->target_count;
             ++successor) {
            size_t target = terminator->targets[successor];
            for (variable = 0u; variable < context->variable_count;
                 ++variable) {
                RccIrInstruction* phi = context->phis[
                    variable * context->block_count + target];
                size_t incoming;
                RccIrValue value;
                if (!phi) continue;
                value = ir_pass_resolve(context->replacements,
                                        context->replacement_count,
                                        context->current_values[variable]);
                if (value == RCC_IR_VALUE_NONE) {
                    context->failed = true;
                    break;
                }
                for (incoming = 0u; incoming < phi->target_count;
                     ++incoming) {
                    if (phi->targets[incoming] == block_index) {
                        phi->operands[incoming] = value;
                        break;
                    }
                }
                if (incoming == phi->target_count) {
                    context->failed = true;
                    break;
                }
            }
            if (context->failed) break;
        }
    }
    if (!context->failed) {
        size_t child;
        for (child = 0u; child < context->block_count; ++child) {
            if (context->dominator_children[
                    block_index * context->block_count + child]) {
                ir_pass_rename_block(context, child);
                if (context->failed) break;
            }
        }
    }
    memcpy(context->current_values, saved,
           context->variable_count * sizeof(*saved));
    rcc_free(saved);
}

static bool ir_pass_compact_values(RccIrFunction* function,
                                   const RccIrValue* replacements,
                                   size_t replacement_count,
                                   char* error, size_t error_size) {
    size_t old_count;
    size_t* mapping;
    RccIrType* types;
    size_t count = 0u;
    size_t index;
    RccIrBlock* block;
    if (!function) {
        return ir_pass_error(error, error_size,
                             "missing SSA function during value compaction");
    }
    old_count = function->value_count;
    if (old_count > function->value_capacity ||
        old_count > SIZE_MAX / sizeof(*mapping) ||
        old_count > SIZE_MAX / sizeof(*types) ||
        old_count > UINT32_MAX || function->parameter_count > old_count ||
        (old_count != 0u && !function->value_types) ||
        (function->parameter_count != 0u &&
         (!function->parameters || !function->parameter_types))) {
        return ir_pass_error(error, error_size,
                             "SSA value table is inconsistent during compaction");
    }
    mapping = rcc_alloc(old_count * sizeof(*mapping));
    types = rcc_alloc(old_count * sizeof(*types));
    for (index = 0u; index < old_count; ++index) mapping[index] = SIZE_MAX;
    for (index = 0u; index < function->parameter_count; ++index) {
        RccIrValue old = function->parameters[index];
        if (old >= old_count || mapping[old] != SIZE_MAX || count >= old_count) {
            rcc_free(mapping);
            rcc_free(types);
            return ir_pass_error(error, error_size,
                                 "mem2reg found an invalid or duplicate parameter value");
        }
        mapping[old] = count;
        function->parameters[index] = (RccIrValue)count;
        types[count++] = function->parameter_types[index];
    }
    for (block = function->first_block; block; block = block->next) {
        RccIrInstruction* instruction;
        for (instruction = block->first; instruction;
             instruction = instruction->next) {
            if (instruction->result == RCC_IR_VALUE_NONE) continue;
            if (instruction->result >= old_count || count >= old_count ||
                mapping[instruction->result] != SIZE_MAX) {
                rcc_free(mapping);
                rcc_free(types);
                return ir_pass_error(error, error_size,
                                     "mem2reg found duplicate SSA values");
            }
            mapping[instruction->result] = count;
            instruction->result = (RccIrValue)count;
            types[count++] = instruction->type;
        }
    }
    for (block = function->first_block; block; block = block->next) {
        RccIrInstruction* instruction;
        for (instruction = block->first; instruction;
             instruction = instruction->next) {
            size_t operand;
            if ((instruction->operand_count != 0u &&
                 !instruction->operands) ||
                (instruction->target_count != 0u &&
                 !instruction->targets)) {
                rcc_free(mapping);
                rcc_free(types);
                return ir_pass_error(
                    error, error_size,
                    "mem2reg found an inconsistent instruction operand table");
            }
            for (operand = 0u; operand < instruction->operand_count;
                 ++operand) {
                RccIrValue old = ir_pass_resolve(
                    replacements, replacement_count,
                    instruction->operands[operand]);
                if (old >= old_count || mapping[old] == SIZE_MAX) {
                    rcc_free(mapping);
                    rcc_free(types);
                    return ir_pass_error(error, error_size,
                                         "mem2reg left a dangling SSA use");
                }
                instruction->operands[operand] =
                    (RccIrValue)mapping[old];
            }
            if (instruction->callee_value != RCC_IR_VALUE_NONE) {
                RccIrValue old = ir_pass_resolve(
                    replacements, replacement_count,
                    instruction->callee_value);
                if (old >= old_count || mapping[old] == SIZE_MAX) {
                    rcc_free(mapping);
                    rcc_free(types);
                    return ir_pass_error(
                        error, error_size,
                        "mem2reg left a dangling indirect call target");
                }
                instruction->callee_value = (RccIrValue)mapping[old];
            }
        }
    }
    rcc_free(function->value_types);
    function->value_types = types;
    function->value_count = count;
    function->value_capacity = old_count;
    rcc_free(mapping);
    return true;
}

static bool ir_pass_mem2reg(RccIrFunction* function,
                            RccIrMem2RegStats* stats,
                            char* error, size_t error_size,
                            bool preserve_source_declarations) {
    RccIrMem2RegStats local_stats;
    RccIrBlock** blocks = NULL;
    bool* predecessors = NULL;
    bool* dominators = NULL;
    size_t* immediate = NULL;
    bool* children = NULL;
    RccIrPromotedVariable* variables = NULL;
    size_t variable_count = 0u;
    size_t* address_variables = NULL;
    RccIrInstruction** phis = NULL;
    RccIrRenameContext rename;
    bool result = false;
    size_t index;
    memset(&local_stats, 0, sizeof(local_stats));
    if (stats) memset(stats, 0, sizeof(*stats));
    if (error && error_size != 0u) error[0] = '\0';
    if (!function || !rcc_ir_verify_function(function, error, error_size)) {
        return false;
    }
    if (!ir_pass_collect_blocks(function, &blocks, error, error_size) ||
        !ir_pass_build_cfg(blocks, function->block_count, &predecessors,
                           error, error_size) ||
        !ir_pass_compute_dominators(predecessors, function->block_count,
                                    &dominators, &immediate, &children,
                                    error, error_size) ||
        !ir_pass_collect_variables(function, &variables, &variable_count,
                                   &address_variables,
                                   preserve_source_declarations)) {
        goto cleanup;
    }
    if (variable_count == 0u) {
        result = true;
        goto cleanup;
    }
    if (!ir_pass_place_phis(function, blocks, variables, variable_count,
                            predecessors, immediate, &phis, &local_stats,
                            error, error_size)) {
        goto cleanup;
    }
    memset(&rename, 0, sizeof(rename));
    rename.function = function;
    rename.blocks = blocks;
    rename.block_count = function->block_count;
    rename.variables = variables;
    rename.variable_count = variable_count;
    rename.original_value_count = function->value_count -
        local_stats.inserted_phis;
    rename.address_variables = address_variables;
    rename.dominator_children = children;
    rename.phis = phis;
    rename.replacement_count = function->value_count;
    rename.replacements = rcc_alloc(rename.replacement_count *
                                    sizeof(*rename.replacements));
    rename.current_values = rcc_alloc(variable_count *
                                      sizeof(*rename.current_values));
    rename.stats = &local_stats;
    for (index = 0u; index < rename.replacement_count; ++index) {
        rename.replacements[index] = RCC_IR_VALUE_NONE;
    }
    for (index = 0u; index < variable_count; ++index) {
        rename.current_values[index] = RCC_IR_VALUE_NONE;
    }
    ir_pass_rename_block(&rename, 0u);
    if (rename.failed ||
        !ir_pass_compact_values(function, rename.replacements,
                                rename.replacement_count,
                                error, error_size)) {
        rcc_free(rename.replacements);
        rcc_free(rename.current_values);
        if (!rename.failed) goto cleanup;
        ir_pass_error(error, error_size,
                      "mem2reg encountered an undefined promoted value");
        goto cleanup;
    }
    rcc_free(rename.replacements);
    rcc_free(rename.current_values);
    local_stats.promoted_allocas = variable_count;
    if (!rcc_ir_verify_function(function, error, error_size)) goto cleanup;
    result = true;
cleanup:
    rcc_free(blocks);
    rcc_free(predecessors);
    rcc_free(dominators);
    rcc_free(immediate);
    rcc_free(children);
    rcc_free(variables);
    rcc_free(address_variables);
    rcc_free(phis);
    if (result && stats) *stats = local_stats;
    return result;
}

bool rcc_ir_mem2reg(RccIrFunction* function, RccIrMem2RegStats* stats,
                    char* error, size_t error_size) {
    return ir_pass_mem2reg(
        function, stats, error, error_size, false);
}

static uint64_t ir_pass_integer_mask(uint16_t bit_width) {
    if (bit_width >= 64u) return UINT64_MAX;
    return (UINT64_C(1) << bit_width) - UINT64_C(1);
}

static int64_t ir_pass_signed_value(uint64_t value, uint16_t bit_width) {
    uint64_t mask = ir_pass_integer_mask(bit_width);
    uint64_t sign = UINT64_C(1) << (bit_width - 1u);
    value &= mask;
    if ((value & sign) != 0u) value |= ~mask;
    return (int64_t)value;
}

static bool ir_pass_is_binary_integer(RccIrOpcode opcode) {
    return opcode >= RCC_IR_ADD && opcode <= RCC_IR_ASHR;
}

static bool ir_pass_fold_binary(const RccIrInstruction* instruction,
                                uint64_t left, uint64_t right,
                                uint64_t* result) {
    uint16_t width = instruction->type.bit_width;
    uint64_t mask = ir_pass_integer_mask(width);
    uint64_t shift = right & mask;
    int64_t signed_left;
    int64_t signed_right;
    int64_t signed_minimum;
    switch (instruction->opcode) {
        case RCC_IR_ADD: *result = (left + right) & mask; return true;
        case RCC_IR_SUB: *result = (left - right) & mask; return true;
        case RCC_IR_MUL: *result = (left * right) & mask; return true;
        case RCC_IR_UDIV:
            if ((right & mask) == 0u) return false;
            *result = (left & mask) / (right & mask);
            return true;
        case RCC_IR_UREM:
            if ((right & mask) == 0u) return false;
            *result = (left & mask) % (right & mask);
            return true;
        case RCC_IR_SDIV:
        case RCC_IR_SREM:
            signed_left = ir_pass_signed_value(left, width);
            signed_right = ir_pass_signed_value(right, width);
            signed_minimum = width == 64u
                ? INT64_MIN : -(INT64_C(1) << (width - 1u));
            if (signed_right == 0) return false;
            if (signed_left == signed_minimum && signed_right == -1) {
                return false;
            }
            if (instruction->opcode == RCC_IR_SDIV) {
                *result = (uint64_t)(signed_left / signed_right) & mask;
            } else {
                *result = (uint64_t)(signed_left % signed_right) & mask;
            }
            return true;
        case RCC_IR_AND: *result = (left & right) & mask; return true;
        case RCC_IR_OR: *result = (left | right) & mask; return true;
        case RCC_IR_XOR: *result = (left ^ right) & mask; return true;
        case RCC_IR_SHL:
            if (shift >= width) return false;
            *result = (left << shift) & mask;
            return true;
        case RCC_IR_LSHR:
            if (shift >= width) return false;
            *result = (left & mask) >> shift;
            return true;
        case RCC_IR_ASHR:
            if (shift >= width) return false;
            signed_left = ir_pass_signed_value(left, width);
            *result = (uint64_t)(signed_left >> shift) & mask;
            return true;
        default:
            return false;
    }
}

static bool ir_pass_fold_compare(const RccIrInstruction* instruction,
                                 RccIrType operand_type,
                                 uint64_t left, uint64_t right,
                                 uint64_t* result) {
    uint64_t mask;
    int64_t signed_left;
    int64_t signed_right;
    if (operand_type.kind != RCC_IR_TYPE_INTEGER) return false;
    mask = ir_pass_integer_mask(operand_type.bit_width);
    left &= mask;
    right &= mask;
    signed_left = ir_pass_signed_value(left, operand_type.bit_width);
    signed_right = ir_pass_signed_value(right, operand_type.bit_width);
    switch (instruction->predicate) {
        case RCC_IR_ICMP_EQ: *result = left == right; return true;
        case RCC_IR_ICMP_NE: *result = left != right; return true;
        case RCC_IR_ICMP_ULT: *result = left < right; return true;
        case RCC_IR_ICMP_ULE: *result = left <= right; return true;
        case RCC_IR_ICMP_UGT: *result = left > right; return true;
        case RCC_IR_ICMP_UGE: *result = left >= right; return true;
        case RCC_IR_ICMP_SLT:
            *result = signed_left < signed_right;
            return true;
        case RCC_IR_ICMP_SLE:
            *result = signed_left <= signed_right;
            return true;
        case RCC_IR_ICMP_SGT:
            *result = signed_left > signed_right;
            return true;
        case RCC_IR_ICMP_SGE:
            *result = signed_left >= signed_right;
            return true;
    }
    return false;
}

static void ir_pass_make_integer_constant(RccIrInstruction* instruction,
                                          uint64_t value) {
    rcc_free(instruction->operands);
    rcc_free(instruction->targets);
    rcc_free(instruction->sysv_memory_arguments);
    rcc_free(instruction->callee);
    instruction->operands = NULL;
    instruction->operand_count = 0u;
    instruction->targets = NULL;
    instruction->target_count = 0u;
    instruction->sysv_memory_arguments = NULL;
    instruction->sysv_memory_argument_count = 0u;
    instruction->callee = NULL;
    instruction->symbol_is_code = false;
    instruction->symbol_is_tls = false;
    instruction->callee_value = RCC_IR_VALUE_NONE;
    instruction->opcode = RCC_IR_CONST_INT;
    instruction->immediate = value &
        ir_pass_integer_mask(instruction->type.bit_width);
}

static void ir_pass_make_unconditional_branch(
    RccIrInstruction* instruction, size_t selected_target) {
    RccIrBlockId target;
    if (!instruction || instruction->target_count != 2u ||
        selected_target >= instruction->target_count) {
        return;
    }
    target = instruction->targets[selected_target];
    rcc_free(instruction->operands);
    rcc_free(instruction->sysv_memory_arguments);
    rcc_free(instruction->callee);
    instruction->operands = NULL;
    instruction->operand_count = 0u;
    instruction->sysv_memory_arguments = NULL;
    instruction->sysv_memory_argument_count = 0u;
    instruction->targets[0] = target;
    instruction->target_count = 1u;
    instruction->callee = NULL;
    instruction->symbol_is_code = false;
    instruction->symbol_is_tls = false;
    instruction->callee_value = RCC_IR_VALUE_NONE;
    instruction->opcode = RCC_IR_BRANCH;
}

static bool ir_pass_simplify_integer_identities(
    RccIrFunction* function, RccIrSimplifyStats* stats,
    char* error, size_t error_size) {
    bool* known;
    uint64_t* constants;
    RccIrValue* replacements;
    RccIrBlock* block;
    size_t index;
    if (!function || function->value_count == 0u) return true;
    known = rcc_alloc(function->value_count * sizeof(*known));
    constants = rcc_alloc(function->value_count * sizeof(*constants));
    replacements = rcc_alloc(function->value_count * sizeof(*replacements));
    memset(known, 0, function->value_count * sizeof(*known));
    for (index = 0u; index < function->value_count; ++index) {
        replacements[index] = RCC_IR_VALUE_NONE;
    }
    for (block = function->first_block; block; block = block->next) {
        RccIrInstruction* instruction = block->first;
        while (instruction) {
            RccIrInstruction* next = instruction->next;
            size_t operand;
            RccIrValue replacement = RCC_IR_VALUE_NONE;
            uint64_t left = 0u;
            uint64_t right = 0u;
            uint64_t mask;
            bool left_known;
            bool right_known;
            for (operand = 0u; operand < instruction->operand_count;
                 ++operand) {
                RccIrValue resolved = ir_pass_resolve(
                    replacements, function->value_count,
                    instruction->operands[operand]);
                if (resolved == RCC_IR_VALUE_NONE) {
                    rcc_free(known);
                    rcc_free(constants);
                    rcc_free(replacements);
                    return ir_pass_error(
                        error, error_size,
                        "SSA identity simplification found a replacement cycle");
                }
                instruction->operands[operand] = resolved;
            }
            if (instruction->opcode == RCC_IR_PHI &&
                instruction->result != RCC_IR_VALUE_NONE &&
                instruction->operand_count != 0u) {
                RccIrValue incoming = instruction->operands[0];
                bool identical = incoming != instruction->result;
                for (operand = 1u; identical &&
                     operand < instruction->operand_count; ++operand) {
                    identical = instruction->operands[operand] == incoming;
                }
                if (identical) {
                    replacements[instruction->result] = incoming;
                    ir_pass_unlink_instruction(instruction);
                    if (stats) {
                        ++stats->folded_instructions;
                        ++stats->removed_instructions;
                    }
                    instruction = next;
                    continue;
                }
            }
            if (instruction->opcode == RCC_IR_SELECT &&
                instruction->result != RCC_IR_VALUE_NONE &&
                instruction->operand_count == 3u &&
                instruction->operands[1] == instruction->operands[2] &&
                instruction->operands[1] != instruction->result) {
                replacements[instruction->result] = instruction->operands[1];
                ir_pass_unlink_instruction(instruction);
                if (stats) {
                    ++stats->folded_instructions;
                    ++stats->removed_instructions;
                }
                instruction = next;
                continue;
            }
            if (instruction->opcode == RCC_IR_SELECT &&
                instruction->result != RCC_IR_VALUE_NONE &&
                instruction->operand_count == 3u &&
                instruction->operands[0] < function->value_count &&
                known[instruction->operands[0]]) {
                replacement = (constants[instruction->operands[0]] != 0u) ?
                    instruction->operands[1] : instruction->operands[2];
                if (replacement != instruction->result) {
                    replacements[instruction->result] = replacement;
                    ir_pass_unlink_instruction(instruction);
                    if (stats) {
                        ++stats->folded_instructions;
                        ++stats->removed_instructions;
                    }
                    instruction = next;
                    continue;
                }
            }
            if (instruction->opcode == RCC_IR_CONST_INT &&
                instruction->result != RCC_IR_VALUE_NONE) {
                known[instruction->result] = true;
                constants[instruction->result] = instruction->immediate;
                instruction = next;
                continue;
            }
            if (instruction->opcode == RCC_IR_ICMP &&
                instruction->result != RCC_IR_VALUE_NONE &&
                instruction->operand_count == 2u &&
                instruction->operands[0] == instruction->operands[1]) {
                bool comparison_is_true;
                switch (instruction->predicate) {
                    case RCC_IR_ICMP_EQ:
                    case RCC_IR_ICMP_ULE:
                    case RCC_IR_ICMP_UGE:
                    case RCC_IR_ICMP_SLE:
                    case RCC_IR_ICMP_SGE:
                        comparison_is_true = true;
                        break;
                    case RCC_IR_ICMP_NE:
                    case RCC_IR_ICMP_ULT:
                    case RCC_IR_ICMP_UGT:
                    case RCC_IR_ICMP_SLT:
                    case RCC_IR_ICMP_SGT:
                        comparison_is_true = false;
                        break;
                    default:
                        instruction = next;
                        continue;
                }
                ir_pass_make_integer_constant(
                    instruction, comparison_is_true ? 1u : 0u);
                known[instruction->result] = true;
                constants[instruction->result] = instruction->immediate;
                if (stats) ++stats->folded_instructions;
                instruction = next;
                continue;
            }
            if (instruction->result != RCC_IR_VALUE_NONE &&
                instruction->type.kind == RCC_IR_TYPE_INTEGER &&
                instruction->operand_count == 2u &&
                instruction->operands[0] == instruction->operands[1]) {
                if (instruction->opcode == RCC_IR_AND ||
                    instruction->opcode == RCC_IR_OR) {
                    replacements[instruction->result] =
                        instruction->operands[0];
                    ir_pass_unlink_instruction(instruction);
                    if (stats) {
                        ++stats->folded_instructions;
                        ++stats->removed_instructions;
                    }
                    instruction = next;
                    continue;
                }
                if (instruction->opcode == RCC_IR_SUB ||
                    instruction->opcode == RCC_IR_XOR) {
                    ir_pass_make_integer_constant(instruction, 0u);
                    known[instruction->result] = true;
                    constants[instruction->result] = instruction->immediate;
                    if (stats) ++stats->folded_instructions;
                    instruction = next;
                    continue;
                }
            }
            if (!ir_pass_is_binary_integer(instruction->opcode) ||
                instruction->operand_count != 2u ||
                instruction->result == RCC_IR_VALUE_NONE) {
                instruction = next;
                continue;
            }
            left_known = instruction->operands[0] < function->value_count &&
                known[instruction->operands[0]];
            right_known = instruction->operands[1] < function->value_count &&
                known[instruction->operands[1]];
            if (left_known) left = constants[instruction->operands[0]];
            if (right_known) right = constants[instruction->operands[1]];
            mask = ir_pass_integer_mask(instruction->type.bit_width);
            switch (instruction->opcode) {
                case RCC_IR_ADD:
                case RCC_IR_OR:
                case RCC_IR_XOR:
                    if (right_known && (right & mask) == 0u) {
                        replacement = instruction->operands[0];
                    } else if (left_known && (left & mask) == 0u) {
                        replacement = instruction->operands[1];
                    }
                    break;
                case RCC_IR_SUB:
                case RCC_IR_SHL:
                case RCC_IR_LSHR:
                case RCC_IR_ASHR:
                    if (right_known && (right & mask) == 0u) {
                        replacement = instruction->operands[0];
                    }
                    break;
                case RCC_IR_MUL:
                    if (right_known && (right & mask) == 1u) {
                        replacement = instruction->operands[0];
                    } else if (left_known && (left & mask) == 1u) {
                        replacement = instruction->operands[1];
                    } else if (right_known && (right & mask) == 0u) {
                        replacement = instruction->operands[1];
                    } else if (left_known && (left & mask) == 0u) {
                        replacement = instruction->operands[0];
                    }
                    break;
                case RCC_IR_UDIV:
                case RCC_IR_SDIV:
                    if (right_known && (right & mask) == 1u) {
                        replacement = instruction->operands[0];
                    }
                    break;
                case RCC_IR_UREM:
                case RCC_IR_SREM:
                    if (right_known && (right & mask) == 1u) {
                        ir_pass_make_integer_constant(instruction, 0u);
                        known[instruction->result] = true;
                        constants[instruction->result] = instruction->immediate;
                        if (stats) ++stats->folded_instructions;
                        instruction = next;
                        continue;
                    }
                    break;
                case RCC_IR_AND:
                    if (right_known && (right & mask) == mask) {
                        replacement = instruction->operands[0];
                    } else if (left_known && (left & mask) == mask) {
                        replacement = instruction->operands[1];
                    } else if (right_known && (right & mask) == 0u) {
                        replacement = instruction->operands[1];
                    } else if (left_known && (left & mask) == 0u) {
                        replacement = instruction->operands[0];
                    }
                    break;
                default:
                    break;
            }
            if (replacement != RCC_IR_VALUE_NONE) {
                replacements[instruction->result] = replacement;
                ir_pass_unlink_instruction(instruction);
                if (stats) {
                    ++stats->folded_instructions;
                    ++stats->removed_instructions;
                }
            }
            instruction = next;
        }
    }
    rcc_free(known);
    rcc_free(constants);
    if (!ir_pass_compact_values(function, replacements,
                                function->value_count, error, error_size)) {
        rcc_free(replacements);
        return false;
    }
    rcc_free(replacements);
    return true;
}

static bool ir_pass_fold_constants(RccIrFunction* function,
                                   RccIrSimplifyStats* stats) {
    bool* known;
    uint64_t* constants;
    RccIrBlock* block;
    if (function->value_count == 0u) return true;
    known = rcc_alloc(function->value_count * sizeof(*known));
    constants = rcc_alloc(function->value_count * sizeof(*constants));
    memset(known, 0, function->value_count * sizeof(*known));
    memset(constants, 0, function->value_count * sizeof(*constants));
    for (block = function->first_block; block; block = block->next) {
        RccIrInstruction* instruction;
        for (instruction = block->first; instruction;
             instruction = instruction->next) {
            uint64_t result = 0u;
            bool folded = false;
            if (instruction->opcode == RCC_IR_CONST_INT) {
                known[instruction->result] = true;
                constants[instruction->result] = instruction->immediate;
                continue;
            }
            if (instruction->opcode == RCC_IR_COND_BRANCH &&
                instruction->operand_count == 1u &&
                known[instruction->operands[0]]) {
                ir_pass_make_unconditional_branch(
                    instruction,
                    constants[instruction->operands[0]] != 0u ? 0u : 1u);
                ++stats->folded_instructions;
                continue;
            }
            if (instruction->opcode == RCC_IR_COND_BRANCH &&
                instruction->target_count == 2u &&
                instruction->targets[0] == instruction->targets[1]) {
                ir_pass_make_unconditional_branch(instruction, 0u);
                ++stats->folded_instructions;
                continue;
            }
            if (instruction->opcode == RCC_IR_PHI &&
                instruction->type.kind == RCC_IR_TYPE_INTEGER &&
                instruction->operand_count != 0u &&
                instruction->operand_count == instruction->target_count) {
                size_t operand;
                folded = true;
                result = 0u;
                for (operand = 0u; operand < instruction->operand_count;
                     ++operand) {
                    RccIrValue value = instruction->operands[operand];
                    if (!known[value]) {
                        folded = false;
                        break;
                    }
                    if (operand == 0u) result = constants[value];
                    else if (constants[value] != result) folded = false;
                }
            } else if (instruction->opcode == RCC_IR_SELECT &&
                       instruction->type.kind == RCC_IR_TYPE_INTEGER &&
                       instruction->operand_count == 3u &&
                       known[instruction->operands[0]]) {
                RccIrValue selected = instruction->operands[
                    constants[instruction->operands[0]] != 0u ? 1u : 2u];
                if (known[selected]) {
                    result = constants[selected];
                    folded = true;
                }
            } else if (ir_pass_is_binary_integer(instruction->opcode) &&
                known[instruction->operands[0]] &&
                known[instruction->operands[1]]) {
                folded = ir_pass_fold_binary(
                    instruction, constants[instruction->operands[0]],
                    constants[instruction->operands[1]], &result);
            } else if (instruction->opcode == RCC_IR_ICMP &&
                       known[instruction->operands[0]] &&
                       known[instruction->operands[1]]) {
                RccIrType operand_type = function->value_types[
                    instruction->operands[0]];
                folded = ir_pass_fold_compare(
                    instruction, operand_type,
                    constants[instruction->operands[0]],
                    constants[instruction->operands[1]], &result);
            } else if ((instruction->opcode == RCC_IR_TRUNC ||
                        instruction->opcode == RCC_IR_ZEXT ||
                        instruction->opcode == RCC_IR_SEXT ||
                        instruction->opcode == RCC_IR_BITCAST) &&
                       instruction->operand_count == 1u &&
                       known[instruction->operands[0]] &&
                       instruction->type.kind == RCC_IR_TYPE_INTEGER) {
                RccIrType source_type = function->value_types[
                    instruction->operands[0]];
                result = constants[instruction->operands[0]];
                if (instruction->opcode == RCC_IR_SEXT) {
                    result = (uint64_t)ir_pass_signed_value(
                        result, source_type.bit_width);
                }
                folded = source_type.kind == RCC_IR_TYPE_INTEGER;
            }
            if (folded) {
                RccIrValue value = instruction->result;
                ir_pass_make_integer_constant(instruction, result);
                known[value] = true;
                constants[value] = instruction->immediate;
                ++stats->folded_instructions;
            }
        }
    }
    rcc_free(known);
    rcc_free(constants);
    return true;
}

static void ir_pass_destroy_block(RccIrBlock* block) {
    if (!block) return;
    while (block->first) {
        ir_pass_unlink_instruction(block->first);
    }
    rcc_free(block->name);
    rcc_free(block);
}

static bool ir_pass_prune_unreachable(
    RccIrFunction* function, RccIrSimplifyStats* stats,
    char* error, size_t error_size) {
    RccIrBlock** blocks;
    bool* reachable;
    size_t* queue;
    size_t* mapping;
    size_t count;
    size_t head = 0u;
    size_t tail = 0u;
    size_t index;
    size_t new_count = 0u;
    RccIrBlock* block;
    RccIrBlock* previous = NULL;
    size_t listed = 0u;

    if (!function || function->block_count == 0u) return true;
    count = function->block_count;
    if (count > SIZE_MAX / sizeof(*blocks) ||
        count > SIZE_MAX / sizeof(*queue) ||
        count > SIZE_MAX / sizeof(*mapping)) {
        return ir_pass_error(error, error_size,
                             "SSA CFG pruning table is too large");
    }
    blocks = rcc_alloc(count * sizeof(*blocks));
    reachable = rcc_alloc(count * sizeof(*reachable));
    queue = rcc_alloc(count * sizeof(*queue));
    mapping = rcc_alloc(count * sizeof(*mapping));
    for (block = function->first_block; block; block = block->next) {
        RccIrInstruction* instruction;
        RccIrInstruction* previous_instruction = NULL;
        if (listed >= count || block->id != listed ||
            block->function != function || !block->name ||
            !block->name[0]) {
            rcc_free(blocks);
            rcc_free(reachable);
            rcc_free(queue);
            rcc_free(mapping);
            return ir_pass_error(error, error_size,
                                 "SSA CFG pruning found an inconsistent block list");
        }
        blocks[listed++] = block;
        for (instruction = block->first; instruction;
             instruction = instruction->next) {
            if (instruction->block != block ||
                instruction->previous != previous_instruction ||
                (instruction->operand_count != 0u &&
                 !instruction->operands) ||
                (instruction->target_count != 0u &&
                 !instruction->targets)) {
                rcc_free(blocks);
                rcc_free(reachable);
                rcc_free(queue);
                rcc_free(mapping);
                return ir_pass_error(
                    error, error_size,
                    "SSA CFG pruning found an inconsistent instruction list");
            }
            previous_instruction = instruction;
        }
        if (previous_instruction != block->last) {
            rcc_free(blocks);
            rcc_free(reachable);
            rcc_free(queue);
            rcc_free(mapping);
            return ir_pass_error(error, error_size,
                                 "SSA CFG pruning found an inconsistent block tail");
        }
    }
    if (listed != count || function->last_block != blocks[count - 1u]) {
        rcc_free(blocks);
        rcc_free(reachable);
        rcc_free(queue);
        rcc_free(mapping);
        return ir_pass_error(error, error_size,
                             "SSA CFG pruning found an inconsistent block count");
    }
    reachable[0] = true;
    queue[tail++] = 0u;
    while (head < tail) {
        RccIrBlock* current = blocks[queue[head++]];
        RccIrInstruction* terminator = current->last;
        if (!terminator) {
            rcc_free(blocks);
            rcc_free(reachable);
            rcc_free(queue);
            rcc_free(mapping);
            return ir_pass_error(error, error_size,
                                 "SSA CFG pruning found unterminated block %u ('%s')",
                                 current->id,
                                 current->name ? current->name : "");
        }
        for (index = 0u; index < terminator->target_count; ++index) {
            RccIrBlockId target = terminator->targets[index];
            if (target >= count) {
                rcc_free(blocks);
                rcc_free(reachable);
                rcc_free(queue);
                rcc_free(mapping);
                return ir_pass_error(error, error_size,
                                     "SSA CFG pruning found an invalid edge");
            }
            if (!reachable[target]) {
                reachable[target] = true;
                queue[tail++] = target;
            }
        }
    }
    for (index = 0u; index < count; ++index) {
        mapping[index] = reachable[index] ? new_count++ : SIZE_MAX;
    }
    if (new_count == count) {
        rcc_free(blocks);
        rcc_free(reachable);
        rcc_free(queue);
        rcc_free(mapping);
        return true;
    }

    for (index = 0u; index < count; ++index) {
        if (!reachable[index]) continue;
        for (RccIrInstruction* instruction = blocks[index]->first;
             instruction; instruction = instruction->next) {
            size_t write = 0u;
            if (instruction->opcode == RCC_IR_PHI) {
                for (size_t incoming = 0u;
                     incoming < instruction->target_count; ++incoming) {
                    RccIrBlockId predecessor = instruction->targets[incoming];
                    if (predecessor >= count || !reachable[predecessor]) {
                        continue;
                    }
                    instruction->targets[write] = mapping[predecessor];
                    instruction->operands[write] =
                        instruction->operands[incoming];
                    ++write;
                }
                instruction->target_count = write;
                instruction->operand_count = write;
            } else {
                for (size_t target = 0u;
                     target < instruction->target_count; ++target) {
                    RccIrBlockId destination = instruction->targets[target];
                    if (destination >= count || !reachable[destination]) {
                        rcc_free(blocks);
                        rcc_free(reachable);
                        rcc_free(queue);
                        rcc_free(mapping);
                        return ir_pass_error(
                            error, error_size,
                            "SSA CFG pruning found an unreachable live edge");
                    }
                    instruction->targets[target] = mapping[destination];
                }
            }
        }
    }

    block = function->first_block;
    while (block) {
        RccIrBlock* next = block->next;
        if (!reachable[block->id]) {
            if (previous) previous->next = next;
            else function->first_block = next;
            if (!next) function->last_block = previous;
            ir_pass_destroy_block(block);
        } else {
            block->id = mapping[block->id];
            previous = block;
        }
        block = next;
    }
    function->block_count = new_count;
    stats->removed_blocks += count - new_count;
    rcc_free(blocks);
    rcc_free(reachable);
    rcc_free(queue);
    rcc_free(mapping);
    return true;
}

static bool ir_pass_cse_candidate(const RccIrInstruction* instruction) {
    switch (instruction->opcode) {
        case RCC_IR_CONST_INT:
        case RCC_IR_ADD:
        case RCC_IR_SUB:
        case RCC_IR_MUL:
        case RCC_IR_UDIV:
        case RCC_IR_SDIV:
        case RCC_IR_UREM:
        case RCC_IR_SREM:
        case RCC_IR_AND:
        case RCC_IR_OR:
        case RCC_IR_XOR:
        case RCC_IR_SHL:
        case RCC_IR_LSHR:
        case RCC_IR_ASHR:
        case RCC_IR_FADD:
        case RCC_IR_FSUB:
        case RCC_IR_FMUL:
        case RCC_IR_FDIV:
        case RCC_IR_FCMP:
        case RCC_IR_SITOFP:
        case RCC_IR_FPTOSI:
        case RCC_IR_FPTRUNC:
        case RCC_IR_ICMP:
        case RCC_IR_TRUNC:
        case RCC_IR_ZEXT:
        case RCC_IR_SEXT:
        case RCC_IR_FPEXT:
        case RCC_IR_PTR_TO_INT:
        case RCC_IR_INT_TO_PTR:
        case RCC_IR_BITCAST:
        case RCC_IR_SELECT:
        case RCC_IR_GEP:
        case RCC_IR_SYMBOL_ADDRESS:
        case RCC_IR_FRAME_ADDRESS:
            return instruction->result != RCC_IR_VALUE_NONE &&
                instruction->target_count == 0u;
        case RCC_IR_PHI:
        case RCC_IR_ALLOCA:
        case RCC_IR_STACK_SAVE:
        case RCC_IR_STACK_RESTORE:
        case RCC_IR_DYNAMIC_ALLOCA:
        case RCC_IR_LOAD:
        case RCC_IR_STORE:
        case RCC_IR_ATOMIC_FETCH_ADD:
        case RCC_IR_ATOMIC_EXCHANGE:
        case RCC_IR_ATOMIC_COMPARE_EXCHANGE:
        case RCC_IR_CALL:
        case RCC_IR_CAPTURE_RETURN_PAIR:
        case RCC_IR_FRINT:
        case RCC_IR_BRANCH:
        case RCC_IR_COND_BRANCH:
        case RCC_IR_RETURN:
        case RCC_IR_PREFETCH:
        case RCC_IR_UNREACHABLE:
        case RCC_IR_SIGNAL_FENCE:
        case RCC_IR_X86_FENV:
            return false;
    }
    return false;
}

static bool ir_pass_cse_commutative(RccIrOpcode opcode,
                                    RccIrIntPredicate predicate) {
    return opcode == RCC_IR_ADD || opcode == RCC_IR_MUL ||
        opcode == RCC_IR_AND || opcode == RCC_IR_OR ||
        opcode == RCC_IR_XOR ||
        (opcode == RCC_IR_ICMP &&
         (predicate == RCC_IR_ICMP_EQ || predicate == RCC_IR_ICMP_NE));
}

static bool ir_pass_cse_equal(const RccIrInstruction* left,
                              const RccIrInstruction* right) {
    size_t index;
    if (left->opcode != right->opcode ||
        !rcc_ir_type_equal(left->type, right->type) ||
        left->operand_count != right->operand_count ||
        left->immediate != right->immediate ||
        left->predicate != right->predicate ||
        left->symbol_is_code != right->symbol_is_code ||
        left->symbol_is_tls != right->symbol_is_tls) {
        return false;
    }
    if ((left->callee || right->callee) &&
        (!left->callee || !right->callee ||
         strcmp(left->callee, right->callee) != 0)) {
        return false;
    }
    for (index = 0u; index < left->operand_count; ++index) {
        if (left->operands[index] != right->operands[index]) break;
    }
    if (index == left->operand_count) return true;
    return left->operand_count == 2u &&
        ir_pass_cse_commutative(left->opcode, left->predicate) &&
        left->operands[0] == right->operands[1] &&
        left->operands[1] == right->operands[0];
}

typedef struct {
    RccIrBlock** blocks;
    size_t block_count;
    const bool* predecessors;
    const bool* dominator_children;
    RccIrInstruction** available;
    size_t available_count;
    RccIrInstruction** block_loads;
    size_t block_load_count;
    bool* direct_allocas;
    bool* direct_data_symbols;
    bool* fresh_allocations;
    bool* allocation_size_known;
    uint64_t* allocation_sizes;
    bool* stable_pointer_slots;
    RccIrValue* stable_pointer_slot_values;
    RccIrInstruction** alloca_definitions;
    RccIrInstruction** value_definitions;
    RccIrCseMemoryLocation* memory_locations;
    size_t memory_location_count;
    RccIrValue* stored_values;
    RccIrInstruction** pending_stores;
    bool* has_stored_values;
    bool* block_store_slots;
    RccIrValue* block_stores;
    RccIrInstruction** block_store_instructions;
    const Type** block_store_access_types;
    uint64_t* block_store_byte_counts;
    uint64_t* block_store_value_byte_offsets;
    bool* block_store_is_copy;
    size_t block_store_count;
    RccIrCseMemoryValueFact* memory_value_facts;
    size_t memory_value_fact_count;
    size_t memory_value_fact_capacity;
    RccIrCseMemoryValueFact* realloc_fact_buffer;
    size_t realloc_fact_buffer_capacity;
    RccIrCseStoreFactSnapshot* block_exit_facts;
    bool* block_exit_facts_valid;
    bool restrict_aliasing_valid;
    bool has_union_memory_access;
    RccIrFunction* function;
    RccIrValue* replacements;
    size_t replacement_count;
    RccIrSimplifyStats* stats;
    char* error;
    size_t error_size;
    bool failed;
} RccIrCseContext;

static void ir_pass_clear_pending_stores(RccIrCseContext* context);
static bool ir_pass_cse_is_memory_copy_call(
    const RccIrInstruction* call);

static bool ir_pass_value_is_direct_alloca(
    const RccIrCseContext* context, RccIrValue value) {
    return context && context->direct_allocas &&
        value < context->replacement_count && context->direct_allocas[value];
}

static bool ir_pass_value_is_unique_object(
    const RccIrCseContext* context, RccIrValue value) {
    return ir_pass_value_is_direct_alloca(context, value) ||
        (context && context->fresh_allocations &&
         value < context->replacement_count &&
         context->fresh_allocations[value]);
}

static bool ir_pass_cse_fresh_allocator(const char* callee) {
    return callee &&
        (strcmp(callee, "malloc") == 0 ||
         strcmp(callee, "calloc") == 0 ||
         strcmp(callee, "aligned_alloc") == 0 ||
         strcmp(callee, "realloc") == 0 ||
         strcmp(callee, "rin_malloc") == 0);
}

static bool ir_pass_value_is_direct_data_symbol(
    const RccIrCseContext* context, RccIrValue value) {
    return context && context->direct_data_symbols &&
        value < context->replacement_count &&
        context->direct_data_symbols[value];
}

static bool ir_pass_value_is_direct_object(
    const RccIrCseContext* context, RccIrValue value) {
    return ir_pass_value_is_direct_alloca(context, value) ||
        ir_pass_value_is_direct_data_symbol(context, value);
}

static bool ir_pass_cse_stable_pointer_parameter_slot(
    const RccIrCseContext* context, RccIrValue slot,
    RccIrValue* parameter_value_out) {
    RccIrInstruction* allocation;
    const Decl* declaration;
    RccIrValue parameter_value = RCC_IR_VALUE_NONE;
    RccIrInstruction* initial_store = NULL;
    size_t store_count = 0u;
    if (!context || !parameter_value_out ||
        !ir_pass_value_is_direct_alloca(context, slot) ||
        !context->alloca_definitions ||
        !context->function->parameter_source_declarations) {
        return false;
    }
    allocation = context->alloca_definitions[slot];
    declaration = allocation
        ? (const Decl*)allocation->source_declaration : NULL;
    if (!declaration || declaration->kind != DECL_PARAM ||
        !declaration->type || declaration->type->kind != TYPE_PTR) {
        return false;
    }
    for (size_t index = 0u;
         index < context->function->parameter_count; ++index) {
        if ((const Decl*)context->function->
                parameter_source_declarations[index] == declaration) {
            if (parameter_value != RCC_IR_VALUE_NONE) return false;
            parameter_value = context->function->parameters[index];
        }
    }
    if (parameter_value == RCC_IR_VALUE_NONE) return false;
    for (size_t block_index = 0u;
         block_index < context->block_count; ++block_index) {
        for (RccIrInstruction* instruction =
                 context->blocks[block_index]->first;
             instruction; instruction = instruction->next) {
            if (instruction->opcode == RCC_IR_STORE &&
                instruction->operand_count == 2u &&
                instruction->operands[1] == slot) {
                if (++store_count != 1u || instruction->volatile_access ||
                    instruction->operands[0] != parameter_value) {
                    return false;
                }
                initial_store = instruction;
            }
            for (size_t operand = 0u;
                 operand < instruction->operand_count; ++operand) {
                if (instruction->operands[operand] != slot) continue;
                if (instruction == initial_store && operand == 1u) continue;
                if (instruction->opcode == RCC_IR_LOAD && operand == 0u) {
                    continue;
                }
                return false;
            }
        }
    }
    if (store_count != 1u || !initial_store) return false;
    *parameter_value_out = parameter_value;
    return true;
}

static bool ir_pass_cse_memory_location(
    const RccIrCseContext* context, RccIrValue value, size_t depth,
    RccIrCseMemoryLocation* output) {
    RccIrCseMemoryLocation* location;
    RccIrInstruction* definition;
    if (!context || !output || !context->memory_locations ||
        !context->value_definitions ||
        value >= context->memory_location_count ||
        depth >= context->memory_location_count) {
        return false;
    }
    location = &context->memory_locations[value];
    if (location->state == 2u) {
        *output = *location;
        return location->valid;
    }
    if (location->state == 1u) return false;
    location->state = 1u;
    definition = value < context->replacement_count
        ? context->value_definitions[value] : NULL;
    if (!definition) {
        const Decl* parameter_declaration = NULL;
        if (!g_opts.cxx_mode &&
            context->function->parameter_source_declarations) {
            for (size_t parameter = 0u;
                 parameter < context->function->parameter_count;
                 ++parameter) {
                if (context->function->parameters[parameter] == value) {
                    parameter_declaration = (const Decl*)
                        context->function->parameter_source_declarations[
                            parameter];
                    break;
                }
            }
        }
        if (parameter_declaration && parameter_declaration->type &&
            parameter_declaration->type->kind == TYPE_PTR) {
            location->object = value;
            location->byte_offset = 0u;
            location->byte_offset_known = true;
            location->restrict_origin = parameter_declaration;
            location->restrict_origin_is_restrict =
                parameter_declaration->type->is_restrict;
            location->valid = true;
        }
        goto done;
    }
    if (definition->opcode == RCC_IR_ALLOCA) {
        location->object = value;
        location->byte_offset = 0u;
        location->byte_offset_known = true;
        location->valid = true;
    } else if (definition->opcode == RCC_IR_LOAD &&
               definition->type.kind == RCC_IR_TYPE_POINTER &&
               definition->operand_count == 1u &&
               definition->operands[0] < context->replacement_count &&
               context->stable_pointer_slots &&
               context->stable_pointer_slots[
                   definition->operands[0]]) {
        RccIrCseMemoryLocation source;
        RccIrValue parameter_value = context->stable_pointer_slot_values[
            definition->operands[0]];
        if (parameter_value != RCC_IR_VALUE_NONE &&
            ir_pass_cse_memory_location(
                context, parameter_value, depth + 1u, &source) &&
            source.valid) {
            *location = source;
            location->state = 1u;
        }
    } else if (definition->opcode == RCC_IR_CALL &&
               context->fresh_allocations[value]) {
        location->object = value;
        location->byte_offset = 0u;
        location->byte_offset_known = true;
        location->valid = true;
    } else if (definition->opcode == RCC_IR_GEP &&
               definition->operand_count == 2u) {
        RccIrCseMemoryLocation base;
        RccIrValue index_value = definition->operands[1];
        RccIrInstruction* index_definition =
            index_value < context->replacement_count
                ? context->value_definitions[index_value] : NULL;
        if (ir_pass_cse_memory_location(
                context, definition->operands[0], depth + 1u, &base) &&
            base.valid) {
            *location = base;
            location->state = 1u;
            if (!base.byte_offset_known || !index_definition ||
                index_definition->opcode != RCC_IR_CONST_INT ||
                index_value >= context->function->value_count ||
                context->function->value_types[index_value].kind !=
                    RCC_IR_TYPE_INTEGER ||
                context->function->value_types[index_value].bit_width == 0u ||
                context->function->value_types[index_value].bit_width > 64u ||
                definition->immediate == 0u) {
                location->byte_offset_known = false;
            } else {
                uint16_t width =
                    context->function->value_types[index_value].bit_width;
                uint64_t index = index_definition->immediate;
                uint64_t sign_bit = UINT64_C(1) << (width - 1u);
                if (width < 64u) {
                    index &= (UINT64_C(1) << width) - UINT64_C(1);
                }
                if ((index & sign_bit) != 0u ||
                    index > UINT64_MAX / definition->immediate) {
                    location->byte_offset_known = false;
                } else {
                    uint64_t delta = index * definition->immediate;
                    if (delta > UINT64_MAX - base.byte_offset) {
                        location->byte_offset_known = false;
                    } else {
                        location->byte_offset = base.byte_offset + delta;
                    }
                }
            }
            location->valid = true;
        }
    } else if (definition->opcode == RCC_IR_BITCAST &&
               definition->operand_count == 1u &&
               definition->type.kind == RCC_IR_TYPE_POINTER &&
               definition->operands[0] < context->function->value_count &&
               context->function->value_types[
                   definition->operands[0]].kind == RCC_IR_TYPE_POINTER) {
        RccIrCseMemoryLocation source;
        if (ir_pass_cse_memory_location(
                context, definition->operands[0], depth + 1u, &source) &&
            source.valid) {
            *location = source;
            location->state = 1u;
        }
    } else if (definition->opcode == RCC_IR_SELECT &&
               definition->operand_count == 3u) {
        RccIrCseMemoryLocation when_true;
        RccIrCseMemoryLocation when_false;
        if (ir_pass_cse_memory_location(
                context, definition->operands[1], depth + 1u,
                &when_true) &&
            ir_pass_cse_memory_location(
                context, definition->operands[2], depth + 1u,
                &when_false) &&
            when_true.valid && when_false.valid &&
            when_true.object == when_false.object) {
            location->object = when_true.object;
            location->byte_offset_known =
                when_true.byte_offset_known && when_false.byte_offset_known &&
                when_true.byte_offset == when_false.byte_offset;
            location->byte_offset = location->byte_offset_known
                ? when_true.byte_offset : 0u;
            if (when_true.restrict_origin == when_false.restrict_origin) {
                location->restrict_origin = when_true.restrict_origin;
                location->restrict_origin_is_restrict =
                    when_true.restrict_origin_is_restrict ||
                    when_false.restrict_origin_is_restrict;
            }
            location->valid = true;
        }
    } else if (definition->opcode == RCC_IR_PHI &&
               definition->type.kind == RCC_IR_TYPE_POINTER &&
               definition->operand_count != 0u) {
        RccIrCseMemoryLocation merged;
        bool have_merged = false;
        bool same_object = true;
        bool offsets_match = true;
        bool restrict_origins_match = true;
        const Decl* common_restrict_origin = NULL;
        bool common_origin_is_restrict = false;
        for (size_t incoming = 0u;
             incoming < definition->operand_count; ++incoming) {
            RccIrCseMemoryLocation source;
            if (!ir_pass_cse_memory_location(
                    context, definition->operands[incoming], depth + 1u,
                    &source) || !source.valid) {
                have_merged = false;
                break;
            }
            if (!have_merged) {
                merged = source;
                common_restrict_origin = source.restrict_origin;
                common_origin_is_restrict =
                    source.restrict_origin_is_restrict;
                have_merged = true;
                continue;
            }
            if (merged.object != source.object) same_object = false;
            if (!merged.byte_offset_known ||
                !source.byte_offset_known ||
                merged.byte_offset != source.byte_offset) {
                offsets_match = false;
            }
            if (common_restrict_origin != source.restrict_origin ||
                common_origin_is_restrict !=
                    source.restrict_origin_is_restrict) {
                restrict_origins_match = false;
            }
        }
        if (have_merged) {
            if (same_object) {
                location->object = merged.object;
                location->byte_offset_known = offsets_match;
                location->byte_offset = offsets_match
                    ? merged.byte_offset : 0u;
            } else if (restrict_origins_match &&
                       common_restrict_origin &&
                       common_origin_is_restrict) {
                location->object = value;
                location->byte_offset = 0u;
                location->byte_offset_known = true;
            } else {
                have_merged = false;
            }
            if (have_merged && restrict_origins_match) {
                location->restrict_origin = merged.restrict_origin;
                location->restrict_origin_is_restrict =
                    common_origin_is_restrict;
                if (!same_object) {
                    location->restrict_origin = common_restrict_origin;
                }
            }
            location->valid = have_merged;
        }
    }
done:
    location->state = 2u;
    *output = *location;
    return location->valid;
}

static uint64_t ir_pass_cse_memory_access_bytes(
    const RccIrCseContext* context, const RccIrInstruction* instruction,
    bool is_load) {
    RccIrType type;
    if (!context || !instruction) return 0u;
    if (instruction->source_access_type &&
        instruction->source_access_type->size > 0) {
        return (uint64_t)instruction->source_access_type->size;
    }
    if (is_load) {
        type = instruction->type;
    } else if (instruction->opcode == RCC_IR_STORE &&
               instruction->operand_count == 2u &&
               instruction->operands[0] < context->function->value_count) {
        type = context->function->value_types[instruction->operands[0]];
    } else {
        return 0u;
    }
    if ((type.kind == RCC_IR_TYPE_INTEGER ||
         type.kind == RCC_IR_TYPE_FLOAT) && type.bit_width != 0u) {
        return ((uint64_t)type.bit_width + 7u) / 8u;
    }
    if (type.kind == RCC_IR_TYPE_POINTER) {
        return g_opts.target_arch == ARCH_X64 ? 8u : 4u;
    }
    return 0u;
}

static bool ir_pass_cse_store_load_types_compatible(
    const RccIrCseContext* context, const RccIrInstruction* load,
    const RccIrInstruction* store) {
    const Type* load_type;
    const Type* store_type;
    uint64_t load_bytes;
    uint64_t store_bytes;
    if (!context || !load || !store ||
        load->opcode != RCC_IR_LOAD || store->opcode != RCC_IR_STORE ||
        load->volatile_access || store->volatile_access) {
        return false;
    }
    if (g_opts.cxx_mode) return true;
    load_type = load->source_access_type;
    store_type = store->source_access_type;
    if (!load_type || !store_type) return !load_type && !store_type;
    if (load_type->is_volatile || load_type->is_atomic ||
        store_type->is_volatile || store_type->is_atomic ||
        !type_c_effective_alias_compatible(load_type, store_type)) {
        return false;
    }
    load_bytes = ir_pass_cse_memory_access_bytes(context, load, true);
    store_bytes = ir_pass_cse_memory_access_bytes(context, store, false);
    return load_bytes != 0u && load_bytes == store_bytes;
}

static bool ir_pass_cse_store_fact_load_compatible(
    const RccIrCseContext* context, const RccIrInstruction* load,
    RccIrValue address) {
    const Type* load_type;
    const Type* stored_type;
    uint64_t load_bytes;
    if (!context || !load || address >= context->replacement_count ||
        !context->block_store_instructions[address]) {
        return false;
    }
    if (!context->block_store_is_copy[address]) {
        return ir_pass_cse_store_load_types_compatible(
            context, load,
            context->block_store_instructions[address]);
    }
    if (g_opts.cxx_mode || context->has_union_memory_access ||
        load->opcode != RCC_IR_LOAD || load->volatile_access ||
        load->union_member_access || !load->source_access_type ||
        load->source_access_type->is_volatile ||
        load->source_access_type->is_atomic) {
        return false;
    }
    load_type = load->source_access_type;
    stored_type = context->block_store_access_types[address];
    if (!stored_type || stored_type->is_volatile || stored_type->is_atomic ||
        !type_c_effective_alias_compatible(load_type, stored_type)) {
        return false;
    }
    load_bytes = ir_pass_cse_memory_access_bytes(context, load, true);
    return load_bytes != 0u &&
        load_bytes == context->block_store_byte_counts[address];
}

static bool ir_pass_cse_memory_write_range_disjoint(
    const RccIrCseContext* context, const RccIrInstruction* load,
    RccIrValue write_address, uint64_t write_bytes) {
    RccIrCseMemoryLocation load_location;
    RccIrCseMemoryLocation write_location;
    uint64_t load_bytes;
    uint64_t load_end;
    if (!context || !load || load->operand_count != 1u ||
        !ir_pass_cse_memory_location(
            context, load->operands[0], 0u, &load_location) ||
        !ir_pass_cse_memory_location(
            context, write_address, 0u, &write_location) ||
        !load_location.valid || !write_location.valid ||
        !ir_pass_value_is_unique_object(context, load_location.object) ||
        !ir_pass_value_is_unique_object(context, write_location.object)) {
        return false;
    }
    if (load_location.object != write_location.object) return true;
    if (!load_location.byte_offset_known ||
        !write_location.byte_offset_known) {
        return false;
    }
    load_bytes = ir_pass_cse_memory_access_bytes(context, load, true);
    if (load_bytes == 0u || write_bytes == 0u ||
        load_bytes > UINT64_MAX - load_location.byte_offset ||
        write_bytes > UINT64_MAX - write_location.byte_offset) {
        return false;
    }
    load_end = load_location.byte_offset + load_bytes;
    return load_end <= write_location.byte_offset ||
        write_location.byte_offset + write_bytes <=
            load_location.byte_offset;
}

static bool ir_pass_cse_memory_ranges_disjoint(
    const RccIrCseContext* context, const RccIrInstruction* load,
    const RccIrInstruction* store) {
    uint64_t store_bytes;
    if (!context || !load || !store || store->opcode != RCC_IR_STORE ||
        store->operand_count != 2u) {
        return false;
    }
    store_bytes = ir_pass_cse_memory_access_bytes(context, store, false);
    return ir_pass_cse_memory_write_range_disjoint(
        context, load, store->operands[1], store_bytes);
}

static bool ir_pass_cse_allocated_effective_types_disjoint(
    const RccIrCseContext* context, const RccIrInstruction* load,
    const RccIrInstruction* store) {
    RccIrCseMemoryLocation load_location;
    RccIrCseMemoryLocation store_location;
    const Type* load_type;
    const Type* store_type;
    uint64_t load_bytes;
    uint64_t store_bytes;
    uint64_t load_end;
    uint64_t store_end;
    if (!context || context->has_union_memory_access ||
        g_opts.cxx_mode || !load || !store ||
        load->opcode != RCC_IR_LOAD || load->operand_count != 1u ||
        load->volatile_access || store->opcode != RCC_IR_STORE ||
        store->operand_count != 2u || store->volatile_access ||
        load->union_member_access || store->union_member_access ||
        !load->source_access_type || !store->source_access_type ||
        !ir_pass_cse_memory_location(
            context, load->operands[0], 0u, &load_location) ||
        !ir_pass_cse_memory_location(
            context, store->operands[1], 0u, &store_location) ||
        !load_location.valid || !store_location.valid ||
        load_location.object != store_location.object ||
        !ir_pass_value_is_unique_object(context, load_location.object) ||
        !load_location.byte_offset_known ||
        !store_location.byte_offset_known) {
        return false;
    }
    load_type = load->source_access_type;
    store_type = store->source_access_type;
    if (load_type->is_volatile || load_type->is_atomic ||
        store_type->is_volatile || store_type->is_atomic ||
        type_c_effective_alias_compatible(load_type, store_type)) {
        return false;
    }
    load_bytes = ir_pass_cse_memory_access_bytes(context, load, true);
    store_bytes = ir_pass_cse_memory_access_bytes(context, store, false);
    if (load_bytes == 0u || store_bytes == 0u ||
        load_bytes > UINT64_MAX - load_location.byte_offset ||
        store_bytes > UINT64_MAX - store_location.byte_offset) {
        return false;
    }
    load_end = load_location.byte_offset + load_bytes;
    store_end = store_location.byte_offset + store_bytes;
    return load_location.byte_offset < store_end &&
        store_location.byte_offset < load_end;
}

static bool ir_pass_cse_constant_unsigned_value(
    const RccIrCseContext* context, RccIrValue value,
    uint64_t* value_out) {
    RccIrInstruction* definition;
    uint16_t width;
    uint64_t value_bits;
    if (!context || !value_out || value >= context->function->value_count ||
        !context->value_definitions) {
        return false;
    }
    definition = context->value_definitions[value];
    width = context->function->value_types[value].bit_width;
    if (!definition || definition->opcode != RCC_IR_CONST_INT ||
        context->function->value_types[value].kind != RCC_IR_TYPE_INTEGER ||
        width == 0u || width > 64u) {
        return false;
    }
    value_bits = definition->immediate;
    if (width < 64u) {
        value_bits &= (UINT64_C(1) << width) - UINT64_C(1);
    }
    *value_out = value_bits;
    return true;
}

static bool ir_pass_cse_memory_copy_length(
    const RccIrCseContext* context, const RccIrInstruction* call,
    uint64_t* length_out) {
    if (!context || !call || !length_out ||
        call->opcode != RCC_IR_CALL ||
        !call->callee || call->operand_count != 3u ||
        (strcmp(call->callee, "memcpy") != 0 &&
         strcmp(call->callee, "memmove") != 0)) {
        return false;
    }
    return ir_pass_cse_constant_unsigned_value(
        context, call->operands[2], length_out);
}

static bool ir_pass_cse_is_memory_copy_call(
    const RccIrInstruction* call) {
    return call && call->opcode == RCC_IR_CALL && call->callee &&
        call->operand_count == 3u &&
        (strcmp(call->callee, "memcpy") == 0 ||
         strcmp(call->callee, "memmove") == 0);
}

static bool ir_pass_cse_allocation_size(
    const RccIrCseContext* context, const RccIrInstruction* allocation,
    uint64_t* size_out) {
    uint64_t first;
    uint64_t second;
    uint64_t total;
    uint16_t size_width;
    if (!context || !allocation || !size_out ||
        allocation->opcode != RCC_IR_CALL || !allocation->callee) {
        return false;
    }
    if ((strcmp(allocation->callee, "malloc") == 0 ||
         strcmp(allocation->callee, "rin_malloc") == 0) &&
        allocation->operand_count == 1u) {
        return ir_pass_cse_constant_unsigned_value(
            context, allocation->operands[0], size_out);
    }
    if (strcmp(allocation->callee, "calloc") == 0 &&
        allocation->operand_count == 2u) {
        if (allocation->operands[0] >= context->function->value_count ||
            allocation->operands[1] >= context->function->value_count) {
            return false;
        }
        size_width = context->function->value_types[
            allocation->operands[0]].bit_width;
        if (size_width == 0u || size_width > 64u ||
            context->function->value_types[
                allocation->operands[1]].bit_width != size_width) {
            return false;
        }
        if (!ir_pass_cse_constant_unsigned_value(
                context, allocation->operands[0], &first) ||
            !ir_pass_cse_constant_unsigned_value(
                context, allocation->operands[1], &second) ||
            (second != 0u && first > UINT64_MAX / second)) {
            return false;
        }
        total = first * second;
        if (size_width < 64u &&
            total > ((UINT64_C(1) << size_width) - UINT64_C(1))) {
            return false;
        }
        *size_out = total;
        return true;
    }
    if ((strcmp(allocation->callee, "aligned_alloc") == 0 ||
         strcmp(allocation->callee, "realloc") == 0) &&
        allocation->operand_count == 2u) {
        return ir_pass_cse_constant_unsigned_value(
            context, allocation->operands[1], size_out);
    }
    return false;
}

static bool ir_pass_cse_memory_copy_disjoint_from_load(
    const RccIrCseContext* context, const RccIrInstruction* load,
    const RccIrInstruction* call) {
    uint64_t size;
    if (ir_pass_cse_memory_copy_length(context, call, &size)) {
        return size == 0u || ir_pass_cse_memory_write_range_disjoint(
            context, load, call->operands[0], size);
    }
    if (ir_pass_cse_is_memory_copy_call(call) && context && load &&
        load->operand_count == 1u) {
        RccIrCseMemoryLocation load_location;
        RccIrCseMemoryLocation destination_location;
        return ir_pass_cse_memory_location(
                   context, load->operands[0], 0u, &load_location) &&
            ir_pass_cse_memory_location(
                   context, call->operands[0], 0u,
                   &destination_location) &&
            load_location.valid && destination_location.valid &&
            ir_pass_value_is_unique_object(context, load_location.object) &&
            ir_pass_value_is_unique_object(
                context, destination_location.object) &&
            load_location.object != destination_location.object;
    }
    return false;
}

static bool ir_pass_cse_restrict_roots_disjoint(
    const RccIrCseContext* context, const RccIrInstruction* load,
    const RccIrInstruction* store) {
    RccIrCseMemoryLocation load_location;
    RccIrCseMemoryLocation store_location;
    const Type* load_type;
    const Type* store_type;
    if (!context || !context->restrict_aliasing_valid || g_opts.cxx_mode ||
        !load || !store || load->volatile_access ||
        load->operand_count != 1u ||
        store->opcode != RCC_IR_STORE || store->volatile_access ||
        store->operand_count != 2u ||
        !ir_pass_cse_memory_location(
            context, load->operands[0], 0u, &load_location) ||
        !ir_pass_cse_memory_location(
            context, store->operands[1], 0u, &store_location) ||
        !load_location.valid || !store_location.valid ||
        !load_location.restrict_origin ||
        !store_location.restrict_origin ||
        load_location.restrict_origin == store_location.restrict_origin ||
        (!load_location.restrict_origin_is_restrict &&
         !store_location.restrict_origin_is_restrict)) {
        return false;
    }
    load_type = load->source_access_type;
    store_type = store->source_access_type;
    if ((load_type && (load_type->is_volatile || load_type->is_atomic)) ||
        (store_type &&
         (store_type->is_volatile || store_type->is_atomic))) {
        return false;
    }
    return true;
}

static bool ir_pass_c_declared_local_load_type(
    const RccIrCseContext* context, const RccIrInstruction* load) {
    RccIrValue address;
    RccIrInstruction* allocation;
    const Decl* declaration;
    if (!context || !load || g_opts.cxx_mode ||
        load->opcode != RCC_IR_LOAD || load->operand_count != 1u ||
        !load->source_access_type) {
        return false;
    }
    address = load->operands[0];
    if (!ir_pass_value_is_direct_alloca(context, address) ||
        !context->alloca_definitions) {
        return false;
    }
    allocation = context->alloca_definitions[address];
    declaration = allocation
        ? (const Decl*)allocation->source_declaration : NULL;
    return declaration && declaration->kind == DECL_VAR &&
        ir_pass_c_declared_scalar_object(declaration->type) &&
        !load->source_access_type->is_atomic &&
        type_c_effective_alias_compatible(
            declaration->type, load->source_access_type);
}

static bool ir_pass_store_is_disjoint_from_load(
    const RccIrCseContext* context, const RccIrInstruction* load,
    const RccIrInstruction* store) {
    RccIrValue load_address;
    RccIrValue store_address;
    if (!load || !store || load->operand_count != 1u ||
        store->operand_count != 2u) {
        return false;
    }
    load_address = load->operands[0];
    store_address = store->operands[1];
    if (ir_pass_cse_memory_ranges_disjoint(context, load, store)) {
        return true;
    }
    if (ir_pass_cse_allocated_effective_types_disjoint(
            context, load, store)) {
        return true;
    }
    if (ir_pass_cse_restrict_roots_disjoint(context, load, store)) {
        return true;
    }
    if (load_address != store_address) {
        return ir_pass_value_is_direct_alloca(context, load_address) &&
            ir_pass_value_is_direct_alloca(context, store_address);
    }
    return !store->volatile_access &&
        ir_pass_value_is_direct_alloca(context, load_address) &&
        ir_pass_c_declared_local_load_type(context, load) &&
        store->source_access_type &&
        !type_c_effective_alias_compatible(
            load->source_access_type, store->source_access_type);
}

static void ir_pass_clear_block_store_facts(RccIrCseContext* context) {
    size_t index;
    if (!context) return;
    for (index = 0u; index < context->block_store_count; ++index) {
        RccIrValue address = context->block_stores[index];
        context->has_stored_values[address] = false;
        context->pending_stores[address] = NULL;
        context->block_store_slots[address] = false;
        context->block_store_instructions[address] = NULL;
        context->block_store_access_types[address] = NULL;
        context->block_store_byte_counts[address] = 0u;
        context->block_store_value_byte_offsets[address] = 0u;
        context->block_store_is_copy[address] = false;
    }
    context->block_store_count = 0u;
    context->memory_value_fact_count = 0u;
}

static bool ir_pass_cse_ranges_disjoint(
    uint64_t first_offset, uint64_t first_bytes,
    uint64_t second_offset, uint64_t second_bytes) {
    if (first_bytes == 0u || second_bytes == 0u ||
        first_bytes > UINT64_MAX - first_offset ||
        second_bytes > UINT64_MAX - second_offset) {
        return false;
    }
    return first_offset + first_bytes <= second_offset ||
        second_offset + second_bytes <= first_offset;
}

static bool ir_pass_cse_instruction_clobbers_memory_range(
    const RccIrCseContext* context, const RccIrInstruction* instruction,
    RccIrValue object, uint64_t byte_offset, uint64_t byte_count) {
    if (!context || !instruction) return true;
    if (instruction->opcode == RCC_IR_STORE) {
        RccIrCseMemoryLocation write_location;
        uint64_t write_bytes;
        if (instruction->operand_count != 2u ||
            !ir_pass_cse_memory_location(
                context, instruction->operands[1], 0u, &write_location) ||
            !write_location.valid || !write_location.byte_offset_known ||
            !ir_pass_value_is_unique_object(context, write_location.object)) {
            return true;
        }
        if (write_location.object != object) return false;
        write_bytes = ir_pass_cse_memory_access_bytes(
            context, instruction, false);
        return !ir_pass_cse_ranges_disjoint(
            write_location.byte_offset, write_bytes,
            byte_offset, byte_count);
    }
    if (instruction->opcode == RCC_IR_ATOMIC_FETCH_ADD ||
        instruction->opcode == RCC_IR_ATOMIC_EXCHANGE ||
        instruction->opcode == RCC_IR_ATOMIC_COMPARE_EXCHANGE ||
        instruction->opcode == RCC_IR_SIGNAL_FENCE ||
        instruction->opcode == RCC_IR_X86_FENV) {
        return true;
    }
    if (instruction->opcode != RCC_IR_CALL) return false;
    if (ir_pass_cse_is_memory_copy_call(instruction)) {
        RccIrCseMemoryLocation destination_location;
        uint64_t copy_bytes;
        if (!ir_pass_cse_memory_location(
                context, instruction->operands[0], 0u,
                &destination_location) ||
            !destination_location.valid ||
            !ir_pass_value_is_unique_object(
                context, destination_location.object)) {
            return true;
        }
        if (destination_location.object != object) return false;
        if (!ir_pass_cse_memory_copy_length(
                context, instruction, &copy_bytes)) {
            return true;
        }
        if (copy_bytes == 0u) return false;
        return !destination_location.byte_offset_known ||
            !ir_pass_cse_ranges_disjoint(
                destination_location.byte_offset, copy_bytes,
                byte_offset, byte_count);
    }
    if (instruction->callee &&
        strcmp(instruction->callee, "realloc") == 0 &&
        instruction->operand_count == 2u) {
        RccIrCseMemoryLocation old_location;
        if (!ir_pass_cse_memory_location(
                context, instruction->operands[0], 0u, &old_location) ||
            !old_location.valid ||
            !ir_pass_value_is_unique_object(context, old_location.object)) {
            return true;
        }
        return old_location.object == object;
    }
    if (instruction->callee &&
        (strcmp(instruction->callee, "malloc") == 0 ||
         strcmp(instruction->callee, "calloc") == 0 ||
         strcmp(instruction->callee, "aligned_alloc") == 0 ||
         strcmp(instruction->callee, "rin_malloc") == 0)) {
        return false;
    }
    return true;
}

static bool ir_pass_cse_join_fact_is_unmodified(
    const RccIrCseContext* context, const bool* path_blocks,
    size_t join_index, size_t parent_index, RccIrValue object,
    uint64_t byte_offset, uint64_t byte_count) {
    if (!context || !path_blocks || object >= context->replacement_count ||
        byte_count == 0u || byte_count > UINT64_MAX - byte_offset) {
        return false;
    }
    if (context->allocation_size_known[object] &&
        (byte_offset > context->allocation_sizes[object] ||
         byte_count > context->allocation_sizes[object] - byte_offset)) {
        return false;
    }
    for (size_t block_index = 0u;
         block_index < context->block_count; ++block_index) {
        RccIrInstruction* instruction;
        if (!path_blocks[block_index] || block_index == parent_index ||
            block_index == join_index) {
            continue;
        }
        for (instruction = context->blocks[block_index]->first;
             instruction; instruction = instruction->next) {
            if (ir_pass_cse_instruction_clobbers_memory_range(
                    context, instruction, object,
                    byte_offset, byte_count)) {
                return false;
            }
        }
    }
    return true;
}

static bool ir_pass_cse_join_instruction_invalidates_restrict_provenance(
    const RccIrInstruction* instruction) {
    if (!instruction) return true;
    if (instruction->opcode == RCC_IR_CALL) {
        if (ir_pass_cse_is_memory_copy_call(instruction)) return false;
        return !instruction->callee ||
            (strcmp(instruction->callee, "realloc") != 0 &&
             strcmp(instruction->callee, "malloc") != 0 &&
             strcmp(instruction->callee, "calloc") != 0 &&
             strcmp(instruction->callee, "aligned_alloc") != 0 &&
             strcmp(instruction->callee, "rin_malloc") != 0);
    }
    return instruction->opcode == RCC_IR_ATOMIC_FETCH_ADD ||
        instruction->opcode == RCC_IR_ATOMIC_EXCHANGE ||
        instruction->opcode == RCC_IR_ATOMIC_COMPARE_EXCHANGE ||
        instruction->opcode == RCC_IR_SIGNAL_FENCE ||
        instruction->opcode == RCC_IR_X86_FENV;
}

static bool ir_pass_cse_join_store_matches(
    const RccIrCseContext* context, const RccIrInstruction* instruction,
    RccIrValue object, uint64_t byte_offset, uint64_t byte_count,
    RccIrValue value, const Type* access_type) {
    RccIrCseMemoryLocation location;
    return context && instruction && instruction->opcode == RCC_IR_STORE &&
        instruction->operand_count == 2u &&
        !instruction->volatile_access && !instruction->union_member_access &&
        instruction->source_access_type == access_type && access_type &&
        !access_type->is_volatile && !access_type->is_atomic &&
        ir_pass_cse_memory_location(
            context, instruction->operands[1], 0u, &location) &&
        location.valid && location.byte_offset_known &&
        location.object == object && location.byte_offset == byte_offset &&
        ir_pass_value_is_unique_object(context, location.object) &&
        ir_pass_cse_memory_access_bytes(
            context, instruction, false) == byte_count &&
        ir_pass_resolve(
            context->replacements, context->replacement_count,
            instruction->operands[0]) == value;
}

static bool ir_pass_cse_join_predecessor_keeps_store(
    const RccIrCseContext* context, size_t predecessor_index,
    RccIrValue object, uint64_t byte_offset, uint64_t byte_count,
    RccIrValue value, const Type* access_type) {
    bool stored_matching_value = false;
    for (RccIrInstruction* instruction =
             context->blocks[predecessor_index]->first;
         instruction; instruction = instruction->next) {
        if (ir_pass_cse_join_store_matches(
                context, instruction, object, byte_offset, byte_count,
                value, access_type)) {
            stored_matching_value = true;
        } else if (ir_pass_cse_instruction_clobbers_memory_range(
                       context, instruction, object,
                       byte_offset, byte_count)) {
            stored_matching_value = false;
        }
    }
    return stored_matching_value;
}

static void ir_pass_cse_merge_join_store_facts(
    RccIrCseContext* context, size_t join_index) {
    size_t first_predecessor = SIZE_MAX;
    size_t predecessor_count = 0u;
    if (!context || !context->predecessors || !context->blocks ||
        !context->memory_value_facts ||
        context->memory_value_fact_capacity == 0u ||
        context->has_union_memory_access || g_opts.cxx_mode) {
        return;
    }
    for (size_t predecessor = 0u;
         predecessor < context->block_count; ++predecessor) {
        if (!context->predecessors[
                join_index * context->block_count + predecessor]) {
            continue;
        }
        if (first_predecessor == SIZE_MAX) first_predecessor = predecessor;
        ++predecessor_count;
    }
    if (predecessor_count < 2u) return;

    for (RccIrInstruction* candidate =
             context->blocks[first_predecessor]->first;
         candidate; candidate = candidate->next) {
        RccIrCseMemoryLocation location;
        uint64_t byte_count;
        RccIrValue value;
        const Type* access_type = candidate->source_access_type;
        bool common_to_all_predecessors = true;
        bool overlaps_existing_fact = false;
        if (candidate->opcode != RCC_IR_STORE ||
            candidate->operand_count != 2u ||
            candidate->volatile_access || candidate->union_member_access ||
            !access_type || access_type->is_volatile ||
            access_type->is_atomic ||
            !ir_pass_cse_memory_location(
                context, candidate->operands[1], 0u, &location) ||
            !location.valid || !location.byte_offset_known ||
            !ir_pass_value_is_unique_object(context, location.object) ||
            (byte_count = ir_pass_cse_memory_access_bytes(
                 context, candidate, false)) == 0u ||
            byte_count > UINT64_MAX - location.byte_offset ||
            (value = ir_pass_resolve(
                 context->replacements, context->replacement_count,
                 candidate->operands[0])) >= context->function->value_count ||
            (context->allocation_size_known[location.object] &&
             (location.byte_offset >
                  context->allocation_sizes[location.object] ||
              byte_count > context->allocation_sizes[location.object] -
                  location.byte_offset))) {
            continue;
        }
        for (size_t predecessor = 0u;
             predecessor < context->block_count; ++predecessor) {
            if (!context->predecessors[
                    join_index * context->block_count + predecessor]) {
                continue;
            }
            if (!ir_pass_cse_join_predecessor_keeps_store(
                    context, predecessor, location.object,
                    location.byte_offset, byte_count, value, access_type)) {
                common_to_all_predecessors = false;
                break;
            }
        }
        if (!common_to_all_predecessors) continue;
        for (size_t index = 0u;
             index < context->memory_value_fact_count; ++index) {
            const RccIrCseMemoryValueFact* fact =
                &context->memory_value_facts[index];
            if (fact->object != location.object) continue;
            if (fact->byte_offset == location.byte_offset &&
                fact->byte_count == byte_count && fact->value == value &&
                fact->access_type == access_type &&
                fact->value_byte_offset == 0u) {
                overlaps_existing_fact = true;
                break;
            }
            if (!ir_pass_cse_ranges_disjoint(
                    fact->byte_offset, fact->byte_count,
                    location.byte_offset, byte_count)) {
                overlaps_existing_fact = true;
                break;
            }
        }
        if (overlaps_existing_fact) continue;
        if (context->memory_value_fact_count >=
            context->memory_value_fact_capacity) {
            return;
        }
        RccIrCseMemoryValueFact* fact = &context->memory_value_facts[
            context->memory_value_fact_count++];
        fact->object = location.object;
        fact->value = value;
        fact->access_type = access_type;
        fact->byte_offset = location.byte_offset;
        fact->byte_count = byte_count;
        fact->value_byte_offset = 0u;
    }
}

static bool ir_pass_cse_filter_facts_at_join(
    RccIrCseContext* context, size_t join_index) {
    bool* from_parent = NULL;
    bool* to_join = NULL;
    bool* path_blocks = NULL;
    size_t* queue = NULL;
    size_t parent_index = SIZE_MAX;
    size_t retained;
    size_t head;
    size_t tail;
    if (!context || join_index >= context->block_count ||
        !context->dominator_children || !context->predecessors ||
        context->block_count == 0u ||
        context->block_count > SIZE_MAX / sizeof(*queue) ||
        context->block_count > SIZE_MAX / sizeof(*from_parent)) {
        return false;
    }
    for (size_t candidate = 0u;
         candidate < context->block_count; ++candidate) {
        if (context->dominator_children[
                candidate * context->block_count + join_index]) {
            if (parent_index != SIZE_MAX) return false;
            parent_index = candidate;
        }
    }
    if (parent_index == SIZE_MAX) return false;
    from_parent = rcc_alloc(context->block_count * sizeof(*from_parent));
    to_join = rcc_alloc(context->block_count * sizeof(*to_join));
    path_blocks = rcc_alloc(context->block_count * sizeof(*path_blocks));
    queue = rcc_alloc(context->block_count * sizeof(*queue));
    if (!from_parent || !to_join || !path_blocks || !queue) goto fail;
    for (size_t index = 0u; index < context->block_count; ++index) {
        from_parent[index] = false;
        to_join[index] = false;
        path_blocks[index] = false;
    }
    head = 0u;
    tail = 0u;
    from_parent[parent_index] = true;
    queue[tail++] = parent_index;
    while (head < tail) {
        size_t source = queue[head++];
        for (size_t target = 0u; target < context->block_count; ++target) {
            size_t edge = target * context->block_count + source;
            if (context->predecessors[edge] && !from_parent[target]) {
                from_parent[target] = true;
                queue[tail++] = target;
            }
        }
    }
    head = 0u;
    tail = 0u;
    to_join[join_index] = true;
    queue[tail++] = join_index;
    while (head < tail) {
        size_t target = queue[head++];
        for (size_t predecessor = 0u;
             predecessor < context->block_count; ++predecessor) {
            size_t edge = target * context->block_count + predecessor;
            if (context->predecessors[edge] && !to_join[predecessor]) {
                to_join[predecessor] = true;
                queue[tail++] = predecessor;
            }
        }
    }
    for (size_t index = 0u; index < context->block_count; ++index) {
        path_blocks[index] = from_parent[index] && to_join[index];
    }

    retained = 0u;
    for (size_t index = 0u; index < context->block_store_count; ++index) {
        RccIrValue address = context->block_stores[index];
        RccIrCseMemoryLocation location;
        uint64_t byte_count = context->block_store_byte_counts[address];
        bool keep = ir_pass_cse_memory_location(
                context, address, 0u, &location) &&
            location.valid && location.byte_offset_known &&
            ir_pass_value_is_unique_object(context, location.object) &&
            ir_pass_cse_join_fact_is_unmodified(
                context, path_blocks, join_index, parent_index,
                location.object, location.byte_offset, byte_count);
        if (keep) {
            context->block_stores[retained++] = address;
            continue;
        }
        context->has_stored_values[address] = false;
        context->pending_stores[address] = NULL;
        context->block_store_slots[address] = false;
        context->block_store_instructions[address] = NULL;
        context->block_store_access_types[address] = NULL;
        context->block_store_byte_counts[address] = 0u;
        context->block_store_value_byte_offsets[address] = 0u;
        context->block_store_is_copy[address] = false;
    }
    context->block_store_count = retained;
    retained = 0u;
    for (size_t index = 0u; index < context->memory_value_fact_count; ++index) {
        const RccIrCseMemoryValueFact* fact =
            &context->memory_value_facts[index];
        if (ir_pass_cse_join_fact_is_unmodified(
                context, path_blocks, join_index, parent_index,
                fact->object, fact->byte_offset, fact->byte_count)) {
            if (retained != index) {
                context->memory_value_facts[retained] = *fact;
            }
            ++retained;
        }
    }
    context->memory_value_fact_count = retained;
    ir_pass_cse_merge_join_store_facts(context, join_index);
    if (context->restrict_aliasing_valid) {
        for (size_t block_index = 0u;
             block_index < context->block_count &&
             context->restrict_aliasing_valid; ++block_index) {
            if (!path_blocks[block_index] || block_index == parent_index ||
                block_index == join_index) {
                continue;
            }
            for (RccIrInstruction* instruction =
                     context->blocks[block_index]->first;
                 instruction; instruction = instruction->next) {
                if (ir_pass_cse_join_instruction_invalidates_restrict_provenance(
                        instruction)) {
                    context->restrict_aliasing_valid = false;
                    break;
                }
            }
        }
    }
    rcc_free(from_parent);
    rcc_free(to_join);
    rcc_free(path_blocks);
    rcc_free(queue);
    return true;
fail:
    rcc_free(from_parent);
    rcc_free(to_join);
    rcc_free(path_blocks);
    rcc_free(queue);
    return false;
}

static void ir_pass_cse_invalidate_memory_copy_facts(
    RccIrCseContext* context, const RccIrInstruction* call,
    bool size_known, uint64_t copy_bytes) {
    RccIrCseMemoryLocation destination_location;
    size_t retained = 0u;
    if (!context || !ir_pass_cse_is_memory_copy_call(call) ||
        !ir_pass_cse_memory_location(
            context, call->operands[0], 0u, &destination_location) ||
        !destination_location.valid ||
        !ir_pass_value_is_unique_object(
            context, destination_location.object)) {
        if (context) ir_pass_clear_block_store_facts(context);
        return;
    }
    ir_pass_clear_pending_stores(context);
    for (size_t index = 0u; index < context->block_store_count; ++index) {
        RccIrValue address = context->block_stores[index];
        RccIrCseMemoryLocation write_location;
        uint64_t write_bytes = context->block_store_byte_counts[address];
        bool keep = false;
        if (ir_pass_cse_memory_location(
                context, address, 0u, &write_location) &&
            write_location.valid &&
            ir_pass_value_is_unique_object(
                context, write_location.object) &&
            write_location.object != destination_location.object) {
            keep = true;
        } else if (size_known && copy_bytes == 0u) {
            keep = true;
        } else if (size_known && destination_location.byte_offset_known &&
                   ir_pass_cse_memory_location(
                       context, address, 0u, &write_location) &&
                   write_location.valid && write_location.byte_offset_known &&
                   write_location.object == destination_location.object &&
                   ir_pass_cse_ranges_disjoint(
                       write_location.byte_offset, write_bytes,
                       destination_location.byte_offset, copy_bytes)) {
            keep = true;
        }
        if (keep) {
            context->block_stores[retained++] = address;
            continue;
        }
        context->has_stored_values[address] = false;
        context->pending_stores[address] = NULL;
        context->block_store_slots[address] = false;
        context->block_store_instructions[address] = NULL;
        context->block_store_access_types[address] = NULL;
        context->block_store_byte_counts[address] = 0u;
        context->block_store_value_byte_offsets[address] = 0u;
        context->block_store_is_copy[address] = false;
    }
    context->block_store_count = retained;
    retained = 0u;
    for (size_t index = 0u; index < context->memory_value_fact_count; ++index) {
        const RccIrCseMemoryValueFact* fact =
            &context->memory_value_facts[index];
        bool keep = fact->object != destination_location.object ||
            (size_known && copy_bytes == 0u) ||
            (size_known && destination_location.byte_offset_known &&
             fact->object == destination_location.object &&
             ir_pass_cse_ranges_disjoint(
                 fact->byte_offset, fact->byte_count,
                 destination_location.byte_offset, copy_bytes));
        if (keep) {
            if (retained != index) {
                context->memory_value_facts[retained] = *fact;
            }
            ++retained;
        }
    }
    context->memory_value_fact_count = retained;
}

static bool ir_pass_cse_capture_store_facts(
    const RccIrCseContext* context,
    RccIrCseStoreFactSnapshot* snapshot) {
    if (!context || !snapshot) return false;
    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->restrict_aliasing_valid = context->restrict_aliasing_valid;
    if (context->block_store_count != 0u) {
        if (context->block_store_count >
            SIZE_MAX / sizeof(*snapshot->stores)) {
            return false;
        }
        snapshot->stores = rcc_alloc(
            context->block_store_count * sizeof(*snapshot->stores));
        if (!snapshot->stores) return false;
        snapshot->store_count = context->block_store_count;
        for (size_t index = 0u; index < snapshot->store_count; ++index) {
            RccIrValue address = context->block_stores[index];
            RccIrCseStoreFactSnapshotEntry* entry =
                &snapshot->stores[index];
            entry->address = address;
            entry->value = context->stored_values[address];
            entry->instruction =
                context->block_store_instructions[address];
            entry->access_type =
                context->block_store_access_types[address];
            entry->byte_count =
                context->block_store_byte_counts[address];
            entry->value_byte_offset =
                context->block_store_value_byte_offsets[address];
            entry->has_value = context->has_stored_values[address];
            entry->is_copy = context->block_store_is_copy[address];
        }
    }
    if (context->memory_value_fact_count != 0u) {
        if (context->memory_value_fact_count >
            SIZE_MAX / sizeof(*snapshot->memory_values)) {
            rcc_free(snapshot->stores);
            memset(snapshot, 0, sizeof(*snapshot));
            return false;
        }
        snapshot->memory_values = rcc_alloc(
            context->memory_value_fact_count *
                sizeof(*snapshot->memory_values));
        if (!snapshot->memory_values) {
            rcc_free(snapshot->stores);
            memset(snapshot, 0, sizeof(*snapshot));
            return false;
        }
        memcpy(snapshot->memory_values, context->memory_value_facts,
               context->memory_value_fact_count *
                   sizeof(*snapshot->memory_values));
        snapshot->memory_value_count = context->memory_value_fact_count;
    }
    return true;
}

static void ir_pass_cse_restore_store_facts(
    RccIrCseContext* context,
    const RccIrCseStoreFactSnapshot* snapshot) {
    if (!context || !snapshot ||
        snapshot->store_count > context->replacement_count ||
        snapshot->memory_value_count > context->memory_value_fact_capacity) {
        if (context) context->failed = true;
        return;
    }
    ir_pass_clear_block_store_facts(context);
    for (size_t index = 0u; index < snapshot->store_count; ++index) {
        const RccIrCseStoreFactSnapshotEntry* entry =
            &snapshot->stores[index];
        RccIrValue address = entry->address;
        if (address >= context->replacement_count ||
            context->block_store_count >= context->replacement_count) {
            context->failed = true;
            return;
        }
        context->block_stores[context->block_store_count++] = address;
        context->block_store_slots[address] = true;
        context->stored_values[address] = entry->value;
        context->has_stored_values[address] = entry->has_value;
        context->block_store_instructions[address] = entry->instruction;
        context->block_store_access_types[address] = entry->access_type;
        context->block_store_byte_counts[address] = entry->byte_count;
        context->block_store_value_byte_offsets[address] =
            entry->value_byte_offset;
        context->block_store_is_copy[address] = entry->is_copy;
        /* Dead-store elimination remains block local.  Only the memory value
         * and effective-type facts are inherited by a dominated block. */
        context->pending_stores[address] = NULL;
    }
    if (snapshot->memory_value_count != 0u) {
        memcpy(context->memory_value_facts, snapshot->memory_values,
               snapshot->memory_value_count *
                   sizeof(*snapshot->memory_values));
    }
    context->memory_value_fact_count = snapshot->memory_value_count;
    context->restrict_aliasing_valid = snapshot->restrict_aliasing_valid;
}

static void ir_pass_cse_release_store_facts(
    RccIrCseStoreFactSnapshot* snapshot) {
    if (!snapshot) return;
    rcc_free(snapshot->stores);
    rcc_free(snapshot->memory_values);
    memset(snapshot, 0, sizeof(*snapshot));
}

static bool ir_pass_cse_block_has_single_predecessor(
    const RccIrCseContext* context, size_t block_index) {
    size_t predecessor_count = 0u;
    if (!context || !context->predecessors || block_index == 0u) {
        return false;
    }
    for (size_t predecessor = 0u;
         predecessor < context->block_count; ++predecessor) {
        if (context->predecessors[
                block_index * context->block_count + predecessor] &&
            ++predecessor_count > 1u) {
            return false;
        }
    }
    return predecessor_count == 1u;
}

static bool ir_pass_cse_append_realloc_fact(
    RccIrCseContext* context, RccIrValue object, RccIrValue value,
    const Type* access_type, uint64_t byte_offset, uint64_t byte_count,
    uint64_t value_byte_offset) {
    RccIrCseMemoryValueFact* fact;
    if (!context || !context->realloc_fact_buffer ||
        context->realloc_fact_buffer_capacity == 0u ||
        context->memory_value_fact_count >=
            context->realloc_fact_buffer_capacity ||
        value >= context->function->value_count || !access_type ||
        access_type->is_volatile || access_type->is_atomic ||
        byte_count == 0u || byte_count > UINT64_MAX - byte_offset) {
        return false;
    }
    fact = &context->realloc_fact_buffer[
        context->memory_value_fact_count++];
    fact->object = object;
    fact->value = value;
    fact->access_type = access_type;
    fact->byte_offset = byte_offset;
    fact->byte_count = byte_count;
    fact->value_byte_offset = value_byte_offset;
    return true;
}

static bool ir_pass_cse_realloc_facts_within_prefix(
    const RccIrCseMemoryValueFact* fact, uint64_t prefix_bytes) {
    return fact && fact->byte_count != 0u &&
        fact->byte_offset <= prefix_bytes &&
        fact->byte_count <= prefix_bytes - fact->byte_offset;
}

static bool ir_pass_cse_capture_realloc_facts(
    RccIrCseContext* context, const RccIrInstruction* realloc_call) {
    RccIrCseMemoryLocation old_location;
    RccIrValue old_object;
    uint64_t prefix_bytes;
    size_t previous_fact_count;
    size_t index;
    if (!context || !realloc_call || g_opts.cxx_mode ||
        context->has_union_memory_access ||
        realloc_call->opcode != RCC_IR_CALL ||
        !realloc_call->callee ||
        strcmp(realloc_call->callee, "realloc") != 0 ||
        realloc_call->operand_count != 2u ||
        realloc_call->result == RCC_IR_VALUE_NONE ||
        realloc_call->result >= context->replacement_count ||
        !context->fresh_allocations[realloc_call->result] ||
        !context->memory_value_facts ||
        context->memory_value_fact_capacity == 0u ||
        !context->realloc_fact_buffer ||
        context->memory_value_fact_capacity !=
            context->realloc_fact_buffer_capacity ||
        !ir_pass_cse_memory_location(
            context, realloc_call->operands[0], 0u, &old_location) ||
        !old_location.valid || !old_location.byte_offset_known ||
        old_location.byte_offset != 0u ||
        old_location.object >= context->replacement_count) {
        return false;
    }
    {
        RccIrInstruction* old_allocation =
            context->value_definitions[old_location.object];
        if (!old_allocation || old_allocation->opcode != RCC_IR_CALL ||
            !ir_pass_cse_fresh_allocator(old_allocation->callee)) {
            return false;
        }
    }
    old_object = old_location.object;
    /* Every recorded fact came from a defined earlier write, so it already
     * lies within the old object.  When the new size is dynamic, those bytes
     * remain available in every defined post-realloc read of the same range:
     * such a read proves the new allocation is at least that large. */
    prefix_bytes = context->allocation_size_known[old_object]
        ? context->allocation_sizes[old_object] : UINT64_MAX;
    if (context->allocation_size_known[realloc_call->result] &&
        prefix_bytes > context->allocation_sizes[realloc_call->result]) {
        prefix_bytes = context->allocation_sizes[realloc_call->result];
    }
    if (prefix_bytes == 0u) return false;
    previous_fact_count = context->memory_value_fact_count;
    if (previous_fact_count > context->memory_value_fact_capacity) {
        return false;
    }
    context->memory_value_fact_count = 0u;
    for (index = 0u; index < previous_fact_count; ++index) {
        const RccIrCseMemoryValueFact* fact;
        fact = &context->memory_value_facts[index];
        if (fact->object != old_object) continue;
        if (!ir_pass_cse_realloc_facts_within_prefix(
                fact, prefix_bytes) ||
            !ir_pass_cse_append_realloc_fact(
                context, old_object, fact->value, fact->access_type,
                fact->byte_offset, fact->byte_count,
                fact->value_byte_offset)) {
            context->memory_value_fact_count = 0u;
            return false;
        }
    }
    for (index = 0u; index < context->block_store_count; ++index) {
        RccIrValue address = context->block_stores[index];
        RccIrInstruction* write =
            context->block_store_instructions[address];
        RccIrCseMemoryLocation location;
        const Type* access_type =
            context->block_store_access_types[address];
        uint64_t byte_count =
            context->block_store_byte_counts[address];
        if (!context->has_stored_values[address] || !write ||
            write->volatile_access || write->union_member_access ||
            !access_type || access_type->is_volatile ||
            access_type->is_atomic ||
            !ir_pass_cse_memory_location(
                context, address, 0u, &location) ||
            !location.valid || !location.byte_offset_known ||
            location.object != old_object) {
            continue;
        }
        if (byte_count == 0u ||
            byte_count > UINT64_MAX - location.byte_offset ||
            location.byte_offset > prefix_bytes ||
            byte_count > prefix_bytes - location.byte_offset) {
            continue;
        }
        if (!ir_pass_cse_append_realloc_fact(
                context, old_object, context->stored_values[address],
                access_type, location.byte_offset, byte_count,
                context->block_store_value_byte_offsets[address])) {
            context->memory_value_fact_count = 0u;
            return false;
        }
    }
    return context->memory_value_fact_count != 0u;
}

static void ir_pass_cse_restore_realloc_facts(
    RccIrCseContext* context, RccIrValue new_object,
    size_t fact_count) {
    size_t index;
    if (!context || new_object >= context->replacement_count ||
        fact_count > context->memory_value_fact_capacity ||
        fact_count > context->realloc_fact_buffer_capacity) {
        if (context) context->failed = true;
        return;
    }
    for (index = 0u; index < fact_count; ++index) {
        context->memory_value_facts[index] =
            context->realloc_fact_buffer[index];
        context->memory_value_facts[index].object = new_object;
    }
    context->memory_value_fact_count = fact_count;
}

static void ir_pass_clear_pending_stores(RccIrCseContext* context) {
    size_t index;
    if (!context) return;
    for (index = 0u; index < context->block_store_count; ++index) {
        RccIrValue address = context->block_stores[index];
        context->pending_stores[address] = NULL;
    }
}

static void ir_pass_remove_dead_store(
    RccIrCseContext* context, RccIrInstruction* store) {
    RccIrValue address;
    RccIrInstruction* previous;
    if (!context || !store || store->opcode != RCC_IR_STORE ||
        store->operand_count != 2u) {
        return;
    }
    if (store->volatile_access) {
        ir_pass_clear_pending_stores(context);
        return;
    }
    address = store->operands[1];
    if (!ir_pass_value_is_unique_object(context, address)) {
        ir_pass_clear_pending_stores(context);
        return;
    }
    previous = context->pending_stores[address];
    if (previous && previous->operand_count == 2u &&
        previous->operands[0] < context->function->value_count &&
        store->operands[0] < context->function->value_count &&
        rcc_ir_type_equal(
            context->function->value_types[previous->operands[0]],
            context->function->value_types[store->operands[0]])) {
        ir_pass_unlink_instruction(previous);
        ++context->stats->removed_instructions;
    }
    context->pending_stores[address] = store;
}

static void ir_pass_record_store_value(
    RccIrCseContext* context, const RccIrInstruction* store) {
    RccIrValue address;
    RccIrValue value;
    if (!context || !store || store->operand_count != 2u) return;
    address = store->operands[1];
    value = store->operands[0];
    if (ir_pass_value_is_direct_data_symbol(context, address)) {
        /* A direct external-data symbol is a stable object identity, but
         * unrelated indirect or external accesses may alias it.  Forget
         * earlier memory facts at every global write, then retain only this
         * exact symbol's value for an immediately following matching load. */
        ir_pass_clear_block_store_facts(context);
        context->block_stores[context->block_store_count++] = address;
        context->block_store_slots[address] = true;
        context->block_store_instructions[address] =
            (RccIrInstruction*)store;
        context->block_store_access_types[address] =
            store->source_access_type;
        context->block_store_byte_counts[address] =
            ir_pass_cse_memory_access_bytes(context, store, false);
        context->block_store_value_byte_offsets[address] = 0u;
        context->block_store_is_copy[address] = false;
        if (store->volatile_access) {
            context->has_stored_values[address] = false;
            return;
        }
        context->stored_values[address] = value;
        context->has_stored_values[address] = true;
        return;
    }
    {
        RccIrCseMemoryLocation location;
        if (!ir_pass_cse_memory_location(context, address, 0u, &location) ||
            !location.valid ||
            !ir_pass_value_is_unique_object(context, location.object)) {
            ir_pass_clear_block_store_facts(context);
            return;
        }
    }
    if (context->block_store_slots[address]) {
        size_t slot;
        for (slot = 0u; slot < context->block_store_count; ++slot) {
            if (context->block_stores[slot] == address) break;
        }
        if (slot < context->block_store_count) {
            for (; slot + 1u < context->block_store_count; ++slot) {
                context->block_stores[slot] =
                    context->block_stores[slot + 1u];
            }
            --context->block_store_count;
        }
    } else {
        context->block_store_slots[address] = true;
    }
    if (context->block_store_count >= context->replacement_count) {
        ir_pass_clear_block_store_facts(context);
        return;
    }
    context->block_stores[context->block_store_count++] = address;
    context->block_store_instructions[address] =
        (RccIrInstruction*)store;
    context->block_store_access_types[address] = store->source_access_type;
    context->block_store_byte_counts[address] =
        ir_pass_cse_memory_access_bytes(context, store, false);
    context->block_store_value_byte_offsets[address] = 0u;
    context->block_store_is_copy[address] = false;
    if (store->volatile_access) {
        context->has_stored_values[address] = false;
        return;
    }
    context->stored_values[address] = value;
    context->has_stored_values[address] = true;
}

static bool ir_pass_cse_character_value_from_constant(
    const RccIrCseContext* context, const RccIrInstruction* load,
    const RccIrCseMemoryLocation* load_location,
    uint64_t write_offset, uint64_t write_bytes, RccIrValue stored_value,
    uint64_t stored_value_byte_offset, const Type* stored_access_type,
    RccIrValue* value_out) {
    RccIrInstruction* definition;
    uint64_t load_bytes;
    uint64_t load_end;
    uint64_t write_end;
    uint64_t byte_index;
    uint64_t byte_delta;
    uint64_t shift;
    uint64_t bits;
    uint16_t width;
    if (!context || !load || !load_location || !value_out ||
        !stored_access_type || !load->source_access_type ||
        load->source_access_type->kind != TYPE_CHAR ||
        load->source_access_type->is_char8 ||
        load->source_access_type->is_volatile ||
        load->source_access_type->is_atomic ||
        stored_access_type->is_volatile || stored_access_type->is_atomic ||
        !type_c_effective_alias_compatible(
            load->source_access_type, stored_access_type) ||
        load->type.kind != RCC_IR_TYPE_INTEGER ||
        load->type.bit_width != 8u || stored_value >= context->function->value_count ||
        !context->value_definitions ||
        write_bytes == 0u || write_bytes > UINT64_MAX - write_offset) {
        return false;
    }
    load_bytes = ir_pass_cse_memory_access_bytes(context, load, true);
    if (load_bytes != 1u ||
        load_location->byte_offset > UINT64_MAX - load_bytes ||
        load_location->byte_offset < write_offset) {
        return false;
    }
    load_end = load_location->byte_offset + load_bytes;
    write_end = write_offset + write_bytes;
    if (load_end > write_end) return false;
    byte_delta = load_location->byte_offset - write_offset;
    if (stored_value_byte_offset > UINT64_MAX - byte_delta) return false;
    byte_index = stored_value_byte_offset + byte_delta;
    definition = context->value_definitions[stored_value];
    if (!definition || definition->opcode != RCC_IR_CONST_INT ||
        context->function->value_types[stored_value].kind !=
            RCC_IR_TYPE_INTEGER) {
        return false;
    }
    width = context->function->value_types[stored_value].bit_width;
    if (width == 0u || width > 64u || (width % 8u) != 0u ||
        byte_index >= (uint64_t)(width / 8u) || byte_index > 7u) {
        return false;
    }
    shift = byte_index * 8u;
    bits = definition->immediate;
    if (width < 64u) bits &= (UINT64_C(1) << width) - UINT64_C(1);
    bits = (bits >> shift) & UINT64_C(0xff);
    for (size_t index = context->available_count; index != 0u; --index) {
        RccIrInstruction* candidate = context->available[index - 1u];
        uint64_t candidate_bits;
        uint16_t candidate_width;
        if (!candidate || candidate->opcode != RCC_IR_CONST_INT ||
            !rcc_ir_type_equal(candidate->type, load->type)) {
            continue;
        }
        candidate_width = candidate->type.bit_width;
        if (candidate_width == 0u || candidate_width > 64u) continue;
        candidate_bits = candidate->immediate;
        if (candidate_width < 64u) {
            candidate_bits &=
                (UINT64_C(1) << candidate_width) - UINT64_C(1);
        }
        if (candidate_bits == bits) {
            *value_out = candidate->result;
            return true;
        }
    }
    return false;
}

static bool ir_pass_cse_character_store_value_for_load(
    const RccIrCseContext* context, const RccIrInstruction* load,
    RccIrValue* value_out) {
    RccIrCseMemoryLocation load_location;
    uint64_t load_bytes;
    if (!context || !load || !value_out || g_opts.cxx_mode ||
        context->has_union_memory_access || load->union_member_access ||
        load->volatile_access || load->opcode != RCC_IR_LOAD ||
        load->operand_count != 1u || !load->source_access_type ||
        load->source_access_type->kind != TYPE_CHAR ||
        load->source_access_type->is_char8 ||
        load->source_access_type->is_volatile ||
        load->source_access_type->is_atomic ||
        !ir_pass_cse_memory_location(
            context, load->operands[0], 0u, &load_location) ||
        !load_location.valid || !load_location.byte_offset_known ||
        !ir_pass_value_is_unique_object(context, load_location.object)) {
        return false;
    }
    load_bytes = ir_pass_cse_memory_access_bytes(context, load, true);
    if (load_bytes != 1u) return false;
    for (size_t slot = context->block_store_count; slot != 0u; --slot) {
        RccIrValue address = context->block_stores[slot - 1u];
        RccIrInstruction* write = context->block_store_instructions[address];
        RccIrCseMemoryLocation write_location;
        uint64_t write_bytes = context->block_store_byte_counts[address];
        uint64_t write_end;
        uint64_t load_end;
        if (!write || write->volatile_access || write->union_member_access ||
            !context->has_stored_values[address] ||
            !context->block_store_access_types[address] ||
            !ir_pass_cse_memory_location(
                context, address, 0u, &write_location) ||
            !write_location.valid || !write_location.byte_offset_known) {
            return false;
        }
        if (write_location.object != load_location.object) continue;
        if (write_bytes == 0u ||
            write_bytes > UINT64_MAX - write_location.byte_offset ||
            load_location.byte_offset > UINT64_MAX - load_bytes) {
            return false;
        }
        write_end = write_location.byte_offset + write_bytes;
        load_end = load_location.byte_offset + load_bytes;
        if (load_end <= write_location.byte_offset ||
            write_end <= load_location.byte_offset) {
            continue;
        }
        return ir_pass_cse_character_value_from_constant(
            context, load, &load_location, write_location.byte_offset,
            write_bytes, context->stored_values[address],
            context->block_store_value_byte_offsets[address],
            context->block_store_access_types[address], value_out);
    }
    for (size_t index = context->memory_value_fact_count;
         index != 0u; --index) {
        const RccIrCseMemoryValueFact* fact =
            &context->memory_value_facts[index - 1u];
        uint64_t write_end;
        uint64_t load_end;
        if (fact->object != load_location.object) continue;
        if (fact->byte_count == 0u ||
            fact->byte_count > UINT64_MAX - fact->byte_offset ||
            load_location.byte_offset > UINT64_MAX - load_bytes) {
            return false;
        }
        write_end = fact->byte_offset + fact->byte_count;
        load_end = load_location.byte_offset + load_bytes;
        if (load_end <= fact->byte_offset ||
            write_end <= load_location.byte_offset) {
            continue;
        }
        return ir_pass_cse_character_value_from_constant(
            context, load, &load_location, fact->byte_offset,
            fact->byte_count, fact->value, fact->value_byte_offset,
            fact->access_type, value_out);
    }
    return false;
}

static bool ir_pass_cse_typed_store_value_for_load(
    const RccIrCseContext* context, const RccIrInstruction* load,
    RccIrValue* value_out) {
    RccIrCseMemoryLocation load_location;
    uint64_t load_bytes;
    if (!context || !load || !value_out ||
        context->has_union_memory_access || load->union_member_access ||
        load->volatile_access || load->opcode != RCC_IR_LOAD ||
        load->operand_count != 1u ||
        (load->source_access_type &&
         (load->source_access_type->is_volatile ||
          load->source_access_type->is_atomic)) ||
        !ir_pass_cse_memory_location(
            context, load->operands[0], 0u, &load_location) ||
        !load_location.valid ||
        !ir_pass_value_is_unique_object(context, load_location.object) ||
        !load_location.byte_offset_known) {
        return false;
    }
    if (ir_pass_cse_character_store_value_for_load(
            context, load, value_out)) {
        return true;
    }
    load_bytes = ir_pass_cse_memory_access_bytes(context, load, true);
    if (load_bytes == 0u ||
        load_bytes > UINT64_MAX - load_location.byte_offset) {
        return false;
    }
    for (size_t slot = context->block_store_count; slot != 0u; --slot) {
        RccIrValue store_address = context->block_stores[slot - 1u];
        RccIrInstruction* store =
            context->block_store_instructions[store_address];
        RccIrCseMemoryLocation store_location;
        RccIrValue stored_value;
        bool is_copy = context->block_store_is_copy[store_address];
        uint64_t store_bytes;
        uint64_t load_end;
        uint64_t store_end;
        if (ir_pass_value_is_direct_data_symbol(
                context, store_address)) {
            continue;
        }
        if (!store ||
            (!is_copy && (store->opcode != RCC_IR_STORE ||
                          store->operand_count != 2u)) ||
            (is_copy && store->opcode != RCC_IR_CALL) ||
            !ir_pass_cse_memory_location(
                context, store_address, 0u, &store_location) ||
            !store_location.valid ||
            !ir_pass_value_is_unique_object(
                context, store_location.object)) {
            return false;
        }
        if (store_location.object != load_location.object) continue;
        if (!load_location.byte_offset_known ||
            !store_location.byte_offset_known) {
            return false;
        }
        store_bytes = is_copy
            ? context->block_store_byte_counts[store_address]
            : ir_pass_cse_memory_access_bytes(context, store, false);
        if (store_bytes == 0u ||
            store_bytes > UINT64_MAX - store_location.byte_offset) {
            return false;
        }
        load_end = load_location.byte_offset + load_bytes;
        store_end = store_location.byte_offset + store_bytes;
        if (load_end <= store_location.byte_offset ||
            store_end <= load_location.byte_offset) {
            continue;
        }
        stored_value = context->stored_values[store_address];
        if (load_location.byte_offset != store_location.byte_offset ||
            load_bytes != store_bytes || store->volatile_access ||
            (!is_copy && store->union_member_access) ||
            (!g_opts.cxx_mode && !load->source_access_type &&
             store_address != load->operands[0]) ||
            (is_copy
                 ? !ir_pass_cse_store_fact_load_compatible(
                       context, load, store_address)
                 : !ir_pass_cse_store_load_types_compatible(
                       context, load, store)) ||
            stored_value >= context->function->value_count ||
            !rcc_ir_type_equal(
                context->function->value_types[stored_value],
                load->type)) {
            return false;
        }
        *value_out = stored_value;
        return true;
    }
    for (size_t index = context->memory_value_fact_count;
         index != 0u; --index) {
        const RccIrCseMemoryValueFact* fact =
            &context->memory_value_facts[index - 1u];
        uint64_t load_end = load_location.byte_offset + load_bytes;
        uint64_t fact_end;
        if (fact->object != load_location.object) continue;
        if (fact->byte_count == 0u ||
            fact->byte_count > UINT64_MAX - fact->byte_offset) {
            return false;
        }
        fact_end = fact->byte_offset + fact->byte_count;
        if (load_end <= fact->byte_offset ||
            fact_end <= load_location.byte_offset) {
            continue;
        }
        if (fact->byte_offset != load_location.byte_offset ||
            fact->byte_count != load_bytes || !fact->access_type ||
            fact->access_type->is_volatile ||
            fact->access_type->is_atomic ||
            !type_c_effective_alias_compatible(
                load->source_access_type, fact->access_type) ||
            fact->value >= context->function->value_count ||
            !rcc_ir_type_equal(
                context->function->value_types[fact->value], load->type)) {
            return false;
        }
        *value_out = fact->value;
        return true;
    }
    return false;
}

static bool ir_pass_cse_copy_source_value(
    const RccIrCseContext* context, const RccIrInstruction* call,
    uint64_t copy_bytes, RccIrValue* value_out,
    const Type** access_type_out, uint64_t* value_byte_offset_out) {
    RccIrCseMemoryLocation source_location;
    uint64_t source_end;
    if (!context || !call || !value_out || !access_type_out ||
        !value_byte_offset_out ||
        g_opts.cxx_mode || context->has_union_memory_access ||
        copy_bytes == 0u || call->opcode != RCC_IR_CALL ||
        call->operand_count != 3u ||
        !ir_pass_cse_memory_location(
            context, call->operands[1], 0u, &source_location) ||
        !source_location.valid ||
        !ir_pass_value_is_unique_object(context, source_location.object) ||
        !source_location.byte_offset_known ||
        copy_bytes > UINT64_MAX - source_location.byte_offset) {
        return false;
    }
    source_end = source_location.byte_offset + copy_bytes;
    for (size_t slot = context->block_store_count; slot != 0u; --slot) {
        RccIrValue store_address = context->block_stores[slot - 1u];
        RccIrInstruction* write =
            context->block_store_instructions[store_address];
        RccIrCseMemoryLocation write_location;
        uint64_t write_bytes;
        uint64_t write_end;
        uint64_t value_byte_delta;
        RccIrValue value;
        const Type* access_type;
        bool is_copy = context->block_store_is_copy[store_address];
        if (ir_pass_value_is_direct_data_symbol(context, store_address)) {
            continue;
        }
        if (!write ||
            (!is_copy && (write->opcode != RCC_IR_STORE ||
                          write->operand_count != 2u)) ||
            (is_copy && write->opcode != RCC_IR_CALL) ||
            write->volatile_access ||
            (!is_copy && write->union_member_access) ||
            !ir_pass_cse_memory_location(
                context, store_address, 0u, &write_location) ||
            !write_location.valid ||
            !ir_pass_value_is_unique_object(
                context, write_location.object)) {
            return false;
        }
        if (write_location.object != source_location.object) continue;
        write_bytes = context->block_store_byte_counts[store_address];
        if (write_bytes == 0u ||
            write_bytes > UINT64_MAX - write_location.byte_offset) {
            return false;
        }
        write_end = write_location.byte_offset + write_bytes;
        if (write_end <= source_location.byte_offset ||
            source_end <= write_location.byte_offset) {
            continue;
        }
        value = context->stored_values[store_address];
        access_type = context->block_store_access_types[store_address];
        if (source_location.byte_offset < write_location.byte_offset ||
            source_end > write_end || !access_type ||
            access_type->is_volatile || access_type->is_atomic ||
            !context->has_stored_values[store_address] ||
            value >= context->function->value_count) {
            return false;
        }
        value_byte_delta =
            source_location.byte_offset - write_location.byte_offset;
        if (context->block_store_value_byte_offsets[store_address] >
            UINT64_MAX - value_byte_delta) {
            return false;
        }
        *value_out = value;
        *access_type_out = access_type;
        *value_byte_offset_out =
            context->block_store_value_byte_offsets[store_address] +
            value_byte_delta;
        return true;
    }
    for (size_t index = context->memory_value_fact_count;
         index != 0u; --index) {
        const RccIrCseMemoryValueFact* fact =
            &context->memory_value_facts[index - 1u];
        uint64_t fact_end;
        uint64_t value_byte_delta;
        if (fact->object != source_location.object) continue;
        if (fact->byte_count == 0u ||
            fact->byte_count > UINT64_MAX - fact->byte_offset) {
            return false;
        }
        fact_end = fact->byte_offset + fact->byte_count;
        if (fact_end <= source_location.byte_offset ||
            source_end <= fact->byte_offset) {
            continue;
        }
        if (source_location.byte_offset < fact->byte_offset ||
            source_end > fact_end || !fact->access_type ||
            fact->access_type->is_volatile ||
            fact->access_type->is_atomic ||
            fact->value >= context->function->value_count) {
            return false;
        }
        value_byte_delta = source_location.byte_offset - fact->byte_offset;
        if (fact->value_byte_offset > UINT64_MAX - value_byte_delta) {
            return false;
        }
        *value_out = fact->value;
        *access_type_out = fact->access_type;
        *value_byte_offset_out = fact->value_byte_offset + value_byte_delta;
        return true;
    }
    for (size_t index = context->block_load_count; index != 0u; --index) {
        RccIrInstruction* load = context->block_loads[index - 1u];
        RccIrCseMemoryLocation load_location;
        uint64_t load_bytes;
        if (!load || load->opcode != RCC_IR_LOAD ||
            load->volatile_access || load->union_member_access ||
            !load->source_access_type ||
            load->source_access_type->is_volatile ||
            load->source_access_type->is_atomic ||
            !ir_pass_cse_memory_location(
                context, load->operands[0], 0u, &load_location) ||
            !load_location.valid ||
            !ir_pass_value_is_unique_object(context, load_location.object) ||
            (load_bytes = ir_pass_cse_memory_access_bytes(
                 context, load, true)) < copy_bytes ||
            load_bytes > UINT64_MAX - load_location.byte_offset) {
            continue;
        }
        if (load_location.object == source_location.object &&
            load_location.byte_offset_known &&
            source_location.byte_offset >= load_location.byte_offset &&
            source_end <= load_location.byte_offset + load_bytes &&
            load->result < context->function->value_count) {
            *value_out = load->result;
            *access_type_out = load->source_access_type;
            *value_byte_offset_out = source_location.byte_offset -
                load_location.byte_offset;
            return true;
        }
    }
    return false;
}

static void ir_pass_cse_record_memory_copy_value(
    RccIrCseContext* context, const RccIrInstruction* call,
    uint64_t copy_bytes, RccIrValue value, const Type* access_type,
    uint64_t value_byte_offset) {
    RccIrCseMemoryLocation destination_location;
    RccIrValue destination;
    if (!context || !call || call->operand_count != 3u ||
        copy_bytes == 0u || value >= context->function->value_count ||
        !access_type ||
        !ir_pass_cse_memory_location(
            context, call->operands[0], 0u, &destination_location) ||
        !destination_location.valid ||
        !ir_pass_value_is_unique_object(
            context, destination_location.object) ||
        !destination_location.byte_offset_known ||
        copy_bytes > UINT64_MAX - destination_location.byte_offset) {
        return;
    }
    destination = call->operands[0];
    if (destination >= context->replacement_count ||
        context->block_store_count >= context->replacement_count) {
        return;
    }
    context->block_stores[context->block_store_count++] = destination;
    context->block_store_slots[destination] = true;
    context->block_store_instructions[destination] =
        (RccIrInstruction*)call;
    context->block_store_access_types[destination] = access_type;
    context->block_store_byte_counts[destination] = copy_bytes;
    context->block_store_value_byte_offsets[destination] =
        value_byte_offset;
    context->block_store_is_copy[destination] = true;
    context->stored_values[destination] = value;
    context->has_stored_values[destination] = true;
}

static void ir_pass_common_block(RccIrCseContext* context,
                                 size_t block_index) {
    RccIrInstruction* instruction;
    size_t saved_count;
    size_t saved_load_count;
    size_t child;
    size_t child_count = 0u;
    if (!context || context->failed || block_index >= context->block_count) {
        if (context) context->failed = true;
        return;
    }
    saved_count = context->available_count;
    saved_load_count = context->block_load_count;
    if (!ir_pass_cse_block_has_single_predecessor(context, block_index)) {
        if (block_index == 0u) {
            ir_pass_clear_block_store_facts(context);
        } else if (!ir_pass_cse_filter_facts_at_join(
                       context, block_index)) {
            ir_pass_clear_block_store_facts(context);
            context->restrict_aliasing_valid = false;
        }
    }
    ir_pass_clear_pending_stores(context);
    context->block_load_count = 0u;
    instruction = context->blocks[block_index]->first;
    while (instruction) {
        RccIrInstruction* next = instruction->next;
        RccIrInstruction* candidate = NULL;
        size_t operand;
        size_t available;
        for (operand = 0u; operand < instruction->operand_count;
             ++operand) {
            RccIrValue resolved = ir_pass_resolve(
                context->replacements, context->replacement_count,
                instruction->operands[operand]);
            if (resolved == RCC_IR_VALUE_NONE) {
                ir_pass_error(context->error, context->error_size,
                              "SSA GVN found a replacement cycle");
                context->failed = true;
                return;
            }
            instruction->operands[operand] = resolved;
        }
        if (instruction->opcode == RCC_IR_LOAD) {
            if (instruction->volatile_access) {
                /* A volatile access is observable and may represent device
                 * state, so do not reuse ordinary loads across it. */
                context->block_load_count = 0u;
                ir_pass_clear_block_store_facts(context);
            } else if (instruction->result != RCC_IR_VALUE_NONE &&
                       instruction->operand_count == 1u) {
                RccIrInstruction* previous_load = NULL;
                RccIrValue address = instruction->operands[0];
                RccIrValue stored_value = RCC_IR_VALUE_NONE;
                bool direct_address =
                    ir_pass_value_is_direct_object(context, address) ||
                    (context->fresh_allocations &&
                     address < context->replacement_count &&
                     context->fresh_allocations[address]);
                if (!direct_address) {
                    /* An indirect read may observe a local through an alias
                     * or a derived pointer, so keep pending writes visible. */
                    ir_pass_clear_pending_stores(context);
                }
                if (ir_pass_value_is_direct_data_symbol(context, address) &&
                    context->has_stored_values[address]) {
                    RccIrValue candidate_value =
                        context->stored_values[address];
                    if (candidate_value < context->replacement_count &&
                        ir_pass_cse_store_fact_load_compatible(
                            context, instruction, address) &&
                        rcc_ir_type_equal(
                            context->function->value_types[candidate_value],
                            instruction->type)) {
                        stored_value = candidate_value;
                    }
                }
                if (stored_value == RCC_IR_VALUE_NONE) {
                    (void)ir_pass_cse_typed_store_value_for_load(
                        context, instruction, &stored_value);
                }
                if (stored_value != RCC_IR_VALUE_NONE) {
                    context->replacements[instruction->result] =
                        stored_value;
                    ir_pass_unlink_instruction(instruction);
                    ++context->stats->commoned_instructions;
                    ++context->stats->removed_instructions;
                } else {
                    if (direct_address) {
                        /* A differently typed read may observe bytes written
                         * by the pending store; do not discard that write. */
                        context->pending_stores[address] = NULL;
                    }
                    for (size_t load_index = context->block_load_count;
                         load_index != 0u; --load_index) {
                        RccIrInstruction* candidate_load =
                            context->block_loads[load_index - 1u];
                        if (candidate_load->operands[0] == address &&
                            rcc_ir_type_equal(candidate_load->type,
                                              instruction->type)) {
                            previous_load = candidate_load;
                            break;
                        }
                    }
                    if (previous_load) {
                        context->replacements[instruction->result] =
                            previous_load->result;
                        ir_pass_unlink_instruction(instruction);
                        ++context->stats->commoned_instructions;
                        ++context->stats->removed_instructions;
                    } else {
                        if (context->block_load_count >=
                            context->replacement_count) {
                            ir_pass_error(context->error, context->error_size,
                                          "SSA load-CSE table overflow");
                            context->failed = true;
                            return;
                        }
                        context->block_loads[
                            context->block_load_count++] = instruction;
                    }
                }
            }
            instruction = next;
            continue;
        }
        if (instruction->opcode == RCC_IR_ATOMIC_FETCH_ADD ||
            instruction->opcode == RCC_IR_ATOMIC_EXCHANGE ||
            instruction->opcode == RCC_IR_ATOMIC_COMPARE_EXCHANGE) {
            /* Atomic RMW may change any aliased memory and must remain
             * ordered with every observable load/store in this block. */
            context->block_load_count = 0u;
            ir_pass_clear_block_store_facts(context);
        } else if (instruction->opcode == RCC_IR_SIGNAL_FENCE ||
                   instruction->opcode == RCC_IR_X86_FENV) {
            /* These operations may observe or change memory through aliases. */
            context->block_load_count = 0u;
            ir_pass_clear_block_store_facts(context);
        } else if (instruction->opcode == RCC_IR_STORE) {
            size_t retained = 0u;
            size_t load_index;
            for (load_index = 0u;
                 load_index < context->block_load_count; ++load_index) {
                RccIrInstruction* prior_load =
                    context->block_loads[load_index];
                if (ir_pass_store_is_disjoint_from_load(
                        context, prior_load, instruction)) {
                    context->block_loads[retained++] = prior_load;
                }
            }
            context->block_load_count = retained;
            ir_pass_remove_dead_store(context, instruction);
            ir_pass_record_store_value(context, instruction);
        } else if (instruction->opcode == RCC_IR_CALL) {
            size_t retained = 0u;
            size_t load_index;
            uint64_t copy_bytes = 0u;
            uint64_t copied_value_byte_offset = 0u;
            RccIrValue copied_value = RCC_IR_VALUE_NONE;
            const Type* copied_access_type = NULL;
            bool is_memory_copy =
                ir_pass_cse_is_memory_copy_call(instruction);
            bool copy_size_known = is_memory_copy &&
                ir_pass_cse_memory_copy_length(
                    context, instruction, &copy_bytes);
            bool has_realloc_facts =
                ir_pass_cse_capture_realloc_facts(context, instruction);
            size_t realloc_fact_count = has_realloc_facts
                ? context->memory_value_fact_count : 0u;
            bool has_typed_copy_value =
                copy_size_known &&
                ir_pass_cse_copy_source_value(
                    context, instruction, copy_bytes, &copied_value,
                    &copied_access_type,
                    &copied_value_byte_offset);
            /* Standard memcpy/memmove write only the known destination byte
             * range.  Preserve loads proven outside that range; unknown calls
             * still invalidate every load. */
            for (load_index = 0u;
                 load_index < context->block_load_count; ++load_index) {
                RccIrInstruction* prior_load =
                    context->block_loads[load_index];
                if (ir_pass_cse_memory_copy_disjoint_from_load(
                        context, prior_load, instruction)) {
                    context->block_loads[retained++] = prior_load;
                }
            }
            context->block_load_count = retained;
            if (has_realloc_facts) {
                context->restrict_aliasing_valid = false;
                ir_pass_clear_block_store_facts(context);
                ir_pass_cse_restore_realloc_facts(
                    context, instruction->result, realloc_fact_count);
            } else if (is_memory_copy) {
                ir_pass_cse_invalidate_memory_copy_facts(
                    context, instruction, copy_size_known, copy_bytes);
                if (has_typed_copy_value) {
                    ir_pass_cse_record_memory_copy_value(
                        context, instruction, copy_bytes, copied_value,
                        copied_access_type, copied_value_byte_offset);
                }
            } else {
                /* Unknown calls can mutate any aliased object and invalidate
                 * restrict-root provenance. */
                context->restrict_aliasing_valid = false;
                ir_pass_clear_block_store_facts(context);
            }
        }
        if (!ir_pass_cse_candidate(instruction)) {
            instruction = next;
            continue;
        }
        for (available = context->available_count; available != 0u;
             --available) {
            RccIrInstruction* prior = context->available[available - 1u];
            if (ir_pass_cse_equal(prior, instruction)) {
                candidate = prior;
                break;
            }
        }
        if (candidate) {
            context->replacements[instruction->result] = candidate->result;
            ir_pass_unlink_instruction(instruction);
            ++context->stats->commoned_instructions;
            ++context->stats->removed_instructions;
        } else {
            if (context->available_count >= context->replacement_count) {
                ir_pass_error(context->error, context->error_size,
                              "SSA GVN availability table overflow");
                context->failed = true;
                return;
            }
            context->available[context->available_count++] = instruction;
        }
        instruction = next;
    }
    if (context->block_exit_facts &&
        context->block_exit_facts_valid &&
        !context->block_exit_facts_valid[block_index]) {
        if (!ir_pass_cse_capture_store_facts(
                context, &context->block_exit_facts[block_index])) {
            ir_pass_error(context->error, context->error_size,
                          "SSA GVN could not preserve block memory facts");
            context->failed = true;
            return;
        }
        context->block_exit_facts_valid[block_index] = true;
    }
    for (child = 0u; child < context->block_count; ++child) {
        if (context->dominator_children[
                block_index * context->block_count + child]) {
            ++child_count;
        }
    }
    if (child_count == 1u) {
        for (child = 0u; child < context->block_count; ++child) {
            if (!context->dominator_children[
                    block_index * context->block_count + child]) {
                continue;
            }
            ir_pass_common_block(context, child);
            if (context->failed) return;
            break;
        }
    } else if (child_count > 1u) {
        RccIrCseStoreFactSnapshot snapshot;
        if (!ir_pass_cse_capture_store_facts(context, &snapshot)) {
            ir_pass_error(context->error, context->error_size,
                          "SSA GVN could not preserve dominator memory facts");
            context->failed = true;
            return;
        }
        for (child = 0u; child < context->block_count; ++child) {
            if (!context->dominator_children[
                    block_index * context->block_count + child]) {
                continue;
            }
            ir_pass_common_block(context, child);
            if (context->failed) break;
            ir_pass_cse_restore_store_facts(context, &snapshot);
            if (context->failed) break;
        }
        ir_pass_cse_release_store_facts(&snapshot);
        if (context->failed) return;
    }
    context->available_count = saved_count;
    context->block_load_count = saved_load_count;
}

static RccIrValue ir_pass_cse_resolve_extended_value(
    const RccIrCseContext* context, RccIrValue value) {
    if (!context || value >= context->function->value_count) {
        return RCC_IR_VALUE_NONE;
    }
    if (value >= context->replacement_count) return value;
    return ir_pass_resolve(
        context->replacements, context->replacement_count, value);
}

static bool ir_pass_cse_join_predecessor_store_value(
    const RccIrCseContext* context, size_t predecessor_index,
    const RccIrInstruction* load,
    const RccIrCseMemoryLocation* load_location, uint64_t load_bytes,
    RccIrValue* value_out) {
    const RccIrCseStoreFactSnapshot* snapshot;
    if (!context || !load || !load_location || !value_out ||
        predecessor_index >= context->block_count ||
        !context->block_exit_facts || !context->block_exit_facts_valid ||
        !context->block_exit_facts_valid[predecessor_index]) {
        return false;
    }
    snapshot = &context->block_exit_facts[predecessor_index];
    for (size_t index = snapshot->store_count; index != 0u; --index) {
        const RccIrCseStoreFactSnapshotEntry* fact =
            &snapshot->stores[index - 1u];
        RccIrCseMemoryLocation write_location;
        RccIrInstruction* write = fact->instruction;
        uint64_t write_end;
        uint64_t load_end;
        RccIrValue value;
        bool compatible;
        if (!write ||
            !ir_pass_cse_memory_location(
                context, fact->address, 0u, &write_location) ||
            !write_location.valid || !write_location.byte_offset_known ||
            !ir_pass_value_is_unique_object(
                context, write_location.object)) {
            return false;
        }
        if (write_location.object != load_location->object) continue;
        if (fact->byte_count == 0u ||
            fact->byte_count > UINT64_MAX - write_location.byte_offset ||
            load_bytes > UINT64_MAX - load_location->byte_offset) {
            return false;
        }
        write_end = write_location.byte_offset + fact->byte_count;
        load_end = load_location->byte_offset + load_bytes;
        if (load_end <= write_location.byte_offset ||
            write_end <= load_location->byte_offset) {
            continue;
        }
        if (write_location.byte_offset != load_location->byte_offset ||
            fact->byte_count != load_bytes || !fact->has_value ||
            !fact->access_type || fact->access_type->is_volatile ||
            fact->access_type->is_atomic || write->volatile_access ||
            (!fact->is_copy && write->union_member_access) ||
            load->union_member_access || !load->source_access_type ||
            load->source_access_type->is_volatile ||
            load->source_access_type->is_atomic) {
            return false;
        }
        if (fact->is_copy) {
            compatible = !g_opts.cxx_mode &&
                !context->has_union_memory_access &&
                type_c_effective_alias_compatible(
                    load->source_access_type, fact->access_type);
        } else {
            compatible = ir_pass_cse_store_load_types_compatible(
                context, load, write);
        }
        if (!compatible) return false;
        value = ir_pass_cse_resolve_extended_value(context, fact->value);
        if (value >= context->function->value_count) return false;
        if (fact->value_byte_offset == 0u &&
            rcc_ir_type_equal(
                context->function->value_types[value], load->type)) {
            *value_out = value;
            return true;
        }
        return ir_pass_cse_character_value_from_constant(
            context, load, load_location, write_location.byte_offset,
            fact->byte_count, value, fact->value_byte_offset,
            fact->access_type, value_out);
    }
    for (size_t index = snapshot->memory_value_count; index != 0u; --index) {
        const RccIrCseMemoryValueFact* fact =
            &snapshot->memory_values[index - 1u];
        uint64_t fact_end;
        uint64_t load_end;
        RccIrValue value;
        if (fact->object != load_location->object) continue;
        if (fact->byte_count == 0u ||
            fact->byte_count > UINT64_MAX - fact->byte_offset ||
            load_bytes > UINT64_MAX - load_location->byte_offset) {
            return false;
        }
        fact_end = fact->byte_offset + fact->byte_count;
        load_end = load_location->byte_offset + load_bytes;
        if (load_end <= fact->byte_offset ||
            fact_end <= load_location->byte_offset) {
            continue;
        }
        value = ir_pass_cse_resolve_extended_value(context, fact->value);
        if (fact->byte_offset != load_location->byte_offset ||
            fact->byte_count != load_bytes || !fact->access_type ||
            fact->access_type->is_volatile || fact->access_type->is_atomic ||
            !type_c_effective_alias_compatible(
                load->source_access_type, fact->access_type) ||
            value >= context->function->value_count ||
            !rcc_ir_type_equal(
                context->function->value_types[value], load->type)) {
            return false;
        }
        *value_out = value;
        return true;
    }
    return false;
}

static void ir_pass_cse_replace_all_uses(
    RccIrFunction* function, RccIrValue old_value,
    RccIrValue replacement) {
    if (!function || old_value == RCC_IR_VALUE_NONE ||
        replacement == RCC_IR_VALUE_NONE) {
        return;
    }
    for (RccIrBlock* block = function->first_block; block;
         block = block->next) {
        for (RccIrInstruction* instruction = block->first;
             instruction; instruction = instruction->next) {
            for (size_t operand = 0u;
                 operand < instruction->operand_count; ++operand) {
                if (instruction->operands[operand] == old_value) {
                    instruction->operands[operand] = replacement;
                }
            }
            if (instruction->callee_value == old_value) {
                instruction->callee_value = replacement;
            }
        }
    }
}

static bool ir_pass_cse_cache_join_pointer_phi_location(
    RccIrCseContext* context, const RccIrInstruction* phi,
    const RccIrValue* incoming_values, size_t incoming_count) {
    RccIrCseMemoryLocation merged;
    bool same_object = true;
    bool same_offset = true;
    bool same_origin = true;
    const Decl* common_origin = NULL;
    bool common_origin_is_restrict = false;
    size_t old_count;
    size_t new_count;
    if (!context || !phi || !incoming_values || incoming_count == 0u ||
        phi->type.kind != RCC_IR_TYPE_POINTER) {
        return true;
    }
    old_count = context->memory_location_count;
    new_count = context->function->value_count;
    if (new_count > old_count) {
        RccIrCseMemoryLocation* grown = rcc_realloc(
            context->memory_locations,
            new_count * sizeof(*context->memory_locations));
        if (!grown) return false;
        context->memory_locations = grown;
        memset(&context->memory_locations[old_count], 0,
               (new_count - old_count) * sizeof(*context->memory_locations));
        context->memory_location_count = new_count;
    }
    memset(&context->memory_locations[phi->result], 0,
           sizeof(*context->memory_locations));
    context->memory_locations[phi->result].state = 2u;
    memset(&merged, 0, sizeof(merged));
    for (size_t index = 0u; index < incoming_count; ++index) {
        RccIrCseMemoryLocation location;
        if (!ir_pass_cse_memory_location(
                context, incoming_values[index], 0u, &location) ||
            !location.valid) {
            return true;
        }
        if (index == 0u) {
            merged = location;
            common_origin = location.restrict_origin;
            common_origin_is_restrict =
                location.restrict_origin_is_restrict;
            continue;
        }
        if (location.object != merged.object) same_object = false;
        if (!location.byte_offset_known || !merged.byte_offset_known ||
            location.byte_offset != merged.byte_offset) {
            same_offset = false;
        }
        if (location.restrict_origin != common_origin ||
            location.restrict_origin_is_restrict !=
                common_origin_is_restrict) {
            same_origin = false;
        }
    }
    if (!same_object &&
        (!same_origin || !common_origin ||
         !common_origin_is_restrict)) {
        return true;
    }
    if (same_object) {
        if (!same_offset) merged.byte_offset_known = false;
        merged.restrict_origin = same_origin ? common_origin : NULL;
        merged.restrict_origin_is_restrict =
            same_origin && common_origin_is_restrict;
    } else {
        merged.object = phi->result;
        merged.byte_offset = 0u;
        merged.byte_offset_known = true;
        merged.restrict_origin = common_origin;
        merged.restrict_origin_is_restrict = true;
    }
    merged.state = 2u;
    merged.valid = true;
    if (phi->result >= context->memory_location_count) return false;
    context->memory_locations[phi->result] = merged;
    return true;
}

static bool ir_pass_cse_forward_join_loads(
    RccIrCseContext* context, bool* changed_out) {
    if (changed_out) *changed_out = false;
    if (!context || !context->blocks || !context->predecessors ||
        context->has_union_memory_access || g_opts.cxx_mode) {
        return true;
    }
    for (size_t block_index = 0u;
         block_index < context->block_count; ++block_index) {
        size_t predecessor_count = 0u;
        for (size_t predecessor = 0u;
             predecessor < context->block_count; ++predecessor) {
            if (context->predecessors[
                    block_index * context->block_count + predecessor]) {
                ++predecessor_count;
            }
        }
        if (predecessor_count < 2u) continue;
        for (RccIrInstruction* load = context->blocks[block_index]->first;
             load;) {
            RccIrInstruction* next = load->next;
            RccIrCseMemoryLocation load_location;
            RccIrValue* incoming_values = NULL;
            uint64_t load_bytes;
            size_t incoming_count = 0u;
            bool valid = true;
            bool all_same = true;
            RccIrValue first_value = RCC_IR_VALUE_NONE;
            RccIrValue replacement_value = RCC_IR_VALUE_NONE;
            if (load->opcode != RCC_IR_LOAD || load->volatile_access ||
                load->union_member_access || !load->source_access_type ||
                load->source_access_type->is_volatile ||
                load->source_access_type->is_atomic ||
                load->operand_count != 1u ||
                !ir_pass_cse_memory_location(
                    context, load->operands[0], 0u, &load_location) ||
                !load_location.valid || !load_location.byte_offset_known ||
                !ir_pass_value_is_unique_object(
                    context, load_location.object) ||
                (load_bytes = ir_pass_cse_memory_access_bytes(
                     context, load, true)) == 0u ||
                load_bytes > UINT64_MAX - load_location.byte_offset ||
                (context->allocation_size_known[load_location.object] &&
                 (load_location.byte_offset >
                      context->allocation_sizes[load_location.object] ||
                  load_bytes > context->allocation_sizes[
                      load_location.object] - load_location.byte_offset))) {
                load = next;
                continue;
            }
            for (RccIrInstruction* before = context->blocks[block_index]->first;
                 before && before != load; before = before->next) {
                if (ir_pass_cse_instruction_clobbers_memory_range(
                        context, before, load_location.object,
                        load_location.byte_offset, load_bytes)) {
                    valid = false;
                    break;
                }
            }
            if (!valid || predecessor_count >
                    SIZE_MAX / sizeof(*incoming_values)) {
                load = next;
                continue;
            }
            incoming_values = rcc_alloc(
                predecessor_count * sizeof(*incoming_values));
            if (!incoming_values) return false;
            for (size_t predecessor = 0u;
                 predecessor < context->block_count; ++predecessor) {
                RccIrValue incoming;
                if (!context->predecessors[
                        block_index * context->block_count + predecessor]) {
                    continue;
                }
                if (!ir_pass_cse_join_predecessor_store_value(
                        context, predecessor, load, &load_location,
                        load_bytes, &incoming)) {
                    valid = false;
                    break;
                }
                incoming_values[incoming_count++] = incoming;
                if (first_value == RCC_IR_VALUE_NONE) first_value = incoming;
                else if (first_value != incoming) all_same = false;
            }
            if (!valid || incoming_count != predecessor_count) {
                rcc_free(incoming_values);
                load = next;
                continue;
            }
            if (all_same) {
                replacement_value = first_value;
                ir_pass_cse_replace_all_uses(
                    context->function, load->result, replacement_value);
            } else {
                RccIrInstruction* phi = ir_pass_insert_phi(
                    context->blocks[block_index], load->type,
                    context->predecessors, context->block_count);
                size_t value_index = 0u;
                if (!phi) {
                    rcc_free(incoming_values);
                    return false;
                }
                for (size_t predecessor = 0u;
                     predecessor < context->block_count; ++predecessor) {
                    if (!context->predecessors[
                            block_index * context->block_count + predecessor]) {
                        continue;
                    }
                    for (size_t operand = 0u;
                         operand < phi->target_count; ++operand) {
                        if (phi->targets[operand] == predecessor) {
                            phi->operands[operand] =
                                incoming_values[value_index];
                            break;
                        }
                    }
                    ++value_index;
                }
                if (!ir_pass_cse_cache_join_pointer_phi_location(
                        context, phi, incoming_values, incoming_count)) {
                    rcc_free(incoming_values);
                    return false;
                }
                ir_pass_cse_replace_all_uses(
                    context->function, load->result, phi->result);
                replacement_value = phi->result;
            }
            rcc_free(incoming_values);
            if (load->result < context->replacement_count) {
                context->replacements[load->result] = replacement_value;
            }
            ir_pass_unlink_instruction(load);
            ++context->stats->commoned_instructions;
            ++context->stats->removed_instructions;
            if (changed_out) *changed_out = true;
            load = next;
        }
    }
    return true;
}

static bool ir_pass_common_subexpressions(
    RccIrFunction* function, RccIrSimplifyStats* stats,
    char* error, size_t error_size) {
    RccIrBlock** blocks = NULL;
    bool* predecessors = NULL;
    bool* dominators = NULL;
    size_t* immediate = NULL;
    bool* children = NULL;
    RccIrCseContext context;
    bool result = false;
    size_t index;
    bool join_loads_forwarded = false;
    if (function->value_count == 0u) return true;
    memset(&context, 0, sizeof(context));
    if (!ir_pass_collect_blocks(function, &blocks, error, error_size) ||
        !ir_pass_build_cfg(blocks, function->block_count, &predecessors,
                           error, error_size) ||
        !ir_pass_compute_dominators(predecessors, function->block_count,
                                    &dominators, &immediate, &children,
                                    error, error_size)) {
        goto cleanup;
    }
    context.blocks = blocks;
    context.block_count = function->block_count;
    context.predecessors = predecessors;
    context.dominator_children = children;
    context.block_exit_facts = rcc_alloc(
        context.block_count * sizeof(*context.block_exit_facts));
    context.block_exit_facts_valid = rcc_alloc(
        context.block_count * sizeof(*context.block_exit_facts_valid));
    if (!context.block_exit_facts || !context.block_exit_facts_valid) {
        ir_pass_error(error, error_size,
                      "SSA GVN could not allocate block memory snapshots");
        goto cleanup;
    }
    memset(context.block_exit_facts, 0,
           context.block_count * sizeof(*context.block_exit_facts));
    for (index = 0u; index < context.block_count; ++index) {
        context.block_exit_facts_valid[index] = false;
    }
    context.available = rcc_alloc(
        function->value_count * sizeof(*context.available));
    context.block_loads = rcc_alloc(
        function->value_count * sizeof(*context.block_loads));
    context.direct_allocas = rcc_alloc(
        function->value_count * sizeof(*context.direct_allocas));
    context.direct_data_symbols = rcc_alloc(
        function->value_count * sizeof(*context.direct_data_symbols));
    context.fresh_allocations = rcc_alloc(
        function->value_count * sizeof(*context.fresh_allocations));
    context.allocation_size_known = rcc_alloc(
        function->value_count * sizeof(*context.allocation_size_known));
    context.allocation_sizes = rcc_alloc(
        function->value_count * sizeof(*context.allocation_sizes));
    context.stable_pointer_slots = rcc_alloc(
        function->value_count * sizeof(*context.stable_pointer_slots));
    context.stable_pointer_slot_values = rcc_alloc(
        function->value_count * sizeof(*context.stable_pointer_slot_values));
    context.alloca_definitions = rcc_alloc(
        function->value_count * sizeof(*context.alloca_definitions));
    context.value_definitions = rcc_alloc(
        function->value_count * sizeof(*context.value_definitions));
    context.memory_locations = rcc_alloc(
        function->value_count * sizeof(*context.memory_locations));
    context.memory_location_count = function->value_count;
    context.stored_values = rcc_alloc(
        function->value_count * sizeof(*context.stored_values));
    context.pending_stores = rcc_alloc(
        function->value_count * sizeof(*context.pending_stores));
    context.has_stored_values = rcc_alloc(
        function->value_count * sizeof(*context.has_stored_values));
    context.block_store_slots = rcc_alloc(
        function->value_count * sizeof(*context.block_store_slots));
    context.block_stores = rcc_alloc(
        function->value_count * sizeof(*context.block_stores));
    context.block_store_instructions = rcc_alloc(
        function->value_count * sizeof(*context.block_store_instructions));
    context.block_store_access_types = rcc_alloc(
        function->value_count * sizeof(*context.block_store_access_types));
    context.block_store_byte_counts = rcc_alloc(
        function->value_count * sizeof(*context.block_store_byte_counts));
    context.block_store_value_byte_offsets = rcc_alloc(
        function->value_count *
            sizeof(*context.block_store_value_byte_offsets));
    context.block_store_is_copy = rcc_alloc(
        function->value_count * sizeof(*context.block_store_is_copy));
    context.memory_value_facts = rcc_alloc(
        function->value_count * sizeof(*context.memory_value_facts));
    context.memory_value_fact_capacity = function->value_count;
    context.realloc_fact_buffer = rcc_alloc(
        function->value_count * sizeof(*context.realloc_fact_buffer));
    context.realloc_fact_buffer_capacity = function->value_count;
    context.function = function;
    context.restrict_aliasing_valid = true;
    context.has_union_memory_access = function->has_union_access;
    context.replacements = rcc_alloc(
        function->value_count * sizeof(*context.replacements));
    context.replacement_count = function->value_count;
    context.stats = stats;
    context.error = error;
    context.error_size = error_size;
    for (index = 0u; index < function->value_count; ++index) {
        context.direct_allocas[index] = false;
        context.direct_data_symbols[index] = false;
        context.fresh_allocations[index] = false;
        context.allocation_size_known[index] = false;
        context.allocation_sizes[index] = 0u;
        context.stable_pointer_slots[index] = false;
        context.stable_pointer_slot_values[index] = RCC_IR_VALUE_NONE;
        context.alloca_definitions[index] = NULL;
        context.value_definitions[index] = NULL;
        context.stored_values[index] = RCC_IR_VALUE_NONE;
        context.pending_stores[index] = NULL;
        context.has_stored_values[index] = false;
        context.block_store_slots[index] = false;
        context.block_store_instructions[index] = NULL;
        context.block_store_access_types[index] = NULL;
        context.block_store_byte_counts[index] = 0u;
        context.block_store_value_byte_offsets[index] = 0u;
        context.block_store_is_copy[index] = false;
        context.replacements[index] = RCC_IR_VALUE_NONE;
    }
    memset(context.memory_locations, 0,
           function->value_count * sizeof(*context.memory_locations));
    for (index = 0u; index < context.block_count; ++index) {
        RccIrInstruction* instruction = context.blocks[index]->first;
        while (instruction) {
            if (instruction->union_member_access) {
                context.has_union_memory_access = true;
            }
            if (instruction->result != RCC_IR_VALUE_NONE &&
                instruction->result < function->value_count) {
                context.value_definitions[instruction->result] = instruction;
                if (instruction->opcode == RCC_IR_CALL &&
                    instruction->type.kind == RCC_IR_TYPE_POINTER &&
                    ir_pass_cse_fresh_allocator(instruction->callee)) {
                    context.fresh_allocations[instruction->result] = true;
                }
            }
            if (instruction->opcode == RCC_IR_ALLOCA &&
                instruction->result != RCC_IR_VALUE_NONE) {
                context.direct_allocas[instruction->result] = true;
                context.alloca_definitions[instruction->result] = instruction;
            } else if (instruction->opcode == RCC_IR_SYMBOL_ADDRESS &&
                       instruction->result != RCC_IR_VALUE_NONE &&
                       !instruction->symbol_is_code &&
                       !instruction->symbol_is_tls &&
                       instruction->callee &&
                       instruction->callee[0] != '\0') {
                context.direct_data_symbols[instruction->result] = true;
            }
            instruction = instruction->next;
        }
    }
    for (index = 0u; index < function->value_count; ++index) {
        RccIrInstruction* allocation = context.value_definitions[index];
        uint64_t allocation_size;
        if (context.direct_allocas[index] && allocation &&
            allocation->immediate != 0u) {
            context.allocation_size_known[index] = true;
            context.allocation_sizes[index] = allocation->immediate;
        }
        if (context.fresh_allocations[index] && allocation &&
            ir_pass_cse_allocation_size(
                &context, allocation, &allocation_size)) {
            context.allocation_size_known[index] = true;
            context.allocation_sizes[index] = allocation_size;
        }
    }
    for (index = 0u; index < function->value_count; ++index) {
        RccIrValue parameter_value;
        if (ir_pass_cse_stable_pointer_parameter_slot(
                &context, (RccIrValue)index, &parameter_value)) {
            context.stable_pointer_slots[index] = true;
            context.stable_pointer_slot_values[index] = parameter_value;
        }
    }
    ir_pass_common_block(&context, 0u);
    if (context.failed) goto cleanup;
    if (!ir_pass_cse_forward_join_loads(
            &context, &join_loads_forwarded)) {
        ir_pass_error(error, error_size,
                      "SSA GVN could not forward memory loads at joins");
        goto cleanup;
    }
    if (!ir_pass_compact_values(
            function, context.replacements, context.replacement_count,
            error, error_size)) {
        goto cleanup;
    }
    result = true;
cleanup:
    if (context.block_exit_facts) {
        for (index = 0u; index < context.block_count; ++index) {
            ir_pass_cse_release_store_facts(
                &context.block_exit_facts[index]);
        }
    }
    rcc_free(context.block_exit_facts);
    rcc_free(context.block_exit_facts_valid);
    rcc_free(context.available);
    rcc_free(context.block_loads);
    rcc_free(context.direct_allocas);
    rcc_free(context.direct_data_symbols);
    rcc_free(context.fresh_allocations);
    rcc_free(context.allocation_size_known);
    rcc_free(context.allocation_sizes);
    rcc_free(context.stable_pointer_slots);
    rcc_free(context.stable_pointer_slot_values);
    rcc_free(context.alloca_definitions);
    rcc_free(context.value_definitions);
    rcc_free(context.memory_locations);
    rcc_free(context.stored_values);
    rcc_free(context.pending_stores);
    rcc_free(context.has_stored_values);
    rcc_free(context.block_store_slots);
    rcc_free(context.block_stores);
    rcc_free(context.block_store_instructions);
    rcc_free(context.block_store_access_types);
    rcc_free(context.block_store_byte_counts);
    rcc_free(context.block_store_value_byte_offsets);
    rcc_free(context.block_store_is_copy);
    rcc_free(context.memory_value_facts);
    rcc_free(context.realloc_fact_buffer);
    rcc_free(context.replacements);
    rcc_free(blocks);
    rcc_free(predecessors);
    rcc_free(dominators);
    rcc_free(immediate);
    rcc_free(children);
    if (result && join_loads_forwarded) {
        return ir_pass_common_subexpressions(
            function, stats, error, error_size);
    }
    return result;
}

static bool ir_pass_instruction_is_dead(const RccIrInstruction* instruction) {
    switch (instruction->opcode) {
        case RCC_IR_CONST_INT:
        case RCC_IR_ADD:
        case RCC_IR_SUB:
        case RCC_IR_MUL:
        case RCC_IR_UDIV:
        case RCC_IR_SDIV:
        case RCC_IR_UREM:
        case RCC_IR_SREM:
        case RCC_IR_AND:
        case RCC_IR_OR:
        case RCC_IR_XOR:
        case RCC_IR_SHL:
        case RCC_IR_LSHR:
        case RCC_IR_ASHR:
        case RCC_IR_FADD:
        case RCC_IR_FSUB:
        case RCC_IR_FMUL:
        case RCC_IR_FDIV:
        case RCC_IR_FCMP:
        case RCC_IR_SITOFP:
        case RCC_IR_FPTOSI:
        case RCC_IR_FPTRUNC:
        case RCC_IR_ICMP:
        case RCC_IR_TRUNC:
        case RCC_IR_ZEXT:
        case RCC_IR_SEXT:
        case RCC_IR_FPEXT:
        case RCC_IR_PTR_TO_INT:
        case RCC_IR_INT_TO_PTR:
        case RCC_IR_BITCAST:
        case RCC_IR_PHI:
        case RCC_IR_SELECT:
        case RCC_IR_ALLOCA:
        case RCC_IR_STACK_SAVE:
        case RCC_IR_STACK_RESTORE:
        case RCC_IR_DYNAMIC_ALLOCA:
        case RCC_IR_FRAME_ADDRESS:
        case RCC_IR_GEP:
        case RCC_IR_SYMBOL_ADDRESS:
            return true;
        case RCC_IR_LOAD:
        case RCC_IR_STORE:
        case RCC_IR_ATOMIC_FETCH_ADD:
        case RCC_IR_ATOMIC_EXCHANGE:
        case RCC_IR_ATOMIC_COMPARE_EXCHANGE:
        case RCC_IR_CALL:
        case RCC_IR_CAPTURE_RETURN_PAIR:
        case RCC_IR_FRINT:
        case RCC_IR_BRANCH:
        case RCC_IR_COND_BRANCH:
        case RCC_IR_RETURN:
        case RCC_IR_PREFETCH:
        case RCC_IR_UNREACHABLE:
        case RCC_IR_SIGNAL_FENCE:
        case RCC_IR_X86_FENV:
            return false;
    }
    return false;
}

static bool ir_pass_remove_dead_instructions(
    RccIrFunction* function, RccIrSimplifyStats* stats,
    char* error, size_t error_size) {
    bool changed = true;
    while (changed) {
        size_t* uses;
        RccIrBlock* block;
        changed = false;
        if (function->value_count == 0u) break;
        uses = rcc_alloc(function->value_count * sizeof(*uses));
        for (block = function->first_block; block; block = block->next) {
            RccIrInstruction* instruction;
            for (instruction = block->first; instruction;
                 instruction = instruction->next) {
                size_t operand;
                for (operand = 0u; operand < instruction->operand_count;
                     ++operand) {
                    if (instruction->operands[operand] >=
                        function->value_count) {
                        rcc_free(uses);
                        return ir_pass_error(
                            error, error_size,
                            "SSA simplification found an invalid use");
                    }
                    ++uses[instruction->operands[operand]];
                }
                if (instruction->callee_value != RCC_IR_VALUE_NONE) {
                    if (instruction->callee_value >= function->value_count) {
                        rcc_free(uses);
                        return ir_pass_error(
                            error, error_size,
                            "SSA simplification found an invalid call target");
                    }
                    ++uses[instruction->callee_value];
                }
            }
        }
        for (block = function->first_block; block; block = block->next) {
            RccIrInstruction* instruction = block->first;
            while (instruction) {
                RccIrInstruction* next = instruction->next;
                if (instruction->result != RCC_IR_VALUE_NONE &&
                    uses[instruction->result] == 0u &&
                    ir_pass_instruction_is_dead(instruction)) {
                    ir_pass_unlink_instruction(instruction);
                    ++stats->removed_instructions;
                    changed = true;
                }
                instruction = next;
            }
        }
        rcc_free(uses);
    }
    return ir_pass_compact_values(function, NULL, 0u, error, error_size);
}

static void ir_pass_detach_instruction(RccIrInstruction* instruction) {
    RccIrBlock* block;
    if (!instruction || !instruction->block) return;
    block = instruction->block;
    if (instruction->previous) {
        instruction->previous->next = instruction->next;
    } else {
        block->first = instruction->next;
    }
    if (instruction->next) {
        instruction->next->previous = instruction->previous;
    } else {
        block->last = instruction->previous;
    }
    instruction->previous = NULL;
    instruction->next = NULL;
    instruction->block = NULL;
}

static void ir_pass_insert_before_terminator(
    RccIrBlock* block, RccIrInstruction* instruction) {
    RccIrInstruction* terminator;
    if (!block || !instruction || !block->last) return;
    terminator = block->last;
    instruction->block = block;
    instruction->next = terminator;
    instruction->previous = terminator->previous;
    if (terminator->previous) {
        terminator->previous->next = instruction;
    } else {
        block->first = instruction;
    }
    terminator->previous = instruction;
}

static const RccIrInstruction* ir_pass_find_definition(
    const RccIrFunction* function, RccIrValue value) {
    const RccIrBlock* block;
    if (!function || value == RCC_IR_VALUE_NONE) return NULL;
    for (block = function->first_block; block; block = block->next) {
        const RccIrInstruction* instruction;
        for (instruction = block->first; instruction;
             instruction = instruction->next) {
            if (instruction->result == value) return instruction;
        }
    }
    return NULL;
}

static bool ir_pass_constant_operand(
    const RccIrFunction* function, RccIrValue value, uint64_t* immediate_out) {
    const RccIrInstruction* definition =
        ir_pass_find_definition(function, value);
    if (!definition || definition->opcode != RCC_IR_CONST_INT) return false;
    if (immediate_out) *immediate_out = definition->immediate;
    return true;
}

static RccIrInstruction* ir_pass_insert_before(
    RccIrInstruction* anchor, RccIrOpcode opcode, RccIrType type,
    const RccIrValue* operands, size_t operand_count) {
    RccIrInstruction* inserted;
    RccIrBlock* block;
    if (!anchor || !anchor->block) return NULL;
    block = anchor->block;
    inserted = rcc_ir_append(block, opcode, type, operands, operand_count,
                             NULL, 0u);
    if (!inserted) return NULL;
    ir_pass_detach_instruction(inserted);
    inserted->block = block;
    inserted->previous = anchor->previous;
    inserted->next = anchor;
    if (anchor->previous) anchor->previous->next = inserted;
    else block->first = inserted;
    anchor->previous = inserted;
    return inserted;
}

static RccIrValue ir_pass_insert_integer_constant_before(
    RccIrInstruction* anchor, RccIrType type, uint64_t value) {
    RccIrInstruction* constant = ir_pass_insert_before(
        anchor, RCC_IR_CONST_INT, type, NULL, 0u);
    if (!constant) return RCC_IR_VALUE_NONE;
    rcc_ir_set_immediate(constant, value);
    return constant->result;
}

static RccIrInstruction* ir_pass_insert_binary_before(
    RccIrInstruction* anchor, RccIrOpcode opcode, RccIrType type,
    RccIrValue left, RccIrValue right) {
    RccIrValue operands[] = {left, right};
    return ir_pass_insert_before(anchor, opcode, type, operands, 2u);
}

static void ir_pass_rewrite_binary(
    RccIrInstruction* instruction, RccIrOpcode opcode,
    RccIrValue left, RccIrValue right) {
    RccIrValue* operands = rcc_alloc(2u * sizeof(*operands));
    operands[0] = left;
    operands[1] = right;
    rcc_free(instruction->operands);
    instruction->operands = operands;
    instruction->operand_count = 2u;
    instruction->opcode = opcode;
}

static bool ir_pass_reduce_unsigned_power_of_two_division(
    RccIrFunction* function, RccIrSimplifyStats* stats,
    char* error, size_t error_size) {
    RccIrBlock* block;
    /* Unsigned division rounds down directly, so a nonzero power-of-two
     * divisor is exactly a logical shift or low-bit mask. */
    for (block = function->first_block; block; block = block->next) {
        RccIrInstruction* instruction = block->first;
        while (instruction) {
            RccIrInstruction* next = instruction->next;
            uint64_t encoded_divisor;
            uint64_t divisor;
            uint64_t shift_count = 0u;
            uint64_t mask;
            uint16_t width;
            RccIrValue replacement_constant;
            RccIrOpcode replacement_opcode;

            if ((instruction->opcode != RCC_IR_UDIV &&
                 instruction->opcode != RCC_IR_UREM) ||
                instruction->result == RCC_IR_VALUE_NONE ||
                instruction->operand_count != 2u ||
                instruction->type.kind != RCC_IR_TYPE_INTEGER ||
                !ir_pass_constant_operand(
                    function, instruction->operands[1], &encoded_divisor)) {
                instruction = next;
                continue;
            }
            width = instruction->type.bit_width;
            if (width < 8u || width > 64u) {
                instruction = next;
                continue;
            }
            mask = ir_pass_integer_mask(width);
            divisor = encoded_divisor & mask;
            if (divisor <= 1u || (divisor & (divisor - 1u)) != 0u) {
                instruction = next;
                continue;
            }
            while ((divisor >> shift_count) > 1u) ++shift_count;
            if (shift_count == 0u || shift_count >= width) {
                instruction = next;
                continue;
            }
            if (function->value_count >= (size_t)UINT32_MAX) {
                instruction = next;
                continue;
            }
            replacement_opcode = instruction->opcode == RCC_IR_UDIV
                ? RCC_IR_LSHR : RCC_IR_AND;
            replacement_constant = ir_pass_insert_integer_constant_before(
                instruction, instruction->type,
                replacement_opcode == RCC_IR_LSHR
                    ? shift_count : divisor - 1u);
            if (replacement_constant == RCC_IR_VALUE_NONE) {
                return ir_pass_error(
                    error, error_size,
                    "SSA unsigned-division reduction could not create its constant");
            }
            ir_pass_rewrite_binary(
                instruction, replacement_opcode,
                instruction->operands[0], replacement_constant);
            if (stats) ++stats->folded_instructions;
            instruction = next;
        }
    }
    return true;
}

static bool ir_pass_reduce_signed_power_of_two_division(
    RccIrFunction* function, RccIrSimplifyStats* stats,
    char* error, size_t error_size) {
    RccIrBlock* block;
    for (block = function->first_block; block; block = block->next) {
        RccIrInstruction* instruction = block->first;
        while (instruction) {
            RccIrInstruction* next = instruction->next;
            uint64_t encoded_divisor;
            uint64_t divisor_magnitude;
            uint64_t bias_mask;
            uint64_t shift_count = 0u;
            int64_t divisor;
            uint16_t width;
            bool negative;
            RccIrValue dividend;
            RccIrValue sign_shift;
            RccIrValue mask;
            RccIrValue shift;
            RccIrInstruction* sign;
            RccIrInstruction* bias;
            RccIrInstruction* adjusted;
            RccIrInstruction* quotient;

            if ((instruction->opcode != RCC_IR_SDIV &&
                 instruction->opcode != RCC_IR_SREM) ||
                instruction->result == RCC_IR_VALUE_NONE ||
                instruction->operand_count != 2u ||
                instruction->type.kind != RCC_IR_TYPE_INTEGER ||
                !ir_pass_constant_operand(
                    function, instruction->operands[1], &encoded_divisor)) {
                instruction = next;
                continue;
            }
            width = instruction->type.bit_width;
            if (width < 8u || width > 64u) {
                instruction = next;
                continue;
            }
            divisor = ir_pass_signed_value(encoded_divisor, width);
            if (divisor == 0 || divisor == 1 || divisor == -1) {
                instruction = next;
                continue;
            }
            if (divisor == INT64_MIN) {
                divisor_magnitude = UINT64_C(1) << 63u;
            } else {
                divisor_magnitude = divisor < 0
                    ? (uint64_t)(-divisor) : (uint64_t)divisor;
            }
            if ((divisor_magnitude & (divisor_magnitude - 1u)) != 0u) {
                instruction = next;
                continue;
            }
            while ((divisor_magnitude >> shift_count) > 1u) {
                ++shift_count;
            }
            if (shift_count == 0u || shift_count >= width) {
                instruction = next;
                continue;
            }
            /* Keep the original operation intact if the SSA value namespace
             * cannot hold the bounded expansion. */
            if (function->value_count > (size_t)UINT32_MAX - 8u) {
                instruction = next;
                continue;
            }
            negative = divisor < 0;
            dividend = instruction->operands[0];
            bias_mask = (UINT64_C(1) << shift_count) - 1u;
            sign_shift = ir_pass_insert_integer_constant_before(
                instruction, instruction->type, width - 1u);
            mask = ir_pass_insert_integer_constant_before(
                instruction, instruction->type, bias_mask);
            shift = ir_pass_insert_integer_constant_before(
                instruction, instruction->type, shift_count);
            if (sign_shift == RCC_IR_VALUE_NONE ||
                mask == RCC_IR_VALUE_NONE || shift == RCC_IR_VALUE_NONE) {
                return ir_pass_error(
                    error, error_size,
                    "SSA signed-division reduction could not create constants");
            }
            sign = ir_pass_insert_binary_before(
                instruction, RCC_IR_ASHR, instruction->type,
                dividend, sign_shift);
            if (!sign) {
                return ir_pass_error(
                    error, error_size,
                    "SSA signed-division reduction could not create sign value");
            }
            bias = ir_pass_insert_binary_before(
                instruction, RCC_IR_AND, instruction->type,
                sign->result, mask);
            if (!bias) {
                return ir_pass_error(
                    error, error_size,
                    "SSA signed-division reduction could not create bias");
            }
            adjusted = ir_pass_insert_binary_before(
                instruction, RCC_IR_ADD, instruction->type,
                dividend, bias->result);
            if (!adjusted) {
                return ir_pass_error(
                    error, error_size,
                    "SSA signed-division reduction could not create adjusted value");
            }

            if (instruction->opcode == RCC_IR_SDIV && !negative) {
                ir_pass_rewrite_binary(
                    instruction, RCC_IR_ASHR, adjusted->result, shift);
            } else {
                quotient = ir_pass_insert_binary_before(
                    instruction, RCC_IR_ASHR, instruction->type,
                    adjusted->result, shift);
                if (!quotient) {
                    return ir_pass_error(
                        error, error_size,
                        "SSA signed-division reduction could not create quotient");
                }
                if (instruction->opcode == RCC_IR_SDIV) {
                    RccIrValue zero =
                        ir_pass_insert_integer_constant_before(
                            instruction, instruction->type, 0u);
                    if (zero == RCC_IR_VALUE_NONE) {
                        return ir_pass_error(
                            error, error_size,
                            "SSA signed-division reduction could not create zero");
                    }
                    ir_pass_rewrite_binary(
                        instruction, RCC_IR_SUB, zero, quotient->result);
                } else {
                    RccIrInstruction* scaled = ir_pass_insert_binary_before(
                        instruction, RCC_IR_SHL, instruction->type,
                        quotient->result, shift);
                    if (!scaled) {
                        return ir_pass_error(
                            error, error_size,
                            "SSA signed-remainder reduction could not scale quotient");
                    }
                    ir_pass_rewrite_binary(
                        instruction, RCC_IR_SUB, dividend, scaled->result);
                }
            }
            if (stats) ++stats->folded_instructions;
            instruction = next;
        }
    }
    return true;
}

static bool ir_pass_licm_candidate(
    const RccIrFunction* function, const RccIrInstruction* instruction) {
    uint64_t immediate;
    if (!instruction || instruction->result == RCC_IR_VALUE_NONE ||
        instruction->target_count != 0u ||
        instruction->opcode == RCC_IR_CONST_INT) {
        return false;
    }
    /*
     * LICM may execute a candidate even when the loop takes no iterations.
     * Do not speculate operations whose defined C/IR execution depends on a
     * runtime precondition: a non-zero divisor or an in-range shift count.
     * GVN can still use these instructions after their original execution
     * point; this restriction is specific to moving them before the loop.
     */
    switch (instruction->opcode) {
        case RCC_IR_FPTRUNC:
        case RCC_IR_FPTOSI:
        case RCC_IR_FRINT:
            /*
             * Narrowing float conversion can overflow, and floating-to-
             * integer conversion can be invalid for NaN or out-of-range
             * input. Without range proofs, moving either before a loop could
             * evaluate it when the loop executes zero times.
             */
            return false;
        case RCC_IR_UDIV:
        case RCC_IR_UREM:
            return instruction->operand_count == 2u &&
                ir_pass_constant_operand(
                    function, instruction->operands[1], &immediate) &&
                immediate != 0u;
        case RCC_IR_SDIV:
        case RCC_IR_SREM:
            /* A signed -1 divisor can still overflow for INT_MIN. */
            if (instruction->operand_count != 2u ||
                !ir_pass_constant_operand(
                    function, instruction->operands[1], &immediate)) {
                return false;
            }
            if (instruction->type.bit_width >= 64u) {
                return immediate != 0u && immediate != UINT64_MAX;
            }
            return immediate != 0u &&
                immediate != ((UINT64_C(1) << instruction->type.bit_width) -
                               UINT64_C(1));
        case RCC_IR_LSHR:
        case RCC_IR_ASHR:
        case RCC_IR_SHL:
            return instruction->operand_count == 2u &&
                instruction->type.bit_width != 0u &&
                ir_pass_constant_operand(
                    function, instruction->operands[1], &immediate) &&
                immediate < instruction->type.bit_width;
        default:
            break;
    }
    return ir_pass_cse_candidate(instruction);
}

static bool ir_pass_licm_initialized_local_load(
    const RccIrFunction* function, const RccIrInstruction* load,
    RccIrBlock** blocks, size_t block_count, const bool* dominators,
    const size_t* definition_blocks,
    RccIrInstruction* const* definitions, const bool* loop,
    size_t preheader) {
    RccIrValue address;
    RccIrInstruction* allocation;
    RccIrInstruction* initializing_store = NULL;
    const Type* source_load_type;
    bool c_declared_type_aliasing = false;
    size_t address_block;
    size_t store_count = 0u;
    size_t block_index;
    size_t load_bytes;

    if (!function || !load || load->opcode != RCC_IR_LOAD ||
        load->result == RCC_IR_VALUE_NONE || load->volatile_access ||
        load->operand_count != 1u || !blocks || !dominators ||
        !definition_blocks || !loop || preheader >= block_count ||
        (load->type.kind != RCC_IR_TYPE_INTEGER &&
         load->type.kind != RCC_IR_TYPE_FLOAT) ||
        load->type.bit_width == 0u || load->type.bit_width > 64u) {
        return false;
    }
    address = load->operands[0];
    if (address >= function->value_count) return false;
    address_block = definition_blocks[address];
    if (address_block == SIZE_MAX || address_block >= block_count ||
        loop[address_block] ||
        !dominators[preheader * block_count + address_block]) {
        return false;
    }
    allocation = definitions[address];
    if (!allocation || allocation->opcode != RCC_IR_ALLOCA) return false;
    source_load_type = load->source_access_type;
    if (!g_opts.cxx_mode && source_load_type &&
        allocation->source_declaration) {
        const Decl* declaration =
            (const Decl*)allocation->source_declaration;
        if (!declaration || declaration->kind != DECL_VAR ||
            !ir_pass_c_declared_scalar_object(declaration->type) ||
            source_load_type->is_atomic ||
            !type_c_effective_alias_compatible(
                declaration->type, source_load_type)) {
            return false;
        }
        c_declared_type_aliasing = true;
    }
    load_bytes = ((size_t)load->type.bit_width + 7u) / 8u;
    if (allocation->immediate < load_bytes) return false;

    /* Only allow a direct, non-escaping stack object. Any derived pointer,
     * call, atomic access, or other use could introduce an aliasing write. */
    for (block_index = 0u; block_index < block_count; ++block_index) {
        RccIrInstruction* instruction;
        for (instruction = blocks[block_index]->first; instruction;
             instruction = instruction->next) {
            if (instruction == allocation) continue;
            if (instruction->opcode == RCC_IR_LOAD &&
                instruction->operand_count == 1u &&
                instruction->operands[0] == address) {
                if (instruction->volatile_access ||
                    !rcc_ir_type_equal(instruction->type, load->type)) {
                    return false;
                }
                continue;
            }
            if (instruction->opcode == RCC_IR_STORE &&
                instruction->operand_count == 2u &&
                instruction->operands[1] == address) {
                RccIrValue stored_value = instruction->operands[0];
                size_t store_block = instruction->block
                    ? instruction->block->id : SIZE_MAX;
                if (c_declared_type_aliasing &&
                    instruction->source_access_type &&
                    !type_c_effective_alias_compatible(
                        source_load_type,
                        instruction->source_access_type)) {
                    continue;
                }
                if (instruction->volatile_access ||
                    stored_value >= function->value_count ||
                    !rcc_ir_type_equal(
                        function->value_types[stored_value], load->type) ||
                    store_block >= block_count || loop[store_block] ||
                    !dominators[preheader * block_count + store_block] ||
                    ++store_count != 1u) {
                    return false;
                }
                initializing_store = instruction;
                continue;
            }
            for (size_t operand = 0u;
                 operand < instruction->operand_count; ++operand) {
                if (instruction->operands[operand] == address) return false;
            }
            if (instruction->callee_value == address) return false;
        }
    }
    /* Hoisting is only valid if the object is initialized on every path to
     * the preheader. Requiring one dominating store also avoids path-sensitive
     * alias and reaching-definition analysis here. */
    return store_count == 1u && initializing_store != NULL;
}

static bool ir_pass_licm_candidate_for_loop(
    const RccIrFunction* function, const RccIrInstruction* instruction,
    RccIrBlock** blocks, size_t block_count, const bool* dominators,
    const size_t* definition_blocks,
    RccIrInstruction* const* definitions, const bool* loop,
    size_t preheader, uint8_t* local_load_eligibility) {
    RccIrValue address;
    bool eligible;
    if (ir_pass_licm_candidate(function, instruction)) return true;
    if (!function || !instruction ||
        instruction->opcode != RCC_IR_LOAD ||
        instruction->operand_count != 1u ||
        !local_load_eligibility) {
        return false;
    }
    address = instruction->operands[0];
    if (address >= function->value_count) return false;
    if (local_load_eligibility[address] != 0u) {
        return local_load_eligibility[address] == 1u;
    }
    eligible = ir_pass_licm_initialized_local_load(
        function, instruction, blocks, block_count, dominators,
        definition_blocks, definitions, loop, preheader);
    local_load_eligibility[address] = eligible ? 1u : 2u;
    return eligible;
}

static bool ir_pass_loop_has_hoistable_invariant(
    const RccIrFunction* function, RccIrBlock** blocks,
    size_t block_count, const bool* dominators, const size_t* definitions,
    const bool* loop, size_t header, const bool* predecessors,
    size_t value_count) {
    size_t outside_predecessors = 0u;
    size_t predecessor;
    if (!function || !blocks || !dominators || !definitions || !loop ||
        !predecessors || header >= block_count) {
        return false;
    }
    for (predecessor = 0u; predecessor < block_count; ++predecessor) {
        if (predecessors[header * block_count + predecessor] &&
            !loop[predecessor]) {
            ++outside_predecessors;
        }
    }
    if (outside_predecessors < 2u) return false;
    for (size_t block_index = 0u; block_index < block_count; ++block_index) {
        if (!loop[block_index]) continue;
        for (RccIrInstruction* instruction = blocks[block_index]->first;
             instruction; instruction = instruction->next) {
            bool invariant = true;
            if (!ir_pass_licm_candidate(function, instruction)) continue;
            for (size_t operand = 0u;
                 operand < instruction->operand_count; ++operand) {
                RccIrValue value = instruction->operands[operand];
                size_t definition;
                if (value >= value_count) {
                    invariant = false;
                    break;
                }
                definition = definitions[value];
                if (definition == SIZE_MAX) continue;
                if (loop[definition]) {
                    invariant = false;
                    break;
                }
                for (predecessor = 0u; predecessor < block_count;
                     ++predecessor) {
                    if (predecessors[header * block_count + predecessor] &&
                        !loop[predecessor] &&
                        !dominators[predecessor * block_count + definition]) {
                        invariant = false;
                        break;
                    }
                }
                if (!invariant) break;
            }
            if (invariant) return true;
        }
    }
    return false;
}

static bool ir_pass_split_loop_preheader(
    RccIrFunction* function, RccIrBlock** blocks, size_t block_count,
    const bool* dominators, const size_t* definitions, const bool* loop,
    size_t header, const bool* predecessors, size_t value_count,
    bool* created_out, char* error, size_t error_size) {
    RccIrBlock* preheader;
    RccIrInstruction* branch;
    RccIrBlockId header_id;
    size_t outside_predecessor_count = 0u;
    size_t new_preheader_phis = 0u;
    if (created_out) *created_out = false;
    if (!function || !blocks || !predecessors || header >= block_count) {
        return ir_pass_error(error, error_size,
                             "SSA LICM cannot split an invalid loop header");
    }
    if (function->block_count >= UINT32_MAX ||
        !ir_pass_loop_has_hoistable_invariant(
            function, blocks, block_count, dominators, definitions, loop,
            header, predecessors, value_count)) {
        return true;
    }
    for (size_t predecessor = 0u; predecessor < block_count; ++predecessor) {
        if (predecessors[header * block_count + predecessor] &&
            !loop[predecessor]) {
            ++outside_predecessor_count;
        }
    }
    for (RccIrInstruction* phi = blocks[header]->first;
         phi && phi->opcode == RCC_IR_PHI; phi = phi->next) {
        size_t external_inputs = 0u;
        RccIrValue first_external_value = RCC_IR_VALUE_NONE;
        bool external_values_match = true;
        for (size_t incoming = 0u; incoming < phi->target_count; ++incoming) {
            RccIrBlockId predecessor = phi->targets[incoming];
            if (predecessor >= block_count) {
                return ir_pass_error(error, error_size,
                                     "SSA LICM found an invalid header phi edge");
            }
            if (!loop[predecessor]) {
                if (external_inputs == 0u) {
                    first_external_value = phi->operands[incoming];
                } else if (phi->operands[incoming] !=
                           first_external_value) {
                    external_values_match = false;
                }
                ++external_inputs;
            }
        }
        if (external_inputs != outside_predecessor_count) {
            return ir_pass_error(
                error, error_size,
                "SSA LICM header phi does not cover every external entry");
        }
        for (size_t predecessor = 0u; predecessor < block_count;
             ++predecessor) {
            size_t matching_inputs = 0u;
            if (!predecessors[header * block_count + predecessor] ||
                loop[predecessor]) {
                continue;
            }
            for (size_t incoming = 0u; incoming < phi->target_count;
                 ++incoming) {
                if (phi->targets[incoming] == predecessor) {
                    ++matching_inputs;
                }
            }
            if (matching_inputs != 1u) {
                return ir_pass_error(
                    error, error_size,
                    "SSA LICM header phi has a duplicate or missing entry");
            }
        }
        if (!external_values_match) ++new_preheader_phis;
    }
    if (outside_predecessor_count > SIZE_MAX / sizeof(RccIrValue) ||
        outside_predecessor_count > SIZE_MAX / sizeof(RccIrBlockId) ||
        function->value_count > UINT32_MAX ||
        new_preheader_phis > UINT32_MAX - function->value_count) {
        return true;
    }
    header_id = blocks[header]->id;
    preheader = rcc_ir_block_add(function, "licm.preheader");
    if (!preheader) {
        return ir_pass_error(error, error_size,
                             "SSA LICM could not allocate a loop preheader");
    }
    for (RccIrInstruction* phi = blocks[header]->first;
         phi && phi->opcode == RCC_IR_PHI; phi = phi->next) {
        RccIrValue* incoming_values;
        RccIrBlockId* incoming_blocks;
        RccIrValue merged_value = RCC_IR_VALUE_NONE;
        size_t incoming_count = 0u;
        size_t write_index = 0u;
        bool values_match = true;
        bool emitted_preheader_input = false;
        incoming_values = rcc_alloc(
            outside_predecessor_count * sizeof(*incoming_values));
        incoming_blocks = rcc_alloc(
            outside_predecessor_count * sizeof(*incoming_blocks));
        for (size_t incoming = 0u; incoming < phi->target_count; ++incoming) {
            RccIrBlockId predecessor = phi->targets[incoming];
            if (loop[predecessor]) continue;
            incoming_values[incoming_count] = phi->operands[incoming];
            incoming_blocks[incoming_count] = predecessor;
            if (incoming_count == 0u) {
                merged_value = phi->operands[incoming];
            } else if (phi->operands[incoming] != merged_value) {
                values_match = false;
            }
            ++incoming_count;
        }
        if (incoming_count != outside_predecessor_count) {
            rcc_free(incoming_blocks);
            rcc_free(incoming_values);
            return ir_pass_error(
                error, error_size,
                "SSA LICM header phi changed during preheader synthesis");
        }
        if (!values_match) {
            RccIrInstruction* preheader_phi = rcc_ir_append(
                preheader, RCC_IR_PHI, phi->type, incoming_values,
                incoming_count, incoming_blocks, incoming_count);
            if (!preheader_phi) {
                rcc_free(incoming_blocks);
                rcc_free(incoming_values);
                rcc_fatal("SSA LICM failed to merge header phi inputs");
                return false;
            }
            merged_value = preheader_phi->result;
        }
        rcc_free(incoming_blocks);
        rcc_free(incoming_values);
        for (size_t incoming = 0u; incoming < phi->target_count; ++incoming) {
            RccIrBlockId predecessor = phi->targets[incoming];
            if (!loop[predecessor]) {
                if (!emitted_preheader_input) {
                    phi->operands[write_index] = merged_value;
                    phi->targets[write_index] = preheader->id;
                    ++write_index;
                    emitted_preheader_input = true;
                }
                continue;
            }
            phi->operands[write_index] = phi->operands[incoming];
            phi->targets[write_index] = predecessor;
            ++write_index;
        }
        phi->operand_count = write_index;
        phi->target_count = write_index;
    }
    branch = rcc_ir_append(preheader, RCC_IR_BRANCH, rcc_ir_type_void(),
                           NULL, 0u, &header_id, 1u);
    if (!branch) {
        rcc_fatal("SSA LICM failed to terminate its new preheader");
        return false;
    }
    for (size_t predecessor = 0u; predecessor < block_count; ++predecessor) {
        RccIrInstruction* terminator;
        if (!predecessors[header * block_count + predecessor] ||
            loop[predecessor]) {
            continue;
        }
        terminator = blocks[predecessor]->last;
        for (size_t target = 0u;
             terminator && target < terminator->target_count; ++target) {
            if (terminator->targets[target] == header_id) {
                terminator->targets[target] = preheader->id;
            }
        }
    }
    if (created_out) *created_out = true;
    return true;
}

static bool ir_pass_licm(
    RccIrFunction* function, size_t* hoisted_out,
    char* error, size_t error_size) {
    RccIrBlock** blocks = NULL;
    bool* predecessors = NULL;
    bool* dominators = NULL;
    size_t* immediate = NULL;
    bool* children = NULL;
    size_t* definition_blocks = NULL;
    RccIrInstruction** definitions = NULL;
    uint8_t* local_load_eligibility = NULL;
    bool* loop = NULL;
    size_t* stack = NULL;
    size_t block_count;
    size_t value_count;
    size_t source;
    size_t index;
    bool restart_requested;
    bool result = false;

    if (hoisted_out) *hoisted_out = 0u;
restart:
    blocks = NULL;
    predecessors = NULL;
    dominators = NULL;
    immediate = NULL;
    children = NULL;
    definition_blocks = NULL;
    definitions = NULL;
    local_load_eligibility = NULL;
    loop = NULL;
    stack = NULL;
    restart_requested = false;
    result = false;
    if (!function || function->block_count < 2u) return true;
    block_count = function->block_count;
    value_count = function->value_count;
    if (block_count > SIZE_MAX / sizeof(*loop) ||
        block_count > SIZE_MAX / sizeof(*stack) ||
        (value_count != 0u &&
         (value_count > SIZE_MAX / sizeof(*definition_blocks) ||
          value_count > SIZE_MAX / sizeof(*definitions)))) {
        return ir_pass_error(error, error_size,
                             "SSA LICM tables are too large");
    }
    if (!ir_pass_collect_blocks(function, &blocks, error, error_size) ||
        !ir_pass_build_cfg(blocks, block_count, &predecessors,
                           error, error_size) ||
        !ir_pass_compute_dominators(predecessors, block_count,
                                    &dominators, &immediate, &children,
                                    error, error_size)) {
        goto cleanup;
    }
    if (value_count != 0u) {
        definition_blocks = rcc_alloc(
            value_count * sizeof(*definition_blocks));
        definitions = rcc_alloc(value_count * sizeof(*definitions));
        local_load_eligibility = rcc_alloc(
            value_count * sizeof(*local_load_eligibility));
        for (index = 0u; index < value_count; ++index) {
            definition_blocks[index] = SIZE_MAX;
            definitions[index] = NULL;
        }
    }
    loop = rcc_alloc(block_count * sizeof(*loop));
    stack = rcc_alloc(block_count * sizeof(*stack));
    for (index = 0u; index < block_count; ++index) {
        RccIrInstruction* instruction;
        for (instruction = blocks[index]->first; instruction;
             instruction = instruction->next) {
            if (instruction->result == RCC_IR_VALUE_NONE) continue;
            if (instruction->result >= value_count ||
                definition_blocks[instruction->result] != SIZE_MAX) {
                ir_pass_error(error, error_size,
                              "SSA LICM found an invalid value definition");
                goto cleanup;
            }
            definition_blocks[instruction->result] = index;
            definitions[instruction->result] = instruction;
        }
    }
    for (source = 0u; source < block_count; ++source) {
        RccIrInstruction* terminator = blocks[source]->last;
        size_t target_index;
        if (!terminator) {
            ir_pass_error(error, error_size,
                          "SSA LICM found an unterminated block");
            goto cleanup;
        }
        for (target_index = 0u; target_index < terminator->target_count;
             ++target_index) {
            RccIrBlockId header = terminator->targets[target_index];
            size_t stack_count = 0u;
            size_t preheader = SIZE_MAX;
            size_t outside_predecessors = 0u;
            bool changed;
            if (header >= block_count ||
                !dominators[source * block_count + header]) {
                continue;
            }
            memset(loop, 0, block_count * sizeof(*loop));
            loop[header] = true;
            if (!loop[source]) {
                loop[source] = true;
                stack[stack_count++] = source;
            }
            while (stack_count != 0u) {
                size_t current = stack[--stack_count];
                size_t predecessor;
                for (predecessor = 0u; predecessor < block_count;
                     ++predecessor) {
                    if (!predecessors[current * block_count + predecessor] ||
                        loop[predecessor] ||
                        !dominators[predecessor * block_count + header]) {
                        continue;
                    }
                    loop[predecessor] = true;
                    stack[stack_count++] = predecessor;
                }
            }
            for (size_t predecessor = 0u; predecessor < block_count;
                 ++predecessor) {
                if (predecessors[header * block_count + predecessor] &&
                    !loop[predecessor]) {
                    preheader = predecessor;
                    ++outside_predecessors;
                }
            }
            if (outside_predecessors > 1u) {
                bool created = false;
                if (!ir_pass_split_loop_preheader(
                        function, blocks, block_count, dominators,
                        definition_blocks, loop, header, predecessors,
                        value_count, &created, error, error_size)) {
                    goto cleanup;
                }
                if (created) {
                    restart_requested = true;
                    goto cleanup;
                }
                continue;
            }
            if (outside_predecessors != 1u) continue;
            if (value_count != 0u) {
                memset(local_load_eligibility, 0,
                       value_count * sizeof(*local_load_eligibility));
            }
            do {
                changed = false;
                for (index = 0u; index < block_count; ++index) {
                    RccIrInstruction* instruction;
                    if (!loop[index]) continue;
                    instruction = blocks[index]->first;
                    while (instruction) {
                        RccIrInstruction* next = instruction->next;
                        bool invariant = true;
                        size_t operand;
                        if (!ir_pass_licm_candidate_for_loop(
                                function, instruction, blocks, block_count,
                                dominators, definition_blocks, definitions,
                                loop, preheader, local_load_eligibility)) {
                            instruction = next;
                            continue;
                        }
                        for (operand = 0u;
                             operand < instruction->operand_count; ++operand) {
                            RccIrValue value = instruction->operands[operand];
                            if (value >= value_count) {
                                ir_pass_error(
                                    error, error_size,
                                    "SSA LICM found an invalid operand");
                                goto cleanup;
                            }
                            if (definition_blocks[value] != SIZE_MAX &&
                                loop[definition_blocks[value]]) {
                                invariant = false;
                                break;
                            }
                        }
                        if (invariant) {
                            ir_pass_detach_instruction(instruction);
                            ir_pass_insert_before_terminator(
                                blocks[preheader], instruction);
                            definition_blocks[instruction->result] = preheader;
                            if (hoisted_out) ++*hoisted_out;
                            changed = true;
                        }
                        instruction = next;
                    }
                }
            } while (changed);
        }
    }
    result = true;
cleanup:
    rcc_free(stack);
    rcc_free(loop);
    rcc_free(local_load_eligibility);
    rcc_free(definitions);
    rcc_free(definition_blocks);
    rcc_free(children);
    rcc_free(immediate);
    rcc_free(dominators);
    rcc_free(predecessors);
    rcc_free(blocks);
    if (restart_requested) goto restart;
    return result;
}

static bool ir_pass_simplify(RccIrFunction* function, bool enable_gvn,
                             RccIrSimplifyStats* stats,
                             char* error, size_t error_size) {
    RccIrSimplifyStats local_stats;
    memset(&local_stats, 0, sizeof(local_stats));
    if (stats) memset(stats, 0, sizeof(*stats));
    if (error && error_size != 0u) error[0] = '\0';
    if (!function || !rcc_ir_verify_function(function, error, error_size)) {
        return false;
    }
    if (!ir_pass_fold_constants(function, &local_stats) ||
        !ir_pass_simplify_integer_identities(function, &local_stats,
                                              error, error_size) ||
        !ir_pass_reduce_unsigned_power_of_two_division(
            function, &local_stats, error, error_size) ||
        !ir_pass_reduce_signed_power_of_two_division(
            function, &local_stats, error, error_size) ||
        !ir_pass_prune_unreachable(function, &local_stats,
                                   error, error_size) ||
        (enable_gvn &&
         !ir_pass_common_subexpressions(function, &local_stats,
                                        error, error_size)) ||
        !ir_pass_remove_dead_instructions(function, &local_stats,
                                          error, error_size) ||
        !rcc_ir_verify_function(function, error, error_size)) {
        return false;
    }
    if (stats) *stats = local_stats;
    return true;
}

bool rcc_ir_simplify(RccIrFunction* function, RccIrSimplifyStats* stats,
                     char* error, size_t error_size) {
    return ir_pass_simplify(function, true, stats, error, error_size);
}

static bool ir_pass_optimize_function(
    RccIrFunction* function, unsigned level,
    RccIrOptimizationStats* stats, char* error, size_t error_size,
    bool preserve_source_declarations) {
    RccIrOptimizationStats local_stats;
    RccIrSimplifyStats initial_prune;
    size_t round;
    size_t round_limit;
    memset(&local_stats, 0, sizeof(local_stats));
    local_stats.level = level;
    if (stats) memset(stats, 0, sizeof(*stats));
    if (error && error_size != 0u) error[0] = '\0';
    if (level > 3u) {
        return ir_pass_error(error, error_size,
                             "invalid SSA optimization level %u", level);
    }
    if (!function) {
        return ir_pass_error(error, error_size,
                             "missing SSA function");
    }
    /* Lowering can leave structurally terminated blocks with no incoming
     * edge when every loop-body path returns or breaks. Remove those blocks
     * before dominance verification; continue edges keep their destinations
     * reachable and therefore preserve the loop condition/increment path. */
    memset(&initial_prune, 0, sizeof(initial_prune));
    if (!ir_pass_prune_unreachable(
            function, &initial_prune, error, error_size) ||
        !ir_pass_compact_values(function, NULL, 0u, error, error_size) ||
        !rcc_ir_verify_function(function, error, error_size)) {
        return false;
    }
    local_stats.simplify.removed_blocks += initial_prune.removed_blocks;
    if (level == 0u) {
        if (stats) *stats = local_stats;
        return true;
    }
    if (!ir_pass_mem2reg(function, &local_stats.mem2reg,
                         error, error_size,
                         preserve_source_declarations)) {
        return false;
    }
    if (level >= 2u && !ir_pass_licm(
            function, &local_stats.hoisted_instructions,
            error, error_size)) {
        return false;
    }
    round_limit = level == 3u ? 8u : 1u;
    for (round = 0u; round < round_limit; ++round) {
        RccIrSimplifyStats current;
        size_t round_hoisted = 0u;
        bool changed;
        if (!ir_pass_simplify(function, level >= 2u, &current,
                              error, error_size)) {
            return false;
        }
        /* O3 is a fixed-point pipeline, not only a repeated simplifier. A
         * simplification round can remove a loop-local PHI and expose a
         * previously non-invariant expression, so rerun LICM before deciding
         * that the pipeline has converged. */
        if (level == 3u &&
            !ir_pass_licm(function, &round_hoisted, error, error_size)) {
            return false;
        }
        local_stats.hoisted_instructions += round_hoisted;
        local_stats.simplify.folded_instructions +=
            current.folded_instructions;
        local_stats.simplify.commoned_instructions +=
            current.commoned_instructions;
        local_stats.simplify.removed_instructions +=
            current.removed_instructions;
        local_stats.simplify.removed_blocks += current.removed_blocks;
        ++local_stats.simplify_rounds;
        changed = current.folded_instructions != 0u ||
            current.commoned_instructions != 0u ||
            current.removed_instructions != 0u ||
            current.removed_blocks != 0u || round_hoisted != 0u;
        if (level != 3u || changed == 0u) break;
    }
    if (!rcc_ir_verify_function(function, error, error_size)) return false;
    if (stats) *stats = local_stats;
    return true;
}

bool rcc_ir_optimize_function(RccIrFunction* function, unsigned level,
                              RccIrOptimizationStats* stats,
                              char* error, size_t error_size) {
    return ir_pass_optimize_function(
        function, level, stats, error, error_size, false);
}

bool rcc_ir_optimize_function_preserving_source_declarations(
    RccIrFunction* function, unsigned level,
    RccIrOptimizationStats* stats, char* error, size_t error_size) {
    return ir_pass_optimize_function(
        function, level, stats, error, error_size, true);
}
