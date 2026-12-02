/*
 * RCC - RinOS C Compiler
 * x86-64 Code Generator
 */

#include "rcc.h"
#include "ast.h"
#include "ast_cxx.h"
#include "symtab.h"
#include "codegen.h"
#include "cxx_exception_type.h"
#include "optimize.h"
#include <errno.h>
#include <limits.h>

/* Only compile if generating 64-bit code */
#if 1

/* Label management */
static int label_counter64 = 0;
static Expr* active_static_reference_result_call64 = NULL;
static const char* active_static_reference_result_symbol64 = NULL;
static Decl* active_static_reference_result_decl64 = NULL;

static const char* codegen_cxx_vbase_variant_symbol(CxxClass* owner,
                                                     bool is_virtual_base,
                                                     int index) {
    char suffix[32];
    char* buffer;
    const char* result;
    const char* base;
    size_t base_length;
    size_t suffix_length;
    int suffix_written;
    if (!owner || !owner->virtual_base_table_symbol || index < 0) {
        return NULL;
    }
    base = owner->virtual_base_table_symbol;
    suffix_written = snprintf(suffix, sizeof(suffix), "_%s%d",
                              is_virtual_base ? "vbase" : "base", index);
    if (suffix_written < 0 || (size_t)suffix_written >= sizeof(suffix)) {
        rcc_fatal("C++ virtual-base variant suffix formatting failed");
    }
    base_length = strlen(base);
    suffix_length = (size_t)suffix_written;
    if (base_length > SIZE_MAX - suffix_length - 1u) {
        rcc_fatal("C++ virtual-base variant symbol size overflows");
    }
    buffer = rcc_alloc(base_length + suffix_length + 1u);
    memcpy(buffer, base, base_length);
    memcpy(buffer + base_length, suffix, suffix_length + 1u);
    result = rcc_intern(buffer);
    rcc_free(buffer);
    return result;
}

static void codegen64_expr_loc(SourceLoc* location, const Expr* expression) {
    if (!location) return;
    location->filename = NULL;
    location->line = 0;
    location->column = 0;
    if (expression) {
        location->filename = expression->loc.filename;
        location->line = expression->loc.line;
        location->column = expression->loc.column;
    }
}

/* ═══════════════════════════════════════
 * x86-64 Registers
 * ═══════════════════════════════════════ */

/* 64-bit registers */
#define RAX 0
#define RCX 1
#define RDX 2
#define RBX 3
#define RSP 4
#define RBP 5
#define RSI 6
#define RDI 7
#define R8  8
#define R9  9
#define R10 10
#define R11 11
#define R12 12
#define R13 13
#define R14 14
#define R15 15

/* REX prefix bits */
#define REX_W 0x48  /* 64-bit operand size */
#define REX_R 0x44  /* Extension of ModR/M reg field */
#define REX_X 0x42  /* Extension of SIB index field */
#define REX_B 0x41  /* Extension of ModR/M r/m, SIB base, or opcode reg */

/* ═══════════════════════════════════════
 * x86-64 Instruction Encoding
 * ═══════════════════════════════════════ */

static uint8_t modrm64(int mod, int reg, int rm) {
    return (uint8_t)((mod << 6) | ((reg & 7) << 3) | (rm & 7));
}

/* REX prefix for 64-bit operations */
static void emit_rex(Module* mod, bool w, int reg, int index, int rm) {
    uint8_t rex = 0x40;
    if (w) rex |= 0x08;           /* REX.W - 64-bit operand */
    if (reg >= 8) rex |= 0x04;    /* REX.R - extend reg */
    if (index >= 8) rex |= 0x02;  /* REX.X - extend index */
    if (rm >= 8) rex |= 0x01;     /* REX.B - extend rm */
    if (rex != 0x40) {
        emit_byte(mod, rex);
    }
}

static void emit_rex_w(Module* mod, int reg, int rm) {
    uint8_t rex = REX_W;
    if (reg >= 8) rex |= 0x04;
    if (rm >= 8) rex |= 0x01;
    emit_byte(mod, rex);
}

/* Push 64-bit register */
static void emit64_push_reg(Module* mod, int reg) {
    if (reg >= 8) {
        emit_byte(mod, 0x41);  /* REX.B */
    }
    emit_byte(mod, 0x50 + (reg & 7));
}

/* Pop 64-bit register */
static void emit64_pop_reg(Module* mod, int reg) {
    if (reg >= 8) {
        emit_byte(mod, 0x41);
    }
    emit_byte(mod, 0x58 + (reg & 7));
}

/* MOV r64, r64 */
static void emit64_mov_reg_reg(Module* mod, int dst, int src) {
    emit_rex_w(mod, src, dst);
    emit_byte(mod, 0x89);
    emit_byte(mod, modrm64(3, src, dst));
}

/* MOV r64, imm64 */
static void emit64_mov_reg_imm64(Module* mod, int reg, uint64_t imm) {
    emit_rex_w(mod, 0, reg);
    emit_byte(mod, 0xB8 + (reg & 7));
    /* Emit 64-bit immediate */
    emit_dword(mod, (uint32_t)(imm & 0xFFFFFFFF));
    emit_dword(mod, (uint32_t)(imm >> 32));
}

/* MOV r64, imm32 (sign-extended) */
static void emit64_mov_reg_imm32(Module* mod, int reg, uint32_t imm) {
    emit_rex_w(mod, 0, reg);
    emit_byte(mod, 0xC7);
    emit_byte(mod, modrm64(3, 0, reg));
    emit_dword(mod, imm);
}

/* MOV r64, [base + disp] */
static void emit64_mov_reg_mem(Module* mod, int reg, int base, int32_t disp) {
    emit_rex_w(mod, reg, base);
    emit_byte(mod, 0x8B);
    if (disp == 0 && (base & 7) != RBP) {
        emit_byte(mod, modrm64(0, reg, base));
        if ((base & 7) == RSP) {
            emit_byte(mod, 0x24);  /* SIB byte for RSP */
        }
    } else if (disp >= -128 && disp <= 127) {
        emit_byte(mod, modrm64(1, reg, base));
        if ((base & 7) == RSP) {
            emit_byte(mod, 0x24);
        }
        emit_byte(mod, (uint8_t)disp);
    } else {
        emit_byte(mod, modrm64(2, reg, base));
        if ((base & 7) == RSP) {
            emit_byte(mod, 0x24);
        }
        emit_dword(mod, (uint32_t)disp);
    }
}

/* MOV [base + disp], r64 */
static void emit64_mov_mem_reg(Module* mod, int base, int32_t disp, int src) {
    emit_rex_w(mod, src, base);
    emit_byte(mod, 0x89);
    if (disp == 0 && (base & 7) != RBP) {
        emit_byte(mod, modrm64(0, src, base));
        if ((base & 7) == RSP) {
            emit_byte(mod, 0x24);
        }
    } else if (disp >= -128 && disp <= 127) {
        emit_byte(mod, modrm64(1, src, base));
        if ((base & 7) == RSP) {
            emit_byte(mod, 0x24);
        }
        emit_byte(mod, (uint8_t)disp);
    } else {
        emit_byte(mod, modrm64(2, src, base));
        if ((base & 7) == RSP) {
            emit_byte(mod, 0x24);
        }
        emit_dword(mod, (uint32_t)disp);
    }
}

/* MOV byte [base + disp], r8.  The stack probe only needs to touch the
 * allocated byte; a wider store could cross below a small VLA's boundary. */
static void emit64_mov_mem_reg8(Module* mod, int base, int32_t disp,
                                int src) {
    emit_rex(mod, false, src, 0, base);
    emit_byte(mod, 0x88);
    if (disp == 0 && (base & 7) != RBP) {
        emit_byte(mod, modrm64(0, src, base));
        if ((base & 7) == RSP) {
            emit_byte(mod, 0x24);  /* SIB byte for RSP */
        }
    } else if (disp >= -128 && disp <= 127) {
        emit_byte(mod, modrm64(1, src, base));
        if ((base & 7) == RSP) {
            emit_byte(mod, 0x24);
        }
        emit_byte(mod, (uint8_t)disp);
    } else {
        emit_byte(mod, modrm64(2, src, base));
        if ((base & 7) == RSP) {
            emit_byte(mod, 0x24);
        }
        emit_dword(mod, (uint32_t)disp);
    }
}

/* ADD r64, imm32 */
static void emit64_add_reg_imm(Module* mod, int reg, int32_t imm) {
    emit_rex_w(mod, 0, reg);
    if (imm >= -128 && imm <= 127) {
        emit_byte(mod, 0x83);
        emit_byte(mod, modrm64(3, 0, reg));
        emit_byte(mod, (uint8_t)imm);
    } else {
        emit_byte(mod, 0x81);
        emit_byte(mod, modrm64(3, 0, reg));
        emit_dword(mod, (uint32_t)imm);
    }
}

/* SUB r64, imm32 */
static void emit64_sub_reg_imm(Module* mod, int reg, int32_t imm) {
    emit_rex_w(mod, 0, reg);
    if (imm >= -128 && imm <= 127) {
        emit_byte(mod, 0x83);
        emit_byte(mod, modrm64(3, 5, reg));
        emit_byte(mod, (uint8_t)imm);
    } else {
        emit_byte(mod, 0x81);
        emit_byte(mod, modrm64(3, 5, reg));
        emit_dword(mod, (uint32_t)imm);
    }
}

/* ADD r64, r64 */
static void emit64_add_reg_reg(Module* mod, int dst, int src) {
    emit_rex_w(mod, src, dst);
    emit_byte(mod, 0x01);
    emit_byte(mod, modrm64(3, src, dst));
}

static void emit64_add_reg_reg_width(Module* mod, int dst, int src,
                                     int width) {
    if (width == 8) {
        emit64_add_reg_reg(mod, dst, src);
        return;
    }
    if (width == 2) emit_byte(mod, 0x66);
    emit_rex(mod, false, src, 0, dst);
    emit_byte(mod, width == 1 ? 0x00 : 0x01);
    emit_byte(mod, modrm64(3, src, dst));
}

/* SUB r64, r64 */
static void emit64_sub_reg_reg(Module* mod, int dst, int src) {
    emit_rex_w(mod, src, dst);
    emit_byte(mod, 0x29);
    emit_byte(mod, modrm64(3, src, dst));
}

static void emit64_sub_reg_reg_width(Module* mod, int dst, int src,
                                     int width) {
    if (width == 8) {
        emit64_sub_reg_reg(mod, dst, src);
        return;
    }
    if (width == 2) emit_byte(mod, 0x66);
    emit_rex(mod, false, src, 0, dst);
    emit_byte(mod, width == 1 ? 0x28 : 0x29);
    emit_byte(mod, modrm64(3, src, dst));
}

/* IMUL r64, r64 */
static void emit64_imul_reg_reg(Module* mod, int dst, int src) {
    emit_rex_w(mod, dst, src);
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0xAF);
    emit_byte(mod, modrm64(3, dst, src));
}

static void emit64_mul_reg_width(Module* mod, int reg, int width,
                                 bool is_signed) {
    if (width == 2) emit_byte(mod, 0x66);
    if (width == 8) emit_rex_w(mod, 0, reg);
    else emit_rex(mod, false, 0, 0, reg);
    emit_byte(mod, 0xF7);
    emit_byte(mod, modrm64(3, is_signed ? 5 : 4, reg));
}

static uint32_t gen64_pointer_element_size(const Type* type) {
    if (type && (type->kind == TYPE_PTR || type->kind == TYPE_ARRAY) &&
        type->base && type->base->size > 0) {
        return (uint32_t)type->base->size;
    }
    return 0u;
}

static uint32_t gen64_increment_size(const Type* type) {
    uint32_t size = gen64_pointer_element_size(type);
    return size == 0u ? 1u : size;
}

static void emit64_scale_reg(Module* mod, int reg, uint32_t scale) {
    if (scale <= 1u) return;
    emit64_mov_reg_imm32(mod, RDX, scale);
    emit64_imul_reg_reg(mod, reg, RDX);
}

/* IDIV r64 */
static void emit64_idiv_reg(Module* mod, int reg) {
    emit_rex_w(mod, 0, reg);
    emit_byte(mod, 0xF7);
    emit_byte(mod, modrm64(3, 7, reg));
}

static void emit64_div_reg(Module* mod, int reg) {
    emit_rex_w(mod, 0, reg);
    emit_byte(mod, 0xF7);
    emit_byte(mod, modrm64(3, 6, reg));
}

/* CQO - sign extend RAX to RDX:RAX */
static void emit64_cqo(Module* mod) {
    emit_byte(mod, REX_W);
    emit_byte(mod, 0x99);
}

/* NEG r64 */
static void emit64_neg_reg(Module* mod, int reg) {
    emit_rex_w(mod, 0, reg);
    emit_byte(mod, 0xF7);
    emit_byte(mod, modrm64(3, 3, reg));
}

/* NOT r64 */
static void emit64_not_reg(Module* mod, int reg) {
    emit_rex_w(mod, 0, reg);
    emit_byte(mod, 0xF7);
    emit_byte(mod, modrm64(3, 2, reg));
}

/* AND r64, r64 */
static void emit64_and_reg_reg(Module* mod, int dst, int src) {
    emit_rex_w(mod, src, dst);
    emit_byte(mod, 0x21);
    emit_byte(mod, modrm64(3, src, dst));
}

/* OR r64, r64 */
static void emit64_or_reg_reg(Module* mod, int dst, int src) {
    emit_rex_w(mod, src, dst);
    emit_byte(mod, 0x09);
    emit_byte(mod, modrm64(3, src, dst));
}

/* XOR r64, r64 */
static void emit64_xor_reg_reg(Module* mod, int dst, int src) {
    emit_rex_w(mod, src, dst);
    emit_byte(mod, 0x31);
    emit_byte(mod, modrm64(3, src, dst));
}

/* SHL r64, CL */
static void emit64_shl_reg_cl(Module* mod, int reg) {
    emit_rex_w(mod, 0, reg);
    emit_byte(mod, 0xD3);
    emit_byte(mod, modrm64(3, 4, reg));
}

/* SHR r64, CL */
static void emit64_shr_reg_cl(Module* mod, int reg) {
    emit_rex_w(mod, 0, reg);
    emit_byte(mod, 0xD3);
    emit_byte(mod, modrm64(3, 5, reg));
}

/* SAR r64, CL */
static void emit64_sar_reg_cl(Module* mod, int reg) {
    emit_rex_w(mod, 0, reg);
    emit_byte(mod, 0xD3);
    emit_byte(mod, modrm64(3, 7, reg));
}

static void emit64_shl_reg_imm(Module* mod, int reg, uint8_t amount) {
    emit_rex_w(mod, 0, reg);
    emit_byte(mod, 0xC1);
    emit_byte(mod, modrm64(3, 4, reg));
    emit_byte(mod, amount);
}

static void emit64_shr_reg_imm(Module* mod, int reg, uint8_t amount) {
    emit_rex_w(mod, 0, reg);
    emit_byte(mod, 0xC1);
    emit_byte(mod, modrm64(3, 5, reg));
    emit_byte(mod, amount);
}

static void emit64_shr_reg_imm32(Module* mod, int reg, uint8_t amount) {
    emit_rex(mod, false, 0, 0, reg);
    emit_byte(mod, 0xC1);
    emit_byte(mod, modrm64(3, 5, reg));
    emit_byte(mod, amount);
}

static void emit64_and_reg_imm32(Module* mod, int reg, uint32_t immediate) {
    emit_rex(mod, false, 0, 0, reg);
    emit_byte(mod, 0x81);
    emit_byte(mod, modrm64(3, 4, reg));
    emit_dword(mod, immediate);
}

static void emit64_or_reg_imm32(Module* mod, int reg, uint32_t immediate) {
    emit_rex(mod, false, 0, 0, reg);
    emit_byte(mod, 0x81);
    emit_byte(mod, modrm64(3, 1, reg));
    emit_dword(mod, immediate);
}

static void emit64_sar_reg_imm(Module* mod, int reg, uint8_t amount) {
    emit_rex_w(mod, 0, reg);
    emit_byte(mod, 0xC1);
    emit_byte(mod, modrm64(3, 7, reg));
    emit_byte(mod, amount);
}

/* CMP r64, r64 */
static void emit64_cmp_reg_reg(Module* mod, int r1, int r2) {
    emit_rex_w(mod, r2, r1);
    emit_byte(mod, 0x39);
    emit_byte(mod, modrm64(3, r2, r1));
}

static void emit64_cmp_reg_reg_width(Module* mod, int r1, int r2,
                                     int width) {
    if (width == 8) {
        emit64_cmp_reg_reg(mod, r1, r2);
        return;
    }
    if (width == 2) emit_byte(mod, 0x66);
    emit_rex(mod, false, r2, 0, r1);
    emit_byte(mod, 0x39);
    emit_byte(mod, modrm64(3, r2, r1));
}

/* CMP r64, imm32 */
static void emit64_cmp_reg_imm(Module* mod, int reg, int32_t imm) {
    emit_rex_w(mod, 0, reg);
    if (imm >= -128 && imm <= 127) {
        emit_byte(mod, 0x83);
        emit_byte(mod, modrm64(3, 7, reg));
        emit_byte(mod, (uint8_t)imm);
    } else {
        emit_byte(mod, 0x81);
        emit_byte(mod, modrm64(3, 7, reg));
        emit_dword(mod, (uint32_t)imm);
    }
}

/* TEST r64, r64 */
static void emit64_test_reg_reg(Module* mod, int r1, int r2) {
    emit_rex_w(mod, r2, r1);
    emit_byte(mod, 0x85);
    emit_byte(mod, modrm64(3, r2, r1));
}

static void emit64_test_reg_reg_width(Module* mod, int r1, int r2,
                                      int width) {
    if (width == 8) {
        emit64_test_reg_reg(mod, r1, r2);
        return;
    }
    if (width == 2) emit_byte(mod, 0x66);
    emit_rex(mod, false, r2, 0, r1);
    emit_byte(mod, 0x85);
    emit_byte(mod, modrm64(3, r2, r1));
}

static void emit64_sar_reg_imm_width(Module* mod, int reg, int width,
                                     uint8_t amount) {
    if (width == 8) {
        emit64_sar_reg_imm(mod, reg, amount);
        return;
    }
    if (width == 2) emit_byte(mod, 0x66);
    emit_rex(mod, false, 0, 0, reg);
    emit_byte(mod, 0xC1);
    emit_byte(mod, modrm64(3, 7, reg));
    emit_byte(mod, amount);
}

/* Condition codes */
#define CC64_O   0
#define CC64_NO  1
#define CC64_B   2
#define CC64_AE  3
#define CC64_E   4
#define CC64_NE  5
#define CC64_BE  6
#define CC64_A   7
#define CC64_S   8
#define CC64_NS  9
#define CC64_P   10
#define CC64_NP  11
#define CC64_L   12
#define CC64_GE  13
#define CC64_LE  14
#define CC64_G   15

/* SETCC r8 */
static void emit64_setcc(Module* mod, int cc, int reg) {
    if (reg >= 8) {
        emit_byte(mod, 0x41);
    }
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0x90 + cc);
    emit_byte(mod, modrm64(3, 0, reg));
}

/* MOVZX r64, r8 */
static void emit64_movzx_r64_r8(Module* mod, int dst, int src) {
    emit_rex_w(mod, dst, src);
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0xB6);
    emit_byte(mod, modrm64(3, dst, src));
}

static void emit64_memory_operand(Module* mod, int reg, int base,
                                  int32_t disp);

static void emit64_bswap32_rax(Module* mod) {
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0xC8);
}

static void emit64_bswap64_rax(Module* mod) {
    emit_byte(mod, REX_W);
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0xC8);
}

static void emit64_bsf_reg32_reg32(Module* mod, int dst, int src) {
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0xBC);
    emit_byte(mod, modrm64(3, dst, src));
}

static void emit64_bsr_reg32_reg32(Module* mod, int dst, int src) {
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0xBD);
    emit_byte(mod, modrm64(3, dst, src));
}

static void emit64_bsf_reg64_reg64(Module* mod, int dst, int src) {
    emit_rex_w(mod, dst, src);
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0xBC);
    emit_byte(mod, modrm64(3, dst, src));
}

static void emit64_bsr_reg64_reg64(Module* mod, int dst, int src) {
    emit_rex_w(mod, dst, src);
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0xBD);
    emit_byte(mod, modrm64(3, dst, src));
}

static void emit64_rol_ax_8(Module* mod) {
    emit_byte(mod, 0x66);
    emit_byte(mod, 0xC1);
    emit_byte(mod, modrm64(3, 0, RAX));
    emit_byte(mod, 8);
}

static void emit64_movzx_eax_ax(Module* mod) {
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0xB7);
    emit_byte(mod, modrm64(3, RAX, RAX));
}

static void emit64_zero_extend_eax(Module* mod) {
    emit_byte(mod, 0x89);
    emit_byte(mod, modrm64(3, RAX, RAX));
}

static void emit64_prefetch(Module* mod, int write, int hint) {
    emit_byte(mod, 0x0F);
    emit_byte(mod, write ? 0x0D : 0x18);
    emit64_memory_operand(mod, write ? 1 : hint, RAX, 0);
}

static void emit64_popcount64(Module* mod) {
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_shr_reg_imm(mod, RCX, 1);
    emit64_mov_reg_imm64(mod, RDX, UINT64_C(0x5555555555555555));
    emit64_and_reg_reg(mod, RCX, RDX);
    emit64_sub_reg_reg(mod, RAX, RCX);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_mov_reg_imm64(mod, RDX, UINT64_C(0x3333333333333333));
    emit64_and_reg_reg(mod, RCX, RDX);
    emit64_mov_reg_reg(mod, RDX, RAX);
    emit64_shr_reg_imm(mod, RDX, 2);
    emit64_mov_reg_imm64(mod, R8, UINT64_C(0x3333333333333333));
    emit64_and_reg_reg(mod, RDX, R8);
    emit64_add_reg_reg(mod, RCX, RDX);
    emit64_mov_reg_reg(mod, RAX, RCX);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_shr_reg_imm(mod, RCX, 4);
    emit64_add_reg_reg(mod, RAX, RCX);
    emit64_mov_reg_imm64(mod, RCX, UINT64_C(0x0F0F0F0F0F0F0F0F));
    emit64_and_reg_reg(mod, RAX, RCX);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_shr_reg_imm(mod, RCX, 8);
    emit64_add_reg_reg(mod, RAX, RCX);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_shr_reg_imm(mod, RCX, 16);
    emit64_add_reg_reg(mod, RAX, RCX);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_shr_reg_imm(mod, RCX, 32);
    emit64_add_reg_reg(mod, RAX, RCX);
    emit64_mov_reg_imm64(mod, RCX, 0x7Fu);
    emit64_and_reg_reg(mod, RAX, RCX);
}

/* LEA r64, [base + disp] */
static void emit64_lea(Module* mod, int dst, int base, int32_t disp) {
    emit_rex_w(mod, dst, base);
    emit_byte(mod, 0x8D);
    if (disp == 0 && (base & 7) != RBP) {
        emit_byte(mod, modrm64(0, dst, base));
        if ((base & 7) == RSP) {
            emit_byte(mod, 0x24);
        }
    } else if (disp >= -128 && disp <= 127) {
        emit_byte(mod, modrm64(1, dst, base));
        if ((base & 7) == RSP) {
            emit_byte(mod, 0x24);
        }
        emit_byte(mod, (uint8_t)disp);
    } else {
        emit_byte(mod, modrm64(2, dst, base));
        if ((base & 7) == RSP) {
            emit_byte(mod, 0x24);
        }
        emit_dword(mod, (uint32_t)disp);
    }
}

/* RET */
static void emit64_ret(Module* mod) {
    emit_byte(mod, 0xC3);
}

/* LEAVE */
static void emit64_leave(Module* mod) {
    emit_byte(mod, 0xC9);
    module_add_debug_frame_epilogue(mod, code_offset(mod),
                                    code_offset(mod) + 1u);
}

/* ═══════════════════════════════════════
 * Label Management (64-bit)
 * ═══════════════════════════════════════ */

static int new_label64(void) {
    return label_counter64++;
}

typedef struct LabelRef64 {
    int label;
    uint32_t offset;
    struct LabelRef64* next;
} LabelRef64;

typedef struct LabelDef64 {
    int label;
    uint32_t offset;
    struct LabelDef64* next;
} LabelDef64;

typedef struct FuncCallRef64 {
    const char* function_name;
    uint32_t call_offset;
    struct FuncCallRef64* next;
} FuncCallRef64;

typedef struct FuncDef64 {
    const char* name;
    uint32_t offset;
    struct FuncDef64* next;
} FuncDef64;

static LabelRef64* label_refs64 = NULL;
static LabelDef64* label_defs64 = NULL;

static const char* codegen64_label_symbol(int label) {
    char name[64];
    int written = snprintf(name, sizeof(name), "__rcc_label_%d", label);
    if (written < 0 || (size_t)written >= sizeof(name)) {
        rcc_fatal("internal code label name exceeds compiler limits");
    }
    return rcc_intern(name);
}
static FuncCallRef64* func_call_refs64 = NULL;
static FuncDef64* func_defs64 = NULL;

static void add_func_def64(const char* name, uint32_t offset) {
    FuncDef64* definition = rcc_alloc(sizeof(*definition));
    definition->name = name;
    definition->offset = offset;
    definition->next = func_defs64;
    func_defs64 = definition;
}

static void emit64_memory_operand(Module* mod, int reg, int base, int32_t disp) {
    if (disp == 0 && (base & 7) != RBP) {
        emit_byte(mod, modrm64(0, reg, base));
        if ((base & 7) == RSP) emit_byte(mod, 0x24);
    } else if (disp >= -128 && disp <= 127) {
        emit_byte(mod, modrm64(1, reg, base));
        if ((base & 7) == RSP) emit_byte(mod, 0x24);
        emit_byte(mod, (uint8_t)disp);
    } else {
        emit_byte(mod, modrm64(2, reg, base));
        if ((base & 7) == RSP) emit_byte(mod, 0x24);
        emit_dword(mod, (uint32_t)disp);
    }
}

static void emit64_memory_operand_width(Module* mod, int reg, int base,
                                        int32_t disp, int width) {
    emit_rex(mod, width == 8, reg, 0, base);
    emit_byte(mod, 0x8B);
    emit64_memory_operand(mod, reg, base, disp);
}

static void emit64_store_memory_operand_width(Module* mod, int reg, int base,
                                              int32_t disp, int width) {
    emit_rex(mod, width == 8, reg, 0, base);
    emit_byte(mod, 0x89);
    emit64_memory_operand(mod, reg, base, disp);
}

static void emit64_mov_xmm_from_gpr(Module* mod, int xmm, int gpr,
                                    int width) {
    emit_byte(mod, 0x66);
    emit_rex(mod, width == 8, xmm, 0, gpr);
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0x6E);
    emit_byte(mod, modrm64(3, xmm, gpr));
}

static void emit64_mov_gpr_from_xmm(Module* mod, int gpr, int xmm,
                                    int width) {
    emit_byte(mod, 0x66);
    emit_rex(mod, width == 8, xmm, 0, gpr);
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0x7E);
    emit_byte(mod, modrm64(3, xmm, gpr));
}

static Expr* call64_argument(Expr* call, int index);
static void gen64_expr(Module* mod, Expr* expr);
static void emit64_label(Module* mod, int label);
static void emit64_jmp_label(Module* mod, int label);
static void emit64_jcc_label(Module* mod, int cc, int label);

static int gen64_float_math_builtin_kind(const char* name) {
    if (!name) return 0;
    if (strcmp(name, "__builtin_fpclassify") == 0) return 12;
    if (strcmp(name, "__builtin_isnan") == 0) return 1;
    if (strcmp(name, "__builtin_isinf") == 0) return 2;
    if (strcmp(name, "__builtin_isfinite") == 0) return 3;
    if (strcmp(name, "__builtin_isnormal") == 0) return 4;
    if (strcmp(name, "__builtin_signbit") == 0) return 5;
    if (strcmp(name, "__builtin_copysign") == 0 ||
        strcmp(name, "__builtin_copysignf") == 0 ||
        strcmp(name, "__builtin_copysignl") == 0) return 6;
    if (strcmp(name, "__builtin_floor") == 0 ||
        strcmp(name, "__builtin_floorf") == 0 ||
        strcmp(name, "__builtin_floorl") == 0) return 7;
    if (strcmp(name, "__builtin_ceil") == 0 ||
        strcmp(name, "__builtin_ceilf") == 0 ||
        strcmp(name, "__builtin_ceill") == 0) return 8;
    if (strcmp(name, "__builtin_round") == 0 ||
        strcmp(name, "__builtin_roundf") == 0 ||
        strcmp(name, "__builtin_roundl") == 0) return 9;
    if (strcmp(name, "__builtin_trunc") == 0 ||
        strcmp(name, "__builtin_truncf") == 0 ||
        strcmp(name, "__builtin_truncl") == 0) return 10;
    if (strcmp(name, "__builtin_rint") == 0 ||
        strcmp(name, "__builtin_rintf") == 0 ||
        strcmp(name, "__builtin_rintl") == 0) return 11;
    return 0;
}

static bool gen64_float_math_builtin(Module* mod, Expr* expr) {
    Expr* first;
    Expr* second;
    const char* name;
    int kind;
    int width;
    if (!expr || expr->kind != EXPR_CALL || !expr->call_func ||
        expr->call_func->kind != EXPR_IDENT ||
        !expr->call_func->ident_name) return false;
    name = expr->call_func->ident_name;
    kind = gen64_float_math_builtin_kind(name);
    if (!kind) return false;
    first = call64_argument(expr, 0);
    second = call64_argument(expr, 1);
    width = first && first->type && first->type->size == 4 ? 4 : 8;

    if (kind == 12) {
        int64_t class_value[5] = {0, 0, 0, 0, 0};
        int index;
        int special = new_label64();
        int nan = new_label64();
        int zero = new_label64();
        int subnormal = new_label64();
        int done = new_label64();
        Expr* floating = call64_argument(expr, 5);
        for (index = 0; index < 5; ++index) {
            if (!expr_eval_integer_constant(
                    call64_argument(expr, index), &class_value[index])) {
                rcc_error(expr->loc,
                          "__builtin_fpclassify class values must be integer constants");
                class_value[index] = 0;
            }
        }
        width = floating && floating->type && floating->type->size == 4
            ? 4 : 8;
        gen64_expr(mod, floating);
        if (width == 4) {
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_shr_reg_imm32(mod, RCX, 23);
            emit64_and_reg_imm32(mod, RCX, 0xffu);
            emit64_cmp_reg_imm(mod, RCX, 0xff);
            emit64_jcc_label(mod, CC64_E, special);
            emit64_cmp_reg_imm(mod, RCX, 0);
            emit64_jcc_label(mod, CC64_E, zero);
            emit64_mov_reg_imm32(mod, RAX, (uint32_t)class_value[2]);
            emit64_jmp_label(mod, done);
            emit64_label(mod, special);
            emit64_mov_reg_reg(mod, RDX, RAX);
            emit64_and_reg_imm32(mod, RDX, UINT32_C(0x007fffff));
            emit64_test_reg_reg(mod, RDX, RDX);
            emit64_jcc_label(mod, CC64_NE, nan);
            emit64_mov_reg_imm32(mod, RAX, (uint32_t)class_value[1]);
            emit64_jmp_label(mod, done);
            emit64_label(mod, nan);
            emit64_mov_reg_imm32(mod, RAX, (uint32_t)class_value[0]);
            emit64_jmp_label(mod, done);
            emit64_label(mod, zero);
            emit64_mov_reg_reg(mod, RDX, RAX);
            emit64_and_reg_imm32(mod, RDX, UINT32_C(0x007fffff));
            emit64_test_reg_reg(mod, RDX, RDX);
            emit64_jcc_label(mod, CC64_NE, subnormal);
            emit64_mov_reg_imm32(mod, RAX, (uint32_t)class_value[4]);
            emit64_jmp_label(mod, done);
            emit64_label(mod, subnormal);
            emit64_mov_reg_imm32(mod, RAX, (uint32_t)class_value[3]);
            emit64_label(mod, done);
        } else {
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_shr_reg_imm(mod, RCX, 52);
            emit64_and_reg_imm32(mod, RCX, 0x7ffu);
            emit64_cmp_reg_imm(mod, RCX, 0x7ff);
            emit64_jcc_label(mod, CC64_E, special);
            emit64_cmp_reg_imm(mod, RCX, 0);
            emit64_jcc_label(mod, CC64_E, zero);
            emit64_mov_reg_imm32(mod, RAX, (uint32_t)class_value[2]);
            emit64_jmp_label(mod, done);
            emit64_label(mod, special);
            emit64_mov_reg_reg(mod, RDX, RAX);
            emit64_mov_reg_imm64(
                mod, R8, UINT64_C(0x000fffffffffffff));
            emit64_and_reg_reg(mod, RDX, R8);
            emit64_test_reg_reg(mod, RDX, RDX);
            emit64_jcc_label(mod, CC64_NE, nan);
            emit64_mov_reg_imm32(mod, RAX, (uint32_t)class_value[1]);
            emit64_jmp_label(mod, done);
            emit64_label(mod, nan);
            emit64_mov_reg_imm32(mod, RAX, (uint32_t)class_value[0]);
            emit64_jmp_label(mod, done);
            emit64_label(mod, zero);
            emit64_mov_reg_reg(mod, RDX, RAX);
            emit64_mov_reg_imm64(
                mod, R8, UINT64_C(0x000fffffffffffff));
            emit64_and_reg_reg(mod, RDX, R8);
            emit64_test_reg_reg(mod, RDX, RDX);
            emit64_jcc_label(mod, CC64_NE, subnormal);
            emit64_mov_reg_imm32(mod, RAX, (uint32_t)class_value[4]);
            emit64_jmp_label(mod, done);
            emit64_label(mod, subnormal);
            emit64_mov_reg_imm32(mod, RAX, (uint32_t)class_value[3]);
            emit64_label(mod, done);
        }
        return true;
    }

    if (kind >= 1 && kind <= 5) {
        uint32_t exponent;
        gen64_expr(mod, first);
        if (width == 4) {
            if (kind == 5) {
                emit64_shr_reg_imm32(mod, RAX, 31);
                return true;
            }
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_shr_reg_imm32(mod, RCX, 23);
            emit64_and_reg_imm32(mod, RCX, 0xffu);
            exponent = 0xffu;
        } else {
            if (kind == 5) {
                emit64_shr_reg_imm(mod, RAX, 63);
                return true;
            }
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_shr_reg_imm(mod, RCX, 52);
            emit64_and_reg_imm32(mod, RCX, 0x7ffu);
            exponent = 0x7ffu;
        }
        if (kind == 3) {
            emit64_cmp_reg_imm(mod, RCX, (int32_t)exponent);
            emit64_setcc(mod, CC64_NE, RAX);
            emit64_movzx_r64_r8(mod, RAX, RAX);
        } else if (kind == 4) {
            emit64_cmp_reg_imm(mod, RCX, 0);
            emit64_setcc(mod, CC64_NE, RAX);
            emit64_movzx_r64_r8(mod, RAX, RAX);
            emit64_cmp_reg_imm(mod, RCX, (int32_t)exponent);
            emit64_setcc(mod, CC64_NE, RDX);
            emit64_movzx_r64_r8(mod, RDX, RDX);
            emit64_and_reg_reg(mod, RAX, RDX);
        } else {
            int not_special = new_label64();
            int done = new_label64();
            emit64_cmp_reg_imm(mod, RCX, (int32_t)exponent);
            emit64_jcc_label(mod, CC64_NE, not_special);
            if (width == 4) {
                emit64_mov_reg_reg(mod, RDX, RAX);
                emit64_and_reg_imm32(mod, RDX, UINT32_C(0x007fffff));
            } else {
                emit64_mov_reg_reg(mod, RDX, RAX);
                emit64_mov_reg_imm64(
                    mod, R8, UINT64_C(0x000fffffffffffff));
                emit64_and_reg_reg(mod, RDX, R8);
            }
            emit64_test_reg_reg(mod, RDX, RDX);
            emit64_setcc(mod, kind == 1 ? CC64_NE : CC64_E, RAX);
            emit64_movzx_r64_r8(mod, RAX, RAX);
            emit64_jmp_label(mod, done);
            emit64_label(mod, not_special);
            emit64_mov_reg_imm32(mod, RAX, 0u);
            emit64_label(mod, done);
        }
        return true;
    }

    if (kind == 6) {
        gen64_expr(mod, first);
        emit64_sub_reg_imm(mod, RSP, 8);
        emit64_store_memory_operand_width(mod, RAX, RSP, 0, width);
        gen64_expr(mod, second);
        emit64_mov_reg_reg(mod, RCX, RAX);
        emit64_shr_reg_imm(mod, RCX, width == 4 ? 31 : 63);
        emit64_and_reg_imm32(mod, RCX, 1u);
        emit64_shl_reg_imm(mod, RCX, width == 4 ? 31 : 63);
        emit64_memory_operand_width(mod, RAX, RSP, 0, width);
        if (width == 4) {
            emit64_and_reg_imm32(mod, RAX, UINT32_C(0x7fffffff));
        } else {
            emit64_mov_reg_imm64(
                mod, RDX, UINT64_C(0x7fffffffffffffff));
            emit64_and_reg_reg(mod, RAX, RDX);
        }
        emit64_or_reg_reg(mod, RAX, RCX);
        emit64_add_reg_imm(mod, RSP, 8);
        return true;
    }

    /* Use x87 FRNDINT so the operation is independent of SSE4.1. Keep the
     * input/output in a private stack slot and restore the caller's control
     * word on every normal path. */
    gen64_expr(mod, first);
    emit64_sub_reg_imm(mod, RSP, 24);
    emit64_store_memory_operand_width(mod, RAX, RSP, 8, width);
    emit64_mov_reg_imm64(mod, RDX, 0u);
    emit64_mov_mem_reg(mod, RSP, 0, RDX);
    emit_byte(mod, 0xD9); emit64_memory_operand(mod, 7, RSP, 0); /* FNSTCW */
    emit64_memory_operand_width(mod, RAX, RSP, 0, 2);
    emit_byte(mod, 0x66); emit_byte(mod, 0x25);
    emit_byte(mod, 0xff); emit_byte(mod, 0xf3); /* AND AX, 0xf3ff */
    emit_byte(mod, 0x66); emit_byte(mod, 0x0d);
    {
        uint16_t rounding = (uint16_t)(kind == 7 ? 0x0400 :
            kind == 8 ? 0x0800 : 0x0c00);
        emit_byte(mod, (uint8_t)rounding);
        emit_byte(mod, (uint8_t)(rounding >> 8));
    }
    emit64_store_memory_operand_width(mod, RAX, RSP, 2, 2);
    if (kind != 11) {
        emit_byte(mod, 0xD9);
        emit64_memory_operand(mod, 5, RSP, 2); /* FLDCW */
    }
    if (kind == 9) {
        if (width == 4) emit64_mov_reg_imm32(mod, RAX, 0x3f000000u);
        else emit64_mov_reg_imm64(mod, RAX, UINT64_C(0x3fe0000000000000));
        emit64_store_memory_operand_width(mod, RAX, RSP, 16, width);
    }
    emit_byte(mod, width == 4 ? 0xD9 : 0xDD);
    emit64_memory_operand(mod, 0, RSP, 8); /* FLD input */
    if (kind == 9) {
        emit_byte(mod, 0xD9); emit_byte(mod, 0xE1); /* FABS */
        emit_byte(mod, width == 4 ? 0xD8 : 0xDC);
        emit64_memory_operand(mod, 0, RSP, 16); /* FADD 0.5 */
    }
    emit_byte(mod, 0xD9); emit_byte(mod, 0xFC); /* FRNDINT */
    if (kind == 9) {
        emit64_memory_operand_width(mod, RCX, RSP, 8, width);
        emit64_shr_reg_imm(mod, RCX, width == 4 ? 31 : 63);
        emit64_test_reg_reg(mod, RCX, RCX);
        {
            int positive = new_label64();
            emit64_jcc_label(mod, CC64_E, positive);
            emit_byte(mod, 0xD9); emit_byte(mod, 0xE0); /* FCHS */
            emit64_label(mod, positive);
        }
    }
    emit_byte(mod, width == 4 ? 0xD9 : 0xDD);
    emit64_memory_operand(mod, 3, RSP, 8); /* FSTP output */
    emit_byte(mod, 0xD9); emit64_memory_operand(mod, 5, RSP, 0); /* FLDCW */
    emit64_memory_operand_width(mod, RAX, RSP, 8, width);
    emit64_add_reg_imm(mod, RSP, 24);
    return true;
}

static void emit64_mov_xmm_from_memory(Module* mod, int xmm, int base,
                                       int32_t disp, int width) {
    emit_byte(mod, width == 4 ? 0xF3 : 0xF2);
    emit_rex(mod, false, xmm, 0, base);
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0x10);
    emit64_memory_operand(mod, xmm, base, disp);
}

static void emit64_mov_memory_from_xmm(Module* mod, int base, int32_t disp,
                                       int xmm, int width) {
    emit_byte(mod, width == 4 ? 0xF3 : 0xF2);
    emit_rex(mod, false, xmm, 0, base);
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0x11);
    emit64_memory_operand(mod, xmm, base, disp);
}

static void emit64_sse_binary(Module* mod, int opcode, int dst, int src,
                              int width) {
    emit_byte(mod, width == 4 ? 0xF3 : 0xF2);
    emit_rex(mod, false, dst, 0, src);
    emit_byte(mod, 0x0F);
    emit_byte(mod, (uint8_t)opcode);
    emit_byte(mod, modrm64(3, dst, src));
}

static void emit64_sse_compare(Module* mod, int lhs, int rhs, int width) {
    emit_byte(mod, width == 4 ? 0x0F : 0x66);
    if (width == 8) emit_byte(mod, 0x0F);
    emit_rex(mod, false, lhs, 0, rhs);
    emit_byte(mod, 0x2E);
    emit_byte(mod, modrm64(3, lhs, rhs));
}

static void emit64_sse_xor(Module* mod, int dst, int src, int width) {
    emit_byte(mod, width == 4 ? 0x0F : 0x66);
    if (width == 8) emit_byte(mod, 0x0F);
    emit_rex(mod, false, dst, 0, src);
    emit_byte(mod, 0x57);
    emit_byte(mod, modrm64(3, dst, src));
}

static void emit64_sse_convert(Module* mod, int opcode, int dst, int src,
                               int width) {
    emit_byte(mod, width == 4 ? 0xF3 : 0xF2);
    emit_rex(mod, false, dst, 0, src);
    emit_byte(mod, 0x0F);
    emit_byte(mod, (uint8_t)opcode);
    emit_byte(mod, modrm64(3, dst, src));
}

static void emit64_int_to_sse(Module* mod, int dst, int gpr, int source_width,
                              int destination_width) {
    emit_byte(mod, destination_width == 4 ? 0xF3 : 0xF2);
    emit_rex(mod, source_width == 8, dst, 0, gpr);
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0x2A);
    emit_byte(mod, modrm64(3, dst, gpr));
}

static void emit64_sse_to_int(Module* mod, int gpr, int src,
                              int source_width, int destination_width) {
    emit_byte(mod, source_width == 4 ? 0xF3 : 0xF2);
    emit_rex(mod, destination_width == 8, gpr, 0, src);
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0x2C);
    emit_byte(mod, modrm64(3, gpr, src));
}

static void emit64_sse_to_int_opcode(Module* mod, int gpr, int src,
                                     int source_width, int destination_width,
                                     int opcode) {
    emit_byte(mod, source_width == 4 ? 0xF3 : 0xF2);
    emit_rex(mod, destination_width == 8, gpr, 0, src);
    emit_byte(mod, 0x0F);
    emit_byte(mod, (uint8_t)opcode);
    emit_byte(mod, modrm64(3, gpr, src));
}

static int gen64_type_width(const Type* type) {
    if (!type || type->size <= 0) return 8;
    if (type->size == 1 || type->size == 2 || type->size == 4 ||
        type->size == 8) return type->size;
    return 8;
}

static Type* gen64_default_argument_type(Type* type) {
    if (!type) return type_int;
    if (type->kind == TYPE_ENUM) {
        if (rcc_parser_is_cxx_mode()) {
            if (type->enum_is_scoped) return type;
            if (type->enum_underlying_type) {
                Type* underlying = type->enum_underlying_type;
                return underlying->size < type_int->size
                    ? type_int : underlying;
            }
        }
        return type_int;
    }
    if (type->kind < TYPE_INT) return type_int;
    if (type->kind == TYPE_FLOAT) return type_double;
    if (type->kind == TYPE_ARRAY) return type_ptr(type->base);
    if (type->kind == TYPE_FUNC) return type_ptr(type);
    return type;
}

static void emit64_load_typed(Module* mod, int reg, int base, int32_t disp,
                              const Type* type) {
    int width = gen64_type_width(type);
    if (type && type_is_floating((Type*)type)) {
        emit64_memory_operand_width(mod, reg, base, disp, width);
        return;
    }
    if (width == 8) {
        emit64_mov_reg_mem(mod, reg, base, disp);
        return;
    }
    if (width == 4 && type && !type->is_unsigned && type->kind != TYPE_PTR) {
        emit_rex_w(mod, reg, base);
        emit_byte(mod, 0x63); /* MOVSXD r64, r/m32 */
        emit64_memory_operand(mod, reg, base, disp);
        return;
    }
    {
        uint8_t rex = 0x40;
        if (width < 4) rex |= 0x08; /* r64 destination */
        if (reg >= 8) rex |= 0x04;
        if (base >= 8) rex |= 0x01;
        if (rex != 0x40) emit_byte(mod, rex);
    }
    if (width == 4) {
        emit_byte(mod, 0x8B); /* MOV r32, r/m32 zero-extends */
    } else {
        emit_byte(mod, 0x0F);
        emit_byte(mod, type && !type->is_unsigned
            ? (width == 1 ? 0xBE : 0xBF)
            : (width == 1 ? 0xB6 : 0xB7));
    }
    emit64_memory_operand(mod, reg, base, disp);
}

static void emit64_store_typed(Module* mod, int base, int32_t disp, int src,
                               const Type* type) {
    int width = gen64_type_width(type);
    if (type && type_is_floating((Type*)type)) {
        emit64_store_memory_operand_width(mod, src, base, disp, width);
        return;
    }
    if (width == 8) {
        emit64_mov_mem_reg(mod, base, disp, src);
        return;
    }
    if (width == 2) emit_byte(mod, 0x66);
    {
        uint8_t rex = 0x40;
        if (src >= 8) rex |= 0x04;
        if (base >= 8) rex |= 0x01;
        if (width == 1 && ((src & 7) >= 4)) rex |= 0x40;
        if (rex != 0x40 || width == 1) emit_byte(mod, rex);
    }
    emit_byte(mod, width == 1 ? 0x88 : 0x89);
    emit64_memory_operand(mod, src, base, disp);
}

static void emit64_store_integer_bytes(Module* mod, int base, int32_t disp,
                                       int src, int byte_count) {
    int offset = 0;
    if (byte_count > 8) byte_count = 8;
    while (byte_count > 0) {
        int width = byte_count >= 8 ? 8 : byte_count >= 4 ? 4
            : byte_count >= 2 ? 2 : 1;
        const Type* chunk_type = width == 8 ? type_ullong
            : width == 4 ? type_uint
            : width == 2 ? type_ushort : type_uchar;
        emit64_store_typed(mod, base, disp + offset, src, chunk_type);
        byte_count -= width;
        offset += width;
        if (byte_count > 0) {
            emit64_shr_reg_imm(mod, src, (uint8_t)(width * 8));
        }
    }
}

static void gen64_expr(Module* mod, Expr* expr);
static void gen64_expr_impl(Module* mod, Expr* expr);
static void gen64_record_inline_debug_scope_ranges(
    Module* mod, Expr* expression, uint32_t start, uint32_t end,
    bool include_nested_scopes);
static void gen64_lvalue(Module* mod, Expr* expr);
static void gen64_transfer_by_value_argument_cleanups64(
    Module* mod, ExprList* arguments);
static bool gen64_guarded_static_initializer(
    Module* mod, Decl* declaration);
static void gen64_cxx_typeid(Module* mod, Expr* expr);
static void gen64_cxx_reference_adjustment(Module* mod, Expr* expression);
static void gen64_cxx_dynamic_cast_runtime(Module* mod, Expr* expr);
static void emit64_normalize_atomic_value(Module* mod, int reg,
                                          const Type* type);
static void emit64_atomic_cmpxchg_width(Module* mod, int desired, int address,
                                        const Type* type);
static void emit64_label(Module* mod, int label);
static void emit64_jcc_label(Module* mod, int cc, int label);

static bool gen64_unsigned_magic_divisor32(
    const Expr* expression, uint32_t* divisor, uint32_t* multiplier,
    uint8_t* high_shift) {
    int64_t constant;
    if (!expression || !divisor || !multiplier || !high_shift ||
        (expression->kind != EXPR_DIV && expression->kind != EXPR_MOD) ||
        !expression->type || !type_is_integer(expression->type) ||
        !expression->type->is_unsigned || expression->type->size != 4 ||
        !expression->binary_lhs || !expression->binary_rhs ||
        !expr_eval_integer_constant(expression->binary_rhs, &constant)) {
        return false;
    }
    if (constant == 3) {
        *divisor = 3u;
        *multiplier = UINT32_C(0xaaaaaaab);
        *high_shift = 1u;
        return true;
    }
    if (constant == 5) {
        *divisor = 5u;
        *multiplier = UINT32_C(0xcccccccd);
        *high_shift = 2u;
        return true;
    }
    if (constant == 7) {
        *divisor = 7u;
        *multiplier = UINT32_C(0x24924925);
        *high_shift = 2u;
        return true;
    }
    return false;
}

static bool gen64_unsigned_power_of_two_divisor(
    Type* operation_type, Expr* divisor_expression,
    uint8_t* shift) {
    int64_t constant;
    uint64_t divisor;
    uint8_t amount = 0u;
    if (!operation_type || !shift || !type_is_integer(operation_type) ||
        !operation_type->is_unsigned ||
        (operation_type->size != 4 && operation_type->size != 8) ||
        !divisor_expression ||
        !expr_eval_integer_constant(divisor_expression, &constant)) {
        return false;
    }
    divisor = (uint64_t)constant;
    if (operation_type->size == 4) divisor = (uint32_t)divisor;
    if (divisor == 0u) return false;
    if ((divisor & (divisor - 1u)) != 0u) return false;
    while (divisor > 1u) {
        divisor >>= 1u;
        ++amount;
    }
    *shift = amount;
    return true;
}

/* Lower integer atomic bitwise compound assignments as a CAS loop.  This
 * keeps the lvalue and RHS single-evaluation guarantees while making the
 * read/modify/write indivisible for every native integer width. */
static bool gen64_atomic_bitwise_assignment(Module* mod, Expr* expr) {
    Type* type;
    int retry_label;

    if (!expr || !expr->binary_lhs || !expr->binary_lhs->type ||
        !expr->binary_lhs->type->is_atomic) return false;
    if (expr->kind != EXPR_AND_ASSIGN && expr->kind != EXPR_OR_ASSIGN &&
        expr->kind != EXPR_XOR_ASSIGN) return false;

    type = expr->binary_lhs->type;
    if (!type_is_integer(type) && type->kind != TYPE_ENUM) {
        rcc_error(expr->loc,
                  "atomic bitwise assignment requires an integer object");
        return true;
    }
    if (type->size != 1 && type->size != 2 && type->size != 4 &&
        type->size != 8) {
        rcc_error(expr->loc,
                  "AMD64 atomic bitwise assignment has unsupported object width");
        return true;
    }

    gen64_expr(mod, expr->binary_rhs);
    emit64_normalize_atomic_value(mod, RAX, type);
    emit64_push_reg(mod, RAX); /* Operand. */
    gen64_lvalue(mod, expr->binary_lhs);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_load_typed(mod, RAX, RCX, 0, type);
    retry_label = new_label64();
    emit64_label(mod, retry_label);
    emit64_mov_reg_reg(mod, RDX, RAX);
    emit64_mov_reg_mem(mod, R8, RSP, 0);
    if (expr->kind == EXPR_AND_ASSIGN) {
        emit64_and_reg_reg(mod, RDX, R8);
    } else if (expr->kind == EXPR_OR_ASSIGN) {
        emit64_or_reg_reg(mod, RDX, R8);
    } else {
        emit64_xor_reg_reg(mod, RDX, R8);
    }
    emit64_normalize_atomic_value(mod, RDX, type);
    emit64_atomic_cmpxchg_width(mod, RDX, RCX, type);
    emit64_jcc_label(mod, CC64_NE, retry_label);
    emit64_mov_reg_reg(mod, RAX, RDX);
    emit64_add_reg_imm(mod, RSP, 8);
    return true;
}

/* Lower integer multiply/divide/remainder/shift compound assignments as a
 * compare/exchange loop.  The operand is evaluated once, while every retry
 * recomputes the candidate from the value observed by CMPXCHG. */
static bool gen64_atomic_arithmetic_assignment(Module* mod, Expr* expr) {
    Type* type;
    int retry_label;
    bool division;
    bool remainder;

    if (!expr || !expr->binary_lhs || !expr->binary_lhs->type ||
        !expr->binary_lhs->type->is_atomic) return false;
    if (expr->kind != EXPR_MUL_ASSIGN && expr->kind != EXPR_DIV_ASSIGN &&
        expr->kind != EXPR_MOD_ASSIGN && expr->kind != EXPR_LSHIFT_ASSIGN &&
        expr->kind != EXPR_RSHIFT_ASSIGN) return false;
    type = expr->binary_lhs->type;
    if (!type_is_integer(type) && type->kind != TYPE_ENUM) {
        rcc_error(expr->loc,
                  "atomic arithmetic assignment requires an integer object");
        return true;
    }
    if (type->size != 1 && type->size != 2 && type->size != 4 &&
        type->size != 8) {
        rcc_error(expr->loc,
                  "AMD64 atomic arithmetic assignment has unsupported object width");
        return true;
    }

    division = expr->kind == EXPR_DIV_ASSIGN || expr->kind == EXPR_MOD_ASSIGN;
    remainder = expr->kind == EXPR_MOD_ASSIGN;
    gen64_expr(mod, expr->binary_rhs);
    emit64_normalize_atomic_value(mod, RAX, type);
    emit64_push_reg(mod, RAX); /* Operand. */
    gen64_lvalue(mod, expr->binary_lhs);
    /* Keep the object address in a legacy register: the narrow CMPXCHG
     * encodings below do not carry a REX prefix, so an extended base register
     * would be decoded as its low three-bit alias. */
    emit64_mov_reg_reg(mod, RDI, RAX);
    emit64_load_typed(mod, RAX, RDI, 0, type);
    retry_label = new_label64();
    emit64_label(mod, retry_label);
    emit64_mov_reg_reg(mod, R10, RAX); /* Expected snapshot. */
    emit64_mov_reg_mem(mod, R8, RSP, 0);
    if (division) {
        emit64_mov_reg_reg(mod, RAX, R10);
        if (type->is_unsigned) emit64_xor_reg_reg(mod, RDX, RDX);
        else emit64_cqo(mod);
        if (type->is_unsigned) emit64_div_reg(mod, R8);
        else emit64_idiv_reg(mod, R8);
        if (remainder) {
            /* RDX already contains the remainder. */
        } else {
            emit64_mov_reg_reg(mod, RDX, RAX);
        }
        emit64_mov_reg_reg(mod, RAX, R10);
    } else {
        emit64_mov_reg_reg(mod, RDX, R10);
        if (expr->kind == EXPR_MUL_ASSIGN) {
            emit64_imul_reg_reg(mod, RDX, R8);
        } else {
            emit64_mov_reg_reg(mod, RCX, R8);
            if (expr->kind == EXPR_LSHIFT_ASSIGN) {
                emit64_shl_reg_cl(mod, RDX);
            } else if (type->is_unsigned) {
                emit64_shr_reg_cl(mod, RDX);
            } else {
                emit64_sar_reg_cl(mod, RDX);
            }
        }
    }
    emit64_normalize_atomic_value(mod, RDX, type);
    emit64_atomic_cmpxchg_width(mod, RDX, RDI, type);
    emit64_jcc_label(mod, CC64_NE, retry_label);
    emit64_mov_reg_reg(mod, RAX, RDX);
    emit64_add_reg_imm(mod, RSP, 8);
    return true;
}

static bool gen64_expr_is_lvalue(Expr* expression) {
    if (!expression) return false;
    if (expression->kind == EXPR_CAST && expression->type &&
        expression->type->is_reference &&
        !expression->type->is_rvalue_reference &&
        (expression->cxx_cast_kind == CXX_CAST_NONE ||
         expression->cxx_cast_kind == CXX_CAST_STATIC ||
         expression->cxx_cast_kind == CXX_CAST_CONST ||
         expression->cxx_cast_kind == CXX_CAST_DYNAMIC)) {
        return gen64_expr_is_lvalue(expression->cast_expr);
    }
    switch (expression->kind) {
        case EXPR_IDENT:
        case EXPR_DEREF:
        case EXPR_INDEX:
        case EXPR_PTR_MEMBER:
            return true;
        case EXPR_COMPOUND:
            return !rcc_parser_is_cxx_mode();
        case EXPR_STRING_LIT:
            return rcc_parser_is_cxx_mode();
        case EXPR_MEMBER:
            return !expression->cxx_member_xvalue;
        case EXPR_CXX_MEMBER_PTR_DOT:
            return !expression->cxx_member_xvalue;
        case EXPR_CXX_MEMBER_PTR_ARROW:
            return true;
        case EXPR_COND:
            return expression->cxx_conditional_lvalue;
        case EXPR_COMMA:
            if (expression->cxx_synthesized_defaulted_array_loop) {
                return false;
            }
            return rcc_parser_is_cxx_mode() &&
                   gen64_expr_is_lvalue(expression->binary_rhs);
        case EXPR_CALL:
            return expression->type && expression->type->is_reference &&
                   !expression->type->is_rvalue_reference;
        default:
            return false;
    }
}

static bool gen64_expr_is_xvalue(Expr* expression) {
    if (expression && expression->kind == EXPR_COMMA) {
        return rcc_parser_is_cxx_mode() &&
               gen64_expr_is_xvalue(expression->binary_rhs);
    }
    if (expression && expression->kind == EXPR_COND) {
        return expression->cxx_conditional_xvalue;
    }
    if (expression && expression->kind == EXPR_MEMBER) {
        return expression->cxx_member_xvalue;
    }
    if (expression && expression->kind == EXPR_CXX_MEMBER_PTR_DOT) {
        return expression->cxx_member_xvalue;
    }
    return expression && expression->type &&
           expression->type->is_reference &&
           expression->type->is_rvalue_reference &&
           (expression->kind == EXPR_CAST ||
            expression->kind == EXPR_CALL);
}

/* Return the prvalue whose storage is extended through a direct && cast.
 * Calls or names that already denote xvalues keep their own lifetime. */
static Expr* gen64_reference_temporary_source(Expr* expression) {
    Type* cast_type;
    Expr* source;
    if (!expression || expression->kind != EXPR_CAST) return NULL;
    cast_type = expression->cast_type;
    source = expression->cast_expr;
    if (!cast_type || !cast_type->is_reference ||
        !cast_type->is_rvalue_reference || !source) {
        return NULL;
    }
    if (!gen64_expr_is_lvalue(source) && !gen64_expr_is_xvalue(source)) {
        return source;
    }
    return gen64_reference_temporary_source(source);
}

static bool gen64_reference_argument_needs_temporary(Type* passed_type,
                                                     Expr* argument) {
    Type* referred_type;
    if (!passed_type || !passed_type->is_reference || !argument ||
        gen64_expr_is_lvalue(argument) || gen64_expr_is_xvalue(argument)) {
        return false;
    }
    referred_type = passed_type->base;
    while (referred_type && referred_type->kind == TYPE_ARRAY) {
        if (referred_type->is_const) return true;
        referred_type = referred_type->base;
    }
    return passed_type->is_rvalue_reference ||
           (referred_type && referred_type->is_const);
}

static bool gen64_type_has_vla(const Type* type) {
    return type && type->kind == TYPE_ARRAY &&
           (type->array_bound != NULL || gen64_type_has_vla(type->base));
}

/* Pointer objects have fixed storage, but a pointer-to-VLA parameter still
 * carries runtime array bounds that must be captured at function entry. */
static bool gen64_type_has_vla_any(const Type* type) {
    if (!type) return false;
    if (type->kind == TYPE_ARRAY) {
        return type->array_bound != NULL || gen64_type_has_vla_any(type->base);
    }
    return type->kind == TYPE_PTR && gen64_type_has_vla_any(type->base);
}

/* typeof(expression) evaluates its operand when the resulting type is
 * variably modified. Nested typeof operands are evaluated from the inner
 * type outward, before the VLA extents that consume that type. */
static void gen64_typeof_runtime_evaluations(Module* mod, Type* type) {
    if (!type) return;
    if (type->kind == TYPE_PTR || type->kind == TYPE_ARRAY ||
        type->kind == TYPE_VECTOR) {
        gen64_typeof_runtime_evaluations(mod, type->base);
    } else if (type->kind == TYPE_FUNC) {
        gen64_typeof_runtime_evaluations(mod, type->ret_type);
        for (TypeParam* parameter = type->params; parameter;
             parameter = parameter->next) {
            gen64_typeof_runtime_evaluations(mod, parameter->type);
        }
    }
    if (type->c_typeof_runtime_expression &&
        !type->c_typeof_runtime_expression
             ->c_typeof_runtime_evaluation_emitted) {
        gen64_expr(mod, type->c_typeof_runtime_expression);
        type->c_typeof_runtime_expression
            ->c_typeof_runtime_evaluation_emitted = true;
    }
}

static void gen64_vla_typedef_bound_evaluations(Module* mod, Type* type,
                                                Decl* owner,
                                                bool inherited_typeof) {
    if (!type) return;
    inherited_typeof = inherited_typeof ||
                       type->c_typeof_operand_type != NULL;
    if (type->kind == TYPE_PTR || type->kind == TYPE_ARRAY ||
        type->kind == TYPE_VECTOR) {
        gen64_vla_typedef_bound_evaluations(mod, type->base,
                                            owner, inherited_typeof);
    }
    if (type->kind == TYPE_ARRAY && type->array_bound &&
        !inherited_typeof &&
        type->array_bound->c_vla_typedef_owner == owner &&
        type->array_bound->c_vla_saved_bound_offset < 0) {
        gen64_expr(mod, type->array_bound);
        emit64_mov_mem_reg(mod, RBP,
                           type->array_bound->c_vla_saved_bound_offset, RAX);
    }
}

static void gen64_vla_extent(Module* mod, Type* type) {
    if (!type || type->kind != TYPE_ARRAY) {
        emit64_mov_reg_imm32(mod, RAX, type && type->size > 0
            ? (uint32_t)type->size : 0u);
        return;
    }
    if (type->base && type->base->kind == TYPE_ARRAY) {
        gen64_vla_extent(mod, type->base);
    } else {
        emit64_mov_reg_imm32(mod, RAX, type->base && type->base->size > 0
            ? (uint32_t)type->base->size : 0u);
    }
    emit64_push_reg(mod, RAX);
    if (type->array_bound) {
        if (type->array_bound->c_vla_saved_bound_offset < 0) {
            emit64_mov_reg_mem(mod, RAX, RBP,
                               type->array_bound->c_vla_saved_bound_offset);
        } else {
            gen64_expr(mod, type->array_bound);
        }
    } else {
        emit64_mov_reg_imm32(mod, RAX, type->array_len > 0
            ? (uint32_t)type->array_len : 0u);
    }
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_pop_reg(mod, RAX);
    emit64_imul_reg_reg(mod, RAX, RCX);
}

static int gen64_vla_dimension_count(const Type* type) {
    if (!type) return 0;
    if (type->kind == TYPE_PTR) {
        return gen64_vla_dimension_count(type->base);
    }
    if (type->kind != TYPE_ARRAY) return 0;
    return 1 + gen64_vla_dimension_count(type->base);
}

static int gen64_vla_extent_index(const Type* owner, const Type* target) {
    const Type* cursor = owner;
    int below;
    if (cursor && cursor->kind == TYPE_PTR) cursor = cursor->base;
    for (; cursor && cursor->kind == TYPE_ARRAY; cursor = cursor->base) {
        if (cursor == target) {
            below = 0;
            for (cursor = target->base;
                 cursor && cursor->kind == TYPE_ARRAY;
                 cursor = cursor->base) {
                ++below;
            }
            return below;
        }
    }
    return -1;
}

static bool gen64_saved_vla_extent(Module* mod, Type* type,
                                   Expr* expression);

static Decl* gen64_vla_owner(Expr* expression) {
    while (expression) {
        if (expression->kind == EXPR_INDEX) {
            expression = expression->index_base;
        } else if (expression->kind == EXPR_DEREF ||
                   expression->kind == EXPR_ADDR ||
                   expression->kind == EXPR_PREINC ||
                   expression->kind == EXPR_PREDEC ||
                   expression->kind == EXPR_POSTINC ||
                   expression->kind == EXPR_POSTDEC) {
            expression = expression->unary_operand;
        } else if (expression->kind == EXPR_CAST) {
            expression = expression->cast_expr;
        } else if (expression->kind == EXPR_COMMA) {
            expression = expression->binary_rhs;
        } else if (expression->kind == EXPR_ADD ||
                   expression->kind == EXPR_SUB) {
            Type* left_type = expression->binary_lhs
                ? expression->binary_lhs->type : NULL;
            Type* right_type = expression->binary_rhs
                ? expression->binary_rhs->type : NULL;
            if (left_type && (left_type->kind == TYPE_PTR ||
                              left_type->kind == TYPE_ARRAY)) {
                expression = expression->binary_lhs;
            } else if (right_type && (right_type->kind == TYPE_PTR ||
                                      right_type->kind == TYPE_ARRAY)) {
                expression = expression->binary_rhs;
            } else {
                break;
            }
        } else {
            break;
        }
    }
    if (expression && expression->kind == EXPR_IDENT &&
        expression->ident_decl &&
        (expression->ident_decl->kind == DECL_VAR ||
         expression->ident_decl->kind == DECL_PARAM)) {
        return expression->ident_decl;
    }
    return NULL;
}

static void gen64_vla_extents(Module* mod, Type* type, Type* source_type,
                              Expr* source_expression, Decl* declaration,
                              int* slot_index) {
    Type* source_base;
    if (type && type->c_typeof_operand_type) {
        source_type = type->c_typeof_operand_type;
        source_expression = type->c_typeof_runtime_expression;
    }
    if (!source_type) source_type = type;
    source_base = source_type &&
        (source_type->kind == TYPE_PTR || source_type->kind == TYPE_ARRAY ||
         source_type->kind == TYPE_VECTOR)
        ? source_type->base : (type ? type->base : NULL);
    if (type && type->kind == TYPE_PTR) {
        gen64_vla_extents(mod, type->base, source_base, source_expression,
                          declaration, slot_index);
        return;
    }
    if (!type || type->kind != TYPE_ARRAY) {
        emit64_mov_reg_imm32(mod, RAX, type && type->size > 0
            ? (uint32_t)type->size : 0u);
        return;
    }
    if (type->base && type->base->kind == TYPE_ARRAY) {
        gen64_vla_extents(mod, type->base, source_base, source_expression,
                          declaration, slot_index);
    } else {
        emit64_mov_reg_imm32(mod, RAX, type->base && type->base->size > 0
            ? (uint32_t)type->base->size : 0u);
    }
    bool reused_typeof_bound = type->array_bound &&
        type->array_bound->c_vla_shared_typeof_bound &&
        type->array_bound->c_vla_shared_bound_owner;
    if (reused_typeof_bound) {
        Expr* bound = type->array_bound;
        Decl* owner = bound->c_vla_shared_bound_owner;
        int index = bound->c_vla_shared_bound_index;
        emit64_mov_reg_mem(mod, RAX, RBP,
                           owner->var_vla_extent_offset + index * 8);
    } else if (!gen64_saved_vla_extent(mod, source_type, source_expression)) {
        emit64_push_reg(mod, RAX);
        if (type->array_bound) {
            if (type->array_bound->c_vla_saved_bound_offset < 0) {
                emit64_mov_reg_mem(
                    mod, RAX, RBP,
                    type->array_bound->c_vla_saved_bound_offset);
            } else {
                gen64_expr(mod, type->array_bound);
            }
        } else {
            emit64_mov_reg_imm32(mod, RAX, type->array_len > 0
                ? (uint32_t)type->array_len : 0u);
        }
        emit64_mov_reg_reg(mod, RCX, RAX);
        emit64_pop_reg(mod, RAX);
        emit64_imul_reg_reg(mod, RAX, RCX);
    }
    if (declaration && declaration->var_vla_extent_count > 0 &&
        slot_index && *slot_index < declaration->var_vla_extent_count) {
        emit64_mov_mem_reg(mod, RBP,
                           declaration->var_vla_extent_offset +
                               *slot_index * 8,
                           RAX);
        if (type->array_bound &&
            type->array_bound->c_vla_shared_typeof_bound &&
            !type->array_bound->c_vla_shared_bound_owner) {
            type->array_bound->c_vla_shared_bound_owner = declaration;
            type->array_bound->c_vla_shared_bound_index = *slot_index;
        }
    }
    if (slot_index) ++*slot_index;
}

static bool gen64_saved_vla_extent(Module* mod, Type* type,
                                   Expr* expression) {
    Decl* owner = gen64_vla_owner(expression);
    Type* owner_type;
    int index;
    if (!owner || owner->var_vla_extent_count <= 0) return false;
    owner_type = owner->param_array_type ? owner->param_array_type : owner->type;
    index = gen64_vla_extent_index(owner_type, type);
    if (index < 0 || index >= owner->var_vla_extent_count) return false;
    emit64_mov_reg_mem(mod, RAX, RBP,
                       owner->var_vla_extent_offset + index * 8);
    return true;
}

static void gen64_vla_extent_for_expr(Module* mod, Type* type,
                                      Expr* expression) {
    if (!gen64_saved_vla_extent(mod, type, expression)) {
        gen64_vla_extent(mod, type);
    }
}

static bool gen64_pointer_stride_is_dynamic(const Type* type) {
    return type && (type->kind == TYPE_PTR || type->kind == TYPE_ARRAY) &&
           type->base &&
           type->base->kind == TYPE_ARRAY &&
           gen64_type_has_vla(type->base);
}

static void gen64_vla_alloc(Module* mod, Decl* decl) {
    int slot_index = 0;
    int probe_loop_label;
    int probe_partial_label;
    int probe_done_label;
    unsigned alignment = decl->type && decl->type->align > 0
        ? (unsigned)decl->type->align : 1u;
    gen64_typeof_runtime_evaluations(mod, decl->type);
    gen64_vla_extents(mod, decl->type, NULL, NULL, decl, &slot_index);
    emit64_mov_mem_reg(mod, RBP, decl->var_vla_size_offset, RAX);

    /* Compute the aligned low address first, then probe the full distance to
     * it.  R10 keeps the target while RAX becomes the extent including the
     * alignment padding; probing only the source byte count can otherwise
     * skip the guard page introduced by that padding. */
    if (alignment > 1) {
        if (alignment > RCC_MAX_SUPPORTED_ALIGNMENT ||
            (alignment & (alignment - 1u)) != 0u) {
            rcc_error(decl->loc, "VLA alignment is unsupported");
            return;
        }
        emit64_mov_reg_reg(mod, R10, RSP);
        emit64_sub_reg_reg(mod, R10, RAX);
        emit64_mov_reg_imm64(mod, R11, ~(uint64_t)(alignment - 1u));
        emit64_and_reg_reg(mod, R10, R11);
        emit64_mov_reg_reg(mod, RAX, RSP);
        emit64_sub_reg_reg(mod, RAX, R10);
    }

    /* Probe downward in page-sized steps so a large VLA cannot jump over
     * the stack guard.  Keep the original object byte extent in its VLA
     * slot, while RAX includes any padding needed for object alignment. */
    probe_loop_label = new_label64();
    probe_partial_label = new_label64();
    probe_done_label = new_label64();
    emit64_label(mod, probe_loop_label);
    emit64_cmp_reg_imm(mod, RAX, 4096);
    emit64_jcc_label(mod, CC64_BE, probe_partial_label);
    emit64_sub_reg_imm(mod, RSP, 4096);
    emit64_mov_mem_reg8(mod, RSP, 0, RAX);
    emit64_sub_reg_imm(mod, RAX, 4096);
    emit64_jmp_label(mod, probe_loop_label);
    emit64_label(mod, probe_partial_label);
    emit64_test_reg_reg(mod, RAX, RAX);
    emit64_jcc_label(mod, CC64_E, probe_done_label);
    emit64_sub_reg_reg(mod, RSP, RAX);
    emit64_mov_mem_reg8(mod, RSP, 0, RAX);
    emit64_label(mod, probe_done_label);
    emit64_mov_reg_reg(mod, RAX, RSP);
    emit64_mov_mem_reg(mod, RBP, decl->var_offset, RAX);
}

/* Probe each page of a large fixed frame before using its locals.  RAX is
 * volatile and is not an incoming argument register in either x64 ABI. */
static void gen64_static_stack_frame(Module* mod, int stack_size) {
    int probe_loop_label;
    int probe_partial_label;
    int probe_done_label;
    if (stack_size <= 0) return;
    if (stack_size < 4096) {
        emit64_sub_reg_imm(mod, RSP, stack_size);
        return;
    }
    probe_loop_label = new_label64();
    probe_partial_label = new_label64();
    probe_done_label = new_label64();
    emit64_mov_reg_imm32(mod, RAX, (uint32_t)stack_size);
    emit64_label(mod, probe_loop_label);
    emit64_cmp_reg_imm(mod, RAX, 4096);
    emit64_jcc_label(mod, CC64_BE, probe_partial_label);
    emit64_sub_reg_imm(mod, RSP, 4096);
    emit64_mov_mem_reg8(mod, RSP, 0, RAX);
    emit64_sub_reg_imm(mod, RAX, 4096);
    emit64_jmp_label(mod, probe_loop_label);
    emit64_label(mod, probe_partial_label);
    emit64_test_reg_reg(mod, RAX, RAX);
    emit64_jcc_label(mod, CC64_E, probe_done_label);
    emit64_sub_reg_reg(mod, RSP, RAX);
    emit64_mov_mem_reg8(mod, RSP, 0, RAX);
    emit64_label(mod, probe_done_label);
}

static void gen64_vla_parameter_extents(Module* mod, Decl* decl) {
    if (!decl) return;
    for (DeclList* parameter = decl->func_params; parameter;
         parameter = parameter->next) {
        Decl* value = parameter->decl;
        int slot_index = 0;
        if (!value || value->var_vla_extent_count <= 0 ||
            !value->param_array_type ||
            !gen64_type_has_vla_any(value->param_array_type)) {
            continue;
        }
        gen64_vla_extents(mod, value->param_array_type, NULL, NULL,
                          value, &slot_index);
    }
}

static bool gen64_is_floating(const Type* type) {
    return type && (type->kind == TYPE_FLOAT || type->kind == TYPE_DOUBLE);
}

static void emit64_jmp_label(Module* mod, int label);

typedef enum {
    GEN64_CLASS_NONE,
    GEN64_CLASS_INTEGER,
    GEN64_CLASS_SSE,
    GEN64_CLASS_MEMORY
} Gen64Class;

typedef struct {
    Gen64Class classes[2];
    int count;
    bool memory;
} Gen64AggregateClass;

static Gen64AggregateClass gen64_empty_aggregate_class(void) {
    Gen64AggregateClass result;
    result.classes[0] = GEN64_CLASS_NONE;
    result.classes[1] = GEN64_CLASS_NONE;
    result.count = 0;
    result.memory = false;
    return result;
}

typedef struct {
    Gen64AggregateClass aggregate;
    bool is_aggregate;
    bool indirect_class;
    bool materialize_reference_temporary;
    bool memory;
    int storage;
    int temp_offset;
    int value_temp_offset;
    int stack_offset;
    int gp_start;
    int fp_start;
} Gen64CallArg;

typedef struct {
    const ExprList* argument;
    Type* type;
    Gen64CallArg abi;
    size_t record_offset;
} Gen64PlacementCallArg64;

static bool gen64_cxx_indirect_parameter(const Type* type) {
    return rcc_sema_cxx_is_nontrivial_for_calls((Type*)type) &&
           !type->is_reference &&
           (type->kind == TYPE_STRUCT || type->kind == TYPE_UNION);
}

static Gen64Class gen64_merge_class(Gen64Class left, Gen64Class right) {
    if (left == GEN64_CLASS_MEMORY || right == GEN64_CLASS_MEMORY) {
        return GEN64_CLASS_MEMORY;
    }
    if (left == GEN64_CLASS_NONE) return right;
    if (right == GEN64_CLASS_NONE || left == right) return left;
    /* INTEGER dominates SSE for a mixed eightbyte. */
    return GEN64_CLASS_INTEGER;
}

static bool gen64_classify_type_at(const Type* type, int base_offset,
                                   Gen64AggregateClass* result) {
    if (!type || !result || base_offset < 0 || type->size <= 0 ||
        base_offset > 16 - type->size) {
        return false;
    }
    if (type->align > 1 && base_offset % type->align != 0) return false;
    if (type->kind == TYPE_FLOAT || type->kind == TYPE_DOUBLE) {
        int index = base_offset / 8;
        result->classes[index] = gen64_merge_class(
            result->classes[index], GEN64_CLASS_SSE);
        return true;
    }
    if (type->kind == TYPE_ARRAY) {
        if (type->array_len <= 0 || !type->base) return false;
        for (int index = 0; index < type->array_len; ++index) {
            int64_t offset = (int64_t)base_offset +
                             (int64_t)index * type->base->size;
            if (offset > INT_MAX ||
                !gen64_classify_type_at(type->base, (int)offset, result)) {
                return false;
            }
        }
        return true;
    }
    if (type->kind == TYPE_STRUCT || type->kind == TYPE_UNION) {
        if (!type->is_complete || !type->fields ||
            rcc_sema_cxx_is_nontrivial_for_calls((Type*)type)) {
            return false;
        }
        for (const TypeField* field = type->fields; field;
             field = field->next) {
            if (field->offset < 0 || field->offset > type->size ||
                /* SysV classifies an aggregate as MEMORY when a field is
                 * not naturally aligned.  The containing type's alignment
                 * may be one after #pragma pack, so checking only the
                 * aggregate alignment would incorrectly pass a long long or
                 * double beginning in the middle of an eightbyte. */
                (field->type && field->type->align > 1 &&
                 field->offset % field->type->align != 0) ||
                !gen64_classify_type_at(field->type,
                                        base_offset + field->offset,
                                        result)) {
                return false;
            }
        }
        return true;
    }
    if (type_is_integer((Type*)type) || type->kind == TYPE_ENUM ||
        type->kind == TYPE_PTR || type->kind == TYPE_NULLPTR) {
        int first = base_offset / 8;
        int last = (base_offset + type->size - 1) / 8;
        for (int index = first; index <= last && index < 2; ++index) {
            result->classes[index] = gen64_merge_class(
                result->classes[index], GEN64_CLASS_INTEGER);
        }
        return last < 2;
    }
    return false;
}

static Gen64AggregateClass gen64_classify_aggregate(const Type* type) {
    Gen64AggregateClass result = {{GEN64_CLASS_NONE, GEN64_CLASS_NONE}, 0,
                                  false};
    if (!type || (type->kind != TYPE_STRUCT && type->kind != TYPE_UNION &&
                  type->kind != TYPE_VECTOR &&
                  !type_is_cxx_member_function_pointer(type)) ||
        type->size <= 0 || type->size > 16 ||
        !gen64_classify_type_at(type, 0, &result)) {
        result.memory = true;
        result.count = type && type->size > 0
            ? (type->size + 7) / 8 : 0;
        return result;
    }
    result.count = (type->size + 7) / 8;
    for (int index = 0; index < result.count; ++index) {
        if (result.classes[index] == GEN64_CLASS_NONE) {
            result.classes[index] = GEN64_CLASS_INTEGER;
        }
        if (result.classes[index] == GEN64_CLASS_MEMORY) {
            result.memory = true;
        }
    }
    return result;
}

static bool gen64_is_aggregate(const Type* type) {
    return type && (type->kind == TYPE_STRUCT ||
                    type->kind == TYPE_UNION ||
                    type->kind == TYPE_VECTOR ||
                    type_is_cxx_member_function_pointer(type));
}

static int gen64_aggregate_storage(const Type* type) {
    int size = type ? type->size : 0;
    if (size <= 0) size = 1;
    return (size + 7) & ~7;
}

static void gen64_layout_placement_call_argument(
    Type* type, Gen64CallArg* argument,
    size_t* gp_cursor, size_t* fp_cursor) {
    if (!type || !argument || !gp_cursor || !fp_cursor) return;
    memset(argument, 0, sizeof(*argument));
    argument->indirect_class = gen64_cxx_indirect_parameter(type);
    argument->is_aggregate = !argument->indirect_class &&
        gen64_is_aggregate(type);
    argument->aggregate = argument->is_aggregate
        ? gen64_classify_aggregate(type) : gen64_empty_aggregate_class();
    argument->storage = argument->is_aggregate
        ? gen64_aggregate_storage(type) : 8;
    if (argument->is_aggregate) {
        int gp_count = 0;
        int fp_count = 0;
        if (!argument->aggregate.memory) {
            for (int index = 0; index < argument->aggregate.count; ++index) {
                if (argument->aggregate.classes[index] == GEN64_CLASS_INTEGER) {
                    ++gp_count;
                } else if (argument->aggregate.classes[index] ==
                           GEN64_CLASS_SSE) {
                    ++fp_count;
                }
            }
        }
        if (argument->aggregate.memory ||
            *gp_cursor + (size_t)gp_count > 6u ||
            *fp_cursor + (size_t)fp_count > 8u) {
            argument->memory = true;
        } else {
            argument->gp_start = (int)*gp_cursor;
            argument->fp_start = (int)*fp_cursor;
            *gp_cursor += (size_t)gp_count;
            *fp_cursor += (size_t)fp_count;
        }
    } else if ((type->is_reference || argument->indirect_class) &&
               *gp_cursor < 6u) {
        argument->gp_start = (int)(*gp_cursor)++;
    } else if ((type->is_reference || argument->indirect_class) ||
               gen64_is_floating(type)) {
        if (!(type->is_reference || argument->indirect_class) &&
            *fp_cursor < 8u) {
            argument->fp_start = (int)(*fp_cursor)++;
        } else {
            argument->memory = true;
        }
    } else if (*gp_cursor < 6u) {
        argument->gp_start = (int)(*gp_cursor)++;
    } else {
        argument->memory = true;
    }
}

static size_t gen64_cxx_array_placement_cleanup_record_size64(
    const CxxArrayPlacementCleanupThunk* thunk) {
    const TypeParam* parameter = thunk && thunk->deallocation_function &&
            thunk->deallocation_function->type &&
            thunk->deallocation_function->type->kind == TYPE_FUNC
        ? thunk->deallocation_function->type->params : NULL;
    size_t size = 8u;
    if (parameter) parameter = parameter->next;
    while (parameter) {
        size_t slot_size = gen64_cxx_indirect_parameter(parameter->type)
            ? 8u : gen64_is_aggregate(parameter->type)
                ? (size_t)gen64_aggregate_storage(parameter->type) : 8u;
        size_t slot_alignment = parameter->type &&
                parameter->type->align > 8
            ? (size_t)parameter->type->align : 8u;
        size_t remainder = size & (slot_alignment - 1u);
        if (remainder != 0u) {
            size_t padding = slot_alignment - remainder;
            if (padding > (size_t)INT_MAX - size) return 0u;
            size += padding;
        }
        if (slot_size > (size_t)INT_MAX - size) return 0u;
        size += slot_size;
        parameter = parameter->next;
    }
    if (size > (size_t)INT_MAX - 15u) return 0u;
    return (size + 15u) & ~(size_t)15u;
}

static void gen64_align_overflow_argument(
    Module* mod, int address_reg, const Type* type) {
    int alignment = type ? type->align : 0;
    if (alignment <= 8) return;
    emit64_add_reg_imm(mod, address_reg, alignment - 1);
    emit64_mov_reg_imm64(mod, RAX, ~(uint64_t)(alignment - 1));
    emit64_and_reg_reg(mod, address_reg, RAX);
}

static void gen64_copy_memory(Module* mod, int destination_base,
                              int32_t destination_offset, int source_base,
                              int32_t source_offset, int size) {
    int source_address_base = source_base;
    int offset = 0;
    /* The byte tail uses RAX as its load scratch.  Preserve an aggregate
     * address that is already in RAX before that loop; otherwise the first
     * byte load changes the address used by every following byte. */
    if (source_base == RAX) {
        source_address_base = destination_base == R11 ? R10 : R11;
        emit64_mov_reg_reg(mod, source_address_base, RAX);
    }
    while (offset + 8 <= size) {
        emit64_mov_reg_mem(mod, RAX, source_address_base,
                           source_offset + offset);
        emit64_mov_mem_reg(mod, destination_base,
                           destination_offset + offset, RAX);
        offset += 8;
    }
    while (offset < size) {
        emit64_load_typed(mod, RAX, source_address_base,
                          source_offset + offset, type_uchar);
        emit64_store_typed(mod, destination_base,
                           destination_offset + offset, RAX, type_uchar);
        ++offset;
    }
}

static void gen64_materialize_aggregate(Module* mod, Expr* expression,
                                         Expr* source) {
    if (!expression || !source || expression->aggregate_offset >= 0 ||
        !gen64_is_aggregate(expression->type)) {
        rcc_error(expression ? expression->loc : (SourceLoc){"<aggregate>", 0, 0},
                  "aggregate expression has no automatic result slot");
        return;
    }
    gen64_lvalue(mod, source);
    /* gen64_copy_memory uses RAX as its load scratch register. Preserve the
     * selected aggregate address before copying more than one word. */
    emit64_mov_reg_reg(mod, R11, RAX);
    gen64_copy_memory(mod, RBP, expression->aggregate_offset,
                      R11, 0, expression->type->size);
}

static int gen64_float_width(const Type* type) {
    return type && type->kind == TYPE_FLOAT ? 4 : 8;
}

static void gen64_float_binary_raw(Module* mod, int operation, int width) {
    emit64_mov_xmm_from_gpr(mod, 0, RAX, width);
    emit64_mov_xmm_from_gpr(mod, 1, RCX, width);
    emit64_sse_binary(mod, operation, 0, 1, width);
    emit64_mov_gpr_from_xmm(mod, RAX, 0, width);
}

static void gen64_float_literal(Module* mod, const Expr* expression) {
    uint64_t bits = 0u;
    if (expression->type && expression->type->kind == TYPE_FLOAT) {
        float value = (float)expression->float_val;
        memcpy(&bits, &value, sizeof(value));
    } else {
        double value = expression->float_val;
        memcpy(&bits, &value, sizeof(value));
    }
    emit64_mov_reg_imm64(mod, RAX, bits);
}

static void gen64_integer_to_float(Module* mod, const Type* source_type,
                                   int destination_width) {
    const Type* integer_type = source_type;
    int source_width;
    if (integer_type->kind == TYPE_ENUM &&
        integer_type->enum_underlying_type) {
        integer_type = integer_type->enum_underlying_type;
    }
    source_width = integer_type->size >= 8 ? 8 : 4;
    if (source_width == 8 && integer_type->is_unsigned) {
        int lower_half_label = new_label64();
        int done_label = new_label64();
        /* CVTSI2S* interprets a 64-bit source as signed.  Keep values below
         * 2^63 on that fast path; for the upper half, convert ceil(value/2)
         * and double the floating result to preserve rounding. */
        emit64_test_reg_reg(mod, RAX, RAX);
        emit64_jcc_label(mod, CC64_NS, lower_half_label);
        emit64_mov_reg_reg(mod, RCX, RAX);
        emit64_shr_reg_imm(mod, RCX, 1u);
        emit64_mov_reg_imm64(mod, RDX, 1u);
        emit64_and_reg_reg(mod, RAX, RDX);
        emit64_or_reg_reg(mod, RCX, RAX);
        emit64_int_to_sse(mod, 0, RCX, 8, destination_width);
        emit64_sse_binary(mod, 0x58, 0, 0, destination_width);
        emit64_jmp_label(mod, done_label);
        emit64_label(mod, lower_half_label);
        emit64_int_to_sse(mod, 0, RAX, 8, destination_width);
        emit64_label(mod, done_label);
        return;
    }
    if (source_width == 4 && integer_type->is_unsigned) {
        /* CVTSI2S* treats its 32-bit source as signed. Zero-extend the
         * unsigned value to 64 bits first, then use the signed 64-bit form. */
        emit64_mov_reg_imm64(mod, RCX, UINT32_MAX);
        emit64_and_reg_reg(mod, RAX, RCX);
        emit64_int_to_sse(mod, 0, RAX, 8, destination_width);
        return;
    }
    emit64_int_to_sse(mod, 0, RAX, source_width, destination_width);
}

static void gen64_float_to_integer(Module* mod, const Type* source_type,
                                   const Type* destination_type) {
    int source_width = gen64_float_width(source_type);
    int destination_width = destination_type->size >= 8 ? 8 : 4;
    if (destination_width == 8 && destination_type->is_unsigned) {
        int high_half_label = new_label64();
        int done_label = new_label64();
        uint64_t limit_bits = source_width == 4
            ? UINT64_C(0x5f000000)
            : UINT64_C(0x43e0000000000000);
        emit64_mov_xmm_from_gpr(mod, 0, RAX, source_width);
        emit64_mov_reg_imm64(mod, RDX, limit_bits);
        emit64_mov_xmm_from_gpr(mod, 1, RDX, source_width);
        emit64_sse_compare(mod, 0, 1, source_width);
        emit64_jcc_label(mod, CC64_AE, high_half_label);
        emit64_sse_to_int(mod, RAX, 0, source_width, 8);
        emit64_jmp_label(mod, done_label);
        emit64_label(mod, high_half_label);
        /* The upper-half value is already integral at float/double precision.
         * Subtract 2^63 to fit CVTT's signed range, then restore the high bit. */
        emit64_sse_binary(mod, 0x5c, 0, 1, source_width);
        emit64_sse_to_int(mod, RAX, 0, source_width, 8);
        emit64_mov_reg_imm64(mod, RCX, UINT64_C(0x8000000000000000));
        emit64_or_reg_reg(mod, RAX, RCX);
        emit64_label(mod, done_label);
        return;
    }
    emit64_mov_xmm_from_gpr(mod, 0, RAX, source_width);
    emit64_sse_to_int(mod, RAX, 0, source_width, destination_width);
}

static void gen64_truth_value(Module* mod, const Type* type);
static void gen64_convert_to_float(Module* mod, Type* source_type,
                                   Type* destination_type);
static void gen64_convert_to_float_fenv(
    Module* mod, Type* source_type, Type* destination_type,
    const Expr* expression);

static void gen64_float_cast(Module* mod, Expr* expression) {
    Type* source_type = expression && expression->cast_expr
        ? expression->cast_expr->type : NULL;
    Type* destination_type = expression ? expression->type : NULL;
    int source_width;
    int destination_width;
    if (!source_type || !destination_type) {
        SourceLoc location;
        codegen64_expr_loc(&location, expression);
        rcc_error(location, "floating cast has no source or destination type");
        return;
    }
    gen64_expr(mod, expression->cast_expr);
    if (type_is_complex(source_type)) {
        Type* component_type = source_type->complex_component_type;
        if (destination_type->kind == TYPE_BOOL) {
            gen64_truth_value(mod, source_type);
        } else if (component_type) {
            emit64_load_typed(mod, RAX, RAX, 0, component_type);
            if (gen64_is_floating(destination_type)) {
                gen64_convert_to_float_fenv(mod, component_type,
                                            destination_type, expression);
            } else if (type_is_integer(destination_type) ||
                       destination_type->kind == TYPE_ENUM) {
                gen64_float_to_integer(mod, component_type,
                                       destination_type);
            }
        }
        return;
    }
    if (gen64_is_floating(destination_type)) {
        destination_width = gen64_float_width(destination_type);
        if (gen64_is_floating(source_type)) {
            source_width = gen64_float_width(source_type);
            if (source_width != destination_width) {
                emit64_mov_xmm_from_gpr(mod, 0, RAX, source_width);
                /* CVTSS2SD uses F3; CVTSD2SS uses F2. */
                emit64_sse_convert(mod, 0x5A, 0, 0,
                                   source_width == 4 ? 4 : 8);
                emit64_mov_gpr_from_xmm(mod, RAX, 0, destination_width);
            }
            return;
        }
        gen64_integer_to_float(mod, source_type, destination_width);
        emit64_mov_gpr_from_xmm(mod, RAX, 0, destination_width);
        return;
    }
    if (gen64_is_floating(source_type) && type_is_integer(destination_type)) {
        gen64_float_to_integer(mod, source_type, destination_type);
        return;
    }
    /* Integer casts retain the existing raw integer representation. */
}

/* Convert the raw value in RAX to the floating representation requested by
 * the usual arithmetic conversions.  Binary expressions keep their original
 * operand nodes, so code generation must perform this conversion explicitly
 * when one operand is an integer and the other is floating. */
static void gen64_convert_to_float(Module* mod, Type* source_type,
                                   Type* destination_type) {
    int source_width;
    int destination_width;
    bool converted = false;
    if (!source_type || !destination_type ||
        !gen64_is_floating(destination_type)) {
        return;
    }
    destination_width = gen64_float_width(destination_type);
    if (gen64_is_floating(source_type)) {
        source_width = gen64_float_width(source_type);
        if (source_width != destination_width) {
            emit64_mov_xmm_from_gpr(mod, 0, RAX, source_width);
            emit64_sse_convert(mod, 0x5A, 0, 0, source_width);
            converted = true;
        }
    } else if (type_is_integer(source_type) ||
               source_type->kind == TYPE_ENUM) {
        gen64_integer_to_float(mod, source_type, destination_width);
        converted = true;
    } else {
        return;
    }
    if (converted) {
        emit64_mov_gpr_from_xmm(mod, RAX, 0, destination_width);
    }
}

static void gen64_float_truth(Module* mod, Expr* expression) {
    int width = gen64_float_width(expression ? expression->type : NULL);
    gen64_expr(mod, expression);
    emit64_mov_xmm_from_gpr(mod, 0, RAX, width);
    emit64_sse_xor(mod, 1, 1, width);
    emit64_sse_compare(mod, 0, 1, width);
    emit64_setcc(mod, CC64_NE, RAX);
    emit64_movzx_r64_r8(mod, RAX, RAX);
    emit64_setcc(mod, CC64_P, RCX);
    emit64_movzx_r64_r8(mod, RCX, RCX);
    emit64_or_reg_reg(mod, RAX, RCX);
}

static void gen64_truth_value(Module* mod, const Type* type) {
    if (type_is_complex(type)) {
        Type* component_type = type->complex_component_type;
        int width = gen64_float_width(component_type);
        emit64_push_reg(mod, RAX); /* complex object address */
        emit64_mov_reg_mem(mod, R11, RSP, 0);
        emit64_mov_xmm_from_memory(mod, 0, R11, 0, width);
        emit64_sse_xor(mod, 1, 1, width);
        emit64_sse_compare(mod, 0, 1, width);
        emit64_setcc(mod, CC64_NE, RAX);
        emit64_movzx_r64_r8(mod, RAX, RAX);
        emit64_setcc(mod, CC64_P, RCX);
        emit64_movzx_r64_r8(mod, RCX, RCX);
        emit64_or_reg_reg(mod, RAX, RCX);
        emit64_push_reg(mod, RAX); /* real-component truth */
        emit64_mov_reg_mem(mod, R11, RSP, 8);
        emit64_mov_xmm_from_memory(
            mod, 0, R11, component_type->size, width);
        emit64_sse_xor(mod, 1, 1, width);
        emit64_sse_compare(mod, 0, 1, width);
        emit64_setcc(mod, CC64_NE, RAX);
        emit64_movzx_r64_r8(mod, RAX, RAX);
        emit64_setcc(mod, CC64_P, RCX);
        emit64_movzx_r64_r8(mod, RCX, RCX);
        emit64_or_reg_reg(mod, RAX, RCX);
        emit64_pop_reg(mod, RCX);
        emit64_or_reg_reg(mod, RAX, RCX);
        emit64_add_reg_imm(mod, RSP, 8);
        return;
    }
    if (gen64_is_floating(type)) {
        int width = gen64_float_width(type);
        emit64_mov_xmm_from_gpr(mod, 0, RAX, width);
        emit64_sse_xor(mod, 1, 1, width);
        emit64_sse_compare(mod, 0, 1, width);
        emit64_setcc(mod, CC64_NE, RAX);
        emit64_movzx_r64_r8(mod, RAX, RAX);
        emit64_setcc(mod, CC64_P, RCX);
        emit64_movzx_r64_r8(mod, RCX, RCX);
        emit64_or_reg_reg(mod, RAX, RCX);
        return;
    }
    emit64_test_reg_reg(mod, RAX, RAX);
    emit64_setcc(mod, CC64_NE, RAX);
    emit64_movzx_r64_r8(mod, RAX, RAX);
}

static void gen64_truth_expression(Module* mod, Expr* expression) {
    if (gen64_is_floating(expression ? expression->type : NULL)) {
        gen64_float_truth(mod, expression);
        return;
    }
    gen64_expr(mod, expression);
    gen64_truth_value(mod, expression ? expression->type : NULL);
}

static void gen64_float_compare(Module* mod, Expr* expression) {
    Type* comparison_type = type_common(expression->binary_lhs->type,
                                        expression->binary_rhs->type);
    int width = gen64_float_width(comparison_type);
    int first_cc;
    int second_cc = CC64_NP;
    bool disjunction = false;
    gen64_expr(mod, expression->binary_lhs);
    gen64_convert_to_float_fenv(mod, expression->binary_lhs->type,
                                comparison_type, expression);
    emit64_push_reg(mod, RAX);
    gen64_expr(mod, expression->binary_rhs);
    gen64_convert_to_float_fenv(mod, expression->binary_rhs->type,
                                comparison_type, expression);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_pop_reg(mod, RAX);
    emit64_mov_xmm_from_gpr(mod, 0, RAX, width);
    emit64_mov_xmm_from_gpr(mod, 1, RCX, width);
    emit64_sse_compare(mod, 0, 1, width);
    switch (expression->kind) {
        case EXPR_EQ: first_cc = CC64_E; break;
        case EXPR_NE: first_cc = CC64_NE; second_cc = CC64_P;
                      disjunction = true; break;
        case EXPR_LT: first_cc = CC64_B; break;
        case EXPR_GT: first_cc = CC64_A; break;
        case EXPR_LE: first_cc = CC64_BE; break;
        case EXPR_GE: first_cc = CC64_AE; break;
        default: first_cc = CC64_E; break;
    }
    emit64_setcc(mod, first_cc, RAX);
    emit64_movzx_r64_r8(mod, RAX, RAX);
    emit64_setcc(mod, second_cc, RCX);
    emit64_movzx_r64_r8(mod, RCX, RCX);
    if (disjunction) emit64_or_reg_reg(mod, RAX, RCX);
    else emit64_and_reg_reg(mod, RAX, RCX);
}

static void gen64_float_add_one(Module* mod, Expr* expression,
                                bool subtract, bool post) {
    Type* type = expression->type;
    int width = gen64_float_width(type);
    uint64_t bits;
    float one_float = 1.0f;
    double one_double = 1.0;
    bits = 0u;
    memcpy(&bits, width == 4 ? (void*)&one_float : (void*)&one_double,
           (size_t)width);
    gen64_lvalue(mod, expression->unary_operand);
    emit64_push_reg(mod, RAX);
    emit64_load_typed(mod, RAX, RAX, 0, type);
    if (post) emit64_push_reg(mod, RAX);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_mov_reg_imm64(mod, RAX, bits);
    gen64_float_binary_raw(mod, subtract ? 0x5C : 0x58, width);
    if (post) {
        emit64_mov_reg_reg(mod, RDX, RAX);
        emit64_pop_reg(mod, RAX);
    } else {
        emit64_mov_reg_reg(mod, RDX, RAX);
    }
    emit64_pop_reg(mod, RCX);
    emit64_store_typed(mod, RCX, 0, RDX, type);
}

static void emit64_label(Module* mod, int label);
static void emit64_jcc_label(Module* mod, int cc, int label);
static Type* current_function_return_type64 = NULL;
static Decl* current_function_decl64 = NULL;
/* The active handler still owns the transferred payload until its body has
 * completed.  INT_MAX means that code is not being emitted inside a catch. */
static int active_cxx_exception_frame_offset64 = INT_MAX;
static int current_function_sret_offset64 = 0;
static bool current_function_variadic64 = false;
static int current_function_va_gp_offset64 = 0;
static int current_function_va_fp_offset64 = 48;
static int current_function_va_overflow_offset64 = 0;
static int current_function_va_overflow_base_offset64 = 0;
static int current_function_va_reg_save_offset64 = 0;

static void gen64_function_epilogue(Module* mod,
                                   int frame_base_spill_offset)
{
    if (frame_base_spill_offset != 0) {
        emit64_mov_reg_mem(mod, RSP, RBP,
                           frame_base_spill_offset);
        emit64_pop_reg(mod, RBP);
        module_add_debug_frame_epilogue(mod, code_offset(mod),
                                        code_offset(mod) + 1u);
    } else {
        emit64_leave(mod);
    }
    emit64_ret(mod);
}

static Type* codegen64_comparison_type(Expr* expr);

static void gen64_spaceship_integer(Module* mod, Expr* expr) {
    int less_label = new_label64();
    int greater_label = new_label64();
    int end_label = new_label64();
    Type* comparison_type = codegen64_comparison_type(expr);
    bool unsigned_compare = comparison_type &&
        (comparison_type->is_unsigned || comparison_type->kind == TYPE_PTR);

    gen64_expr(mod, expr->binary_lhs);
    emit64_push_reg(mod, RAX);
    gen64_expr(mod, expr->binary_rhs);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_pop_reg(mod, RAX);
    emit64_cmp_reg_reg(mod, RAX, RCX);
    emit64_jcc_label(mod, unsigned_compare ? CC64_B : CC64_L, less_label);
    emit64_jcc_label(mod, unsigned_compare ? CC64_A : CC64_G, greater_label);
    emit64_mov_reg_imm32(mod, RAX, 0u);
    emit64_jmp_label(mod, end_label);
    emit64_label(mod, less_label);
    emit64_mov_reg_imm32(mod, RAX, UINT32_MAX);
    emit64_jmp_label(mod, end_label);
    emit64_label(mod, greater_label);
    emit64_mov_reg_imm32(mod, RAX, 1u);
    emit64_label(mod, end_label);
}

static void gen64_va_arg_aggregate(Module* mod, Expr* expression) {
    Gen64AggregateClass classification = gen64_classify_aggregate(
        expression ? expression->va_arg_type : NULL);
    Type* type = expression ? expression->va_arg_type : NULL;
    int overflow_label = new_label64();
    int done_label = new_label64();
    int gp_count = 0;
    int fp_count = 0;
    int rounded_size = gen64_aggregate_storage(type);

    if (!type || (!rcc_sema_cxx_is_nontrivial_for_calls(type) &&
                  expression->va_arg_result_offset >= 0)) {
        SourceLoc location;
        codegen64_expr_loc(&location, expression);
        rcc_error(location, "aggregate va_arg has no automatic result slot");
        return;
    }

    if (rcc_sema_cxx_is_nontrivial_for_calls(type)) {
        /* Itanium C++ ABI variadic class arguments are passed as pointers to
         * caller-owned temporaries. Retrieve that pointer from the GP save
         * area, or from the overflow area once GP registers are exhausted. */
        gen64_lvalue(mod, expression->va_list_operand);
        emit64_mov_reg_reg(mod, RCX, RAX);
        emit64_load_typed(mod, R8, RCX, 0, type_uint);
        emit64_cmp_reg_imm(mod, R8, 40);
        emit64_jcc_label(mod, CC64_A, overflow_label);
        emit64_mov_reg_mem(mod, R10, RCX, 16);
        emit64_mov_reg_reg(mod, RAX, R10);
        emit64_add_reg_reg(mod, RAX, R8);
        emit64_mov_reg_mem(mod, RAX, RAX, 0);
        emit64_add_reg_imm(mod, R8, 8);
        emit64_store_typed(mod, RCX, 0, R8, type_uint);
        emit64_jmp_label(mod, done_label);
        emit64_label(mod, overflow_label);
        emit64_mov_reg_mem(mod, RDX, RCX, 8);
        emit64_mov_reg_mem(mod, RAX, RDX, 0);
        emit64_add_reg_imm(mod, RDX, 8);
        emit64_mov_mem_reg(mod, RCX, 8, RDX);
        emit64_label(mod, done_label);
        return;
    }

    if (!classification.memory) {
        for (int index = 0; index < classification.count; ++index) {
            if (classification.classes[index] == GEN64_CLASS_INTEGER) {
                ++gp_count;
            } else if (classification.classes[index] == GEN64_CLASS_SSE) {
                ++fp_count;
            }
        }
    }

    gen64_lvalue(mod, expression->va_list_operand);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_lea(mod, R11, RBP, expression->va_arg_result_offset);
    if (classification.memory) {
        emit64_jmp_label(mod, overflow_label);
    } else {
        /* gp_offset and fp_offset are 32-bit fields in the SysV va_list. */
        emit64_load_typed(mod, R8, RCX, 0, type_uint);
        emit64_cmp_reg_imm(mod, R8, 48 - gp_count * 8);
        emit64_jcc_label(mod, CC64_A, overflow_label);
        emit64_load_typed(mod, R9, RCX, 4, type_uint);
        emit64_cmp_reg_imm(mod, R9, 176 - fp_count * 16);
        emit64_jcc_label(mod, CC64_A, overflow_label);
        emit64_mov_reg_mem(mod, R10, RCX, 16);
        {
            for (int index = 0; index < classification.count; ++index) {
                if (classification.classes[index] == GEN64_CLASS_INTEGER) {
                    emit64_mov_reg_reg(mod, RAX, R8);
                    emit64_add_reg_reg(mod, RAX, R10);
                    emit64_mov_reg_mem(mod, RAX, RAX, 0);
                    emit64_mov_mem_reg(mod, R11, index * 8, RAX);
                    emit64_add_reg_imm(mod, R8, 8);
                } else {
                    emit64_mov_reg_reg(mod, RAX, R9);
                    emit64_add_reg_reg(mod, RAX, R10);
                    emit64_mov_xmm_from_memory(mod, 0, RAX, 0, 8);
                    emit64_mov_gpr_from_xmm(mod, RAX, 0, 8);
                    emit64_mov_mem_reg(mod, R11, index * 8, RAX);
                    emit64_add_reg_imm(mod, R9, 16);
                }
            }
        }
        emit64_store_typed(mod, RCX, 0, R8, type_uint);
        emit64_store_typed(mod, RCX, 4, R9, type_uint);
        emit64_jmp_label(mod, done_label);
    }
    emit64_label(mod, overflow_label);
    emit64_mov_reg_mem(mod, RDX, RCX, 8);
    gen64_align_overflow_argument(mod, RDX, type);
    emit64_lea(mod, RAX, RDX, rounded_size);
    emit64_mov_mem_reg(mod, RCX, 8, RAX);
    gen64_copy_memory(mod, R11, 0, RDX, 0, type->size);
    emit64_label(mod, done_label);
    emit64_mov_reg_reg(mod, RAX, R11);
}

static Type* codegen64_promoted_expression_type(const Expr* expression) {
    Type* type = expression ? expression->type : NULL;
    TypeField* field = NULL;
    Type* bitfield_promotion;
    if (expression &&
        (expression->kind == EXPR_MEMBER ||
         expression->kind == EXPR_PTR_MEMBER)) {
        field = expression->member_field;
    }
    bitfield_promotion = type_bitfield_integer_promotion(field);
    if (bitfield_promotion) return bitfield_promotion;
    if (type && type->kind == TYPE_ENUM) {
        if (type->enum_is_scoped) return type;
        type = type->enum_underlying_type
            ? type->enum_underlying_type : type_int;
    }
    if (type && type->kind < TYPE_INT) {
        return type_int;
    }
    return type;
}

static Type* codegen64_comparison_type(Expr* expr) {
    Type* left = codegen64_promoted_expression_type(
        expr ? expr->binary_lhs : NULL);
    Type* right = codegen64_promoted_expression_type(
        expr ? expr->binary_rhs : NULL);
    if ((left && (left->kind == TYPE_PTR || left->kind == TYPE_ARRAY)) ||
        (right && (right->kind == TYPE_PTR || right->kind == TYPE_ARRAY))) {
        return type_ulong;
    }
    if (!left || !right) return type_int;
    return type_common(left, right);
}

static Expr* call64_argument(Expr* call, int index) {
    ExprList* argument = call->call_args;
    while (argument && index-- > 0) argument = argument->next;
    return argument ? argument->expr : NULL;
}

typedef enum {
    RCC_CODEGEN64_MMX_NONE,
    RCC_CODEGEN64_MMX_BINARY,
    RCC_CODEGEN64_MMX_VARIABLE_SHIFT,
    RCC_CODEGEN64_MMX_IMMEDIATE_SHIFT,
    RCC_CODEGEN64_MMX_STORE,
    RCC_CODEGEN64_MMX_INIT_V2SI,
    RCC_CODEGEN64_MMX_INIT_V4HI,
    RCC_CODEGEN64_MMX_INIT_V8QI
} RccCodegen64MmxKind;

static RccCodegen64MmxKind codegen64_mmx_builtin_kind(const char* name) {
    static const char* const binary_names[] = {
        "__builtin_ia32_packsswb", "__builtin_ia32_packssdw",
        "__builtin_ia32_packuswb", "__builtin_ia32_punpckhbw",
        "__builtin_ia32_punpckhwd", "__builtin_ia32_punpckhdq",
        "__builtin_ia32_punpcklbw", "__builtin_ia32_punpcklwd",
        "__builtin_ia32_punpckldq", "__builtin_ia32_paddb",
        "__builtin_ia32_paddw", "__builtin_ia32_paddd",
        "__builtin_ia32_paddsb", "__builtin_ia32_paddsw",
        "__builtin_ia32_paddusb", "__builtin_ia32_paddusw",
        "__builtin_ia32_psubb", "__builtin_ia32_psubw",
        "__builtin_ia32_psubd", "__builtin_ia32_psubsb",
        "__builtin_ia32_psubsw", "__builtin_ia32_psubusb",
        "__builtin_ia32_psubusw", "__builtin_ia32_pmaddwd",
        "__builtin_ia32_pmulhw", "__builtin_ia32_pmullw",
        "__builtin_ia32_pmuludq",
        "__builtin_ia32_pand", "__builtin_ia32_pandn",
        "__builtin_ia32_por", "__builtin_ia32_pxor",
        "__builtin_ia32_pcmpeqb", "__builtin_ia32_pcmpeqw",
        "__builtin_ia32_pcmpeqd", "__builtin_ia32_pcmpgtb",
        "__builtin_ia32_pcmpgtw", "__builtin_ia32_pcmpgtd"
    };
    static const char* const variable_shift_names[] = {
        "__builtin_ia32_psllw", "__builtin_ia32_pslld",
        "__builtin_ia32_psllq", "__builtin_ia32_psraw",
        "__builtin_ia32_psrad", "__builtin_ia32_psrlw",
        "__builtin_ia32_psrld", "__builtin_ia32_psrlq"
    };
    static const char* const immediate_shift_names[] = {
        "__builtin_ia32_psllwi", "__builtin_ia32_pslldi",
        "__builtin_ia32_psllqi", "__builtin_ia32_psrawi",
        "__builtin_ia32_psradi", "__builtin_ia32_psrlwi",
        "__builtin_ia32_psrldi", "__builtin_ia32_psrlqi"
    };
    size_t index;
    if (!name) return RCC_CODEGEN64_MMX_NONE;
    if (strcmp(name, "__builtin_ia32_movntq") == 0) {
        return RCC_CODEGEN64_MMX_STORE;
    }
    for (index = 0; index < sizeof(binary_names) / sizeof(binary_names[0]);
         ++index) {
        if (strcmp(name, binary_names[index]) == 0) {
            return RCC_CODEGEN64_MMX_BINARY;
        }
    }
    for (index = 0;
         index < sizeof(variable_shift_names) / sizeof(variable_shift_names[0]);
         ++index) {
        if (strcmp(name, variable_shift_names[index]) == 0) {
            return RCC_CODEGEN64_MMX_VARIABLE_SHIFT;
        }
    }
    for (index = 0;
         index < sizeof(immediate_shift_names) /
                    sizeof(immediate_shift_names[0]); ++index) {
        if (strcmp(name, immediate_shift_names[index]) == 0) {
            return RCC_CODEGEN64_MMX_IMMEDIATE_SHIFT;
        }
    }
    if (strcmp(name, "__builtin_ia32_vec_init_v2si") == 0) {
        return RCC_CODEGEN64_MMX_INIT_V2SI;
    }
    if (strcmp(name, "__builtin_ia32_vec_init_v4hi") == 0) {
        return RCC_CODEGEN64_MMX_INIT_V4HI;
    }
    if (strcmp(name, "__builtin_ia32_vec_init_v8qi") == 0) {
        return RCC_CODEGEN64_MMX_INIT_V8QI;
    }
    return RCC_CODEGEN64_MMX_NONE;
}

static int codegen64_mmx_binary_opcode(const char* name) {
    static const struct {
        const char* name;
        int opcode;
    } opcodes[] = {
        {"__builtin_ia32_packsswb", 0x63},
        {"__builtin_ia32_packssdw", 0x6B},
        {"__builtin_ia32_packuswb", 0x67},
        {"__builtin_ia32_punpckhbw", 0x6F},
        {"__builtin_ia32_punpckhwd", 0x65},
        {"__builtin_ia32_punpckhdq", 0x6D},
        {"__builtin_ia32_punpcklbw", 0x60},
        {"__builtin_ia32_punpcklwd", 0x61},
        {"__builtin_ia32_punpckldq", 0x62},
        {"__builtin_ia32_paddb", 0xFC}, {"__builtin_ia32_paddw", 0xFD},
        {"__builtin_ia32_paddd", 0xFE}, {"__builtin_ia32_paddsb", 0xEC},
        {"__builtin_ia32_paddsw", 0xED}, {"__builtin_ia32_paddusb", 0xDC},
        {"__builtin_ia32_paddusw", 0xDD}, {"__builtin_ia32_psubb", 0xF8},
        {"__builtin_ia32_psubw", 0xF9}, {"__builtin_ia32_psubd", 0xFA},
        {"__builtin_ia32_psubsb", 0xE8}, {"__builtin_ia32_psubsw", 0xE9},
        {"__builtin_ia32_psubusb", 0xD8}, {"__builtin_ia32_psubusw", 0xD9},
        {"__builtin_ia32_pmaddwd", 0xF5}, {"__builtin_ia32_pmulhw", 0xE5},
        {"__builtin_ia32_pmullw", 0xD5}, {"__builtin_ia32_pmuludq", 0xF4},
        {"__builtin_ia32_pand", 0xDB},
        {"__builtin_ia32_pandn", 0xDF}, {"__builtin_ia32_por", 0xEB},
        {"__builtin_ia32_pxor", 0xEF}, {"__builtin_ia32_pcmpeqb", 0x74},
        {"__builtin_ia32_pcmpeqw", 0x75}, {"__builtin_ia32_pcmpeqd", 0x76},
        {"__builtin_ia32_pcmpgtb", 0x64}, {"__builtin_ia32_pcmpgtw", 0x65},
        {"__builtin_ia32_pcmpgtd", 0x66}
    };
    size_t index;
    for (index = 0; index < sizeof(opcodes) / sizeof(opcodes[0]); ++index) {
        if (strcmp(name, opcodes[index].name) == 0) return opcodes[index].opcode;
    }
    return -1;
}

static int codegen64_mmx_shift_opcode(const char* name, int* group) {
    static const struct {
        const char* name;
        int opcode;
        int group;
    } shifts[] = {
        {"__builtin_ia32_psllw", 0xF1, 6}, {"__builtin_ia32_pslld", 0xF2, 6},
        {"__builtin_ia32_psllq", 0xF3, 6}, {"__builtin_ia32_psraw", 0xE1, 4},
        {"__builtin_ia32_psrad", 0xE2, 4}, {"__builtin_ia32_psrlw", 0xD1, 2},
        {"__builtin_ia32_psrld", 0xD2, 2}, {"__builtin_ia32_psrlq", 0xD3, 2},
        {"__builtin_ia32_psllwi", 0x71, 6}, {"__builtin_ia32_pslldi", 0x72, 6},
        {"__builtin_ia32_psllqi", 0x73, 6}, {"__builtin_ia32_psrawi", 0x71, 4},
        {"__builtin_ia32_psradi", 0x72, 4}, {"__builtin_ia32_psrlwi", 0x71, 2},
        {"__builtin_ia32_psrldi", 0x72, 2}, {"__builtin_ia32_psrlqi", 0x73, 2}
    };
    size_t index;
    for (index = 0; index < sizeof(shifts) / sizeof(shifts[0]); ++index) {
        if (strcmp(name, shifts[index].name) == 0) {
            if (group) *group = shifts[index].group;
            return shifts[index].opcode;
        }
    }
    return -1;
}

static int codegen64_mmx_runtime_shift_opcode(const char* name) {
    if (strcmp(name, "__builtin_ia32_psllwi") == 0) return 0xF1;
    if (strcmp(name, "__builtin_ia32_pslldi") == 0) return 0xF2;
    if (strcmp(name, "__builtin_ia32_psllqi") == 0) return 0xF3;
    if (strcmp(name, "__builtin_ia32_psrawi") == 0) return 0xE1;
    if (strcmp(name, "__builtin_ia32_psradi") == 0) return 0xE2;
    if (strcmp(name, "__builtin_ia32_psrlwi") == 0) return 0xD1;
    if (strcmp(name, "__builtin_ia32_psrldi") == 0) return 0xD2;
    if (strcmp(name, "__builtin_ia32_psrlqi") == 0) return 0xD3;
    return -1;
}

static void emit64_mmx_load(Module* mod, int mm, int base, int32_t disp) {
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0x6F);
    emit64_memory_operand(mod, mm, base, disp);
}

static void emit64_mmx_store(Module* mod, int base, int32_t disp, int mm) {
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0x7F);
    emit64_memory_operand(mod, mm, base, disp);
}

static void emit64_mmx_non_temporal_store(Module* mod, int base, int32_t disp,
                                          int mm) {
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0xE7);
    emit64_memory_operand(mod, mm, base, disp);
}

static void emit64_mmx_binary(Module* mod, int opcode) {
    emit_byte(mod, 0x0F);
    emit_byte(mod, (uint8_t)opcode);
    emit_byte(mod, modrm64(3, 0, 1));
}

static void emit64_mmx_immediate_shift(Module* mod, int opcode, int group,
                                       uint8_t amount) {
    emit_byte(mod, 0x0F);
    emit_byte(mod, (uint8_t)opcode);
    emit_byte(mod, modrm64(3, group, 0));
    emit_byte(mod, amount);
}

static void gen64_mmx_store_scalar_result(Module* mod, Expr* expr, int mmx) {
    if (!expr || !expr->type || !type_is_integer(expr->type) ||
        expr->type->size != 8) {
        rcc_error(expr ? expr->loc : (SourceLoc){"<mmx>", 0, 0},
                  "MMX builtin result must use the 64-bit scalar carrier");
        return;
    }
    emit64_sub_reg_imm(mod, RSP, 8);
    emit64_mmx_store(mod, RSP, 0, mmx);
    emit64_mov_reg_mem(mod, RAX, RSP, 0);
    emit64_add_reg_imm(mod, RSP, 8);
}

static bool gen64_mmx_builtin(Module* mod, Expr* expr) {
    RccCodegen64MmxKind kind;
    Expr* argument;
    int opcode;
    int group = 0;
    int64_t amount = 0;
    bool immediate_constant = false;
    int index;

    if (!expr || !expr->call_func || expr->call_func->kind != EXPR_IDENT) {
        return false;
    }
    kind = codegen64_mmx_builtin_kind(expr->call_func->ident_name);
    if (kind == RCC_CODEGEN64_MMX_NONE) return false;
    if (strcmp(expr->call_func->ident_name,
               "__builtin_ia32_pmuludq") == 0) {
        emit64_sub_reg_imm(mod, RSP, 16);
        gen64_expr(mod, call64_argument(expr, 0));
        emit64_mov_mem_reg(mod, RSP, 0, RAX);
        gen64_expr(mod, call64_argument(expr, 1));
        emit64_mov_mem_reg(mod, RSP, 8, RAX);
        emit64_mmx_load(mod, 0, RSP, 0);
        emit64_mmx_load(mod, 1, RSP, 8);
        emit64_mmx_binary(mod, codegen64_mmx_binary_opcode(
            expr->call_func->ident_name));
        gen64_mmx_store_scalar_result(mod, expr, 0);
        emit64_add_reg_imm(mod, RSP, 16);
        return true;
    }
    if (kind == RCC_CODEGEN64_MMX_STORE) {
        emit64_sub_reg_imm(mod, RSP, 16);
        gen64_expr(mod, call64_argument(expr, 0));
        emit64_mov_mem_reg(mod, RSP, 0, RAX);
        gen64_expr(mod, call64_argument(expr, 1));
        emit64_mov_mem_reg(mod, RSP, 8, RAX);
        emit64_mmx_load(mod, 0, RSP, 8);
        emit64_mov_reg_mem(mod, RCX, RSP, 0);
        emit64_mmx_non_temporal_store(mod, RCX, 0, 0);
        emit64_add_reg_imm(mod, RSP, 16);
        return true;
    }
    if (kind == RCC_CODEGEN64_MMX_INIT_V2SI ||
        kind == RCC_CODEGEN64_MMX_INIT_V4HI ||
        kind == RCC_CODEGEN64_MMX_INIT_V8QI) {
        int count = kind == RCC_CODEGEN64_MMX_INIT_V2SI ? 2 :
            kind == RCC_CODEGEN64_MMX_INIT_V4HI ? 4 : 8;
        emit64_sub_reg_imm(mod, RSP, 32);
        for (index = 0; index < count; ++index) {
            gen64_expr(mod, call64_argument(expr, index));
            emit64_mov_mem_reg(mod, RSP, 16 + index * 8, RAX);
        }
        emit64_mov_reg_imm64(mod, RAX, 0);
        if (kind == RCC_CODEGEN64_MMX_INIT_V2SI) {
            emit64_mov_reg_mem(mod, RCX, RSP, 16);
            emit64_mov_reg_imm64(mod, RDX, UINT64_C(0xFFFFFFFF));
            emit64_and_reg_reg(mod, RCX, RDX);
            emit64_mov_reg_reg(mod, RAX, RCX);
            emit64_mov_reg_mem(mod, RCX, RSP, 24);
            emit64_and_reg_reg(mod, RCX, RDX);
            emit64_shl_reg_imm(mod, RCX, 32);
            emit64_or_reg_reg(mod, RAX, RCX);
        } else {
            uint64_t mask = kind == RCC_CODEGEN64_MMX_INIT_V4HI
                ? UINT64_C(0xFFFF) : UINT64_C(0xFF);
            int lane_width = kind == RCC_CODEGEN64_MMX_INIT_V4HI ? 16 : 8;
            for (index = 0; index < count; ++index) {
                emit64_mov_reg_mem(mod, RCX, RSP, 16 + index * 8);
                emit64_mov_reg_imm64(mod, RDX, mask);
                emit64_and_reg_reg(mod, RCX, RDX);
                emit64_shl_reg_imm(mod, RCX,
                                   (uint8_t)(index * lane_width));
                emit64_or_reg_reg(mod, RAX, RCX);
            }
        }
        emit64_add_reg_imm(mod, RSP, 32);
        return true;
    }

    emit64_sub_reg_imm(mod, RSP, 16);
    gen64_expr(mod, call64_argument(expr, 0));
    emit64_mov_mem_reg(mod, RSP, 0, RAX);
    if (kind == RCC_CODEGEN64_MMX_IMMEDIATE_SHIFT) {
        argument = call64_argument(expr, 1);
        immediate_constant = expr_eval_integer_constant(argument, &amount);
        if (!immediate_constant) {
            gen64_expr(mod, argument);
            emit64_mov_mem_reg(mod, RSP, 8, RAX);
        }
    } else {
        gen64_expr(mod, call64_argument(expr, 1));
        emit64_mov_mem_reg(mod, RSP, 8, RAX);
    }
    emit64_mmx_load(mod, 0, RSP, 0);
    if (kind == RCC_CODEGEN64_MMX_BINARY) {
        emit64_mmx_load(mod, 1, RSP, 8);
        emit64_mmx_binary(mod,
                          codegen64_mmx_binary_opcode(expr->call_func->ident_name));
    } else if (kind == RCC_CODEGEN64_MMX_VARIABLE_SHIFT) {
        emit64_mmx_load(mod, 1, RSP, 8);
        emit64_mmx_binary(mod,
                          codegen64_mmx_shift_opcode(
                              expr->call_func->ident_name, &group));
    } else if (immediate_constant) {
        opcode = codegen64_mmx_shift_opcode(expr->call_func->ident_name,
                                             &group);
        emit64_mmx_immediate_shift(mod, opcode, group, (uint8_t)amount);
    } else {
        emit64_mmx_load(mod, 1, RSP, 8);
        emit64_mmx_binary(mod,
                          codegen64_mmx_runtime_shift_opcode(
                              expr->call_func->ident_name));
    }
    emit64_mmx_store(mod, RSP, 0, 0);
    emit64_mov_reg_mem(mod, RAX, RSP, 0);
    emit64_add_reg_imm(mod, RSP, 16);
    return true;
}

static const Type* atomic64_value_type(Expr* call) {
    Expr* object = call64_argument(call, 0);
    return object && object->type && object->type->kind == TYPE_PTR
        ? object->type->base : type_uint;
}

static void emit64_normalize_atomic_value(Module* mod, int reg,
                                          const Type* type) {
    int width = gen64_type_width(type);
    if (type && type->is_bit_precise && type->bit_width > 0u &&
        type->bit_width < 64u) {
        uint8_t shift = (uint8_t)(64u - type->bit_width);
        emit64_shl_reg_imm(mod, reg, shift);
        if (type->is_unsigned) emit64_shr_reg_imm(mod, reg, shift);
        else emit64_sar_reg_imm(mod, reg, shift);
    } else if (type && type->kind == TYPE_BOOL) {
        emit_rex_w(mod, reg, reg);
        emit_byte(mod, 0x85); /* test reg64, reg64 */
        emit_byte(mod, modrm64(3, reg, reg));
        emit64_setcc(mod, CC64_NE, reg);
        emit64_movzx_r64_r8(mod, reg, reg);
    } else if (width == 4) {
        if (type && !type->is_unsigned) {
            emit_rex_w(mod, reg, reg);
            emit_byte(mod, 0x63); /* movsxd reg64, reg32 */
        } else {
            emit_rex(mod, false, reg, 0, reg);
            emit_byte(mod, 0x89); /* mov reg32, reg32: zero-extend */
        }
        emit_byte(mod, modrm64(3, reg, reg));
    } else if (width < 4) {
        if (type && !type->is_unsigned) emit_rex_w(mod, reg, reg);
        emit_byte(mod, 0x0F);
        emit_byte(mod, type && !type->is_unsigned
            ? (width == 1 ? 0xBE : 0xBF)
            : (width == 1 ? 0xB6 : 0xB7));
        emit_byte(mod, modrm64(3, reg, reg));
    }
}

static void emit64_atomic_exchange_width(Module* mod, int value, int address,
                                         const Type* type) {
    int width = gen64_type_width(type);
    if (width == 2) emit_byte(mod, 0x66);
    if (width == 8) emit_rex_w(mod, value, address);
    emit_byte(mod, width == 1 ? 0x86 : 0x87);
    emit64_memory_operand(mod, value, address, 0);
}

static void emit64_atomic_xadd_width(Module* mod, int value, int address,
                                     const Type* type) {
    int width = gen64_type_width(type);
    if (width == 2) emit_byte(mod, 0x66);
    emit_byte(mod, 0xF0);
    if (width == 8) emit_rex_w(mod, value, address);
    emit_byte(mod, 0x0F);
    emit_byte(mod, width == 1 ? 0xC0 : 0xC1);
    emit64_memory_operand(mod, value, address, 0);
}

static void emit64_atomic_cmpxchg_width(Module* mod, int desired, int address,
                                        const Type* type) {
    int width = gen64_type_width(type);
    if (width == 2) emit_byte(mod, 0x66);
    emit_byte(mod, 0xF0);
    if (width == 8) emit_rex_w(mod, desired, address);
    emit_byte(mod, 0x0F);
    emit_byte(mod, width == 1 ? 0xB0 : 0xB1);
    emit64_memory_operand(mod, desired, address, 0);
}

static void emit64_atomic_clear_width(Module* mod, int address,
                                      const Type* type) {
    int width = gen64_type_width(type);
    if (width == 2) emit_byte(mod, 0x66);
    if (width == 8) emit_rex_w(mod, 0, address);
    emit_byte(mod, width == 1 ? 0xC6 : 0xC7);
    emit64_memory_operand(mod, 0, address, 0);
    if (width == 1) emit_byte(mod, 0u);
    else if (width == 2) {
        emit_byte(mod, 0u);
        emit_byte(mod, 0u);
    } else {
        emit_dword(mod, 0u);
    }
}

typedef enum {
    ATOMIC64_BITWISE_NONE,
    ATOMIC64_BITWISE_AND,
    ATOMIC64_BITWISE_OR,
    ATOMIC64_BITWISE_XOR,
    ATOMIC64_BITWISE_NAND
} Atomic64BitwiseOp;

static Atomic64BitwiseOp atomic64_bitwise_operation(const char* name) {
    if (strcmp(name, "__atomic_fetch_and") == 0 ||
        strcmp(name, "__atomic_and_fetch") == 0 ||
        strcmp(name, "__sync_fetch_and_and") == 0 ||
        strcmp(name, "__sync_and_and_fetch") == 0) {
        return ATOMIC64_BITWISE_AND;
    }
    if (strcmp(name, "__atomic_fetch_or") == 0 ||
        strcmp(name, "__atomic_or_fetch") == 0 ||
        strcmp(name, "__sync_fetch_and_or") == 0 ||
        strcmp(name, "__sync_or_and_fetch") == 0) {
        return ATOMIC64_BITWISE_OR;
    }
    if (strcmp(name, "__atomic_fetch_xor") == 0 ||
        strcmp(name, "__atomic_xor_fetch") == 0 ||
        strcmp(name, "__sync_fetch_and_xor") == 0 ||
        strcmp(name, "__sync_xor_and_fetch") == 0) {
        return ATOMIC64_BITWISE_XOR;
    }
    if (strcmp(name, "__atomic_fetch_nand") == 0 ||
        strcmp(name, "__atomic_nand_fetch") == 0 ||
        strcmp(name, "__sync_fetch_and_nand") == 0 ||
        strcmp(name, "__sync_nand_and_fetch") == 0) {
        return ATOMIC64_BITWISE_NAND;
    }
    return ATOMIC64_BITWISE_NONE;
}

static bool atomic64_bitwise_returns_new(const char* name) {
    return strcmp(name, "__atomic_and_fetch") == 0 ||
           strcmp(name, "__atomic_or_fetch") == 0 ||
           strcmp(name, "__atomic_xor_fetch") == 0 ||
           strcmp(name, "__atomic_nand_fetch") == 0 ||
           strcmp(name, "__sync_and_and_fetch") == 0 ||
           strcmp(name, "__sync_or_and_fetch") == 0 ||
           strcmp(name, "__sync_xor_and_fetch") == 0 ||
           strcmp(name, "__sync_nand_and_fetch") == 0;
}

typedef enum {
    ATOMIC64_MINMAX_NONE,
    ATOMIC64_MINMAX_MIN,
    ATOMIC64_MINMAX_MAX
} Atomic64MinMaxOp;

static Atomic64MinMaxOp atomic64_minmax_operation(const char* name) {
    if (strcmp(name, "__atomic_fetch_min") == 0)
        return ATOMIC64_MINMAX_MIN;
    if (strcmp(name, "__atomic_fetch_max") == 0)
        return ATOMIC64_MINMAX_MAX;
    return ATOMIC64_MINMAX_NONE;
}

typedef enum {
    ATOMIC64_WRAP_NONE,
    ATOMIC64_WRAP_INCREMENT,
    ATOMIC64_WRAP_DECREMENT
} Atomic64WrapOp;

static Atomic64WrapOp atomic64_wrap_operation(const char* name) {
    if (strcmp(name, "__atomic_fetch_uinc") == 0)
        return ATOMIC64_WRAP_INCREMENT;
    if (strcmp(name, "__atomic_fetch_udec") == 0)
        return ATOMIC64_WRAP_DECREMENT;
    return ATOMIC64_WRAP_NONE;
}

/* SSE/SSE2 instructions operate on an XMM scratch register while the public
 * RCC ABI carries vectors as 16-byte aggregate addresses. */
static void emit64_sse128_memory(Module* mod, int xmm, int base, int32_t disp,
                                 int prefix, int opcode) {
    if (prefix) emit_byte(mod, (uint8_t)prefix);
    emit_rex(mod, false, xmm, 0, base);
    emit_byte(mod, 0x0F);
    emit_byte(mod, (uint8_t)opcode);
    emit64_memory_operand(mod, xmm, base, disp);
}

static void emit64_sse128_reg(Module* mod, int dst, int src, int prefix,
                              int opcode) {
    if (prefix) emit_byte(mod, (uint8_t)prefix);
    emit_rex(mod, false, dst, 0, src);
    emit_byte(mod, 0x0F);
    emit_byte(mod, (uint8_t)opcode);
    emit_byte(mod, modrm64(3, dst, src));
}

static void emit64_sse128_immediate(Module* mod, int dst, int src, int prefix,
                                    int opcode, uint8_t immediate) {
    emit64_sse128_reg(mod, dst, src, prefix, opcode);
    emit_byte(mod, immediate);
}

static void emit64_sse_store_result(Module* mod, Expr* expr, int xmm) {
    if (!expr || !expr->type || !type_is_vector(expr->type) ||
        expr->call_result_offset >= 0) {
        rcc_error(expr ? expr->loc : (SourceLoc){"<sse>", 0, 0},
                  "SSE vector builtin has no automatic result slot");
        return;
    }
    emit64_sse128_memory(mod, xmm, RBP, expr->call_result_offset, 0, 0x11);
    emit64_lea(mod, RAX, RBP, expr->call_result_offset);
}

static void gen64_sse_vector_argument(Module* mod, Expr* argument, int xmm) {
    gen64_expr(mod, argument);
    emit64_sse128_memory(mod, xmm, RAX, 0, 0, 0x10);
}

static bool gen64_sse_two_vectors(Module* mod, Expr* call) {
    Expr* lhs = call64_argument(call, 0);
    Expr* rhs = call64_argument(call, 1);
    if (!lhs || !rhs) return false;
    emit64_sub_reg_imm(mod, RSP, 16);
    gen64_expr(mod, lhs);
    emit64_mov_mem_reg(mod, RSP, 0, RAX);
    gen64_expr(mod, rhs);
    emit64_mov_mem_reg(mod, RSP, 8, RAX);
    emit64_mov_reg_mem(mod, RCX, RSP, 0);
    emit64_sse128_memory(mod, 0, RCX, 0, 0, 0x10);
    emit64_mov_reg_mem(mod, RCX, RSP, 8);
    emit64_sse128_memory(mod, 1, RCX, 0, 0, 0x10);
    emit64_add_reg_imm(mod, RSP, 16);
    return true;
}

static bool codegen64_sse_float_binary(const char* name, int* prefix,
                                      int* opcode, bool* reverse) {
    static const struct { const char* name; int prefix; int opcode; } table[] = {
        {"addps", 0, 0x58}, {"subps", 0, 0x5C}, {"mulps", 0, 0x59},
        {"divps", 0, 0x5E}, {"minps", 0, 0x5D}, {"maxps", 0, 0x5F},
        {"andps", 0, 0x54}, {"orps", 0, 0x56}, {"xorps", 0, 0x57},
        {"andnps", 0, 0x55},
        {"addss", 0xF3, 0x58}, {"subss", 0xF3, 0x5C},
        {"mulss", 0xF3, 0x59}, {"divss", 0xF3, 0x5E},
        {"minss", 0xF3, 0x5D}, {"maxss", 0xF3, 0x5F},
        {"addpd", 0x66, 0x58}, {"subpd", 0x66, 0x5C},
        {"mulpd", 0x66, 0x59}, {"divpd", 0x66, 0x5E},
        {"minpd", 0x66, 0x5D}, {"maxpd", 0x66, 0x5F},
        {"andpd", 0x66, 0x54}, {"orpd", 0x66, 0x56},
        {"xorpd", 0x66, 0x57}, {"andnpd", 0x66, 0x55},
        {"addsd", 0xF2, 0x58}, {"subsd", 0xF2, 0x5C},
        {"mulsd", 0xF2, 0x59}, {"divsd", 0xF2, 0x5E},
        {"minsd", 0xF2, 0x5D}, {"maxsd", 0xF2, 0x5F}
    };
    if (!name || strncmp(name, "__builtin_ia32_", 15) != 0) return false;
    name += 15;
    for (size_t index = 0; index < sizeof(table) / sizeof(table[0]); ++index) {
        if (strcmp(name, table[index].name) == 0) {
            if (prefix) *prefix = table[index].prefix;
            if (opcode) *opcode = table[index].opcode;
            if (reverse) *reverse = strncmp(name, "andn", 4) == 0;
            return true;
        }
    }
    return false;
}

static bool codegen64_sse_integer_binary(const char* name, int* prefix,
                                         int* opcode, bool* reverse) {
    static const struct { const char* name; int opcode; } table[] = {
        {"packsswb128", 0x63}, {"packssdw128", 0x6B}, {"packuswb128", 0x67},
        {"punpckhbw128", 0x68}, {"punpckhwd128", 0x69},
        {"punpckhdq128", 0x6A}, {"punpckhqdq128", 0x6D},
        {"punpcklbw128", 0x60}, {"punpcklwd128", 0x61},
        {"punpckldq128", 0x62}, {"punpcklqdq128", 0x6C},
        {"paddb128", 0xFC}, {"paddw128", 0xFD}, {"paddd128", 0xFE},
        {"paddq128", 0xD4}, {"paddsb128", 0xEC}, {"paddsw128", 0xED},
        {"paddusb128", 0xDC}, {"paddusw128", 0xDD},
        {"psubb128", 0xF8}, {"psubw128", 0xF9}, {"psubd128", 0xFA},
        {"psubq128", 0xFB}, {"psubsb128", 0xE8}, {"psubsw128", 0xE9},
        {"psubusb128", 0xD8}, {"psubusw128", 0xD9},
        {"pavgb128", 0xE0}, {"pavgw128", 0xE3},
        {"pmaxsw128", 0xEE}, {"pmaxub128", 0xDE},
        {"pminsw128", 0xEA}, {"pminub128", 0xDA},
        {"pmullw128", 0xD5}, {"pmulhw128", 0xE5}, {"pmulhuw128", 0xE4},
        {"pmuludq128", 0xF4}, {"pmaddwd128", 0xF5}, {"psadbw128", 0xF6},
        {"pand128", 0xDB}, {"pandn128", 0xDF}, {"por128", 0xEB},
        {"pxor128", 0xEF}, {"pcmpeqb128", 0x74}, {"pcmpeqw128", 0x75},
        {"pcmpeqd128", 0x76}, {"pcmpgtb128", 0x64}, {"pcmpgtw128", 0x65},
        {"pcmpgtd128", 0x66}
    };
    if (!name || strncmp(name, "__builtin_ia32_", 15) != 0) return false;
    name += 15;
    for (size_t index = 0; index < sizeof(table) / sizeof(table[0]); ++index) {
        if (strcmp(name, table[index].name) == 0) {
            if (prefix) *prefix = 0x66;
            if (opcode) *opcode = table[index].opcode;
            if (reverse) *reverse = strcmp(name, "pandn128") == 0;
            return true;
        }
    }
    return false;
}

static int codegen64_sse_compare_predicate(const char* name) {
    if (strstr(name, "cmpeq")) return 0;
    if (strstr(name, "cmpneq")) return 4;
    if (strstr(name, "cmplt")) return 1;
    if (strstr(name, "cmple")) return 2;
    if (strstr(name, "cmpnlt")) return 5;
    if (strstr(name, "cmpnle")) return 6;
    if (strstr(name, "cmpord")) return 7;
    if (strstr(name, "cmpunord")) return 3;
    return -1;
}

static bool gen64_sse_builtin(Module* mod, Expr* expr) {
    const char* full_name;
    const char* name;
    int prefix;
    int opcode;
    int64_t immediate;
    bool reverse;

    if (!expr || !expr->call_func || expr->call_func->kind != EXPR_IDENT ||
        !expr->call_func->ident_name) return false;
    full_name = expr->call_func->ident_name;
    if (strncmp(full_name, "__builtin_ia32_", 15) != 0) return false;
    name = full_name + 15;

    if (strcmp(name, "pause") == 0) {
        emit_byte(mod, 0xF3); emit_byte(mod, 0x90);
        return true;
    }
    if (strcmp(name, "movq128") == 0) {
        gen64_sse_vector_argument(mod, call64_argument(expr, 0), 0);
        emit64_sse128_reg(mod, 0, 0, 0xF3, 0x7E);
        emit64_sse_store_result(mod, expr, 0);
        return true;
    }
    if (strcmp(name, "movdq2q") == 0) {
        gen64_sse_vector_argument(mod, call64_argument(expr, 0), 0);
        emit64_sse128_reg(mod, 0, 0, 0xF2, 0xD6);
        gen64_mmx_store_scalar_result(mod, expr, 0);
        return true;
    }
    if (strcmp(name, "movq2dq") == 0) {
        gen64_expr(mod, call64_argument(expr, 0));
        emit64_sub_reg_imm(mod, RSP, 8);
        emit64_mov_mem_reg(mod, RSP, 0, RAX);
        emit64_mmx_load(mod, 0, RSP, 0);
        emit64_add_reg_imm(mod, RSP, 8);
        emit64_sse128_reg(mod, 0, 0, 0xF3, 0xD6);
        emit64_sse_store_result(mod, expr, 0);
        return true;
    }
    if (strcmp(name, "maskmovdqu") == 0) {
        emit64_push_reg(mod, RDI);
        emit64_sub_reg_imm(mod, RSP, 8);
        gen64_expr(mod, call64_argument(expr, 2));
        emit64_mov_mem_reg(mod, RSP, 0, RAX);
        if (gen64_sse_two_vectors(mod, expr)) {
            emit64_mov_reg_mem(mod, RDI, RSP, 0);
            emit64_add_reg_imm(mod, RSP, 8);
            emit64_sse128_reg(mod, 0, 1, 0x66, 0xF7);
        } else {
            emit64_add_reg_imm(mod, RSP, 8);
        }
        emit64_pop_reg(mod, RDI);
        return true;
    }
    if (strcmp(name, "sfence") == 0 || strcmp(name, "lfence") == 0 ||
        strcmp(name, "mfence") == 0) {
        emit_byte(mod, 0x0F); emit_byte(mod, 0xAE);
        emit_byte(mod, strcmp(name, "sfence") == 0 ? 0xF8 :
                  strcmp(name, "lfence") == 0 ? 0xE8 : 0xF0);
        return true;
    }
    if (strcmp(name, "ldmxcsr") == 0) {
        emit64_sub_reg_imm(mod, RSP, 8);
        gen64_expr(mod, call64_argument(expr, 0));
        emit64_mov_mem_reg(mod, RSP, 0, RAX);
        emit_byte(mod, 0x0F); emit_byte(mod, 0xAE);
        emit64_memory_operand(mod, 2, RSP, 0);
        emit64_add_reg_imm(mod, RSP, 8);
        return true;
    }
    if (strcmp(name, "stmxcsr") == 0) {
        emit64_sub_reg_imm(mod, RSP, 8);
        emit_byte(mod, 0x0F); emit_byte(mod, 0xAE);
        emit64_memory_operand(mod, 3, RSP, 0);
        emit64_memory_operand_width(mod, RAX, RSP, 0, 4);
        emit64_add_reg_imm(mod, RSP, 8);
        return true;
    }
    if (strcmp(name, "clflush") == 0) {
        gen64_expr(mod, call64_argument(expr, 0));
        emit_byte(mod, 0x0F); emit_byte(mod, 0xAE);
        emit_byte(mod, modrm64(0, 7, RAX));
        return true;
    }
    if (strcmp(name, "movnti") == 0) {
        emit64_sub_reg_imm(mod, RSP, 8);
        gen64_expr(mod, call64_argument(expr, 0));
        emit64_mov_mem_reg(mod, RSP, 0, RAX);
        gen64_expr(mod, call64_argument(expr, 1));
        emit64_mov_reg_reg(mod, RCX, RAX);
        emit64_mov_reg_mem(mod, RAX, RSP, 0);
        emit_byte(mod, 0x0F); emit_byte(mod, 0xC3);
        emit64_memory_operand(mod, RCX, RAX, 0);
        emit64_add_reg_imm(mod, RSP, 8);
        return true;
    }
    if (strcmp(name, "movnti64") == 0) {
        emit64_sub_reg_imm(mod, RSP, 8);
        gen64_expr(mod, call64_argument(expr, 0));
        emit64_mov_mem_reg(mod, RSP, 0, RAX);
        gen64_expr(mod, call64_argument(expr, 1));
        emit64_mov_reg_reg(mod, RCX, RAX);
        emit64_mov_reg_mem(mod, RAX, RSP, 0);
        emit_rex(mod, true, RCX, 0, RAX);
        emit_byte(mod, 0x0F); emit_byte(mod, 0xC3);
        emit64_memory_operand(mod, RCX, RAX, 0);
        emit64_add_reg_imm(mod, RSP, 8);
        return true;
    }
    if (strstr(name, "store") == name || strstr(name, "movnt") == name) {
        Expr* pointer = call64_argument(expr, 0);
        Expr* value = call64_argument(expr, 1);
        emit64_sub_reg_imm(mod, RSP, 8);
        gen64_expr(mod, pointer);
        emit64_mov_mem_reg(mod, RSP, 0, RAX);
        gen64_expr(mod, value);
        emit64_sse128_memory(mod, 0, RAX, 0, 0, 0x10);
        emit64_mov_reg_mem(mod, RCX, RSP, 0);
        if (strstr(name, "movnt") == name) {
            if (strcmp(name, "movntdq") == 0) {
                emit64_sse128_memory(mod, 0, RCX, 0, 0x66, 0xE7);
            } else {
                prefix = strstr(name, "pd") ? 0x66 : 0;
                emit64_sse128_memory(mod, 0, RCX, 0, prefix, 0x2B);
            }
        } else if (strstr(name, "sd")) {
            emit64_sse128_memory(mod, 0, RCX, 0, 0xF2, 0x11);
        } else if (strstr(name, "ss")) {
            emit64_sse128_memory(mod, 0, RCX, 0, 0xF3, 0x11);
        } else {
            emit64_sse128_memory(mod, 0, RCX, 0, 0, 0x11);
        }
        emit64_add_reg_imm(mod, RSP, 8);
        return true;
    }
    if (strstr(name, "load") == name) {
        gen64_expr(mod, call64_argument(expr, 0));
        if (strcmp(name, "loadss") == 0 || strcmp(name, "loadsd") == 0) {
            emit64_sse128_reg(mod, 0, 0, 0, 0x57);
            emit64_sse128_memory(mod, 0, RAX, 0,
                                 strcmp(name, "loadsd") == 0 ? 0xF2 : 0xF3,
                                 0x10);
        } else {
            prefix = strcmp(name, "loaddqu") == 0 ? 0xF3 :
                     strcmp(name, "loadupd") == 0 ? 0x66 : 0;
            opcode = strcmp(name, "loaddqu") == 0 ? 0x6F : 0x10;
            emit64_sse128_memory(mod, 0, RAX, 0, prefix, opcode);
        }
        emit64_sse_store_result(mod, expr, 0);
        return true;
    }
    if (strcmp(name, "movss") == 0 || strcmp(name, "movsd") == 0) {
        if (!gen64_sse_two_vectors(mod, expr)) return true;
        emit64_sse128_reg(mod, 0, 1, strcmp(name, "movsd") == 0 ? 0xF2 : 0xF3,
                          0x10);
        emit64_sse_store_result(mod, expr, 0);
        return true;
    }
    if (codegen64_sse_float_binary(full_name, &prefix, &opcode, &reverse) ||
        codegen64_sse_integer_binary(full_name, &prefix, &opcode, &reverse)) {
        if (!gen64_sse_two_vectors(mod, expr)) return true;
        if (reverse) {
            emit64_sse128_reg(mod, 1, 0, prefix, opcode);
            emit64_sse128_reg(mod, 0, 1, 0, 0x10);
        } else {
            emit64_sse128_reg(mod, 0, 1, prefix, opcode);
        }
        emit64_sse_store_result(mod, expr, 0);
        return true;
    }
    if (strcmp(name, "unpckhps") == 0 || strcmp(name, "unpcklps") == 0 ||
        strcmp(name, "unpckhpd") == 0 || strcmp(name, "unpcklpd") == 0 ||
        strcmp(name, "movhlps") == 0 || strcmp(name, "movlhps") == 0) {
        if (!gen64_sse_two_vectors(mod, expr)) return true;
        if (strcmp(name, "movhlps") == 0 || strcmp(name, "movlhps") == 0) {
            emit64_sse128_reg(mod, 0, 1,
                              0, strcmp(name, "movhlps") == 0 ? 0x12 : 0x16);
        } else {
            emit64_sse128_reg(
                mod, 0, 1, strstr(name, "pd") ? 0x66 : 0,
                strstr(name, "unpckh") ? 0x15 : 0x14);
        }
        emit64_sse_store_result(mod, expr, 0);
        return true;
    }
    if (strstr(name, "sqrt") == name || strstr(name, "rcp") == name ||
        strstr(name, "rsqrt") == name) {
        gen64_sse_vector_argument(mod, call64_argument(expr, 0), 0);
        opcode = strstr(name, "rsqrt") ? 0x52 :
                 strstr(name, "sqrt") ? 0x51 : 0x53;
        prefix = strstr(name, "sd") ? 0xF2 : strstr(name, "ss") ? 0xF3 :
                 strstr(name, "pd") ? 0x66 : 0;
        emit64_sse128_reg(mod, 0, 0, prefix, opcode);
        emit64_sse_store_result(mod, expr, 0);
        return true;
    }
    if (strstr(name, "cmp") == name) {
        int predicate = codegen64_sse_compare_predicate(name);
        if (predicate < 0 || !gen64_sse_two_vectors(mod, expr)) {
            rcc_error(expr->loc, "SSE compare builtin has invalid operands");
            return true;
        }
        prefix = strstr(name, "ss") ? 0xF3 :
                 strstr(name, "sd") || strstr(name, "pd") ? 0x66 : 0;
        emit64_sse128_immediate(mod, 0, 1, prefix, 0xC2,
                                (uint8_t)predicate);
        emit64_sse_store_result(mod, expr, 0);
        return true;
    }
    if (strstr(name, "comi") == name || strstr(name, "ucomi") == name) {
        if (!gen64_sse_two_vectors(mod, expr)) return true;
        prefix = strstr(name, "d") ? 0x66 : 0;
        opcode = strncmp(name, "ucomi", 5) == 0 ? 0x2E : 0x2F;
        emit64_sse128_reg(mod, 0, 1, prefix, opcode);
        if (strstr(name, "eq")) emit64_setcc(mod, CC64_E, RAX);
        else if (strstr(name, "neq")) emit64_setcc(mod, CC64_NE, RAX);
        else if (strstr(name, "lt")) emit64_setcc(mod, CC64_B, RAX);
        else if (strstr(name, "le")) emit64_setcc(mod, CC64_BE, RAX);
        else if (strstr(name, "gt")) emit64_setcc(mod, CC64_A, RAX);
        else emit64_setcc(mod, CC64_AE, RAX);
        emit64_movzx_r64_r8(mod, RAX, RAX);
        return true;
    }
    if (strstr(name, "movmsk") == name || strstr(name, "pmovmskb") == name) {
        gen64_sse_vector_argument(mod, call64_argument(expr, 0), 0);
        prefix = strstr(name, "pd") || strstr(name, "pmovmskb") ? 0x66 : 0;
        opcode = strstr(name, "pmovmskb") ? 0xD7 : 0x50;
        emit64_sse128_reg(mod, RAX, 0, prefix, opcode);
        return true;
    }
    if (strcmp(name, "shufps") == 0 || strcmp(name, "shufpd") == 0) {
        if (!gen64_sse_two_vectors(mod, expr)) return true;
        if (!expr_eval_integer_constant(call64_argument(expr, 2), &immediate)) {
            rcc_error(expr->loc, "SSE shuffle requires a constant immediate");
            return true;
        }
        emit64_sse128_immediate(mod, 0, 1,
                                 strcmp(name, "shufpd") == 0 ? 0x66 : 0,
                                 0xC6, (uint8_t)immediate);
        emit64_sse_store_result(mod, expr, 0);
        return true;
    }
    if (strcmp(name, "pshufd") == 0 || strcmp(name, "pshufhw") == 0 ||
        strcmp(name, "pshuflw") == 0) {
        gen64_sse_vector_argument(mod, call64_argument(expr, 0), 0);
        if (!expr_eval_integer_constant(call64_argument(expr, 1), &immediate)) {
            rcc_error(expr->loc, "SSE integer shuffle requires a constant immediate");
            return true;
        }
        prefix = strcmp(name, "pshufhw") == 0 ? 0xF3 :
                 strcmp(name, "pshuflw") == 0 ? 0xF2 : 0x66;
        emit64_sse128_immediate(mod, 0, 0, prefix, 0x70,
                                (uint8_t)immediate);
        emit64_sse_store_result(mod, expr, 0);
        return true;
    }
    if (strstr(name, "cvt") == name) {
        if (strcmp(name, "cvtpd2pi") == 0 ||
            strcmp(name, "cvttpd2pi") == 0) {
            gen64_sse_vector_argument(mod, call64_argument(expr, 0), 0);
            emit64_sse128_reg(mod, 0, 0, 0x66,
                              strcmp(name, "cvtpd2pi") == 0 ? 0x2D : 0x2C);
            gen64_mmx_store_scalar_result(mod, expr, 0);
            return true;
        }
        if (strcmp(name, "cvtpi2pd") == 0) {
            gen64_expr(mod, call64_argument(expr, 0));
            emit64_sub_reg_imm(mod, RSP, 8);
            emit64_mov_mem_reg(mod, RSP, 0, RAX);
            emit64_mmx_load(mod, 0, RSP, 0);
            emit64_add_reg_imm(mod, RSP, 8);
            emit64_sse128_reg(mod, 0, 0, 0x66, 0x2A);
            emit64_sse_store_result(mod, expr, 0);
            return true;
        }
        if (strcmp(name, "cvtsd2ss") == 0 ||
            strcmp(name, "cvtss2sd") == 0) {
            if (!gen64_sse_two_vectors(mod, expr)) return true;
            prefix = strcmp(name, "cvtsd2ss") == 0 ? 0xF2 : 0xF3;
            emit64_sse128_reg(mod, 0, 1, prefix, 0x5A);
            emit64_sse_store_result(mod, expr, 0);
            return true;
        }
        if (strcmp(name, "cvtsi2ss") == 0 ||
            strcmp(name, "cvtsi642ss") == 0 ||
            strcmp(name, "cvtsi2sd") == 0 ||
            strcmp(name, "cvtsi642sd") == 0) {
            emit64_sub_reg_imm(mod, RSP, 16);
            gen64_expr(mod, call64_argument(expr, 1));
            emit64_mov_mem_reg(mod, RSP, 0, RAX);
            gen64_expr(mod, call64_argument(expr, 0));
            emit64_mov_mem_reg(mod, RSP, 8, RAX);
            emit64_mov_reg_mem(mod, RCX, RSP, 8);
            emit64_sse128_memory(mod, 0, RCX, 0, 0, 0x10);
            emit64_mov_reg_mem(mod, RCX, RSP, 0);
            emit64_int_to_sse(mod, 0, RCX,
                              (strcmp(name, "cvtsi642ss") == 0 ||
                               strcmp(name, "cvtsi642sd") == 0) ? 8 : 4,
                              (strcmp(name, "cvtsi2sd") == 0 ||
                               strcmp(name, "cvtsi642sd") == 0) ? 8 : 4);
            emit64_add_reg_imm(mod, RSP, 16);
            emit64_sse_store_result(mod, expr, 0);
            return true;
        }
        if (strcmp(name, "cvtss2si") == 0 || strcmp(name, "cvttss2si") == 0 ||
            strcmp(name, "cvtsd2si") == 0 || strcmp(name, "cvttsd2si") == 0 ||
            strcmp(name, "cvtss2si64") == 0 ||
            strcmp(name, "cvttss2si64") == 0 ||
            strcmp(name, "cvtsd2si64") == 0 ||
            strcmp(name, "cvttsd2si64") == 0) {
            gen64_sse_vector_argument(mod, call64_argument(expr, 0), 0);
            emit64_sse_to_int_opcode(
                mod, RAX, 0, strstr(name, "sd2si") ? 8 : 4,
                strstr(name, "64") ? 8 : 4,
                strstr(name, "cvtt") ? 0x2C : 0x2D);
            return true;
        }
        gen64_sse_vector_argument(mod, call64_argument(expr, 0), 0);
        prefix = strcmp(name, "cvtpd2ps") == 0 ? 0x66 :
                 strcmp(name, "cvtdq2pd") == 0 ? 0xF3 :
                 strcmp(name, "cvttps2dq") == 0 ? 0xF3 :
                 strcmp(name, "cvtpd2dq") == 0 ? 0xF2 :
                 (strcmp(name, "cvtps2dq") == 0 ||
                  strcmp(name, "cvttpd2dq") == 0) ? 0x66 : 0;
        opcode = (strcmp(name, "cvtdq2pd") == 0 ||
                  strcmp(name, "cvtpd2dq") == 0 ||
                  strcmp(name, "cvttpd2dq") == 0) ? 0xE6 :
                 (strcmp(name, "cvtdq2ps") == 0 ||
                  strcmp(name, "cvtps2dq") == 0 ||
                  strcmp(name, "cvttps2dq") == 0) ? 0x5B : 0x5A;
        emit64_sse128_reg(mod, 0, 0, prefix, opcode);
        emit64_sse_store_result(mod, expr, 0);
        return true;
    }
    if (strcmp(name, "vec_ext_v8hi") == 0) {
        gen64_expr(mod, call64_argument(expr, 0));
        if (!expr_eval_integer_constant(call64_argument(expr, 1), &immediate)) {
            rcc_error(expr->loc, "vector extract requires a constant lane");
            return true;
        }
        emit64_load_typed(mod, RAX, RAX, (int32_t)immediate * 2, type_short);
        return true;
    }
    if (strcmp(name, "vec_set_v8hi") == 0) {
        emit64_lea(mod, R11, RBP, expr->call_result_offset);
        for (int index = 0; index < 8; ++index) {
            gen64_expr(mod, call64_argument(expr, index));
            emit64_store_typed(mod, R11, index * 2, RAX, type_short);
        }
        return true;
    }
    if (strcmp(name, "pslldqi128") == 0 ||
        strcmp(name, "psrldqi128") == 0) {
        int group = strcmp(name, "pslldqi128") == 0 ? 7 : 3;
        gen64_sse_vector_argument(mod, call64_argument(expr, 0), 0);
        if (!expr_eval_integer_constant(call64_argument(expr, 1),
                                        &immediate) ||
            immediate < 0 || immediate > 2040 || (immediate & 7) != 0) {
            rcc_error(expr->loc,
                      "SSE2 byte shift requires an immediate byte count from 0 to 255");
            return true;
        }
        if (immediate >= 128) {
            emit64_sse128_reg(mod, 0, 0, 0x66, 0xEF);
        } else {
            emit64_sse128_reg(mod, group, 0, 0x66, 0x73);
            emit_byte(mod, (uint8_t)(immediate / 8));
        }
        emit64_sse_store_result(mod, expr, 0);
        return true;
    }
    if (strncmp(name, "psll", 4) == 0 || strncmp(name, "psrl", 4) == 0 ||
        strncmp(name, "psra", 4) == 0) {
        gen64_sse_vector_argument(mod, call64_argument(expr, 0), 0);
        if (expr_eval_integer_constant(call64_argument(expr, 1), &immediate)) {
            int group = strstr(name, "psra") ? 4 : strstr(name, "psrl") ? 2 : 6;
            opcode = strstr(name, "w") ? 0x71 : strstr(name, "d") ? 0x72 : 0x73;
            emit64_sse128_immediate(mod, 0, group, 0x66, opcode,
                                    (uint8_t)immediate);
        } else {
            Expr* shift_count = call64_argument(expr, 1);
            if (shift_count && shift_count->type &&
                type_is_vector(shift_count->type)) {
                gen64_sse_vector_argument(mod, shift_count, 1);
            } else {
                gen64_expr(mod, shift_count);
                emit64_mov_xmm_from_gpr(mod, 1, RAX, 4);
            }
            opcode = strstr(name, "w") ? 0xF1 : strstr(name, "d") ? 0xF2 : 0xF3;
            emit64_sse128_reg(mod, 0, 1, 0x66, opcode);
        }
        emit64_sse_store_result(mod, expr, 0);
        return true;
    }
    rcc_error(expr->loc, "unsupported SSE/SSE2 compiler builtin '%s'", full_name);
    return true;
}

static bool codegen64_builtin_object_size(Expr* expression, uint64_t* size) {
    Type* type;
    Decl* declaration;
    int64_t index;
    uint32_t element_size;
    uint64_t offset;

    while (expression && expression->kind == EXPR_CAST) {
        expression = expression->cast_expr;
    }
    if (!expression || !size) return false;
    if (expression->kind == EXPR_STRING_LIT) {
        *size = (uint64_t)expression->str_byte_length +
                (expression->str_element_width
                     ? expression->str_element_width : 1u);
        return true;
    }
    if (expression->kind == EXPR_ADDR && expression->unary_operand) {
        return codegen64_builtin_object_size(expression->unary_operand, size);
    }
    if (expression->kind == EXPR_INDEX && expression->index_base &&
        expression->index_expr &&
        codegen64_builtin_object_size(expression->index_base, size) &&
        expr_eval_integer_constant(expression->index_expr, &index) &&
        index >= 0) {
        element_size = gen64_pointer_element_size(
            expression->index_base->type);
        if (element_size == 0u ||
            (uint64_t)index > UINT64_MAX / element_size) {
            return false;
        }
        offset = (uint64_t)index * element_size;
        if (offset > *size) return false;
        *size -= offset;
        return true;
    }
    if (expression->kind != EXPR_IDENT || !expression->ident_decl) {
        return false;
    }
    declaration = expression->ident_decl;
    if (declaration->kind != DECL_VAR || !declaration->type) return false;
    type = declaration->type;
    if (type->kind == TYPE_ARRAY && type->array_len >= 0 &&
        !type->array_bound && type->size > 0) {
        *size = (uint64_t)type->size;
        return true;
    }
    if (type->kind != TYPE_PTR && type->kind != TYPE_ARRAY &&
        type->kind != TYPE_FUNC && type->size > 0) {
        *size = (uint64_t)type->size;
        return true;
    }
    return false;
}

static void add_func_call_ref64(const char* name, uint32_t call_offset);

static bool gen64_compiler_overflow_predicate(
    Module* mod, Expr* expr, const char* name) {
    Expr* lhs = call64_argument(expr, 0);
    Expr* rhs = call64_argument(expr, 1);
    Expr* precision_expression = call64_argument(expr, 2);
    Type* result_type = precision_expression
        ? precision_expression->type : NULL;
    unsigned precision;
    uint32_t call_offset;
    int operation;

    if (!result_type || !type_is_integer(result_type) ||
        !lhs || !lhs->type || lhs->type->size <= 0 || lhs->type->size > 8 ||
        !rhs || !rhs->type || rhs->type->size <= 0 || rhs->type->size > 8) {
        rcc_error(expr->loc,
                  "%s requires integer operands no wider than 64 bits", name);
        return true;
    }
    precision = precision_expression->member_field &&
            precision_expression->member_field->is_bitfield
        ? precision_expression->member_field->bit_width
        : result_type->is_bit_precise
            ? result_type->bit_width : (unsigned)result_type->size * 8u;
    if (precision == 0u || precision > 64u) {
        rcc_error(expr->loc, "%s result precision is unsupported", name);
        return true;
    }
    operation = strcmp(name, "__builtin_add_overflow_p") == 0 ? 0
        : strcmp(name, "__builtin_sub_overflow_p") == 0 ? 1 : 2;

    /* The third argument contributes its type, not its value. Preserve
     * lvalue-designator side effects without loading a non-volatile object;
     * this also permits an uninitialized result-typed lvalue here. */
    if (gen64_expr_is_lvalue(precision_expression) &&
        precision_expression->type &&
        !precision_expression->type->is_volatile) {
        gen64_lvalue(mod, precision_expression);
    } else {
        gen64_expr(mod, precision_expression);
    }
    emit64_sub_reg_imm(mod, RSP, 32);
    gen64_expr(mod, rhs);
    emit64_normalize_atomic_value(mod, RAX, rhs->type);
    emit64_mov_mem_reg(mod, RSP, 24, RAX);
    gen64_expr(mod, lhs);
    emit64_normalize_atomic_value(mod, RAX, lhs->type);
    emit64_mov_mem_reg(mod, RSP, 16, RAX);
    emit64_mov_reg_imm32(mod, RDI, (uint32_t)operation);
    emit64_mov_reg_mem(mod, RSI, RSP, 16);
    emit64_mov_reg_imm32(mod, RDX, lhs->type->is_unsigned ? 1u : 0u);
    emit64_mov_reg_mem(mod, RCX, RSP, 24);
    emit64_mov_reg_imm32(mod, R8, rhs->type->is_unsigned ? 1u : 0u);
    emit64_mov_reg_imm32(mod, R9, precision);
    emit64_mov_reg_imm32(mod, RAX, result_type->is_unsigned ? 1u : 0u);
    emit64_mov_mem_reg(mod, RSP, 0, RAX);
    emit_byte(mod, 0xE8);
    call_offset = code_offset(mod);
    emit_dword(mod, 0u);
    add_func_call_ref64("__rin_builtin_overflow_p_v1", call_offset);
    emit64_add_reg_imm(mod, RSP, 32);
    return true;
}

static bool gen64_compiler_overflow_builtin(Module* mod, Expr* expr) {
    const char* name;
    Expr* result_address;
    Expr* lhs;
    Expr* rhs;
    Type* result_type;
    int width;
    bool is_multiply;
    bool is_subtract;

    if (!expr || expr->kind != EXPR_CALL || !expr->call_func ||
        expr->call_func->kind != EXPR_IDENT) return false;
    name = expr->call_func->ident_name;
    if (strcmp(name, "__builtin_add_overflow_p") == 0 ||
        strcmp(name, "__builtin_sub_overflow_p") == 0 ||
        strcmp(name, "__builtin_mul_overflow_p") == 0) {
        return gen64_compiler_overflow_predicate(mod, expr, name);
    }
    is_multiply = strcmp(name, "__builtin_mul_overflow") == 0;
    is_subtract = strcmp(name, "__builtin_sub_overflow") == 0;
    if (!is_multiply && !is_subtract &&
        strcmp(name, "__builtin_add_overflow") != 0) return false;
    result_address = call64_argument(expr, 2);
    lhs = call64_argument(expr, 0);
    rhs = call64_argument(expr, 1);
    result_type = result_address && result_address->type &&
        result_address->type->kind == TYPE_PTR
        ? result_address->type->base : NULL;
    width = result_type ? result_type->size : 0;
    if (!is_multiply && (width < 1 || width > 8)) {
        rcc_error(expr->loc,
                  "x86-64 checked addition/subtraction supports 1-, 2-, 4-, and 8-byte result types");
        return true;
    }

    gen64_expr(mod, result_address);
    emit64_push_reg(mod, RAX);
    gen64_expr(mod, lhs);
    emit64_push_reg(mod, RAX);
    gen64_expr(mod, rhs);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_pop_reg(mod, RAX);
    if (is_multiply) {
        emit64_mul_reg_width(mod, RCX, width < 4 ? 4 : width,
                             result_type && !result_type->is_unsigned);
    } else if (is_subtract) {
        emit64_sub_reg_reg_width(mod, RAX, RCX, width);
    } else {
        emit64_add_reg_reg_width(mod, RAX, RCX, width);
    }
    emit64_pop_reg(mod, R8);
    emit64_store_typed(mod, R8, 0, RAX, result_type);
    if (is_multiply) {
        if (result_type && result_type->is_unsigned) {
            if (width < 4) {
                emit64_mov_reg_reg(mod, R8, RAX);
                emit64_test_reg_reg_width(mod, RDX, RDX, 4);
                emit64_setcc(mod, CC64_NE, RAX);
                emit64_movzx_r64_r8(mod, RAX, RAX);
                emit64_mov_reg_imm64(
                    mod, RCX, width == 1 ? 0xffu : 0xffffu);
                emit64_cmp_reg_reg_width(mod, R8, RCX, 4);
                emit64_setcc(mod, CC64_A, RDX);
                emit64_movzx_r64_r8(mod, RDX, RDX);
                emit64_or_reg_reg(mod, RAX, RDX);
            } else {
                emit64_test_reg_reg_width(mod, RDX, RDX, width);
                emit64_setcc(mod, CC64_NE, RAX);
            }
        } else {
            if (width < 4) {
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_shl_reg_imm(
                    mod, RCX, (uint8_t)(64u - width * 8u));
                emit64_sar_reg_imm(
                    mod, RCX, (uint8_t)(64u - width * 8u));
                emit64_cmp_reg_reg_width(mod, RAX, RCX, 4);
                emit64_setcc(mod, CC64_NE, RAX);
            } else {
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_sar_reg_imm_width(mod, RCX, width,
                                         (uint8_t)(width * 8 - 1));
                emit64_cmp_reg_reg_width(mod, RDX, RCX, width);
                emit64_setcc(mod, CC64_NE, RAX);
            }
        }
    } else {
        emit64_setcc(mod, result_type && result_type->is_unsigned
            ? CC64_B : CC64_O, RAX);
    }
    emit64_movzx_r64_r8(mod, RAX, RAX);
    return true;
}

static bool gen64_compiler_builtin(Module* mod, Expr* expr) {
    Expr* function;
    Expr* argument;
    int64_t rw;
    int64_t locality;
    int64_t value;
    int bswap_width;

    if (!expr || expr->kind != EXPR_CALL ||
        !expr->call_func || expr->call_func->kind != EXPR_IDENT) {
        return false;
    }
    function = expr->call_func;
    if (gen64_float_math_builtin(mod, expr)) return true;
    if (strcmp(function->ident_name, "__builtin_choose_expr") == 0) {
        int64_t condition = 0;
        Expr* condition_expression = call64_argument(expr, 0);
        (void)expr_eval_integer_constant(condition_expression, &condition);
        gen64_expr(mod, call64_argument(expr, condition != 0 ? 1 : 2));
        return true;
    }
    if (gen64_compiler_overflow_builtin(mod, expr)) return true;
    if (gen64_mmx_builtin(mod, expr)) return true;
    if (gen64_sse_builtin(mod, expr)) return true;
    bswap_width = strcmp(function->ident_name, "__builtin_bswap16") == 0 ? 2 :
        strcmp(function->ident_name, "__builtin_bswap32") == 0 ? 4 :
        strcmp(function->ident_name, "__builtin_bswap64") == 0 ? 8 : 0;
    if (bswap_width != 0) {
        argument = call64_argument(expr, 0);
        gen64_expr(mod, argument);
        if (bswap_width == 2) {
            emit64_rol_ax_8(mod);
            emit64_movzx_eax_ax(mod);
        } else if (bswap_width == 4) {
            emit64_bswap32_rax(mod);
        } else {
            if (argument && argument->type && argument->type->size < 8) {
                emit64_zero_extend_eax(mod);
            }
            emit64_bswap64_rax(mod);
        }
        return true;
    }
    if (strcmp(function->ident_name, "__builtin_clrsb") == 0 ||
        strcmp(function->ident_name, "__builtin_clrsbl") == 0 ||
        strcmp(function->ident_name, "__builtin_clrsbll") == 0) {
        bool wide = strcmp(function->ident_name, "__builtin_clrsb") != 0;
        argument = call64_argument(expr, 0);
        gen64_expr(mod, argument);
        if (!wide) {
            int zero_label = new_label64();
            int end_label = new_label64();
            emit64_zero_extend_eax(mod);
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_shr_reg_imm(mod, RCX, 31);
            emit64_mov_reg_imm64(mod, RDX, 0u);
            emit64_sub_reg_reg(mod, RDX, RCX);
            emit64_xor_reg_reg(mod, RAX, RDX);
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_jcc_label(mod, CC64_E, zero_label);
            emit64_bsr_reg32_reg32(mod, RCX, RAX);
            emit64_mov_reg_imm64(mod, RAX, 30u);
            emit64_sub_reg_reg(mod, RAX, RCX);
            emit64_jmp_label(mod, end_label);
            emit64_label(mod, zero_label);
            emit64_mov_reg_imm64(mod, RAX, 31u);
            emit64_label(mod, end_label);
        } else {
            int zero_label = new_label64();
            int end_label = new_label64();
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_sar_reg_imm(mod, RCX, 63);
            emit64_xor_reg_reg(mod, RAX, RCX);
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_jcc_label(mod, CC64_E, zero_label);
            emit64_bsr_reg64_reg64(mod, RCX, RAX);
            emit64_mov_reg_imm64(mod, RAX, 63u);
            emit64_sub_reg_reg(mod, RAX, RCX);
            emit64_sub_reg_imm(mod, RAX, 1);
            emit64_jmp_label(mod, end_label);
            emit64_label(mod, zero_label);
            emit64_mov_reg_imm64(mod, RAX, 63u);
            emit64_label(mod, end_label);
        }
        return true;
    }
    if (strcmp(function->ident_name, "__builtin_clz") == 0 ||
        strcmp(function->ident_name, "__builtin_ctz") == 0 ||
        strcmp(function->ident_name, "__builtin_popcount") == 0 ||
        strcmp(function->ident_name, "__builtin_parity") == 0 ||
        strcmp(function->ident_name, "__builtin_ffs") == 0) {
        gen64_expr(mod, call64_argument(expr, 0));
        emit64_zero_extend_eax(mod);
        if (strcmp(function->ident_name, "__builtin_ffs") == 0) {
            int zero_label = new_label64();
            int end_label = new_label64();
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_jcc_label(mod, CC64_E, zero_label);
            emit64_bsf_reg32_reg32(mod, RCX, RAX);
            emit64_mov_reg_reg(mod, RAX, RCX);
            emit64_add_reg_imm(mod, RAX, 1);
            emit64_jmp_label(mod, end_label);
            emit64_label(mod, zero_label);
            emit64_xor_reg_reg(mod, RAX, RAX);
            emit64_label(mod, end_label);
        } else if (strcmp(function->ident_name, "__builtin_popcount") == 0 ||
            strcmp(function->ident_name, "__builtin_parity") == 0) {
            emit64_popcount64(mod);
            if (strcmp(function->ident_name, "__builtin_parity") == 0) {
                emit64_mov_reg_imm64(mod, RCX, 1u);
                emit64_and_reg_reg(mod, RAX, RCX);
            }
        } else if (strcmp(function->ident_name, "__builtin_clz") == 0) {
            emit64_bsr_reg32_reg32(mod, RCX, RAX);
            emit64_mov_reg_imm64(mod, RAX, 31u);
            emit64_sub_reg_reg(mod, RAX, RCX);
        } else {
            emit64_bsf_reg32_reg32(mod, RCX, RAX);
            emit64_mov_reg_reg(mod, RAX, RCX);
        }
        return true;
    }
    if (strcmp(function->ident_name, "__builtin_clzll") == 0 ||
        strcmp(function->ident_name, "__builtin_ctzll") == 0 ||
        strcmp(function->ident_name, "__builtin_popcountll") == 0 ||
        strcmp(function->ident_name, "__builtin_clzl") == 0 ||
        strcmp(function->ident_name, "__builtin_ctzl") == 0 ||
        strcmp(function->ident_name, "__builtin_popcountl") == 0 ||
        strcmp(function->ident_name, "__builtin_parityl") == 0 ||
        strcmp(function->ident_name, "__builtin_parityll") == 0 ||
        strcmp(function->ident_name, "__builtin_ffsl") == 0 ||
        strcmp(function->ident_name, "__builtin_ffsll") == 0) {
        argument = call64_argument(expr, 0);
        gen64_expr(mod, argument);
        if (argument && argument->type && argument->type->size < 8) {
            emit64_zero_extend_eax(mod);
        }
        if (strcmp(function->ident_name, "__builtin_ffsl") == 0 ||
            strcmp(function->ident_name, "__builtin_ffsll") == 0) {
            int zero_label = new_label64();
            int end_label = new_label64();
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_jcc_label(mod, CC64_E, zero_label);
            emit64_bsf_reg64_reg64(mod, RCX, RAX);
            emit64_mov_reg_reg(mod, RAX, RCX);
            emit64_add_reg_imm(mod, RAX, 1);
            emit64_jmp_label(mod, end_label);
            emit64_label(mod, zero_label);
            emit64_xor_reg_reg(mod, RAX, RAX);
            emit64_label(mod, end_label);
        } else if (strcmp(function->ident_name, "__builtin_popcountll") == 0 ||
            strcmp(function->ident_name, "__builtin_popcountl") == 0 ||
            strcmp(function->ident_name, "__builtin_parityl") == 0 ||
            strcmp(function->ident_name, "__builtin_parityll") == 0) {
            emit64_popcount64(mod);
            if (strcmp(function->ident_name, "__builtin_parityl") == 0 ||
                strcmp(function->ident_name, "__builtin_parityll") == 0) {
                emit64_mov_reg_imm64(mod, RCX, 1u);
                emit64_and_reg_reg(mod, RAX, RCX);
            }
        } else if (strcmp(function->ident_name, "__builtin_clzll") == 0) {
            emit64_bsr_reg64_reg64(mod, RCX, RAX);
            emit64_mov_reg_imm64(mod, RAX, 63u);
            emit64_sub_reg_reg(mod, RAX, RCX);
        } else {
            emit64_bsf_reg64_reg64(mod, RCX, RAX);
            emit64_mov_reg_reg(mod, RAX, RCX);
        }
        return true;
    }
    if (strcmp(function->ident_name, "__builtin_clear_padding") == 0) {
        Expr* pointer = call64_argument(expr, 0);
        const Type* pointer_type = pointer ? pointer->type : NULL;
        const Type* object_type = pointer_type &&
                pointer_type->kind == TYPE_PTR
            ? pointer_type->base : NULL;
        if (object_type && object_type->kind == TYPE_ARRAY) {
            const Type* element_type = object_type;
            int loop_label = new_label64();
            int done_label = new_label64();
            for (; element_type && element_type->kind == TYPE_ARRAY;
                 element_type = element_type->base) {
                if (!element_type->base ||
                    element_type->array_unspecified_bound ||
                    (!element_type->array_bound &&
                     element_type->array_len <= 0)) {
                    rcc_error(expr->loc,
                              "__builtin_clear_padding has an incomplete array layout");
                    return true;
                }
            }
            if (!element_type || element_type->size <= 0) {
                rcc_error(expr->loc,
                          "__builtin_clear_padding has no fixed array element layout");
                return true;
            }
            if (object_type->size > 0) {
                if (object_type->size % element_type->size != 0) {
                    rcc_error(expr->loc,
                              "__builtin_clear_padding has an inconsistent array extent");
                    return true;
                }
                emit64_mov_reg_imm32(
                    mod, RAX,
                    (uint32_t)(object_type->size / element_type->size));
            } else {
                gen64_vla_extent_for_expr(mod, (Type*)object_type, pointer);
                emit64_xor_reg_reg(mod, RDX, RDX);
                emit64_mov_reg_imm32(
                    mod, RCX, (uint32_t)element_type->size);
                emit64_div_reg(mod, RCX);
            }
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_push_reg(mod, RCX);
            gen64_expr(mod, pointer);
            emit64_mov_reg_reg(mod, R10, RAX);
            emit64_pop_reg(mod, RCX);
            emit64_test_reg_reg(mod, RCX, RCX);
            emit64_jcc_label(mod, CC64_E, done_label);
            emit64_label(mod, loop_label);
            for (size_t offset = 0u;
                 offset < (size_t)element_type->size; ++offset) {
                uint8_t value_mask;
                if (!rcc_type_value_byte_mask(
                        element_type, offset, &value_mask)) {
                    rcc_error(expr->loc,
                              "__builtin_clear_padding cannot inspect array element layout");
                    return true;
                }
                if (value_mask == 0xffu) continue;
                if (value_mask == 0u) {
                    emit64_xor_reg_reg(mod, RAX, RAX);
                } else {
                    emit64_load_typed(
                        mod, RAX, R10, (int32_t)offset, type_uchar);
                    emit64_and_reg_imm32(mod, RAX, value_mask);
                }
                emit64_store_typed(
                    mod, R10, (int32_t)offset, RAX, type_uchar);
            }
            emit64_add_reg_imm(mod, R10, element_type->size);
            emit64_sub_reg_imm(mod, RCX, 1);
            emit64_jcc_label(mod, CC64_NE, loop_label);
            emit64_label(mod, done_label);
            return true;
        }
        if (!object_type || object_type->size <= 0) {
            rcc_error(expr->loc,
                      "__builtin_clear_padding has no complete object layout");
            return true;
        }
        gen64_expr(mod, pointer);
        emit64_mov_reg_reg(mod, R10, RAX);
        for (size_t offset = 0u; offset < (size_t)object_type->size;
             ++offset) {
            uint8_t value_mask;
            if (!rcc_type_value_byte_mask(object_type, offset, &value_mask)) {
                rcc_error(expr->loc,
                          "__builtin_clear_padding cannot inspect object layout");
                return true;
            }
            if (value_mask == 0xffu) continue;
            if (value_mask == 0u) {
                emit64_xor_reg_reg(mod, RAX, RAX);
            } else {
                emit64_load_typed(
                    mod, RAX, R10, (int32_t)offset, type_uchar);
                emit64_and_reg_imm32(mod, RAX, value_mask);
            }
            emit64_store_typed(
                mod, R10, (int32_t)offset, RAX, type_uchar);
        }
        return true;
    }
    if (strcmp(function->ident_name, "__builtin_prefetch") == 0) {
        rw = 0;
        locality = 3;
        argument = call64_argument(expr, 1);
        if (argument) (void)expr_eval_integer_constant(argument, &rw);
        argument = call64_argument(expr, 2);
        if (argument) (void)expr_eval_integer_constant(argument, &locality);
        gen64_expr(mod, call64_argument(expr, 0));
        value = locality == 0 ? 0 : 4 - locality;
        emit64_prefetch(mod, rw != 0, (int)value);
        return true;
    }
    if (strcmp(function->ident_name, "__builtin_constant_p") == 0) {
        Expr* argument = call64_argument(expr, 0);
        int64_t constant = 0;
        emit64_mov_reg_imm64(
            mod, RAX,
            argument && expr_eval_integer_constant(
                argument, &constant) ? UINT64_C(1) : UINT64_C(0));
        return true;
    }
    if (strcmp(function->ident_name,
               "__builtin_is_constant_evaluated") == 0) {
        emit64_mov_reg_imm64(mod, RAX, UINT64_C(0));
        return true;
    }
    if (strcmp(function->ident_name, "__builtin_object_size") == 0) {
        Expr* object = call64_argument(expr, 0);
        int64_t mode = 0;
        uint64_t object_size = 0;
        bool known = codegen64_builtin_object_size(object, &object_size);
        (void)expr_eval_integer_constant(call64_argument(expr, 1), &mode);
        if (!known) object_size = (mode & 2) != 0 ? 0u : UINT64_MAX;
        emit64_mov_reg_imm64(mod, RAX, object_size);
        return true;
    }
    if (strcmp(function->ident_name, "__builtin_strlen") == 0) {
        Expr* string = call64_argument(expr, 0);
        Expr* literal = string;
        while (literal && literal->kind == EXPR_CAST) literal = literal->cast_expr;
        if (literal && literal->kind == EXPR_STRING_LIT &&
            literal->str_length <= UINT64_MAX) {
            emit64_mov_reg_imm64(mod, RAX, (uint64_t)literal->str_length);
            return true;
        }
        if (!string) {
            rcc_error(expr->loc,
                      "__builtin_strlen has no operand");
            return true;
        }
        {
            int loop = new_label64();
            int done = new_label64();
            gen64_expr(mod, string);
            emit64_mov_reg_reg(mod, RDX, RAX);
            emit64_xor_reg_reg(mod, RCX, RCX);
            emit64_label(mod, loop);
            emit64_load_typed(mod, RAX, RDX, 0, type_uchar);
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_jcc_label(mod, CC64_E, done);
            emit64_add_reg_imm(mod, RDX, 1);
            emit64_add_reg_imm(mod, RCX, 1);
            emit64_jmp_label(mod, loop);
            emit64_label(mod, done);
            emit64_mov_reg_reg(mod, RAX, RCX);
        }
        return true;
    }
    if (strcmp(function->ident_name, "__builtin_expect") == 0 ||
        strcmp(function->ident_name,
               "__builtin_expect_with_probability") == 0) {
        /* Evaluate the prediction operand for side effects, then return the
         * first operand in RAX as the intrinsic's value.  The probability is
         * a validated compile-time constant and is not a runtime operand. */
        gen64_expr(mod, call64_argument(expr, 1));
        gen64_expr(mod, call64_argument(expr, 0));
        return true;
    }
    if (strcmp(function->ident_name, "__builtin_assume_aligned") == 0) {
        /* The alignment contract is compile-time metadata; the builtin's
         * runtime value is the original pointer expression. */
        gen64_expr(mod, call64_argument(expr, 0));
        return true;
    }
    if (strcmp(function->ident_name,
               "__builtin_rcc_start_lifetime_as") == 0 ||
        strcmp(function->ident_name,
               "__builtin_rcc_start_lifetime_as_array") == 0) {
        /* Starting an implicit object's lifetime does not rewrite storage. */
        gen64_expr(mod, call64_argument(expr, 1));
        gen64_expr(mod, call64_argument(expr, 0));
        return true;
    }
    if (strcmp(function->ident_name, "__builtin_unreachable") == 0 ||
        strcmp(function->ident_name, "__builtin_trap") == 0) {
        /* Emit a real target trap for the undefined/terminating path. */
        emit_byte(mod, 0x0F);
        emit_byte(mod, 0x0B); /* UD2 */
        return true;
    }
    return false;
}

static bool atomic_lock_free_size64(uint64_t size) {
    return size == 1u || size == 2u || size == 4u || size == 8u;
}

static bool gen64_atomic_lock_free_query(Module* mod, Expr* call) {
    const char* name = call && call->call_func
        ? call->call_func->ident_name : NULL;
    Expr* size_expression;
    Expr* pointer_expression;
    int64_t size_value = 0;
    int true_label;
    int end_label;
    static const uint64_t lock_free_sizes[] = {1u, 2u, 4u, 8u};
    size_t index;

    if (!name || (strcmp(name, "__atomic_always_lock_free") != 0 &&
                  strcmp(name, "__atomic_is_lock_free") != 0)) {
        return false;
    }
    size_expression = call64_argument(call, 0);
    pointer_expression = call64_argument(call, 1);
    /* Preserve side effects in the ignored alignment operand. */
    if (pointer_expression) gen64_expr(mod, pointer_expression);
    if (strcmp(name, "__atomic_always_lock_free") == 0) {
        if (!expr_eval_integer_constant(size_expression, &size_value)) {
            emit64_mov_reg_imm64(mod, RAX, 0u);
        } else {
            emit64_mov_reg_imm64(mod, RAX,
                                 atomic_lock_free_size64(
                                     (uint64_t)size_value) ? 1u : 0u);
        }
        return true;
    }
    gen64_expr(mod, size_expression);
    true_label = new_label64();
    end_label = new_label64();
    for (index = 0; index < sizeof(lock_free_sizes) /
                           sizeof(lock_free_sizes[0]); ++index) {
        emit64_cmp_reg_imm(mod, RAX, (int32_t)lock_free_sizes[index]);
        emit64_jcc_label(mod, CC64_E, true_label);
    }
    emit64_mov_reg_imm64(mod, RAX, 0u);
    emit64_jmp_label(mod, end_label);
    emit64_label(mod, true_label);
    emit64_mov_reg_imm64(mod, RAX, 1u);
    emit64_label(mod, end_label);
    return true;
}

static bool atomic64_requires_outlined_fallback(const Type* object_type) {
    if (!object_type) return false;
    if (object_type->size > 8) return true;
    if (object_type->kind != TYPE_STRUCT &&
        object_type->kind != TYPE_UNION) return false;
    if (object_type->size <= 0 || object_type->size == 1 ||
        object_type->size == 2 || object_type->size == 4) return false;
    return object_type->size != 8 || g_opts.target_arch != ARCH_X64;
}

static bool gen64_atomic_outlined_fallback(Module* mod, Expr* call,
                                            const char* name) {
    const Type* object_type = atomic64_value_type(call);
    bool is_load = strcmp(name, "__atomic_load") == 0;
    bool is_store = strcmp(name, "__atomic_store") == 0;
    bool is_exchange = strcmp(name, "__atomic_exchange") == 0;
    bool is_compare_exchange =
        strcmp(name, "__atomic_compare_exchange") == 0;
    uint32_t call_offset;
    int frame_size;
    int first_slot;
    if (!object_type || !atomic64_requires_outlined_fallback(object_type) ||
        (!is_load && !is_store && !is_exchange && !is_compare_exchange)) {
        return false;
    }

    frame_size = is_compare_exchange ? 80 : 48;
    first_slot = is_compare_exchange ? 16 : 0;
    emit64_sub_reg_imm(mod, RSP, frame_size);
    if (is_load || is_store) {
        gen64_expr(mod, call64_argument(call, 2));
        emit64_mov_mem_reg(mod, RSP, first_slot + 24, RAX);
        emit64_mov_reg_imm64(mod, RAX, (uint64_t)object_type->size);
        emit64_mov_mem_reg(mod, RSP, first_slot + 16, RAX);
        gen64_expr(mod, call64_argument(call, 1));
        emit64_mov_mem_reg(mod, RSP, first_slot + 8, RAX);
        gen64_expr(mod, call64_argument(call, 0));
        emit64_mov_mem_reg(mod, RSP, first_slot, RAX);
        emit64_mov_reg_mem(mod, RDI, RSP, first_slot);
        emit64_mov_reg_mem(mod, RSI, RSP, first_slot + 8);
        emit64_mov_reg_mem(mod, RDX, RSP, first_slot + 16);
        emit64_mov_reg_mem(mod, RCX, RSP, first_slot + 24);
    } else if (is_exchange) {
        gen64_expr(mod, call64_argument(call, 3));
        emit64_mov_mem_reg(mod, RSP, first_slot + 32, RAX);
        emit64_mov_reg_imm64(mod, RAX, (uint64_t)object_type->size);
        emit64_mov_mem_reg(mod, RSP, first_slot + 24, RAX);
        gen64_expr(mod, call64_argument(call, 2));
        emit64_mov_mem_reg(mod, RSP, first_slot + 16, RAX);
        gen64_expr(mod, call64_argument(call, 1));
        emit64_mov_mem_reg(mod, RSP, first_slot + 8, RAX);
        gen64_expr(mod, call64_argument(call, 0));
        emit64_mov_mem_reg(mod, RSP, first_slot, RAX);
        emit64_mov_reg_mem(mod, RDI, RSP, first_slot);
        emit64_mov_reg_mem(mod, RSI, RSP, first_slot + 8);
        emit64_mov_reg_mem(mod, RDX, RSP, first_slot + 16);
        emit64_mov_reg_mem(mod, RCX, RSP, first_slot + 24);
        emit64_mov_reg_mem(mod, R8, RSP, first_slot + 32);
    } else {
        gen64_expr(mod, call64_argument(call, 5));
        emit64_mov_mem_reg(mod, RSP, first_slot + 48, RAX);
        gen64_expr(mod, call64_argument(call, 4));
        emit64_mov_mem_reg(mod, RSP, first_slot + 40, RAX);
        gen64_expr(mod, call64_argument(call, 3));
        emit64_mov_mem_reg(mod, RSP, first_slot + 32, RAX);
        emit64_mov_reg_imm64(mod, RAX, (uint64_t)object_type->size);
        emit64_mov_mem_reg(mod, RSP, first_slot + 24, RAX);
        gen64_expr(mod, call64_argument(call, 2));
        emit64_mov_mem_reg(mod, RSP, first_slot + 16, RAX);
        gen64_expr(mod, call64_argument(call, 1));
        emit64_mov_mem_reg(mod, RSP, first_slot + 8, RAX);
        gen64_expr(mod, call64_argument(call, 0));
        emit64_mov_mem_reg(mod, RSP, first_slot, RAX);
        emit64_mov_reg_mem(mod, RDI, RSP, first_slot);
        emit64_mov_reg_mem(mod, RSI, RSP, first_slot + 8);
        emit64_mov_reg_mem(mod, RDX, RSP, first_slot + 16);
        emit64_mov_reg_mem(mod, RCX, RSP, first_slot + 24);
        emit64_mov_reg_mem(mod, R8, RSP, first_slot + 32);
        emit64_mov_reg_mem(mod, R9, RSP, first_slot + 40);
        emit64_mov_reg_mem(mod, RAX, RSP, first_slot + 48);
        emit64_mov_mem_reg(mod, RSP, 0, RAX);
    }

    emit_byte(mod, 0xE8);
    call_offset = code_offset(mod);
    emit_dword(mod, 0u);
    add_func_call_ref64(is_load ? "__rin_atomic_load_v1"
                          : is_store ? "__rin_atomic_store_v1"
                          : is_exchange ? "__rin_atomic_exchange_v1"
                                        : "__rin_atomic_compare_exchange_v1",
                        call_offset);
    emit64_add_reg_imm(mod, RSP, frame_size);
    return true;
}

static bool gen64_atomic_builtin(Module* mod, Expr* call) {
    Expr* function = call->call_func;
    const char* name;
    bool is_atomic;
    bool is_subtract;
    bool returns_new;
    Atomic64MinMaxOp minmax_operation;
    Atomic64WrapOp wrap_operation;
    Atomic64BitwiseOp bitwise_operation;
    const Type* value_type;

    if (!function || function->kind != EXPR_IDENT) return false;
    name = function->ident_name;
    value_type = atomic64_value_type(call);
    minmax_operation = atomic64_minmax_operation(name);
    wrap_operation = atomic64_wrap_operation(name);
    if (gen64_atomic_lock_free_query(mod, call)) return true;
    if (gen64_atomic_outlined_fallback(mod, call, name)) return true;
    if (minmax_operation != ATOMIC64_MINMAX_NONE) {
        int retry_label = new_label64();
        int failed_compare_exchange_label = new_label64();
        int use_operand_label = new_label64();
        int compare_exchange_label = new_label64();
        int done_label = new_label64();
        int is_min = minmax_operation == ATOMIC64_MINMAX_MIN;
        int unsigned_type = value_type && value_type->is_unsigned;

        /* CMPXCHG supplies a sequentially consistent RMW, so it preserves
         * each weaker requested ordering while keeping the returned value
         * equal to the value observed before the successful comparison. */
        gen64_expr(mod, call64_argument(call, 2));
        gen64_expr(mod, call64_argument(call, 0));
        emit64_push_reg(mod, RAX); /* Object address. */
        gen64_expr(mod, call64_argument(call, 1));
        emit64_normalize_atomic_value(mod, RAX, value_type);
        emit64_push_reg(mod, RAX); /* Operand. */
        emit64_mov_reg_mem(mod, RCX, RSP, 8);
        emit64_load_typed(mod, RAX, RCX, 0, value_type);

        emit64_label(mod, retry_label);
        emit64_mov_reg_mem(mod, RDX, RSP, 0);
        emit64_cmp_reg_reg(mod, RAX, RDX);
        if (is_min)
            emit64_jcc_label(mod, unsigned_type ? CC64_A : CC64_G,
                             use_operand_label);
        else
            emit64_jcc_label(mod, unsigned_type ? CC64_B : CC64_L,
                             use_operand_label);
        emit64_mov_reg_reg(mod, RDX, RAX);
        emit64_jmp_label(mod, compare_exchange_label);

        emit64_label(mod, use_operand_label);
        emit64_mov_reg_mem(mod, RDX, RSP, 0);

        emit64_label(mod, compare_exchange_label);
        emit64_mov_reg_mem(mod, RCX, RSP, 8);
        emit64_atomic_cmpxchg_width(mod, RDX, RCX, value_type);
        emit64_jcc_label(mod, CC64_NE, failed_compare_exchange_label);
        emit64_normalize_atomic_value(mod, RAX, value_type);
        emit64_add_reg_imm(mod, RSP, 16);
        emit64_jmp_label(mod, done_label);

        /* A byte or word CMPXCHG writes only AL/AX on failure. Extend the
         * observed value before comparing it again. */
        emit64_label(mod, failed_compare_exchange_label);
        emit64_normalize_atomic_value(mod, RAX, value_type);
        emit64_jmp_label(mod, retry_label);
        emit64_label(mod, done_label);
        return true;
    }
    if (wrap_operation != ATOMIC64_WRAP_NONE) {
        int retry_label = new_label64();
        int wrap_label = new_label64();
        int compare_exchange_label = new_label64();

        /* CMPXCHG has sequentially-consistent ordering and therefore
         * satisfies every valid order requested by this RMW builtin. */
        gen64_expr(mod, call64_argument(call, 2));
        gen64_expr(mod, call64_argument(call, 0));
        emit64_push_reg(mod, RAX); /* Object address. */
        gen64_expr(mod, call64_argument(call, 1));
        emit64_normalize_atomic_value(mod, RAX, value_type);
        emit64_push_reg(mod, RAX); /* Wrap limit. */
        emit64_mov_reg_mem(mod, RCX, RSP, 8);
        emit64_load_typed(mod, RAX, RCX, 0, value_type);

        emit64_label(mod, retry_label);
        if (wrap_operation == ATOMIC64_WRAP_INCREMENT) {
            emit64_mov_reg_mem(mod, RCX, RSP, 0);
            emit64_cmp_reg_reg(mod, RAX, RCX);
            emit64_jcc_label(mod, CC64_AE, wrap_label);
            emit64_mov_reg_reg(mod, RDX, RAX);
            emit64_add_reg_imm(mod, RDX, 1);
            emit64_normalize_atomic_value(mod, RDX, value_type);
            emit64_jmp_label(mod, compare_exchange_label);
        } else {
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_jcc_label(mod, CC64_E, wrap_label);
            emit64_mov_reg_mem(mod, RCX, RSP, 0);
            emit64_cmp_reg_reg(mod, RAX, RCX);
            emit64_jcc_label(mod, CC64_A, wrap_label);
            emit64_mov_reg_reg(mod, RDX, RAX);
            emit64_sub_reg_imm(mod, RDX, 1);
            emit64_normalize_atomic_value(mod, RDX, value_type);
            emit64_jmp_label(mod, compare_exchange_label);
        }
        emit64_label(mod, wrap_label);
        if (wrap_operation == ATOMIC64_WRAP_INCREMENT)
            emit64_mov_reg_imm64(mod, RDX, 0u);
        else
            emit64_mov_reg_mem(mod, RDX, RSP, 0);
        emit64_normalize_atomic_value(mod, RDX, value_type);
        emit64_label(mod, compare_exchange_label);
        emit64_mov_reg_mem(mod, RCX, RSP, 8);
        emit64_atomic_cmpxchg_width(mod, RDX, RCX, value_type);
        emit64_jcc_label(mod, CC64_NE, retry_label);
        emit64_normalize_atomic_value(mod, RAX, value_type);
        emit64_add_reg_imm(mod, RSP, 16);
        return true;
    }
    if (strcmp(name, "__atomic_load") == 0) {
        gen64_expr(mod, call64_argument(call, 2));
        gen64_expr(mod, call64_argument(call, 0));
        emit64_push_reg(mod, RAX);
        gen64_expr(mod, call64_argument(call, 1));
        emit64_push_reg(mod, RAX);
        emit64_mov_reg_mem(mod, RCX, RSP, 8);
        emit64_load_typed(mod, RAX, RCX, 0, value_type);
        emit64_pop_reg(mod, RCX);
        emit64_store_typed(mod, RCX, 0, RAX, value_type);
        emit64_add_reg_imm(mod, RSP, 8);
        return true;
    }
    if (strcmp(name, "__atomic_store") == 0) {
        gen64_expr(mod, call64_argument(call, 2));
        gen64_expr(mod, call64_argument(call, 0));
        emit64_push_reg(mod, RAX);
        gen64_expr(mod, call64_argument(call, 1));
        emit64_push_reg(mod, RAX);
        emit64_mov_reg_mem(mod, RCX, RSP, 0);
        emit64_load_typed(mod, RAX, RCX, 0, value_type);
        emit64_mov_reg_mem(mod, RCX, RSP, 8);
        emit64_atomic_exchange_width(mod, RAX, RCX, value_type);
        emit64_add_reg_imm(mod, RSP, 16);
        return true;
    }
    if (strcmp(name, "__atomic_exchange") == 0) {
        gen64_expr(mod, call64_argument(call, 3));
        gen64_expr(mod, call64_argument(call, 0));
        emit64_push_reg(mod, RAX);
        gen64_expr(mod, call64_argument(call, 1));
        emit64_push_reg(mod, RAX);
        gen64_expr(mod, call64_argument(call, 2));
        emit64_push_reg(mod, RAX);
        emit64_mov_reg_mem(mod, RCX, RSP, 8);
        emit64_load_typed(mod, RAX, RCX, 0, value_type);
        emit64_mov_reg_mem(mod, RCX, RSP, 16);
        emit64_atomic_exchange_width(mod, RAX, RCX, value_type);
        emit64_mov_reg_mem(mod, RCX, RSP, 0);
        emit64_store_typed(mod, RCX, 0, RAX, value_type);
        emit64_add_reg_imm(mod, RSP, 24);
        return true;
    }
    if (strcmp(name, "__atomic_compare_exchange") == 0) {
        gen64_expr(mod, call64_argument(call, 5));
        gen64_expr(mod, call64_argument(call, 4));
        gen64_expr(mod, call64_argument(call, 3));
        gen64_expr(mod, call64_argument(call, 0));
        emit64_push_reg(mod, RAX);
        gen64_expr(mod, call64_argument(call, 1));
        emit64_push_reg(mod, RAX);
        gen64_expr(mod, call64_argument(call, 2));
        emit64_push_reg(mod, RAX);
        emit64_mov_reg_mem(mod, RCX, RSP, 8);
        emit64_load_typed(mod, RAX, RCX, 0, value_type);
        emit64_mov_reg_mem(mod, RDX, RSP, 0);
        emit64_load_typed(mod, RDX, RDX, 0, value_type);
        emit64_mov_reg_mem(mod, RCX, RSP, 16);
        emit64_atomic_cmpxchg_width(mod, RDX, RCX, value_type);
        emit64_setcc(mod, CC64_E, RDX);
        emit64_movzx_r64_r8(mod, RDX, RDX);
        emit64_mov_reg_mem(mod, RCX, RSP, 8);
        emit64_store_typed(mod, RCX, 0, RAX, value_type);
        emit64_mov_reg_reg(mod, RAX, RDX);
        emit64_add_reg_imm(mod, RSP, 24);
        return true;
    }
    if (strcmp(name, "__atomic_load_n") == 0) {
        gen64_expr(mod, call64_argument(call, 1));
        gen64_expr(mod, call64_argument(call, 0));
        emit64_load_typed(mod, RAX, RAX, 0, value_type);
        return true;
    }
    if (strcmp(name, "__atomic_store_n") == 0) {
        gen64_expr(mod, call64_argument(call, 2));
        gen64_expr(mod, call64_argument(call, 0));
        emit64_push_reg(mod, RAX);
        gen64_expr(mod, call64_argument(call, 1));
        emit64_normalize_atomic_value(mod, RAX, value_type);
        emit64_pop_reg(mod, RCX);
        emit64_atomic_exchange_width(mod, RAX, RCX, value_type);
        return true;
    }
    if (strcmp(name, "__atomic_test_and_set") == 0) {
        gen64_expr(mod, call64_argument(call, 1));
        gen64_expr(mod, call64_argument(call, 0));
        emit64_push_reg(mod, RAX);
        emit64_mov_reg_imm32(mod, RAX, 1u);
        emit64_pop_reg(mod, RCX);
        emit64_atomic_exchange_width(mod, RAX, RCX, value_type);
        emit64_test_reg_reg(mod, RAX, RAX);
        emit64_setcc(mod, CC64_NE, RAX);
        emit64_movzx_r64_r8(mod, RAX, RAX);
        return true;
    }
    if (strcmp(name, "__atomic_clear") == 0) {
        gen64_expr(mod, call64_argument(call, 1));
        gen64_expr(mod, call64_argument(call, 0));
        emit64_atomic_clear_width(mod, RAX, value_type);
        return true;
    }
    if (strcmp(name, "__atomic_compare_exchange_n") == 0) {
        gen64_expr(mod, call64_argument(call, 5));
        gen64_expr(mod, call64_argument(call, 4));
        gen64_expr(mod, call64_argument(call, 3));
        gen64_expr(mod, call64_argument(call, 0));
        emit64_push_reg(mod, RAX);
        gen64_expr(mod, call64_argument(call, 1));
        emit64_push_reg(mod, RAX);
        gen64_expr(mod, call64_argument(call, 2));
        emit64_normalize_atomic_value(mod, RAX, value_type);
        emit64_mov_reg_reg(mod, RDX, RAX);
        emit64_pop_reg(mod, RCX); /* Expected-value address. */
        emit64_load_typed(mod, RAX, RCX, 0, value_type);
        emit64_push_reg(mod, RCX);
        emit64_mov_reg_mem(mod, RCX, RSP, 8); /* Object address. */
        emit64_atomic_cmpxchg_width(mod, RDX, RCX, value_type);
        emit64_setcc(mod, CC64_E, RDX);
        emit64_movzx_r64_r8(mod, RDX, RDX);
        emit64_pop_reg(mod, RCX);
        emit64_add_reg_imm(mod, RSP, 8);
        emit64_store_typed(mod, RCX, 0, RAX, value_type);
        emit64_mov_reg_reg(mod, RAX, RDX);
        return true;
    }
    is_atomic = strncmp(name, "__atomic_", 9) == 0;
    if (strcmp(name, "__atomic_exchange_n") == 0 ||
        strcmp(name, "__sync_lock_test_and_set") == 0 ||
        strcmp(name, "__sync_swap") == 0) {
        if (is_atomic) gen64_expr(mod, call64_argument(call, 2));
        gen64_expr(mod, call64_argument(call, 0));
        emit64_push_reg(mod, RAX);
        gen64_expr(mod, call64_argument(call, 1));
        emit64_normalize_atomic_value(mod, RAX, value_type);
        emit64_pop_reg(mod, RCX);
        emit64_atomic_exchange_width(mod, RAX, RCX, value_type);
        emit64_normalize_atomic_value(mod, RAX, value_type);
        return true;
    }
    is_subtract = strcmp(name, "__atomic_fetch_sub") == 0 ||
                  strcmp(name, "__atomic_sub_fetch") == 0 ||
                  strcmp(name, "__sync_fetch_and_sub") == 0 ||
                  strcmp(name, "__sync_sub_and_fetch") == 0;
    returns_new = strcmp(name, "__atomic_add_fetch") == 0 ||
                  strcmp(name, "__atomic_sub_fetch") == 0 ||
                  strcmp(name, "__sync_add_and_fetch") == 0 ||
                  strcmp(name, "__sync_sub_and_fetch") == 0;
    if (strcmp(name, "__atomic_fetch_add") == 0 ||
        strcmp(name, "__atomic_fetch_sub") == 0 ||
        strcmp(name, "__atomic_add_fetch") == 0 ||
        strcmp(name, "__atomic_sub_fetch") == 0 ||
        strcmp(name, "__sync_fetch_and_add") == 0 ||
        strcmp(name, "__sync_fetch_and_sub") == 0 ||
        strcmp(name, "__sync_add_and_fetch") == 0 ||
        strcmp(name, "__sync_sub_and_fetch") == 0) {
        if (is_atomic) gen64_expr(mod, call64_argument(call, 2));
        gen64_expr(mod, call64_argument(call, 0));
        emit64_push_reg(mod, RAX);
        gen64_expr(mod, call64_argument(call, 1));
        emit64_normalize_atomic_value(mod, RAX, value_type);
        emit64_mov_reg_reg(mod, RDX, RAX);
        emit64_pop_reg(mod, RCX);
        emit64_mov_reg_reg(mod, RAX, RDX);
        if (is_subtract && gen64_type_width(value_type) == 8) {
            emit64_neg_reg(mod, RAX);
        } else if (is_subtract) {
            emit_byte(mod, 0xF7);
            emit_byte(mod, 0xD8); /* neg eax */
        }
        emit64_atomic_xadd_width(mod, RAX, RCX, value_type);
        emit64_normalize_atomic_value(mod, RAX, value_type);
        if (returns_new) {
            if (gen64_type_width(value_type) == 8) {
                if (is_subtract) emit64_sub_reg_reg(mod, RAX, RDX);
                else emit64_add_reg_reg(mod, RAX, RDX);
            } else {
                emit_byte(mod, is_subtract ? 0x29 : 0x01);
                emit_byte(mod, 0xD0); /* sub/add eax, edx */
            }
            emit64_normalize_atomic_value(mod, RAX, value_type);
        }
        return true;
    }
    bitwise_operation = atomic64_bitwise_operation(name);
    if (bitwise_operation != ATOMIC64_BITWISE_NONE) {
        int retry_label = new_label64();
        if (is_atomic) gen64_expr(mod, call64_argument(call, 2));
        gen64_expr(mod, call64_argument(call, 0));
        emit64_push_reg(mod, RAX); /* Object address. */
        gen64_expr(mod, call64_argument(call, 1));
        emit64_normalize_atomic_value(mod, RAX, value_type);
        emit64_push_reg(mod, RAX); /* Operand. */
        emit64_mov_reg_mem(mod, RCX, RSP, 8);
        emit64_load_typed(mod, RAX, RCX, 0, value_type);
        emit64_label(mod, retry_label);
        emit64_mov_reg_reg(mod, RDX, RAX);
        emit64_mov_reg_mem(mod, RCX, RSP, 0);
        if (bitwise_operation == ATOMIC64_BITWISE_AND ||
            bitwise_operation == ATOMIC64_BITWISE_NAND) {
            emit64_and_reg_reg(mod, RDX, RCX);
        } else if (bitwise_operation == ATOMIC64_BITWISE_OR) {
            emit64_or_reg_reg(mod, RDX, RCX);
        } else {
            emit64_xor_reg_reg(mod, RDX, RCX);
        }
        if (bitwise_operation == ATOMIC64_BITWISE_NAND) {
            emit64_not_reg(mod, RDX);
        }
        emit64_normalize_atomic_value(mod, RDX, value_type);
        emit64_mov_reg_mem(mod, RCX, RSP, 8);
        emit64_atomic_cmpxchg_width(mod, RDX, RCX, value_type);
        emit64_jcc_label(mod, CC64_NE, retry_label);
        if (atomic64_bitwise_returns_new(name)) {
            emit64_mov_reg_reg(mod, RAX, RDX);
        }
        emit64_normalize_atomic_value(mod, RAX, value_type);
        emit64_add_reg_imm(mod, RSP, 16);
        return true;
    }
    if (strcmp(name, "__sync_bool_compare_and_swap") == 0 ||
        strcmp(name, "__sync_val_compare_and_swap") == 0) {
        gen64_expr(mod, call64_argument(call, 0));
        emit64_push_reg(mod, RAX);
        gen64_expr(mod, call64_argument(call, 1));
        emit64_normalize_atomic_value(mod, RAX, value_type);
        emit64_push_reg(mod, RAX);
        gen64_expr(mod, call64_argument(call, 2));
        emit64_normalize_atomic_value(mod, RAX, value_type);
        emit64_mov_reg_reg(mod, RDX, RAX);
        emit64_pop_reg(mod, RAX);
        emit64_pop_reg(mod, RCX);
        emit64_atomic_cmpxchg_width(mod, RDX, RCX, value_type);
        if (strcmp(name, "__sync_bool_compare_and_swap") == 0) {
            emit64_setcc(mod, CC64_E, RAX);
            emit64_movzx_r64_r8(mod, RAX, RAX);
        } else {
            emit64_normalize_atomic_value(mod, RAX, value_type);
        }
        return true;
    }
    if (strcmp(name, "__sync_lock_release") == 0) {
        gen64_expr(mod, call64_argument(call, 0));
        emit64_atomic_clear_width(mod, RAX, value_type);
        return true;
    }
    if (strcmp(name, "__atomic_signal_fence") == 0) {
        Expr* order = call64_argument(call, 0);
        int64_t constant_order;
        if (!expr_eval_integer_constant(order, &constant_order)) {
            gen64_expr(mod, order);
        }
        return true;
    }
    if (strcmp(name, "__atomic_thread_fence") == 0 ||
        strcmp(name, "__sync_synchronize") == 0) {
        if (strcmp(name, "__atomic_thread_fence") == 0) {
            gen64_expr(mod, call64_argument(call, 0));
        }
        emit_byte(mod, 0xF0);
        emit_byte(mod, 0x83);
        emit_byte(mod, 0x0C);
        emit_byte(mod, 0x24);
        emit_byte(mod, 0x00); /* lock or dword ptr [rsp], 0 */
        return true;
    }
    return false;
}

static Expr* gen64_character_array_string(Type* type, Expr* initializer) {
    if (!type || type->kind != TYPE_ARRAY || !type->base || !initializer) {
        return NULL;
    }
    Expr* string = initializer->kind == EXPR_STRING_LIT ? initializer : NULL;
    if (initializer->kind == EXPR_COMPOUND && initializer->compound_init &&
        !initializer->compound_init->next &&
        initializer->compound_init->designator_kind == INIT_DESIGNATOR_NONE &&
        initializer->compound_init->expr &&
        initializer->compound_init->expr->kind == EXPR_STRING_LIT) {
        string = initializer->compound_init->expr;
    }
    if (!string) return NULL;
    uint8_t width = string->str_element_width
        ? string->str_element_width : 1u;
    TypeKind expected_kind = width == 1u ? TYPE_CHAR
        : width == 2u ? TYPE_SHORT : width == 4u ? TYPE_INT : TYPE_VOID;
    return type->base->kind == expected_kind &&
           type->base->size == width ? string : NULL;
}

static TypeField* gen64_initializer_field(Type* type, const char* name) {
    if (!type || !name) return NULL;
    for (TypeField* field = type->fields; field; field = field->next) {
        if (strcmp(field->name, name) == 0) return field;
    }
    return NULL;
}

static bool gen64_aggregate_zero_initializer(Type* type,
                                             Expr* initializer) {
    ExprList* item;
    int64_t value;
    if (!type || !initializer || initializer->kind != EXPR_COMPOUND ||
        (type->kind != TYPE_ARRAY && type->kind != TYPE_VECTOR &&
         type->kind != TYPE_STRUCT && type->kind != TYPE_UNION)) {
        return false;
    }
    item = initializer->compound_init;
    return item && !item->next &&
           item->designator_kind == INIT_DESIGNATOR_NONE && item->expr &&
           expr_eval_integer_constant(item->expr, &value) && value == 0;
}

static void gen64_zero_local_storage(Module* mod, int32_t displacement,
                                     size_t storage) {
    size_t offset = 0u;
    emit64_mov_reg_imm32(mod, RAX, 0u);
    while (offset + 4u <= storage) {
        emit64_store_typed(mod, RBP, displacement + (int32_t)offset,
                           RAX, type_int);
        offset += 4u;
    }
    while (offset < storage) {
        emit64_store_typed(mod, RBP, displacement + (int32_t)offset,
                           RAX, type_char);
        ++offset;
    }
}

static int active_cxx_exception_cleanup_frame_offset64;
/* Body-less constructor initializers save their implicit object pointer on
 * the stack.  Calls allocate argument temporaries below that saved pointer,
 * so EXPR_CXX_THIS stack references must account for the temporary depth. */
static int active_cxx_constructor_this_stack_bias64;
static void gen64_cxx_exception_change_subobject(
    Module* mod, Type* object_type, int address_reg, int frame_offset,
    bool unregister);

/* Publish completed aggregate subobjects before the next initializer can
 * throw; retire them only after the enclosing initializer succeeds. */
static void gen64_cxx_exception_change_local_subobject(
    Module* mod, Type* object_type, int32_t displacement, bool unregister) {
    if (!mod || !object_type || !object_type->cxx_class ||
        active_cxx_exception_cleanup_frame_offset64 == INT_MAX) {
        return;
    }
    emit64_lea(mod, RCX, RBP, displacement);
    gen64_cxx_exception_change_subobject(
        mod, object_type, RCX,
        active_cxx_exception_cleanup_frame_offset64, unregister);
}

static bool gen64_local_initializer(Module* mod, Type* type,
                                    Expr* initializer,
                                    int32_t displacement);
static bool gen64_complex_store_operand(Module* mod, Expr* expression,
                                        Type* component_type,
                                        int32_t destination_offset);
static void gen64_decl_storage_address(Module* mod,
                                       const Decl* declaration);
static void gen64_push_call_temporary_cleanup(
    Module* mod, Decl* temporary_owner, CxxCleanupPlan* plan);
static bool gen64_global_initializer(Module* mod, Decl* declaration);
static bool gen64_register_static_reference_temporary_cleanup(
    Module* mod, ExprList* item);

static bool gen64_local_initializer_with_temporary_cleanup(
    Module* mod, Type* type, Expr* initializer, int32_t displacement,
    ExprList* item) {
    if (type && type->kind == TYPE_PTR && type->is_reference && item &&
        item->cxx_temporary_lifetime_extended &&
        item->cxx_temporary_static_storage &&
        item->cxx_temporary_owner &&
        item->cxx_temporary_owner->var_is_global) {
        if (item->cxx_temporary_owner->var_dynamic_initializer &&
            item->cxx_temporary_owner->var_init &&
            !gen64_global_initializer(
                mod, item->cxx_temporary_owner)) {
            return false;
        }
        if (item->cxx_temporary_owner->var_dynamic_initializer &&
            item->cxx_temporary_owner->var_init &&
            !gen64_register_static_reference_temporary_cleanup(mod, item)) {
            return false;
        }
        gen64_decl_storage_address(mod, item->cxx_temporary_owner);
        emit64_store_typed(mod, RBP, displacement, RAX, type);
        return true;
    }
    if (type && type->kind == TYPE_PTR && type->is_reference && item &&
        item->cxx_temporary_lifetime_extended &&
        item->cxx_temporary_owner && type->base) {
        if (!gen64_local_initializer(
                mod, type->base, initializer,
                item->cxx_temporary_owner->var_offset)) {
            return false;
        }
        emit64_lea(mod, RAX, RBP,
                   item->cxx_temporary_owner->var_offset);
        emit64_store_typed(mod, RBP, displacement, RAX, type);
        return true;
    }
    if (!type || type->kind != TYPE_PTR || !type->is_reference || !item ||
        !item->cxx_temporary_owner || !item->cxx_temporary_cleanups) {
        return gen64_local_initializer(mod, type, initializer, displacement);
    }
    gen64_lvalue(mod, initializer);
    gen64_cxx_reference_adjustment(mod, initializer);
    emit64_store_typed(mod, RBP,
                       item->cxx_temporary_owner->var_offset,
                       RAX, item->cxx_temporary_owner->type);
    emit64_store_typed(mod, RBP, displacement, RAX, type);
    gen64_push_call_temporary_cleanup(
        mod, item->cxx_temporary_owner, item->cxx_temporary_cleanups);
    return true;
}

typedef struct {
    Type* owner_type;
    int32_t owner_offset;
    bool active;
} GenCxxDmiOwnerContext64;

static GenCxxDmiOwnerContext64 gen64_cxx_dmi_owner_context_begin(
    Module* mod, Type* owner_type, int32_t owner_offset,
    Expr* compound, TypeField* field, ExprList* item) {
    GenCxxDmiOwnerContext64 saved = {
        mod->cxx_dmi_owner_type,
        mod->cxx_dmi_owner_offset,
        mod->cxx_dmi_owner_active};
    if (owner_type && owner_type->cxx_class && compound &&
        compound->kind == EXPR_COMPOUND &&
        compound->compound_cxx_default_member_normalized && field &&
        field->cxx_declaring_class == owner_type->cxx_class &&
        field->initializer && item && item->expr == field->initializer &&
        item->designator_kind == INIT_DESIGNATOR_FIELD &&
        item->designator_field && field->name &&
        strcmp(item->designator_field, field->name) == 0) {
        mod->cxx_dmi_owner_type = owner_type;
        mod->cxx_dmi_owner_offset = owner_offset;
        mod->cxx_dmi_owner_active = true;
    }
    return saved;
}

static void gen64_cxx_dmi_owner_context_restore(
    Module* mod, GenCxxDmiOwnerContext64 saved) {
    mod->cxx_dmi_owner_type = saved.owner_type;
    mod->cxx_dmi_owner_offset = saved.owner_offset;
    mod->cxx_dmi_owner_active = saved.active;
}

static bool gen64_bitfield_initializer(Module* mod, const TypeField* field,
                                        Expr* initializer,
                                        int32_t displacement);

static TypeField* gen64_cxx_default_init_member_field(
    Type* type, CxxClass* cls, const char* name) {
    if (!type || !cls || !name) return NULL;
    for (TypeField* field = type->fields; field; field = field->next) {
        if (field->cxx_declaring_class == cls && field->name &&
            strcmp(field->name, name) == 0) {
            return field;
        }
    }
    return NULL;
}

static bool gen64_cxx_default_init_bases(
    Module* mod, Type* type, Expr* initializer, int32_t displacement) {
    CxxClass* cls = type ? type->cxx_class : NULL;
    ExprList* virtual_item = initializer
        ? initializer->compound_cxx_virtual_base_initializers : NULL;
    ExprList* item = initializer ? initializer->compound_init : NULL;
    if (!mod || !type || !cls || !initializer ||
        cls->base_count <= 0 || cls->virtual_base_count < 0 ||
        (cls->base_count > 0 && (!cls->bases || !cls->base_offsets))) {
        return false;
    }

    /* Initialize the most-derived virtual-base closure before direct bases
     * and members. Indexed entries allow trivial virtual bases to be omitted. */
    if (cls->virtual_base_count > 0 && !cls->virtual_bases) return false;
    for (int previous = -1; virtual_item;
         virtual_item = virtual_item->next) {
        int index = virtual_item->designator_index;
        CxxClass* base;
        int base_size;
        int offset;
        int64_t target;
        if (virtual_item->designator_kind != INIT_DESIGNATOR_INDEX ||
            index <= previous || index >= cls->virtual_base_count) {
            return false;
        }
        previous = index;
        base = cls->virtual_bases[index].base;
        base_size = base && base->virtual_base_count > 0
            ? base->nonvirtual_size
            : base && base->type ? base->type->size : 0;
        offset = cls->virtual_bases[index].offset;
        target = (int64_t)displacement + offset;
        if (!base || base->virtual_base_count < 0 || !base->type ||
            base_size <= 0 || offset < 0 ||
            offset > type->size || base_size > type->size - offset ||
            target < INT32_MIN || target > INT32_MAX ||
            !virtual_item->expr ||
            (virtual_item->expr->type &&
             !type_is_compatible(base->type, virtual_item->expr->type)) ||
            !gen64_local_initializer(mod, base->type, virtual_item->expr,
                                     (int32_t)target)) {
            return false;
        }
        gen64_cxx_exception_change_local_subobject(
            mod, base->type, (int32_t)target, false);
    }

    /* Consume one positional item for each direct non-virtual base. */
    for (int index = 0; index < cls->base_count; ++index) {
        CxxClass* base = cls->bases[index].base;
        int base_size = base && base->virtual_base_count > 0
            ? base->nonvirtual_size
            : base && base->type ? base->type->size : 0;
        int offset = cls->base_offsets[index];
        int64_t target = (int64_t)displacement + offset;
        if (cls->bases[index].is_virtual) continue;
        if (!base || base->virtual_base_count < 0 || !base->type ||
            base_size <= 0 || offset < 0 || offset > type->size ||
            base_size > type->size - offset ||
            target < INT32_MIN || target > INT32_MAX || !item ||
            item->designator_kind != INIT_DESIGNATOR_NONE || !item->expr ||
            (item->expr->type &&
             !type_is_compatible(base->type, item->expr->type)) ||
            !gen64_local_initializer(mod, base->type, item->expr,
                                     (int32_t)target)) {
            return false;
        }
        gen64_cxx_exception_change_local_subobject(
            mod, base->type, (int32_t)target, false);
        item = item->next;
    }

    /* Only fields declared by this class may consume its synthesized DMI
     * entries; inherited fields can have the same spelling. */
    for (TypeParam* member = cls->fields; member; member = member->next) {
        TypeField* field;
        int64_t target;
        if (member->is_static) continue;
        field = gen64_cxx_default_init_member_field(
            type, cls, member->name);
        if (!field || !field->type || field->offset < 0 ||
            field->offset > type->size ||
            field->type->size > type->size - field->offset) {
            return false;
        }
        if (!item) continue;
        if (item->designator_kind != INIT_DESIGNATOR_FIELD ||
            !item->designator_field) {
            return false;
        }
        if (strcmp(item->designator_field, member->name) != 0) continue;
        target = (int64_t)displacement + field->offset;
        if (target < INT32_MIN || target > INT32_MAX || !item->expr) {
            return false;
        }
        GenCxxDmiOwnerContext64 dmi_context =
            gen64_cxx_dmi_owner_context_begin(
                mod, type, displacement, initializer, field, item);
        bool member_initialized;
        if (field->is_bitfield) {
            member_initialized = gen64_bitfield_initializer(
                mod, field, item->expr, (int32_t)target);
        } else {
            if (initializer->compound_cxx_default_member_init_only &&
                field->type->kind == TYPE_ARRAY &&
                item->expr->kind == EXPR_COMPOUND &&
                field->type->size > 0) {
                gen64_zero_local_storage(
                    mod, (int32_t)target, (size_t)field->type->size);
            }
            member_initialized = gen64_local_initializer_with_temporary_cleanup(
                mod, field->type, item->expr, (int32_t)target, item);
        }
        gen64_cxx_dmi_owner_context_restore(mod, dmi_context);
        if (!member_initialized) return false;
        if (!field->is_bitfield) {
            gen64_cxx_exception_change_local_subobject(
                mod, field->type, (int32_t)target, false);
        }
        item = item->next;
    }
    if (item) return false;

    /* Keep partial-construction cleanup active until all initializers finish. */
    for (virtual_item = initializer->compound_cxx_virtual_base_initializers;
         virtual_item; virtual_item = virtual_item->next) {
        int index = virtual_item->designator_index;
        CxxClass* base = cls->virtual_bases[index].base;
        int64_t target = (int64_t)displacement +
            cls->virtual_bases[index].offset;
        gen64_cxx_exception_change_local_subobject(
            mod, base->type, (int32_t)target, true);
    }
    item = initializer->compound_init;
    for (int index = 0; index < cls->base_count; ++index) {
        CxxClass* base = cls->bases[index].base;
        int64_t target = (int64_t)displacement + cls->base_offsets[index];
        if (cls->bases[index].is_virtual) continue;
        gen64_cxx_exception_change_local_subobject(
            mod, base->type, (int32_t)target, true);
        item = item->next;
    }
    for (TypeParam* member = cls->fields; member; member = member->next) {
        TypeField* field;
        int64_t target;
        if (member->is_static) continue;
        field = gen64_cxx_default_init_member_field(
            type, cls, member->name);
        if (item && item->designator_kind == INIT_DESIGNATOR_FIELD &&
            item->designator_field &&
            strcmp(item->designator_field, member->name) == 0) {
            target = (int64_t)displacement + field->offset;
            if (!field->is_bitfield) {
                gen64_cxx_exception_change_local_subobject(
                    mod, field->type, (int32_t)target, true);
            }
            item = item->next;
        }
    }
    return item == NULL;
}

static void gen64_cxx_call_constructor(Module* mod,
                                        CxxConstructorInfo* constructor,
                                        ExprList* arguments);
static void gen64_cxx_initialize_object(Module* mod, Type* object_type,
                                        CxxConstructorInfo* constructor,
                                        ExprList* arguments);
static void gen64_cxx_initialize_object_mode_with_zero(
    Module* mod, Type* object_type, CxxConstructorInfo* constructor,
    ExprList* arguments, bool initialize_virtual_bases,
    bool zero_initialize);
static void gen64_cxx_initialize_object_with_zero(
    Module* mod, Type* object_type, CxxConstructorInfo* constructor,
    ExprList* arguments, bool zero_initialize);
static bool gen64_cxx_value_initialization_zeroes_constructor(
    const CxxConstructorInfo* constructor, bool value_initialization);
static bool gen64_bitfield_initializer(Module* mod, const TypeField* field,
                                        Expr* initializer,
                                        int32_t displacement);

static bool gen64_local_initializer(Module* mod, Type* type,
                                    Expr* initializer,
                                    int32_t displacement) {
    Expr* string = gen64_character_array_string(type, initializer);
    if (!type || !initializer) return false;
    if (initializer->kind == EXPR_COMPOUND &&
        initializer->compound_cxx_default_member_normalized &&
        initializer->compound_value_init && type->size > 0 &&
        (type->kind == TYPE_ARRAY || type->kind == TYPE_STRUCT ||
         type->kind == TYPE_UNION)) {
        gen64_zero_local_storage(mod, displacement, (size_t)type->size);
    }
    if (rcc_parser_is_cxx_mode() &&
        rcc_parser_cxx_standard_at_least(17) &&
        (type->kind == TYPE_STRUCT || type->kind == TYPE_UNION) &&
        initializer->kind == EXPR_CALL && initializer->type &&
        type_is_compatible(type, initializer->type)) {
        int result_offset = initializer->call_result_offset;
        initializer->call_result_offset = displacement;
        gen64_expr(mod, initializer);
        initializer->call_result_offset = result_offset;
        return true;
    }
    /* A typed array compound literal used as a pointer decays to its address. */
    if (type->kind == TYPE_PTR && initializer->kind == EXPR_COMPOUND &&
        initializer->compound_type &&
        initializer->compound_type->kind == TYPE_ARRAY) {
        gen64_expr(mod, initializer);
        emit64_store_typed(mod, RBP, displacement, RAX, type);
        return true;
    }
    if (initializer->kind == EXPR_COMPOUND &&
        initializer->compound_constructor && type->cxx_class) {
        emit64_lea(mod, RAX, RBP, displacement);
        emit64_mov_reg_reg(mod, RCX, RAX);
        gen64_cxx_initialize_object_mode_with_zero(
            mod, type, initializer->compound_constructor,
            initializer->compound_value_init ? NULL : initializer->compound_init,
            !initializer->compound_cxx_is_base_subobject,
            gen64_cxx_value_initialization_zeroes_constructor(
                initializer->compound_constructor,
                initializer->compound_value_init));
        return true;
    }
    if (initializer->kind == EXPR_COMPOUND && initializer->compound_copy_init &&
        initializer->compound_init && !initializer->compound_init->next &&
        initializer->compound_init->expr &&
        initializer->compound_init->expr->type &&
        type_is_compatible(type, initializer->compound_init->expr->type) &&
        (type->kind == TYPE_STRUCT || type->kind == TYPE_UNION ||
         type->kind == TYPE_VECTOR)) {
        int offset = 0;
        gen64_lvalue(mod, initializer->compound_init->expr);
        emit64_mov_reg_reg(mod, RCX, RAX);
        for (; offset + 8 <= type->size; offset += 8) {
            emit64_mov_reg_mem(mod, RAX, RCX, offset);
            emit64_mov_mem_reg(mod, RBP, displacement + offset, RAX);
        }
        if (offset + 4 <= type->size) {
            emit64_mov_reg_mem(mod, RAX, RCX, offset);
            emit64_store_typed(mod, RBP, displacement + offset,
                               RAX, type_uint);
            offset += 4;
        }
        while (offset < type->size) {
            emit64_load_typed(mod, RAX, RCX, offset, type_uchar);
            emit64_store_typed(mod, RBP, displacement + offset,
                               RAX, type_uchar);
            ++offset;
        }
        return true;
    }
    if (gen64_aggregate_zero_initializer(type, initializer)) return true;
    if (type_is_complex(type)) {
        return gen64_complex_store_operand(
            mod, initializer, type->complex_component_type, displacement);
    }
    if (type_is_cxx_member_function_pointer(type) &&
        (initializer->is_cxx_nullptr ||
         (initializer->type &&
          initializer->type->kind == TYPE_NULLPTR) ||
         (initializer->kind == EXPR_INT_LIT &&
          initializer->int_val == 0))) {
        gen64_zero_local_storage(mod, displacement, (size_t)type->size);
        return true;
    }
    if (type_is_cxx_member_function_pointer(type) && !type->is_reference) {
        gen64_expr(mod, initializer);
        emit64_mov_reg_reg(mod, RDX, RAX);
        emit64_lea(mod, RCX, RBP, displacement);
        gen64_copy_memory(mod, RCX, 0, RDX, 0, type->size);
        return true;
    }
    if (type->kind == TYPE_PTR && type->is_reference) {
        gen64_lvalue(mod, initializer);
        gen64_cxx_reference_adjustment(mod, initializer);
        emit64_store_typed(mod, RBP, displacement, RAX, type);
        return true;
    }
    if (type->kind == TYPE_PTR && type->cxx_is_member_pointer &&
        !type->is_reference &&
        (initializer->is_cxx_nullptr ||
         (initializer->type &&
          initializer->type->kind == TYPE_NULLPTR) ||
         gen64_aggregate_zero_initializer(type, initializer))) {
        emit64_mov_reg_imm64(mod, RAX, UINT64_MAX);
        emit64_store_typed(mod, RBP, displacement, RAX, type);
        return true;
    }
    if (string) {
        size_t storage = (size_t)type->size;
        size_t text_size = string->str_byte_length +
            (string->str_element_width ? string->str_element_width : 1u);
        size_t offset = 0u;
        while (offset + 4u <= storage) {
            uint32_t packed = 0u;
            for (size_t byte = 0u; byte < 4u; ++byte) {
                if (offset + byte < text_size) {
                    packed |= (uint32_t)(uint8_t)string->str_val[offset + byte]
                              << (byte * 8u);
                }
            }
            emit64_mov_reg_imm32(mod, RAX, packed);
            emit64_store_typed(mod, RBP, displacement + (int32_t)offset,
                               RAX, type_int);
            offset += 4u;
        }
        while (offset < storage) {
            uint8_t byte = offset < text_size
                ? (uint8_t)string->str_val[offset] : 0u;
            emit64_mov_reg_imm32(mod, RAX, byte);
            emit64_store_typed(mod, RBP, displacement + (int32_t)offset,
                               RAX, type_char);
            ++offset;
        }
        return true;
    }
    if (initializer->kind == EXPR_COMPOUND) {
        if (type->kind == TYPE_STRUCT && type->cxx_class &&
            initializer->compound_cxx_default_member_normalized &&
            initializer->compound_cxx_default_member_init_only &&
            !initializer->compound_value_init &&
            !initializer->compound_constructor &&
            !initializer->compound_copy_init &&
            type->cxx_class->base_count > 0) {
            return gen64_cxx_default_init_bases(
                mod, type, initializer, displacement);
        }
        if (type->kind == TYPE_ARRAY) {
            int64_t cursor = 0;
            for (ExprList* item = initializer->compound_init; item;
                 item = item->next) {
                int64_t item_offset;
                if (item->designator_kind == INIT_DESIGNATOR_FIELD) {
                    return false;
                }
                if (item->designator_kind == INIT_DESIGNATOR_INDEX) {
                    cursor = item->designator_index;
                }
                if (cursor < 0 || cursor >= type->array_len || !type->base) {
                    return false;
                }
                item_offset = (int64_t)displacement +
                              cursor * type->base->size;
                if (item_offset < INT32_MIN || item_offset > INT32_MAX ||
                    !gen64_local_initializer(mod, type->base, item->expr,
                                             (int32_t)item_offset)) {
                    return false;
                }
                gen64_cxx_exception_change_local_subobject(
                    mod, type->base, (int32_t)item_offset, false);
                ++cursor;
            }
            cursor = 0;
            for (ExprList* item = initializer->compound_init; item;
                 item = item->next) {
                int64_t item_offset;
                if (item->designator_kind == INIT_DESIGNATOR_INDEX) {
                    cursor = item->designator_index;
                }
                item_offset = (int64_t)displacement +
                              cursor * type->base->size;
                if (item_offset >= INT32_MIN && item_offset <= INT32_MAX) {
                    gen64_cxx_exception_change_local_subobject(
                        mod, type->base, (int32_t)item_offset, true);
                }
                ++cursor;
            }
            return true;
        }
        if (type->kind == TYPE_VECTOR) {
            int64_t cursor = 0;
            for (ExprList* item = initializer->compound_init; item;
                 item = item->next) {
                int64_t item_offset;
                if (item->designator_kind == INIT_DESIGNATOR_FIELD) {
                    return false;
                }
                if (item->designator_kind == INIT_DESIGNATOR_INDEX) {
                    cursor = item->designator_index;
                }
                if (cursor < 0 || cursor >= type->array_len || !type->base) {
                    return false;
                }
                item_offset = (int64_t)displacement +
                              cursor * type->base->size;
                if (item_offset < INT32_MIN || item_offset > INT32_MAX ||
                    !gen64_local_initializer(mod, type->base, item->expr,
                                             (int32_t)item_offset)) {
                    return false;
                }
                ++cursor;
            }
            return true;
        }
        if (type->kind == TYPE_STRUCT || type->kind == TYPE_UNION) {
            if (ast_cxx_is_aggregate(type)) {
                int element_index = 0;
                for (ExprList* item = initializer->compound_init; item;
                     item = item->next) {
                    Type* element_type = NULL;
                    TypeField* field = NULL;
                    int element_offset = 0;
                    int64_t target_offset;
                    if (item->designator_kind == INIT_DESIGNATOR_FIELD) {
                        field = ast_cxx_aggregate_member(
                            type, item->designator_field);
                        if (!field) return false;
                        element_type = field->type;
                        element_offset = field->offset;
                    } else if (item->designator_kind !=
                                   INIT_DESIGNATOR_NONE ||
                               !ast_cxx_aggregate_element(
                                   type, element_index++, &element_type,
                                   &element_offset, &field)) {
                        return false;
                    }
                    target_offset = (int64_t)displacement + element_offset;
                    if (!element_type || target_offset < INT32_MIN ||
                        target_offset > INT32_MAX) {
                        return false;
                    }
                    GenCxxDmiOwnerContext64 dmi_context =
                        gen64_cxx_dmi_owner_context_begin(
                            mod, type, displacement, initializer, field, item);
                    bool element_initialized;
                    if (field && field->is_bitfield) {
                        element_initialized = gen64_bitfield_initializer(
                            mod, field, item->expr,
                            (int32_t)target_offset);
                    } else {
                        if (initializer->compound_cxx_default_member_init_only &&
                            field && field->type->kind == TYPE_ARRAY &&
                            item->expr->kind == EXPR_COMPOUND &&
                            field->type->size > 0) {
                            gen64_zero_local_storage(
                                mod, (int32_t)target_offset,
                                (size_t)field->type->size);
                        }
                        element_initialized =
                            gen64_local_initializer_with_temporary_cleanup(
                                mod, element_type, item->expr,
                                (int32_t)target_offset, item);
                    }
                    gen64_cxx_dmi_owner_context_restore(mod, dmi_context);
                    if (!element_initialized) return false;
                    gen64_cxx_exception_change_local_subobject(
                        mod, element_type, (int32_t)target_offset, false);
                }
                element_index = 0;
                for (ExprList* item = initializer->compound_init; item;
                     item = item->next) {
                    Type* element_type = NULL;
                    TypeField* field = NULL;
                    int element_offset = 0;
                    int64_t target_offset;
                    if (item->designator_kind == INIT_DESIGNATOR_FIELD) {
                        field = ast_cxx_aggregate_member(
                            type, item->designator_field);
                        if (!field) return false;
                        element_type = field->type;
                        element_offset = field->offset;
                    } else if (item->designator_kind !=
                                   INIT_DESIGNATOR_NONE ||
                               !ast_cxx_aggregate_element(
                                   type, element_index++, &element_type,
                                   &element_offset, &field)) {
                        return false;
                    }
                    target_offset = (int64_t)displacement + element_offset;
                    if (element_type && target_offset >= INT32_MIN &&
                        target_offset <= INT32_MAX &&
                        !(field && field->is_bitfield)) {
                        gen64_cxx_exception_change_local_subobject(
                            mod, element_type, (int32_t)target_offset, true);
                    }
                }
                return true;
            }
            TypeField* cursor = type->fields;
            int initialized = 0;
            for (ExprList* item = initializer->compound_init; item;
                 item = item->next) {
                TypeField* field = cursor;
                int64_t field_offset;
                if (item->designator_kind == INIT_DESIGNATOR_INDEX) {
                    return false;
                }
                if (item->designator_kind == INIT_DESIGNATOR_FIELD) {
                    field = gen64_initializer_field(
                        type, item->designator_field);
                }
                if (!field || (type->kind == TYPE_UNION && initialized != 0 &&
                               item->designator_kind ==
                                   INIT_DESIGNATOR_NONE)) {
                    return false;
                }
                field_offset = (int64_t)displacement + field->offset;
                if (field_offset < INT32_MIN || field_offset > INT32_MAX) {
                    return false;
                }
                GenCxxDmiOwnerContext64 dmi_context =
                    gen64_cxx_dmi_owner_context_begin(
                        mod, type, displacement, initializer, field, item);
                bool member_initialized;
                if (field->is_bitfield) {
                    member_initialized = gen64_bitfield_initializer(
                        mod, field, item->expr, (int32_t)field_offset);
                } else {
                    if (initializer->compound_cxx_default_member_init_only &&
                        field->type->kind == TYPE_ARRAY &&
                        item->expr->kind == EXPR_COMPOUND &&
                        field->type->size > 0) {
                        gen64_zero_local_storage(
                            mod, (int32_t)field_offset,
                            (size_t)field->type->size);
                    }
                    member_initialized =
                        gen64_local_initializer_with_temporary_cleanup(
                            mod, field->type, item->expr,
                            (int32_t)field_offset, item);
                }
                gen64_cxx_dmi_owner_context_restore(mod, dmi_context);
                if (!member_initialized) return false;
                if (!field->is_bitfield) {
                    gen64_cxx_exception_change_local_subobject(
                        mod, field->type, (int32_t)field_offset, false);
                }
                cursor = field->next;
                ++initialized;
            }
            cursor = type->fields;
            initialized = 0;
            for (ExprList* item = initializer->compound_init; item;
                 item = item->next) {
                TypeField* field = cursor;
                int64_t field_offset;
                if (item->designator_kind == INIT_DESIGNATOR_FIELD) {
                    field = gen64_initializer_field(
                        type, item->designator_field);
                }
                if (!field || (type->kind == TYPE_UNION && initialized != 0 &&
                               item->designator_kind ==
                                   INIT_DESIGNATOR_NONE)) {
                    return false;
                }
                field_offset = (int64_t)displacement + field->offset;
                if (!field->is_bitfield && field_offset >= INT32_MIN &&
                    field_offset <= INT32_MAX) {
                    gen64_cxx_exception_change_local_subobject(
                        mod, field->type, (int32_t)field_offset, true);
                }
                cursor = field->next;
                ++initialized;
            }
            return true;
        }
        if (!initializer->compound_init || initializer->compound_init->next ||
            initializer->compound_init->designator_kind !=
                INIT_DESIGNATOR_NONE) {
            return false;
        }
        return gen64_local_initializer(
            mod, type, initializer->compound_init->expr, displacement);
    }
    if (type->kind == TYPE_VECTOR && initializer->type &&
        type_is_compatible(type, initializer->type)) {
        if (initializer->kind == EXPR_VA_ARG) {
            gen64_expr(mod, initializer);
        } else {
            gen64_lvalue(mod, initializer);
        }
        gen64_copy_memory(mod, RBP, displacement, RAX, 0, type->size);
        return true;
    }
    if ((type->kind == TYPE_STRUCT || type->kind == TYPE_UNION) &&
        initializer->type && type_is_compatible(type, initializer->type)) {
        int offset = 0;
        if (initializer->kind == EXPR_VA_ARG) {
            gen64_expr(mod, initializer);
        } else {
            gen64_lvalue(mod, initializer);
        }
        emit64_mov_reg_reg(mod, RCX, RAX);
        while (offset + 8 <= type->size) {
            emit64_mov_reg_mem(mod, RAX, RCX, offset);
            emit64_mov_mem_reg(mod, RBP, displacement + offset, RAX);
            offset += 8;
        }
        while (offset < type->size) {
            emit64_load_typed(mod, RAX, RCX, offset, type_uchar);
            emit64_store_typed(mod, RBP, displacement + offset, RAX,
                               type_uchar);
            ++offset;
        }
        return true;
    }
    if (!type_is_integer(type) && type->kind != TYPE_ENUM &&
        type->kind != TYPE_PTR && type->kind != TYPE_NULLPTR &&
        !gen64_is_floating(type)) {
        return false;
    }
    gen64_expr(mod, initializer);
    if (gen64_is_floating(type)) {
        gen64_convert_to_float_fenv(mod, initializer->type, type,
                                   initializer);
    } else if (type_is_integer(type) || type->kind == TYPE_ENUM) {
        emit64_normalize_atomic_value(mod, RAX, type);
    }
    emit64_store_typed(mod, RBP, displacement, RAX, type);
    return true;
}

static void add_func_call_ref64(const char* name, uint32_t call_offset) {
    FuncCallRef64* reference = rcc_alloc(sizeof(*reference));
    reference->function_name = name;
    reference->call_offset = call_offset;
    reference->next = func_call_refs64;
    func_call_refs64 = reference;
}

static void resolve_func_calls64(Module* mod) {
    FuncCallRef64* reference;
    for (reference = func_call_refs64; reference; reference = reference->next) {
        FuncDef64* definition;
        bool resolved = false;
        for (definition = func_defs64; definition; definition = definition->next) {
            if (strcmp(definition->name, reference->function_name) == 0) {
                int32_t relative = (int32_t)definition->offset -
                                   (int32_t)(reference->call_offset + 4u);
                mod->code.data[reference->call_offset] = (uint8_t)relative;
                mod->code.data[reference->call_offset + 1u] =
                    (uint8_t)(relative >> 8);
                mod->code.data[reference->call_offset + 2u] =
                    (uint8_t)(relative >> 16);
                mod->code.data[reference->call_offset + 3u] =
                    (uint8_t)(relative >> 24);
                resolved = true;
                break;
            }
        }
        if (!resolved) {
            module_add_relocation(mod, MODULE_SYMBOL_CODE,
                                  reference->call_offset, 0u,
                                  true, false, reference->function_name);
        }
    }
}

static const Type* gen64_bitfield_storage_type(const TypeField* field) {
    if (!field || !field->type) return type_uint;
    switch (field->type->size) {
        case 1: return type_uchar;
        case 2: return type_ushort;
        case 8: return type_ullong;
        default: return type_uint;
    }
}

static uint64_t gen64_bitfield_mask(const TypeField* field) {
    if (!field || field->bit_width >= 64u) return UINT64_MAX;
    return (UINT64_C(1) << field->bit_width) - 1u;
}

static unsigned gen64_bitfield_value_width(const TypeField* field) {
    unsigned width = field ? field->bit_width : 0u;
    if (field && field->type && field->type->size > 0 &&
        field->type->size <= 8 &&
        width > (unsigned)field->type->size * 8u) {
        width = (unsigned)field->type->size * 8u;
    }
    return width;
}

/* RAX contains the unsigned storage unit loaded from a bit-field address. */
static void emit64_bitfield_extract(Module* mod, const TypeField* field) {
    uint64_t mask = gen64_bitfield_mask(field);
    unsigned value_width = gen64_bitfield_value_width(field);
    if (field->bit_offset != 0u) {
        emit64_shr_reg_imm(mod, RAX, (uint8_t)field->bit_offset);
    }
    if (field->bit_width < 64u) {
        emit64_mov_reg_imm64(mod, RCX, mask);
        emit64_and_reg_reg(mod, RAX, RCX);
    }
    if (field->type && !field->type->is_unsigned && value_width < 64u) {
        uint8_t extension = (uint8_t)(64u - value_width);
        emit64_shl_reg_imm(mod, RAX, extension);
        emit64_sar_reg_imm(mod, RAX, extension);
    }
}

/* RAX contains the bit-field storage address; the result is the field value. */
static void gen64_bitfield_load(Module* mod, const TypeField* field) {
    const Type* storage_type = gen64_bitfield_storage_type(field);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_load_typed(mod, RAX, RCX, 0, storage_type);
    emit64_bitfield_extract(mod, field);
}

/* RDX contains the storage address and RCX contains the source value. */
static void emit64_bitfield_store(Module* mod, const TypeField* field) {
    const Type* storage_type = gen64_bitfield_storage_type(field);
    uint64_t field_mask = gen64_bitfield_mask(field);
    uint64_t shifted_mask = field_mask << field->bit_offset;
    unsigned value_width = gen64_bitfield_value_width(field);

    emit64_normalize_atomic_value(mod, RCX, field->type);
    emit64_mov_reg_imm64(mod, RAX, field_mask);
    emit64_and_reg_reg(mod, RCX, RAX);
    if (field->bit_offset != 0u) {
        emit64_shl_reg_imm(mod, RCX, (uint8_t)field->bit_offset);
    }
    emit64_push_reg(mod, RCX);
    emit64_load_typed(mod, RAX, RDX, 0, storage_type);
    emit64_mov_reg_imm64(mod, RCX, ~shifted_mask);
    emit64_and_reg_reg(mod, RAX, RCX);
    emit64_pop_reg(mod, RCX);
    emit64_or_reg_reg(mod, RAX, RCX);
    emit64_store_typed(mod, RDX, 0, RAX, storage_type);
    if (field->bit_offset != 0u) {
        emit64_shr_reg_imm(mod, RCX, (uint8_t)field->bit_offset);
    }
    emit64_mov_reg_reg(mod, RAX, RCX);
    if (field->type && !field->type->is_unsigned && value_width < 64u) {
        uint8_t extension = (uint8_t)(64u - value_width);
        emit64_shl_reg_imm(mod, RAX, extension);
        emit64_sar_reg_imm(mod, RAX, extension);
    }
}

static bool gen64_bitfield_initializer(Module* mod, const TypeField* field,
                                        Expr* initializer,
                                        int32_t displacement) {
    if (!field || !field->is_bitfield || !initializer) return false;
    gen64_expr(mod, initializer);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_mov_reg_reg(mod, RDX, RBP);
    emit64_add_reg_imm(mod, RDX, displacement);
    emit64_bitfield_store(mod, field);
    return true;
}

static void emit64_label(Module* mod, int label) {
    LabelDef64* def = rcc_alloc(sizeof(LabelDef64));
    def->label = label;
    def->offset = code_offset(mod);
    def->next = label_defs64;
    label_defs64 = def;
    module_add_symbol(mod, codegen64_label_symbol(label), def->offset, true,
                      MODULE_SYMBOL_CODE, false);
}

static void emit64_jmp_label(Module* mod, int label) {
    emit_byte(mod, 0xE9);
    LabelRef64* ref = rcc_alloc(sizeof(LabelRef64));
    ref->label = label;
    ref->offset = code_offset(mod);
    ref->next = label_refs64;
    label_refs64 = ref;
    emit_dword(mod, 0);
}

static void emit64_jcc_label(Module* mod, int cc, int label) {
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0x80 + cc);
    LabelRef64* ref = rcc_alloc(sizeof(LabelRef64));
    ref->label = label;
    ref->offset = code_offset(mod);
    ref->next = label_refs64;
    label_refs64 = ref;
    emit_dword(mod, 0);
}

static void resolve_labels64(Module* mod) {
    for (LabelRef64* ref = label_refs64; ref; ref = ref->next) {
        for (LabelDef64* def = label_defs64; def; def = def->next) {
            if (def->label == ref->label) {
                int32_t rel = def->offset - (ref->offset + 4);
                mod->code.data[ref->offset] = rel & 0xFF;
                mod->code.data[ref->offset + 1] = (rel >> 8) & 0xFF;
                mod->code.data[ref->offset + 2] = (rel >> 16) & 0xFF;
                mod->code.data[ref->offset + 3] = (rel >> 24) & 0xFF;
                break;
            }
        }
    }
}

static void codegen_release_resolution_lists64(void) {
    while (label_refs64) {
        LabelRef64* next = label_refs64->next;
        rcc_free(label_refs64);
        label_refs64 = next;
    }
    while (label_defs64) {
        LabelDef64* next = label_defs64->next;
        rcc_free(label_defs64);
        label_defs64 = next;
    }
    while (func_call_refs64) {
        FuncCallRef64* next = func_call_refs64->next;
        rcc_free(func_call_refs64);
        func_call_refs64 = next;
    }
    while (func_defs64) {
        FuncDef64* next = func_defs64->next;
        rcc_free(func_defs64);
        func_defs64 = next;
    }
}

/* ═══════════════════════════════════════
 * Expression Code Generation (64-bit)
 * ═══════════════════════════════════════ */

static void gen64_stmt(Module* mod, Stmt* stmt);
static void gen64_push_call_temporary_cleanup(
    Module* mod, Decl* temporary_owner, CxxCleanupPlan* plan);
static void gen64_push_conditional_field_receiver_cleanup(
    Module* mod, Expr* expression, int selector_offset,
    bool selector_value, bool exception_registered);
static void gen64_register_conditional_field_receiver_exception_cleanup(
    Module* mod, Expr* expression, bool* exception_registered);
static void gen64_push_explicit_destructor_cleanup(
    Module* mod, Decl* temporary_owner, CxxCleanupPlan* plan);
static Expr* active_conditional_field_receiver_call64 = NULL;
static bool active_conditional_field_receiver_exception_registered64;

static Expr* gen64_conditional_field_receiver_source(Expr* arm) {
    if (!arm) return NULL;
    if (arm->kind == EXPR_COMPOUND && arm->compound_copy_init &&
        arm->compound_init && !arm->compound_init->next) {
        return gen64_conditional_field_receiver_source(
            arm->compound_init->expr);
    }
    if (arm->kind == EXPR_CAST) {
        return gen64_conditional_field_receiver_source(arm->cast_expr);
    }
    if (arm->kind == EXPR_COMMA) {
        return gen64_conditional_field_receiver_source(arm->binary_rhs);
    }
    return arm->kind == EXPR_CALL && arm->cxx_temporary_owner &&
            arm->cxx_temporary_source && arm->cxx_temporary_cleanups &&
            arm->call_method && arm->call_method->kind == TYPE_METHOD_FIELD &&
            arm->call_method->field && arm->call_method->return_type &&
            arm->call_method->return_type->is_reference
        ? arm : NULL;
}

static void gen64_symbol_address(Module* mod, const char* symbol,
                                 uint32_t addend) {
    if (g_opts.pic || g_opts.pie) {
        const char* slot = module_get_got_entry(mod, symbol);
        uint32_t offset;
        emit_byte(mod, 0x48);
        emit_byte(mod, 0x8B); /* MOV RAX, [RIP+disp32] */
        emit_byte(mod, 0x05);
        offset = code_offset(mod);
        emit_dword(mod, 0u);
        module_add_got_relocation(mod, MODULE_SYMBOL_CODE, offset, slot);
        if (addend != 0u) {
            if (addend <= (uint32_t)INT32_MAX) {
                emit64_add_reg_imm(mod, RAX, (int32_t)addend);
            } else {
                emit64_mov_reg_imm64(mod, RCX, addend);
                emit64_add_reg_reg(mod, RAX, RCX);
            }
        }
        emit64_mov_reg_mem(mod, RAX, RAX, 0);
        return;
    }
    emit64_mov_reg_imm64(mod, RAX, 0u);
    module_add_relocation(mod, MODULE_SYMBOL_CODE,
                          code_offset(mod) - 8u, addend,
                          false, true, symbol);
    add_reloc(mod, MODULE_SYMBOL_CODE, code_offset(mod) - 8u,
              RIN_RELOC_ABS64);
}

static bool gen64_type_has_vtable_storage(Type* type) {
    CxxClass* cls = type ? type->cxx_class : NULL;
    if (!type) return false;
    if (type->cxx_vtable_size > 0 ||
        (cls && (cls->secondary_vtable_count > 0 ||
                 cls->virtual_base_count > 0))) {
        return true;
    }
    if (type->kind == TYPE_ARRAY) {
        return type->base && gen64_type_has_vtable_storage(type->base);
    }
    if (type->kind == TYPE_STRUCT && cls) {
        for (TypeField* field = type->fields; field; field = field->next) {
            if (field->cxx_declaring_class == cls && field->type &&
                gen64_type_has_vtable_storage(field->type)) {
                return true;
            }
        }
    }
    return false;
}

static void gen64_local_vtable_init(Module* mod, Type* type,
                                    int base_register,
                                    int32_t displacement) {
    CxxClass* cls;
    if (!mod || !type) return;
    if (!gen64_type_has_vtable_storage(type)) return;
    if (type->kind == TYPE_ARRAY) {
        if (!type->base || type->base->size <= 0 || type->array_len < 0 ||
            type->array_len > 4096) {
            rcc_error((SourceLoc){"<cxx-vtable>", 0, 0},
                      "array vtable initialization exceeds codegen limits");
            return;
        }
        for (int64_t index = 0; index < type->array_len; ++index) {
            int64_t element_displacement = (int64_t)displacement +
                index * (int64_t)type->base->size;
            if (element_displacement < INT32_MIN ||
                element_displacement > INT32_MAX) {
                rcc_error((SourceLoc){"<cxx-vtable>", 0, 0},
                          "array vtable pointer exceeds stack limits");
                return;
            }
            gen64_local_vtable_init(mod, type->base, base_register,
                                    (int32_t)element_displacement);
        }
        return;
    }
    if (type->cxx_vtable_size > 0 && type->cxx_vtable_symbol) {
        gen64_symbol_address(mod, type->cxx_vtable_symbol, 0u);
        emit64_mov_mem_reg(mod, base_register, displacement, RAX);
    }

    cls = type->cxx_class;
    if (!cls) return;
    if (cls->virtual_base_count > 0 &&
        cls->virtual_base_pointer_offset >= 0 &&
        cls->virtual_base_table_symbol) {
        int64_t pointer_displacement = (int64_t)displacement +
                                       cls->virtual_base_pointer_offset;
        if (pointer_displacement < INT32_MIN ||
            pointer_displacement > INT32_MAX) {
            rcc_error((SourceLoc){"<cxx-vbase>", 0, 0},
                      "virtual-base pointer exceeds stack limits");
        } else {
            gen64_symbol_address(mod, cls->virtual_base_table_symbol, 0u);
            emit64_mov_mem_reg(mod, base_register,
                               (int32_t)pointer_displacement,
                               RAX);
        }
    }
    if (!cls->base_offsets) {
        if (cls->base_count > 0) {
            rcc_error((SourceLoc){"<cxx-vtable>", 0, 0},
                      "class base layout is missing vtable offsets");
            return;
        }
        goto init_member_vtables64;
    }
    for (int index = 0; index < cls->base_count; ++index) {
        CxxClass* base = cls->bases[index].base;
        const char* base_vtable_symbol;
        int64_t base_displacement;
        if (!base || base->vtable_size <= 0 || !base->type ||
            !base->type->cxx_vtable_symbol ||
            (!cls->bases[index].is_virtual &&
             cls->base_offsets[index] <= 0)) {
            continue;
        }
        base_vtable_symbol = base->type->cxx_vtable_symbol;
        for (int secondary_index = 0;
             secondary_index < cls->secondary_vtable_count;
             ++secondary_index) {
            CxxSecondaryVtable* secondary =
                &cls->secondary_vtables[secondary_index];
            if (secondary->base_index == index && secondary->symbol) {
                base_vtable_symbol = secondary->symbol;
                break;
            }
        }
        base_displacement = (int64_t)displacement +
                            cls->base_offsets[index];
        if (base_displacement < INT32_MIN ||
            base_displacement > INT32_MAX) {
            rcc_error((SourceLoc){"<cxx-vtable>", 0, 0},
                      "secondary vtable pointer exceeds stack limits");
            continue;
        }
        gen64_symbol_address(mod, base_vtable_symbol, 0u);
        emit64_mov_mem_reg(mod, base_register,
                           (int32_t)base_displacement, RAX);
    }
    for (int virtual_index = 0;
         virtual_index < cls->virtual_base_count; ++virtual_index) {
        CxxVirtualBaseInfo* virtual_base = &cls->virtual_bases[virtual_index];
        const char* virtual_vtable_symbol = NULL;
        int64_t virtual_displacement;
        bool direct_virtual = false;
        if (!virtual_base->base || virtual_base->base->vtable_size <= 0 ||
            virtual_base->offset < 0) {
            continue;
        }
        for (int index = 0; index < cls->base_count; ++index) {
            if (cls->bases[index].is_virtual &&
                cls->bases[index].base == virtual_base->base &&
                cls->base_offsets &&
                cls->base_offsets[index] == virtual_base->offset) {
                direct_virtual = true;
                break;
            }
        }
        if (direct_virtual) continue;
        for (int secondary_index = 0;
             secondary_index < cls->secondary_vtable_count;
             ++secondary_index) {
            CxxSecondaryVtable* secondary =
                &cls->secondary_vtables[secondary_index];
            if (secondary->is_virtual_base &&
                secondary->virtual_base_index == virtual_index) {
                virtual_vtable_symbol = secondary->symbol;
                break;
            }
        }
        if (!virtual_vtable_symbol) {
            rcc_error((SourceLoc){"<cxx-vtable>", 0, 0},
                      "virtual base has no most-derived vtable");
            continue;
        }
        virtual_displacement = (int64_t)displacement + virtual_base->offset;
        if (virtual_displacement < INT32_MIN ||
            virtual_displacement > INT32_MAX) {
            rcc_error((SourceLoc){"<cxx-vtable>", 0, 0},
                      "virtual base vtable pointer exceeds stack limits");
            continue;
        }
        gen64_symbol_address(mod, virtual_vtable_symbol, 0u);
        emit64_mov_mem_reg(mod, base_register,
                           (int32_t)virtual_displacement, RAX);
    }
    for (int index = 0; index < cls->base_count; ++index) {
        CxxClass* base = cls->bases[index].base;
        const char* table_symbol;
        int64_t pointer_displacement;
        if (!base || base->virtual_base_count <= 0 ||
            base->virtual_base_pointer_offset < 0 ||
            cls->bases[index].is_virtual || cls->base_offsets[index] < 0) {
            continue;
        }
        table_symbol = codegen_cxx_vbase_variant_symbol(cls, false, index);
        if (!table_symbol) continue;
        pointer_displacement = (int64_t)displacement +
                               cls->base_offsets[index] +
                               base->virtual_base_pointer_offset;
        if (pointer_displacement < INT32_MIN ||
            pointer_displacement > INT32_MAX) {
            rcc_error((SourceLoc){"<cxx-vbase>", 0, 0},
                      "base virtual-base pointer exceeds stack limits");
            continue;
        }
        gen64_symbol_address(mod, table_symbol, 0u);
        emit64_mov_mem_reg(mod, base_register,
                           (int32_t)pointer_displacement, RAX);
    }
    for (int virtual_index = 0;
         virtual_index < cls->virtual_base_count; ++virtual_index) {
        CxxClass* base = cls->virtual_bases[virtual_index].base;
        const char* table_symbol;
        int64_t pointer_displacement;
        if (!base || base->virtual_base_count <= 0 ||
            base->virtual_base_pointer_offset < 0 ||
            cls->virtual_bases[virtual_index].offset < 0) {
            continue;
        }
        table_symbol = codegen_cxx_vbase_variant_symbol(
            cls, true, virtual_index);
        if (!table_symbol) continue;
        pointer_displacement = (int64_t)displacement +
                               cls->virtual_bases[virtual_index].offset +
                               base->virtual_base_pointer_offset;
        if (pointer_displacement < INT32_MIN ||
            pointer_displacement > INT32_MAX) {
            rcc_error((SourceLoc){"<cxx-vbase>", 0, 0},
                      "nested virtual-base pointer exceeds stack limits");
            continue;
        }
        gen64_symbol_address(mod, table_symbol, 0u);
        emit64_mov_mem_reg(mod, base_register,
                           (int32_t)pointer_displacement, RAX);
    }
init_member_vtables64:
    if (type->kind == TYPE_STRUCT) {
        for (TypeField* field = type->fields; field; field = field->next) {
            int64_t member_displacement;
            if (field->cxx_declaring_class != cls || !field->type ||
                !gen64_type_has_vtable_storage(field->type)) {
                continue;
            }
            if (field->offset < 0 || field->offset > type->size ||
                field->type->size > type->size - field->offset) {
                rcc_error((SourceLoc){"<cxx-vtable>", 0, 0},
                          "member vtable exceeds class layout");
                continue;
            }
            member_displacement = (int64_t)displacement + field->offset;
            if (member_displacement < INT32_MIN ||
                member_displacement > INT32_MAX) {
                rcc_error((SourceLoc){"<cxx-vtable>", 0, 0},
                          "member vtable pointer exceeds stack limits");
                continue;
            }
            gen64_local_vtable_init(mod, field->type, base_register,
                                    (int32_t)member_displacement);
        }
    }
}

static void gen64_tls_address(Module* mod, const char* symbol) {
    if (g_opts.dynamic_tls) {
        const char* index_symbol = module_get_tls_index_entry(mod, symbol);
        uint32_t call_offset;
        emit64_mov_reg_imm64(mod, RAX, 0u);
        module_add_relocation(mod, MODULE_SYMBOL_CODE,
                              code_offset(mod) - 8u, 0u, false, true,
                              index_symbol);
        add_reloc(mod, MODULE_SYMBOL_CODE, code_offset(mod) - 8u,
                  RIN_RELOC_ABS64);
        emit64_mov_reg_reg(mod, RDI, RAX);
        emit_byte(mod, 0xE8);
        call_offset = code_offset(mod);
        emit_dword(mod, 0u);
        add_func_call_ref64("__tls_get_addr", call_offset);
        return;
    }
    /* Variant II x86_64 TLS: FS:0 contains the thread pointer. */
    static const uint8_t load_thread_pointer[] = {
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00
    };
    emit_bytes(mod, load_thread_pointer, sizeof(load_thread_pointer));
    emit_byte(mod, 0x48);
    emit_byte(mod, 0x81);
    emit_byte(mod, 0xc0);  /* ADD RAX, imm32 (sign extended) */
    {
        uint32_t offset = code_offset(mod);
        emit_dword(mod, 0u);
        module_add_tls_relocation(mod, MODULE_SYMBOL_CODE, offset, symbol);
        add_reloc(mod, MODULE_SYMBOL_CODE, offset, RIN_RELOC_TLSOFF32S);
    }
}

static void gen64_decl_storage_address(
    Module* mod, const Decl* declaration) {
    if (declaration && declaration->var_is_thread_local) {
        gen64_tls_address(mod, decl_link_name(declaration));
    } else if (declaration) {
        gen64_symbol_address(mod, decl_link_name(declaration), 0u);
    }
}

static void gen64_reference_temporary_owner_address(
    Module* mod, Decl* owner) {
    if (!owner) return;
    if (owner->var_is_global || owner->var_is_thread_local) {
        gen64_decl_storage_address(mod, owner);
        return;
    }
    emit64_lea(mod, RAX, RBP, owner->var_offset);
}

static bool gen64_inline_method_address(Module* mod, Expr* expr);

static TypeField* gen64_cxx_dmi_member_field(
    Module* mod, const char* name) {
    Type* owner_type = mod && mod->cxx_dmi_owner_active
        ? mod->cxx_dmi_owner_type : NULL;
    CxxClass* owner = owner_type ? owner_type->cxx_class : NULL;
    TypeParam* direct_member = NULL;
    TypeField* match = NULL;
    if (!owner || !name) return NULL;
    for (TypeParam* member = owner->fields; member; member = member->next) {
        if (member->name && strcmp(member->name, name) == 0) {
            if (direct_member) return NULL;
            direct_member = member;
        }
    }
    if (direct_member && direct_member->is_static) return NULL;
    if (direct_member) {
        for (TypeField* field = owner_type->fields; field;
             field = field->next) {
            if (field->cxx_declaring_class == owner && field->name &&
                strcmp(field->name, name) == 0) {
                if (match) return NULL;
                match = field;
            }
        }
        if (match) return match;
    }
    for (TypeField* field = owner_type->fields; field; field = field->next) {
        if (!field->name || !field->cxx_declaring_class ||
            field->cxx_declaring_class == owner || field->from_virtual_base ||
            field->virtual_base_owner || strcmp(field->name, name) != 0) {
            continue;
        }
        if (match) return NULL;
        match = field;
    }
    return match;
}

/* Generate lvalue address in RAX */
static void gen64_lvalue(Module* mod, Expr* expr) {
    switch (expr->kind) {
        case EXPR_STRING_LIT:
            gen64_expr(mod, expr);
            break;
        case EXPR_CXX_THIS:
            if (mod->cxx_dmi_owner_active) {
                emit64_lea(mod, RAX, RBP, mod->cxx_dmi_owner_offset);
                break;
            }
            emit64_mov_reg_reg(mod, RAX, RCX);
            break;
        case EXPR_CXX_TYPEID:
            if (expr->cxx_typeid_dynamic) {
                gen64_cxx_typeid(mod, expr);
                break;
            }
            if (!expr->cxx_typeid_symbol) {
                rcc_error(expr->loc,
                          "typeid has no validated typeinfo identity");
                return;
            }
            codegen_emit_cxx_typeinfo_symbol(mod, expr->cxx_typeid_symbol);
            gen64_symbol_address(mod, expr->cxx_typeid_symbol, 0u);
            break;
        case EXPR_IDENT: {
            Decl* decl = expr->ident_decl;
            if (!decl && mod->cxx_dmi_owner_active && expr->ident_name) {
                TypeField* field = gen64_cxx_dmi_member_field(
                    mod, expr->ident_name);
                int64_t offset = field
                    ? (int64_t)mod->cxx_dmi_owner_offset + field->offset
                    : -1;
                if (field && field->type && field->offset >= 0 &&
                    field->offset <= mod->cxx_dmi_owner_type->size &&
                    field->type->size <=
                        mod->cxx_dmi_owner_type->size - field->offset &&
                    offset >= INT32_MIN && offset <= INT32_MAX) {
                    emit64_lea(mod, RAX, RBP, (int32_t)offset);
                    if (field->type->is_reference) {
                        emit64_mov_reg_mem(mod, RAX, RAX, 0);
                    }
                    return;
                }
            }
            if (!decl) {
                rcc_error(expr->loc,
                          "identifier has no semantic declaration in AMD64 code generation");
                return;
            }
            if (decl->kind == DECL_VAR &&
                decl->var_reference_temporary_guard &&
                (decl->var_is_thread_local || decl->var_is_static_local) &&
                !gen64_guarded_static_initializer(mod, decl)) {
                rcc_error(expr->loc,
                          "cannot initialize guarded static object '%s'",
                          decl->name);
            }
            if (decl->kind == DECL_VAR && decl->var_is_thread_local) {
                gen64_tls_address(mod, decl_link_name(decl));
                if (decl->type && decl->type->is_reference) {
                    emit64_mov_reg_mem(mod, RAX, RAX, 0);
                }
            } else if (decl->kind == DECL_FUNC) {
                gen64_symbol_address(mod, decl_link_name(decl), 0u);
            } else if (decl->var_is_vla) {
                emit64_mov_reg_mem(mod, RAX, RBP, decl->var_offset);
            } else if (decl->type && decl->type->is_reference) {
                if (decl->var_is_global) {
                    gen64_symbol_address(mod, decl_link_name(decl), 0u);
                    emit64_mov_reg_mem(mod, RAX, RAX, 0);
                } else {
                    emit64_mov_reg_mem(mod, RAX, RBP, decl->var_offset);
                }
            } else if (decl->kind == DECL_PARAM &&
                       decl->param_is_cxx_indirect) {
                emit64_mov_reg_mem(mod, RAX, RBP, decl->var_offset);
            } else if (decl->var_is_global) {
                gen64_symbol_address(mod, decl_link_name(decl), 0u);
            } else {
                emit64_lea(mod, RAX, RBP, decl->var_offset);
            }
            break;
        }

        case EXPR_DEREF:
            gen64_expr(mod, expr->unary_operand);
            break;

        case EXPR_CAST:
            if (expr->type && expr->type->is_reference &&
                (expr->cxx_cast_kind == CXX_CAST_NONE ||
                 expr->cxx_cast_kind == CXX_CAST_STATIC ||
                 expr->cxx_cast_kind == CXX_CAST_CONST ||
                 expr->cxx_cast_kind == CXX_CAST_DYNAMIC)) {
                gen64_lvalue(mod, expr->cast_expr);
                if (expr->cxx_cast_kind == CXX_CAST_DYNAMIC &&
                    expr->cxx_dynamic_cast_runtime) {
                    gen64_cxx_dynamic_cast_runtime(mod, expr);
                } else if (expr->cxx_cast_kind == CXX_CAST_STATIC &&
                           expr->cxx_virtual_base_adjustment) {
                    int end_label;
                    if (!expr->cxx_virtual_base_source_class ||
                        expr->cxx_virtual_base_pointer_offset < 0 ||
                        expr->cxx_virtual_base_index < 0 ||
                        expr->cxx_virtual_base_index >=
                            expr->cxx_virtual_base_source_class
                                ->virtual_base_count) {
                        rcc_error(expr->loc,
                                  "virtual-base reference cast has incomplete vbtable metadata");
                        return;
                    }
                    end_label = new_label64();
                    emit64_test_reg_reg(mod, RAX, RAX);
                    emit64_jcc_label(mod, CC64_E, end_label);
                    emit64_mov_reg_mem(
                        mod, RDX, RAX,
                        expr->cxx_virtual_base_pointer_offset);
                    emit64_mov_reg_mem(
                        mod, RCX, RDX,
                        expr->cxx_virtual_base_index * 8);
                    emit64_add_reg_reg(mod, RAX, RCX);
                    if (expr->cxx_virtual_base_nested_adjustment != 0) {
                        emit64_add_reg_imm(
                            mod, RAX,
                            expr->cxx_virtual_base_nested_adjustment);
                    }
                    emit64_label(mod, end_label);
                } else if ((expr->cxx_cast_kind == CXX_CAST_STATIC ||
                            expr->cxx_cast_kind == CXX_CAST_DYNAMIC) &&
                    expr->cxx_pointer_adjustment_valid &&
                    expr->cxx_pointer_adjustment != 0) {
                    emit64_add_reg_imm(mod, RAX,
                                       expr->cxx_pointer_adjustment);
                }
            } else if (rcc_parser_is_cxx_mode() && expr->type &&
                       expr->type->kind == TYPE_STRUCT &&
                       expr->type->cxx_class && expr->cast_expr &&
                       expr->cast_expr->type &&
                       expr->cast_expr->type->kind == TYPE_STRUCT &&
                       expr->cast_expr->type->cxx_class &&
                       expr->cast_expr->type->cxx_class !=
                           expr->type->cxx_class) {
                gen64_lvalue(mod, expr->cast_expr);
                gen64_cxx_reference_adjustment(mod, expr);
            } else {
                rcc_error(expr->loc, "not an lvalue");
            }
            break;

        case EXPR_INDEX:
            if (expr->index_base &&
                ((expr->index_base->type &&
                  expr->index_base->type->kind == TYPE_ARRAY) ||
                 (expr->index_base->kind == EXPR_IDENT &&
                  expr->index_base->ident_decl &&
                  expr->index_base->ident_decl->type &&
                  expr->index_base->ident_decl->type->kind == TYPE_ARRAY))) {
                gen64_lvalue(mod, expr->index_base);
            } else {
                gen64_expr(mod, expr->index_base);
            }
            emit64_push_reg(mod, RAX);
            gen64_expr(mod, expr->index_expr);
            if (gen64_type_has_vla(expr->type)) {
                emit64_push_reg(mod, RAX);
                gen64_vla_extent_for_expr(mod, expr->type,
                                          expr->index_base);
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_pop_reg(mod, RAX);
                emit64_imul_reg_reg(mod, RAX, RCX);
            } else if (expr->type && expr->type->size > 1) {
                emit64_mov_reg_imm32(mod, RCX, expr->type->size);
                emit64_imul_reg_reg(mod, RAX, RCX);
            }
            emit64_pop_reg(mod, RCX);
            emit64_add_reg_reg(mod, RAX, RCX);
            break;

        case EXPR_MEMBER:
        case EXPR_PTR_MEMBER:
            if (expr->kind == EXPR_PTR_MEMBER &&
                mod->cxx_dmi_owner_active &&
                mod->cxx_dmi_owner_type && expr->member_base &&
                expr->member_base->kind == EXPR_IDENT &&
                expr->member_base->ident_name &&
                strcmp(expr->member_base->ident_name, "this") == 0 &&
                expr->member_field && expr->member_field->type &&
                !expr->member_field->from_virtual_base &&
                !expr->member_field->virtual_base_owner &&
                expr->member_field->offset >= 0 &&
                expr->member_field->offset <=
                    mod->cxx_dmi_owner_type->size &&
                expr->member_field->type->size <=
                    mod->cxx_dmi_owner_type->size -
                        expr->member_field->offset) {
                int64_t offset = (int64_t)mod->cxx_dmi_owner_offset +
                    expr->member_field->offset;
                if (offset >= INT32_MIN && offset <= INT32_MAX) {
                    emit64_lea(mod, RAX, RBP, (int32_t)offset);
                    if (expr->member_field->type->is_reference) {
                        emit64_mov_reg_mem(mod, RAX, RAX, 0);
                    }
                    break;
                }
            }
            if (expr->kind == EXPR_PTR_MEMBER) {
                gen64_expr(mod, expr->member_base);
            } else {
                gen64_lvalue(mod, expr->member_base);
            }
            if (expr->cxx_virtual_base_member_access) {
                int end_label;
                if (!expr->cxx_virtual_base_source_class ||
                    expr->cxx_virtual_base_pointer_offset < 0 ||
                    expr->cxx_virtual_base_index < 0 ||
                    expr->cxx_virtual_base_index >=
                        expr->cxx_virtual_base_source_class
                            ->virtual_base_count) {
                    rcc_error(expr->loc,
                              "virtual-base member has incomplete vbtable metadata");
                    return;
                }
                end_label = new_label64();
                emit64_test_reg_reg(mod, RAX, RAX);
                emit64_jcc_label(mod, CC64_E, end_label);
                emit64_mov_reg_mem(mod, RDX, RAX,
                                   expr->cxx_virtual_base_pointer_offset);
                emit64_mov_reg_mem(mod, RCX, RDX,
                                   expr->cxx_virtual_base_index * 8);
                emit64_add_reg_reg(mod, RAX, RCX);
                if (expr->cxx_virtual_base_nested_adjustment != 0) {
                    emit64_add_reg_imm(
                        mod, RAX,
                        expr->cxx_virtual_base_nested_adjustment);
                }
                emit64_label(mod, end_label);
            } else if (expr->member_field &&
                       expr->member_field->offset > 0) {
                emit64_add_reg_imm(mod, RAX, expr->member_field->offset);
            }
            /* Reference data members store an address in the object, but
             * member access denotes the referred-to object.  Lvalue users
             * (including assignment and address-of) need that address, not
             * the slot that contains it. */
            if (expr->member_field && expr->member_field->type &&
                expr->member_field->type->is_reference) {
                emit64_mov_reg_mem(mod, RAX, RAX, 0);
            }
            break;

        case EXPR_CXX_MEMBER_PTR_DOT:
        case EXPR_CXX_MEMBER_PTR_ARROW:
            if (expr->kind == EXPR_CXX_MEMBER_PTR_ARROW) {
                gen64_expr(mod, expr->binary_lhs);
            } else {
                gen64_lvalue(mod, expr->binary_lhs);
            }
            if (expr->cxx_virtual_base_member_access) {
                if (!expr->cxx_virtual_base_source_class ||
                    expr->cxx_virtual_base_pointer_offset < 0 ||
                    expr->cxx_virtual_base_index < 0 ||
                    expr->cxx_virtual_base_index >=
                        expr->cxx_virtual_base_source_class
                            ->virtual_base_count) {
                    rcc_error(expr->loc,
                              "member-pointer virtual-base path has incomplete vbtable metadata");
                    return;
                }
                emit64_mov_reg_mem(
                    mod, RDX, RAX,
                    expr->cxx_virtual_base_pointer_offset);
                emit64_mov_reg_mem(
                    mod, RCX, RDX,
                    expr->cxx_virtual_base_index * 8);
                emit64_add_reg_reg(mod, RAX, RCX);
                if (expr->cxx_virtual_base_nested_adjustment != 0) {
                    emit64_add_reg_imm(
                        mod, RAX,
                        expr->cxx_virtual_base_nested_adjustment);
                }
            }
            if (expr->cxx_pointer_adjustment_valid &&
                expr->cxx_pointer_adjustment != 0) {
                emit64_add_reg_imm(mod, RAX,
                                   expr->cxx_pointer_adjustment);
            }
            emit64_push_reg(mod, RAX);
            gen64_expr(mod, expr->binary_rhs);
            emit64_pop_reg(mod, RCX);
            emit64_add_reg_reg(mod, RAX, RCX);
            break;

        case EXPR_COMPOUND:
            if (!expr->compound_type || expr->compound_offset >= 0) {
                rcc_error(expr->loc,
                          "compound literal has no automatic storage slot");
                return;
            }
            if (expr->compound_type->kind == TYPE_ARRAY ||
                expr->compound_type->kind == TYPE_STRUCT ||
                expr->compound_type->kind == TYPE_UNION ||
                expr->compound_type->kind == TYPE_VECTOR) {
                gen64_zero_local_storage(mod, expr->compound_offset,
                                         (size_t)expr->compound_type->size);
            }
            if (!gen64_local_initializer(mod, expr->compound_type, expr,
                                         expr->compound_offset)) {
                rcc_error(expr->loc,
                          "unsupported compound literal initializer");
            }
            gen64_local_vtable_init(mod, expr->compound_type, RBP,
                                    expr->compound_offset);
            emit64_lea(mod, RAX, RBP, expr->compound_offset);
            break;

        case EXPR_CALL:
            if (expr->call_method && expr->call_method->return_type &&
                expr->call_method->return_type->is_reference &&
                gen64_inline_method_address(mod, expr)) {
                if (expr == active_conditional_field_receiver_call64 &&
                    expr->cxx_temporary_owner &&
                    expr->cxx_temporary_cleanups) {
                    gen64_register_conditional_field_receiver_exception_cleanup(
                        mod, expr,
                        &active_conditional_field_receiver_exception_registered64);
                }
                break;
            }
            if (expr->type && expr->type->kind == TYPE_PTR &&
                expr->type->is_reference) {
                /* Ordinary reference-returning calls already return the
                 * referred object's address in the pointer ABI. */
                gen64_expr(mod, expr);
                break;
            }
            if (!expr->type || !gen64_is_aggregate(expr->type) ||
                expr->call_result_offset >= 0) {
                rcc_error(expr->loc,
                          "aggregate call has no automatic result slot");
                return;
            }
            gen64_expr(mod, expr);
            emit64_lea(mod, RAX, RBP, expr->call_result_offset);
            break;

        case EXPR_VA_ARG:
            if (!gen64_is_aggregate(expr ? expr->va_arg_type : NULL)) {
                rcc_error(expr->loc,
                          "va_arg aggregate address requested for scalar");
                return;
            } else {
                gen64_expr(mod, expr);
            }
            break;

        case EXPR_COND:
        case EXPR_COMMA: {
            Expr* then_expr = expr->kind == EXPR_COND
                ? expr->cond_then : expr->binary_rhs;
            Expr* else_expr = expr->kind == EXPR_COND
                ? expr->cond_else : NULL;
            int else_label = expr->kind == EXPR_COND ? new_label64() : -1;
            int end_label = expr->kind == EXPR_COND ? new_label64() : -1;
            bool glvalue_result =
                (expr->kind == EXPR_COND || expr->kind == EXPR_COMMA) &&
                (gen64_expr_is_lvalue(expr) || gen64_expr_is_xvalue(expr));
            bool aggregate_result = gen64_is_aggregate(expr->type);
            Expr* previous_receiver_call =
                active_conditional_field_receiver_call64;
            bool previous_receiver_exception_registered =
                active_conditional_field_receiver_exception_registered64;
            bool then_receiver_exception_registered = false;
            bool else_receiver_exception_registered = false;
            bool has_receiver_cleanup_selector =
                expr->kind == EXPR_COND &&
                expr->cxx_conditional_cleanup_selector_offset < 0;
            Expr* then_receiver_call = has_receiver_cleanup_selector
                ? gen64_conditional_field_receiver_source(then_expr) : NULL;
            Expr* else_receiver_call = has_receiver_cleanup_selector
                ? gen64_conditional_field_receiver_source(else_expr) : NULL;
            if ((!glvalue_result && !aggregate_result) ||
                (!glvalue_result && expr->aggregate_offset >= 0) ||
                !then_expr ||
                (expr->kind == EXPR_COND && !else_expr)) {
                rcc_error(expr->loc, "aggregate expression has no automatic result slot");
                return;
            }
            if (expr->kind == EXPR_COND) {
                gen64_truth_expression(mod, expr->cond_test);
                emit64_test_reg_reg(mod, RAX, RAX);
                if (has_receiver_cleanup_selector) {
                    emit64_setcc(mod, CC64_NE, RAX);
                    emit64_store_typed(
                        mod, RBP,
                        expr->cxx_conditional_cleanup_selector_offset,
                        RAX, type_uchar);
                    emit64_test_reg_reg(mod, RAX, RAX);
                }
                emit64_jcc_label(mod, CC64_E, else_label);
            } else {
                gen64_expr(mod, expr->binary_lhs);
            }
            active_conditional_field_receiver_call64 = then_receiver_call;
            active_conditional_field_receiver_exception_registered64 = false;
            if (glvalue_result) {
                gen64_lvalue(mod, then_expr);
            } else {
                gen64_materialize_aggregate(mod, expr, then_expr);
            }
            then_receiver_exception_registered =
                active_conditional_field_receiver_exception_registered64;
            active_conditional_field_receiver_call64 =
                previous_receiver_call;
            active_conditional_field_receiver_exception_registered64 =
                previous_receiver_exception_registered;
            if (expr->kind == EXPR_COND) {
                emit64_jmp_label(mod, end_label);
                emit64_label(mod, else_label);
                active_conditional_field_receiver_call64 =
                    else_receiver_call;
                active_conditional_field_receiver_exception_registered64 =
                    false;
                if (glvalue_result) {
                    gen64_lvalue(mod, else_expr);
                } else {
                    gen64_materialize_aggregate(mod, expr, else_expr);
                }
                else_receiver_exception_registered =
                    active_conditional_field_receiver_exception_registered64;
                active_conditional_field_receiver_call64 =
                    previous_receiver_call;
                active_conditional_field_receiver_exception_registered64 =
                    previous_receiver_exception_registered;
                emit64_label(mod, end_label);
                if (then_receiver_call) {
                    gen64_push_conditional_field_receiver_cleanup(
                        mod, then_receiver_call,
                        expr->cxx_conditional_cleanup_selector_offset,
                        true, then_receiver_exception_registered);
                }
                if (else_receiver_call) {
                    gen64_push_conditional_field_receiver_cleanup(
                        mod, else_receiver_call,
                        expr->cxx_conditional_cleanup_selector_offset,
                        false, else_receiver_exception_registered);
                }
            }
            if (!glvalue_result) {
                emit64_lea(mod, RAX, RBP, expr->aggregate_offset);
            }
            break;
        }

        case EXPR_ASSIGN:
            if (expr->type && gen64_is_aggregate(expr->type)) {
                gen64_expr(mod, expr);
            } else {
                rcc_error(expr->loc, "assignment expression is not an lvalue");
            }
            break;

        default:
            rcc_error(expr->loc, "not an lvalue");
            break;
    }
}

static bool gen64_inline_method_address(Module* mod, Expr* expr) {
    TypeMethod* method = expr ? expr->call_method : NULL;
    Expr* member = expr ? expr->call_func : NULL;
    if (!method || !member || !method->field) return false;
    if (member->kind == EXPR_PTR_MEMBER) {
        gen64_expr(mod, member->member_base);
    } else {
        gen64_lvalue(mod, member->member_base);
    }
    if (method->field->offset > 0) {
        emit64_add_reg_imm(mod, RAX, method->field->offset);
    }
    return true;
}

static void emit64_compare_constant(Module* mod, int reg, int64_t value) {
    if ((uint64_t)value == (uint64_t)(int64_t)(int32_t)value) {
        emit64_cmp_reg_imm(mod, reg, (int32_t)value);
    } else {
        emit64_mov_reg_imm64(mod, RCX, (uint64_t)value);
        emit64_cmp_reg_reg(mod, reg, RCX);
    }
}

static bool gen64_inline_close_call(Module* mod, Expr* expr) {
    CxxCloseCall* lowering = expr ? expr->cxx_close_call : NULL;
    TypeMethod* method = expr ? expr->call_method : NULL;
    int done_label;
    if (!lowering || !method || method->kind != TYPE_METHOD_FIELD_CLOSE ||
        !lowering->object || !lowering->handle || !lowering->cleanup ||
        !method->field || !method->result_field ||
        expr->call_result_offset >= 0) {
        return false;
    }

    done_label = new_label64();
    gen64_zero_local_storage(mod, expr->call_result_offset,
                             (size_t)expr->type->size);
    gen64_expr(mod, lowering->handle);
    if (expr->cxx_temporary_cleanups) {
        emit64_sub_reg_imm(mod, RSP, 16);
        emit64_mov_mem_reg(mod, RSP, 0, RAX);
        gen64_push_call_temporary_cleanup(
            mod, NULL, expr->cxx_temporary_cleanups);
        emit64_mov_reg_mem(mod, RAX, RSP, 0);
        emit64_add_reg_imm(mod, RSP, 16);
    }
    emit64_compare_constant(mod, RAX, method->constant);
    emit64_jcc_label(mod, CC64_E, done_label);

    gen64_expr(mod, lowering->cleanup);
    emit64_store_typed(
        mod, RBP,
        expr->call_result_offset + method->result_field->offset,
        RAX, method->result_field->type);
    emit64_compare_constant(mod, RAX, method->success_constant);
    emit64_jcc_label(mod, CC64_NE, done_label);

    gen64_lvalue(mod, lowering->object);
    if (method->field->offset > 0) {
        emit64_add_reg_imm(mod, RAX, method->field->offset);
    }
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_mov_reg_imm64(mod, RAX, (uint64_t)method->constant);
    emit64_store_typed(mod, RCX, 0, RAX, method->field->type);
    emit64_label(mod, done_label);
    return true;
}

static bool gen64_inline_method_call(Module* mod, Expr* expr) {
    TypeMethod* method = expr ? expr->call_method : NULL;
    if (method && method->kind == TYPE_METHOD_FIELD_CLOSE) {
        return gen64_inline_close_call(mod, expr);
    }
    if (!method || !gen64_inline_method_address(mod, expr)) return false;
    if (expr->cxx_temporary_cleanups) {
        emit64_sub_reg_imm(mod, RSP, 16);
        emit64_mov_mem_reg(mod, RSP, 0, RAX);
        gen64_push_call_temporary_cleanup(
            mod, NULL, expr->cxx_temporary_cleanups);
        emit64_mov_reg_mem(mod, RAX, RSP, 0);
        emit64_add_reg_imm(mod, RSP, 16);
    }
    if (expr->type &&
        (expr->type->kind == TYPE_STRUCT ||
         expr->type->kind == TYPE_UNION ||
         expr->type->kind == TYPE_ARRAY)) {
        return true;
    }
    if (method->kind == TYPE_METHOD_FIELD_RELEASE) {
        emit64_mov_reg_reg(mod, RCX, RAX);
        emit64_load_typed(mod, RAX, RCX, 0, method->field->type);
        emit64_push_reg(mod, RAX);
        emit64_mov_reg_imm64(mod, RAX, (uint64_t)method->constant);
        emit64_store_typed(mod, RCX, 0, RAX, method->field->type);
        emit64_pop_reg(mod, RAX);
        return true;
    }
    emit64_load_typed(mod, RAX, RAX, 0, method->field->type);
    if (method->kind == TYPE_METHOD_FIELD_EQ_CONSTANT ||
        method->kind == TYPE_METHOD_FIELD_NE_CONSTANT) {
        uint64_t constant = (uint64_t)method->constant;
        if (constant == (uint64_t)(int64_t)(int32_t)constant) {
            emit64_cmp_reg_imm(mod, RAX, (int32_t)constant);
        } else {
            emit64_mov_reg_imm64(mod, RCX, constant);
            emit64_cmp_reg_reg(mod, RAX, RCX);
        }
        emit64_setcc(mod,
                     method->kind == TYPE_METHOD_FIELD_EQ_CONSTANT
                         ? CC64_E : CC64_NE,
                     RAX);
        emit64_movzx_r64_r8(mod, RAX, RAX);
    }
    return true;
}

static bool gen64_cxx_move_assignment(Module* mod, Expr* expr) {
    CxxMoveAssignment* lowering = expr ? expr->cxx_move_assignment : NULL;
    TypeMethod* release;
    TypeField* field;
    int done_label;
    if (!lowering || !lowering->source || !lowering->cleanup ||
        !lowering->release || !lowering->release->call_method) {
        return false;
    }
    release = lowering->release->call_method;
    field = release->field;
    if (!field) return false;

    done_label = new_label64();
    gen64_lvalue(mod, expr->binary_lhs);
    emit64_push_reg(mod, RAX);
    gen64_lvalue(mod, lowering->source);
    emit64_pop_reg(mod, RCX);
    emit64_cmp_reg_reg(mod, RAX, RCX);
    emit64_jcc_label(mod, CC64_E, done_label);

    gen64_expr(mod, lowering->cleanup);
    gen64_expr(mod, lowering->release);
    emit64_push_reg(mod, RAX);
    gen64_lvalue(mod, expr->binary_lhs);
    if (field->offset > 0) {
        emit64_add_reg_imm(mod, RAX, field->offset);
    }
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_pop_reg(mod, RAX);
    emit64_store_typed(mod, RCX, 0, RAX, field->type);
    emit64_label(mod, done_label);
    gen64_lvalue(mod, expr->binary_lhs);
    return true;
}

/* Allocate a non-trivial array with a target-width element-count cookie.
 * The returned pointer addresses the first element and the cookie address is
 * retained for the matching delete[] operation. */
static const char* gen64_cxx_array_allocation_name(const Expr* expr) {
    const Decl* allocation = expr && expr->call_func &&
            expr->call_func->kind == EXPR_IDENT
        ? expr->call_func->ident_decl : NULL;
    return allocation && allocation->kind == DECL_FUNC &&
            allocation->link_name
        ? decl_link_name((Decl*)allocation) : "rin_malloc";
}

static const char* gen64_cxx_array_deallocation_name(const Expr* expr) {
    return expr && expr->call_new_deallocation_function &&
            expr->call_new_deallocation_function->link_name
        ? decl_link_name(expr->call_new_deallocation_function) : "rin_free";
}

static const char* gen64_cxx_array_element_destructor_name(
    const Expr* expr) {
    Type* object_type = expr ? expr->call_new_type : NULL;
    Decl* destructor = object_type && object_type->cxx_class &&
            object_type->cxx_class->destructor_method
        ? object_type->cxx_class->destructor_method->decl : NULL;
    return destructor && destructor->link_name
        ? decl_link_name(destructor) : NULL;
}

static void gen64_cxx_change_current_cleanup_pointer(
    Module* mod, const char* callback_name, int object_reg,
    bool unregister) {
    emit64_push_reg(mod, RAX);
    emit64_push_reg(mod, RCX);
    emit64_push_reg(mod, RDX);
    emit64_mov_reg_reg(mod, RSI, object_reg);
    gen64_symbol_address(mod, callback_name, 0u);
    emit64_mov_reg_reg(mod, RDI, RAX);
    emit_byte(mod, 0xE8);
    {
        uint32_t call_offset = code_offset(mod);
        emit_dword(mod, 0u);
        add_func_call_ref64(
            unregister
                ? "rin_cpp_exception_unregister_current_cleanup"
                : "rin_cpp_exception_register_current_cleanup",
            call_offset);
    }
    emit64_pop_reg(mod, RDX);
    emit64_pop_reg(mod, RCX);
    emit64_pop_reg(mod, RAX);
}

static size_t gen64_cxx_array_placement_cleanup_argument_count(
    const CxxArrayPlacementCleanupThunk* thunk) {
    const TypeParam* parameter = thunk && thunk->deallocation_function &&
            thunk->deallocation_function->type &&
            thunk->deallocation_function->type->kind == TYPE_FUNC
        ? thunk->deallocation_function->type->params : NULL;
    size_t count = 0u;
    if (parameter) parameter = parameter->next;
    while (parameter) {
        ++count;
        parameter = parameter->next;
    }
    return count;
}

static Type* gen64_cxx_call_function_type(const Expr* expression) {
    Type* function_type = expression && expression->call_abi_function_type
        ? expression->call_abi_function_type
        : expression && expression->call_func
            ? expression->call_func->type : NULL;
    if (function_type && function_type->kind == TYPE_PTR) {
        function_type = function_type->base;
    }
    return function_type && function_type->kind == TYPE_FUNC
        ? function_type : NULL;
}

static Type* gen64_cxx_next_placement_parameter_type(
    TypeParam** parameter, const Expr* argument) {
    Type* type = *parameter ? (*parameter)->type
                            : gen64_default_argument_type(
                                  argument ? argument->type : NULL);
    if (*parameter) *parameter = (*parameter)->next;
    return type;
}

static void gen64_cxx_alloc_array_cookie(
    Module* mod, Expr* expr,
    const CxxArrayPlacementCleanupThunk* cleanup_thunk,
    bool has_array_cookie) {
    Type* object_type = expr ? expr->call_new_type : NULL;
    const ExprList* placement_argument = expr && expr->call_args
        ? expr->call_args->next : NULL;
    static const int argument_registers[] = {RDI, RSI, RDX, RCX, R8, R9};
    int done;
    if (!object_type || object_type->size <= 0 || !expr ||
        (has_array_cookie && !expr->call_new_count)) {
        rcc_fatal("validated C++ array allocation has incomplete metadata");
    }
    size_t cleanup_argument_count =
        gen64_cxx_array_placement_cleanup_argument_count(cleanup_thunk);
    size_t cleanup_record_size = cleanup_thunk
        ? gen64_cxx_array_placement_cleanup_record_size64(cleanup_thunk) : 0u;
    if (cleanup_thunk &&
        (cleanup_record_size == 0u || cleanup_argument_count == 0u ||
         cleanup_argument_count > (size_t)(INT_MAX / 8) - 1u)) {
        rcc_fatal("C++ placement delete has invalid cleanup parameters");
    }
    if (cleanup_thunk) {
        size_t source_argument_count = 0u;
        for (const ExprList* argument = placement_argument; argument;
             argument = argument->next) {
            ++source_argument_count;
        }
        if (source_argument_count != cleanup_argument_count) {
            rcc_fatal("C++ placement delete does not match allocation arguments");
        }
        emit64_sub_reg_imm(mod, RSP, (uint32_t)cleanup_record_size);
    }
    if (has_array_cookie) {
        gen64_expr(mod, expr->call_new_count);
    } else {
        emit64_mov_reg_imm32(mod, RAX, (uint32_t)object_type->size);
    }
    if (placement_argument) {
        const ExprList* argument;
        size_t placement_count = 0u;
        size_t stack_bytes = 0u;
        size_t outgoing_bytes;
        size_t local_bytes = 16u;
        size_t frame_bytes;
        size_t local_base;
        size_t record_field_offset = 8u;
        size_t gp_cursor = 1u;
        size_t fp_cursor = 0u;
        Type* function_type = gen64_cxx_call_function_type(expr);
        TypeParam* parameter = function_type ? function_type->params : NULL;
        for (argument = placement_argument; argument;
             argument = argument->next) {
            if (placement_count == SIZE_MAX) {
                rcc_error(expr->loc,
                          "C++ placement allocation has too many arguments");
                return;
            }
            ++placement_count;
        }
        if (placement_count == 0u ||
            placement_count > SIZE_MAX / sizeof(Gen64PlacementCallArg64)) {
            rcc_error(expr->loc,
                      "C++ placement allocation has invalid argument count");
            return;
        }
        Gen64PlacementCallArg64* call_arguments = rcc_alloc(
            placement_count * sizeof(*call_arguments));
        if (!call_arguments) {
            rcc_error(expr->loc,
                      "C++ placement allocation argument layout is unavailable");
            return;
        }
        if (parameter) parameter = parameter->next; /* allocation size */
        size_t index = 0u;
        for (argument = placement_argument; argument;
             argument = argument->next, ++index) {
            Type* parameter_type =
                gen64_cxx_next_placement_parameter_type(
                    &parameter, argument->expr);
            size_t slot_alignment = parameter_type &&
                    parameter_type->align > 8
                ? (size_t)parameter_type->align : 8u;
            size_t remainder;
            call_arguments[index].argument = argument;
            call_arguments[index].type = parameter_type;
            gen64_layout_placement_call_argument(
                parameter_type, &call_arguments[index].abi,
                &gp_cursor, &fp_cursor);
            if (slot_alignment > RCC_MAX_SUPPORTED_ALIGNMENT ||
                (slot_alignment & (slot_alignment - 1u)) != 0u) {
                rcc_free(call_arguments);
                rcc_error(expr->loc,
                          "C++ placement allocation argument alignment is unsupported");
                return;
            }
            remainder = local_bytes & (slot_alignment - 1u);
            if (remainder != 0u) local_bytes += slot_alignment - remainder;
            if (local_bytes > (size_t)INT_MAX -
                    (size_t)call_arguments[index].abi.storage) {
                rcc_free(call_arguments);
                rcc_error(expr->loc,
                          "C++ placement allocation argument area is too large");
                return;
            }
            call_arguments[index].abi.temp_offset = (int)local_bytes;
            local_bytes += (size_t)call_arguments[index].abi.storage;
            if (cleanup_thunk) {
                remainder = record_field_offset & (slot_alignment - 1u);
                if (remainder != 0u) {
                    size_t padding = slot_alignment - remainder;
                    if (record_field_offset > (size_t)INT_MAX - padding) {
                        rcc_free(call_arguments);
                        rcc_error(expr->loc,
                                  "C++ placement cleanup record is too large");
                        return;
                    }
                    record_field_offset += padding;
                }
                call_arguments[index].record_offset = record_field_offset;
                if ((size_t)call_arguments[index].abi.storage >
                    (size_t)INT_MAX - record_field_offset) {
                    rcc_free(call_arguments);
                    rcc_error(expr->loc,
                              "C++ placement cleanup record is too large");
                    return;
                }
                record_field_offset +=
                    (size_t)call_arguments[index].abi.storage;
            }
            if (call_arguments[index].abi.memory) {
                size_t stack_alignment = parameter_type &&
                        parameter_type->align > 8
                    ? (size_t)parameter_type->align : 8u;
                remainder = stack_bytes & (stack_alignment - 1u);
                if (remainder != 0u) {
                    stack_bytes += stack_alignment - remainder;
                }
                if (stack_bytes > (size_t)INT_MAX -
                        (size_t)call_arguments[index].abi.storage) {
                    rcc_free(call_arguments);
                    rcc_error(expr->loc,
                              "C++ placement allocation stack area is too large");
                    return;
                }
                call_arguments[index].abi.stack_offset = (int)stack_bytes;
                stack_bytes += (size_t)call_arguments[index].abi.storage;
            }
        }
        if (function_type && parameter) {
            rcc_free(call_arguments);
            rcc_error(expr->loc,
                      "C++ placement allocation arguments do not match its signature");
            return;
        }
        outgoing_bytes = (stack_bytes + 15u) & ~(size_t)15u;
        if (outgoing_bytes > (size_t)INT_MAX - local_bytes - 15u) {
            rcc_free(call_arguments);
            rcc_error(expr->loc,
                      "C++ placement allocation frame is too large");
            return;
        }
        frame_bytes = (outgoing_bytes + local_bytes + 15u) & ~(size_t)15u;
        local_base = outgoing_bytes;
        emit64_sub_reg_imm(mod, RSP, (uint32_t)frame_bytes);
        if (has_array_cookie) {
            emit64_mov_mem_reg(mod, RSP, (int)local_base, RAX);
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_mov_reg_imm32(mod, RAX, (uint32_t)object_type->size);
            emit64_imul_reg_reg(mod, RAX, RCX);
            emit64_add_reg_imm(mod, RAX, 8);
        }
        emit64_mov_mem_reg(mod, RSP, (int)(local_base + 8u), RAX);
        for (index = 0u; index < placement_count; ++index) {
            Type* parameter_type = call_arguments[index].type;
            Expr* argument_expr = call_arguments[index].argument->expr;
            int temp_offset = (int)local_base +
                call_arguments[index].abi.temp_offset;
            if (call_arguments[index].abi.is_aggregate) {
                for (int byte_offset = 0;
                     byte_offset < call_arguments[index].abi.storage;
                     byte_offset += 8) {
                    emit64_mov_reg_imm32(mod, RAX, 0u);
                    emit64_mov_mem_reg(mod, RSP, temp_offset + byte_offset,
                                       RAX);
                }
                gen64_expr(mod, argument_expr);
                emit64_mov_reg_reg(mod, R11, RAX);
                gen64_copy_memory(
                    mod, RSP, temp_offset, R11, 0,
                    parameter_type->size);
            } else if (parameter_type && parameter_type->is_reference) {
                gen64_lvalue(mod, argument_expr);
                gen64_cxx_reference_adjustment(mod, argument_expr);
                emit64_mov_mem_reg(mod, RSP, temp_offset, RAX);
            } else {
                gen64_expr(mod, argument_expr);
                if (gen64_is_floating(parameter_type)) {
                    gen64_convert_to_float_fenv(
                        mod, argument_expr->type, parameter_type,
                        argument_expr);
                } else if (type_is_integer(parameter_type) ||
                           (parameter_type &&
                            parameter_type->kind == TYPE_ENUM)) {
                    emit64_normalize_atomic_value(
                        mod, RAX, parameter_type);
                }
                emit64_mov_mem_reg(mod, RSP, temp_offset, RAX);
            }
        }
        emit64_mov_reg_mem(mod, RDI, RSP, (int)(local_base + 8u));
        emit64_mov_reg_reg(mod, R10, RSP);
        if (outgoing_bytes != 0u) {
            for (size_t byte_offset = 0u; byte_offset < outgoing_bytes;
                 byte_offset += 8u) {
                emit64_mov_reg_imm32(mod, RAX, 0u);
                emit64_mov_mem_reg(
                    mod, RSP, (int)byte_offset, RAX);
            }
        }
        for (index = 0u; index < placement_count; ++index) {
            Gen64CallArg* layout = &call_arguments[index].abi;
            if (!layout->memory) continue;
            if (layout->is_aggregate) {
                gen64_copy_memory(
                    mod, RSP, layout->stack_offset, R10,
                    (int)local_base + layout->temp_offset,
                    layout->storage);
            } else {
                emit64_mov_reg_mem(
                    mod, RAX, R10,
                    (int)local_base + layout->temp_offset);
                emit64_mov_mem_reg(
                    mod, RSP, layout->stack_offset, RAX);
            }
        }
        gp_cursor = 1u;
        fp_cursor = 0u;
        for (index = 0u; index < placement_count; ++index) {
            Gen64PlacementCallArg64* argument_layout = &call_arguments[index];
            Gen64CallArg* layout = &argument_layout->abi;
            if (layout->memory) continue;
            if (layout->is_aggregate) {
                for (int unit = 0; unit < layout->aggregate.count; ++unit) {
                    int source_offset = (int)local_base + layout->temp_offset +
                        unit * 8;
                    if (layout->aggregate.classes[unit] ==
                        GEN64_CLASS_INTEGER) {
                        emit64_mov_reg_mem(
                            mod, argument_registers[gp_cursor++], R10,
                            source_offset);
                    } else {
                        emit64_mov_xmm_from_memory(
                            mod, (int)fp_cursor++, R10, source_offset, 8);
                    }
                }
            } else if (argument_layout->type->is_reference ||
                       layout->indirect_class) {
                emit64_mov_reg_mem(
                    mod, argument_registers[gp_cursor++], R10,
                    (int)local_base + layout->temp_offset);
            } else if (gen64_is_floating(argument_layout->type)) {
                emit64_mov_xmm_from_memory(
                    mod, (int)fp_cursor++, R10,
                    (int)local_base + layout->temp_offset,
                    gen64_float_width(argument_layout->type));
            } else {
                emit64_mov_reg_mem(
                    mod, argument_registers[gp_cursor++], R10,
                    (int)local_base + layout->temp_offset);
            }
        }
        emit_byte(mod, 0xE8);
        {
            uint32_t call_offset = code_offset(mod);
            emit_dword(mod, 0u);
            add_func_call_ref64(
                gen64_cxx_array_allocation_name(expr), call_offset);
        }
        done = new_label64();
        emit64_cmp_reg_imm(mod, RAX, 0);
        emit64_jcc_label(mod, CC64_E, done);
        if (has_array_cookie) {
            emit64_mov_reg_mem(mod, RCX, RSP, (int)local_base);
            emit64_mov_mem_reg(mod, RAX, 0, RCX);
            emit64_add_reg_imm(mod, RAX, 8);
        }
        emit64_label(mod, done);
        if (cleanup_thunk) {
            size_t record_offset = frame_bytes;
            emit64_mov_reg_reg(mod, R11, RAX);
            emit64_mov_reg_reg(mod, RCX, RAX);
            if (has_array_cookie) emit64_sub_reg_imm(mod, RCX, 8);
            emit64_mov_mem_reg(mod, RSP, (int)record_offset, RCX);
            for (index = 0u; index < placement_count; ++index) {
                Gen64PlacementCallArg64* argument_layout =
                    &call_arguments[index];
                int source_offset = (int)local_base +
                    argument_layout->abi.temp_offset;
                int destination_offset = (int)record_offset +
                    (int)argument_layout->record_offset;
                if (argument_layout->abi.is_aggregate) {
                    gen64_copy_memory(
                        mod, RSP, destination_offset, RSP, source_offset,
                        argument_layout->type->size);
                } else {
                    emit64_mov_reg_mem(mod, RAX, RSP, source_offset);
                    emit64_mov_mem_reg(
                        mod, RSP, destination_offset, RAX);
                }
            }
            emit64_mov_reg_reg(mod, RAX, R11);
        }
        emit64_add_reg_imm(mod, RSP, (uint32_t)frame_bytes);
        rcc_free(call_arguments);
        return;
    }
    if (cleanup_thunk) {
        rcc_fatal("C++ placement cleanup requires allocation arguments");
    }
    emit64_sub_reg_imm(mod, RSP, 16);
    emit64_mov_mem_reg(mod, RSP, 0, RAX); /* evaluated element count */
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_mov_reg_imm32(mod, RAX, (uint32_t)object_type->size);
    emit64_imul_reg_reg(mod, RAX, RCX);
    emit64_add_reg_imm(mod, RAX, 8);
    emit64_mov_reg_reg(mod, RDI, RAX);
    emit_byte(mod, 0xE8);
    {
        uint32_t call_offset = code_offset(mod);
        emit_dword(mod, 0u);
        add_func_call_ref64(
            gen64_cxx_array_allocation_name(expr), call_offset);
    }
    done = new_label64();
    emit64_cmp_reg_imm(mod, RAX, 0);
    emit64_jcc_label(mod, CC64_E, done);
    emit64_mov_reg_mem(mod, RCX, RSP, 0);
    emit64_mov_mem_reg(mod, RAX, 0, RCX);
    emit64_add_reg_imm(mod, RAX, 8);
    emit64_label(mod, done);
    emit64_add_reg_imm(mod, RSP, 16);
}

static void gen64_cxx_zero_array(Module* mod, Expr* expr) {
    Type* object_type = expr ? expr->call_new_type : NULL;
    int loop;
    int done;

    if (expr && expr->call_new_array_cookie) {
        int cookie_loop = new_label64();
        int cookie_done = new_label64();
        gen64_cxx_alloc_array_cookie(mod, expr, NULL, true);
        emit64_push_reg(mod, RAX);
        emit64_mov_reg_reg(mod, RCX, RAX);
        emit64_sub_reg_imm(mod, RCX, 8);
        emit64_mov_reg_mem(mod, RDX, RCX, 0);
        emit64_cmp_reg_imm(mod, RDX, 0);
        emit64_jcc_label(mod, CC64_E, cookie_done);
        emit64_mov_reg_reg(mod, RCX, RAX);
        emit64_label(mod, cookie_loop);
        emit64_mov_reg_imm32(mod, RAX, 0u);
        {
            int offset = 0;
            for (; offset + 8 <= object_type->size; offset += 8) {
                emit64_mov_mem_reg(mod, RCX, offset, RAX);
            }
            if (offset + 4 <= object_type->size) {
                emit64_store_typed(mod, RCX, offset, RAX, type_uint);
                offset += 4;
            }
            for (; offset < object_type->size; ++offset) {
                emit64_store_typed(mod, RCX, offset, RAX, type_uchar);
            }
        }
        emit64_add_reg_imm(mod, RCX, (uint32_t)object_type->size);
        emit64_sub_reg_imm(mod, RDX, 1);
        emit64_cmp_reg_imm(mod, RDX, 0);
        emit64_jcc_label(mod, CC64_NE, cookie_loop);
        emit64_label(mod, cookie_done);
        emit64_mov_reg_mem(mod, RAX, RSP, 0);
        emit64_add_reg_imm(mod, RSP, 8);
        return;
    }
    if (!object_type || !expr->call_new_count) {
        SourceLoc location;
        codegen64_expr_loc(&location, expr);
        rcc_error(location, "array new value-initialization has no element count");
        return;
    }
    /* Store the bound in the private call frame before invoking rin_malloc;
     * this avoids reevaluating a side-effecting bound during zeroing. */
    gen64_expr(mod, expr->call_new_count);
    emit64_sub_reg_imm(mod, RSP, 16);
    emit64_mov_mem_reg(mod, RSP, 0, RAX);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_mov_reg_imm32(mod, RAX, (uint32_t)object_type->size);
    emit64_imul_reg_reg(mod, RAX, RCX);
    emit64_mov_reg_reg(mod, RDI, RAX);
    emit_byte(mod, 0xE8);
    {
        uint32_t call_offset = code_offset(mod);
        emit_dword(mod, 0u);
        add_func_call_ref64("rin_malloc", call_offset);
    }
    emit64_mov_mem_reg(mod, RSP, 8, RAX);
    emit64_mov_reg_mem(mod, RDX, RSP, 8);
    emit64_mov_reg_mem(mod, RCX, RSP, 0);
    loop = new_label64();
    done = new_label64();
    emit64_cmp_reg_imm(mod, RCX, 0);
    emit64_jcc_label(mod, CC64_E, done);
    emit64_label(mod, loop);
    emit64_mov_reg_imm32(mod, RAX, 0u);
    {
        int offset = 0;
        for (; offset + 8 <= object_type->size; offset += 8) {
            emit64_mov_mem_reg(mod, RDX, offset, RAX);
        }
        if (offset + 4 <= object_type->size) {
            emit64_store_typed(mod, RDX, offset, RAX, type_uint);
            offset += 4;
        }
        for (; offset < object_type->size; ++offset) {
            emit64_store_typed(mod, RDX, offset, RAX, type_uchar);
        }
    }
    emit64_add_reg_imm(mod, RDX, object_type->size);
    emit64_sub_reg_imm(mod, RCX, 1);
    emit64_cmp_reg_imm(mod, RCX, 0);
    emit64_jcc_label(mod, CC64_NE, loop);
    emit64_label(mod, done);
    emit64_mov_reg_mem(mod, RAX, RSP, 8);
    emit64_add_reg_imm(mod, RSP, 16);
}

static void gen64_cxx_init_array(Module* mod, Expr* expr) {
    Type* element_type = expr ? expr->call_new_type : NULL;
    ExprList* argument;
    int offset = 0;
    int64_t element_count = 0;
    size_t initializer_count = 0u;
    int zero_loop;
    int zero_done;

    if (!element_type || element_type->size <= 0 ||
        !expr || !expr->call_new_count || !expr->call_new_args) {
        SourceLoc location;
        codegen64_expr_loc(&location, expr);
        rcc_error(location, "array new initializer has invalid element storage");
        return;
    }
    /* Keep the element count in the allocation expression only; the
     * semantic pass has already proved that this constant count covers every
     * initializer, so no second evaluation or unchecked runtime bound is
     * needed here.  Aggregate elements are copied bytewise after their
     * temporary initializer has been evaluated. */
    gen64_expr(mod, expr->call_new_count);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_mov_reg_imm32(mod, RAX, (uint32_t)element_type->size);
    emit64_imul_reg_reg(mod, RAX, RCX);
    emit64_mov_reg_reg(mod, RDI, RAX);
    emit_byte(mod, 0xE8);
    {
        uint32_t call_offset = code_offset(mod);
        emit_dword(mod, 0u);
        add_func_call_ref64(gen64_cxx_array_allocation_name(expr), call_offset);
    }
    emit64_push_reg(mod, RAX);
    emit64_mov_reg_mem(mod, RCX, RSP, 0);
    gen64_cxx_change_current_cleanup_pointer(
        mod, gen64_cxx_array_deallocation_name(expr), RCX, false);
    for (argument = expr->call_new_args; argument;
         argument = argument->next, offset += element_type->size,
         ++initializer_count) {
        if (gen64_is_aggregate(element_type)) {
            gen64_expr(mod, argument->expr);
            emit64_push_reg(mod, RAX);
            emit64_mov_reg_mem(mod, RCX, RSP, 8);
            emit64_mov_reg_mem(mod, RDX, RSP, 0);
            gen64_copy_memory(mod, RCX, 0, RDX, 0, element_type->size);
            emit64_pop_reg(mod, RDX);
            continue;
        }
        emit64_mov_reg_mem(mod, RCX, RSP, 0);
        gen64_expr(mod, argument->expr);
        if (gen64_is_floating(element_type)) {
            gen64_convert_to_float_fenv(
                mod, argument->expr->type, element_type, argument->expr);
        } else if (type_is_integer(element_type) ||
                   element_type->kind == TYPE_ENUM) {
            emit64_normalize_atomic_value(mod, RAX, element_type);
        }
        emit64_store_typed(mod, RCX, offset, RAX, element_type);
    }
    if (expr_eval_integer_constant(expr->call_new_count, &element_count) &&
        element_count > (int64_t)initializer_count) {
        emit64_mov_reg_mem(mod, RCX, RSP, 0);
        emit64_add_reg_imm(mod, RCX, (uint32_t)offset);
        emit64_mov_reg_imm64(
            mod, RDX,
            (uint64_t)element_count - (uint64_t)initializer_count);
        zero_loop = new_label64();
        zero_done = new_label64();
        emit64_cmp_reg_imm(mod, RDX, 0);
        emit64_jcc_label(mod, CC64_E, zero_done);
        emit64_label(mod, zero_loop);
        emit64_mov_reg_imm32(mod, RAX, 0u);
        int byte_offset = 0;
        for (; byte_offset + 8 <= element_type->size; byte_offset += 8) {
            emit64_mov_mem_reg(mod, RCX, byte_offset, RAX);
        }
        if (byte_offset + 4 <= element_type->size) {
            emit64_store_typed(mod, RCX, byte_offset, RAX, type_uint);
            byte_offset += 4;
        }
        for (; byte_offset < element_type->size; ++byte_offset) {
            emit64_store_typed(mod, RCX, byte_offset, RAX, type_uchar);
        }
        emit64_add_reg_imm(mod, RCX, (uint32_t)element_type->size);
        emit64_sub_reg_imm(mod, RDX, 1);
        emit64_cmp_reg_imm(mod, RDX, 0);
        emit64_jcc_label(mod, CC64_NE, zero_loop);
        emit64_label(mod, zero_done);
    }
    emit64_mov_reg_mem(mod, RCX, RSP, 0);
    gen64_cxx_change_current_cleanup_pointer(
        mod, gen64_cxx_array_deallocation_name(expr), RCX, true);
    emit64_pop_reg(mod, RAX);
}

static void gen64_cxx_zero_object_size(Module* mod, int address_reg, int size) {
    emit64_mov_reg_imm32(mod, RAX, 0u);
    int offset = 0;
    for (; offset + 8 <= size; offset += 8) {
        emit64_mov_mem_reg(mod, address_reg, offset, RAX);
    }
    if (offset + 4 <= size) {
        emit64_store_typed(mod, address_reg, offset, RAX, type_uint);
        offset += 4;
    }
    while (offset < size) {
        emit64_store_typed(mod, address_reg, offset, RAX, type_uchar);
        ++offset;
    }
}

static void gen64_cxx_zero_object(Module* mod, Type* object_type,
                                  int address_reg) {
    gen64_cxx_zero_object_size(mod, address_reg,
                                object_type ? object_type->size : 0);
}

static void gen64_cxx_initialize_default_members(
    Module* mod, Type* object_type) {
    if (!mod || !object_type) return;
    for (TypeField* field = object_type->fields; field; field = field->next) {
        if (!field->initializer) continue;
        if (gen64_is_aggregate(field->type)) {
            emit64_push_reg(mod, RCX);
            gen64_expr(mod, field->initializer);
            emit64_push_reg(mod, RAX);
            emit64_mov_reg_mem(mod, RCX, RSP, 8);
            emit64_mov_reg_mem(mod, RDX, RSP, 0);
            if (field->offset > 0) {
                emit64_add_reg_imm(mod, RCX, (uint32_t)field->offset);
            }
            gen64_copy_memory(mod, RCX, 0, RDX, 0, field->type->size);
            emit64_pop_reg(mod, RDX);
            emit64_pop_reg(mod, RCX);
            continue;
        }
        emit64_push_reg(mod, RCX);
        gen64_expr(mod, field->initializer);
        emit64_pop_reg(mod, RCX);
        if (type_is_integer(field->type) || field->type->kind == TYPE_ENUM) {
            emit64_normalize_atomic_value(mod, RAX, field->type);
        }
        emit64_store_typed(mod, RCX, field->offset, RAX, field->type);
    }
}

static void gen64_cxx_init_default_member_array(Module* mod, Expr* expr) {
    Type* object_type = expr ? expr->call_new_type : NULL;
    int loop;
    int done;
    if (!object_type || object_type->size <= 0 ||
        !expr || !expr->call_new_count) {
        SourceLoc location;
        codegen64_expr_loc(&location, expr);
        rcc_error(location,
                  "array new default member initializer has invalid storage");
        return;
    }
    gen64_expr(mod, expr->call_new_count);
    emit64_sub_reg_imm(mod, RSP, 16);
    emit64_mov_mem_reg(mod, RSP, 0, RAX);  /* count */
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_mov_reg_imm32(mod, RAX, (uint32_t)object_type->size);
    emit64_imul_reg_reg(mod, RAX, RCX);
    emit64_mov_reg_reg(mod, RDI, RAX);
    emit_byte(mod, 0xE8);
    {
        uint32_t call_offset = code_offset(mod);
        emit_dword(mod, 0u);
        add_func_call_ref64("rin_malloc", call_offset);
    }
    emit64_mov_mem_reg(mod, RSP, 8, RAX);  /* base */
    emit64_mov_reg_mem(mod, RCX, RSP, 8);  /* current */
    emit64_mov_reg_mem(mod, RDX, RSP, 0);  /* remaining count */
    loop = new_label64();
    done = new_label64();
    emit64_cmp_reg_imm(mod, RDX, 0);
    emit64_jcc_label(mod, CC64_E, done);
    emit64_label(mod, loop);
    if (expr->call_new_value_init) {
        gen64_cxx_zero_object(mod, object_type, RCX);
    }
    /* Member initializer expressions may clobber both volatile registers. */
    emit64_push_reg(mod, RDX);
    emit64_push_reg(mod, RCX);
    gen64_cxx_initialize_default_members(mod, object_type);
    emit64_pop_reg(mod, RCX);
    emit64_pop_reg(mod, RDX);
    emit64_add_reg_imm(mod, RCX, (uint32_t)object_type->size);
    emit64_sub_reg_imm(mod, RDX, 1);
    emit64_cmp_reg_imm(mod, RDX, 0);
    emit64_jcc_label(mod, CC64_NE, loop);
    emit64_label(mod, done);
    emit64_mov_reg_mem(mod, RAX, RSP, 8);
    emit64_add_reg_imm(mod, RSP, 16);
}

static TypeField* gen64_cxx_constructor_field(Type* object_type,
                                               const char* name) {
    for (TypeField* field = object_type ? object_type->fields : NULL;
         field; field = field->next) {
        if (field->name && name && strcmp(field->name, name) == 0) {
            return field;
        }
    }
    return NULL;
}

static int gen64_cxx_constructor_base(Type* object_type, const char* name,
                                      Type** base_type) {
    CxxClass* cls = object_type ? object_type->cxx_class : NULL;
    const char* name_tail = name;
    const char* separator;
    if (base_type) *base_type = NULL;
    if (!cls || !name) return -1;
    separator = strrchr(name, ':');
    if (separator && separator > name && separator[-1] == ':') {
        name_tail = separator + 1;
    }
    for (int index = 0; index < cls->base_count; ++index) {
        CxxClass* base = cls->bases[index].base;
        const char* base_tail = base ? base->name : NULL;
        separator = base_tail ? strrchr(base_tail, ':') : NULL;
        if (separator && separator > base_tail && separator[-1] == ':') {
            base_tail = separator + 1;
        }
        if ((cls->bases[index].base_name &&
             strcmp(cls->bases[index].base_name, name) == 0) ||
            (base && base->name && strcmp(base->name, name) == 0) ||
            (base_tail && strcmp(base_tail, name_tail) == 0)) {
            if (base_type) *base_type = base ? base->type : NULL;
            return cls->base_offsets && cls->base_offsets[index] >= 0
                ? cls->base_offsets[index] : -1;
        }
    }
    return -1;
}

static int gen64_cxx_constructor_virtual_base(Type* object_type,
                                              const char* name,
                                              Type** base_type) {
    CxxClass* cls = object_type ? object_type->cxx_class : NULL;
    const char* name_tail = name;
    const char* separator;
    if (base_type) *base_type = NULL;
    if (!cls || !name) return -1;
    separator = strrchr(name, ':');
    if (separator && separator > name && separator[-1] == ':') {
        name_tail = separator + 1;
    }
    for (int index = 0; index < cls->virtual_base_count; ++index) {
        CxxClass* base = cls->virtual_bases[index].base;
        const char* base_tail = base ? base->name : NULL;
        separator = base_tail ? strrchr(base_tail, ':') : NULL;
        if (separator && separator > base_tail && separator[-1] == ':') {
            base_tail = separator + 1;
        }
        if ((base && base->name && strcmp(base->name, name) == 0) ||
            (base_tail && strcmp(base_tail, name_tail) == 0)) {
            if (base_type) *base_type = base ? base->type : NULL;
            return cls->virtual_bases[index].offset;
        }
    }
    return -1;
}

static void gen64_cxx_call_constructor(Module* mod,
                                        CxxConstructorInfo* constructor,
                                        ExprList* arguments) {
    Decl* declaration = constructor && constructor->method
        ? constructor->method->decl : NULL;
    ExprList* call_arguments = NULL;
    Expr* this_argument;
    Expr* function;
    Expr* call;
    TypeParam* parameter;
    int temporary_bytes = 8;
    if (!declaration || !declaration->func_is_cxx_method ||
        !declaration->func_is_cxx_constructor || !declaration->func_body) {
        rcc_fatal("validated C++ constructor has no callable body");
    }
    parameter = declaration->type && declaration->type->kind == TYPE_FUNC
        ? declaration->type->params : NULL;
    if (parameter) parameter = parameter->next;
    for (ExprList* argument = arguments; argument;
         argument = argument->next) {
        Type* passed_type = parameter ? parameter->type : argument->expr->type;
        int bytes = passed_type &&
            (passed_type->kind == TYPE_STRUCT ||
             passed_type->kind == TYPE_UNION ||
             passed_type->kind == TYPE_ARRAY)
            ? gen64_aggregate_storage(passed_type) : 8;
        if (bytes < 0 || temporary_bytes > INT_MAX - bytes) {
            rcc_fatal("constructor temporary area exceeds compiler limits");
        }
        temporary_bytes += bytes;
        if (parameter) parameter = parameter->next;
    }
    this_argument = expr_cxx_this(declaration->loc);
    this_argument->cxx_this_stack_offset = temporary_bytes;
    if (!declaration->type || declaration->type->kind != TYPE_FUNC ||
        !declaration->type->params) {
        rcc_fatal("constructor has no implicit object parameter");
    }
    this_argument->type = declaration->type->params->type;
    exprlist_append(&call_arguments, this_argument);
    for (ExprList* argument = arguments; argument;
         argument = argument->next) {
        exprlist_append(&call_arguments, argument->expr);
    }
    function = expr_ident(declaration->name, declaration->loc);
    function->ident_decl = declaration;
    function->type = declaration->type;
    call = expr_call(function, call_arguments, declaration->loc);
    call->type = type_void;
    emit64_sub_reg_imm(mod, RSP, 16);
    emit64_mov_mem_reg(mod, RSP, 0, RCX);
    gen64_expr(mod, call);
    emit64_add_reg_imm(mod, RSP, 16);
}

/* Body-less constructors are emitted from their member initializers.  The
 * source expressions refer to constructor parameters, while this lowering
 * path has no ordinary parameter frame; substitute the actual arguments at
 * each nested initialization boundary. */
typedef struct CxxConstructorBindingAllocation64 {
    void* allocation;
    struct CxxConstructorBindingAllocation64* next;
} CxxConstructorBindingAllocation64;

typedef struct CxxConstructorBindingArena64 {
    CxxConstructorBindingAllocation64* allocations;
} CxxConstructorBindingArena64;

static CxxConstructorBindingArena64* active_cxx_constructor_binding_arena64;

static void gen64_cxx_constructor_binding_track(void* allocation) {
    CxxConstructorBindingArena64* arena =
        active_cxx_constructor_binding_arena64;
    CxxConstructorBindingAllocation64* item;
    if (!allocation || !arena) return;
    item = rcc_alloc(sizeof(*item));
    item->allocation = allocation;
    item->next = arena->allocations;
    arena->allocations = item;
}

static void* gen64_cxx_constructor_binding_alloc(size_t size) {
    void* allocation = rcc_alloc(size);
    gen64_cxx_constructor_binding_track(allocation);
    return allocation;
}

static void gen64_cxx_constructor_binding_arena_release(
    CxxConstructorBindingArena64* arena) {
    CxxConstructorBindingAllocation64* item;
    if (!arena) return;
    item = arena->allocations;
    while (item) {
        CxxConstructorBindingAllocation64* next = item->next;
        rcc_free(item->allocation);
        rcc_free(item);
        item = next;
    }
    arena->allocations = NULL;
}

static Expr* gen64_cxx_bind_constructor_argument(
    CxxConstructorInfo* constructor, Expr* expression, ExprList* arguments) {
    TypeParam* parameter = constructor ? constructor->parameters : NULL;
    ExprList* argument = arguments;
    DeclList* parameter_decl = constructor && constructor->method &&
            constructor->method->decl
        ? constructor->method->decl->func_params : NULL;
    if (!expression) return NULL;
    if (expression->kind == EXPR_CXX_THIS) {
        Expr* this_expression = expr_cxx_this(expression->loc);
        this_expression->cxx_this_stack_offset = 0;
        this_expression->type = expression->type;
        return this_expression;
    }
    if (expression->kind != EXPR_IDENT) return expression;
    if (expression->ident_name &&
        strcmp(expression->ident_name, "this") == 0) {
        Expr* this_expression = expr_cxx_this(expression->loc);
        this_expression->cxx_this_stack_offset = 0;
        this_expression->type = expression->type;
        return this_expression;
    }
    while (parameter && argument) {
        if (parameter->name && expression->ident_name &&
            strcmp(parameter->name, expression->ident_name) == 0 &&
            (!expression->ident_decl ||
             (parameter_decl &&
              parameter_decl->decl == expression->ident_decl))) {
            return argument->expr;
        }
        parameter = parameter->next;
        argument = argument->next;
        if (parameter_decl) parameter_decl = parameter_decl->next;
    }
    return expression;
}

static Expr* gen64_cxx_bind_constructor_expression(
    CxxConstructorInfo* constructor, Expr* expression, ExprList* arguments);
static ExprList* gen64_cxx_bind_constructor_expression_list(
    CxxConstructorInfo* constructor, ExprList* expressions,
    ExprList* arguments);
static CxxCleanupPlan* gen64_cxx_bind_constructor_cleanup_plan(
    CxxConstructorInfo* constructor, CxxCleanupPlan* plan,
    ExprList* arguments);
static GenericAssociation* gen64_cxx_bind_constructor_generic(
    CxxConstructorInfo* constructor, GenericAssociation* associations,
    ExprList* arguments);
static CxxCompoundRequirement*
gen64_cxx_bind_constructor_compound_requirements(
    CxxConstructorInfo* constructor, CxxCompoundRequirement* requirements,
    ExprList* arguments);
static void gen64_cxx_bind_constructor_expression_metadata(
    CxxConstructorInfo* constructor, Expr* copy, Expr* expression,
    ExprList* arguments);
static Expr* gen64_cxx_find_bound_temporary_source(
    Expr* original, Expr* bound, Expr* target);

static ExprList* gen64_cxx_bind_constructor_expression_list(
    CxxConstructorInfo* constructor, ExprList* expressions,
    ExprList* arguments) {
    ExprList* bound = NULL;
    ExprList** tail = &bound;
    for (ExprList* item = expressions; item; item = item->next) {
        ExprList* copy = gen64_cxx_constructor_binding_alloc(sizeof(*copy));
        *copy = *item;
        copy->expr = gen64_cxx_bind_constructor_expression(
            constructor, item->expr, arguments);
        copy->cxx_temporary_cleanups =
            gen64_cxx_bind_constructor_cleanup_plan(
                constructor, item->cxx_temporary_cleanups, arguments);
        copy->cxx_temporary_next = NULL;
        copy->next = NULL;
        *tail = copy;
        tail = &copy->next;
    }
    return bound;
}

static CxxCleanupPlan* gen64_cxx_bind_constructor_cleanup_plan(
    CxxConstructorInfo* constructor, CxxCleanupPlan* plan,
    ExprList* arguments) {
    CxxCleanupPlan* bound = NULL;
    CxxCleanupPlan** tail = &bound;
    for (CxxCleanupPlan* item = plan; item; item = item->next) {
        CxxCleanupPlan* copy = gen64_cxx_constructor_binding_alloc(sizeof(*copy));
        *copy = *item;
        copy->expression = gen64_cxx_bind_constructor_expression(
            constructor, item->expression, arguments);
        copy->body = gen64_cxx_bind_constructor_cleanup_plan(
            constructor, item->body, arguments);
        copy->alternate_body = gen64_cxx_bind_constructor_cleanup_plan(
            constructor, item->alternate_body, arguments);
        copy->next = NULL;
        *tail = copy;
        tail = &copy->next;
    }
    return bound;
}

static Expr* gen64_cxx_find_bound_temporary_source(
    Expr* original, Expr* bound, Expr* target) {
    if (!original || !bound || !target) return NULL;
    if (original == target) return bound;
    if (original->kind != bound->kind) return NULL;
    switch (original->kind) {
        case EXPR_ADDR:
        case EXPR_CAST:
            return gen64_cxx_find_bound_temporary_source(
                original->kind == EXPR_ADDR ? original->unary_operand
                                            : original->cast_expr,
                original->kind == EXPR_ADDR ? bound->unary_operand
                                            : bound->cast_expr,
                target);
        case EXPR_ADD: {
            Expr* match = gen64_cxx_find_bound_temporary_source(
                original->binary_lhs, bound->binary_lhs, target);
            return match ? match : gen64_cxx_find_bound_temporary_source(
                original->binary_rhs, bound->binary_rhs, target);
        }
        default:
            return NULL;
    }
}

static GenericAssociation* gen64_cxx_bind_constructor_generic(
    CxxConstructorInfo* constructor, GenericAssociation* associations,
    ExprList* arguments) {
    GenericAssociation* bound = NULL;
    GenericAssociation** tail = &bound;
    for (GenericAssociation* item = associations; item; item = item->next) {
        GenericAssociation* copy = gen64_cxx_constructor_binding_alloc(sizeof(*copy));
        *copy = *item;
        copy->expr = gen64_cxx_bind_constructor_expression(
            constructor, item->expr, arguments);
        copy->next = NULL;
        *tail = copy;
        tail = &copy->next;
    }
    return bound;
}

static CxxCompoundRequirement*
gen64_cxx_bind_constructor_compound_requirements(
    CxxConstructorInfo* constructor, CxxCompoundRequirement* requirements,
    ExprList* arguments) {
    CxxCompoundRequirement* bound = NULL;
    CxxCompoundRequirement** tail = &bound;
    for (CxxCompoundRequirement* item = requirements; item;
         item = item->next) {
        CxxCompoundRequirement* copy =
            gen64_cxx_constructor_binding_alloc(sizeof(*copy));
        *copy = *item;
        copy->expr = gen64_cxx_bind_constructor_expression(
            constructor, item->expr, arguments);
        copy->next = NULL;
        *tail = copy;
        tail = &copy->next;
    }
    return bound;
}

static void gen64_cxx_bind_constructor_expression_metadata(
    CxxConstructorInfo* constructor, Expr* copy, Expr* expression,
    ExprList* arguments) {
    copy->cxx_temporary_source = NULL;
    if (expression->cxx_temporary_source) {
        ExprList* original_argument;
        ExprList* bound_argument;
        if (expression->kind == EXPR_CALL) {
            original_argument = expression->call_args;
            bound_argument = copy->call_args;
            for (; original_argument && bound_argument;
                 original_argument = original_argument->next,
                 bound_argument = bound_argument->next) {
                copy->cxx_temporary_source =
                    gen64_cxx_find_bound_temporary_source(
                        original_argument->expr, bound_argument->expr,
                        expression->cxx_temporary_source);
                if (copy->cxx_temporary_source) break;
            }
        }
        if (!copy->cxx_temporary_source) {
            rcc_error(expression->loc,
                      "constructor initializer temporary source was not preserved while rebinding");
        }
    }
    copy->cxx_temporary_cleanups = gen64_cxx_bind_constructor_cleanup_plan(
        constructor, expression->cxx_temporary_cleanups, arguments);
    copy->cxx_move_assignment = NULL;
    if (expression->cxx_move_assignment) {
        CxxMoveAssignment* move =
            gen64_cxx_constructor_binding_alloc(sizeof(*move));
        *move = *expression->cxx_move_assignment;
        move->source = gen64_cxx_bind_constructor_expression(
            constructor, move->source, arguments);
        move->cleanup = gen64_cxx_bind_constructor_expression(
            constructor, move->cleanup, arguments);
        move->release = gen64_cxx_bind_constructor_expression(
            constructor, move->release, arguments);
        copy->cxx_move_assignment = move;
    }
    copy->cxx_close_call = NULL;
    if (expression->cxx_close_call) {
        CxxCloseCall* close =
            gen64_cxx_constructor_binding_alloc(sizeof(*close));
        *close = *expression->cxx_close_call;
        close->object = gen64_cxx_bind_constructor_expression(
            constructor, close->object, arguments);
        close->handle = gen64_cxx_bind_constructor_expression(
            constructor, close->handle, arguments);
        close->cleanup = gen64_cxx_bind_constructor_expression(
            constructor, close->cleanup, arguments);
        copy->cxx_close_call = close;
    }
    copy->cxx_lambda_captures = gen64_cxx_bind_constructor_expression_list(
        constructor, expression->cxx_lambda_captures, arguments);
    copy->cxx_pack_expansion_pattern =
        expression->cxx_pack_expansion_pattern == expression
            ? copy
            : gen64_cxx_bind_constructor_expression(
                  constructor, expression->cxx_pack_expansion_pattern,
                  arguments);
}

static Expr* gen64_cxx_bind_constructor_expression(
    CxxConstructorInfo* constructor, Expr* expression, ExprList* arguments) {
    Expr* copy;
    if (!expression) return NULL;
    if (expression->kind == EXPR_CXX_THIS) {
        return gen64_cxx_bind_constructor_argument(
            constructor, expression, arguments);
    }
    if (expression->kind == EXPR_IDENT) {
        Expr* bound = gen64_cxx_bind_constructor_argument(
            constructor, expression, arguments);
        if (bound != expression) return bound;
        if (!expression->cxx_temporary_source &&
            !expression->cxx_temporary_cleanups &&
            !expression->cxx_lambda_captures &&
            !expression->cxx_pack_expansion_pattern &&
            !expression->cxx_move_assignment &&
            !expression->cxx_close_call) {
            return expression;
        }
        copy = gen64_cxx_constructor_binding_alloc(sizeof(*copy));
        *copy = *expression;
        gen64_cxx_bind_constructor_expression_metadata(
            constructor, copy, expression, arguments);
        return copy;
    }
    if (
        expression->kind == EXPR_INT_LIT ||
        expression->kind == EXPR_CHAR_LIT ||
        expression->kind == EXPR_FLOAT_LIT ||
        expression->kind == EXPR_STRING_LIT) {
        return expression;
    }
    copy = gen64_cxx_constructor_binding_alloc(sizeof(*copy));
    *copy = *expression;
    switch (expression->kind) {
        case EXPR_POS:
        case EXPR_NEG:
        case EXPR_NOT:
        case EXPR_BITNOT:
        case EXPR_ADDR:
        case EXPR_DEREF:
        case EXPR_PREINC:
        case EXPR_PREDEC:
        case EXPR_POSTINC:
        case EXPR_POSTDEC:
        case EXPR_SIZEOF:
        case EXPR_ALIGNOF:
        case EXPR_NOEXCEPT:
            copy->unary_operand = gen64_cxx_bind_constructor_expression(
                constructor, expression->unary_operand, arguments);
            break;
        case EXPR_ADD:
        case EXPR_SUB:
        case EXPR_MUL:
        case EXPR_DIV:
        case EXPR_MOD:
        case EXPR_BITAND:
        case EXPR_BITOR:
        case EXPR_BITXOR:
        case EXPR_LSHIFT:
        case EXPR_RSHIFT:
        case EXPR_SPACESHIP:
        case EXPR_EQ:
        case EXPR_NE:
        case EXPR_LT:
        case EXPR_GT:
        case EXPR_LE:
        case EXPR_GE:
        case EXPR_AND:
        case EXPR_OR:
        case EXPR_ASSIGN:
        case EXPR_ADD_ASSIGN:
        case EXPR_SUB_ASSIGN:
        case EXPR_MUL_ASSIGN:
        case EXPR_DIV_ASSIGN:
        case EXPR_MOD_ASSIGN:
        case EXPR_AND_ASSIGN:
        case EXPR_OR_ASSIGN:
        case EXPR_XOR_ASSIGN:
        case EXPR_LSHIFT_ASSIGN:
        case EXPR_RSHIFT_ASSIGN:
        case EXPR_COMMA:
        case EXPR_CXX_MEMBER_PTR_DOT:
        case EXPR_CXX_MEMBER_PTR_ARROW:
            copy->binary_lhs = gen64_cxx_bind_constructor_expression(
                constructor, expression->binary_lhs, arguments);
            copy->binary_rhs = gen64_cxx_bind_constructor_expression(
                constructor, expression->binary_rhs, arguments);
            break;
        case EXPR_COND:
            copy->cond_test = gen64_cxx_bind_constructor_expression(
                constructor, expression->cond_test, arguments);
            copy->cond_then = gen64_cxx_bind_constructor_expression(
                constructor, expression->cond_then, arguments);
            copy->cond_else = gen64_cxx_bind_constructor_expression(
                constructor, expression->cond_else, arguments);
            break;
        case EXPR_CAST:
            copy->cast_expr = gen64_cxx_bind_constructor_expression(
                constructor, expression->cast_expr, arguments);
            break;
        case EXPR_CALL:
            copy->call_func = gen64_cxx_bind_constructor_expression(
                constructor, expression->call_func, arguments);
            copy->call_args = gen64_cxx_bind_constructor_expression_list(
                constructor, expression->call_args, arguments);
            copy->call_virtual_object =
                gen64_cxx_bind_constructor_expression(
                    constructor, expression->call_virtual_object, arguments);
            copy->call_new_count = gen64_cxx_bind_constructor_expression(
                constructor, expression->call_new_count, arguments);
            copy->call_new_args = gen64_cxx_bind_constructor_expression_list(
                constructor, expression->call_new_args, arguments);
            break;
        case EXPR_INDEX:
            copy->index_base = gen64_cxx_bind_constructor_expression(
                constructor, expression->index_base, arguments);
            copy->index_expr = gen64_cxx_bind_constructor_expression(
                constructor, expression->index_expr, arguments);
            break;
        case EXPR_MEMBER:
        case EXPR_PTR_MEMBER:
            copy->member_base = gen64_cxx_bind_constructor_expression(
                constructor, expression->member_base, arguments);
            if (constructor && constructor->method &&
                constructor->method->owner &&
                constructor->method->owner->type && copy->member_name) {
                for (TypeField* field =
                         constructor->method->owner->type->fields;
                     field; field = field->next) {
                    if (field->name &&
                        strcmp(field->name, copy->member_name) == 0) {
                        copy->member_field = field;
                        copy->type = field->type;
                        break;
                    }
                }
            }
            break;
        case EXPR_COMPOUND:
            copy->compound_init =
                gen64_cxx_bind_constructor_expression_list(
                    constructor, expression->compound_init, arguments);
            copy->compound_cxx_virtual_base_initializers =
                gen64_cxx_bind_constructor_expression_list(
                    constructor,
                    expression->compound_cxx_virtual_base_initializers,
                    arguments);
            break;
        case EXPR_CXX_TYPEID:
            copy->cxx_typeid_operand =
                gen64_cxx_bind_constructor_expression(
                    constructor, expression->cxx_typeid_operand, arguments);
            break;
        case EXPR_GENERIC:
            copy->generic_control = gen64_cxx_bind_constructor_expression(
                constructor, expression->generic_control, arguments);
            copy->generic_associations = gen64_cxx_bind_constructor_generic(
                constructor, expression->generic_associations, arguments);
            break;
        case EXPR_CXX_FOLD:
            copy->cxx_fold_init = gen64_cxx_bind_constructor_expression(
                constructor, expression->cxx_fold_init, arguments);
            copy->cxx_fold_pattern = gen64_cxx_bind_constructor_expression(
                constructor, expression->cxx_fold_pattern, arguments);
            break;
        case EXPR_CXX_REQUIRES:
            copy->cxx_requires_items =
                gen64_cxx_bind_constructor_expression_list(
                    constructor, expression->cxx_requires_items, arguments);
            copy->cxx_requires_nested =
                gen64_cxx_bind_constructor_expression_list(
                    constructor, expression->cxx_requires_nested, arguments);
            copy->cxx_requires_compound =
                gen64_cxx_bind_constructor_compound_requirements(
                    constructor, expression->cxx_requires_compound, arguments);
            break;
        case EXPR_VA_START:
        case EXPR_VA_END:
        case EXPR_VA_COPY:
        case EXPR_VA_ARG:
            copy->va_list_operand = gen64_cxx_bind_constructor_expression(
                constructor, expression->va_list_operand, arguments);
            copy->va_second_operand = gen64_cxx_bind_constructor_expression(
                constructor, expression->va_second_operand, arguments);
            break;
        case EXPR_STRING_LIT:
            break;
        default:
            rcc_error(expression->loc,
                      "constructor initializer expression kind %d cannot be rebound",
                      (int)expression->kind);
            return expression;
    }
    gen64_cxx_bind_constructor_expression_metadata(
        constructor, copy, expression, arguments);
    return copy;
}

static ExprList* gen64_cxx_bind_constructor_arguments(
    CxxConstructorInfo* constructor, ExprList* member_arguments,
    ExprList* arguments) {
    return gen64_cxx_bind_constructor_expression_list(
        constructor, member_arguments, arguments);
}

static void gen64_cxx_initialize_object_mode(
    Module* mod, Type* object_type, CxxConstructorInfo* constructor,
    ExprList* arguments, bool initialize_virtual_bases);
static void gen64_cxx_initialize_object_mode_with_zero(
    Module* mod, Type* object_type, CxxConstructorInfo* constructor,
    ExprList* arguments, bool initialize_virtual_bases,
    bool zero_initialize);
static void gen64_cxx_initialize_object_mode_impl(
    Module* mod, Type* object_type, CxxConstructorInfo* constructor,
    ExprList* arguments, bool initialize_virtual_bases,
    bool zero_initialize);
static void gen64_cxx_initialize_object(Module* mod, Type* object_type,
                                         CxxConstructorInfo* constructor,
                                         ExprList* arguments);
static void gen64_cxx_initialize_object_with_zero(
    Module* mod, Type* object_type, CxxConstructorInfo* constructor,
    ExprList* arguments, bool zero_initialize);
static bool gen64_cxx_value_initialization_zeroes_constructor(
    const CxxConstructorInfo* constructor, bool value_initialization) {
    return value_initialization && constructor &&
        (constructor->method && constructor->method->decl
             ? !constructor->method->decl->func_is_user_provided
             : constructor->is_defaulted);
}
static void gen64_cxx_exception_change_subobject(
    Module* mod, Type* object_type, int address_reg, int frame_offset,
    bool unregister) {
    CxxClass* cls = object_type ? object_type->cxx_class : NULL;
    Decl* destructor = cls && cls->destructor_method
        ? cls->destructor_method->decl : NULL;
    if (!mod || !destructor || !decl_link_name(destructor)) {
        return;
    }
    (void)frame_offset;
    emit64_push_reg(mod, RAX);
    emit64_push_reg(mod, RCX);
    emit64_push_reg(mod, RDX);
    emit64_mov_reg_reg(mod, RDX, address_reg); /* object */
    gen64_symbol_address(mod, decl_link_name(destructor), 0u);
    emit64_mov_reg_reg(mod, RDI, RAX); /* destructor */
    emit64_mov_reg_reg(mod, RSI, RDX); /* object */
    emit_byte(mod, 0xE8);
    {
        uint32_t call_offset = code_offset(mod);
        emit_dword(mod, 0u);
        add_func_call_ref64(unregister
                                ? "rin_cpp_exception_unregister_current_cleanup"
                                : "rin_cpp_exception_register_current_cleanup",
                            call_offset);
    }
    emit64_pop_reg(mod, RDX);
    emit64_pop_reg(mod, RCX);
    emit64_pop_reg(mod, RAX);
}

static void gen64_cxx_exception_change_at_offset(
    Module* mod, Type* object_type, int object_reg, int offset,
    int frame_offset, bool unregister) {
    emit64_push_reg(mod, RAX);
    emit64_mov_reg_reg(mod, RAX, object_reg);
    if (offset != 0) emit64_add_reg_imm(mod, RAX, offset);
    gen64_cxx_exception_change_subobject(
        mod, object_type, RAX, frame_offset, unregister);
    emit64_pop_reg(mod, RAX);
}

static void gen64_cxx_exception_change_array(
    Module* mod, Type* array_type, int object_reg, int offset,
    int frame_offset, bool unregister) {
    int loop_label;
    int done_label;
    Type* element_type = array_type ? array_type->base : NULL;
    if (!mod || !array_type || array_type->kind != TYPE_ARRAY ||
        !element_type || !element_type->cxx_class ||
        array_type->array_len <= 0 || element_type->size <= 0) {
        return;
    }
    loop_label = new_label64();
    done_label = new_label64();
    emit64_push_reg(mod, object_reg);
    if (offset != 0) emit64_add_reg_imm(mod, object_reg, offset);
    emit64_mov_reg_imm32(mod, RDX, (uint32_t)array_type->array_len);
    emit64_label(mod, loop_label);
    emit64_cmp_reg_imm(mod, RDX, 0);
    emit64_jcc_label(mod, CC64_E, done_label);
    emit64_push_reg(mod, RDX);
    gen64_cxx_exception_change_subobject(
        mod, element_type, object_reg, frame_offset, unregister);
    emit64_pop_reg(mod, RDX);
    emit64_add_reg_imm(mod, object_reg, element_type->size);
    emit64_sub_reg_imm(mod, RDX, 1);
    emit64_jmp_label(mod, loop_label);
    emit64_label(mod, done_label);
    emit64_pop_reg(mod, object_reg);
}

static void gen64_cxx_exception_change_direct_subobjects(
    Module* mod, Type* object_type, int object_reg, int frame_offset,
    bool initialize_virtual_bases, bool unregister);

static void gen64_cxx_exception_unregister_initializers(
    Module* mod, Type* object_type, CxxConstructorInfo* constructor,
    bool initialize_virtual_bases, int frame_offset) {
    if (!mod || !object_type || !constructor) {
        return;
    }
    for (CxxConstructorInitializer* initializer = constructor->initializers;
         initializer; initializer = initializer->next) {
        Type* base_type = NULL;
        int base_offset;
        if (initializer->is_delegating_constructor) {
            gen64_cxx_exception_change_direct_subobjects(
                mod, object_type, RCX, frame_offset,
                initialize_virtual_bases, true);
            return;
        }
        if (initializer->is_base_initializer) {
            if (initializer->is_virtual_base_initializer) {
                if (!initialize_virtual_bases) continue;
                base_offset = gen64_cxx_constructor_virtual_base(
                    object_type, initializer->field, &base_type);
            } else if (initializer->has_inherited_base_layout) {
                base_type = initializer->inherited_base_type;
                base_offset = initializer->inherited_base_offset;
            } else {
                base_offset = gen64_cxx_constructor_base(
                    object_type, initializer->field, &base_type);
            }
            if (base_offset >= 0 && base_type) {
                gen64_cxx_exception_change_at_offset(
                    mod, base_type, RCX, base_offset,
                    frame_offset, true);
            }
            continue;
        }
        {
            TypeField* field = gen64_cxx_constructor_field(
                object_type, initializer->field);
            if (!field || !field->type) continue;
            if (field->type->kind == TYPE_ARRAY) {
                gen64_cxx_exception_change_array(
                    mod, field->type, RCX, field->offset,
                    frame_offset, true);
            } else if (field->type->cxx_class) {
                gen64_cxx_exception_change_at_offset(
                    mod, field->type, RCX, field->offset,
                    frame_offset, true);
            }
        }
    }
}

static void gen64_cxx_exception_change_direct_subobjects(
    Module* mod, Type* object_type, int object_reg, int frame_offset,
    bool initialize_virtual_bases, bool unregister) {
    CxxClass* cls = object_type ? object_type->cxx_class : NULL;
    if (!mod || !cls) return;
    if (initialize_virtual_bases) {
        for (int index = 0; index < cls->virtual_base_count; ++index) {
            CxxClass* base = cls->virtual_bases[index].base;
            if (base && base->type) {
                gen64_cxx_exception_change_at_offset(
                    mod, base->type, object_reg,
                    cls->virtual_bases[index].offset,
                    frame_offset, unregister);
            }
        }
    }
    for (int index = 0; index < cls->base_count; ++index) {
        CxxClass* base = cls->bases[index].base;
        if (!base || !base->type || cls->bases[index].is_virtual ||
            !cls->base_offsets || cls->base_offsets[index] < 0) {
            continue;
        }
        gen64_cxx_exception_change_at_offset(
            mod, base->type, object_reg, cls->base_offsets[index],
            frame_offset, unregister);
    }
    for (TypeParam* parameter = cls->fields; parameter;
         parameter = parameter->next) {
        TypeField* field;
        if (parameter->is_static || !parameter->type) continue;
        field = gen64_cxx_constructor_field(object_type, parameter->name);
        if (!field) continue;
        if (field->type && field->type->kind == TYPE_ARRAY) {
            gen64_cxx_exception_change_array(
                mod, field->type, object_reg, field->offset,
                frame_offset, unregister);
        } else if (field->type && field->type->cxx_class) {
            gen64_cxx_exception_change_at_offset(
                mod, field->type, object_reg, field->offset,
                frame_offset, unregister);
        }
    }
}

/* Execute a validated mem-initializer list before a non-empty constructor
 * body.  The constructor function owns this prologue, keeping automatic,
 * allocated, and static objects on one initialization path. */
static const Type* gen64_cxx_class_array_element(const Type* type);
static bool gen64_cxx_class_array_count(const Type* array_type,
                                        const Type* element_type,
                                        uint64_t* count);
static bool gen64_cxx_implicit_default_array_element_supported(
    const Type* type);

static void gen64_cxx_initialize_member_initializers(
    Module* mod, Type* object_type, CxxConstructorInfo* constructor,
    ExprList* arguments, bool initialize_virtual_bases) {
    if (!mod || !object_type || !constructor) return;
    for (CxxConstructorInitializer* initializer = constructor->initializers;
         initializer; initializer = initializer->next) {
        Type* base_type = NULL;
        int base_offset;
        if (!initializer->is_base_initializer ||
            !initializer->is_virtual_base_initializer) {
            continue;
        }
        if (!initialize_virtual_bases) continue;
        base_offset = gen64_cxx_constructor_virtual_base(
            object_type, initializer->field, &base_type);
        if (base_offset < 0 || !base_type) {
            rcc_error((SourceLoc){"<constructor>", 0, 0},
                      "validated C++ virtual base initializer is incomplete");
            return;
        }
        emit64_push_reg(mod, RCX);
        if (base_offset != 0) {
            emit64_add_reg_imm(mod, RCX, (uint32_t)base_offset);
        }
        if (initializer->constructor) {
            gen64_cxx_initialize_object_mode(
                mod, base_type, initializer->constructor,
                gen64_cxx_bind_constructor_arguments(
                    constructor, initializer->arguments, arguments), false);
        } else if (initializer->arguments) {
            rcc_error((SourceLoc){"<constructor>", 0, 0},
                      "virtual base initializer has no matching constructor");
            emit64_pop_reg(mod, RCX);
            return;
        } else {
            gen64_cxx_zero_object(mod, base_type, RCX);
        }
        emit64_pop_reg(mod, RCX);
        gen64_cxx_exception_change_at_offset(
            mod, base_type, RCX, base_offset,
            active_cxx_exception_cleanup_frame_offset64, false);
    }
    for (CxxConstructorInitializer* initializer = constructor->initializers;
         initializer; initializer = initializer->next) {
        if (initializer->is_delegating_constructor) {
            if (!initializer->constructor ||
                initializer->constructor == constructor || initializer->next) {
                rcc_error((SourceLoc){"<constructor>", 0, 0},
                          "validated C++ delegating constructor is incomplete");
                return;
            }
            gen64_cxx_initialize_object_mode(
                mod, object_type, initializer->constructor,
                gen64_cxx_bind_constructor_arguments(
                    constructor, initializer->arguments, arguments),
                initialize_virtual_bases);
            gen64_cxx_exception_change_direct_subobjects(
                mod, object_type, RCX,
                active_cxx_exception_cleanup_frame_offset64,
                initialize_virtual_bases, false);
            continue;
        }
        if (initializer->is_base_initializer) {
            if (initializer->is_virtual_base_initializer) continue;
            Type* base_type = NULL;
            int base_offset;
            if (initializer->has_inherited_base_layout) {
                base_type = initializer->inherited_base_type;
                base_offset = initializer->inherited_base_offset;
            } else {
                base_offset = gen64_cxx_constructor_base(
                    object_type, initializer->field, &base_type);
            }
            if (base_offset < 0 || !base_type) {
                rcc_error((SourceLoc){"<constructor>", 0, 0},
                          "validated C++ base initializer is incomplete");
                return;
            }
            emit64_push_reg(mod, RCX);
            if (base_offset != 0) {
                emit64_add_reg_imm(mod, RCX, (uint32_t)base_offset);
            }
            if (initializer->constructor) {
                gen64_cxx_initialize_object_mode(
                    mod, base_type, initializer->constructor,
                    gen64_cxx_bind_constructor_arguments(
                        constructor, initializer->arguments, arguments), false);
            } else if (initializer->arguments) {
                rcc_error((SourceLoc){"<constructor>", 0, 0},
                          "base initializer has no matching constructor");
                emit64_pop_reg(mod, RCX);
                return;
            } else {
                gen64_cxx_zero_object(mod, base_type, RCX);
            }
            emit64_pop_reg(mod, RCX);
            gen64_cxx_exception_change_at_offset(
                mod, base_type, RCX, base_offset,
                active_cxx_exception_cleanup_frame_offset64, false);
            continue;
        }
        TypeField* field = gen64_cxx_constructor_field(
            object_type, initializer->field);
        const Type* array_element = field && field->type
            ? gen64_cxx_class_array_element(field->type) : NULL;
        bool class_array_member = array_element != NULL;
        bool implicit_class_array_default = class_array_member &&
            !initializer->constructor &&
            !initializer->is_default_member_initializer &&
            !initializer->value && !initializer->arguments &&
            gen64_cxx_implicit_default_array_element_supported(
                array_element);
        if (!field || (!initializer->value && !initializer->arguments &&
                       !(((field->type && field->type->cxx_class) ||
                          class_array_member) &&
                         (initializer->constructor ||
                          implicit_class_array_default)))) {
            rcc_error((SourceLoc){"<constructor>", 0, 0},
                      "validated C++ member initializer is incomplete");
            return;
        }
        if (class_array_member) {
            Type* element_type = (Type*)array_element;
            uint64_t element_count;
            int loop_label;
            int done_label;
            if (!gen64_cxx_class_array_count(
                    field->type, element_type, &element_count) ||
                (!initializer->constructor &&
                 !implicit_class_array_default) ||
                (initializer->constructor &&
                 (initializer->value || initializer->arguments))) {
                rcc_error((SourceLoc){"<constructor>", 0, 0},
                          "validated C++ class-array member initializer is incomplete");
                return;
            }
            loop_label = new_label64();
            done_label = new_label64();
            emit64_push_reg(mod, RCX);
            if (field->offset != 0) {
                emit64_add_reg_imm(mod, RCX, (uint32_t)field->offset);
            }
            emit64_mov_reg_imm64(mod, RDX, element_count);
            emit64_label(mod, loop_label);
            emit64_cmp_reg_imm(mod, RDX, 0);
            emit64_jcc_label(mod, CC64_E, done_label);
            emit64_push_reg(mod, RDX);
            emit64_push_reg(mod, RCX);
            if (initializer->constructor) {
                gen64_cxx_initialize_object_mode(
                    mod, element_type, initializer->constructor, NULL, true);
            }
            emit64_pop_reg(mod, RCX);
            emit64_push_reg(mod, RCX);
            gen64_cxx_exception_change_subobject(
                mod, element_type, RCX,
                active_cxx_exception_cleanup_frame_offset64, false);
            emit64_pop_reg(mod, RCX);
            emit64_pop_reg(mod, RDX);
            emit64_add_reg_imm(mod, RCX, element_type->size);
            emit64_sub_reg_imm(mod, RDX, 1);
            emit64_jmp_label(mod, loop_label);
            emit64_label(mod, done_label);
            emit64_pop_reg(mod, RCX);
            continue;
        }
        if (field->type &&
            (field->type->cxx_class ||
             ((field->type->kind == TYPE_STRUCT ||
               field->type->kind == TYPE_UNION) &&
              ast_cxx_is_aggregate(field->type) &&
              rcc_sema_cxx_trivially_copyable(field->type)))) {
            if (!initializer->constructor) {
                Expr* copy_expression = NULL;
                if (rcc_sema_cxx_trivially_copyable(field->type)) {
                    Type* value_type = initializer->value
                        ? (initializer->value->type
                               ? initializer->value->type
                               : initializer->value->compound_type)
                        : NULL;
                    if (initializer->value &&
                        initializer->value->kind == EXPR_COMPOUND &&
                        value_type &&
                        type_is_compatible(field->type, value_type)) {
                        copy_expression = initializer->value;
                    } else if (initializer->arguments &&
                               !initializer->arguments->next &&
                               initializer->arguments->expr &&
                               initializer->arguments->expr->type &&
                               type_is_compatible(
                                   field->type,
                                   initializer->arguments->expr->type)) {
                        copy_expression = initializer->arguments->expr;
                    }
                }
                if (copy_expression) {
                    Expr* source = gen64_cxx_bind_constructor_expression(
                        constructor, copy_expression, arguments);
                    emit64_push_reg(mod, RCX);
                    gen64_lvalue(mod, source);
                    emit64_push_reg(mod, RAX);
                    emit64_mov_reg_mem(mod, RCX, RSP, 8);
                    if (field->offset != 0) {
                        emit64_add_reg_imm(mod, RCX,
                                           (uint32_t)field->offset);
                    }
                    emit64_mov_reg_mem(mod, RDX, RSP, 0);
                    gen64_copy_memory(mod, RCX, 0, RDX, 0,
                                      field->type->size);
                    emit64_add_reg_imm(mod, RSP, 8);
                    emit64_pop_reg(mod, RCX);
                    gen64_cxx_exception_change_at_offset(
                        mod, field->type, RCX, field->offset,
                        active_cxx_exception_cleanup_frame_offset64,
                        false);
                    continue;
                }
                rcc_error((SourceLoc){"<constructor>", 0, 0},
                          "validated C++ member constructor is missing for member '%s'",
                          field->name ? field->name : "<unnamed>");
                return;
            }
            emit64_push_reg(mod, RCX);
            emit64_add_reg_imm(mod, RCX, (uint32_t)field->offset);
            gen64_cxx_initialize_object_mode(
                mod, field->type, initializer->constructor,
                gen64_cxx_bind_constructor_arguments(
                    constructor, initializer->arguments, arguments), true);
            emit64_pop_reg(mod, RCX);
            gen64_cxx_exception_change_at_offset(
                mod, field->type, RCX, field->offset,
                active_cxx_exception_cleanup_frame_offset64, false);
            continue;
        }
        if (field->type && field->type->kind == TYPE_ARRAY &&
            field->type->base && !field->type->base->cxx_class) {
            Expr* value;
            if (!initializer->value || field->type->size <= 0) {
                rcc_error((SourceLoc){"<constructor>", 0, 0},
                          "validated C++ scalar-array initializer is incomplete");
                return;
            }
            value = gen64_cxx_bind_constructor_expression(
                constructor, initializer->value, arguments);
            emit64_push_reg(mod, RCX);
            gen64_expr(mod, value);
            emit64_push_reg(mod, RAX);
            emit64_mov_reg_mem(mod, RCX, RSP, 8);
            if (field->offset != 0) {
                emit64_add_reg_imm(mod, RCX, (uint32_t)field->offset);
            }
            emit64_mov_reg_mem(mod, RDX, RSP, 0);
            gen64_copy_memory(mod, RCX, 0, RDX, 0, field->type->size);
            emit64_add_reg_imm(mod, RSP, 8);
            emit64_pop_reg(mod, RCX);
            continue;
        }
        if (!initializer->value ||
            (initializer->arguments && initializer->arguments->next)) {
            rcc_error((SourceLoc){"<constructor>", 0, 0},
                      "scalar member initializer has unsupported arity");
            return;
        }
        Expr* value = gen64_cxx_bind_constructor_expression(
            constructor, initializer->value, arguments);
        if (value->type != field->type) {
            value = expr_cast(field->type, value, value->loc);
        }
        emit64_push_reg(mod, RCX);
        gen64_expr(mod, value);
        emit64_pop_reg(mod, RCX);
        emit64_store_typed(mod, RCX, field->offset, RAX, field->type);
    }
}

static void gen64_cxx_initialize_inherited_members(
    Module* mod, Type* object_type, CxxConstructorInfo* constructor) {
    if (!constructor || !constructor->is_inherited) return;
    if (constructor->inherited_selected_base_type &&
        constructor->inherited_selected_base_offset >= 0) {
        gen64_cxx_exception_change_at_offset(
            mod, constructor->inherited_selected_base_type, RCX,
            constructor->inherited_selected_base_offset,
            active_cxx_exception_cleanup_frame_offset64, false);
    }
    if (constructor->inherited_member_initializers) {
        gen64_cxx_initialize_member_initializers(
            mod, object_type, constructor->inherited_member_initializers,
            NULL, false);
    }
    for (CxxConstructorInitializer* initializer =
             constructor->inherited_base_initializers;
         initializer; initializer = initializer->next) {
        gen64_cxx_exception_change_at_offset(
            mod, initializer->inherited_base_type, RCX,
            initializer->inherited_base_offset,
            active_cxx_exception_cleanup_frame_offset64, true);
    }
    if (constructor->inherited_selected_base_type &&
        constructor->inherited_selected_base_offset >= 0) {
        gen64_cxx_exception_change_at_offset(
            mod, constructor->inherited_selected_base_type, RCX,
            constructor->inherited_selected_base_offset,
            active_cxx_exception_cleanup_frame_offset64, true);
    }
}

static void gen64_cxx_initialize_inherited_bases(
    Module* mod, CxxConstructorInfo* constructor) {
    if (!constructor || !constructor->is_inherited) return;
    for (CxxConstructorInitializer* initializer =
             constructor->inherited_base_initializers;
         initializer; initializer = initializer->next) {
        Type* base_type = initializer->inherited_base_type;
        int base_offset = initializer->inherited_base_offset;
        if (!initializer->has_inherited_base_layout || base_offset < 0 ||
            !base_type) {
            rcc_error((SourceLoc){"<constructor>", 0, 0},
                      "validated inherited C++ base initializer is incomplete");
            return;
        }
        emit64_push_reg(mod, RCX);
        if (base_offset != 0) {
            emit64_add_reg_imm(mod, RCX, (uint32_t)base_offset);
        }
        if (initializer->constructor) {
            gen64_cxx_initialize_object_mode(
                mod, base_type, initializer->constructor, NULL, false);
        } else {
            gen64_cxx_zero_object(mod, base_type, RCX);
        }
        emit64_pop_reg(mod, RCX);
        gen64_cxx_exception_change_at_offset(
            mod, base_type, RCX, base_offset,
            active_cxx_exception_cleanup_frame_offset64, false);
    }
}

static bool gen64_cxx_constructor_argument_can_cache(
    const ExprList* argument, const TypeParam* parameter) {
    Type* type = argument && argument->expr
        ? argument->expr->type : NULL;
    bool reference_parameter = parameter && parameter->type &&
        parameter->type->is_reference && parameter->type->base;
    bool parameter_object_temporary =
        codegen_cxx_constructor_argument_is_parameter_object(
            argument, parameter ? parameter->type : NULL);
    return argument && argument->cxx_constructor_argument_offset < 0 &&
        (!argument->cxx_temporary_owner || parameter_object_temporary) &&
        argument->expr &&
        (reference_parameter
             ? (gen64_expr_is_lvalue(argument->expr) ||
                gen64_expr_is_xvalue(argument->expr))
             : (parameter_object_temporary ||
                codegen_cxx_constructor_argument_cacheable_type(type)));
}

static ExprList* gen64_cxx_capture_constructor_arguments(
    Module* mod, CxxConstructorInfo* constructor, ExprList* arguments) {
    ExprList* captured = NULL;
    ExprList* captured_tail = NULL;
    ExprList* argument;
    const TypeParam* parameter = constructor
        ? constructor->parameters : NULL;
    bool any = false;
    for (argument = arguments; argument; argument = argument->next) {
        if (gen64_cxx_constructor_argument_can_cache(
                argument, parameter)) {
            any = true;
            break;
        }
        if (parameter) parameter = parameter->next;
    }
    if (!any) return arguments;

    emit64_push_reg(mod, RCX);
    parameter = constructor ? constructor->parameters : NULL;
    for (argument = arguments; argument; argument = argument->next) {
        Expr* value = argument->expr;
        bool reference_parameter = parameter && parameter->type &&
            parameter->type->is_reference && parameter->type->base;
        bool parameter_object_temporary =
            codegen_cxx_constructor_argument_is_parameter_object(
                argument, parameter ? parameter->type : NULL);
        if (gen64_cxx_constructor_argument_can_cache(
                argument, parameter)) {
            Decl* temporary_decl;
            Expr* temporary_value;
            /* Array-to-pointer conversion is normally implicit in a C++
             * call.  Constructor lowering substitutes parameter references
             * with these cached expressions, so retain the parameter's
             * pointer value instead of turning the cached array temporary's
             * address into the value. */
            if (!reference_parameter && !parameter_object_temporary &&
                parameter && parameter->type && value->type &&
                parameter->type->kind == TYPE_PTR &&
                (value->type->kind == TYPE_ARRAY ||
                 value->type->kind == TYPE_FUNC)) {
                value = expr_cast(parameter->type, value, value->loc);
            }
            if (reference_parameter) {
                Type* pointer_type = type_ptr(parameter->type->base);
                gen64_lvalue(mod, value);
                emit64_store_typed(
                    mod, RBP, argument->cxx_constructor_argument_offset,
                    RAX, pointer_type);
                temporary_decl = decl_var(
                    "__rcc_constructor_argument", pointer_type, NULL,
                    value->loc);
                temporary_decl->var_offset =
                    argument->cxx_constructor_argument_offset;
                temporary_value = expr_ident(
                    temporary_decl->name, value->loc);
                temporary_value->ident_decl = temporary_decl;
                temporary_value->type = pointer_type;
                value = expr_unary(
                    EXPR_DEREF, temporary_value, value->loc);
                value->type = parameter->type->base;
            } else if (parameter_object_temporary) {
                Type* pointer_type = type_ptr(parameter->type);
                gen64_expr(mod, value);
                emit64_store_typed(
                    mod, RBP, argument->cxx_constructor_argument_offset,
                    RAX, pointer_type);
                temporary_decl = decl_var(
                    "__rcc_constructor_argument", pointer_type, NULL,
                    value->loc);
                temporary_decl->var_offset =
                    argument->cxx_constructor_argument_offset;
                temporary_value = expr_ident(
                    temporary_decl->name, value->loc);
                temporary_value->ident_decl = temporary_decl;
                temporary_value->type = pointer_type;
                value = expr_unary(
                    EXPR_DEREF, temporary_value, value->loc);
                value->type = parameter->type;
            } else if (value->type->kind == TYPE_STRUCT ||
                value->type->kind == TYPE_UNION) {
                if (value->kind == EXPR_VA_ARG ||
                    !gen64_expr_is_lvalue(value)) {
                    gen64_expr(mod, value);
                } else {
                    gen64_lvalue(mod, value);
                }
                gen64_copy_memory(mod, RBP,
                    argument->cxx_constructor_argument_offset,
                    RAX, 0, value->type->size);
            } else {
                gen64_expr(mod, value);
                emit64_store_typed(mod, RBP,
                    argument->cxx_constructor_argument_offset, RAX,
                    value->type);
            }
            if (!reference_parameter && !parameter_object_temporary) {
                temporary_decl = decl_var("__rcc_constructor_argument",
                                          value->type, NULL, value->loc);
                temporary_decl->var_offset =
                    argument->cxx_constructor_argument_offset;
                temporary_value = expr_ident(
                    temporary_decl->name, value->loc);
                temporary_value->ident_decl = temporary_decl;
                temporary_value->type = value->type;
                value = temporary_value;
            }
        }
        ExprList* item = exprlist_new(value);
        item->designator_kind = argument->designator_kind;
        item->designator_index = argument->designator_index;
        item->designator_field = argument->designator_field;
        item->cxx_temporary_owner = argument->cxx_temporary_owner;
        item->cxx_temporary_cleanups = argument->cxx_temporary_cleanups;
        item->cxx_temporary_is_parameter_object =
            argument->cxx_temporary_is_parameter_object;
        if (captured_tail) captured_tail->next = item;
        else captured = item;
        captured_tail = item;
        if (parameter) parameter = parameter->next;
    }
    emit64_pop_reg(mod, RCX);
    return captured;
}

static void gen64_cxx_initialize_object_mode_impl(
    Module* mod, Type* object_type, CxxConstructorInfo* constructor,
    ExprList* arguments, bool initialize_virtual_bases,
    bool zero_initialize) {
    TypeField* field;
    CxxConstructorInitializer* initializer;
    ExprList* argument;
    int address_reg = RCX;

    if (!constructor) {
        rcc_error((SourceLoc){"<constructor>", 0, 0},
                  "C++ constructor lowering metadata is missing");
        return;
    }
    arguments = gen64_cxx_capture_constructor_arguments(
        mod, constructor, arguments);
    if (!constructor->body_is_empty) {
        gen64_cxx_initialize_inherited_bases(
            mod, constructor);
        emit64_push_reg(mod, RCX);
        gen64_cxx_initialize_member_initializers(
            mod, object_type, constructor, arguments,
            initialize_virtual_bases);
        if (constructor->is_inherited &&
            constructor->inherited_selected_base_offset > 0) {
            emit64_add_reg_imm(mod, RCX,
                (uint32_t)constructor->inherited_selected_base_offset);
        }
        gen64_cxx_call_constructor(mod, constructor, arguments);
        emit64_pop_reg(mod, RCX);
        gen64_cxx_initialize_inherited_members(
            mod, object_type, constructor);
        gen64_cxx_exception_unregister_initializers(
            mod, object_type, constructor, initialize_virtual_bases,
            active_cxx_exception_cleanup_frame_offset64);
        return;
    }
    if (constructor->initializers &&
        constructor->initializers->is_delegating_constructor) {
        CxxConstructorInitializer* delegation = constructor->initializers;
        if (!delegation->constructor ||
            delegation->constructor == constructor || delegation->next) {
            rcc_error((SourceLoc){"<constructor>", 0, 0},
                      "validated C++ delegating constructor is incomplete");
            return;
        }
        gen64_cxx_initialize_object_mode(
            mod, object_type, delegation->constructor,
            gen64_cxx_bind_constructor_arguments(
                constructor, delegation->arguments, arguments),
            initialize_virtual_bases);
        gen64_cxx_initialize_inherited_members(
            mod, object_type, constructor);
        return;
    }
    if (constructor->lowerable_parameter_use_mask_valid) {
        unsigned index = 0u;
        for (argument = arguments; argument; argument = argument->next) {
            if (index < 32u &&
                (constructor->lowerable_parameter_use_mask &
                 (UINT32_C(1) << index)) == 0u) {
                emit64_push_reg(mod, address_reg);
                gen64_expr(mod, argument->expr);
                emit64_pop_reg(mod, address_reg);
            }
            ++index;
        }
    }
    if (zero_initialize) {
        if (!initialize_virtual_bases && object_type &&
            object_type->cxx_class &&
            object_type->cxx_class->virtual_base_count > 0 &&
            object_type->cxx_class->nonvirtual_size > 0) {
            gen64_cxx_zero_object_size(
                mod, address_reg,
                object_type->cxx_class->nonvirtual_size);
        } else {
            gen64_cxx_zero_object(mod, object_type, address_reg);
        }
    }
    gen64_cxx_initialize_inherited_bases(
        mod, constructor);
    if (constructor->initializers) {
        for (initializer = constructor->initializers; initializer;
             initializer = initializer->next) {
            Type* base_type = NULL;
            int base_offset;
            if (!initializer->is_base_initializer ||
                !initializer->is_virtual_base_initializer) continue;
            if (!initialize_virtual_bases) continue;
            base_offset = gen64_cxx_constructor_virtual_base(
                object_type, initializer->field, &base_type);
            if (base_offset < 0 || !base_type) {
                rcc_error((SourceLoc){"<constructor>", 0, 0},
                          "validated C++ virtual base initializer is incomplete");
                return;
            }
            emit64_push_reg(mod, address_reg);
            if (base_offset != 0) {
                emit64_add_reg_imm(mod, address_reg,
                                   (uint32_t)base_offset);
            }
            if (initializer->constructor) {
                ExprList* bound_arguments =
                    gen64_cxx_bind_constructor_arguments(
                        constructor, initializer->arguments, arguments);
                gen64_cxx_initialize_object_mode(
                    mod, base_type, initializer->constructor,
                    bound_arguments, false);
            } else if (initializer->arguments) {
                rcc_error((SourceLoc){"<constructor>", 0, 0},
                          "virtual base initializer has no matching constructor");
                emit64_pop_reg(mod, address_reg);
                return;
            } else {
                gen64_cxx_zero_object(mod, base_type, address_reg);
            }
            emit64_pop_reg(mod, address_reg);
            gen64_cxx_exception_change_at_offset(
                mod, base_type, address_reg, base_offset,
                active_cxx_exception_cleanup_frame_offset64, false);
        }
        for (initializer = constructor->initializers; initializer;
             initializer = initializer->next) {
            if (initializer->is_base_initializer) {
                if (initializer->is_virtual_base_initializer) continue;
                Type* base_type = NULL;
                int base_offset = gen64_cxx_constructor_base(
                    object_type, initializer->field, &base_type);
                if (base_offset < 0 || !base_type) {
                    rcc_error((SourceLoc){"<constructor>", 0, 0},
                              "validated C++ base initializer is incomplete");
                    return;
                }
                emit64_push_reg(mod, address_reg);
                if (base_offset != 0) {
                    emit64_add_reg_imm(mod, address_reg,
                                       (uint32_t)base_offset);
                }
                if (initializer->constructor) {
                    ExprList* bound_arguments =
                        gen64_cxx_bind_constructor_arguments(
                            constructor, initializer->arguments, arguments);
                    gen64_cxx_initialize_object_mode(
                        mod, base_type, initializer->constructor,
                        bound_arguments, false);
                } else if (initializer->arguments) {
                    rcc_error((SourceLoc){"<constructor>", 0, 0},
                              "base initializer has no matching constructor");
                    emit64_pop_reg(mod, address_reg);
                    return;
                } else {
                    gen64_cxx_zero_object(mod, base_type, address_reg);
                }
                emit64_pop_reg(mod, address_reg);
                gen64_cxx_exception_change_at_offset(
                    mod, base_type, address_reg, base_offset,
                    active_cxx_exception_cleanup_frame_offset64, false);
                continue;
            }
            field = gen64_cxx_constructor_field(
                object_type, initializer->field);
            const Type* array_element = field && field->type
                ? gen64_cxx_class_array_element(field->type) : NULL;
            bool class_array_member = array_element != NULL;
            bool implicit_class_array_default = class_array_member &&
                !initializer->constructor &&
                !initializer->is_default_member_initializer &&
                !initializer->value && !initializer->arguments &&
                gen64_cxx_implicit_default_array_element_supported(
                    array_element);
            if (!field || (!initializer->value && !initializer->arguments &&
                           !(((field->type && field->type->cxx_class) ||
                              class_array_member) &&
                             (initializer->constructor ||
                              implicit_class_array_default)))) {
                rcc_error((SourceLoc){"<constructor>", 0, 0},
                          "validated C++ member initializer is incomplete");
                return;
            }
            if (class_array_member) {
                Type* element_type = (Type*)array_element;
                uint64_t element_count;
                int loop_label;
                int done_label;
                if (!gen64_cxx_class_array_count(
                        field->type, element_type, &element_count) ||
                    (!initializer->constructor &&
                     !implicit_class_array_default) ||
                    (initializer->constructor &&
                     (initializer->value || initializer->arguments)) ||
                    !element_type->cxx_class) {
                    rcc_error((SourceLoc){"<constructor>", 0, 0},
                              "validated C++ class-array member initializer is incomplete");
                    return;
                }
                loop_label = new_label64();
                done_label = new_label64();
                emit64_push_reg(mod, address_reg);
                if (field->offset != 0) {
                    emit64_add_reg_imm(mod, address_reg, field->offset);
                }
                emit64_mov_reg_imm64(mod, RDX, element_count);
                emit64_label(mod, loop_label);
                emit64_cmp_reg_imm(mod, RDX, 0);
                emit64_jcc_label(mod, CC64_E, done_label);
                emit64_push_reg(mod, RDX);
                emit64_push_reg(mod, address_reg);
                if (initializer->constructor) {
                    gen64_cxx_initialize_object_mode(
                        mod, element_type, initializer->constructor,
                        NULL, true);
                }
                emit64_pop_reg(mod, address_reg);
                emit64_push_reg(mod, address_reg);
                gen64_cxx_exception_change_subobject(
                    mod, element_type, address_reg,
                    active_cxx_exception_cleanup_frame_offset64, false);
                emit64_pop_reg(mod, address_reg);
                emit64_pop_reg(mod, RDX);
                emit64_add_reg_imm(mod, address_reg, element_type->size);
                emit64_sub_reg_imm(mod, RDX, 1);
                emit64_jmp_label(mod, loop_label);
                emit64_label(mod, done_label);
                emit64_pop_reg(mod, address_reg);
                continue;
            }
            if (field->type &&
                (field->type->cxx_class ||
                 ((field->type->kind == TYPE_STRUCT ||
                   field->type->kind == TYPE_UNION) &&
                  ast_cxx_is_aggregate(field->type) &&
                  rcc_sema_cxx_trivially_copyable(field->type)))) {
                if (!initializer->constructor) {
                    Expr* copy_expression = NULL;
                    if (rcc_sema_cxx_trivially_copyable(field->type)) {
                        Type* value_type = initializer->value
                            ? (initializer->value->type
                                   ? initializer->value->type
                                   : initializer->value->compound_type)
                            : NULL;
                        if (initializer->value &&
                            initializer->value->kind == EXPR_COMPOUND &&
                            value_type &&
                            type_is_compatible(field->type,
                                               value_type)) {
                            copy_expression = initializer->value;
                        } else if (initializer->arguments &&
                                   !initializer->arguments->next &&
                                   initializer->arguments->expr &&
                                   initializer->arguments->expr->type &&
                                   type_is_compatible(
                                       field->type,
                                       initializer->arguments->expr->type)) {
                            copy_expression = initializer->arguments->expr;
                        }
                    }
                    if (copy_expression) {
                        Expr* source = gen64_cxx_bind_constructor_expression(
                            constructor, copy_expression, arguments);
                        emit64_push_reg(mod, address_reg);
                        gen64_lvalue(mod, source);
                        emit64_push_reg(mod, RAX);
                        emit64_mov_reg_mem(mod, RCX, RSP, 8);
                        if (field->offset != 0) {
                            emit64_add_reg_imm(mod, RCX,
                                               (uint32_t)field->offset);
                        }
                        emit64_mov_reg_mem(mod, RDX, RSP, 0);
                        gen64_copy_memory(mod, RCX, 0, RDX, 0,
                                          field->type->size);
                        emit64_add_reg_imm(mod, RSP, 8);
                        emit64_pop_reg(mod, address_reg);
                        gen64_cxx_exception_change_at_offset(
                            mod, field->type, address_reg, field->offset,
                            active_cxx_exception_cleanup_frame_offset64,
                            false);
                        continue;
                    }
                    rcc_error((SourceLoc){"<constructor>", 0, 0},
                              "validated C++ member constructor is missing for member '%s'",
                              field->name ? field->name : "<unnamed>");
                    return;
                }
                emit64_push_reg(mod, address_reg);
                emit64_add_reg_imm(mod, address_reg,
                                   (uint32_t)field->offset);
                ExprList* bound_arguments =
                    gen64_cxx_bind_constructor_arguments(
                        constructor, initializer->arguments, arguments);
                gen64_cxx_initialize_object_mode(
                    mod, field->type, initializer->constructor,
                    bound_arguments, true);
                emit64_pop_reg(mod, address_reg);
                gen64_cxx_exception_change_at_offset(
                    mod, field->type, address_reg, field->offset,
                    active_cxx_exception_cleanup_frame_offset64, false);
            } else if (field->type &&
                       field->type->kind == TYPE_ARRAY &&
                       field->type->base &&
                       !field->type->base->cxx_class) {
                Expr* value = gen64_cxx_bind_constructor_expression(
                    constructor, initializer->value, arguments);
                if (!value || field->type->size <= 0) {
                    rcc_error((SourceLoc){"<constructor>", 0, 0},
                              "validated C++ scalar-array initializer is incomplete");
                    return;
                }
                emit64_push_reg(mod, address_reg);
                gen64_expr(mod, value);
                emit64_push_reg(mod, RAX);
                emit64_mov_reg_mem(mod, RCX, RSP, 8);
                if (field->offset != 0) {
                    emit64_add_reg_imm(mod, RCX,
                                       (uint32_t)field->offset);
                }
                emit64_mov_reg_mem(mod, RDX, RSP, 0);
                gen64_copy_memory(mod, RCX, 0, RDX, 0,
                                  field->type->size);
                emit64_add_reg_imm(mod, RSP, 8);
                emit64_pop_reg(mod, address_reg);
            } else {
                Expr* value = gen64_cxx_bind_constructor_expression(
                    constructor, initializer->value, arguments);
                if (!value || (initializer->arguments &&
                               initializer->arguments->next)) {
                    rcc_error((SourceLoc){"<constructor>", 0, 0},
                              "scalar member initializer has unsupported arity");
                    return;
                }
                if (field->type && value->type != field->type) {
                    value = expr_cast(field->type, value, value->loc);
                }
                emit64_push_reg(mod, address_reg);
                gen64_expr(mod, value);
                emit64_pop_reg(mod, address_reg);
                if (type_is_integer(field->type) ||
                    field->type->kind == TYPE_ENUM) {
                    emit64_normalize_atomic_value(mod, RAX, field->type);
                }
                emit64_store_typed(mod, address_reg, field->offset,
                                   RAX, field->type);
            }
        }
        gen64_cxx_initialize_inherited_members(
            mod, object_type, constructor);
        gen64_cxx_exception_unregister_initializers(
            mod, object_type, constructor, initialize_virtual_bases,
            active_cxx_exception_cleanup_frame_offset64);
        return;
    }
    if (constructor->parameter_count == 0) {
        for (initializer = constructor->initializers; initializer;
             initializer = initializer->next) {
            field = gen64_cxx_constructor_field(
                object_type, initializer->field);
            if (!field || !initializer->value) {
                rcc_fatal("validated C++ constructor field is missing");
            }
            emit64_push_reg(mod, address_reg);
            gen64_expr(mod, initializer->value);
            emit64_pop_reg(mod, address_reg);
            emit64_store_typed(mod, address_reg, field->offset,
                               RAX, field->type);
        }
        gen64_cxx_initialize_inherited_members(
            mod, object_type, constructor);
        return;
    }
    field = object_type ? object_type->fields : NULL;
    for (argument = arguments; argument && field;
         argument = argument->next, field = field->next) {
        emit64_push_reg(mod, address_reg);
        gen64_expr(mod, argument->expr);
        emit64_pop_reg(mod, address_reg);
        emit64_store_typed(mod, address_reg, field->offset,
                           RAX, field->type);
    }
    gen64_cxx_initialize_inherited_members(
        mod, object_type, constructor);
}

static void gen64_cxx_initialize_object_mode(
    Module* mod, Type* object_type, CxxConstructorInfo* constructor,
    ExprList* arguments, bool initialize_virtual_bases) {
    gen64_cxx_initialize_object_mode_with_zero(
        mod, object_type, constructor, arguments,
        initialize_virtual_bases, false);
}

static void gen64_cxx_initialize_object_mode_with_zero(
    Module* mod, Type* object_type, CxxConstructorInfo* constructor,
    ExprList* arguments, bool initialize_virtual_bases,
    bool zero_initialize) {
    CxxConstructorBindingArena64 arena = {0};
    CxxConstructorBindingArena64* previous_arena =
        active_cxx_constructor_binding_arena64;
    active_cxx_constructor_binding_arena64 = &arena;
    gen64_cxx_initialize_object_mode_impl(
        mod, object_type, constructor, arguments, initialize_virtual_bases,
        zero_initialize);
    active_cxx_constructor_binding_arena64 = previous_arena;
    gen64_cxx_constructor_binding_arena_release(&arena);
}

static void gen64_cxx_initialize_object(Module* mod, Type* object_type,
                                         CxxConstructorInfo* constructor,
                                         ExprList* arguments) {
    gen64_cxx_initialize_object_mode(
        mod, object_type, constructor, arguments, true);
}

static void gen64_cxx_initialize_object_with_zero(
    Module* mod, Type* object_type, CxxConstructorInfo* constructor,
    ExprList* arguments, bool zero_initialize) {
    gen64_cxx_initialize_object_mode_with_zero(
        mod, object_type, constructor, arguments, true, zero_initialize);
}

static void gen64_cxx_destroy_complete(Module* mod, Type* object_type);
static const Type* gen64_cxx_class_array_element(const Type* type);
static void gen64_cxx_destroy_class_array(Module* mod, Type* array_type);
/* Keep direct member destructors registered while a deleting destructor is
 * running.  If that destructor throws, the target runtime unwinds this list;
 * on normal return the list is removed before the ordinary member walk. */
static void gen64_cxx_register_delete_object(
    Module* mod, Type* object_type, int frame_offset);

static void gen64_cxx_register_delete_members(
    Module* mod, Type* object_type, int frame_offset) {
    CxxClass* cls = object_type ? object_type->cxx_class : NULL;
    if (!cls) return;
    emit64_push_reg(mod, RAX);
    for (TypeParam* parameter = cls->fields; parameter;
         parameter = parameter->next) {
        TypeField* field;
        if (parameter->is_static || !parameter->type ||
            !parameter->type->cxx_class) {
            continue;
        }
        field = gen64_cxx_constructor_field(object_type, parameter->name);
        if (!field) continue;
        emit64_mov_reg_mem(mod, RAX, RSP, 0);
        if (field->offset) {
            emit64_add_reg_imm(mod, RAX, (uint32_t)field->offset);
        }
        gen64_cxx_register_delete_object(mod, field->type, frame_offset);
    }
    emit64_pop_reg(mod, RAX);
}

static void gen64_cxx_register_delete_object(
    Module* mod, Type* object_type, int frame_offset) {
    CxxClass* cls = object_type ? object_type->cxx_class : NULL;
    Decl* destructor = cls && cls->destructor_method
        ? cls->destructor_method->decl : NULL;
    if (!cls) return;
    gen64_cxx_register_delete_members(mod, object_type, frame_offset);
    if (!destructor || !destructor->func_body || !destructor->link_name) {
        return;
    }
    emit64_push_reg(mod, RAX);
    gen64_symbol_address(mod, decl_link_name(destructor), 0u);
    emit64_mov_reg_reg(mod, RSI, RAX);
    emit64_mov_reg_mem(mod, RAX, RSP, 0);
    emit64_mov_reg_reg(mod, RDX, RAX);
    emit64_lea(mod, RDI, RBP, frame_offset);
    emit_byte(mod, 0xE8);
    {
        uint32_t call_offset = code_offset(mod);
        emit_dword(mod, 0u);
        add_func_call_ref64("rin_cpp_exception_register_cleanup", call_offset);
    }
    emit64_pop_reg(mod, RAX);
}

static void gen64_cxx_unregister_delete_object(
    Module* mod, Type* object_type, int frame_offset);

static void gen64_cxx_unregister_delete_members(
    Module* mod, Type* object_type, int frame_offset) {
    CxxClass* cls = object_type ? object_type->cxx_class : NULL;
    if (!cls) return;
    emit64_push_reg(mod, RAX);
    for (TypeParam* parameter = cls->fields; parameter;
         parameter = parameter->next) {
        TypeField* field;
        if (parameter->is_static || !parameter->type ||
            !parameter->type->cxx_class) {
            continue;
        }
        field = gen64_cxx_constructor_field(object_type, parameter->name);
        if (!field) continue;
        emit64_mov_reg_mem(mod, RAX, RSP, 0);
        if (field->offset) {
            emit64_add_reg_imm(mod, RAX, (uint32_t)field->offset);
        }
        gen64_cxx_unregister_delete_object(mod, field->type, frame_offset);
    }
    emit64_pop_reg(mod, RAX);
}

static void gen64_cxx_unregister_delete_object(
    Module* mod, Type* object_type, int frame_offset) {
    CxxClass* cls = object_type ? object_type->cxx_class : NULL;
    Decl* destructor = cls && cls->destructor_method
        ? cls->destructor_method->decl : NULL;
    if (!cls) return;
    gen64_cxx_unregister_delete_members(mod, object_type, frame_offset);
    if (!destructor || !destructor->func_body || !destructor->link_name) {
        return;
    }
    emit64_push_reg(mod, RAX);
    gen64_symbol_address(mod, decl_link_name(destructor), 0u);
    emit64_mov_reg_reg(mod, RSI, RAX);
    emit64_mov_reg_mem(mod, RAX, RSP, 0);
    emit64_mov_reg_reg(mod, RDX, RAX);
    emit64_lea(mod, RDI, RBP, frame_offset);
    emit_byte(mod, 0xE8);
    {
        uint32_t call_offset = code_offset(mod);
        emit_dword(mod, 0u);
        add_func_call_ref64("rin_cpp_exception_unregister_cleanup", call_offset);
    }
    emit64_pop_reg(mod, RAX);
}

/* Register earlier array elements before the current element's direct
 * members.  The current element destructor is already running when it
 * throws, while the runtime must still see all preceding elements in reverse
 * destruction order. */
static void gen64_cxx_register_delete_array(
    Module* mod, Type* object_type, Decl* destructor, int frame_offset) {
    int previous_done;
    int previous_loop;
    if (!object_type || !object_type->cxx_class) return;
    if (destructor) {
        previous_done = new_label64();
        previous_loop = new_label64();
        emit64_mov_reg_mem(mod, RCX, RSP, 24); /* first element */
        emit64_label(mod, previous_loop);
        emit64_mov_reg_mem(mod, RDX, RSP, 0);
        emit64_cmp_reg_reg(mod, RCX, RDX);
        emit64_jcc_label(mod, CC64_AE, previous_done);
        emit64_mov_reg_reg(mod, RAX, RCX);
        emit64_push_reg(mod, RCX);
        gen64_cxx_register_delete_object(mod, object_type, frame_offset);
        emit64_pop_reg(mod, RCX);
        emit64_add_reg_imm(mod, RCX, (uint32_t)object_type->size);
        emit64_jmp_label(mod, previous_loop);
        emit64_label(mod, previous_done);
    }
    emit64_mov_reg_mem(mod, RAX, RSP, 0);
    gen64_cxx_register_delete_members(mod, object_type, frame_offset);
}

static void gen64_cxx_unregister_delete_array(
    Module* mod, Type* object_type, Decl* destructor, int frame_offset) {
    int previous_done;
    int previous_loop;
    if (!object_type || !object_type->cxx_class) return;
    emit64_mov_reg_mem(mod, RAX, RSP, 0);
    gen64_cxx_unregister_delete_members(mod, object_type, frame_offset);
    if (!destructor) return;
    previous_done = new_label64();
    previous_loop = new_label64();
    emit64_mov_reg_mem(mod, RCX, RSP, 24);
    emit64_label(mod, previous_loop);
    emit64_mov_reg_mem(mod, RDX, RSP, 0);
    emit64_cmp_reg_reg(mod, RCX, RDX);
    emit64_jcc_label(mod, CC64_AE, previous_done);
    emit64_mov_reg_reg(mod, RAX, RCX);
    emit64_push_reg(mod, RCX);
    gen64_cxx_unregister_delete_object(mod, object_type, frame_offset);
    emit64_pop_reg(mod, RCX);
    emit64_add_reg_imm(mod, RCX, (uint32_t)object_type->size);
    emit64_jmp_label(mod, previous_loop);
    emit64_label(mod, previous_done);
}

static void gen64_cxx_destroy_members(Module* mod, Type* object_type) {
    CxxClass* cls = object_type ? object_type->cxx_class : NULL;
    TypeField** fields = NULL;
    int field_count = 0;
    int field_index = 0;
    if (!cls) return;
    for (TypeParam* parameter = cls->fields; parameter;
         parameter = parameter->next) {
        if (!parameter->is_static && parameter->type &&
            (parameter->type->cxx_class ||
             gen64_cxx_class_array_element(parameter->type))) {
            ++field_count;
        }
    }
    if (field_count) fields = rcc_alloc(
        sizeof(*fields) * (size_t)field_count);
    for (TypeParam* parameter = cls->fields; parameter;
         parameter = parameter->next) {
        if (!parameter->is_static && parameter->type &&
            (parameter->type->cxx_class ||
             gen64_cxx_class_array_element(parameter->type))) {
            TypeField* field = gen64_cxx_constructor_field(
                object_type, parameter->name);
            if (field) fields[field_index++] = field;
        }
    }
    emit64_push_reg(mod, RAX);
    for (int index = field_index - 1; index >= 0; --index) {
        emit64_mov_reg_mem(mod, RCX, RSP, 0);
        if (fields[index]->offset) {
            emit64_add_reg_imm(mod, RCX,
                               (uint32_t)fields[index]->offset);
        }
        emit64_mov_reg_reg(mod, RAX, RCX);
        if (fields[index]->type->kind == TYPE_ARRAY) {
            gen64_cxx_destroy_class_array(mod, fields[index]->type);
        } else {
            gen64_cxx_destroy_complete(mod, fields[index]->type);
        }
    }
    emit64_pop_reg(mod, RAX);
    if (fields) rcc_free(fields);
}

static const Type* gen64_cxx_class_array_element(const Type* type) {
    bool is_array = false;
    while (type && type->kind == TYPE_ARRAY) {
        if (!type->base || type->array_len <= 0 || type->size <= 0) {
            return NULL;
        }
        is_array = true;
        type = type->base;
    }
    return is_array && type && type->cxx_class ? type : NULL;
}

static bool gen64_cxx_implicit_default_array_element_supported(
    const Type* type) {
    const CxxClass* cls = type ? type->cxx_class : NULL;
    if (!cls || !type->is_complete || cls->constructors ||
        cls->base_count != 0 || cls->virtual_base_count != 0 ||
        cls->vtable_size != 0 || cls->has_field_initializer ||
        type->cleanup_function || type->cleanup_field) {
        return false;
    }
    if (cls->destructor_method) {
        const Decl* destructor = cls->destructor_method->decl;
        if (!destructor || !destructor->func_body ||
            !destructor->func_is_noexcept || destructor->func_params) {
            return false;
        }
    }
    for (const TypeParam* field = cls->fields; field; field = field->next) {
        if (field->is_static) continue;
        if (!field->type || field->initializer ||
            !type_is_scalar(field->type) || field->type->is_const ||
            field->type->is_reference || field->type->is_atomic) {
            return false;
        }
    }
    return true;
}

static bool gen64_cxx_class_array_count(const Type* array_type,
                                        const Type* element_type,
                                        uint64_t* count) {
    uint64_t element_count;
    if (!array_type || array_type->kind != TYPE_ARRAY ||
        !element_type || !element_type->cxx_class ||
        element_type->size <= 0 || array_type->size <= 0 ||
        (uint64_t)element_type->size > (uint64_t)INT32_MAX ||
        array_type->size % element_type->size != 0) {
        return false;
    }
    element_count = (uint64_t)array_type->size /
        (uint64_t)element_type->size;
    if (element_count == 0u) return false;
    if (count) *count = element_count;
    return true;
}

static bool gen64_cxx_destructor_cleanup_hook_supported(const Type* type) {
    if (!type) return false;
    if (!type->cleanup_function && !type->cleanup_field) return true;
    if (!type->cleanup_function || !type->cleanup_function[0] ||
        !type->cleanup_field || !type->cxx_class ||
        !type->cxx_class->destructor_method) {
        return false;
    }
    for (const TypeField* field = type->fields; field; field = field->next) {
        if (field != type->cleanup_field) continue;
        return field->type && field->type->size > 0 &&
            field->type->size <= 8 &&
            (type_is_integer(field->type) ||
             field->type->kind == TYPE_ENUM ||
             field->type->kind == TYPE_PTR);
    }
    return false;
}

static bool gen64_cxx_destructor_subobjects_supported(
    const CxxClass* cls, unsigned depth) {
    const TypeParam* field;
    if (!cls || !cls->type || depth >= 64u ||
        cls->virtual_base_count != 0 ||
        !gen64_cxx_destructor_cleanup_hook_supported(cls->type)) {
        return false;
    }
    if (cls->destructor_method) {
        const Decl* destructor = cls->destructor_method->decl;
        if (!destructor || !destructor->func_body ||
            !destructor->func_is_cxx_destructor ||
            !destructor->func_is_noexcept || !destructor->func_this_param ||
            destructor->func_params) {
            return false;
        }
    }
    for (int index = 0; index < cls->base_count; ++index) {
        if (!cls->bases[index].base || cls->bases[index].is_virtual ||
            !cls->base_offsets || cls->base_offsets[index] < 0 ||
            !gen64_cxx_destructor_subobjects_supported(
                cls->bases[index].base, depth + 1u)) {
            return false;
        }
    }
    for (field = cls->fields; field; field = field->next) {
        const Type* type = field->type;
        if (field->is_static || !type) continue;
        if (!gen64_cxx_destructor_cleanup_hook_supported(type)) {
            return false;
        }
        if (type->kind == TYPE_ARRAY) {
            const Type* element_type = gen64_cxx_class_array_element(type);
            if (element_type) {
                uint64_t element_count;
                if (!gen64_cxx_class_array_count(
                        type, element_type, &element_count) ||
                    !gen64_cxx_destructor_subobjects_supported(
                        element_type->cxx_class, depth + 1u)) {
                    return false;
                }
            }
            continue;
        }
        if (type->cxx_class &&
            !gen64_cxx_destructor_subobjects_supported(
                type->cxx_class, depth + 1u)) {
            return false;
        }
    }
    return true;
}

static void gen64_cxx_destroy_class_array(Module* mod, Type* array_type) {
    const Type* element_type = gen64_cxx_class_array_element(array_type);
    uint64_t element_count;
    int loop;
    int done;
    if (!gen64_cxx_class_array_count(
            array_type, element_type, &element_count)) {
        rcc_fatal("validated C++ class-array destructor has invalid layout");
    }
    loop = new_label64();
    done = new_label64();
    emit64_push_reg(mod, RAX); /* array base */
    emit64_mov_reg_mem(mod, RAX, RSP, 0);
    emit64_mov_reg_imm64(mod, RCX, (uint64_t)array_type->size);
    emit64_add_reg_reg(mod, RAX, RCX);
    emit64_push_reg(mod, RAX); /* one-past-end cursor */
    emit64_label(mod, loop);
    emit64_mov_reg_mem(mod, RCX, RSP, 0);
    emit64_sub_reg_imm(mod, RCX, (int32_t)element_type->size);
    emit64_mov_reg_mem(mod, RDX, RSP, 8);
    emit64_cmp_reg_reg(mod, RCX, RDX);
    emit64_jcc_label(mod, CC64_B, done);
    emit64_mov_mem_reg(mod, RSP, 0, RCX);
    emit64_mov_reg_reg(mod, RAX, RCX);
    gen64_cxx_destroy_complete(mod, (Type*)element_type);
    emit64_jmp_label(mod, loop);
    emit64_label(mod, done);
    emit64_add_reg_imm(mod, RSP, 16);
}

static void gen64_cxx_destroy_bases(Module* mod, Type* object_type) {
    CxxClass* cls = object_type ? object_type->cxx_class : NULL;
    if (!cls || cls->base_count <= 0 || !cls->base_offsets) return;
    emit64_push_reg(mod, RAX);
    for (int index = cls->base_count - 1; index >= 0; --index) {
        CxxClass* base = cls->bases[index].base;
        if (!base || cls->bases[index].is_virtual ||
            cls->base_offsets[index] < 0) {
            continue;
        }
        emit64_mov_reg_mem(mod, RCX, RSP, 0);
        if (cls->base_offsets[index]) {
            emit64_add_reg_imm(mod, RCX,
                               (uint32_t)cls->base_offsets[index]);
        }
        emit64_mov_reg_reg(mod, RAX, RCX);
        gen64_cxx_destroy_complete(mod, base->type);
    }
    emit64_pop_reg(mod, RAX);
}

static void gen64_cxx_destroy_subobjects(Module* mod, Type* object_type) {
    gen64_cxx_destroy_members(mod, object_type);
    gen64_cxx_destroy_bases(mod, object_type);
}

static void gen64_cxx_destroy_current_function_subobjects(Module* mod) {
    Decl* declaration = current_function_decl64;
    CxxClass* cls = declaration && declaration->func_method_owner
        ? declaration->func_method_owner->cxx_class : NULL;
    if (!declaration || !declaration->func_is_cxx_destructor || !cls ||
        !declaration->func_this_param ||
        !gen64_cxx_destructor_subobjects_supported(cls, 0u)) {
        return;
    }
    emit64_load_typed(mod, RAX, RBP,
                      declaration->func_this_param->var_offset,
                      declaration->func_this_param->type);
    gen64_cxx_destroy_subobjects(mod, cls->type);
}

static void gen64_cxx_destroy_complete(Module* mod, Type* object_type) {
    CxxClass* cls = object_type ? object_type->cxx_class : NULL;
    Decl* destructor = cls && cls->destructor_method
        ? cls->destructor_method->decl : NULL;
    if (!object_type || !cls) return;
    emit64_push_reg(mod, RAX);
    if (destructor && destructor->func_body && destructor->link_name) {
        emit64_mov_reg_mem(mod, RCX, RSP, 0);
        emit64_mov_reg_reg(mod, RDI, RCX);
        emit_byte(mod, 0xE8);
        {
            uint32_t call_offset = code_offset(mod);
            emit_dword(mod, 0u);
            add_func_call_ref64(decl_link_name(destructor), call_offset);
        }
    } else if (object_type->cleanup_function &&
               object_type->cleanup_field) {
        int skip_cleanup = new_label64();
        TypeField* field = object_type->cleanup_field;
        emit64_mov_reg_mem(mod, RCX, RSP, 0);
        emit64_load_typed(mod, RAX, RCX, field->offset, field->type);
        emit64_compare_constant(mod, RAX, object_type->cleanup_invalid);
        emit64_jcc_label(mod, CC64_E, skip_cleanup);
        emit64_mov_reg_reg(mod, RDI, RAX);
        emit_byte(mod, 0xE8);
        {
            uint32_t call_offset = code_offset(mod);
            emit_dword(mod, 0u);
            add_func_call_ref64(object_type->cleanup_function, call_offset);
        }
        emit64_label(mod, skip_cleanup);
    }
    if (!destructor || !destructor->func_body ||
        !gen64_cxx_destructor_subobjects_supported(cls, 0u)) {
        emit64_mov_reg_mem(mod, RAX, RSP, 0);
        gen64_cxx_destroy_subobjects(mod, object_type);
    }
    emit64_pop_reg(mod, RAX);
}

static void gen64_cxx_init_class_array(Module* mod, Expr* expr) {
    Type* object_type = expr ? expr->call_new_type : NULL;
    TypeField* field = object_type ? object_type->fields : NULL;
    ExprList* argument;
    size_t initialized_count = 0u;
    const char* destructor_name =
        gen64_cxx_array_element_destructor_name(expr);
    const char* deallocation_name = gen64_cxx_array_deallocation_name(expr);
    bool register_deallocation = expr && expr->call_new_array_cookie &&
        !(expr->call_args && expr->call_args->next);
    CxxArrayPlacementCleanupThunk* cleanup_thunk;
    size_t cleanup_record_size = 0u;

    if (!object_type || !field || object_type->size <= 0 ||
        !expr || !expr->call_new_count || !expr->call_new_constructor) {
        SourceLoc location;
        codegen64_expr_loc(&location, expr);
        rcc_error(location,
                  "array new constructor has invalid element storage");
        return;
    }
    cleanup_thunk = module_add_cxx_array_placement_cleanup_thunk(mod, expr);
    if (cleanup_thunk) {
        cleanup_record_size =
            gen64_cxx_array_placement_cleanup_record_size64(cleanup_thunk);
    }
    if (expr->call_new_array_cookie) {
        gen64_cxx_alloc_array_cookie(mod, expr, cleanup_thunk, true);
        if (register_deallocation) {
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_sub_reg_imm(mod, RCX, 8);
            gen64_cxx_change_current_cleanup_pointer(
                mod, deallocation_name, RCX, false);
        } else if (cleanup_thunk) {
            emit64_mov_reg_reg(mod, RCX, RSP);
            gen64_cxx_change_current_cleanup_pointer(
                mod, cleanup_thunk->callback_name, RCX, false);
        }
        emit64_push_reg(mod, RAX);           /* user base */
        emit64_push_reg(mod, RAX);           /* current */
    } else {
        gen64_expr(mod, expr->call_new_count);
        emit64_sub_reg_imm(mod, RSP, 24);
        emit64_mov_mem_reg(mod, RSP, 0, RAX);  /* count */
    emit64_mov_reg_imm32(mod, RCX, (uint32_t)object_type->size);
    emit64_imul_reg_reg(mod, RAX, RCX);
    emit64_mov_reg_reg(mod, RDI, RAX);
    emit_byte(mod, 0xE8);
    {
        uint32_t call_offset = code_offset(mod);
        emit_dword(mod, 0u);
        add_func_call_ref64("rin_malloc", call_offset);
    }
        emit64_mov_mem_reg(mod, RSP, 8, RAX);  /* base */
        emit64_mov_mem_reg(mod, RSP, 16, RAX); /* current */
    }
    for (argument = expr->call_new_args; argument;
         argument = argument->next) {
        emit64_mov_reg_mem(mod, RCX, RSP,
                           expr->call_new_array_cookie ? 0 : 16);
        gen64_cxx_initialize_object_with_zero(
            mod, object_type, expr->call_new_constructor, argument,
            gen64_cxx_value_initialization_zeroes_constructor(
                expr->call_new_constructor, expr->call_new_value_init));
        emit64_mov_reg_mem(mod, RCX, RSP,
                           expr->call_new_array_cookie ? 0 : 16);
        if (expr->call_new_array_cookie && destructor_name) {
            gen64_cxx_change_current_cleanup_pointer(
                mod, destructor_name, RCX, false);
        }
        emit64_add_reg_imm(mod, RCX, (uint32_t)object_type->size);
        emit64_mov_mem_reg(mod, RSP,
                           expr->call_new_array_cookie ? 0 : 16, RCX);
        ++initialized_count;
    }
    if (expr->call_new_array_cookie) {
        if (destructor_name) {
            emit64_mov_reg_mem(mod, RCX, RSP, 0);
            while (initialized_count > 0u) {
                emit64_sub_reg_imm(
                    mod, RCX, (uint32_t)object_type->size);
                gen64_cxx_change_current_cleanup_pointer(
                    mod, destructor_name, RCX, true);
                --initialized_count;
            }
        }
        if (register_deallocation) {
            emit64_mov_reg_mem(mod, RCX, RSP, 8);
            emit64_sub_reg_imm(mod, RCX, 8);
            gen64_cxx_change_current_cleanup_pointer(
                mod, deallocation_name, RCX, true);
        } else if (cleanup_thunk) {
            emit64_mov_reg_reg(mod, RCX, RSP);
            emit64_add_reg_imm(mod, RCX, 16);
            gen64_cxx_change_current_cleanup_pointer(
                mod, cleanup_thunk->callback_name, RCX, true);
        }
    }
    emit64_mov_reg_mem(mod, RAX, RSP, 8);
    emit64_add_reg_imm(mod, RSP,
                       expr->call_new_array_cookie ? 16 : 24);
    if (cleanup_thunk && expr->call_new_array_cookie) {
        emit64_add_reg_imm(mod, RSP, (uint32_t)cleanup_record_size);
    }
}

static void gen64_cxx_init_default_class_array(Module* mod, Expr* expr) {
    Type* object_type = expr ? expr->call_new_type : NULL;
    const char* destructor_name =
        gen64_cxx_array_element_destructor_name(expr);
    const char* deallocation_name = gen64_cxx_array_deallocation_name(expr);
    CxxArrayPlacementCleanupThunk* cleanup_thunk;
    size_t cleanup_record_size = 0u;
    bool register_deallocation = expr && expr->call_new_array_cookie &&
        !(expr->call_args && expr->call_args->next);
    int loop;
    int done;
    int cleanup_loop;
    int cleanup_done;

    if (!object_type || object_type->size <= 0 ||
        !expr || !expr->call_new_count || !expr->call_new_constructor) {
        SourceLoc location;
        codegen64_expr_loc(&location, expr);
        rcc_error(location,
                  "array new default constructor has invalid element storage");
        return;
    }
    if (expr->call_new_array_cookie) {
        int cookie_loop = new_label64();
        int cookie_done = new_label64();
        cleanup_thunk = module_add_cxx_array_placement_cleanup_thunk(
            mod, expr);
        if (cleanup_thunk) {
            cleanup_record_size =
                gen64_cxx_array_placement_cleanup_record_size64(
                    cleanup_thunk);
        }
        gen64_cxx_alloc_array_cookie(mod, expr, cleanup_thunk, true);
        if (register_deallocation) {
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_sub_reg_imm(mod, RCX, 8);
            gen64_cxx_change_current_cleanup_pointer(
                mod, deallocation_name, RCX, false);
        } else if (cleanup_thunk) {
            emit64_mov_reg_reg(mod, RCX, RSP);
            gen64_cxx_change_current_cleanup_pointer(
                mod, cleanup_thunk->callback_name, RCX, false);
        }
        emit64_push_reg(mod, RAX);           /* user base */
        emit64_push_reg(mod, RAX);           /* current */
        emit64_mov_reg_reg(mod, RCX, RAX);
        emit64_sub_reg_imm(mod, RCX, 8);
        emit64_mov_reg_mem(mod, RDX, RCX, 0);
        emit64_push_reg(mod, RDX);           /* count, current, user */
        emit64_cmp_reg_imm(mod, RDX, 0);
        emit64_jcc_label(mod, CC64_E, cookie_done);
        emit64_label(mod, cookie_loop);
        emit64_mov_reg_mem(mod, RCX, RSP, 8);
        gen64_cxx_initialize_object_with_zero(
            mod, object_type, expr->call_new_constructor,
            expr->call_new_default_args,
            gen64_cxx_value_initialization_zeroes_constructor(
                expr->call_new_constructor, expr->call_new_value_init));
        if (destructor_name) {
            emit64_mov_reg_mem(mod, RCX, RSP, 8);
            gen64_cxx_change_current_cleanup_pointer(
                mod, destructor_name, RCX, false);
        }
        emit64_mov_reg_mem(mod, RCX, RSP, 8);
        emit64_add_reg_imm(mod, RCX, (uint32_t)object_type->size);
        emit64_mov_mem_reg(mod, RSP, 8, RCX);
        emit64_mov_reg_mem(mod, RDX, RSP, 0);
        emit64_sub_reg_imm(mod, RDX, 1);
        emit64_mov_mem_reg(mod, RSP, 0, RDX);
        emit64_cmp_reg_imm(mod, RDX, 0);
        emit64_jcc_label(mod, CC64_NE, cookie_loop);
        emit64_label(mod, cookie_done);
        if (destructor_name) {
            emit64_mov_reg_mem(mod, RCX, RSP, 16);
            emit64_sub_reg_imm(mod, RCX, 8);
            emit64_mov_reg_mem(mod, RDX, RCX, 0);
            emit64_mov_mem_reg(mod, RSP, 0, RDX);
            cleanup_loop = new_label64();
            cleanup_done = new_label64();
            emit64_label(mod, cleanup_loop);
            emit64_mov_reg_mem(mod, RDX, RSP, 0);
            emit64_cmp_reg_imm(mod, RDX, 0);
            emit64_jcc_label(mod, CC64_E, cleanup_done);
            emit64_mov_reg_mem(mod, RCX, RSP, 8);
            emit64_sub_reg_imm(mod, RCX, (uint32_t)object_type->size);
            emit64_mov_mem_reg(mod, RSP, 8, RCX);
            gen64_cxx_change_current_cleanup_pointer(
                mod, destructor_name, RCX, true);
            emit64_mov_reg_mem(mod, RDX, RSP, 0);
            emit64_sub_reg_imm(mod, RDX, 1);
            emit64_mov_mem_reg(mod, RSP, 0, RDX);
            emit64_jmp_label(mod, cleanup_loop);
            emit64_label(mod, cleanup_done);
        }
        if (register_deallocation) {
            emit64_mov_reg_mem(mod, RCX, RSP, 16);
            emit64_sub_reg_imm(mod, RCX, 8);
            gen64_cxx_change_current_cleanup_pointer(
                mod, deallocation_name, RCX, true);
        } else if (cleanup_thunk) {
            emit64_mov_reg_reg(mod, RCX, RSP);
            emit64_add_reg_imm(mod, RCX, 24);
            gen64_cxx_change_current_cleanup_pointer(
                mod, cleanup_thunk->callback_name, RCX, true);
        }
        emit64_mov_reg_mem(mod, RAX, RSP, 16);
        emit64_add_reg_imm(mod, RSP, 24);
        if (cleanup_thunk) {
            emit64_add_reg_imm(mod, RSP, (uint32_t)cleanup_record_size);
        }
        return;
    }
    gen64_expr(mod, expr->call_new_count);
    emit64_sub_reg_imm(mod, RSP, 24);
    emit64_mov_mem_reg(mod, RSP, 0, RAX);  /* count */
    emit64_mov_reg_imm32(mod, RCX, (uint32_t)object_type->size);
    emit64_imul_reg_reg(mod, RAX, RCX);
    emit64_mov_reg_reg(mod, RDI, RAX);
    emit_byte(mod, 0xE8);
    {
        uint32_t call_offset = code_offset(mod);
        emit_dword(mod, 0u);
        add_func_call_ref64("rin_malloc", call_offset);
    }
    emit64_mov_mem_reg(mod, RSP, 8, RAX);  /* base */
    emit64_mov_mem_reg(mod, RSP, 16, RAX); /* current */
    emit64_mov_reg_mem(mod, RCX, RSP, 16);
    emit64_mov_reg_mem(mod, RDX, RSP, 0);
    loop = new_label64();
    done = new_label64();
    emit64_cmp_reg_imm(mod, RDX, 0);
    emit64_jcc_label(mod, CC64_E, done);
    emit64_label(mod, loop);
    /* The constructor body may clobber the loop cursor and count. */
    emit64_push_reg(mod, RDX);
    emit64_push_reg(mod, RCX);
    gen64_cxx_initialize_object_with_zero(
        mod, object_type, expr->call_new_constructor,
        expr->call_new_default_args,
        gen64_cxx_value_initialization_zeroes_constructor(
            expr->call_new_constructor, expr->call_new_value_init));
    emit64_pop_reg(mod, RCX);
    emit64_pop_reg(mod, RDX);
    emit64_add_reg_imm(mod, RCX, (uint32_t)object_type->size);
    emit64_sub_reg_imm(mod, RDX, 1);
    emit64_cmp_reg_imm(mod, RDX, 0);
    emit64_jcc_label(mod, CC64_NE, loop);
    emit64_label(mod, done);
    emit64_mov_reg_mem(mod, RAX, RSP, 8);
    emit64_add_reg_imm(mod, RSP, 24);
}

static void gen64_cxx_new(Module* mod, Expr* expr) {
    Type* object_type = expr ? expr->call_new_type : NULL;
    TypeField* field;
    ExprList* argument;
    bool saved_is_new;
    bool initialize;
    bool register_deallocation;
    CxxArrayPlacementCleanupThunk* placement_cleanup_thunk = NULL;
    size_t placement_cleanup_record_size = 0u;
    const char* deallocation_name = gen64_cxx_array_deallocation_name(expr);

    if (!object_type || object_type->size <= 0) {
        SourceLoc location;
        codegen64_expr_loc(&location, expr);
        rcc_error(location, "C++ new expression has no complete storage type");
        return;
    }
    if (expr->call_new_is_array && expr->call_new_constructor &&
        expr->call_new_args) {
        gen64_cxx_init_class_array(mod, expr);
        return;
    }
    if (expr->call_new_is_array && expr->call_new_constructor &&
        !expr->call_new_args) {
        gen64_cxx_init_default_class_array(mod, expr);
        return;
    }
    if (expr->call_new_is_array &&
        expr->call_new_default_member_initializers) {
        gen64_cxx_init_default_member_array(mod, expr);
        return;
    }
    if (expr->call_new_is_array && expr->call_new_value_init) {
        gen64_cxx_zero_array(mod, expr);
        return;
    }
    if (expr->call_new_is_array && expr->call_new_args) {
        gen64_cxx_init_array(mod, expr);
        return;
    }
    if (expr->call_new_is_array && expr->call_new_array_cookie) {
        gen64_cxx_alloc_array_cookie(mod, expr, NULL, true);
        return;
    }
    bool needs_placement_cleanup =
        !expr->call_new_is_array && expr->call_args &&
        expr->call_args->next &&
        codegen_cxx_new_initializer_may_throw(expr) &&
        expr->call_new_placement_deallocation_function;
    if (needs_placement_cleanup) {
        placement_cleanup_thunk = module_add_cxx_array_placement_cleanup_thunk(
            mod, expr);
        if (!placement_cleanup_thunk) {
            rcc_fatal("validated scalar placement delete has no cleanup thunk");
        }
        placement_cleanup_record_size =
            gen64_cxx_array_placement_cleanup_record_size64(
                placement_cleanup_thunk);
        gen64_cxx_alloc_array_cookie(
            mod, expr, placement_cleanup_thunk, false);
        emit64_mov_reg_reg(mod, RCX, RSP);
        gen64_cxx_change_current_cleanup_pointer(
            mod, placement_cleanup_thunk->callback_name, RCX, false);
    } else {
        saved_is_new = expr->call_is_new;
        expr->call_is_new = false;
        gen64_expr(mod, expr);
        expr->call_is_new = saved_is_new;
    }

    if (expr->call_new_is_array) {
        return;
    }
    argument = expr->call_new_args;
    initialize = expr->call_new_value_init ||
                 expr->call_new_default_member_initializers ||
                 expr->call_new_constructor != NULL ||
                 argument != NULL;
    if (!initialize) return;

    /* A throwing scalar initializer releases ordinary new-expression storage
     * through the selected deallocator. Placement new has a different
     * deallocation signature and is tracked separately. */
    register_deallocation = !placement_cleanup_thunk &&
        !(expr->call_args && expr->call_args->next) &&
        codegen_cxx_new_initializer_may_throw(expr);
    if (register_deallocation) {
        gen64_cxx_change_current_cleanup_pointer(
            mod, deallocation_name, RAX, false);
    }

    emit64_push_reg(mod, RAX);
    emit64_mov_reg_mem(mod, RCX, RSP, 0);
    if (expr->call_new_default_member_initializers) {
        if (expr->call_new_value_init) {
            gen64_cxx_zero_object(mod, object_type, RCX);
        }
        gen64_cxx_initialize_default_members(mod, object_type);
        if (register_deallocation) {
            emit64_mov_reg_mem(mod, RCX, RSP, 0);
            gen64_cxx_change_current_cleanup_pointer(
                mod, deallocation_name, RCX, true);
        }
        if (placement_cleanup_thunk) {
            emit64_mov_reg_reg(mod, RCX, RSP);
            emit64_add_reg_imm(mod, RCX, 8);
            gen64_cxx_change_current_cleanup_pointer(
                mod, placement_cleanup_thunk->callback_name, RCX, true);
        }
        emit64_pop_reg(mod, RAX);
        if (placement_cleanup_thunk) {
            emit64_add_reg_imm(
                mod, RSP, (uint32_t)placement_cleanup_record_size);
        }
        return;
    }
    if (expr->call_new_constructor) {
        gen64_cxx_initialize_object_with_zero(
            mod, object_type, expr->call_new_constructor, argument,
            gen64_cxx_value_initialization_zeroes_constructor(
                expr->call_new_constructor, expr->call_new_value_init));
        if (register_deallocation) {
            emit64_mov_reg_mem(mod, RCX, RSP, 0);
            gen64_cxx_change_current_cleanup_pointer(
                mod, deallocation_name, RCX, true);
        }
        if (placement_cleanup_thunk) {
            emit64_mov_reg_reg(mod, RCX, RSP);
            emit64_add_reg_imm(mod, RCX, 8);
            gen64_cxx_change_current_cleanup_pointer(
                mod, placement_cleanup_thunk->callback_name, RCX, true);
        }
        emit64_pop_reg(mod, RAX);
        if (placement_cleanup_thunk) {
            emit64_add_reg_imm(
                mod, RSP, (uint32_t)placement_cleanup_record_size);
        }
        return;
    }
    if (expr->call_new_copy_init) {
        if (!argument || argument->next ||
            (object_type->kind != TYPE_STRUCT &&
             object_type->kind != TYPE_UNION)) {
            rcc_fatal("validated C++ new copy initializer metadata is incomplete");
        }
        gen64_lvalue(mod, argument->expr);
        emit64_mov_reg_reg(mod, RDX, RAX);
        emit64_mov_reg_mem(mod, RCX, RSP, 0);
        int offset = 0;
        for (; offset + 8 <= object_type->size; offset += 8) {
            emit64_mov_reg_mem(mod, RAX, RDX, offset);
            emit64_mov_mem_reg(mod, RCX, offset, RAX);
        }
        if (offset + 4 <= object_type->size) {
            emit64_mov_reg_mem(mod, RAX, RDX, offset);
            emit64_store_typed(mod, RCX, offset, RAX, type_uint);
            offset += 4;
        }
        while (offset < object_type->size) {
            emit64_load_typed(mod, RAX, RDX, offset, type_uchar);
            emit64_store_typed(mod, RCX, offset, RAX, type_uchar);
            ++offset;
        }
        if (register_deallocation) {
            emit64_mov_reg_mem(mod, RCX, RSP, 0);
            gen64_cxx_change_current_cleanup_pointer(
                mod, deallocation_name, RCX, true);
        }
        if (placement_cleanup_thunk) {
            emit64_mov_reg_reg(mod, RCX, RSP);
            emit64_add_reg_imm(mod, RCX, 8);
            gen64_cxx_change_current_cleanup_pointer(
                mod, placement_cleanup_thunk->callback_name, RCX, true);
        }
        emit64_pop_reg(mod, RAX);
        if (placement_cleanup_thunk) {
            emit64_add_reg_imm(
                mod, RSP, (uint32_t)placement_cleanup_record_size);
        }
        return;
    }
    emit64_mov_reg_imm32(mod, RAX, 0u);
    if (object_type->kind == TYPE_STRUCT ||
        object_type->kind == TYPE_UNION) {
        int offset = 0;
        for (; offset + 8 <= object_type->size; offset += 8) {
            emit64_mov_mem_reg(mod, RCX, offset, RAX);
        }
        if (offset + 4 <= object_type->size) {
            emit64_store_typed(mod, RCX, offset, RAX, type_uint);
            offset += 4;
        }
        while (offset < object_type->size) {
            emit64_store_typed(mod, RCX, offset, RAX, type_uchar);
            ++offset;
        }
        field = object_type->fields;
        while (field && argument) {
            emit64_mov_reg_mem(mod, RCX, RSP, 0);
            gen64_expr(mod, argument->expr);
            emit64_store_typed(mod, RCX, field->offset, RAX, field->type);
            field = field->next;
            argument = argument->next;
        }
    } else if (argument) {
        emit64_mov_reg_mem(mod, RCX, RSP, 0);
        gen64_expr(mod, argument->expr);
        emit64_store_typed(mod, RCX, 0, RAX, object_type);
    } else {
        emit64_mov_reg_mem(mod, RCX, RSP, 0);
        emit64_store_typed(mod, RCX, 0, RAX, object_type);
    }
    if (register_deallocation) {
        emit64_mov_reg_mem(mod, RCX, RSP, 0);
        gen64_cxx_change_current_cleanup_pointer(
            mod, deallocation_name, RCX, true);
    }
    if (placement_cleanup_thunk) {
        emit64_mov_reg_reg(mod, RCX, RSP);
        emit64_add_reg_imm(mod, RCX, 8);
        gen64_cxx_change_current_cleanup_pointer(
            mod, placement_cleanup_thunk->callback_name, RCX, true);
    }
    emit64_pop_reg(mod, RAX);
    if (placement_cleanup_thunk) {
        emit64_add_reg_imm(
            mod, RSP, (uint32_t)placement_cleanup_record_size);
    }
}

static void gen64_cxx_array_destructor(Module* mod, Expr* expr) {
    Type* object_type;
    Decl* destructor;
    Decl* cleanup;
    TypeField* field;
    const char* deallocation_name;
    int loop;
    int free_label;
    int done;
    if (!expr || !expr->call_args || !expr->call_args->expr ||
        !expr->call_args->expr->type ||
        expr->call_args->expr->type->kind != TYPE_PTR) {
        rcc_fatal("validated C++ array delete has incomplete operand metadata");
    }
    object_type = expr->call_delete_object_type
        ? expr->call_delete_object_type : expr->call_args->expr->type->base;
    destructor = expr->call_delete_array_destructor;
    cleanup = expr->call_delete_array_cleanup;
    field = expr->call_delete_array_cleanup_field;
    deallocation_name = expr->call_delete_deallocation_function
        ? decl_link_name(expr->call_delete_deallocation_function)
        : "rin_free";
    if (!object_type || object_type->size <= 0 ||
        (!destructor && (!cleanup || !field) &&
         !object_type->cxx_class)) {
        rcc_fatal("validated C++ array delete has incomplete destructor metadata");
    }

    done = new_label64();
    gen64_expr(mod, expr->call_args->expr);
    emit64_cmp_reg_imm(mod, RAX, 0);
    emit64_jcc_label(mod, CC64_E, done);
    emit64_push_reg(mod, RAX);                 /* user pointer */
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_sub_reg_imm(mod, RCX, 8);
    emit64_mov_reg_mem(mod, RDX, RCX, 0);      /* element count */
    emit64_push_reg(mod, RCX);                 /* allocator pointer */
    emit64_push_reg(mod, RDX);                 /* remaining count */
    emit64_push_reg(mod, RAX);                 /* current element */
    free_label = new_label64();
    loop = new_label64();
    emit64_cmp_reg_imm(mod, RDX, 0);
    emit64_jcc_label(mod, CC64_E, free_label);

    /* delete[] destroys the last constructed element first. */
    emit64_mov_reg_mem(mod, RAX, RSP, 0);
    emit64_mov_reg_mem(mod, RCX, RSP, 8);
    emit64_sub_reg_imm(mod, RCX, 1);
    emit64_mov_reg_imm32(mod, RDX, (uint32_t)object_type->size);
    emit64_imul_reg_reg(mod, RCX, RDX);
    emit64_add_reg_reg(mod, RAX, RCX);
    emit64_mov_mem_reg(mod, RSP, 0, RAX);

    if (active_cxx_exception_cleanup_frame_offset64 != INT_MAX) {
        if (!destructor) {
            rcc_error(expr->loc,
                      "exception-aware delete[] requires an explicit element destructor");
        }
        gen64_cxx_register_delete_array(
            mod, object_type, destructor,
            active_cxx_exception_cleanup_frame_offset64);
    }
    emit64_label(mod, loop);
    if (destructor) {
        emit64_mov_reg_mem(mod, RDI, RSP, 0);
        emit_byte(mod, 0xE8);
        {
            uint32_t call_offset = code_offset(mod);
            emit_dword(mod, 0u);
            add_func_call_ref64(decl_link_name(destructor), call_offset);
        }
        emit64_mov_reg_mem(mod, RAX, RSP, 0);
        if (active_cxx_exception_cleanup_frame_offset64 != INT_MAX) {
            gen64_cxx_unregister_delete_array(
                mod, object_type, destructor,
                active_cxx_exception_cleanup_frame_offset64);
        }
        gen64_cxx_destroy_members(mod, object_type);
    } else if (!cleanup || !field) {
        emit64_mov_reg_mem(mod, RAX, RSP, 0);
        gen64_cxx_destroy_complete(mod, object_type);
    } else {
        int skip_cleanup = new_label64();
        emit64_mov_reg_mem(mod, RCX, RSP, 0);
        emit64_load_typed(mod, RAX, RCX, field->offset, field->type);
        emit64_compare_constant(mod, RAX,
                                expr->call_delete_array_cleanup_invalid);
        emit64_jcc_label(mod, CC64_E, skip_cleanup);
        emit64_mov_reg_reg(mod, RDI, RAX);
        emit_byte(mod, 0xE8);
        {
            uint32_t call_offset = code_offset(mod);
            emit_dword(mod, 0u);
            add_func_call_ref64(decl_link_name(cleanup), call_offset);
        }
        emit64_label(mod, skip_cleanup);
        emit64_mov_reg_mem(mod, RAX, RSP, 0);
        if (active_cxx_exception_cleanup_frame_offset64 != INT_MAX) {
            gen64_cxx_unregister_delete_array(
                mod, object_type, destructor,
                active_cxx_exception_cleanup_frame_offset64);
        }
        gen64_cxx_destroy_members(mod, object_type);
    }
    emit64_mov_reg_mem(mod, RCX, RSP, 0);
    emit64_sub_reg_imm(mod, RCX, (uint32_t)object_type->size);
    emit64_mov_mem_reg(mod, RSP, 0, RCX);
    emit64_mov_reg_mem(mod, RDX, RSP, 8);
    emit64_sub_reg_imm(mod, RDX, 1);
    emit64_mov_mem_reg(mod, RSP, 8, RDX);
    emit64_cmp_reg_imm(mod, RDX, 0);
    emit64_jcc_label(mod, CC64_NE, loop);

    emit64_label(mod, free_label);
    emit64_mov_reg_mem(mod, RDI, RSP, 16);     /* allocator pointer */
    emit_byte(mod, 0xE8);
    {
        uint32_t free_offset = code_offset(mod);
        emit_dword(mod, 0u);
        add_func_call_ref64(deallocation_name, free_offset);
    }
    emit64_add_reg_imm(mod, RSP, 32);
    emit64_mov_reg_imm32(mod, RAX, 0u);
    emit64_label(mod, done);
}

static void gen64_cxx_delete(Module* mod, Expr* expr) {
    Decl* destructor = expr ? expr->call_delete_destructor : NULL;
    Decl* cleanup = expr ? expr->call_delete_cleanup : NULL;
    TypeField* field = expr ? expr->call_delete_cleanup_field : NULL;
    const char* deallocation_name = expr &&
            expr->call_delete_deallocation_function
        ? decl_link_name(expr->call_delete_deallocation_function)
        : "rin_free";
    int skip_cleanup;
    int done;

    if (destructor) {
        if (!expr->call_args || !expr->call_args->expr ||
            !destructor->link_name) {
            rcc_error(expr ? expr->loc : (SourceLoc){"<delete>", 0, 0},
                      "C++ delete destructor metadata is incomplete");
            return;
        }
        done = new_label64();
        gen64_expr(mod, expr->call_args->expr);
        emit64_cmp_reg_imm(mod, RAX, 0);
        emit64_jcc_label(mod, CC64_E, done);
        if (active_cxx_exception_cleanup_frame_offset64 != INT_MAX) {
            gen64_cxx_register_delete_members(
                mod, expr->call_delete_object_type,
                active_cxx_exception_cleanup_frame_offset64);
        }
        emit64_push_reg(mod, RAX);
        emit64_mov_reg_mem(mod, RDI, RSP, 0);
        emit_byte(mod, 0xE8);
        {
            uint32_t call_offset = code_offset(mod);
            emit_dword(mod, 0);
            add_func_call_ref64(decl_link_name(destructor), call_offset);
        }
        emit64_mov_reg_mem(mod, RAX, RSP, 0);
        if (active_cxx_exception_cleanup_frame_offset64 != INT_MAX) {
            gen64_cxx_unregister_delete_members(
                mod, expr->call_delete_object_type,
                active_cxx_exception_cleanup_frame_offset64);
        }
        gen64_cxx_destroy_members(mod, expr->call_delete_object_type);
        emit64_mov_reg_mem(mod, RDI, RSP, 0);
        emit_byte(mod, 0xE8);
        {
            uint32_t free_offset = code_offset(mod);
            emit_dword(mod, 0);
            add_func_call_ref64(deallocation_name, free_offset);
        }
        emit64_add_reg_imm(mod, RSP, 8);
        emit64_mov_reg_imm32(mod, RAX, 0u);
        emit64_label(mod, done);
        return;
    }
    if (!cleanup || !field || !expr->call_args ||
        !expr->call_args->expr) {
        if (expr->call_delete_object_type && expr->call_args &&
            expr->call_args->expr) {
            done = new_label64();
            gen64_expr(mod, expr->call_args->expr);
            emit64_cmp_reg_imm(mod, RAX, 0);
            emit64_jcc_label(mod, CC64_E, done);
            if (active_cxx_exception_cleanup_frame_offset64 != INT_MAX) {
                gen64_cxx_register_delete_members(
                    mod, expr->call_delete_object_type,
                    active_cxx_exception_cleanup_frame_offset64);
            }
            emit64_push_reg(mod, RAX);
            emit64_mov_reg_mem(mod, RAX, RSP, 0);
            gen64_cxx_destroy_complete(mod, expr->call_delete_object_type);
            if (active_cxx_exception_cleanup_frame_offset64 != INT_MAX) {
                gen64_cxx_unregister_delete_members(
                    mod, expr->call_delete_object_type,
                    active_cxx_exception_cleanup_frame_offset64);
            }
            emit64_mov_reg_mem(mod, RAX, RSP, 0);
            emit64_mov_reg_reg(mod, RDI, RAX);
            emit_byte(mod, 0xE8);
            {
                uint32_t free_offset = code_offset(mod);
                emit_dword(mod, 0u);
                add_func_call_ref64(deallocation_name, free_offset);
            }
            emit64_add_reg_imm(mod, RSP, 8);
            emit64_mov_reg_imm32(mod, RAX, 0u);
            emit64_label(mod, done);
            return;
        }
        rcc_error(expr ? expr->loc : (SourceLoc){"<delete>", 0, 0},
                  "C++ delete cleanup metadata is incomplete");
        return;
    }
    skip_cleanup = new_label64();
    done = new_label64();
    gen64_expr(mod, expr->call_args->expr);
    emit64_cmp_reg_imm(mod, RAX, 0);
    emit64_jcc_label(mod, CC64_E, done);
    if (active_cxx_exception_cleanup_frame_offset64 != INT_MAX) {
        gen64_cxx_register_delete_members(
            mod, expr->call_delete_object_type,
            active_cxx_exception_cleanup_frame_offset64);
    }
    emit64_push_reg(mod, RAX); /* Keep the object address across destructor. */
    emit64_mov_reg_mem(mod, RCX, RSP, 0);
    emit64_load_typed(mod, RAX, RCX, field->offset, field->type);
    emit64_compare_constant(mod, RAX,
                            expr->call_delete_cleanup_invalid);
    emit64_jcc_label(mod, CC64_E, skip_cleanup);
    emit64_mov_reg_reg(mod, RDI, RAX);
    emit_byte(mod, 0xE8);
    uint32_t call_offset = code_offset(mod);
    emit_dword(mod, 0);
    add_func_call_ref64(decl_link_name(cleanup), call_offset);
    emit64_label(mod, skip_cleanup);
    if (active_cxx_exception_cleanup_frame_offset64 != INT_MAX) {
        gen64_cxx_unregister_delete_members(
            mod, expr->call_delete_object_type,
            active_cxx_exception_cleanup_frame_offset64);
    }
    emit64_mov_reg_mem(mod, RAX, RSP, 0);
    gen64_cxx_destroy_members(mod, expr->call_delete_object_type);
    emit64_mov_reg_mem(mod, RDI, RSP, 0);
    emit_byte(mod, 0xE8);
    uint32_t free_offset = code_offset(mod);
    emit_dword(mod, 0);
    add_func_call_ref64(deallocation_name, free_offset);
    emit64_add_reg_imm(mod, RSP, 8);
    emit64_mov_reg_imm32(mod, RAX, 0u);
    emit64_label(mod, done);
}

static void gen64_cxx_reference_adjustment_impl(Module* mod, Expr* expression,
                                               bool skip_static_cast) {
    if (!expression) return;
    /* Explicit reference casts are already adjusted by gen64_lvalue() or by
     * gen64_expr()'s post-lowering conversion path.  This helper is also used
     * after argument/initializer lowering for implicit bindings. */
    if (skip_static_cast && expression->kind == EXPR_CAST && expression->type &&
        expression->type->is_reference &&
        expression->cxx_cast_kind == CXX_CAST_STATIC) {
        return;
    }
    if (expression->cxx_virtual_base_adjustment) {
        int end_label;
        if (!expression->cxx_virtual_base_source_class ||
            expression->cxx_virtual_base_pointer_offset < 0 ||
            expression->cxx_virtual_base_index < 0 ||
            expression->cxx_virtual_base_index >=
                expression->cxx_virtual_base_source_class->virtual_base_count) {
            rcc_error(expression->loc,
                      "reference virtual-base conversion has incomplete vbtable metadata");
            return;
        }
        end_label = new_label64();
        emit64_test_reg_reg(mod, RAX, RAX);
        emit64_jcc_label(mod, CC64_E, end_label);
        emit64_mov_reg_mem(mod, RDX, RAX,
                           expression->cxx_virtual_base_pointer_offset);
        emit64_mov_reg_mem(mod, RCX, RDX,
                           expression->cxx_virtual_base_index * 8);
        emit64_add_reg_reg(mod, RAX, RCX);
        if (expression->cxx_virtual_base_nested_adjustment != 0) {
            emit64_add_reg_imm(mod, RAX,
                               expression->cxx_virtual_base_nested_adjustment);
        }
        emit64_label(mod, end_label);
    } else if (expression->cxx_pointer_adjustment_valid &&
               !(expression->kind == EXPR_CALL && expression->type &&
                 expression->type->kind == TYPE_PTR &&
                 expression->type->is_reference &&
                 (!expression->call_method ||
                  !expression->call_method->field)) &&
               expression->cxx_pointer_adjustment != 0) {
        /* Ordinary reference-returning calls pass through gen64_expr(),
         * whose common result path already applies this fixed adjustment.
         * Field-backed inline accessors return their address directly from
         * gen64_lvalue() and still need the explicit adjustment here. */
        emit64_add_reg_imm(mod, RAX, expression->cxx_pointer_adjustment);
    }
}

static void gen64_cxx_reference_adjustment(Module* mod, Expr* expression) {
    gen64_cxx_reference_adjustment_impl(mod, expression, true);
}

static void gen64_cxx_reference_adjustment_force(Module* mod,
                                                 Expr* expression) {
    gen64_cxx_reference_adjustment_impl(mod, expression, false);
}

static bool gen64_complex_store_operand(Module* mod, Expr* expression,
                                        Type* component_type,
                                        int32_t destination_offset) {
    if (!mod || !expression || !component_type) return false;
    if (expression->kind == EXPR_CAST && type_is_complex(expression->type) &&
        expression->cast_expr) {
        return gen64_complex_store_operand(
            mod, expression->cast_expr, component_type,
            destination_offset);
    }
    if (expression->kind == EXPR_COMPOUND &&
        expression->is_complex_constructor) {
        ExprList* real = expression->compound_init;
        ExprList* imaginary = real ? real->next : NULL;
        if (!real || !real->expr || !imaginary || !imaginary->expr ||
            imaginary->next) {
            return false;
        }
        gen64_expr(mod, real->expr);
        gen64_convert_to_float_fenv(mod, real->expr->type, component_type,
                                    real->expr);
        emit64_store_typed(mod, RBP, destination_offset, RAX,
                           component_type);
        gen64_expr(mod, imaginary->expr);
        gen64_convert_to_float_fenv(mod, imaginary->expr->type,
                                    component_type, imaginary->expr);
        emit64_store_typed(mod, RBP,
                           destination_offset + component_type->size,
                           RAX, component_type);
        return true;
    }
    if (type_is_complex(expression->type)) {
        Type* source_component = expression->type->complex_component_type;
        if (!source_component) return false;
        gen64_expr(mod, expression);
        emit64_push_reg(mod, RAX);
        emit64_mov_reg_mem(mod, R11, RSP, 0);
        emit64_load_typed(mod, RAX, R11, 0, source_component);
        gen64_convert_to_float_fenv(mod, source_component, component_type,
                                    expression);
        emit64_store_typed(mod, RBP, destination_offset, RAX,
                           component_type);
        emit64_mov_reg_mem(mod, R11, RSP, 0);
        emit64_load_typed(mod, RAX, R11, source_component->size,
                          source_component);
        gen64_convert_to_float_fenv(mod, source_component, component_type,
                                    expression);
        emit64_store_typed(mod, RBP,
                           destination_offset + component_type->size,
                           RAX, component_type);
        emit64_add_reg_imm(mod, RSP, 8);
        return true;
    }
    if (!type_is_arithmetic(expression->type)) return false;
    gen64_expr(mod, expression);
    gen64_convert_to_float_fenv(mod, expression->type, component_type,
                                expression);
    emit64_store_typed(mod, RBP, destination_offset, RAX, component_type);
    emit64_xor_reg_reg(mod, RAX, RAX);
    emit64_store_typed(mod, RBP,
                       destination_offset + component_type->size,
                       RAX, component_type);
    return true;
}

static void gen64_complex_arithmetic_guard(
    Module* mod, int32_t left_offset, int32_t right_offset,
    Type* component_type, int fallback_label) {
    int width = gen64_float_width(component_type);
    uint32_t exponent_mask = width == 4
        ? UINT32_C(0x7f800000) : UINT32_C(0x7ff00000);
    uint32_t minimum_exponent = width == 4
        ? UINT32_C(0x33800000) : UINT32_C(0x30500000);
    uint32_t exponent_range = width == 4
        ? UINT32_C(0x18000000) : UINT32_C(0x1f400000);
    int32_t offsets[4] = {
        left_offset, left_offset + component_type->size,
        right_offset, right_offset + component_type->size
    };
    for (size_t index = 0u; index < 4u; ++index) {
        int32_t exponent_offset = offsets[index] + (width == 8 ? 4 : 0);
        emit64_load_typed(mod, RAX, RBP, exponent_offset, type_uint);
        emit64_and_reg_imm32(mod, RAX, exponent_mask);
        emit64_sub_reg_imm(mod, RAX, (int32_t)minimum_exponent);
        emit64_cmp_reg_imm(mod, RAX, (int32_t)exponent_range);
        emit64_jcc_label(mod, CC64_A, fallback_label);
    }
}

static void gen64_complex_arithmetic_inline(
    Module* mod, ExprKind operation, int32_t left_offset,
    int32_t right_offset, int32_t result_offset, Type* component_type) {
    int width = gen64_float_width(component_type);
    int32_t left_imaginary = left_offset + component_type->size;
    int32_t right_imaginary = right_offset + component_type->size;

    if (operation == EXPR_MUL) {
        emit64_mov_xmm_from_memory(mod, 0, RBP, left_offset, width);
        emit64_mov_xmm_from_memory(mod, 2, RBP, right_offset, width);
        emit64_sse_binary(mod, 0x59, 0, 2, width); /* ar * br */
        emit64_mov_xmm_from_memory(mod, 1, RBP, left_imaginary, width);
        emit64_mov_xmm_from_memory(mod, 3, RBP, right_imaginary, width);
        emit64_sse_binary(mod, 0x59, 1, 3, width); /* ai * bi */
        emit64_sse_binary(mod, 0x5C, 0, 1, width); /* real */

        emit64_mov_xmm_from_memory(mod, 4, RBP, left_offset, width);
        emit64_sse_binary(mod, 0x59, 4, 3, width); /* ar * bi */
        emit64_mov_xmm_from_memory(mod, 5, RBP, left_imaginary, width);
        emit64_sse_binary(mod, 0x59, 5, 2, width); /* ai * br */
        emit64_sse_binary(mod, 0x58, 4, 5, width); /* imaginary */
        emit64_mov_memory_from_xmm(
            mod, RBP, result_offset + component_type->size, 4, width);
        emit64_mov_memory_from_xmm(mod, RBP, result_offset, 0, width);
        return;
    }

    /* The exponent guard makes the direct numerator/denominator formulas
     * finite and keeps every intermediate in the normal range. */
    emit64_mov_xmm_from_memory(mod, 0, RBP, left_offset, width);
    emit64_mov_xmm_from_memory(mod, 2, RBP, right_offset, width);
    emit64_sse_binary(mod, 0x59, 0, 2, width); /* ar * br */
    emit64_mov_xmm_from_memory(mod, 1, RBP, left_imaginary, width);
    emit64_mov_xmm_from_memory(mod, 3, RBP, right_imaginary, width);
    emit64_sse_binary(mod, 0x59, 1, 3, width); /* ai * bi */
    emit64_sse_binary(mod, 0x58, 0, 1, width); /* real numerator */

    emit64_mov_xmm_from_memory(mod, 4, RBP, right_offset, width);
    emit64_sse_binary(mod, 0x59, 4, 4, width); /* br * br */
    emit64_mov_xmm_from_memory(mod, 5, RBP, right_imaginary, width);
    emit64_sse_binary(mod, 0x59, 5, 5, width); /* bi * bi */
    emit64_sse_binary(mod, 0x58, 4, 5, width); /* denominator */
    emit64_sse_binary(mod, 0x5E, 0, 4, width);

    emit64_mov_xmm_from_memory(mod, 6, RBP, left_imaginary, width);
    emit64_mov_xmm_from_memory(mod, 2, RBP, right_offset, width);
    emit64_sse_binary(mod, 0x59, 6, 2, width); /* ai * br */
    emit64_mov_xmm_from_memory(mod, 7, RBP, left_offset, width);
    emit64_mov_xmm_from_memory(mod, 3, RBP, right_imaginary, width);
    emit64_sse_binary(mod, 0x59, 7, 3, width); /* ar * bi */
    emit64_sse_binary(mod, 0x5C, 6, 7, width); /* imaginary numerator */
    emit64_sse_binary(mod, 0x5E, 6, 4, width);
    emit64_mov_memory_from_xmm(
        mod, RBP, result_offset + component_type->size, 6, width);
    emit64_mov_memory_from_xmm(mod, RBP, result_offset, 0, width);
}

static void gen64_complex_arithmetic_helper(
    Module* mod, ExprKind operation, int32_t left_offset,
    int32_t right_offset, int32_t result_offset, Type* component_type) {
    int width = gen64_float_width(component_type);
    const char* helper = operation == EXPR_MUL
        ? (width == 4 ? "__rin_cmul_f32" : "__rin_cmul_f64")
        : (width == 4 ? "__rin_cdiv_f32" : "__rin_cdiv_f64");
    uint32_t call_offset;
    emit64_mov_xmm_from_memory(mod, 0, RBP, left_offset, width);
    emit64_mov_xmm_from_memory(
        mod, 1, RBP, left_offset + component_type->size, width);
    emit64_mov_xmm_from_memory(mod, 2, RBP, right_offset, width);
    emit64_mov_xmm_from_memory(
        mod, 3, RBP, right_offset + component_type->size, width);
    emit64_lea(mod, RDI, RBP, result_offset);
    emit64_lea(mod, RSI, RBP,
               result_offset + component_type->size);
    emit_byte(mod, 0xE8);
    call_offset = code_offset(mod);
    emit_dword(mod, 0u);
    add_func_call_ref64(helper, call_offset);
}

static void gen64_complex_binary(Module* mod, Expr* expression) {
    Type* complex_type = expression ? expression->type : NULL;
    Type* component_type = type_is_complex(complex_type)
        ? complex_type->complex_component_type : NULL;
    int32_t result_offset = expression
        ? expression->call_result_offset : 0;
    int32_t right_offset;
    int width;
    if (!mod || !expression || !component_type || result_offset >= 0 ||
        complex_type->size <= 0 || complex_type->size > INT32_MAX / 2) {
        rcc_error(expression ? expression->loc : (SourceLoc){NULL, 0, 0},
                  "complex arithmetic has no result storage");
        return;
    }
    right_offset = result_offset + complex_type->size;
    width = gen64_float_width(component_type);
    if (!gen64_complex_store_operand(mod, expression->binary_lhs,
                                     component_type, result_offset) ||
        !gen64_complex_store_operand(mod, expression->binary_rhs,
                                     component_type, right_offset)) {
        rcc_error(expression->loc,
                  "complex arithmetic operand could not be represented");
        return;
    }

    if (expression->kind == EXPR_ADD || expression->kind == EXPR_SUB) {
        int operation = expression->kind == EXPR_ADD ? 0x58 : 0x5C;
        int32_t component_offset;
        for (component_offset = 0;
             component_offset < complex_type->size;
             component_offset += component_type->size) {
            emit64_mov_xmm_from_memory(
                mod, 0, RBP, result_offset + component_offset, width);
            emit64_mov_xmm_from_memory(
                mod, 1, RBP, right_offset + component_offset, width);
            emit64_sse_binary(mod, operation, 0, 1, width);
            emit64_mov_memory_from_xmm(
                mod, RBP, result_offset + component_offset, 0, width);
        }
    } else {
        if (expression->kind != EXPR_MUL && expression->kind != EXPR_DIV) {
            rcc_error(expression->loc,
                      "invalid complex arithmetic operation");
            return;
        }
        int fallback_label = new_label64();
        int done_label = new_label64();
        gen64_complex_arithmetic_guard(
            mod, result_offset, right_offset, component_type,
            fallback_label);
        gen64_complex_arithmetic_inline(
            mod, expression->kind, result_offset, right_offset,
            result_offset, component_type);
        emit64_jmp_label(mod, done_label);
        emit64_label(mod, fallback_label);
        gen64_complex_arithmetic_helper(
            mod, expression->kind, result_offset, right_offset,
            result_offset, component_type);
        emit64_label(mod, done_label);
    }
    emit64_lea(mod, RAX, RBP, result_offset);
}

static void gen64_complex_compound(Module* mod, Expr* expression) {
    Type* complex_type = expression && expression->binary_lhs
        ? expression->binary_lhs->type : NULL;
    Type* component_type = type_is_complex(complex_type)
        ? complex_type->complex_component_type : NULL;
    int32_t result_offset = expression
        ? expression->call_result_offset : 0;
    int32_t right_offset;
    int32_t component_offset;
    int operation;
    int width;

    if (!mod || !expression || !component_type || result_offset >= 0 ||
        complex_type->size <= 0 || complex_type->size > INT32_MAX / 2) {
        rcc_error(expression ? expression->loc : (SourceLoc){NULL, 0, 0},
                  "complex compound assignment has no result storage");
        return;
    }
    if (expression->kind == EXPR_ADD_ASSIGN) operation = EXPR_ADD;
    else if (expression->kind == EXPR_SUB_ASSIGN) operation = EXPR_SUB;
    else if (expression->kind == EXPR_MUL_ASSIGN) operation = EXPR_MUL;
    else if (expression->kind == EXPR_DIV_ASSIGN) operation = EXPR_DIV;
    else {
        rcc_error(expression->loc,
                  "invalid complex compound assignment operation");
        return;
    }
    right_offset = result_offset + complex_type->size;
    width = gen64_float_width(component_type);

    /* Keep the destination address across RHS evaluation and evaluate the
     * complex lvalue only once, as required for compound assignment. */
    gen64_lvalue(mod, expression->binary_lhs);
    emit64_push_reg(mod, RAX);
    for (component_offset = 0; component_offset < complex_type->size;
         component_offset += component_type->size) {
        emit64_mov_reg_mem(mod, R11, RSP, 0);
        emit64_mov_xmm_from_memory(
            mod, 0, R11, component_offset, width);
        emit64_mov_memory_from_xmm(
            mod, RBP, result_offset + component_offset, 0, width);
    }
    if (!gen64_complex_store_operand(
            mod, expression->binary_rhs, component_type, right_offset)) {
        rcc_error(expression->loc,
                  "complex compound assignment RHS could not be represented");
        emit64_add_reg_imm(mod, RSP, 8);
        return;
    }

    if (operation == EXPR_ADD || operation == EXPR_SUB) {
        int opcode = operation == EXPR_ADD ? 0x58 : 0x5C;
        for (component_offset = 0; component_offset < complex_type->size;
             component_offset += component_type->size) {
            emit64_mov_xmm_from_memory(
                mod, 0, RBP, result_offset + component_offset, width);
            emit64_mov_xmm_from_memory(
                mod, 1, RBP, right_offset + component_offset, width);
            emit64_sse_binary(mod, opcode, 0, 1, width);
            emit64_mov_memory_from_xmm(
                mod, RBP, result_offset + component_offset, 0, width);
        }
    } else {
        int fallback_label = new_label64();
        int done_label = new_label64();
        gen64_complex_arithmetic_guard(
            mod, result_offset, right_offset, component_type,
            fallback_label);
        gen64_complex_arithmetic_inline(
            mod, (ExprKind)operation, result_offset, right_offset,
            result_offset, component_type);
        emit64_jmp_label(mod, done_label);
        emit64_label(mod, fallback_label);
        gen64_complex_arithmetic_helper(
            mod, (ExprKind)operation, result_offset, right_offset,
            result_offset, component_type);
        emit64_label(mod, done_label);
    }

    emit64_lea(mod, RAX, RBP, result_offset);
    emit64_push_reg(mod, RAX);
    for (component_offset = 0; component_offset < complex_type->size;
         component_offset += component_type->size) {
        emit64_mov_reg_mem(mod, R11, RSP, 0);
        emit64_mov_reg_mem(mod, R10, RSP, 8);
        emit64_mov_xmm_from_memory(
            mod, 0, R11, component_offset, width);
        emit64_mov_memory_from_xmm(
            mod, R10, component_offset, 0, width);
    }
    emit64_mov_reg_mem(mod, RAX, RSP, 0);
    emit64_add_reg_imm(mod, RSP, 16);
}

static void gen64_complex_increment(Module* mod, Expr* expression) {
    Type* complex_type = expression && expression->unary_operand
        ? expression->unary_operand->type : NULL;
    Type* component_type = type_is_complex(complex_type)
        ? complex_type->complex_component_type : NULL;
    int32_t result_offset = expression
        ? expression->call_result_offset : 0;
    int32_t component_offset;
    int width;
    bool postfix = expression &&
        (expression->kind == EXPR_POSTINC ||
         expression->kind == EXPR_POSTDEC);
    bool decrement = expression &&
        (expression->kind == EXPR_PREDEC ||
         expression->kind == EXPR_POSTDEC);
    int32_t constant_offset;
    uint64_t one_bits;

    if (!mod || !expression || !component_type || result_offset >= 0 ||
        complex_type->size <= 0 ||
        complex_type->size > INT32_MAX / 2) {
        rcc_error(expression ? expression->loc : (SourceLoc){NULL, 0, 0},
                  "complex increment has no result storage");
        return;
    }
    width = gen64_float_width(component_type);
    constant_offset = result_offset + complex_type->size;
    one_bits = width == 4 ? UINT64_C(0x3f800000)
                         : UINT64_C(0x3ff0000000000000);

    /* Evaluate the destination once.  Postfix preserves the old pair in its
     * result slot; both forms update only the real component in place. */
    gen64_lvalue(mod, expression->unary_operand);
    emit64_push_reg(mod, RAX);
    if (postfix) {
        for (component_offset = 0;
             component_offset < complex_type->size;
             component_offset += component_type->size) {
            emit64_mov_reg_mem(mod, R11, RSP, 0);
            emit64_mov_xmm_from_memory(
                mod, 0, R11, component_offset, width);
            emit64_mov_memory_from_xmm(
                mod, RBP, result_offset + component_offset, 0, width);
        }
    }

    emit64_mov_reg_imm64(mod, R10, one_bits);
    emit64_mov_mem_reg(mod, RBP, constant_offset, R10);
    emit64_mov_reg_mem(mod, R11, RSP, 0);
    emit64_mov_xmm_from_memory(mod, 0, R11, 0, width);
    emit64_mov_xmm_from_memory(mod, 1, RBP, constant_offset, width);
    emit64_sse_binary(mod, decrement ? 0x5C : 0x58, 0, 1, width);
    emit64_mov_memory_from_xmm(mod, R11, 0, 0, width);

    if (postfix) {
        emit64_add_reg_imm(mod, RSP, 8);
        emit64_lea(mod, RAX, RBP, result_offset);
    } else {
        emit64_pop_reg(mod, RAX);
    }
}

static Type* gen64_complex_comparison_type(Expr* expression) {
    Type* left = expression && expression->binary_lhs
        ? expression->binary_lhs->type : NULL;
    Type* right = expression && expression->binary_rhs
        ? expression->binary_rhs->type : NULL;
    Type* comparison_type = left && right ? type_common(left, right) : NULL;
    if (!type_is_complex(comparison_type)) {
        comparison_type = type_is_complex(left) ? left : right;
    }
    return type_is_complex(comparison_type) ? comparison_type : NULL;
}

static void gen64_complex_compare_component(Module* mod, int32_t left_offset,
                                            int32_t right_offset, int width,
                                            bool not_equal) {
    emit64_mov_xmm_from_memory(mod, 0, RBP, left_offset, width);
    emit64_mov_xmm_from_memory(mod, 1, RBP, right_offset, width);
    emit64_sse_compare(mod, 0, 1, width);
    emit64_setcc(mod, not_equal ? CC64_NE : CC64_E, RAX);
    emit64_movzx_r64_r8(mod, RAX, RAX);
    emit64_setcc(mod, not_equal ? CC64_P : CC64_NP, RCX);
    emit64_movzx_r64_r8(mod, RCX, RCX);
    if (not_equal) emit64_or_reg_reg(mod, RAX, RCX);
    else emit64_and_reg_reg(mod, RAX, RCX);
}

static void gen64_complex_compare(Module* mod, Expr* expression) {
    Type* comparison_type = gen64_complex_comparison_type(expression);
    Type* component_type = comparison_type
        ? comparison_type->complex_component_type : NULL;
    int32_t left_offset = expression
        ? expression->call_result_offset : 0;
    int32_t right_offset;
    int width;
    bool not_equal = expression && expression->kind == EXPR_NE;

    if (!mod || !expression || !component_type || left_offset >= 0 ||
        (expression->kind != EXPR_EQ && expression->kind != EXPR_NE)) {
        rcc_error(expression ? expression->loc : (SourceLoc){NULL, 0, 0},
                  "complex comparison has no valid operand storage");
        return;
    }
    width = gen64_float_width(component_type);
    right_offset = left_offset + comparison_type->size;
    if (!gen64_complex_store_operand(mod, expression->binary_lhs,
                                     component_type, left_offset) ||
        !gen64_complex_store_operand(mod, expression->binary_rhs,
                                     component_type, right_offset)) {
        rcc_error(expression->loc,
                  "complex comparison operand could not be represented");
        return;
    }
    gen64_complex_compare_component(mod, left_offset, right_offset, width,
                                    not_equal);
    emit64_push_reg(mod, RAX);
    gen64_complex_compare_component(
        mod, left_offset + component_type->size,
        right_offset + component_type->size, width, not_equal);
    emit64_pop_reg(mod, RCX);
    if (not_equal) emit64_or_reg_reg(mod, RAX, RCX);
    else emit64_and_reg_reg(mod, RAX, RCX);
}

static void gen64_defaulted_array_copy(Module* mod, Expr* expr) {
    int byte_count = expr->binary_lhs->type->size;
    int loop_label = new_label64();
    int done_label = new_label64();
    gen64_lvalue(mod, expr->binary_lhs);
    emit64_mov_reg_reg(mod, R11, RAX);
    gen64_lvalue(mod, expr->binary_rhs);
    emit64_mov_reg_reg(mod, R10, RAX);
    emit64_mov_reg_imm64(mod, R8, (uint64_t)byte_count);
    emit64_label(mod, loop_label);
    emit64_test_reg_reg(mod, R8, R8);
    emit64_jcc_label(mod, CC64_E, done_label);
    emit64_load_typed(mod, RAX, R10, 0, type_uchar);
    emit64_store_typed(mod, R11, 0, RAX, type_uchar);
    emit64_add_reg_imm(mod, R10, 1);
    emit64_add_reg_imm(mod, R11, 1);
    emit64_sub_reg_imm(mod, R8, 1);
    emit64_jmp_label(mod, loop_label);
    emit64_label(mod, done_label);
    emit64_mov_reg_reg(mod, RAX, R11);
}

static void gen64_defaulted_array_assignment_loop(
    Module* mod, Expr* expr) {
    Decl* index = expr ? expr->cxx_defaulted_array_loop_index : NULL;
    int loop_label;
    int done_label;
    if (!index || index->var_offset >= 0 ||
        expr->cxx_defaulted_array_loop_count <= 0 || !expr->binary_rhs) {
        rcc_error(expr ? expr->loc : (SourceLoc){"<array-assignment>", 0, 0},
                  "defaulted array assignment loop has no frame index");
        return;
    }
    loop_label = new_label64();
    done_label = new_label64();
    emit64_mov_reg_imm32(mod, RAX, 0u);
    emit64_mov_mem_reg(mod, RBP, index->var_offset, RAX);
    emit64_label(mod, loop_label);
    emit64_mov_reg_mem(mod, RAX, RBP, index->var_offset);
    emit64_cmp_reg_imm(mod, RAX, expr->cxx_defaulted_array_loop_count);
    emit64_jcc_label(mod, CC64_AE, done_label);
    gen64_expr(mod, expr->binary_rhs);
    emit64_mov_reg_mem(mod, RAX, RBP, index->var_offset);
    emit64_add_reg_imm(mod, RAX, 1);
    emit64_mov_mem_reg(mod, RBP, index->var_offset, RAX);
    emit64_jmp_label(mod, loop_label);
    emit64_label(mod, done_label);
}

static void gen64_expr_raw(Module* mod, Expr* expr) {
    if (!expr) return;

    switch (expr->kind) {
        case EXPR_INT_LIT:
            emit64_mov_reg_imm64(
                mod, RAX,
                expr->is_cxx_nullptr && expr->type &&
                expr->type->kind == TYPE_PTR &&
                expr->type->cxx_is_member_pointer
                    ? UINT64_MAX : (uint64_t)expr->int_val);
            break;

        case EXPR_NOEXCEPT:
            if (!expr->cxx_noexcept_value_valid) {
                rcc_error(expr->loc,
                          "noexcept expression has no semantic value");
                return;
            }
            emit64_mov_reg_imm32(mod, RAX,
                                 expr->cxx_noexcept_value ? 1u : 0u);
            break;

        case EXPR_CXX_TYPEID:
            if (expr->cxx_typeid_dynamic) {
                gen64_cxx_typeid(mod, expr);
                break;
            }
            if (!expr->cxx_typeid_symbol) {
                rcc_error(expr->loc,
                          "typeid has no validated typeinfo identity");
                return;
            }
            codegen_emit_cxx_typeinfo_symbol(mod, expr->cxx_typeid_symbol);
            gen64_symbol_address(mod, expr->cxx_typeid_symbol, 0u);
            break;

        case EXPR_CHAR_LIT:
            emit64_mov_reg_imm32(mod, RAX, expr_char_code_unit(expr));
            break;

        case EXPR_FLOAT_LIT:
            gen64_float_literal(mod, expr);
            break;

        case EXPR_CXX_THIS:
            if (expr->cxx_this_stack_offset >= 0) {
                int32_t stack_offset = expr->cxx_this_stack_offset;
                /* Body-less constructor substitution stores `this` at the
                 * current stack top and uses offset zero; nested call
                 * temporaries move that saved pointer by the active bias.
                 * gen64_cxx_call_constructor supplies a nonzero, explicit
                 * offset to its own saved slot, which already includes the
                 * call argument area and must not be biased a second time. */
                if (stack_offset == 0) {
                    stack_offset +=
                        active_cxx_constructor_this_stack_bias64;
                }
                emit64_mov_reg_mem(mod, RAX, RSP,
                                   stack_offset);
            } else {
                emit64_mov_reg_reg(mod, RAX, RCX);
            }
            break;

        case EXPR_STRING_LIT: {
            uint32_t offset = emit_string_encoded(
                mod, expr->str_val, expr->str_byte_length,
                expr->str_element_width);
            module_ensure_rodata_base_symbol(mod);
            gen64_symbol_address(mod, "__rcc_rodata_base", offset);
            break;
        }

        case EXPR_IDENT: {
            Decl* decl = expr->ident_decl;
            if (!decl) {
                emit64_mov_reg_imm32(mod, RAX, 0);
                break;
            }
            if (decl->kind == DECL_FUNC) {
                gen64_symbol_address(mod, decl_link_name(decl), 0u);
            } else if (decl->type && decl->type->is_atomic) {
                gen64_lvalue(mod, expr);
                emit64_load_typed(mod, RAX, RAX, 0, decl->type);
            } else if (decl->type && decl->type->is_reference) {
                gen64_lvalue(mod, expr);
                if (expr->type && expr->type->kind != TYPE_ARRAY &&
                    expr->type->kind != TYPE_FUNC &&
                    expr->type->kind != TYPE_STRUCT &&
                    expr->type->kind != TYPE_UNION &&
                    expr->type->kind != TYPE_VECTOR &&
                    !type_is_cxx_member_function_pointer(expr->type)) {
                    emit64_load_typed(mod, RAX, RAX, 0, expr->type);
                }
            } else if (decl->var_is_thread_local) {
                gen64_lvalue(mod, expr);
                if (decl->type && decl->type->kind == TYPE_ARRAY) {
                    /* Array expressions decay to the address of element 0. */
                } else if (!gen64_is_aggregate(decl->type)) {
                    emit64_load_typed(mod, RAX, RAX, 0, decl->type);
                }
            } else if (decl->type && decl->type->kind == TYPE_ARRAY) {
                gen64_lvalue(mod, expr);
            } else if (decl->type && gen64_is_aggregate(decl->type)) {
                gen64_lvalue(mod, expr);
            } else if (decl->var_is_global) {
                gen64_symbol_address(mod, decl_link_name(decl), 0u);
                emit64_load_typed(mod, RAX, RAX, 0, decl->type);
            } else {
                emit64_load_typed(mod, RAX, RBP, decl->var_offset,
                                  decl->type);
            }
            break;
        }

        case EXPR_POS:
            gen64_expr(mod, expr->unary_operand);
            break;

        case EXPR_NEG:
            if (type_is_complex(expr->type)) {
                Type* component_type =
                    expr->type->complex_component_type;
                int32_t component_offset;
                if (expr->call_result_offset >= 0 ||
                    !gen64_complex_store_operand(
                        mod, expr->unary_operand, component_type,
                        expr->call_result_offset)) {
                    rcc_error(expr->loc,
                              "complex negation has no valid result storage");
                    break;
                }
                for (component_offset = 0;
                     component_offset < expr->type->size;
                     component_offset += component_type->size) {
                    emit64_load_typed(
                        mod, RAX, RBP,
                        expr->call_result_offset + component_offset,
                        component_type);
                    emit64_mov_reg_imm64(
                        mod, RDX,
                        gen64_float_width(component_type) == 4
                            ? UINT64_C(0x80000000)
                            : UINT64_C(0x8000000000000000));
                    emit64_xor_reg_reg(mod, RAX, RDX);
                    emit64_store_typed(
                        mod, RBP,
                        expr->call_result_offset + component_offset,
                        RAX, component_type);
                }
                emit64_lea(mod, RAX, RBP, expr->call_result_offset);
            } else if (gen64_is_floating(expr->type)) {
                int width = gen64_float_width(expr->type);
                gen64_expr(mod, expr->unary_operand);
                emit64_mov_reg_imm64(
                    mod, RDX, width == 4
                        ? UINT64_C(0x80000000)
                        : UINT64_C(0x8000000000000000));
                emit64_xor_reg_reg(mod, RAX, RDX);
            } else {
                gen64_expr(mod, expr->unary_operand);
                emit64_neg_reg(mod, RAX);
            }
            break;

        case EXPR_BITNOT:
            gen64_expr(mod, expr->unary_operand);
            emit64_not_reg(mod, RAX);
            break;

        case EXPR_NOT:
            gen64_expr(mod, expr->unary_operand);
            gen64_truth_value(mod, expr->unary_operand->type);
            emit64_mov_reg_imm32(mod, RCX, 1u);
            emit64_xor_reg_reg(mod, RAX, RCX);
            break;

        case EXPR_ADDR:
            if (type_is_cxx_member_function_pointer(expr->type)) {
                TypeMethod* method =
                    expr->cxx_member_function_pointer_method;
                Decl* function = expr->unary_operand
                    ? expr->unary_operand->ident_decl : NULL;
                if (!method && expr->type->cxx_member_pointer_owner) {
                    for (TypeMethod* candidate =
                             expr->type->cxx_member_pointer_owner->methods;
                         candidate; candidate = candidate->next) {
                        if (candidate->function_decl == function) {
                            method = candidate;
                            break;
                        }
                    }
                }
                if (expr->aggregate_offset >= 0 || !method ||
                    (!method->is_virtual &&
                     (!function || !function->link_name)) ||
                    (method->is_virtual && method->vtable_index < 0)) {
                    rcc_error(expr->loc,
                              "member-function pointer address has no ABI result storage or selected method");
                    break;
                }
                if (method->is_virtual) {
                    emit64_mov_reg_imm64(
                        mod, RAX,
                        (uint64_t)method->vtable_index * 8u + 1u);
                } else {
                    gen64_symbol_address(
                        mod, decl_link_name(function), 0u);
                }
                emit64_mov_mem_reg(mod, RBP, expr->aggregate_offset, RAX);
                emit64_mov_reg_imm32(mod, RDX, 0u);
                emit64_mov_mem_reg(mod, RBP,
                                   expr->aggregate_offset + 8, RDX);
                emit64_lea(mod, RAX, RBP, expr->aggregate_offset);
            } else {
                gen64_lvalue(mod, expr->unary_operand);
            }
            break;

        case EXPR_DEREF:
            gen64_expr(mod, expr->unary_operand);
            /* Aggregate lvalues carry their address through expression
             * lowering.  Loading here would turn a pointer-to-array
             * dereference into the array's first element and break the
             * subsequent index operation. */
            if (expr->type && (expr->type->kind == TYPE_ARRAY ||
                               expr->type->kind == TYPE_FUNC ||
                               expr->type->kind == TYPE_STRUCT ||
                               expr->type->kind == TYPE_UNION ||
                               expr->type->kind == TYPE_VECTOR ||
                               type_is_cxx_member_function_pointer(expr->type))) {
                break;
            }
            if (expr->type && expr->type->is_atomic) {
                emit64_load_typed(mod, RAX, RAX, 0, expr->type);
                break;
            }
            emit64_load_typed(mod, RAX, RAX, 0, expr->type);
            break;

        case EXPR_PREINC:
        case EXPR_PREDEC:
            if (expr->unary_operand && expr->unary_operand->type &&
                type_is_complex(expr->unary_operand->type) &&
                !expr->unary_operand->type->is_atomic) {
                gen64_complex_increment(mod, expr);
                break;
            }
            if (expr->unary_operand && expr->unary_operand->member_field &&
                expr->unary_operand->member_field->is_bitfield) {
                gen64_lvalue(mod, expr->unary_operand);
                emit64_push_reg(mod, RAX);
                gen64_bitfield_load(mod, expr->unary_operand->member_field);
                if (expr->kind == EXPR_PREINC) {
                    emit64_add_reg_imm(mod, RAX, 1);
                } else {
                    emit64_sub_reg_imm(mod, RAX, 1);
                }
                emit64_pop_reg(mod, RDX);
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_bitfield_store(mod, expr->unary_operand->member_field);
                break;
            }
            if (expr->unary_operand && expr->unary_operand->type &&
                expr->unary_operand->type->is_atomic) {
                Type* type = expr->unary_operand->type;
                uint32_t increment = gen64_increment_size(type);
                bool dynamic_increment =
                    gen64_pointer_stride_is_dynamic(type);
                if (!type_is_integer(type) && type->kind != TYPE_ENUM &&
                    type->kind != TYPE_PTR) {
                    rcc_error(expr->loc,
                              "atomic ++/-- requires an integer or pointer object");
                    break;
                }
                if (dynamic_increment) {
                    gen64_vla_extent_for_expr(
                        mod, type->base, expr->unary_operand);
                    emit64_push_reg(mod, RAX);
                    emit64_push_reg(mod, RAX);
                }
                gen64_lvalue(mod, expr->unary_operand);
                emit64_mov_reg_reg(mod, RCX, RAX);
                if (dynamic_increment) {
                    emit64_add_reg_imm(mod, RSP, 8);
                    emit64_pop_reg(mod, RAX);
                } else {
                    emit64_mov_reg_imm64(mod, RAX, increment);
                }
                if (expr->kind == EXPR_PREDEC) emit64_neg_reg(mod, RAX);
                emit64_mov_reg_reg(mod, RDX, RAX);
                emit64_atomic_xadd_width(mod, RAX, RCX, type);
                if (type_is_integer(type) || type->kind == TYPE_ENUM) {
                    emit64_normalize_atomic_value(mod, RAX, type);
                }
                emit64_add_reg_reg(mod, RAX, RDX);
                if (type_is_integer(type) || type->kind == TYPE_ENUM) {
                    emit64_normalize_atomic_value(mod, RAX, type);
                }
                break;
            }
            if (gen64_is_floating(expr->type)) {
                gen64_float_add_one(mod, expr,
                                    expr->kind == EXPR_PREDEC, false);
                break;
            }
            {
                bool dynamic_increment =
                    gen64_pointer_stride_is_dynamic(expr->type);
                if (dynamic_increment) {
                    gen64_vla_extent_for_expr(
                        mod, expr->type->base, expr->unary_operand);
                    emit64_push_reg(mod, RAX);
                    emit64_push_reg(mod, RAX);
                }
                gen64_lvalue(mod, expr->unary_operand);
                emit64_push_reg(mod, RAX);
                emit64_load_typed(mod, RAX, RAX, 0, expr->type);
                if (dynamic_increment) {
                    emit64_mov_reg_mem(mod, RCX, RSP, 16);
                    if (expr->kind == EXPR_PREINC) {
                        emit64_add_reg_reg(mod, RAX, RCX);
                    } else {
                        emit64_sub_reg_reg(mod, RAX, RCX);
                    }
                } else if (expr->kind == EXPR_PREINC) {
                    emit64_add_reg_imm(
                        mod, RAX, (int32_t)gen64_increment_size(expr->type));
                } else {
                    emit64_sub_reg_imm(
                        mod, RAX, (int32_t)gen64_increment_size(expr->type));
                }
                emit64_pop_reg(mod, RCX);
                emit64_store_typed(mod, RCX, 0, RAX, expr->type);
                if (dynamic_increment) emit64_add_reg_imm(mod, RSP, 16);
            }
            break;

        case EXPR_POSTINC:
        case EXPR_POSTDEC:
            if (expr->unary_operand && expr->unary_operand->type &&
                type_is_complex(expr->unary_operand->type) &&
                !expr->unary_operand->type->is_atomic) {
                gen64_complex_increment(mod, expr);
                break;
            }
            if (expr->unary_operand && expr->unary_operand->member_field &&
                expr->unary_operand->member_field->is_bitfield) {
                gen64_lvalue(mod, expr->unary_operand);
                emit64_push_reg(mod, RAX);
                gen64_bitfield_load(mod, expr->unary_operand->member_field);
                emit64_push_reg(mod, RAX); /* post-expression value */
                if (expr->kind == EXPR_POSTINC) {
                    emit64_add_reg_imm(mod, RAX, 1);
                } else {
                    emit64_sub_reg_imm(mod, RAX, 1);
                }
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_pop_reg(mod, RAX);
                emit64_pop_reg(mod, RDX);
                emit64_push_reg(mod, RAX);
                emit64_bitfield_store(mod, expr->unary_operand->member_field);
                emit64_pop_reg(mod, RAX);
                break;
            }
            if (expr->unary_operand && expr->unary_operand->type &&
                expr->unary_operand->type->is_atomic) {
                Type* type = expr->unary_operand->type;
                uint32_t increment = gen64_increment_size(type);
                bool dynamic_increment =
                    gen64_pointer_stride_is_dynamic(type);
                if (!type_is_integer(type) && type->kind != TYPE_ENUM &&
                    type->kind != TYPE_PTR) {
                    rcc_error(expr->loc,
                              "atomic ++/-- requires an integer or pointer object");
                    break;
                }
                if (dynamic_increment) {
                    gen64_vla_extent_for_expr(
                        mod, type->base, expr->unary_operand);
                    emit64_push_reg(mod, RAX);
                    emit64_push_reg(mod, RAX);
                }
                gen64_lvalue(mod, expr->unary_operand);
                emit64_mov_reg_reg(mod, RCX, RAX);
                if (dynamic_increment) {
                    emit64_add_reg_imm(mod, RSP, 8);
                    emit64_pop_reg(mod, RAX);
                } else {
                    emit64_mov_reg_imm64(mod, RAX, increment);
                }
                if (expr->kind == EXPR_POSTDEC) emit64_neg_reg(mod, RAX);
                emit64_mov_reg_reg(mod, RDX, RAX);
                emit64_atomic_xadd_width(mod, RAX, RCX, type);
                if (type_is_integer(type) || type->kind == TYPE_ENUM) {
                    emit64_normalize_atomic_value(mod, RAX, type);
                }
                break;
            }
            if (gen64_is_floating(expr->type)) {
                gen64_float_add_one(mod, expr,
                                    expr->kind == EXPR_POSTDEC, true);
                break;
            }
            {
                bool dynamic_increment =
                    gen64_pointer_stride_is_dynamic(expr->type);
                if (dynamic_increment) {
                    gen64_vla_extent_for_expr(
                        mod, expr->type->base, expr->unary_operand);
                    emit64_push_reg(mod, RAX);
                    emit64_push_reg(mod, RAX);
                }
                gen64_lvalue(mod, expr->unary_operand);
                emit64_push_reg(mod, RAX);
                emit64_load_typed(mod, RAX, RAX, 0, expr->type);
                emit64_mov_reg_reg(mod, RDX, RAX);
                if (dynamic_increment) {
                    emit64_mov_reg_mem(mod, RCX, RSP, 16);
                    if (expr->kind == EXPR_POSTINC) {
                        emit64_add_reg_reg(mod, RDX, RCX);
                    } else {
                        emit64_sub_reg_reg(mod, RDX, RCX);
                    }
                } else if (expr->kind == EXPR_POSTINC) {
                    emit64_add_reg_imm(
                        mod, RDX, (int32_t)gen64_increment_size(expr->type));
                } else {
                    emit64_sub_reg_imm(
                        mod, RDX, (int32_t)gen64_increment_size(expr->type));
                }
                emit64_pop_reg(mod, RCX);
                emit64_store_typed(mod, RCX, 0, RDX, expr->type);
                if (dynamic_increment) emit64_add_reg_imm(mod, RSP, 16);
            }
            break;

        case EXPR_ADD: {
            uint32_t operation_start;
            if (type_is_complex(expr->type)) {
                gen64_complex_binary(mod, expr);
                break;
            }
            if (gen64_is_floating(expr->type)) {
                gen64_expr(mod, expr->binary_lhs);
                gen64_convert_to_float_fenv(
                    mod, expr->binary_lhs->type, expr->type, expr);
                emit64_push_reg(mod, RAX);
                gen64_expr(mod, expr->binary_rhs);
                gen64_convert_to_float_fenv(
                    mod, expr->binary_rhs->type, expr->type, expr);
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_pop_reg(mod, RAX);
                gen64_float_binary_raw(mod, 0x58,
                                       gen64_float_width(expr->type));
                break;
            }
            {
                Expr* pointer_expr = NULL;
                Expr* index_expr = NULL;
                Type* pointer_type = NULL;
                bool pointer_on_left =
                    gen64_pointer_stride_is_dynamic(
                        expr->binary_lhs->type) &&
                    type_is_integer(expr->binary_rhs->type);
                if (pointer_on_left) {
                    pointer_expr = expr->binary_lhs;
                    index_expr = expr->binary_rhs;
                    pointer_type = pointer_expr->type;
                } else if (type_is_integer(expr->binary_lhs->type) &&
                           gen64_pointer_stride_is_dynamic(
                               expr->binary_rhs->type)) {
                    pointer_expr = expr->binary_rhs;
                    index_expr = expr->binary_lhs;
                    pointer_type = pointer_expr->type;
                }
                if (pointer_expr) {
                    if (pointer_on_left) {
                        gen64_expr(mod, pointer_expr);
                        emit64_push_reg(mod, RAX);
                        emit64_push_reg(mod, RAX);
                        gen64_expr(mod, index_expr);
                        emit64_push_reg(mod, RAX);
                        emit64_push_reg(mod, RAX);
                    } else {
                        gen64_expr(mod, index_expr);
                        emit64_push_reg(mod, RAX);
                        emit64_push_reg(mod, RAX);
                        gen64_expr(mod, pointer_expr);
                        emit64_push_reg(mod, RAX);
                        emit64_push_reg(mod, RAX);
                    }
                    gen64_vla_extent_for_expr(
                        mod, pointer_type->base, pointer_expr);
                    emit64_mov_reg_reg(mod, RDX, RAX);
                    emit64_mov_reg_mem(mod, RCX, RSP,
                                       pointer_on_left ? 8 : 24);
                    emit64_imul_reg_reg(mod, RCX, RDX);
                    emit64_mov_reg_mem(mod, RAX, RSP,
                                       pointer_on_left ? 24 : 8);
                    operation_start = code_offset(mod);
                    emit64_add_reg_reg(mod, RAX, RCX);
                    gen64_record_inline_debug_scope_ranges(
                        mod, expr, operation_start, code_offset(mod), true);
                    emit64_add_reg_imm(mod, RSP, 32);
                    break;
                }
            }
            gen64_expr(mod, expr->binary_lhs);
            emit64_push_reg(mod, RAX);
            gen64_expr(mod, expr->binary_rhs);
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_pop_reg(mod, RAX);
            if (gen64_pointer_element_size(expr->binary_lhs->type) != 0u &&
                type_is_integer(expr->binary_rhs->type)) {
                emit64_scale_reg(
                    mod, RCX,
                    gen64_pointer_element_size(expr->binary_lhs->type));
            } else if (type_is_integer(expr->binary_lhs->type) &&
                       gen64_pointer_element_size(
                           expr->binary_rhs->type) != 0u) {
                emit64_scale_reg(
                    mod, RAX,
                    gen64_pointer_element_size(expr->binary_rhs->type));
            }
            operation_start = code_offset(mod);
            emit64_add_reg_reg(mod, RAX, RCX);
            gen64_record_inline_debug_scope_ranges(
                mod, expr, operation_start, code_offset(mod), true);
            break;
        }

        case EXPR_SUB:
            if (type_is_complex(expr->type)) {
                gen64_complex_binary(mod, expr);
                break;
            }
            if (gen64_is_floating(expr->type)) {
                gen64_expr(mod, expr->binary_lhs);
                gen64_convert_to_float_fenv(
                    mod, expr->binary_lhs->type, expr->type, expr);
                emit64_push_reg(mod, RAX);
                gen64_expr(mod, expr->binary_rhs);
                gen64_convert_to_float_fenv(
                    mod, expr->binary_rhs->type, expr->type, expr);
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_pop_reg(mod, RAX);
                gen64_float_binary_raw(mod, 0x5C,
                                       gen64_float_width(expr->type));
                break;
            }
            if (gen64_pointer_stride_is_dynamic(expr->binary_lhs->type) &&
                gen64_pointer_stride_is_dynamic(expr->binary_rhs->type)) {
                gen64_expr(mod, expr->binary_lhs);
                emit64_push_reg(mod, RAX);
                gen64_expr(mod, expr->binary_rhs);
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_pop_reg(mod, RAX);
                emit64_sub_reg_reg(mod, RAX, RCX);
                emit64_push_reg(mod, RAX);
                gen64_vla_extent_for_expr(
                    mod, expr->binary_lhs->type->base,
                    expr->binary_lhs);
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_pop_reg(mod, RAX);
                emit64_cqo(mod);
                emit64_idiv_reg(mod, RCX);
                break;
            }
            if (gen64_pointer_stride_is_dynamic(expr->binary_lhs->type) &&
                type_is_integer(expr->binary_rhs->type)) {
                gen64_expr(mod, expr->binary_lhs);
                emit64_push_reg(mod, RAX);
                emit64_push_reg(mod, RAX);
                gen64_expr(mod, expr->binary_rhs);
                emit64_push_reg(mod, RAX);
                emit64_push_reg(mod, RAX);
                gen64_vla_extent_for_expr(
                    mod, expr->binary_lhs->type->base,
                    expr->binary_lhs);
                emit64_mov_reg_reg(mod, RDX, RAX);
                emit64_mov_reg_mem(mod, RCX, RSP, 8);
                emit64_imul_reg_reg(mod, RCX, RDX);
                emit64_mov_reg_mem(mod, RAX, RSP, 24);
                emit64_sub_reg_reg(mod, RAX, RCX);
                emit64_add_reg_imm(mod, RSP, 32);
                break;
            }
            gen64_expr(mod, expr->binary_lhs);
            emit64_push_reg(mod, RAX);
            gen64_expr(mod, expr->binary_rhs);
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_pop_reg(mod, RAX);
            if (gen64_pointer_element_size(expr->binary_lhs->type) != 0u &&
                type_is_integer(expr->binary_rhs->type)) {
                emit64_scale_reg(
                    mod, RCX,
                    gen64_pointer_element_size(expr->binary_lhs->type));
            }
            emit64_sub_reg_reg(mod, RAX, RCX);
            if (gen64_pointer_element_size(expr->binary_lhs->type) != 0u &&
                gen64_pointer_element_size(expr->binary_rhs->type) != 0u) {
                uint32_t element_size = gen64_pointer_element_size(
                    expr->binary_lhs->type);
                if (element_size > 1u) {
                    emit64_mov_reg_imm32(mod, RCX, element_size);
                    emit64_cqo(mod);
                    emit64_idiv_reg(mod, RCX);
                }
            }
            break;

        case EXPR_MUL:
            if (type_is_complex(expr->type)) {
                gen64_complex_binary(mod, expr);
                break;
            }
            if (gen64_is_floating(expr->type)) {
                gen64_expr(mod, expr->binary_lhs);
                gen64_convert_to_float_fenv(
                    mod, expr->binary_lhs->type, expr->type, expr);
                emit64_push_reg(mod, RAX);
                gen64_expr(mod, expr->binary_rhs);
                gen64_convert_to_float_fenv(
                    mod, expr->binary_rhs->type, expr->type, expr);
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_pop_reg(mod, RAX);
                gen64_float_binary_raw(mod, 0x59,
                                       gen64_float_width(expr->type));
                break;
            }
            gen64_expr(mod, expr->binary_lhs);
            emit64_push_reg(mod, RAX);
            gen64_expr(mod, expr->binary_rhs);
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_pop_reg(mod, RAX);
            emit64_imul_reg_reg(mod, RAX, RCX);
            break;

        case EXPR_DIV:
        case EXPR_MOD:
            if (expr->kind == EXPR_DIV && type_is_complex(expr->type)) {
                gen64_complex_binary(mod, expr);
                break;
            }
            if (expr->kind == EXPR_DIV && gen64_is_floating(expr->type)) {
                gen64_expr(mod, expr->binary_lhs);
                gen64_convert_to_float_fenv(
                    mod, expr->binary_lhs->type, expr->type, expr);
                emit64_push_reg(mod, RAX);
                gen64_expr(mod, expr->binary_rhs);
                gen64_convert_to_float_fenv(
                    mod, expr->binary_rhs->type, expr->type, expr);
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_pop_reg(mod, RAX);
                gen64_float_binary_raw(mod, 0x5E,
                                       gen64_float_width(expr->type));
                break;
            }
            {
                uint8_t shift;
                if (gen64_unsigned_power_of_two_divisor(
                        expr->type, expr->binary_rhs, &shift)) {
                    gen64_expr(mod, expr->binary_lhs);
                    if (expr->kind == EXPR_DIV) {
                        if (shift != 0u) {
                            if (expr->type->size == 4) {
                                emit64_shr_reg_imm32(mod, RAX, shift);
                            } else {
                                emit64_shr_reg_imm(mod, RAX, shift);
                            }
                        }
                    } else if (shift == 0u) {
                        emit64_xor_reg_reg(mod, RAX, RAX);
                    } else if (expr->type->size == 8) {
                        emit64_mov_reg_imm64(
                            mod, RCX, (UINT64_C(1) << shift) - 1u);
                        emit64_and_reg_reg(mod, RAX, RCX);
                    } else {
                        emit64_and_reg_imm32(
                            mod, RAX, (UINT32_C(1) << shift) - 1u);
                    }
                    emit64_normalize_atomic_value(mod, RAX, expr->type);
                    break;
                }
            }
            {
                uint32_t divisor;
                uint32_t multiplier;
                uint8_t high_shift;
                if (gen64_unsigned_magic_divisor32(
                        expr, &divisor, &multiplier, &high_shift)) {
                    gen64_expr(mod, expr->binary_lhs);
                    if (divisor == 7u || expr->kind == EXPR_MOD) {
                        emit64_push_reg(mod, RAX);
                    }
                    if (divisor == 7u && expr->kind == EXPR_MOD) {
                        emit64_push_reg(mod, RAX);
                    }
                    emit64_mov_reg_imm32(mod, RCX, multiplier);
                    emit64_mul_reg_width(mod, RCX, 4, false);
                    if (divisor == 7u) {
                        /* Correct the rounded-up reciprocal's one-step error
                         * before the final two-bit quotient shift. */
                        emit64_pop_reg(mod, RAX);
                        emit64_sub_reg_reg_width(mod, RAX, RDX, 4);
                        emit64_shr_reg_imm32(mod, RAX, 1u);
                        emit64_add_reg_reg_width(mod, RAX, RDX, 4);
                        emit64_shr_reg_imm32(mod, RAX, 2u);
                        if (expr->kind == EXPR_MOD) {
                            emit64_pop_reg(mod, RCX);
                            emit64_mov_reg_reg(mod, RDX, RAX);
                            emit64_shl_reg_imm(mod, RAX, 3u);
                            emit64_sub_reg_reg(mod, RAX, RDX);
                            emit64_sub_reg_reg(mod, RCX, RAX);
                            emit64_mov_reg_reg(mod, RAX, RCX);
                        }
                    } else {
                        emit64_shr_reg_imm32(mod, RDX, high_shift);
                        if (expr->kind == EXPR_DIV) {
                            emit64_mov_reg_reg(mod, RAX, RDX);
                        } else {
                            emit64_mov_reg_reg(mod, RCX, RDX);
                            emit64_mov_reg_imm32(mod, RDX, divisor);
                            emit64_imul_reg_reg(mod, RCX, RDX);
                            emit64_pop_reg(mod, RAX);
                            emit64_sub_reg_reg(mod, RAX, RCX);
                        }
                    }
                    break;
                }
            }
            gen64_expr(mod, expr->binary_lhs);
            emit64_push_reg(mod, RAX);
            gen64_expr(mod, expr->binary_rhs);
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_pop_reg(mod, RAX);
            if (expr->type && expr->type->is_unsigned) {
                emit64_xor_reg_reg(mod, RDX, RDX);
                emit64_div_reg(mod, RCX);
            } else {
                emit64_cqo(mod);
                emit64_idiv_reg(mod, RCX);
            }
            if (expr->kind == EXPR_MOD) {
                emit64_mov_reg_reg(mod, RAX, RDX);
            }
            break;

        case EXPR_BITAND:
            gen64_expr(mod, expr->binary_lhs);
            emit64_push_reg(mod, RAX);
            gen64_expr(mod, expr->binary_rhs);
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_pop_reg(mod, RAX);
            emit64_and_reg_reg(mod, RAX, RCX);
            break;

        case EXPR_BITOR:
            gen64_expr(mod, expr->binary_lhs);
            emit64_push_reg(mod, RAX);
            gen64_expr(mod, expr->binary_rhs);
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_pop_reg(mod, RAX);
            emit64_or_reg_reg(mod, RAX, RCX);
            break;

        case EXPR_BITXOR:
            gen64_expr(mod, expr->binary_lhs);
            emit64_push_reg(mod, RAX);
            gen64_expr(mod, expr->binary_rhs);
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_pop_reg(mod, RAX);
            emit64_xor_reg_reg(mod, RAX, RCX);
            break;

        case EXPR_LSHIFT:
            {
                int64_t shift_amount = 0;
                int width = gen64_type_width(expr->type) * 8;
                if (expr_eval_integer_constant(expr->binary_rhs,
                                                &shift_amount) &&
                    shift_amount >= 0 && shift_amount < width) {
                    gen64_expr(mod, expr->binary_lhs);
                    emit64_shl_reg_imm(mod, RAX, (uint8_t)shift_amount);
                    emit64_normalize_atomic_value(mod, RAX, expr->type);
                    break;
                }
            }
            gen64_expr(mod, expr->binary_lhs);
            emit64_push_reg(mod, RAX);
            gen64_expr(mod, expr->binary_rhs);
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_pop_reg(mod, RAX);
            emit64_shl_reg_cl(mod, RAX);
            emit64_normalize_atomic_value(mod, RAX, expr->type);
            break;

        case EXPR_RSHIFT:
            {
                int64_t shift_amount = 0;
                int width = gen64_type_width(expr->type) * 8;
                if (expr_eval_integer_constant(expr->binary_rhs,
                                                &shift_amount) &&
                    shift_amount >= 0 && shift_amount < width) {
                    gen64_expr(mod, expr->binary_lhs);
                    if (expr->type && expr->type->is_unsigned) {
                        emit64_shr_reg_imm(mod, RAX, (uint8_t)shift_amount);
                    } else {
                        emit64_sar_reg_imm(mod, RAX, (uint8_t)shift_amount);
                    }
                    emit64_normalize_atomic_value(mod, RAX, expr->type);
                    break;
                }
            }
            gen64_expr(mod, expr->binary_lhs);
            emit64_push_reg(mod, RAX);
            gen64_expr(mod, expr->binary_rhs);
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_pop_reg(mod, RAX);
            if (expr->type && expr->type->is_unsigned) {
                emit64_shr_reg_cl(mod, RAX);
            } else {
                emit64_sar_reg_cl(mod, RAX);
            }
            emit64_normalize_atomic_value(mod, RAX, expr->type);
            break;

        case EXPR_SPACESHIP:
            gen64_spaceship_integer(mod, expr);
            break;

        case EXPR_EQ:
        case EXPR_NE:
        case EXPR_LT:
        case EXPR_GT:
        case EXPR_LE:
        case EXPR_GE: {
            if (type_is_cxx_member_function_pointer(
                    expr->binary_lhs->type) ||
                type_is_cxx_member_function_pointer(
                    expr->binary_rhs->type)) {
                emit64_push_reg(mod, R12);
                emit64_push_reg(mod, R13);
                emit64_sub_reg_imm(mod, RSP, 16);
                emit64_mov_reg_imm32(mod, RAX, 0u);
                emit64_mov_mem_reg(mod, RSP, 0, RAX);
                emit64_mov_mem_reg(mod, RSP, 8, RAX);
                if (expr->binary_lhs->is_cxx_nullptr ||
                    (expr->binary_lhs->type &&
                     expr->binary_lhs->type->kind == TYPE_NULLPTR)) {
                    emit64_mov_reg_reg(mod, RAX, RSP);
                } else if (expr->binary_lhs->kind == EXPR_CALL) {
                    gen64_lvalue(mod, expr->binary_lhs);
                } else {
                    gen64_expr(mod, expr->binary_lhs);
                }
                emit64_mov_reg_reg(mod, R12, RAX);
                if (expr->binary_rhs->is_cxx_nullptr ||
                    (expr->binary_rhs->type &&
                     expr->binary_rhs->type->kind == TYPE_NULLPTR)) {
                    emit64_mov_reg_reg(mod, RAX, RSP);
                } else if (expr->binary_rhs->kind == EXPR_CALL) {
                    gen64_lvalue(mod, expr->binary_rhs);
                } else {
                    gen64_expr(mod, expr->binary_rhs);
                }
                emit64_mov_reg_reg(mod, R13, RAX);
                emit64_mov_reg_mem(mod, RAX, R12, 0);
                emit64_mov_reg_mem(mod, RCX, R13, 0);
                emit64_xor_reg_reg(mod, RAX, RCX);
                emit64_mov_reg_mem(mod, RDX, R12, 8);
                emit64_mov_reg_mem(mod, RCX, R13, 8);
                emit64_xor_reg_reg(mod, RDX, RCX);
                emit64_or_reg_reg(mod, RAX, RDX);
                emit64_test_reg_reg(mod, RAX, RAX);
                emit64_setcc(mod, expr->kind == EXPR_EQ ? CC64_E : CC64_NE,
                             RAX);
                emit64_movzx_r64_r8(mod, RAX, RAX);
                emit64_add_reg_imm(mod, RSP, 16);
                emit64_pop_reg(mod, R13);
                emit64_pop_reg(mod, R12);
                break;
            }
            if (type_is_complex(expr->binary_lhs->type) ||
                type_is_complex(expr->binary_rhs->type)) {
                gen64_complex_compare(mod, expr);
                break;
            }
            if (gen64_is_floating(expr->binary_lhs->type) ||
                gen64_is_floating(expr->binary_rhs->type)) {
                gen64_float_compare(mod, expr);
                break;
            }
            gen64_expr(mod, expr->binary_lhs);
            emit64_push_reg(mod, RAX);
            gen64_expr(mod, expr->binary_rhs);
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_pop_reg(mod, RAX);
            emit64_cmp_reg_reg(mod, RAX, RCX);

            int cc;
            Type* comparison_type = codegen64_comparison_type(expr);
            bool unsigned_compare = comparison_type &&
                                    comparison_type->is_unsigned;
            switch (expr->kind) {
                case EXPR_EQ: cc = CC64_E; break;
                case EXPR_NE: cc = CC64_NE; break;
                case EXPR_LT: cc = unsigned_compare ? CC64_B : CC64_L; break;
                case EXPR_GT: cc = unsigned_compare ? CC64_A : CC64_G; break;
                case EXPR_LE: cc = unsigned_compare ? CC64_BE : CC64_LE; break;
                case EXPR_GE: cc = unsigned_compare ? CC64_AE : CC64_GE; break;
                default: cc = CC64_E; break;
            }

            emit64_setcc(mod, cc, RAX);
            emit64_movzx_r64_r8(mod, RAX, RAX);
            break;
        }

        case EXPR_AND: {
            int end_label = new_label64();
            gen64_expr(mod, expr->binary_lhs);
            gen64_truth_value(mod, expr->binary_lhs->type);
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_jcc_label(mod, CC64_E, end_label);
            gen64_expr(mod, expr->binary_rhs);
            gen64_truth_value(mod, expr->binary_rhs->type);
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_setcc(mod, CC64_NE, RAX);
            emit64_movzx_r64_r8(mod, RAX, RAX);
            emit64_label(mod, end_label);
            break;
        }

        case EXPR_OR: {
            int end_label = new_label64();
            gen64_expr(mod, expr->binary_lhs);
            gen64_truth_value(mod, expr->binary_lhs->type);
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_jcc_label(mod, CC64_NE, end_label);
            gen64_expr(mod, expr->binary_rhs);
            gen64_truth_value(mod, expr->binary_rhs->type);
            emit64_label(mod, end_label);
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_setcc(mod, CC64_NE, RAX);
            emit64_movzx_r64_r8(mod, RAX, RAX);
            break;
        }

        case EXPR_ASSIGN: {
            Type* lhs_type = expr->binary_lhs
                ? expr->binary_lhs->type : NULL;
            if (lhs_type && lhs_type->is_reference) {
                lhs_type = lhs_type->base;
            }
            if (expr->cxx_synthesized_defaulted_array_copy) {
                gen64_defaulted_array_copy(mod, expr);
                break;
            }
            if (gen64_cxx_move_assignment(mod, expr)) break;
            if (expr->binary_lhs &&
                (expr->binary_lhs->kind == EXPR_MEMBER ||
                 expr->binary_lhs->kind == EXPR_PTR_MEMBER) &&
                expr->binary_lhs->member_field &&
                expr->binary_lhs->member_field->is_bitfield) {
                gen64_expr(mod, expr->binary_rhs);
                if (type_is_integer(expr->binary_lhs->type) ||
                    expr->binary_lhs->type->kind == TYPE_ENUM) {
                    emit64_normalize_atomic_value(mod, RAX,
                                                  expr->binary_lhs->type);
                }
                emit64_mov_reg_reg(mod, RCX, RAX);
                gen64_lvalue(mod, expr->binary_lhs);
                emit64_mov_reg_reg(mod, RDX, RAX);
                emit64_bitfield_store(mod, expr->binary_lhs->member_field);
                break;
            }
            if (lhs_type && lhs_type->is_atomic) {
                Type* type = lhs_type;
                gen64_expr(mod, expr->binary_rhs);
                emit64_push_reg(mod, RAX);
                gen64_lvalue(mod, expr->binary_lhs);
                emit64_mov_reg_reg(mod, RDX, RAX);
                emit64_pop_reg(mod, RCX);
                emit64_mov_reg_reg(mod, RAX, RCX);
                emit64_atomic_exchange_width(mod, RAX, RDX, type);
                emit64_mov_reg_reg(mod, RAX, RCX);
                break;
            }
            {
                Type* aggregate_type = lhs_type;
                if (gen64_is_aggregate(aggregate_type)) {
                    int offset = 0;
                    if (gen64_expr_is_lvalue(expr->binary_rhs) ||
                        gen64_expr_is_xvalue(expr->binary_rhs)) {
                        gen64_lvalue(mod, expr->binary_rhs);
                    } else {
                        gen64_expr(mod, expr->binary_rhs);
                    }
                    emit64_push_reg(mod, RAX);
                    gen64_lvalue(mod, expr->binary_lhs);
                    emit64_mov_reg_reg(mod, RDX, RAX);
                    emit64_pop_reg(mod, RCX);
                    while (offset + 8 <= aggregate_type->size) {
                        emit64_mov_reg_mem(mod, RAX, RCX, offset);
                        emit64_mov_mem_reg(mod, RDX, offset, RAX);
                        offset += 8;
                    }
                    while (offset < aggregate_type->size) {
                        emit64_load_typed(mod, RAX, RCX, offset,
                                          type_uchar);
                        emit64_store_typed(mod, RDX, offset, RAX,
                                           type_uchar);
                        ++offset;
                    }
                    emit64_mov_reg_reg(mod, RAX, RDX);
                    break;
                }
            }
            gen64_expr(mod, expr->binary_rhs);
            emit64_push_reg(mod, RAX);
            gen64_lvalue(mod, expr->binary_lhs);
            emit64_pop_reg(mod, RCX);
            if (type_is_integer(lhs_type) ||
                (lhs_type && lhs_type->kind == TYPE_ENUM)) {
                emit64_normalize_atomic_value(mod, RCX,
                                               lhs_type);
            }
            emit64_store_typed(mod, RAX, 0, RCX,
                               lhs_type);
            emit64_mov_reg_reg(mod, RAX, RCX);
            break;
        }

        case EXPR_ADD_ASSIGN:
        case EXPR_SUB_ASSIGN: {
            if (expr->binary_lhs && expr->binary_lhs->type &&
                expr->binary_lhs->type->is_atomic) {
                Type* type = expr->binary_lhs->type;
                uint32_t scale = gen64_pointer_element_size(type);
                if (!type_is_integer(type) && type->kind != TYPE_ENUM &&
                    type->kind != TYPE_PTR) {
                    rcc_error(expr->loc,
                              "atomic +=/-= requires an integer or pointer object");
                    break;
                }
                gen64_expr(mod, expr->binary_rhs);
                if (gen64_pointer_stride_is_dynamic(type)) {
                    emit64_push_reg(mod, RAX);
                    emit64_push_reg(mod, RAX);
                    gen64_vla_extent_for_expr(
                        mod, type->base, expr->binary_lhs);
                    emit64_mov_reg_reg(mod, RCX, RAX);
                    emit64_mov_reg_mem(mod, RAX, RSP, 8);
                    emit64_imul_reg_reg(mod, RAX, RCX);
                    emit64_add_reg_imm(mod, RSP, 16);
                } else {
                    emit64_scale_reg(mod, RAX, scale);
                }
                if (expr->kind == EXPR_SUB_ASSIGN) emit64_neg_reg(mod, RAX);
                emit64_push_reg(mod, RAX);
                gen64_lvalue(mod, expr->binary_lhs);
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_pop_reg(mod, RDX);
                emit64_mov_reg_reg(mod, RAX, RDX);
                emit64_atomic_xadd_width(mod, RAX, RCX, type);
                if (type_is_integer(type) || type->kind == TYPE_ENUM) {
                    emit64_normalize_atomic_value(mod, RAX, type);
                }
                emit64_add_reg_reg(mod, RAX, RDX);
                if (type_is_integer(type) || type->kind == TYPE_ENUM) {
                    emit64_normalize_atomic_value(mod, RAX, type);
                }
                break;
            }
            if (expr->binary_lhs && expr->binary_lhs->type &&
                type_is_complex(expr->binary_lhs->type)) {
                gen64_complex_compound(mod, expr);
                break;
            }
            if (expr->binary_lhs &&
                (expr->binary_lhs->kind == EXPR_MEMBER ||
                 expr->binary_lhs->kind == EXPR_PTR_MEMBER) &&
                expr->binary_lhs->member_field &&
                expr->binary_lhs->member_field->is_bitfield) {
                gen64_lvalue(mod, expr->binary_lhs);
                emit64_push_reg(mod, RAX);
                gen64_bitfield_load(mod, expr->binary_lhs->member_field);
                emit64_push_reg(mod, RAX);
                gen64_expr(mod, expr->binary_rhs);
                emit64_mov_reg_reg(mod, RDX, RAX);
                emit64_pop_reg(mod, RAX);
                if (expr->kind == EXPR_ADD_ASSIGN) {
                    emit64_add_reg_reg(mod, RAX, RDX);
                } else {
                    emit64_sub_reg_reg(mod, RAX, RDX);
                }
                emit64_pop_reg(mod, RDX);
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_bitfield_store(mod, expr->binary_lhs->member_field);
                break;
            }
            if (gen64_is_floating(expr->binary_lhs->type)) {
                int width = gen64_float_width(expr->binary_lhs->type);
                gen64_lvalue(mod, expr->binary_lhs);
                emit64_push_reg(mod, RAX);
                emit64_load_typed(mod, RAX, RAX, 0,
                                  expr->binary_lhs->type);
                emit64_push_reg(mod, RAX);
                gen64_expr(mod, expr->binary_rhs);
                gen64_convert_to_float_fenv(
                    mod, expr->binary_rhs->type,
                    expr->binary_lhs->type, expr);
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_pop_reg(mod, RAX);
                gen64_float_binary_raw(
                    mod, expr->kind == EXPR_ADD_ASSIGN ? 0x58 : 0x5C,
                    width);
                emit64_pop_reg(mod, RCX);
                emit64_store_typed(mod, RCX, 0, RAX,
                                   expr->binary_lhs->type);
                break;
            }
            uint32_t scale = gen64_pointer_element_size(
                expr->binary_lhs->type);
            bool dynamic_scale = gen64_pointer_stride_is_dynamic(
                expr->binary_lhs->type);
            gen64_lvalue(mod, expr->binary_lhs);
            emit64_push_reg(mod, RAX);
            emit64_load_typed(mod, RAX, RAX, 0,
                              expr->binary_lhs->type);
            emit64_push_reg(mod, RAX);
            gen64_expr(mod, expr->binary_rhs);
            if (dynamic_scale) {
                emit64_push_reg(mod, RAX);
                emit64_push_reg(mod, RAX);
                gen64_vla_extent_for_expr(
                    mod, expr->binary_lhs->type->base,
                    expr->binary_lhs);
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_mov_reg_mem(mod, RAX, RSP, 8);
                emit64_imul_reg_reg(mod, RAX, RCX);
                emit64_add_reg_imm(mod, RSP, 16);
            } else {
                emit64_scale_reg(mod, RAX, scale);
            }
            emit64_mov_reg_reg(mod, RDX, RAX);
            emit64_pop_reg(mod, RAX);
            if (expr->kind == EXPR_ADD_ASSIGN) {
                emit64_add_reg_reg(mod, RAX, RDX);
            } else {
                emit64_sub_reg_reg(mod, RAX, RDX);
            }
            emit64_normalize_atomic_value(mod, RAX,
                                          expr->binary_lhs->type);
            emit64_pop_reg(mod, RCX);
            emit64_store_typed(mod, RCX, 0, RAX,
                               expr->binary_lhs->type);
            break;
        }

        case EXPR_MUL_ASSIGN:
        case EXPR_DIV_ASSIGN:
        case EXPR_MOD_ASSIGN:
        case EXPR_AND_ASSIGN:
        case EXPR_OR_ASSIGN:
        case EXPR_XOR_ASSIGN:
        case EXPR_LSHIFT_ASSIGN:
        case EXPR_RSHIFT_ASSIGN: {
            Type* left_type = codegen64_promoted_expression_type(
                expr->binary_lhs);
            Type* right_type = codegen64_promoted_expression_type(
                expr->binary_rhs);
            Type* operation_type =
                expr->kind == EXPR_LSHIFT_ASSIGN ||
                        expr->kind == EXPR_RSHIFT_ASSIGN
                    ? left_type : type_common(left_type, right_type);
            if (expr->binary_lhs && expr->binary_lhs->type &&
                expr->binary_lhs->type->is_atomic) {
                if (gen64_atomic_bitwise_assignment(mod, expr) ||
                    gen64_atomic_arithmetic_assignment(mod, expr)) break;
                rcc_error(expr->loc,
                          "atomic compound assignment operator is not supported by the target RMW backend");
                break;
            }
            if ((expr->kind == EXPR_MUL_ASSIGN ||
                 expr->kind == EXPR_DIV_ASSIGN) &&
                expr->binary_lhs && expr->binary_lhs->type &&
                type_is_complex(expr->binary_lhs->type)) {
                gen64_complex_compound(mod, expr);
                break;
            }
            if (expr->binary_lhs &&
                (expr->binary_lhs->kind == EXPR_MEMBER ||
                 expr->binary_lhs->kind == EXPR_PTR_MEMBER) &&
                expr->binary_lhs->member_field &&
                expr->binary_lhs->member_field->is_bitfield) {
                gen64_lvalue(mod, expr->binary_lhs);
                emit64_push_reg(mod, RAX);
                gen64_bitfield_load(mod, expr->binary_lhs->member_field);
                emit64_push_reg(mod, RAX);
                gen64_expr(mod, expr->binary_rhs);
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_pop_reg(mod, RAX);
                if (expr->kind == EXPR_MUL_ASSIGN) {
                    emit64_imul_reg_reg(mod, RAX, RCX);
                } else if (expr->kind == EXPR_DIV_ASSIGN ||
                           expr->kind == EXPR_MOD_ASSIGN) {
                    if (operation_type && operation_type->is_unsigned) {
                        emit64_xor_reg_reg(mod, RDX, RDX);
                        emit64_div_reg(mod, RCX);
                    } else {
                        emit64_cqo(mod);
                        emit64_idiv_reg(mod, RCX);
                    }
                    if (expr->kind == EXPR_MOD_ASSIGN) {
                        emit64_mov_reg_reg(mod, RAX, RDX);
                    }
                } else if (expr->kind == EXPR_AND_ASSIGN) {
                    emit64_and_reg_reg(mod, RAX, RCX);
                } else if (expr->kind == EXPR_OR_ASSIGN) {
                    emit64_or_reg_reg(mod, RAX, RCX);
                } else if (expr->kind == EXPR_XOR_ASSIGN) {
                    emit64_xor_reg_reg(mod, RAX, RCX);
                } else if (expr->kind == EXPR_LSHIFT_ASSIGN) {
                    emit64_shl_reg_cl(mod, RAX);
                } else if (expr->binary_lhs->type &&
                           expr->binary_lhs->type->is_unsigned) {
                    emit64_shr_reg_cl(mod, RAX);
                } else {
                    emit64_sar_reg_cl(mod, RAX);
                }
                emit64_pop_reg(mod, RDX);
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_bitfield_store(mod, expr->binary_lhs->member_field);
                break;
            }
            if (gen64_is_floating(expr->binary_lhs->type) &&
                (expr->kind == EXPR_MUL_ASSIGN ||
                 expr->kind == EXPR_DIV_ASSIGN)) {
                int width = gen64_float_width(expr->binary_lhs->type);
                gen64_lvalue(mod, expr->binary_lhs);
                emit64_push_reg(mod, RAX);
                emit64_load_typed(mod, RAX, RAX, 0,
                                  expr->binary_lhs->type);
                emit64_push_reg(mod, RAX);
                gen64_expr(mod, expr->binary_rhs);
                gen64_convert_to_float_fenv(
                    mod, expr->binary_rhs->type,
                    expr->binary_lhs->type, expr);
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_pop_reg(mod, RAX);
                gen64_float_binary_raw(
                    mod, expr->kind == EXPR_MUL_ASSIGN ? 0x59 : 0x5E,
                    width);
                emit64_pop_reg(mod, RCX);
                emit64_store_typed(mod, RCX, 0, RAX,
                                   expr->binary_lhs->type);
                break;
            }
            if ((expr->kind == EXPR_DIV_ASSIGN ||
                 expr->kind == EXPR_MOD_ASSIGN) &&
                expr->binary_lhs->type &&
                expr->binary_lhs->type->is_unsigned &&
                (expr->binary_lhs->type->size == 4 ||
                 expr->binary_lhs->type->size == 8)) {
                uint8_t shift;
                if (gen64_unsigned_power_of_two_divisor(
                        operation_type, expr->binary_rhs, &shift)) {
                    gen64_lvalue(mod, expr->binary_lhs);
                    emit64_push_reg(mod, RAX);
                    emit64_load_typed(mod, RAX, RAX, 0,
                                      expr->binary_lhs->type);
                    if (expr->kind == EXPR_DIV_ASSIGN) {
                        if (shift != 0u) {
                            if (expr->binary_lhs->type->size == 4) {
                                emit64_shr_reg_imm32(mod, RAX, shift);
                            } else {
                                emit64_shr_reg_imm(mod, RAX, shift);
                            }
                        }
                    } else if (shift == 0u) {
                        emit64_xor_reg_reg(mod, RAX, RAX);
                    } else if (expr->binary_lhs->type->size == 8) {
                        emit64_mov_reg_imm64(
                            mod, RCX, (UINT64_C(1) << shift) - 1u);
                        emit64_and_reg_reg(mod, RAX, RCX);
                    } else {
                        emit64_and_reg_imm32(
                            mod, RAX, (UINT32_C(1) << shift) - 1u);
                    }
                    emit64_normalize_atomic_value(
                        mod, RAX, expr->binary_lhs->type);
                    emit64_pop_reg(mod, RCX);
                    emit64_store_typed(mod, RCX, 0, RAX,
                                       expr->binary_lhs->type);
                    break;
                }
            }
            gen64_lvalue(mod, expr->binary_lhs);
            emit64_push_reg(mod, RAX);
            emit64_load_typed(mod, RAX, RAX, 0,
                              expr->binary_lhs->type);
            emit64_push_reg(mod, RAX);
            gen64_expr(mod, expr->binary_rhs);
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_pop_reg(mod, RAX);
            if (expr->kind == EXPR_MUL_ASSIGN) {
                emit64_imul_reg_reg(mod, RAX, RCX);
            } else if (expr->kind == EXPR_DIV_ASSIGN ||
                       expr->kind == EXPR_MOD_ASSIGN) {
                if (operation_type && operation_type->is_unsigned) {
                    emit64_xor_reg_reg(mod, RDX, RDX);
                    emit64_div_reg(mod, RCX);
                } else {
                    emit64_cqo(mod);
                    emit64_idiv_reg(mod, RCX);
                }
                if (expr->kind == EXPR_MOD_ASSIGN) {
                    emit64_mov_reg_reg(mod, RAX, RDX);
                }
            } else if (expr->kind == EXPR_AND_ASSIGN) {
                emit64_and_reg_reg(mod, RAX, RCX);
            } else if (expr->kind == EXPR_OR_ASSIGN) {
                emit64_or_reg_reg(mod, RAX, RCX);
            } else if (expr->kind == EXPR_XOR_ASSIGN) {
                emit64_xor_reg_reg(mod, RAX, RCX);
            } else if (expr->kind == EXPR_LSHIFT_ASSIGN) {
                emit64_shl_reg_cl(mod, RAX);
            } else if (expr->binary_lhs->type &&
                       expr->binary_lhs->type->is_unsigned) {
                emit64_shr_reg_cl(mod, RAX);
            } else {
                emit64_sar_reg_cl(mod, RAX);
            }
            emit64_normalize_atomic_value(mod, RAX,
                                          expr->binary_lhs->type);
            emit64_pop_reg(mod, RCX);
            emit64_store_typed(mod, RCX, 0, RAX,
                               expr->binary_lhs->type);
            break;
        }

        case EXPR_COND: {
            if (type_is_complex(expr->type)) {
                int else_label = new_label64();
                int end_label = new_label64();
                gen64_truth_expression(mod, expr->cond_test);
                emit64_test_reg_reg(mod, RAX, RAX);
                emit64_jcc_label(mod, CC64_E, else_label);
                gen64_expr(mod, expr->cond_then);
                emit64_jmp_label(mod, end_label);
                emit64_label(mod, else_label);
                gen64_expr(mod, expr->cond_else);
                emit64_label(mod, end_label);
                break;
            }
            if (gen64_is_aggregate(expr->type)) {
                gen64_lvalue(mod, expr);
                break;
            }
            int else_label = new_label64();
            int end_label = new_label64();
            gen64_truth_expression(mod, expr->cond_test);
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_jcc_label(mod, CC64_E, else_label);
            gen64_expr(mod, expr->cond_then);
            gen64_convert_to_float_fenv(
                mod, expr->cond_then->type, expr->type, expr);
            emit64_jmp_label(mod, end_label);
            emit64_label(mod, else_label);
            gen64_expr(mod, expr->cond_else);
            gen64_convert_to_float_fenv(
                mod, expr->cond_else->type, expr->type, expr);
            emit64_label(mod, end_label);
            break;
        }

        case EXPR_CALL: {
            if (expr->cxx_typeinfo_hash_code) {
                gen64_expr(mod, expr->call_func->member_base);
                emit64_mov_reg_mem(mod, RAX, RAX, 0);
                break;
            }
            if (expr->cxx_typeinfo_name) {
                gen64_expr(mod, expr->call_func->member_base);
                emit64_mov_reg_mem(mod, RAX, RAX, 8);
                break;
            }
            if (expr->cxx_typeinfo_before) {
                gen64_expr(mod, expr->call_func->member_base);
                emit64_push_reg(mod, RAX);
                gen64_expr(mod, expr->call_args->expr);
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_pop_reg(mod, RAX);
                emit64_cmp_reg_reg(mod, RAX, RCX);
                emit64_setcc(mod, CC64_B, RAX);
                emit64_movzx_r64_r8(mod, RAX, RAX);
                break;
            }
            if (expr->call_is_new) {
                gen64_cxx_new(mod, expr);
                break;
            }
            if (expr->call_is_delete && expr->call_delete_is_array &&
                (expr->call_delete_array_cleanup ||
                 expr->call_delete_array_destructor ||
                 expr->call_delete_object_type)) {
                gen64_cxx_array_destructor(mod, expr);
                break;
            }
            if (expr->call_is_delete &&
                (expr->call_delete_cleanup || expr->call_delete_destructor)) {
                gen64_cxx_delete(mod, expr);
                break;
            }
            if (gen64_inline_method_call(mod, expr)) break;
            if (gen64_compiler_builtin(mod, expr)) break;
            if (gen64_atomic_builtin(mod, expr)) break;
            if (expr->call_member_pointer_application) {
                Expr* application = expr->call_member_pointer_application;
                if (expr->call_member_pointer_value_offset >= 0 ||
                    expr->call_member_pointer_this_offset >= 0 ||
                    !application->binary_lhs || !application->binary_rhs) {
                    rcc_error(expr->loc,
                              "member-function pointer call has incomplete ABI frame metadata");
                    break;
                }
                gen64_expr(mod, application->binary_lhs);
                if (application->cxx_virtual_base_member_access) {
                    if (!application->cxx_virtual_base_source_class ||
                        application->cxx_virtual_base_pointer_offset < 0 ||
                        application->cxx_virtual_base_index < 0 ||
                        application->cxx_virtual_base_index >=
                            application->cxx_virtual_base_source_class
                                ->virtual_base_count) {
                        rcc_error(application->loc,
                                  "member-function pointer virtual-base receiver metadata is incomplete");
                        break;
                    }
                    emit64_mov_reg_mem(
                        mod, RDX, RAX,
                        application->cxx_virtual_base_pointer_offset);
                    emit64_mov_reg_mem(
                        mod, RCX, RDX,
                        application->cxx_virtual_base_index * 8);
                    emit64_add_reg_reg(mod, RAX, RCX);
                    if (application->cxx_virtual_base_nested_adjustment !=
                        0) {
                        emit64_add_reg_imm(
                            mod, RAX,
                            application->cxx_virtual_base_nested_adjustment);
                    }
                } else if (application->cxx_pointer_adjustment_valid &&
                           application->cxx_pointer_adjustment != 0) {
                    emit64_add_reg_imm(
                        mod, RAX,
                        application->cxx_pointer_adjustment);
                }
                emit64_mov_mem_reg(
                    mod, RBP, expr->call_member_pointer_this_offset, RAX);
                gen64_expr(mod, application->binary_rhs);
                emit64_mov_reg_reg(mod, RCX, RAX);
                emit64_mov_reg_mem(mod, RDX, RCX, 0);
                emit64_mov_mem_reg(
                    mod, RBP, expr->call_member_pointer_value_offset, RDX);
                emit64_mov_reg_mem(mod, RCX, RCX, 8);
                emit64_mov_mem_reg(
                    mod, RBP,
                    expr->call_member_pointer_value_offset + 8, RCX);
                emit64_mov_reg_mem(
                    mod, RCX, RBP,
                    expr->call_member_pointer_value_offset);
                emit64_test_reg_reg(mod, RCX, RCX);
                int null_pointer_label = new_label64();
                int receiver_ready_label = new_label64();
                emit64_jcc_label(mod, CC64_E, null_pointer_label);
                emit64_mov_reg_mem(
                    mod, RCX, RBP,
                    expr->call_member_pointer_value_offset + 8);
                emit64_mov_reg_mem(
                    mod, RDX, RBP, expr->call_member_pointer_this_offset);
                emit64_add_reg_reg(mod, RDX, RCX);
                emit64_jmp_label(mod, receiver_ready_label);
                emit64_label(mod, null_pointer_label);
                emit64_mov_reg_imm32(mod, RDX, 0u);
                emit64_label(mod, receiver_ready_label);
                emit64_mov_mem_reg(
                    mod, RBP, expr->call_member_pointer_this_offset, RDX);
            }
            /* x86-64 System V ABI: RDI, RSI, RDX, RCX, R8, R9 */
            int arg_regs[] = {RDI, RSI, RDX, RCX, R8, R9};
            int argc = exprlist_len(expr->call_args);
            int gp_cursor;
            int fp_cursor;
            int temp_bytes = 0;
            int stack_bytes = 0;
            int stack_padding;
            int stack_alignment = 16;
            bool aggregate_result = gen64_is_aggregate(expr->type);
            Gen64AggregateClass result_class;
            if (aggregate_result) {
                result_class = gen64_classify_aggregate(expr->type);
            } else {
                result_class = gen64_empty_aggregate_class();
            }
            bool memory_result = aggregate_result && result_class.memory;
            int register_base = memory_result ? 1 : 0;
            Gen64CallArg* call_arguments = rcc_alloc(
                (size_t)argc * sizeof(*call_arguments));
            Type* function_type;
            TypeParam* parameter;

            /* Collect arguments */
            ExprList** args = rcc_alloc(argc * sizeof(ExprList*));
            Type** argument_types = rcc_alloc(argc * sizeof(Type*));
            function_type = expr->call_abi_function_type
                ? expr->call_abi_function_type
                : (expr->call_func ? expr->call_func->type : NULL);
            if (function_type && function_type->kind == TYPE_PTR) {
                function_type = function_type->base;
            }
            parameter = function_type && function_type->kind == TYPE_FUNC
                ? function_type->params : NULL;
            int i = 0;
            for (ExprList* a = expr->call_args; a; a = a->next) {
                bool variadic_nontrivial_class;
                Type* argument_type;
                args[i++] = a;
                argument_type = a->expr ? a->expr->type : NULL;
                variadic_nontrivial_class = !parameter && function_type &&
                    function_type->variadic && argument_type &&
                    rcc_sema_cxx_is_nontrivial_for_calls(argument_type) &&
                    (argument_type->kind == TYPE_STRUCT ||
                     argument_type->kind == TYPE_UNION);
                argument_types[i - 1] = parameter ? parameter->type
                    : variadic_nontrivial_class
                        ? type_ptr(argument_type)
                        : gen64_default_argument_type(argument_type);
                if (parameter) parameter = parameter->next;
                call_arguments[i - 1].indirect_class =
                    gen64_cxx_indirect_parameter(argument_types[i - 1]);
                call_arguments[i - 1].is_aggregate =
                    !call_arguments[i - 1].indirect_class &&
                    gen64_is_aggregate(argument_types[i - 1]);
                if (call_arguments[i - 1].is_aggregate) {
                    call_arguments[i - 1].aggregate =
                        gen64_classify_aggregate(argument_types[i - 1]);
                } else {
                    call_arguments[i - 1].aggregate =
                        gen64_empty_aggregate_class();
                }
                call_arguments[i - 1].memory = false;
                call_arguments[i - 1].storage =
                    call_arguments[i - 1].is_aggregate
                        ? gen64_aggregate_storage(argument_types[i - 1]) : 8;
                call_arguments[i - 1].materialize_reference_temporary =
                    a->cxx_temporary_owner != NULL ||
                    gen64_reference_argument_needs_temporary(
                        argument_types[i - 1], a->expr);
            }
            gp_cursor = register_base;
            fp_cursor = 0;
            for (i = 0; i < argc; ++i) {
                Gen64CallArg* argument = &call_arguments[i];
                Type* type = argument_types[i];
                if (argument->is_aggregate) {
                    int gp_count = 0;
                    int fp_count = 0;
                    if (!argument->aggregate.memory) {
                        for (int index = 0;
                             index < argument->aggregate.count; ++index) {
                            if (argument->aggregate.classes[index] ==
                                GEN64_CLASS_INTEGER) {
                                ++gp_count;
                            } else if (argument->aggregate.classes[index] ==
                                       GEN64_CLASS_SSE) {
                                ++fp_count;
                            }
                        }
                    }
                    if (argument->aggregate.memory ||
                        gp_cursor + gp_count > 6 || fp_cursor + fp_count > 8) {
                        argument->memory = true;
                    } else {
                        argument->gp_start = gp_cursor;
                        argument->fp_start = fp_cursor;
                        gp_cursor += gp_count;
                        fp_cursor += fp_count;
                    }
                } else if ((type && type->is_reference) ||
                           argument->indirect_class) {
                    if (gp_cursor < 6) {
                        argument->gp_start = gp_cursor++;
                    } else {
                        argument->memory = true;
                    }
                } else if (gen64_is_floating(type)) {
                    if (fp_cursor < 8) {
                        argument->fp_start = fp_cursor++;
                    } else {
                        argument->memory = true;
                    }
                } else if (gp_cursor < 6) {
                    argument->gp_start = gp_cursor++;
                } else {
                    argument->memory = true;
                }
                if (argument->memory) {
                    int alignment = type && type->align > 8
                        ? type->align : 8;
                    if (alignment > stack_alignment) {
                        stack_alignment = alignment;
                    }
                    int remainder = stack_bytes % alignment;
                    if (remainder) {
                        stack_bytes += alignment - remainder;
                    }
                    argument->stack_offset = stack_bytes;
                    stack_bytes += argument->storage;
                }
                if (argument->materialize_reference_temporary) {
                    Type* value_type = argument_types[i]->base;
                    if (!value_type) {
                        rcc_error(args[i]->expr->loc,
                                  "reference temporary has no referred-to type");
                    }
                    if (value_type &&
                        (gen64_is_aggregate(value_type) ||
                         value_type->kind == TYPE_ARRAY)) {
                        argument->value_temp_offset = -1;
                    } else {
                        argument->value_temp_offset = temp_bytes;
                        temp_bytes += 8;
                    }
                    argument->temp_offset = temp_bytes;
                    temp_bytes += 8;
                } else {
                    argument->temp_offset = temp_bytes;
                    argument->value_temp_offset = -1;
                    temp_bytes += argument->storage;
                }
            }
            /* Keep ordinary outgoing areas aligned to the ABI baseline.
             * MEMORY arguments with stronger alignment use a dynamically
             * aligned outgoing area below. */
            stack_padding = stack_alignment > 16
                ? 0 : (16 - ((temp_bytes + stack_bytes) & 15)) & 15;

            /* Evaluate arguments into a private, contiguous temporary area.
             * This keeps source evaluation independent of register assignment
             * and lets mixed INTEGER/SSE aggregates be copied losslessly. */
            if (temp_bytes) {
                emit64_sub_reg_imm(mod, RSP, temp_bytes);
                active_cxx_constructor_this_stack_bias64 += temp_bytes;
            }
            emit64_mov_reg_reg(mod, R10, RSP);
            for (i = argc - 1; i >= 0; i--) {
                Expr* argument = args[i]->expr;
                Type* passed_type = argument_types[i];
                Gen64CallArg* layout = &call_arguments[i];
                if (layout->indirect_class) {
                    if (args[i]->cxx_temporary_is_parameter_object ||
                        !gen64_expr_is_lvalue(argument)) {
                        gen64_expr(mod, argument);
                    } else {
                        gen64_lvalue(mod, argument);
                    }
                    emit64_mov_mem_reg(mod, RSP, layout->temp_offset, RAX);
                    if (args[i]->cxx_temporary_owner) {
                        emit64_mov_mem_reg(
                            mod, RBP,
                            args[i]->cxx_temporary_owner->var_offset, RAX);
                    }
                    gen64_push_call_temporary_cleanup(
                        mod, args[i]->cxx_temporary_owner,
                        args[i]->cxx_temporary_cleanups);
                } else if (layout->is_aggregate) {
                    if (type_is_cxx_member_function_pointer(passed_type) &&
                        (argument->is_cxx_nullptr ||
                         (argument->type &&
                          argument->type->kind == TYPE_NULLPTR))) {
                        emit64_mov_reg_imm32(mod, RAX, 0u);
                        emit64_mov_mem_reg(mod, RSP, layout->temp_offset,
                                           RAX);
                        emit64_mov_mem_reg(mod, RSP,
                                           layout->temp_offset + 8, RAX);
                        continue;
                    } else if (args[i]->cxx_temporary_owner &&
                        argument->kind == EXPR_CAST &&
                        argument->cxx_virtual_base_adjustment) {
                        gen64_expr(mod, argument->cast_expr);
                        emit64_mov_mem_reg(
                            mod, RBP,
                            args[i]->cxx_temporary_owner->var_offset, RAX);
                        gen64_cxx_reference_adjustment(mod, argument);
                    } else if (argument->kind == EXPR_VA_ARG ||
                               !gen64_expr_is_lvalue(argument)) {
                        gen64_expr(mod, argument);
                    } else {
                        gen64_lvalue(mod, argument);
                    }
                    if (args[i]->cxx_temporary_owner &&
                        !(argument->kind == EXPR_CAST &&
                          argument->cxx_virtual_base_adjustment)) {
                        int adjustment = argument->kind == EXPR_CAST &&
                                argument->cxx_pointer_adjustment_valid
                            ? argument->cxx_pointer_adjustment : 0;
                        emit64_mov_reg_reg(mod, R11, RAX);
                        if (adjustment > 0) {
                            emit64_sub_reg_imm(mod, RAX, adjustment);
                        } else if (adjustment < 0) {
                            emit64_add_reg_imm(mod, RAX, -adjustment);
                        }
                        emit64_mov_mem_reg(
                            mod, RBP,
                            args[i]->cxx_temporary_owner->var_offset, RAX);
                        emit64_mov_reg_reg(mod, RAX, R11);
                    }
                    emit64_mov_reg_reg(mod, R11, RAX);
                    gen64_copy_memory(mod, RSP, layout->temp_offset,
                                      R11, 0, passed_type->size);
                    gen64_push_call_temporary_cleanup(
                        mod, args[i]->cxx_temporary_owner,
                        args[i]->cxx_temporary_cleanups);
                } else if (passed_type && passed_type->is_reference) {
                    if (layout->materialize_reference_temporary) {
                        Type* value_type = passed_type->base;
                        if (gen64_is_aggregate(value_type) ||
                            (value_type &&
                             value_type->kind == TYPE_ARRAY)) {
                            if (args[i]->cxx_temporary_owner) {
                                gen64_expr(mod, argument);
                                emit64_mov_mem_reg(
                                    mod, RBP,
                                    args[i]->cxx_temporary_owner->var_offset,
                                    RAX);
                            } else {
                                gen64_lvalue(mod, argument);
                            }
                            gen64_cxx_reference_adjustment(mod, argument);
                        } else {
                            gen64_expr(mod, argument);
                            if (gen64_is_floating(value_type)) {
                                gen64_convert_to_float_fenv(
                                    mod, argument->type, value_type,
                                    argument);
                            } else if (type_is_integer(value_type) ||
                                       (value_type &&
                                        value_type->kind == TYPE_ENUM)) {
                                emit64_normalize_atomic_value(mod, RAX,
                                                              value_type);
                            }
                            emit64_store_typed(mod, RSP,
                                               layout->value_temp_offset, RAX,
                                               value_type);
                            emit64_lea(mod, RAX, RSP,
                                       layout->value_temp_offset);
                        }
                        emit64_mov_mem_reg(mod, RSP, layout->temp_offset, RAX);
                        gen64_push_call_temporary_cleanup(
                            mod, args[i]->cxx_temporary_owner,
                            args[i]->cxx_temporary_cleanups);
                    } else {
                        gen64_lvalue(mod, argument);
                        gen64_cxx_reference_adjustment(mod, argument);
                        emit64_mov_mem_reg(mod, RSP, layout->temp_offset, RAX);
                    }
                } else {
                    if (expr->call_member_pointer_application && i == 0) {
                        emit64_mov_reg_mem(
                            mod, RAX, RBP,
                            expr->call_member_pointer_this_offset);
                    } else {
                        gen64_expr(mod, argument);
                    }
                    if (gen64_is_floating(passed_type)) {
                        /* Sema records the source expression type and the
                         * call ABI type separately.  This matters for both
                         * fixed floating parameters and the default
                         * promotion of float variadic arguments: the raw
                         * value must be converted before it is copied to the
                         * temporary area, otherwise a float's 32-bit bits
                         * would be interpreted as a double. */
                        gen64_convert_to_float_fenv(
                            mod, argument->type, passed_type, argument);
                    } else if (type_is_integer(passed_type) ||
                        (passed_type && passed_type->kind == TYPE_ENUM)) {
                        emit64_normalize_atomic_value(mod, RAX,
                                                       passed_type);
                    }
                    emit64_mov_mem_reg(mod, RSP, layout->temp_offset, RAX);
                    if (args[i]->cxx_temporary_owner && passed_type &&
                        passed_type->kind == TYPE_PTR &&
                        (passed_type->base == argument->type ||
                         (expr->call_is_explicit_destructor && i == 0))) {
                        emit64_mov_mem_reg(
                            mod, RBP,
                            args[i]->cxx_temporary_owner->var_offset, RAX);
                        if (expr->call_is_explicit_destructor && i == 0) {
                            gen64_push_explicit_destructor_cleanup(
                                mod, args[i]->cxx_temporary_owner,
                                args[i]->cxx_temporary_cleanups);
                        } else {
                            gen64_push_call_temporary_cleanup(
                                mod, args[i]->cxx_temporary_owner,
                                args[i]->cxx_temporary_cleanups);
                        }
                    }
                }
            }
            gen64_push_call_temporary_cleanup(
                mod, NULL, expr->cxx_temporary_cleanups);
            if (temp_bytes) {
                active_cxx_constructor_this_stack_bias64 -= temp_bytes;
            }
            gen64_transfer_by_value_argument_cleanups64(
                mod, expr->call_args);
            if (temp_bytes) emit64_mov_reg_reg(mod, R10, RSP);
            if (stack_bytes + stack_padding) {
                if (stack_alignment > 16) {
                    int reserve_bytes;
                    if (stack_alignment >
                            (int)RCC_MAX_SUPPORTED_ALIGNMENT ||
                        stack_alignment <= 0 ||
                        (stack_alignment & (stack_alignment - 1)) != 0 ||
                        stack_bytes > INT_MAX - stack_alignment - 8) {
                        rcc_error(expr->loc,
                                  "SysV outgoing argument alignment overflows");
                    }
                    reserve_bytes = stack_bytes + stack_alignment + 8;
                    /* Preserve the temporary-area base above the outgoing
                     * arguments, then align the actual call stack pointer.
                     * The saved pointer lets the normal cleanup restore RSP
                     * exactly even when the incoming frame was only 16-byte
                     * aligned. Probe each intervening page before switching
                     * RSP so hosted guarded stacks can grow safely for large
                     * over-aligned argument areas. */
                    emit64_mov_reg_reg(mod, R11, RSP);
                    if (reserve_bytes > 4096) {
                        emit64_mov_reg_reg(mod, RAX, RSP);
                        emit64_mov_reg_imm32(mod, RDX, 0u);
                        for (int remaining = reserve_bytes;
                             remaining > 4096; remaining -= 4096) {
                            emit64_sub_reg_imm(mod, RAX, 4096);
                            emit64_mov_mem_reg(mod, RAX, 0, RDX);
                        }
                    }
                    emit64_sub_reg_imm(mod, RSP, reserve_bytes);
                    emit64_mov_reg_reg(mod, RAX, RSP);
                    emit64_add_reg_imm(mod, RAX, stack_alignment - 1);
                    emit64_mov_reg_imm64(
                        mod, RDX, ~(uint64_t)(stack_alignment - 1));
                    emit64_and_reg_reg(mod, RAX, RDX);
                    emit64_mov_reg_reg(mod, RSP, RAX);
                    emit64_mov_mem_reg(mod, RSP, stack_bytes, R11);
                } else {
                    emit64_sub_reg_imm(
                        mod, RSP, stack_bytes + stack_padding);
                }
                emit64_mov_reg_reg(mod, RAX, RSP);
                emit64_mov_reg_imm32(mod, RDX, 0u);
                for (i = 0; i < stack_bytes; i += 8) {
                    emit64_mov_mem_reg(mod, RSP, i, RDX);
                }
                if (stack_alignment > 16) {
                    emit64_mov_reg_mem(mod, R10, RSP, stack_bytes);
                } else {
                    emit64_mov_reg_reg(mod, R10, RSP);
                    emit64_add_reg_imm(mod, R10,
                                       stack_bytes + stack_padding);
                }
                for (i = 0; i < argc; ++i) {
                    Gen64CallArg* layout = &call_arguments[i];
                    if (layout->memory) {
                        gen64_copy_memory(mod, RSP, layout->stack_offset,
                                          R10, layout->temp_offset,
                                          layout->storage);
                    }
                }
            } else if (temp_bytes) {
                /* Nested calls may clobber all caller-saved registers while
                 * evaluating the source arguments.  Re-anchor the temporary
                 * area before reloading the final argument registers. */
                emit64_mov_reg_reg(mod, R10, RSP);
            }
            gp_cursor = register_base;
            fp_cursor = 0;
            for (i = 0; i < argc; ++i) {
                Type* passed_type = argument_types[i];
                Gen64CallArg* layout = &call_arguments[i];
                if (layout->memory) continue;
                if (layout->is_aggregate) {
                    for (int index = 0; index < layout->aggregate.count;
                         ++index) {
                        if (layout->aggregate.classes[index] ==
                            GEN64_CLASS_INTEGER) {
                            emit64_mov_reg_mem(
                                mod, arg_regs[gp_cursor++],
                                R10, layout->temp_offset + index * 8);
                        } else {
                            emit64_mov_xmm_from_memory(
                                mod, fp_cursor++, R10,
                                layout->temp_offset + index * 8, 8);
                        }
                    }
                } else if (passed_type && passed_type->is_reference) {
                    emit64_mov_reg_mem(mod, arg_regs[gp_cursor++], R10,
                                       layout->temp_offset);
                } else if (gen64_is_floating(passed_type)) {
                    emit64_mov_xmm_from_memory(mod, fp_cursor++, R10,
                                               layout->temp_offset,
                                               gen64_float_width(passed_type));
                } else {
                    emit64_mov_reg_mem(mod, arg_regs[gp_cursor++], R10,
                                       layout->temp_offset);
                }
            }
            rcc_free(argument_types);
            rcc_free(args);

            if (aggregate_result && expr->call_result_offset >= 0) {
                rcc_error(expr->loc,
                          "aggregate call has no automatic result slot");
            }
            if (memory_result) {
                if (expr == active_static_reference_result_call64 &&
                    active_static_reference_result_symbol64) {
                    if (active_static_reference_result_decl64) {
                        gen64_decl_storage_address(
                            mod, active_static_reference_result_decl64);
                    } else {
                        gen64_symbol_address(
                            mod, active_static_reference_result_symbol64, 0u);
                    }
                    emit64_mov_reg_reg(mod, RDI, RAX);
                } else {
                    emit64_lea(mod, RDI, RBP, expr->call_result_offset);
                }
            }

            /* Direct calls use rel32 and produce a .ro relocation only when
             * the definition is external to this translation unit. */
            if (expr->call_member_pointer_application) {
                int direct_member_pointer_label = new_label64();
                int member_pointer_call_label = new_label64();
                emit64_mov_reg_mem(
                    mod, RAX, RBP,
                    expr->call_member_pointer_value_offset);
                emit64_mov_reg_imm32(mod, RCX, 1u);
                emit64_test_reg_reg(mod, RAX, RCX);
                emit64_jcc_label(mod, CC64_E,
                                 direct_member_pointer_label);
                emit64_mov_reg_mem(
                    mod, RCX, RBP,
                    expr->call_member_pointer_this_offset);
                emit64_mov_reg_mem(mod, RCX, RCX, 0);
                emit64_sub_reg_imm(mod, RAX, 1);
                emit64_add_reg_reg(mod, RAX, RCX);
                emit64_mov_reg_mem(mod, R11, RAX, 0);
                emit64_jmp_label(mod, member_pointer_call_label);
                emit64_label(mod, direct_member_pointer_label);
                emit64_mov_reg_reg(mod, R11, RAX);
                emit64_label(mod, member_pointer_call_label);
                if (function_type && function_type->kind == TYPE_FUNC &&
                    function_type->variadic) {
                    emit64_mov_reg_imm32(mod, RAX, (uint32_t)fp_cursor);
                }
                emit_rex(mod, false, 2, 0, R11);
                emit_byte(mod, 0xFF);  /* CALL R11 */
                emit_byte(mod, modrm64(3, 2, R11));
            } else if (expr->call_is_virtual && expr->call_virtual_index >= 0) {
                /* The implicit this argument is always the first GP
                 * argument.  Load the most-derived function from its vptr
                 * after all source arguments have been evaluated. */
                emit64_mov_reg_mem(mod, RAX, arg_regs[register_base], 0);
                emit64_mov_reg_mem(mod, RAX, RAX,
                                   expr->call_virtual_index * 8);
                emit_byte(mod, 0xFF);  /* CALL RAX */
                emit_byte(mod, modrm64(3, 2, RAX));
            } else if (expr->call_func->kind == EXPR_IDENT &&
                expr->call_func->ident_decl &&
                expr->call_func->ident_decl->kind == DECL_FUNC) {
                Decl* function = expr->call_func->ident_decl;
                uint32_t call_offset;
                if (function_type && function_type->kind == TYPE_FUNC &&
                    function_type->variadic) {
                    emit64_mov_reg_imm32(mod, RAX, (uint32_t)fp_cursor);
                }
                emit_byte(mod, 0xE8);
                call_offset = code_offset(mod);
                emit_dword(mod, 0u);
                /* Resolve local definitions after the complete translation
                 * unit has been emitted; unresolved calls retain a typed
                 * rel32 relocation for rld to resolve. */
                add_func_call_ref64(decl_link_name(function), call_offset);
            } else {
                gen64_expr(mod, expr->call_func);
                emit64_mov_reg_reg(mod, R11, RAX);
                if (function_type && function_type->kind == TYPE_FUNC &&
                    function_type->variadic) {
                    emit64_mov_reg_imm32(mod, RAX, (uint32_t)fp_cursor);
                }
                emit_rex(mod, false, 2, 0, R11);
                emit_byte(mod, 0xFF);  /* CALL R11 */
                emit_byte(mod, modrm64(3, 2, R11));
            }

            if (expr->type && gen64_is_floating(expr->type)) {
                emit64_mov_gpr_from_xmm(
                    mod, RAX, 0, gen64_float_width(expr->type));
            }

            if (aggregate_result && !memory_result) {
                int gp_return = 0;
                int fp_return = 0;
                if (result_class.count == 2 &&
                    result_class.classes[0] == GEN64_CLASS_SSE &&
                    result_class.classes[1] == GEN64_CLASS_INTEGER) {
                    /* Preserve the INTEGER-class return in RAX before
                     * extracting the leading SSE eightbyte through RAX. */
                    int trailing_bytes = expr->type->size - 8;
                    if (trailing_bytes > 8) trailing_bytes = 8;
                    emit64_store_integer_bytes(
                        mod, RBP, expr->call_result_offset + 8, RAX,
                        trailing_bytes);
                }
                for (int index = 0; index < result_class.count; ++index) {
                    int byte_offset = index * 8;
                    int chunk_bytes = expr->type->size - byte_offset;
                    if (chunk_bytes > 8) chunk_bytes = 8;
                    if (result_class.classes[index] == GEN64_CLASS_INTEGER) {
                        if (!(result_class.count == 2 && index == 1 &&
                              result_class.classes[0] == GEN64_CLASS_SSE)) {
                            emit64_store_integer_bytes(
                                mod, RBP,
                                expr->call_result_offset + byte_offset,
                                gp_return++ == 0 ? RAX : RDX,
                                chunk_bytes);
                        }
                    } else {
                        emit64_mov_gpr_from_xmm(mod, RAX, fp_return++, 8);
                        emit64_store_integer_bytes(
                            mod, RBP,
                            expr->call_result_offset + byte_offset, RAX,
                            chunk_bytes);
                    }
                }
            }

            /* Clean up stack arguments */
            if (stack_alignment > 16 && stack_bytes) {
                emit64_mov_reg_mem(mod, R11, RSP, stack_bytes);
                emit64_mov_reg_reg(mod, RSP, R11);
                if (temp_bytes) emit64_add_reg_imm(mod, RSP, temp_bytes);
            } else if (temp_bytes + stack_bytes + stack_padding) {
                emit64_add_reg_imm(mod, RSP,
                                   temp_bytes + stack_bytes + stack_padding);
            }
            if (aggregate_result && !memory_result) {
                if (expr->call_result_offset >= 0) {
                    rcc_error(expr->loc,
                              "aggregate call has no automatic result slot");
                } else {
                    emit64_lea(mod, RAX, RBP, expr->call_result_offset);
                }
            }
            rcc_free(call_arguments);
            break;
        }

        case EXPR_VA_START:
            gen64_expr(mod, expr->va_list_operand);
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_mov_reg_imm32(
                mod, RAX, (uint32_t)current_function_va_gp_offset64);
            emit64_store_typed(mod, RCX, 0, RAX, type_uint);
            emit64_mov_reg_imm32(
                mod, RAX, (uint32_t)current_function_va_fp_offset64);
            emit64_store_typed(mod, RCX, 4, RAX, type_uint);
            if (current_function_va_overflow_base_offset64 != 0) {
                emit64_mov_reg_mem(
                    mod, RAX, RBP,
                    current_function_va_overflow_base_offset64);
                emit64_lea(mod, RAX, RAX,
                           current_function_va_overflow_offset64);
            } else {
                emit64_lea(mod, RAX, RBP,
                           current_function_va_overflow_offset64);
            }
            emit64_mov_mem_reg(mod, RCX, 8, RAX);
            emit64_lea(mod, RAX, RBP,
                       current_function_va_reg_save_offset64);
            emit64_mov_mem_reg(mod, RCX, 16, RAX);
            emit64_mov_reg_imm32(mod, RAX, 0u);
            break;

        case EXPR_VA_END:
            emit64_mov_reg_imm32(mod, RAX, 0u);
            break;

        case EXPR_VA_COPY:
            gen64_expr(mod, expr->va_second_operand);
            emit64_push_reg(mod, RAX);
            gen64_expr(mod, expr->va_list_operand);
            emit64_pop_reg(mod, RCX);
            emit64_mov_reg_mem(mod, RDX, RCX, 0);
            emit64_mov_mem_reg(mod, RAX, 0, RDX);
            emit64_mov_reg_mem(mod, RDX, RCX, 8);
            emit64_mov_mem_reg(mod, RAX, 8, RDX);
            emit64_mov_reg_mem(mod, RDX, RCX, 16);
            emit64_mov_mem_reg(mod, RAX, 16, RDX);
            emit64_mov_reg_imm32(mod, RAX, 0u);
            break;

        case EXPR_VA_ARG: {
            if (gen64_is_aggregate(expr->va_arg_type)) {
                gen64_va_arg_aggregate(mod, expr);
                break;
            }
            int overflow_label = new_label64();
            int load_label = new_label64();
            gen64_expr(mod, expr->va_list_operand);
            emit64_mov_reg_reg(mod, RCX, RAX);
            if (gen64_is_floating(expr->va_arg_type)) {
                emit64_load_typed(mod, RAX, RCX, 4, type_uint);
                emit64_cmp_reg_imm(mod, RAX, 160);
                emit64_jcc_label(mod, CC64_A, overflow_label);
                emit64_mov_reg_mem(mod, RDX, RCX, 16);
                emit64_add_reg_reg(mod, RDX, RAX);
                emit64_add_reg_imm(mod, RAX, 16);
                emit64_store_typed(mod, RCX, 4, RAX, type_uint);
                emit64_mov_xmm_from_memory(
                    mod, 0, RDX, 0, gen64_float_width(expr->va_arg_type));
                emit64_mov_gpr_from_xmm(
                    mod, RAX, 0, gen64_float_width(expr->va_arg_type));
            } else {
                emit64_load_typed(mod, RAX, RCX, 0, type_uint);
                emit64_cmp_reg_imm(mod, RAX, 40);
                emit64_jcc_label(mod, CC64_A, overflow_label);
                emit64_mov_reg_mem(mod, RDX, RCX, 16);
                emit64_add_reg_reg(mod, RDX, RAX);
                emit64_add_reg_imm(mod, RAX, 8);
                emit64_store_typed(mod, RCX, 0, RAX, type_uint);
            }
            emit64_jmp_label(mod, load_label);
            emit64_label(mod, overflow_label);
            emit64_mov_reg_mem(mod, RDX, RCX, 8);
            emit64_lea(mod, RAX, RDX, 8);
            emit64_mov_mem_reg(mod, RCX, 8, RAX);
            emit64_label(mod, load_label);
            emit64_load_typed(mod, RAX, RDX, 0, expr->va_arg_type);
            break;
        }

        case EXPR_INDEX:
            gen64_lvalue(mod, expr);
            if (!expr->type || expr->type->kind != TYPE_ARRAY) {
                emit64_load_typed(mod, RAX, RAX, 0, expr->type);
            }
            break;

        case EXPR_MEMBER:
        case EXPR_PTR_MEMBER: {
            Type* value_type = expr->type;
            if (expr->member_field && expr->member_field->type &&
                expr->member_field->type->is_reference) {
                value_type = expr->member_field->type->base;
            }
            gen64_lvalue(mod, expr);
            if (expr->member_field && expr->member_field->is_bitfield) {
                gen64_bitfield_load(mod, expr->member_field);
            } else if (!value_type || value_type->kind != TYPE_ARRAY) {
                emit64_load_typed(mod, RAX, RAX, 0, value_type);
            }
            break;
        }

        case EXPR_CXX_MEMBER_PTR_DOT:
        case EXPR_CXX_MEMBER_PTR_ARROW:
            gen64_lvalue(mod, expr);
            if (!expr->type || (expr->type->kind != TYPE_ARRAY &&
                                expr->type->kind != TYPE_STRUCT &&
                                expr->type->kind != TYPE_UNION)) {
                emit64_load_typed(mod, RAX, RAX, 0, expr->type);
            }
            break;

        case EXPR_COMPOUND:
            gen64_lvalue(mod, expr);
            if (!expr->type || (expr->type->kind != TYPE_ARRAY &&
                                expr->type->kind != TYPE_STRUCT &&
                                expr->type->kind != TYPE_UNION &&
                                expr->type->kind != TYPE_VECTOR)) {
                emit64_load_typed(mod, RAX, RAX, 0, expr->type);
            }
            break;

        case EXPR_CAST:
            /* Evaluate variably modified bounds in a cast type-name even
             * though the computed extent does not affect the pointer value. */
            if (expr->type && gen64_type_has_vla_any(expr->type)) {
                int slot_index = 0;
                gen64_typeof_runtime_evaluations(mod, expr->type);
                gen64_vla_extents(mod, expr->type, NULL, NULL, NULL,
                                  &slot_index);
            }
            if (type_is_complex(expr->type)) {
                if (expr->call_result_offset >= 0 ||
                    !gen64_complex_store_operand(
                        mod, expr->cast_expr,
                        expr->type->complex_component_type,
                        expr->call_result_offset)) {
                    rcc_error(expr->loc,
                              "complex cast has no valid result storage");
                    break;
                }
                emit64_lea(mod, RAX, RBP, expr->call_result_offset);
            } else if (expr->type && expr->type->is_reference &&
                (expr->cxx_cast_kind == CXX_CAST_NONE ||
                 (expr->cxx_cast_kind == CXX_CAST_STATIC &&
                  expr->type->base &&
                  (expr->type->base->kind == TYPE_STRUCT ||
                   expr->type->base->kind == TYPE_UNION)) ||
                 expr->cxx_cast_kind == CXX_CAST_CONST ||
                 expr->cxx_cast_kind == CXX_CAST_DYNAMIC)) {
                /* Reference expressions carry an address, not the first
                 * aggregate word.  RTTI must inspect the source object's
                 * vptr through that address. */
                gen64_lvalue(mod, expr->cast_expr);
            } else if (gen64_is_floating(expr->type) ||
                gen64_is_floating(expr->cast_expr->type) ||
                type_is_complex(expr->cast_expr->type)) {
                gen64_float_cast(mod, expr);
            } else {
                gen64_expr(mod, expr->cast_expr);
            }
            break;

        case EXPR_SIZEOF: {
            Type* measured_type = type_remove_reference(
                expr->sizeof_type ? expr->sizeof_type
                    : (expr->unary_operand
                        ? expr->unary_operand->type : NULL));
            if (expr->sizeof_type) {
                gen64_typeof_runtime_evaluations(mod, measured_type);
            }
            if (expr->sizeof_type && gen64_type_has_vla(measured_type)) {
                if (measured_type->c_typeof_operand_type &&
                    measured_type->c_typeof_runtime_expression) {
                    gen64_vla_extent_for_expr(
                        mod, measured_type->c_typeof_operand_type,
                        measured_type->c_typeof_runtime_expression);
                } else {
                    gen64_vla_extent(mod, measured_type);
                }
            } else if (expr->unary_operand &&
                       expr->unary_operand->kind == EXPR_IDENT &&
                       expr->unary_operand->ident_decl &&
                       expr->unary_operand->ident_decl->var_is_vla) {
                emit64_mov_reg_mem(
                    mod, RAX, RBP,
                    expr->unary_operand->ident_decl->var_vla_size_offset);
            } else if (expr->unary_operand &&
                       gen64_type_has_vla(measured_type)) {
                gen64_vla_extent_for_expr(mod, measured_type,
                                          expr->unary_operand);
            } else if (expr->sizeof_type) {
                emit64_mov_reg_imm32(mod, RAX, measured_type->size);
            } else if (expr->unary_operand && expr->unary_operand->type) {
                emit64_mov_reg_imm32(mod, RAX, measured_type->size);
            } else {
                emit64_mov_reg_imm32(mod, RAX, 8);  /* 64-bit default */
            }
            break;
        }

        case EXPR_ALIGNOF: {
            Type* measured_type = type_remove_reference(expr->sizeof_type);
            emit64_mov_reg_imm32(
                mod, RAX,
                measured_type ? measured_type->align : 1);
            break;
        }

        case EXPR_COMMA:
            if (expr->cxx_synthesized_defaulted_array_loop) {
                gen64_defaulted_array_assignment_loop(mod, expr);
                break;
            }
            if (type_is_complex(expr->type)) {
                gen64_expr(mod, expr->binary_lhs);
                gen64_expr(mod, expr->binary_rhs);
                break;
            }
            if (gen64_is_aggregate(expr->type)) {
                gen64_lvalue(mod, expr);
                break;
            }
            gen64_expr(mod, expr->binary_lhs);
            gen64_expr(mod, expr->binary_rhs);
            break;

        default:
            rcc_error(expr ? expr->loc : (SourceLoc){"<expr>", 0, 0},
                      "unsupported expression kind in AMD64 code generation");
            return;
    }
}

/* ═══════════════════════════════════════
 * Statement Code Generation (64-bit)
 * ═══════════════════════════════════════ */

static int break_label64 = -1;
static int continue_label64 = -1;

typedef struct SwitchCaseCodegen64 {
    Stmt* statement;
    uint64_t bits;
    int label;
    struct SwitchCaseCodegen64* next;
} SwitchCaseCodegen64;

typedef struct SwitchCodegenContext64 {
    Type* control_type;
    SwitchCaseCodegen64* cases;
    Stmt* default_statement;
    int default_label;
    struct SwitchCodegenContext64* previous;
} SwitchCodegenContext64;

static SwitchCodegenContext64* current_switch_codegen64 = NULL;

typedef struct NamedCodegenLabel64 {
    const char* name;
    int label;
    struct NamedCodegenLabel64* next;
} NamedCodegenLabel64;

static NamedCodegenLabel64* named_codegen_labels64 = NULL;

static int codegen64_named_label(const char* name) {
    NamedCodegenLabel64* item = named_codegen_labels64;
    while (item) {
        if (strcmp(item->name, name) == 0) return item->label;
        item = item->next;
    }
    item = rcc_alloc(sizeof(*item));
    item->name = name;
    item->label = new_label64();
    item->next = named_codegen_labels64;
    named_codegen_labels64 = item;
    return item->label;
}

static void codegen64_release_named_labels(void) {
    while (named_codegen_labels64) {
        NamedCodegenLabel64* next = named_codegen_labels64->next;
        rcc_free(named_codegen_labels64);
        named_codegen_labels64 = next;
    }
}

static void emit64_member_pointer_to_bool(Module* mod, int reg,
                                          const Type* source_type) {
    const Type* source_object = source_type;
    if (source_object && source_object->is_reference) {
        source_object = source_object->base;
    }
    if (!source_object || source_object->kind != TYPE_PTR ||
        !source_object->cxx_is_member_pointer) {
        return;
    }
    if (type_is_cxx_member_function_pointer(source_object)) {
        /* The expression value for the ABI aggregate is its address; the
         * first word is zero exactly for a null member-function pointer. */
        emit64_mov_reg_mem(mod, reg, reg, 0);
        emit64_test_reg_reg(mod, reg, reg);
    } else {
        /* Itanium data-member pointers use -1 as their null value. */
        emit64_compare_constant(mod, reg, -1);
    }
    emit64_setcc(mod, CC64_NE, reg);
    emit64_movzx_r64_r8(mod, reg, reg);
}

static void gen64_normalize_bitint_value(Module* mod, const Type* type) {
    if (!mod || !type || !type->is_bit_precise ||
        type->bit_width == 0u || type->bit_width >= 64u) {
        return;
    }
    emit64_normalize_atomic_value(mod, RAX, type);
}

static void gen64_record_inline_debug_scope_ranges(
    Module* mod, Expr* expression, uint32_t start, uint32_t end,
    bool include_nested_scopes) {
    size_t count;
    if (!mod || !expression) return;
    count = rcc_optimize_inline_debug_scope_count(expression);
    if (count > 1u && !include_nested_scopes) return;
    if (end <= start) return;
    for (size_t index = 0u; index < count; ++index) {
        const Decl* function = NULL;
        const Stmt* scope = NULL;
        if (rcc_optimize_inline_debug_scope(
                expression, index, &function, &scope)) {
            module_add_debug_inline_scope_range(
                mod, function, scope, start, end);
        }
    }
}

static unsigned gen64_fenv_round_encoding(RccFenvRoundMode mode) {
    switch (mode) {
        case RCC_FENV_ROUND_TONEAREST: return 0u;
        case RCC_FENV_ROUND_DOWNWARD: return 1u;
        case RCC_FENV_ROUND_UPWARD: return 2u;
        case RCC_FENV_ROUND_TOWARDZERO: return 3u;
        default: return UINT_MAX;
    }
}

static void gen64_fenv_memory(Module* mod, int opcode, int group,
                              int32_t displacement) {
    emit_byte(mod, (uint8_t)opcode);
    emit64_memory_operand(mod, group, RSP, displacement);
}

/* Keep the 32-byte Windows x64 home area available for generated calls and
 * place the nested FENV_ROUND record above it.  Restoring only MXCSR's RC bits
 * retains exception flags raised by the expression. */
static bool gen64_fenv_round_begin(Module* mod, const Expr* expression) {
    unsigned encoding;
    if (!rcc_fenv_round_expression_sensitive(expression)) {
        return false;
    }
    encoding = gen64_fenv_round_encoding(expression->fenv_round_mode);
    if (encoding > 3u) {
        rcc_error(expression->loc, "unsupported FENV_ROUND mode in code generation");
        return false;
    }
    emit64_sub_reg_imm(mod, RSP, 80);
    emit64_mov_mem_reg(mod, RSP, 48, RAX);
    gen64_fenv_memory(mod, 0xD9, 7, 56); /* FNSTCW original */
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0xB7); /* MOVZX EAX, word [RSP+56] */
    emit64_memory_operand(mod, RAX, RSP, 56);
    emit64_and_reg_imm32(mod, RAX, ~UINT32_C(0x0c00));
    emit64_or_reg_imm32(mod, RAX, (uint32_t)encoding << 10);
    emit_byte(mod, 0x66);
    emit_byte(mod, 0x89); /* MOV word [RSP+58], AX */
    emit64_memory_operand(mod, RAX, RSP, 58);
    gen64_fenv_memory(mod, 0xD9, 5, 58); /* FLDCW work */

    emit_byte(mod, 0x0F);
    emit_byte(mod, 0xAE); /* STMXCSR [RSP+60] */
    emit64_memory_operand(mod, 3, RSP, 60);
    emit64_memory_operand_width(mod, RAX, RSP, 60, 4);
    emit64_and_reg_imm32(mod, RAX, UINT32_C(0x6000));
    emit64_store_memory_operand_width(mod, RAX, RSP, 68, 4);
    emit64_memory_operand_width(mod, RAX, RSP, 60, 4);
    emit64_and_reg_imm32(mod, RAX, ~UINT32_C(0x6000));
    emit64_or_reg_imm32(mod, RAX, (uint32_t)encoding << 13);
    emit64_store_memory_operand_width(mod, RAX, RSP, 64, 4);
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0xAE); /* LDMXCSR [RSP+64] */
    emit64_memory_operand(mod, 2, RSP, 64);
    emit64_mov_reg_mem(mod, RAX, RSP, 48);
    return true;
}

static void gen64_fenv_round_end(Module* mod) {
    emit64_mov_mem_reg(mod, RSP, 48, RAX);
    gen64_fenv_memory(mod, 0xD9, 5, 56); /* FLDCW original */
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0xAE); /* STMXCSR current */
    emit64_memory_operand(mod, 3, RSP, 64);
    emit_byte(mod, 0x81); /* AND dword [RSP+64], ~0x6000 */
    emit64_memory_operand(mod, 4, RSP, 64);
    emit_dword(mod, ~UINT32_C(0x6000));
    emit64_memory_operand_width(mod, RAX, RSP, 68, 4);
    emit_byte(mod, 0x09); /* OR dword [RSP+64], EAX */
    emit64_memory_operand(mod, RAX, RSP, 64);
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0xAE); /* LDMXCSR merged current */
    emit64_memory_operand(mod, 2, RSP, 64);
    emit64_mov_reg_mem(mod, RAX, RSP, 48);
    emit64_add_reg_imm(mod, RSP, 80);
}

static void gen64_convert_to_float_fenv(
    Module* mod, Type* source_type, Type* destination_type,
    const Expr* expression) {
    Expr conversion = {0};
    bool fenv_round_active;
    if (!expression) {
        gen64_convert_to_float(mod, source_type, destination_type);
        return;
    }
    conversion.kind = EXPR_CAST;
    conversion.loc = expression->loc;
    conversion.type = destination_type;
    conversion.cast_type = destination_type;
    conversion.cast_expr = (Expr*)expression;
    conversion.fenv_round_mode = expression->fenv_round_mode;
    if (!rcc_fenv_round_expression_sensitive(&conversion)) {
        gen64_convert_to_float(mod, source_type, destination_type);
        return;
    }
    fenv_round_active = gen64_fenv_round_begin(mod, &conversion);
    gen64_convert_to_float(mod, source_type, destination_type);
    if (fenv_round_active) gen64_fenv_round_end(mod);
}

static void gen64_expr(Module* mod, Expr* expr) {
    const Decl* caller = NULL;
    const Decl* callee = NULL;
    const ExprList* arguments = NULL;
    SourceLoc call_location = {NULL, 0, 0};
    uint32_t start;
    size_t parent_index_plus_one;
    size_t inline_call_index;
    uint32_t end;
    uint32_t scope_start;
    if (!expr) return;
    bool fenv_round_active = gen64_fenv_round_begin(mod, expr);
    scope_start = code_offset(mod);
    if (!g_opts.debug_info ||
        !rcc_optimize_inline_debug_info(expr, &caller, &callee,
                                        &call_location, &arguments)) {
        gen64_expr_impl(mod, expr);
        gen64_normalize_bitint_value(mod, expr->type);
        if (fenv_round_active) gen64_fenv_round_end(mod);
        gen64_record_inline_debug_scope_ranges(
            mod, expr, scope_start, code_offset(mod), false);
        return;
    }
    start = code_offset(mod);
    parent_index_plus_one = mod->debug_inline_active_call_plus_one;
    inline_call_index = module_begin_debug_inline_call(
        mod, caller, callee, arguments, call_location, start,
        parent_index_plus_one);
    if (inline_call_index == SIZE_MAX) {
        rcc_fatal("DWARF inline-call index exceeds addressable range");
    }
    mod->debug_inline_active_call_plus_one = inline_call_index + 1u;
    gen64_expr_impl(mod, expr);
    gen64_normalize_bitint_value(mod, expr->type);
    if (fenv_round_active) gen64_fenv_round_end(mod);
    end = code_offset(mod);
    gen64_record_inline_debug_scope_ranges(
        mod, expr, scope_start, end, false);
    mod->debug_inline_active_call_plus_one = parent_index_plus_one;
    module_end_debug_inline_call(mod, inline_call_index, end);
}

static void gen64_expr_impl(Module* mod, Expr* expr) {
    if (!expr) return;
    if (type_is_cxx_member_function_pointer(expr->type) &&
        (expr->is_cxx_nullptr ||
         (expr->type && expr->type->kind == TYPE_NULLPTR))) {
        if (expr->aggregate_offset >= 0) {
            rcc_error(expr->loc,
                      "null member-function pointer has no automatic result slot");
            return;
        }
        emit64_mov_reg_imm32(mod, RAX, 0u);
        emit64_mov_mem_reg(mod, RBP, expr->aggregate_offset, RAX);
        emit64_mov_mem_reg(mod, RBP, expr->aggregate_offset + 8, RAX);
        emit64_lea(mod, RAX, RBP, expr->aggregate_offset);
        return;
    }
    gen64_expr_raw(mod, expr);
    if (type_is_cxx_member_function_pointer(expr->type) &&
        expr->cxx_member_pointer_adjustment_valid) {
        int null_label = new_label64();
        int done_label = new_label64();
        if (expr->aggregate_offset >= 0) {
            rcc_error(expr->loc,
                      "converted member-function pointer has no automatic result slot");
            return;
        }
        emit64_mov_reg_reg(mod, RCX, RAX);
        emit64_mov_reg_mem(mod, RDX, RCX, 0);
        emit64_mov_reg_mem(mod, R8, RCX, 8);
        emit64_test_reg_reg(mod, RDX, RDX);
        emit64_jcc_label(mod, CC64_E, null_label);
        if (expr->cxx_member_pointer_adjustment != 0) {
            emit64_add_reg_imm(mod, R8,
                               expr->cxx_member_pointer_adjustment);
        }
        emit64_jmp_label(mod, done_label);
        emit64_label(mod, null_label);
        emit64_mov_reg_imm32(mod, R8, 0u);
        emit64_label(mod, done_label);
        emit64_mov_mem_reg(mod, RBP, expr->aggregate_offset, RDX);
        emit64_mov_mem_reg(mod, RBP, expr->aggregate_offset + 8, R8);
        emit64_lea(mod, RAX, RBP, expr->aggregate_offset);
    } else if (expr->cxx_member_pointer_adjustment_valid &&
        expr->type && expr->type->kind == TYPE_PTR &&
        expr->type->cxx_is_member_pointer &&
        !type_is_cxx_member_function_pointer(expr->type)) {
        int done_label = new_label64();
        emit64_compare_constant(mod, RAX, -1);
        emit64_jcc_label(mod, CC64_E, done_label);
        if (expr->cxx_member_pointer_adjustment != 0) {
            emit64_add_reg_imm(mod, RAX,
                               expr->cxx_member_pointer_adjustment);
        }
        emit64_label(mod, done_label);
    }
    if (expr->cxx_virtual_base_adjustment &&
        !expr->cxx_virtual_base_member_access) {
        int end_label;
        if (!expr->cxx_virtual_base_source_class ||
            expr->cxx_virtual_base_pointer_offset < 0 ||
            expr->cxx_virtual_base_index < 0 ||
            expr->cxx_virtual_base_index >=
                expr->cxx_virtual_base_source_class->virtual_base_count) {
            rcc_error(expr->loc,
                      "virtual-base conversion has incomplete vbtable metadata");
            return;
        }
        end_label = new_label64();
        emit64_test_reg_reg(mod, RAX, RAX);
        emit64_jcc_label(mod, CC64_E, end_label);
        emit64_mov_reg_mem(mod, RDX, RAX,
                           expr->cxx_virtual_base_pointer_offset);
        emit64_mov_reg_mem(mod, RCX, RDX,
                           expr->cxx_virtual_base_index * 8);
        emit64_add_reg_reg(mod, RAX, RCX);
        if (expr->cxx_virtual_base_nested_adjustment != 0) {
            emit64_add_reg_imm(mod, RAX,
                               expr->cxx_virtual_base_nested_adjustment);
        }
        emit64_label(mod, end_label);
    } else if (expr->cxx_dynamic_cast_runtime) {
        gen64_cxx_dynamic_cast_runtime(mod, expr);
    } else if (expr->cxx_dynamic_cast_checked) {
        int fail_label;
        int done_label;
        if (!expr->cxx_dynamic_cast_vtable_symbol) {
            rcc_error(expr->loc,
                      "dynamic_cast has no validated vtable identity");
            return;
        }
        fail_label = new_label64();
        done_label = new_label64();
        emit64_test_reg_reg(mod, RAX, RAX);
        emit64_jcc_label(mod, CC64_E, fail_label);
        emit64_push_reg(mod, RAX);
        gen64_symbol_address(mod, expr->cxx_dynamic_cast_vtable_symbol, 0u);
        emit64_mov_reg_reg(mod, RDX, RAX);
        emit64_pop_reg(mod, RAX);
        emit64_mov_reg_mem(mod, RCX, RAX, 0);
        emit64_cmp_reg_reg(mod, RCX, RDX);
        emit64_jcc_label(mod, CC64_NE, fail_label);
        if (expr->cxx_pointer_adjustment_valid &&
            expr->cxx_pointer_adjustment != 0) {
            emit64_add_reg_imm(mod, RAX, expr->cxx_pointer_adjustment);
        }
        emit64_jmp_label(mod, done_label);
        emit64_label(mod, fail_label);
        emit64_xor_reg_reg(mod, RAX, RAX);
        emit64_label(mod, done_label);
    } else if (expr->kind != EXPR_CXX_MEMBER_PTR_DOT &&
        expr->kind != EXPR_CXX_MEMBER_PTR_ARROW &&
        expr->cxx_pointer_adjustment_valid &&
        expr->cxx_pointer_adjustment != 0) {
        if (expr->type && expr->type->kind == TYPE_PTR &&
            !expr->type->is_reference) {
            int end_label = new_label64();
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_jcc_label(mod, CC64_E, end_label);
            emit64_add_reg_imm(mod, RAX, expr->cxx_pointer_adjustment);
            emit64_label(mod, end_label);
        } else {
            emit64_add_reg_imm(mod, RAX, expr->cxx_pointer_adjustment);
        }
    }
    if (expr->kind == EXPR_CAST && expr->type &&
        expr->type->kind == TYPE_BOOL && expr->cast_expr &&
        expr->cast_expr->type &&
        expr->cast_expr->type->kind == TYPE_PTR &&
        expr->cast_expr->type->cxx_is_member_pointer) {
        emit64_member_pointer_to_bool(mod, RAX, expr->cast_expr->type);
    }
    if (type_is_integer(expr->type) || expr->type->kind == TYPE_ENUM) {
        emit64_normalize_atomic_value(mod, RAX, expr->type);
    }
}

typedef struct CleanupCodegen64 {
    Expr* expression;
    CxxCleanupPlan* plan;
    Decl* temporary_owner;
    Decl* guard_abort;
    struct CleanupCodegen64* previous;
    Decl* declaration;
    int exception_frame_offset;
    bool exception_registered;
    bool static_initializer_rollback;
    bool has_conditional_selector_guard;
    int conditional_selector_offset;
    bool conditional_selector_value;
} CleanupCodegen64;

/* Cleanups below this marker belong to the protected try/catch region.  A
 * direct same-function throw can run them before longjmp; calls in such a
 * region are rejected by sema because a callee cannot see this compiler-side
 * cleanup stack. */
static CleanupCodegen64* active_cxx_exception_cleanup_marker64 = NULL;
static bool cxx_exception_cleanup_registration_enabled64 = false;
static int active_cxx_exception_cleanup_frame_offset64 = INT_MAX;

static void gen64_cxx_cleanup_plan(Module* mod, CxxCleanupPlan* plan,
                                   bool unregister, int frame_offset);
static bool gen64_cxx_cleanup_plan_registerable(
    const CxxCleanupPlan* plan);
static void gen64_cxx_exception_register_plan(
    Module* mod, CxxCleanupPlan* plan, int frame_offset);
static void gen64_cxx_exception_unregister_cleanup(
    Module* mod, const CleanupCodegen64* cleanup);
static void gen64_cxx_exception_unregister_plan(
    Module* mod, CxxCleanupPlan* plan, int frame_offset);
static void gen64_transfer_by_value_argument_cleanups64(
    Module* mod, ExprList* arguments);
static void gen64_cxx_guard_exception_unregister(
    Module* mod, const CleanupCodegen64* cleanup);
static void gen64_cxx_exception_call(Module* mod, const char* name);
static void gen64_cxx_exception_cleanups_until_throw(
    Module* mod, CleanupCodegen64* marker);

typedef struct VLAScopeCodegen64 {
    int stack_offset;
    struct VLAScopeCodegen64* previous;
} VLAScopeCodegen64;

static CleanupCodegen64* active_cleanups64 = NULL;
static CleanupCodegen64* break_cleanup_marker64 = NULL;
static CleanupCodegen64* continue_cleanup_marker64 = NULL;
static VLAScopeCodegen64* active_vla_scopes64 = NULL;
static VLAScopeCodegen64* break_vla_marker64 = NULL;
static VLAScopeCodegen64* continue_vla_marker64 = NULL;

static void gen64_call_temporary_cleanup(
    Module* mod, CleanupCodegen64* cleanup) {
    int done_label = -1;
    if (cleanup->guard_abort) {
        if (cleanup->exception_registered) {
            gen64_cxx_guard_exception_unregister(mod, cleanup);
        }
        gen64_decl_storage_address(mod, cleanup->guard_abort);
        emit64_mov_reg_reg(mod, RDI, RAX);
        gen64_cxx_exception_call(mod, "__cxa_guard_abort");
        return;
    }
    if (cleanup->static_initializer_rollback) {
        if (cleanup->exception_registered) {
            gen64_cxx_exception_unregister_plan(
                mod, cleanup->plan, cleanup->exception_frame_offset);
            cleanup->exception_registered = false;
        }
        return;
    }
    if (cleanup->has_conditional_selector_guard) {
        if (cleanup->conditional_selector_offset >= 0) {
            rcc_error((SourceLoc){"<conditional-cleanup>", 0, 0},
                      "conditional receiver cleanup has no selector slot");
            return;
        }
        done_label = new_label64();
        emit64_mov_reg_mem(
            mod, RAX, RBP, cleanup->conditional_selector_offset);
        emit64_cmp_reg_imm(mod, RAX,
                           cleanup->conditional_selector_value ? 1 : 0);
        emit64_jcc_label(mod, CC64_NE, done_label);
    }
    if (cleanup->temporary_owner) {
        if (done_label < 0) done_label = new_label64();
        emit64_mov_reg_mem(mod, RAX, RBP,
                           cleanup->temporary_owner->var_offset);
        emit64_test_reg_reg(mod, RAX, RAX);
        emit64_jcc_label(mod, CC64_E, done_label);
    }
    if (cleanup->plan) {
        gen64_cxx_cleanup_plan(mod, cleanup->plan,
                               cleanup->exception_registered,
                               cleanup->exception_frame_offset);
    } else {
        if (cleanup->exception_registered) {
            gen64_cxx_exception_unregister_cleanup(mod, cleanup);
        }
        gen64_expr(mod, cleanup->expression);
    }
    if (cleanup->temporary_owner) {
        emit64_mov_reg_imm64(mod, RAX, 0u);
        emit64_mov_mem_reg(mod, RBP,
                           cleanup->temporary_owner->var_offset, RAX);
    }
    if (done_label >= 0) emit64_label(mod, done_label);
}

static void gen64_clear_call_temporary_owners(Module* mod) {
    for (ExprList* argument = codegen_call_temporary_owners(); argument;
         argument = argument->cxx_temporary_next) {
        if (!argument->cxx_temporary_owner) continue;
        emit64_mov_reg_imm64(mod, RAX, 0u);
        emit64_mov_mem_reg(mod, RBP,
                           argument->cxx_temporary_owner->var_offset, RAX);
    }
}

static void gen64_cleanups_until(Module* mod, CleanupCodegen64* marker) {
    for (CleanupCodegen64* item = active_cleanups64;
         item && item != marker; item = item->previous) {
        gen64_call_temporary_cleanup(mod, item);
    }
}

static bool gen64_cleanup_count(Module* mod, unsigned count) {
    CleanupCodegen64* item = active_cleanups64;
    while (item && count > 0u) {
        gen64_call_temporary_cleanup(mod, item);
        item = item->previous;
        --count;
    }
    return count == 0u;
}

static void discard64_cleanups_until(CleanupCodegen64* marker) {
    while (active_cleanups64 && active_cleanups64 != marker) {
        CleanupCodegen64* previous = active_cleanups64->previous;
        rcc_free(active_cleanups64);
        active_cleanups64 = previous;
    }
}

static void gen64_vla_scopes_until(Module* mod,
                                   VLAScopeCodegen64* marker) {
    for (VLAScopeCodegen64* item = active_vla_scopes64;
         item && item != marker; item = item->previous) {
        emit64_mov_reg_mem(mod, RSP, RBP, item->stack_offset);
    }
}

static bool gen64_vla_count(Module* mod, unsigned count) {
    VLAScopeCodegen64* item = active_vla_scopes64;
    while (item && count > 0u) {
        emit64_mov_reg_mem(mod, RSP, RBP, item->stack_offset);
        item = item->previous;
        --count;
    }
    return count == 0u;
}

static void discard64_vla_scopes_until(VLAScopeCodegen64* marker) {
    while (active_vla_scopes64 && active_vla_scopes64 != marker) {
        VLAScopeCodegen64* previous = active_vla_scopes64->previous;
        rcc_free(active_vla_scopes64);
        active_vla_scopes64 = previous;
    }
}

static void record64_vla_scope(Decl* declaration) {
    VLAScopeCodegen64* scope = rcc_alloc(sizeof(*scope));
    scope->stack_offset = declaration->var_vla_scope_offset;
    scope->previous = active_vla_scopes64;
    active_vla_scopes64 = scope;
}

static void gen64_scoped_stmt(Module* mod, Stmt* statement) {
    CleanupCodegen64* marker = active_cleanups64;
    gen64_stmt(mod, statement);
    gen64_cleanups_until(mod, marker);
    discard64_cleanups_until(marker);
}

static void gen64_cxx_exception_frame_address(Module* mod, int offset) {
    emit64_lea(mod, RDI, RBP, offset);
}

static void gen64_cxx_exception_call(Module* mod, const char* name) {
    uint32_t call_offset;
    emit_byte(mod, 0xE8);
    call_offset = code_offset(mod);
    emit_dword(mod, 0u);
    add_func_call_ref64(name, call_offset);
}

static void gen64_cxx_guard_exception_register(
    Module* mod, CleanupCodegen64* cleanup) {
    if (!mod || !cleanup || !cleanup->guard_abort) {
        return;
    }
    gen64_symbol_address(mod, "__cxa_guard_abort", 0u);
    emit64_mov_reg_reg(mod, RDI, RAX); /* cleanup callback */
    gen64_decl_storage_address(mod, cleanup->guard_abort);
    emit64_mov_reg_reg(mod, RSI, RAX); /* guard object */
    gen64_cxx_exception_call(
        mod, "rin_cpp_exception_register_current_cleanup");
    cleanup->exception_registered = true;
}

static void gen64_cxx_guard_exception_unregister(
    Module* mod, const CleanupCodegen64* cleanup) {
    if (!mod || !cleanup || !cleanup->guard_abort) {
        return;
    }
    gen64_symbol_address(mod, "__cxa_guard_abort", 0u);
    emit64_mov_reg_reg(mod, RDI, RAX); /* cleanup callback */
    gen64_decl_storage_address(mod, cleanup->guard_abort);
    emit64_mov_reg_reg(mod, RSI, RAX); /* guard object */
    gen64_cxx_exception_call(
        mod, "rin_cpp_exception_unregister_current_cleanup");
}

static Decl* gen64_cxx_cleanup_destructor(
    const CleanupCodegen64* cleanup) {
    Expr* expression = cleanup ? cleanup->expression : NULL;
    Expr* function = expression && expression->kind == EXPR_CALL
        ? expression->call_func : NULL;
    Decl* declaration = function && function->kind == EXPR_IDENT
        ? function->ident_decl : NULL;
    return declaration && declaration->func_is_cxx_destructor
        ? declaration : NULL;
}

static void gen64_cxx_exception_unregister_cleanup(
    Module* mod, const CleanupCodegen64* cleanup) {
    Decl* destructor = gen64_cxx_cleanup_destructor(cleanup);
    ExprList* arguments = cleanup && cleanup->expression
        ? cleanup->expression->call_args : NULL;
    Expr* address = arguments ? arguments->expr : NULL;
    if (!destructor || !address || address->kind != EXPR_ADDR ||
        !address->unary_operand) {
        rcc_error(cleanup && cleanup->expression
                      ? cleanup->expression->loc
                      : (SourceLoc){"<exception-cleanup>", 0, 0},
                  "registered C++ exception cleanup metadata is incomplete");
        return;
    }
    if (cleanup->exception_frame_offset == INT_MAX) {
        gen64_symbol_address(mod, decl_link_name(destructor), 0u);
        emit64_mov_reg_reg(mod, RDI, RAX); /* destructor */
        gen64_lvalue(mod, address->unary_operand);
        emit64_mov_reg_reg(mod, RSI, RAX); /* object */
        gen64_cxx_exception_call(
            mod, "rin_cpp_exception_unregister_current_cleanup");
        return;
    }
    gen64_lvalue(mod, address->unary_operand);
    emit64_mov_reg_reg(mod, RDX, RAX); /* object */
    gen64_symbol_address(mod, decl_link_name(destructor), 0u);
    emit64_mov_reg_reg(mod, RSI, RAX); /* destructor */
    gen64_cxx_exception_frame_address(
        mod, cleanup->exception_frame_offset);
    gen64_cxx_exception_call(mod, "rin_cpp_exception_unregister_cleanup");
}

static void gen64_cxx_exception_register_cleanup(
    Module* mod, CleanupCodegen64* cleanup) {
    Decl* destructor = gen64_cxx_cleanup_destructor(cleanup);
    ExprList* arguments = cleanup && cleanup->expression
        ? cleanup->expression->call_args : NULL;
    Expr* address = arguments ? arguments->expr : NULL;
    if (!destructor || !address || address->kind != EXPR_ADDR ||
        !address->unary_operand) {
        /* Scope-cleanup wrapper expressions stay on the compiler-side stack;
         * sema rejects calls across them, so they retain the existing inline
         * same-function lowering. */
        return;
    }
    if (cleanup->exception_frame_offset == INT_MAX) {
        gen64_lvalue(mod, address->unary_operand);
        emit64_mov_reg_reg(mod, RSI, RAX); /* object */
        gen64_symbol_address(mod, decl_link_name(destructor), 0u);
        emit64_mov_reg_reg(mod, RDI, RAX); /* destructor */
        gen64_cxx_exception_call(
            mod, "rin_cpp_exception_register_current_cleanup");
        cleanup->exception_registered = true;
        return;
    }
    gen64_lvalue(mod, address->unary_operand);
    emit64_mov_reg_reg(mod, RDX, RAX); /* object */
    gen64_symbol_address(mod, decl_link_name(destructor), 0u);
    emit64_mov_reg_reg(mod, RSI, RAX); /* destructor */
    gen64_cxx_exception_frame_address(
        mod, cleanup->exception_frame_offset);
    gen64_cxx_exception_call(mod, "rin_cpp_exception_register_cleanup");
    cleanup->exception_registered = true;
}

static bool gen64_cxx_cleanup_plan_registerable(
    const CxxCleanupPlan* plan) {
    for (; plan; plan = plan->next) {
        if (plan->kind == CXX_CLEANUP_ARRAY_LOOP) {
            if (!gen64_cxx_cleanup_plan_registerable(plan->body)) {
                return false;
            }
        } else if (plan->kind == CXX_CLEANUP_CONDITIONAL) {
            if (!plan->expression ||
                !gen64_cxx_cleanup_plan_registerable(plan->body) ||
                !gen64_cxx_cleanup_plan_registerable(
                    plan->alternate_body)) {
                return false;
            }
        } else {
            Expr* function = plan->expression &&
                    plan->expression->kind == EXPR_CALL
                ? plan->expression->call_func : NULL;
            ExprList* arguments = plan->expression
                ? plan->expression->call_args : NULL;
            Expr* address = arguments ? arguments->expr : NULL;
            Decl* destructor = function && function->kind == EXPR_IDENT
                ? function->ident_decl : NULL;
            if (!destructor || !destructor->func_is_cxx_destructor ||
                !address || address->kind != EXPR_ADDR ||
                !address->unary_operand) {
                return false;
            }
        }
    }
    return true;
}

static void gen64_cxx_cleanup_plan_execute_reverse(
    Module* mod, CxxCleanupPlan* plan, bool unregister, int frame_offset) {
    size_t count = 0u;
    size_t index = 0u;
    CxxCleanupPlan** items;
    for (CxxCleanupPlan* item = plan; item; item = item->next) ++count;
    if (!count) return;
    if (count > SIZE_MAX / sizeof(*items)) {
        rcc_fatal("C++ cleanup plan is too large");
    }
    items = rcc_alloc(count * sizeof(*items));
    for (CxxCleanupPlan* item = plan; item; item = item->next) {
        items[index++] = item;
    }
    while (index > 0u) {
        CxxCleanupPlan* item = items[--index];
        if (item->kind == CXX_CLEANUP_ARRAY_LOOP) {
            int loop;
            int done;
            if (!item->index_decl || item->index_decl->var_offset >= 0 ||
                item->element_count < 0) {
                rcc_error(item->expression ? item->expression->loc
                                           : (SourceLoc){"<array-cleanup>", 0, 0},
                          "automatic array cleanup loop has no frame index");
                return;
            }
            if (item->element_count == 0) continue;
            loop = new_label64();
            done = new_label64();
            emit64_mov_reg_imm64(mod, RAX,
                                 (uint64_t)item->element_count);
            emit64_mov_mem_reg(mod, RBP, item->index_decl->var_offset, RAX);
            emit64_label(mod, loop);
            emit64_mov_reg_mem(mod, RAX, RBP,
                               item->index_decl->var_offset);
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_jcc_label(mod, CC64_E, done);
            emit64_sub_reg_imm(mod, RAX, 1);
            emit64_mov_mem_reg(mod, RBP, item->index_decl->var_offset, RAX);
            gen64_cxx_cleanup_plan_execute_reverse(
                mod, item->body, unregister, frame_offset);
            emit64_jmp_label(mod, loop);
            emit64_label(mod, done);
        } else if (item->kind == CXX_CLEANUP_CONDITIONAL) {
            int then_label = new_label64();
            int done_label = new_label64();
            if (!item->expression) {
                rcc_error((SourceLoc){"<conditional-cleanup>", 0, 0},
                          "conditional C++ cleanup has no selector");
                continue;
            }
            gen64_expr(mod, item->expression);
            gen64_truth_value(mod, item->expression->type);
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_jcc_label(mod, CC64_E, then_label);
            gen64_cxx_cleanup_plan_execute_reverse(
                mod, item->body, unregister, frame_offset);
            emit64_jmp_label(mod, done_label);
            emit64_label(mod, then_label);
            gen64_cxx_cleanup_plan_execute_reverse(
                mod, item->alternate_body, unregister, frame_offset);
            emit64_label(mod, done_label);
        } else {
            if (unregister) {
                CleanupCodegen64 cleanup = {0};
                cleanup.expression = item->expression;
                cleanup.exception_frame_offset = frame_offset;
                gen64_cxx_exception_unregister_cleanup(mod, &cleanup);
            }
            gen64_expr(mod, item->expression);
        }
    }
    rcc_free(items);
}

static void gen64_cxx_cleanup_plan(Module* mod, CxxCleanupPlan* plan,
                                   bool unregister, int frame_offset) {
    gen64_cxx_cleanup_plan_execute_reverse(
        mod, plan, unregister, frame_offset);
}

static void gen64_cxx_exception_register_plan_forward(
    Module* mod, CxxCleanupPlan* plan, int frame_offset) {
    for (; plan; plan = plan->next) {
        if (plan->kind == CXX_CLEANUP_ARRAY_LOOP) {
            int loop;
            int done;
            if (!plan->index_decl || plan->index_decl->var_offset >= 0 ||
                plan->element_count < 0) {
                rcc_error(plan->expression ? plan->expression->loc
                                           : (SourceLoc){"<array-cleanup>", 0, 0},
                          "automatic array cleanup loop has no frame index");
                return;
            }
            loop = new_label64();
            done = new_label64();
            emit64_mov_reg_imm64(mod, RAX, 0u);
            emit64_mov_mem_reg(mod, RBP, plan->index_decl->var_offset, RAX);
            emit64_label(mod, loop);
            emit64_mov_reg_mem(mod, RAX, RBP,
                               plan->index_decl->var_offset);
            emit64_cmp_reg_imm(mod, RAX, plan->element_count);
            emit64_jcc_label(mod, CC64_AE, done);
            gen64_cxx_exception_register_plan_forward(
                mod, plan->body, frame_offset);
            emit64_mov_reg_mem(mod, RAX, RBP,
                               plan->index_decl->var_offset);
            emit64_add_reg_imm(mod, RAX, 1);
            emit64_mov_mem_reg(mod, RBP, plan->index_decl->var_offset, RAX);
            emit64_jmp_label(mod, loop);
            emit64_label(mod, done);
        } else if (plan->kind == CXX_CLEANUP_CONDITIONAL) {
            int then_label = new_label64();
            int done_label = new_label64();
            if (!plan->expression) {
                rcc_error((SourceLoc){"<conditional-cleanup>", 0, 0},
                          "conditional C++ cleanup has no selector");
                continue;
            }
            gen64_expr(mod, plan->expression);
            gen64_truth_value(mod, plan->expression->type);
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_jcc_label(mod, CC64_E, then_label);
            gen64_cxx_exception_register_plan_forward(
                mod, plan->body, frame_offset);
            emit64_jmp_label(mod, done_label);
            emit64_label(mod, then_label);
            gen64_cxx_exception_register_plan_forward(
                mod, plan->alternate_body, frame_offset);
            emit64_label(mod, done_label);
        } else {
            CleanupCodegen64 cleanup = {0};
            cleanup.expression = plan->expression;
            cleanup.exception_frame_offset = frame_offset;
            gen64_cxx_exception_register_cleanup(mod, &cleanup);
        }
    }
}

static void gen64_cxx_exception_register_plan(
    Module* mod, CxxCleanupPlan* plan, int frame_offset) {
    gen64_cxx_exception_register_plan_forward(mod, plan, frame_offset);
}

static bool gen64_register_static_reference_temporary_cleanup(
    Module* mod, ExprList* item) {
    CleanupCodegen64* cleanup;
    if (!mod || !item || !item->cxx_temporary_cleanups) return true;
    if (!gen64_cxx_cleanup_plan_registerable(
            item->cxx_temporary_cleanups)) {
        rcc_error(item->expr ? item->expr->loc
                             : (SourceLoc){"<static-reference-temp>", 0, 0},
                  "static aggregate reference temporary has incomplete exception cleanup metadata");
        return false;
    }
    cleanup = rcc_alloc(sizeof(*cleanup));
    memset(cleanup, 0, sizeof(*cleanup));
    cleanup->plan = item->cxx_temporary_cleanups;
    cleanup->previous = active_cleanups64;
    cleanup->exception_frame_offset =
        active_cxx_exception_cleanup_frame_offset64;
    cleanup->static_initializer_rollback = true;
    active_cleanups64 = cleanup;
    gen64_cxx_exception_register_plan(
        mod, cleanup->plan, cleanup->exception_frame_offset);
    cleanup->exception_registered = true;
    return true;
}

static void gen64_cxx_exception_unregister_plan_forward(
    Module* mod, CxxCleanupPlan* plan, int frame_offset) {
    for (; plan; plan = plan->next) {
        if (plan->kind == CXX_CLEANUP_ARRAY_LOOP) {
            int loop;
            int done;
            if (!plan->index_decl || plan->index_decl->var_offset >= 0 ||
                plan->element_count < 0) {
                rcc_error(plan->expression ? plan->expression->loc
                                           : (SourceLoc){"<array-cleanup>", 0, 0},
                          "automatic array cleanup loop has no frame index");
                return;
            }
            if (plan->element_count == 0) continue;
            loop = new_label64();
            done = new_label64();
            emit64_mov_reg_imm64(mod, RAX, 0u);
            emit64_mov_mem_reg(mod, RBP, plan->index_decl->var_offset, RAX);
            emit64_label(mod, loop);
            emit64_mov_reg_mem(mod, RAX, RBP,
                               plan->index_decl->var_offset);
            emit64_cmp_reg_imm(mod, RAX, plan->element_count);
            emit64_jcc_label(mod, CC64_AE, done);
            gen64_cxx_exception_unregister_plan_forward(
                mod, plan->body, frame_offset);
            emit64_mov_reg_mem(mod, RAX, RBP,
                               plan->index_decl->var_offset);
            emit64_add_reg_imm(mod, RAX, 1);
            emit64_mov_mem_reg(mod, RBP, plan->index_decl->var_offset, RAX);
            emit64_jmp_label(mod, loop);
            emit64_label(mod, done);
        } else if (plan->kind == CXX_CLEANUP_CONDITIONAL) {
            int then_label = new_label64();
            int done_label = new_label64();
            if (!plan->expression) {
                rcc_error((SourceLoc){"<conditional-cleanup>", 0, 0},
                          "conditional C++ cleanup has no selector");
                return;
            }
            gen64_expr(mod, plan->expression);
            gen64_truth_value(mod, plan->expression->type);
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_jcc_label(mod, CC64_E, then_label);
            gen64_cxx_exception_unregister_plan_forward(
                mod, plan->body, frame_offset);
            emit64_jmp_label(mod, done_label);
            emit64_label(mod, then_label);
            gen64_cxx_exception_unregister_plan_forward(
                mod, plan->alternate_body, frame_offset);
            emit64_label(mod, done_label);
        } else {
            CleanupCodegen64 cleanup = {0};
            cleanup.expression = plan->expression;
            cleanup.exception_frame_offset = frame_offset;
            gen64_cxx_exception_unregister_cleanup(mod, &cleanup);
        }
    }
}

static void gen64_cxx_exception_unregister_plan(
    Module* mod, CxxCleanupPlan* plan, int frame_offset) {
    gen64_cxx_exception_unregister_plan_forward(mod, plan, frame_offset);
}

static void gen64_push_call_temporary_cleanup(
    Module* mod, Decl* temporary_owner, CxxCleanupPlan* plan) {
    CleanupCodegen64* cleanup;
    if (!mod || !plan) return;
    cleanup = rcc_alloc(sizeof(*cleanup));
    memset(cleanup, 0, sizeof(*cleanup));
    cleanup->plan = plan;
    cleanup->temporary_owner = temporary_owner;
    cleanup->previous = active_cleanups64;
    cleanup->exception_frame_offset =
        active_cxx_exception_cleanup_frame_offset64;
    active_cleanups64 = cleanup;
    if (cxx_exception_cleanup_registration_enabled64 &&
        active_cxx_exception_cleanup_frame_offset64 != INT_MAX &&
        gen64_cxx_cleanup_plan_registerable(cleanup->plan)) {
        gen64_cxx_exception_register_plan(
            mod, cleanup->plan, active_cxx_exception_cleanup_frame_offset64);
        cleanup->exception_registered = true;
    }
}

static void gen64_push_conditional_field_receiver_cleanup(
    Module* mod, Expr* expression, int selector_offset,
    bool selector_value, bool exception_registered) {
    CleanupCodegen64* cleanup;
    if (!mod || !expression || !expression->cxx_temporary_cleanups ||
        selector_offset >= 0) {
        if (expression) {
            rcc_error(expression->loc,
                      "conditional field receiver cleanup has no selector slot");
        }
        return;
    }
    if (!exception_registered && cxx_exception_cleanup_registration_enabled64 &&
        active_cxx_exception_cleanup_frame_offset64 != INT_MAX &&
        gen64_cxx_cleanup_plan_registerable(
            expression->cxx_temporary_cleanups)) {
        int skip_label = new_label64();
        emit64_push_reg(mod, RAX);
        emit64_mov_reg_mem(mod, RAX, RBP, selector_offset);
        emit64_cmp_reg_imm(mod, RAX, selector_value ? 1 : 0);
        emit64_jcc_label(mod, CC64_NE, skip_label);
        gen64_cxx_exception_register_plan(
            mod, expression->cxx_temporary_cleanups,
            active_cxx_exception_cleanup_frame_offset64);
        emit64_label(mod, skip_label);
        emit64_pop_reg(mod, RAX);
        exception_registered = true;
    }
    cleanup = rcc_alloc(sizeof(*cleanup));
    memset(cleanup, 0, sizeof(*cleanup));
    cleanup->plan = expression->cxx_temporary_cleanups;
    cleanup->previous = active_cleanups64;
    cleanup->exception_frame_offset =
        active_cxx_exception_cleanup_frame_offset64;
    cleanup->exception_registered = exception_registered;
    cleanup->has_conditional_selector_guard = true;
    cleanup->conditional_selector_offset = selector_offset;
    cleanup->conditional_selector_value = selector_value;
    active_cleanups64 = cleanup;
}

static void gen64_register_conditional_field_receiver_exception_cleanup(
    Module* mod, Expr* expression, bool* exception_registered) {
    if (!mod || !expression || !expression->cxx_temporary_cleanups ||
        !exception_registered || *exception_registered ||
        !cxx_exception_cleanup_registration_enabled64 ||
        active_cxx_exception_cleanup_frame_offset64 == INT_MAX ||
        !gen64_cxx_cleanup_plan_registerable(
            expression->cxx_temporary_cleanups)) {
        return;
    }
    emit64_push_reg(mod, RAX);
    gen64_cxx_exception_register_plan(
        mod, expression->cxx_temporary_cleanups,
        active_cxx_exception_cleanup_frame_offset64);
    emit64_pop_reg(mod, RAX);
    *exception_registered = true;
}

static void gen64_transfer_by_value_argument_cleanups64(
    Module* mod, ExprList* arguments) {
    for (ExprList* argument = arguments; argument;
         argument = argument->next) {
        CleanupCodegen64* cleanup;
        if (!argument->cxx_temporary_is_parameter_object ||
            !argument->cxx_temporary_owner) {
            continue;
        }
        for (cleanup = active_cleanups64; cleanup;
             cleanup = cleanup->previous) {
            if (cleanup->temporary_owner !=
                    argument->cxx_temporary_owner ||
                cleanup->plan != argument->cxx_temporary_cleanups) {
                continue;
            }
            if (cleanup->exception_registered) {
                gen64_cxx_exception_unregister_plan(
                    mod, cleanup->plan,
                    cleanup->exception_frame_offset);
                cleanup->exception_registered = false;
            }
            break;
        }
        emit64_mov_reg_imm64(mod, RAX, 0u);
        emit64_mov_mem_reg(mod, RBP,
                           argument->cxx_temporary_owner->var_offset, RAX);
    }
}

static void gen64_push_explicit_destructor_cleanup(
    Module* mod, Decl* temporary_owner, CxxCleanupPlan* plan) {
    CleanupCodegen64* cleanup;
    gen64_push_call_temporary_cleanup(mod, temporary_owner, plan);
    cleanup = active_cleanups64;
    if (!cleanup || cleanup->plan != plan || cleanup->exception_registered ||
        !gen64_cxx_cleanup_plan_registerable(plan)) {
        return;
    }
    /* The explicit destructor may be in a callee while the active handler
     * belongs to its caller.  Register against the runtime's current frame,
     * not only a try-frame known in this function at code-generation time. */
    cleanup->exception_frame_offset = INT_MAX;
    gen64_cxx_exception_register_plan(mod, plan, INT_MAX);
    cleanup->exception_registered = true;
}

static void gen64_cxx_exception_cleanups_until_throw(
    Module* mod, CleanupCodegen64* marker) {
    for (CleanupCodegen64* item = active_cleanups64;
         item && item != marker; item = item->previous) {
        /* Registered destructor callbacks are consumed by the runtime before
         * its longjmp.  Compiler-only wrapper cleanups remain inline. */
        if (!item->exception_registered) {
            gen64_call_temporary_cleanup(mod, item);
        }
    }
}

static void gen64_cxx_exception_unwind_cleanup(Module* mod) {
    gen64_cxx_exception_cleanups_until_throw(
        mod, active_cxx_exception_cleanup_marker64);
}

static void gen64_cxx_typeid(Module* mod, Expr* expr) {
    int bad_typeid_label;
    int done_label;
    if (!mod || !expr || !expr->cxx_typeid_dynamic ||
        !expr->cxx_typeid_operand) {
        rcc_error(expr ? expr->loc : (SourceLoc){"<typeid>", 0, 0},
                  "typeid has no validated dynamic operand");
        return;
    }
    bad_typeid_label = new_label64();
    done_label = new_label64();
    gen64_lvalue(mod, expr->cxx_typeid_operand);
    emit64_test_reg_reg(mod, RAX, RAX);
    emit64_jcc_label(mod, CC64_E, bad_typeid_label);
    emit64_mov_reg_mem(mod, RAX, RAX, 0);  /* source subobject vptr */
    emit64_mov_reg_mem(mod, RAX, RAX, -8); /* vptr[-1] metadata */
    emit64_mov_reg_mem(mod, RAX, RAX, 0);  /* most-derived typeinfo */
    emit64_jmp_label(mod, done_label);
    emit64_label(mod, bad_typeid_label);
    gen64_cxx_exception_unwind_cleanup(mod);
    emit64_mov_reg_imm64(mod, RDI, 0u);
    emit64_mov_reg_imm64(mod, RSI, RCC_CXX_BAD_TYPEID_TYPE_TAG);
    gen64_cxx_exception_call(mod, "rin_cpp_exception_throw");
    emit64_label(mod, done_label);
}

/* Share the complete-object RTTI lowering between value and lvalue
 * expressions.  A failed reference cast must enter the real exception ABI;
 * returning a null address would manufacture an invalid C++ reference. */
static void gen64_cxx_dynamic_cast_runtime(Module* mod, Expr* expr) {
    int null_label = new_label64();
    int not_found_label = new_label64();
    int found_label = new_label64();
    int bad_cast_label = new_label64();
    int done_label = new_label64();
    bool reference_result = expr && expr->type && expr->type->is_reference;
    if (!expr || !expr->cxx_dynamic_cast_typeinfo_symbol) {
        rcc_error(expr ? expr->loc : (SourceLoc){"<dynamic-cast>", 0, 0},
                  "dynamic_cast has no validated target typeinfo");
        return;
    }

    emit64_test_reg_reg(mod, RAX, RAX);
    emit64_jcc_label(mod, CC64_E,
                     reference_result ? bad_cast_label : null_label);
    emit64_mov_reg_mem(mod, RCX, RAX, 0); /* source subobject vptr */
    emit64_mov_reg_mem(mod, RDX, RCX, -8); /* vptr[-1] RTTI metadata */
    emit64_mov_reg_mem(mod, RCX, RDX, 8); /* source offset */
    emit64_sub_reg_reg(mod, RAX, RCX);   /* complete object address */
    emit64_push_reg(mod, RAX);
    emit64_mov_reg_mem(mod, RCX, RDX, 16); /* target-entry count */
    emit64_push_reg(mod, RCX);
    emit64_add_reg_imm(mod, RDX, 24);     /* first type/offset pair */
    emit64_push_reg(mod, RDX);            /* preserve table across lookup */
    gen64_symbol_address(mod, expr->cxx_dynamic_cast_typeinfo_symbol, 0u);
    emit64_mov_reg_reg(mod, RCX, RAX);    /* target typeinfo identity */
    emit64_pop_reg(mod, RDX);
    emit64_mov_reg_mem(mod, RAX, RSP, 0);
    emit64_test_reg_reg(mod, RAX, RAX);
    emit64_jcc_label(mod, CC64_E, not_found_label);

    {
        int loop_label = new_label64();
        emit64_label(mod, loop_label);
        emit64_mov_reg_mem(mod, RAX, RDX, 0);
        emit64_cmp_reg_reg(mod, RAX, RCX);
        emit64_jcc_label(mod, CC64_E, found_label);
        emit64_add_reg_imm(mod, RDX, 16);
        emit64_mov_reg_mem(mod, RAX, RSP, 0);
        emit64_sub_reg_imm(mod, RAX, 1);
        emit64_mov_mem_reg(mod, RSP, 0, RAX);
        emit64_test_reg_reg(mod, RAX, RAX);
        emit64_jcc_label(mod, CC64_NE, loop_label);
    }
    emit64_jmp_label(mod, not_found_label);

    emit64_label(mod, found_label);
    emit64_mov_reg_mem(mod, RAX, RDX, 8); /* target offset */
    emit64_mov_reg_mem(mod, RCX, RSP, 8); /* complete object */
    emit64_add_reg_reg(mod, RAX, RCX);
    emit64_add_reg_imm(mod, RSP, 16);
    emit64_jmp_label(mod, done_label);

    emit64_label(mod, not_found_label);
    emit64_add_reg_imm(mod, RSP, 16);
    if (reference_result) {
        emit64_jmp_label(mod, bad_cast_label);
    } else {
        emit64_xor_reg_reg(mod, RAX, RAX);
        emit64_jmp_label(mod, done_label);
    }

    emit64_label(mod, null_label);
    emit64_xor_reg_reg(mod, RAX, RAX);
    emit64_jmp_label(mod, done_label);

    emit64_label(mod, bad_cast_label);
    gen64_cxx_exception_unwind_cleanup(mod);
    emit64_mov_reg_imm64(mod, RDI, 0u); /* no object payload for bad_cast */
    emit64_mov_reg_imm64(mod, RSI, RCC_CXX_BAD_CAST_TYPE_TAG);
    gen64_cxx_exception_call(mod, "rin_cpp_exception_throw");
    emit64_label(mod, done_label);
}

static void gen64_cxx_exception_release_frame(Module* mod, int offset) {
    if (offset == INT_MAX) return;
    gen64_cxx_exception_frame_address(mod, offset);
    gen64_cxx_exception_call(mod, "rin_cpp_exception_release_frame");
}

static uint64_t gen64_cxx_exception_type_tag(const Type* type) {
    return rcc_cxx_exception_type_tag(type);
}

static Decl* gen64_cxx_exception_object_destructor(Type* type) {
    CxxClass* cls = type ? type->cxx_class : NULL;
    Decl* destructor = cls && cls->destructor_method
        ? cls->destructor_method->decl : NULL;
    if (!destructor || !destructor->func_body || !destructor->link_name ||
        !destructor->func_this_param) {
        return NULL;
    }
    return destructor;
}

static void gen64_cxx_exception_payload_address(
    Module* mod, Stmt* stmt, CxxCatch* handler) {
    int payload_ready;

    gen64_cxx_exception_frame_address(mod, stmt->try_frame_offset);
    emit64_mov_reg_mem(mod, RAX, RDI, 72);
    if (!handler->compatible_tag_count) return;
    payload_ready = new_label64();
    gen64_cxx_exception_frame_address(mod, stmt->try_frame_offset);
    emit64_mov_reg_mem(mod, RCX, RDI, 80);
    for (size_t index = 0u; index < handler->compatible_tag_count; ++index) {
        int next_tag = new_label64();
        emit64_mov_reg_imm64(
            mod, RDX, handler->compatible_tags[index]);
        emit64_cmp_reg_reg(mod, RCX, RDX);
        emit64_jcc_label(mod, CC64_NE, next_tag);
        if (handler->compatible_tag_offsets &&
            handler->compatible_tag_offsets[index] != 0) {
            emit64_add_reg_imm(mod, RAX,
                               handler->compatible_tag_offsets[index]);
        }
        emit64_jmp_label(mod, payload_ready);
        emit64_label(mod, next_tag);
    }
    emit64_label(mod, payload_ready);
}

static void gen64_cxx_throw(Module* mod, Stmt* stmt) {
    Type* type;
    if (!stmt) rcc_fatal("validated C++ throw is missing");
    if (!stmt->throw_expr) {
        gen64_cxx_exception_unwind_cleanup(mod);
        if (active_cxx_exception_frame_offset64 != INT_MAX) {
            gen64_cxx_exception_frame_address(
                mod, active_cxx_exception_frame_offset64);
            gen64_cxx_exception_call(mod, "rin_cpp_exception_rethrow_frame");
        } else {
            gen64_cxx_exception_call(mod, "rin_cpp_exception_rethrow");
        }
        return;
    }
    type = stmt->throw_expr->type;
    if (type && (type->kind == TYPE_STRUCT || type->kind == TYPE_UNION)) {
        Decl* destructor = gen64_cxx_exception_object_destructor(type);
        gen64_lvalue(mod, stmt->throw_expr);
        emit64_push_reg(mod, RAX); /* preserve source across cleanup/release */
        gen64_cxx_exception_unwind_cleanup(mod);
        gen64_cxx_exception_release_frame(
            mod, active_cxx_exception_frame_offset64);
        emit64_pop_reg(mod, RDI); /* source object */
        emit64_mov_reg_imm64(mod, RSI, (uint64_t)type->size);
        emit64_mov_reg_imm64(mod, RDX, gen64_cxx_exception_type_tag(type));
        if (destructor) {
            gen64_symbol_address(mod, decl_link_name(destructor), 0u);
            emit64_mov_reg_reg(mod, RCX, RAX); /* payload destructor */
        }
        gen64_cxx_exception_call(
            mod, destructor ? "rin_cpp_exception_throw_object_with_cleanup"
                            : "rin_cpp_exception_throw_object");
    } else {
        gen64_expr(mod, stmt->throw_expr);
        emit64_push_reg(mod, RAX); /* preserve value across cleanup/release */
        gen64_cxx_exception_unwind_cleanup(mod);
        gen64_cxx_exception_release_frame(
            mod, active_cxx_exception_frame_offset64);
        emit64_pop_reg(mod, RDI); /* value */
        emit64_mov_reg_imm64(mod, RSI, gen64_cxx_exception_type_tag(type));
        gen64_cxx_exception_call(mod, "rin_cpp_exception_throw");
    }
}

static void gen64_cxx_try(Module* mod, Stmt* stmt) {
    const int value_offset = 72;
    const int type_offset = 80;
    int dispatch_label = new_label64();
    int end_label = new_label64();
    int old_active_frame_offset = active_cxx_exception_frame_offset64;
    CleanupCodegen64* old_exception_cleanup_marker =
        active_cxx_exception_cleanup_marker64;
    CleanupCodegen64* try_cleanup_marker = active_cleanups64;
    int old_cleanup_frame_offset = active_cxx_exception_cleanup_frame_offset64;
    bool old_cleanup_registration_enabled =
        cxx_exception_cleanup_registration_enabled64;

    gen64_cxx_exception_frame_address(mod, stmt->try_frame_offset);
    gen64_cxx_exception_call(mod, "rin_cpp_exception_install");

    gen64_cxx_exception_frame_address(mod, stmt->try_frame_offset);
    gen64_cxx_exception_call(mod, "setjmp");
    emit64_test_reg_reg(mod, RAX, RAX);
    emit64_jcc_label(mod, CC64_NE, dispatch_label);

    active_cxx_exception_cleanup_frame_offset64 = stmt->try_frame_offset;
    active_cxx_exception_cleanup_marker64 = try_cleanup_marker;
    cxx_exception_cleanup_registration_enabled64 = true;
    gen64_scoped_stmt(mod, stmt->try_body);
    active_cxx_exception_cleanup_frame_offset64 = old_cleanup_frame_offset;
    active_cxx_exception_cleanup_marker64 = old_exception_cleanup_marker;
    cxx_exception_cleanup_registration_enabled64 =
        old_cleanup_registration_enabled;
    gen64_cxx_exception_frame_address(mod, stmt->try_frame_offset);
    gen64_cxx_exception_call(mod, "rin_cpp_exception_leave");
    emit64_jmp_label(mod, end_label);

    emit64_label(mod, dispatch_label);
    gen64_clear_call_temporary_owners(mod);
    for (CxxCatch* handler = stmt->try_catches; handler;
         handler = handler->next) {
        int next_handler = new_label64();
        if (!handler->is_ellipsis) {
            int matching_handler = new_label64();
            gen64_cxx_exception_frame_address(mod, stmt->try_frame_offset);
            emit64_mov_reg_mem(mod, RAX, RDI, type_offset);
            emit64_mov_reg_imm64(mod, RCX,
                                 gen64_cxx_exception_type_tag(
                                     handler->type));
            emit64_cmp_reg_reg(mod, RAX, RCX);
            emit64_jcc_label(mod, CC64_E, matching_handler);
            for (size_t tag_index = 0u;
                 tag_index < handler->compatible_tag_count; ++tag_index) {
                emit64_mov_reg_imm64(
                    mod, RCX, handler->compatible_tags[tag_index]);
                emit64_cmp_reg_reg(mod, RAX, RCX);
                emit64_jcc_label(mod, CC64_E, matching_handler);
            }
            emit64_jmp_label(mod, next_handler);
            emit64_label(mod, matching_handler);
        }
        if (handler->parameter) {
            if (handler->parameter->type &&
                handler->parameter->type->kind == TYPE_PTR &&
                handler->parameter->type->is_reference) {
                /* Bind the reference variable to the frame payload instead
                 * of copying the object.  The frame remains the owner until
                 * the handler's release call after its body. */
                const Type* match_type = rcc_cxx_exception_match_type(
                    handler->type);
                if (match_type &&
                    (match_type->kind == TYPE_STRUCT ||
                     match_type->kind == TYPE_UNION)) {
                    gen64_cxx_exception_payload_address(mod, stmt, handler);
                } else {
                    gen64_cxx_exception_frame_address(
                        mod, stmt->try_frame_offset);
                    emit64_mov_reg_reg(mod, RAX, RDI);
                    emit64_add_reg_imm(mod, RAX, 72);
                }
                emit64_store_typed(mod, RBP, handler->parameter->var_offset,
                                   RAX, handler->parameter->type);
            } else if (handler->parameter->type &&
                       (handler->parameter->type->kind == TYPE_STRUCT ||
                        handler->parameter->type->kind == TYPE_UNION)) {
                gen64_cxx_exception_payload_address(mod, stmt, handler);
                gen64_copy_memory(mod, RBP, handler->parameter->var_offset,
                                  RAX, 0, handler->parameter->type->size);
            } else {
                gen64_cxx_exception_frame_address(mod, stmt->try_frame_offset);
                emit64_mov_reg_mem(mod, RAX, RDI, value_offset);
                emit64_store_typed(mod, RBP, handler->parameter->var_offset,
                                   RAX, handler->parameter->type);
            }
        }
        /* A handler owns the transfer out of the protected region.  Remove
         * this frame before its body so return and rethrow cannot leave a
         * dead stack frame at the top of the runtime chain. */
        gen64_cxx_exception_frame_address(mod, stmt->try_frame_offset);
        gen64_cxx_exception_call(mod, "rin_cpp_exception_leave");
        active_cxx_exception_frame_offset64 = stmt->try_frame_offset;
        active_cxx_exception_cleanup_frame_offset64 = INT_MAX;
        active_cxx_exception_cleanup_marker64 = try_cleanup_marker;
        cxx_exception_cleanup_registration_enabled64 = false;
        gen64_scoped_stmt(mod, handler->body);
        active_cxx_exception_cleanup_frame_offset64 = old_cleanup_frame_offset;
        cxx_exception_cleanup_registration_enabled64 =
            old_cleanup_registration_enabled;
        active_cxx_exception_cleanup_marker64 = old_exception_cleanup_marker;
        gen64_cxx_exception_release_frame(mod, stmt->try_frame_offset);
        active_cxx_exception_frame_offset64 = old_active_frame_offset;
        emit64_jmp_label(mod, end_label);
        if (!handler->is_ellipsis) emit64_label(mod, next_handler);
    }

    gen64_cxx_exception_release_frame(mod, old_active_frame_offset);
    gen64_cxx_exception_frame_address(mod, stmt->try_frame_offset);
    gen64_cxx_exception_call(mod, "rin_cpp_exception_rethrow_frame");
    emit64_label(mod, end_label);
    active_cxx_exception_frame_offset64 = old_active_frame_offset;
    active_cxx_exception_cleanup_frame_offset64 = old_cleanup_frame_offset;
    active_cxx_exception_cleanup_marker64 = old_exception_cleanup_marker;
    cxx_exception_cleanup_registration_enabled64 =
        old_cleanup_registration_enabled;
}

static bool gen64_static_reference_temporary_initializer(
    Module* mod, Decl* declaration);

static bool gen64_global_initializer(Module* mod, Decl* declaration) {
    Type* type = declaration ? declaration->type : NULL;
    Expr* initializer = declaration ? declaration->var_init : NULL;
    if (!mod || !declaration || !type || !initializer) return false;
    if (declaration->var_reference_temporary_owner) {
        return gen64_static_reference_temporary_initializer(
            mod, declaration);
    }
    if (codegen_runtime_global_paren_aggregate(type, initializer)) {
        gen64_expr(mod, initializer);
        emit64_push_reg(mod, RAX);
        gen64_decl_storage_address(mod, declaration);
        emit64_mov_reg_reg(mod, RDX, RAX);
        emit64_pop_reg(mod, RCX);
        gen64_copy_memory(mod, RDX, 0, RCX, 0, type->size);
        return true;
    }
    if (codegen_runtime_global_aggregate_initializer(type, initializer)) {
        int32_t temporary_offset = initializer->compound_offset;
        if (temporary_offset >= 0) return false;
        /* Static-duration objects are zero-initialized before this deferred
         * initializer, so the staging object must keep the same baseline. */
        gen64_zero_local_storage(mod, temporary_offset, (size_t)type->size);
        if (!gen64_local_initializer(
                mod, type, initializer, temporary_offset)) {
            return false;
        }
        gen64_local_vtable_init(mod, type, RBP, temporary_offset);
        emit64_lea(mod, RDX, RBP, temporary_offset);
        gen64_decl_storage_address(mod, declaration);
        emit64_mov_reg_reg(mod, RCX, RAX);
        gen64_copy_memory(mod, RCX, 0, RDX, 0, type->size);
        return true;
    }
    if (rcc_parser_is_cxx_mode() &&
        rcc_parser_cxx_standard_at_least(17) && type->cxx_class &&
        (type->kind == TYPE_STRUCT || type->kind == TYPE_UNION) &&
        initializer->kind == EXPR_CALL && initializer->type &&
        type_is_compatible(type, initializer->type)) {
        if (gen64_classify_aggregate(type).memory) {
            Expr* old_call = active_static_reference_result_call64;
            const char* old_symbol =
                active_static_reference_result_symbol64;
            Decl* old_decl = active_static_reference_result_decl64;
            active_static_reference_result_call64 = initializer;
            active_static_reference_result_symbol64 =
                decl_link_name(declaration);
            active_static_reference_result_decl64 = declaration;
            gen64_expr(mod, initializer);
            active_static_reference_result_call64 = old_call;
            active_static_reference_result_symbol64 = old_symbol;
            active_static_reference_result_decl64 = old_decl;
        } else {
            gen64_expr(mod, initializer);
            emit64_mov_reg_reg(mod, RDX, RAX);
            gen64_decl_storage_address(mod, declaration);
            emit64_mov_reg_reg(mod, RCX, RAX);
            gen64_copy_memory(mod, RCX, 0, RDX, 0, type->size);
        }
        return true;
    }
    if (type->cxx_class && initializer->kind == EXPR_COMPOUND &&
        initializer->compound_constructor &&
        initializer->compound_constructor->method &&
        initializer->compound_constructor->method->decl &&
        initializer->compound_constructor->method->decl->func_body) {
        gen64_decl_storage_address(mod, declaration);
        emit64_mov_reg_reg(mod, RCX, RAX);
        gen64_cxx_initialize_object(
            mod, type, initializer->compound_constructor,
            initializer->compound_init);
        return true;
    }
    if (type_is_cxx_member_function_pointer(type)) {
        gen64_expr(mod, initializer);
        emit64_mov_reg_reg(mod, RDX, RAX);
        gen64_decl_storage_address(mod, declaration);
        emit64_mov_reg_reg(mod, RCX, RAX);
        gen64_copy_memory(mod, RCX, 0, RDX, 0, type->size);
        return true;
    }
    gen64_expr(mod, initializer);
    if (gen64_is_floating(type)) {
        gen64_convert_to_float_fenv(mod, initializer->type, type,
                                    initializer);
    } else if (type_is_integer(type) || type->kind == TYPE_ENUM) {
        emit64_normalize_atomic_value(mod, RAX, type);
    }
    emit64_push_reg(mod, RAX);
    gen64_decl_storage_address(mod, declaration);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_pop_reg(mod, RAX);
    emit64_store_typed(mod, RCX, 0, RAX, type);
    return true;
}

static bool gen64_static_reference_aggregate_into_owner(
    Module* mod, Decl* declaration, Expr* expression, Type* type) {
    Decl* owner = declaration
        ? declaration->var_reference_temporary_owner : NULL;
    if (!mod || !declaration || !owner || !expression || !type) return false;
    if (expression->kind == EXPR_COMMA) {
        gen64_expr(mod, expression->binary_lhs);
        return gen64_static_reference_aggregate_into_owner(
            mod, declaration, expression->binary_rhs, type);
    }
    if (expression->kind == EXPR_COND) {
        int else_label = new_label64();
        int done_label = new_label64();
        gen64_truth_expression(mod, expression->cond_test);
        emit64_test_reg_reg(mod, RAX, RAX);
        emit64_jcc_label(mod, CC64_E, else_label);
        if (!gen64_static_reference_aggregate_into_owner(
                mod, declaration, expression->cond_then, type)) {
            return false;
        }
        emit64_jmp_label(mod, done_label);
        emit64_label(mod, else_label);
        if (!gen64_static_reference_aggregate_into_owner(
                mod, declaration, expression->cond_else, type)) {
            return false;
        }
        emit64_label(mod, done_label);
        return true;
    }
    if (expression->kind == EXPR_COMPOUND) {
        if (expression->compound_constructor && type->cxx_class) {
            gen64_reference_temporary_owner_address(mod, owner);
            emit64_mov_reg_reg(mod, RCX, RAX);
            gen64_cxx_initialize_object_mode_with_zero(
                mod, type, expression->compound_constructor,
                expression->compound_value_init
                    ? NULL : expression->compound_init,
                !expression->compound_cxx_is_base_subobject,
                gen64_cxx_value_initialization_zeroes_constructor(
                    expression->compound_constructor,
                    expression->compound_value_init));
            return true;
        }
        if (!owner->var_is_global && !owner->var_is_thread_local) {
            gen64_zero_local_storage(mod, owner->var_offset,
                                     (size_t)type->size);
            if (!gen64_local_initializer(mod, type, expression,
                                         owner->var_offset)) {
                return false;
            }
            gen64_local_vtable_init(mod, type, RBP, owner->var_offset);
            gen64_reference_temporary_owner_address(mod, owner);
            return true;
        }
        if (expression->compound_offset >= 0) {
            rcc_error(expression->loc,
                      "static reference aggregate has no initializer storage");
            return false;
        }
        gen64_zero_local_storage(mod, expression->compound_offset,
                                 (size_t)type->size);
        if (!gen64_local_initializer(mod, type, expression,
                                     expression->compound_offset)) {
            return false;
        }
        gen64_local_vtable_init(mod, type, RBP,
                                expression->compound_offset);
        emit64_lea(mod, RAX, RBP, expression->compound_offset);
    } else if (expression->kind == EXPR_CALL &&
               gen64_is_aggregate(type) &&
               gen64_classify_aggregate(type).memory) {
        if (!owner->var_is_global && !owner->var_is_thread_local) {
            int result_offset = expression->call_result_offset;
            expression->call_result_offset = owner->var_offset;
            gen64_expr(mod, expression);
            expression->call_result_offset = result_offset;
            return true;
        }
        Expr* old_call = active_static_reference_result_call64;
        const char* old_symbol = active_static_reference_result_symbol64;
        Decl* old_decl = active_static_reference_result_decl64;
        active_static_reference_result_call64 = expression;
        active_static_reference_result_symbol64 = decl_link_name(owner);
        active_static_reference_result_decl64 = owner;
        gen64_expr(mod, expression);
        active_static_reference_result_call64 = old_call;
        active_static_reference_result_symbol64 = old_symbol;
        active_static_reference_result_decl64 = old_decl;
        return true;
    } else if (gen64_expr_is_lvalue(expression) ||
               gen64_expr_is_xvalue(expression)) {
        gen64_lvalue(mod, expression);
    } else {
        gen64_expr(mod, expression);
        if (expression->kind == EXPR_CALL && gen64_is_aggregate(type)) {
            emit64_lea(mod, RAX, RBP, expression->call_result_offset);
        }
    }
    emit64_mov_reg_reg(mod, RDX, RAX);
    gen64_reference_temporary_owner_address(mod, owner);
    emit64_mov_reg_reg(mod, RCX, RAX);
    gen64_copy_memory(mod, RCX, 0, RDX, 0, type->size);
    return true;
}

static Expr* gen64_static_reference_subobject_rebase(
    Expr* expression, Expr* complete_object, Decl* owner, bool* replaced) {
    Expr* copy;
    bool child_replaced = false;
    *replaced = false;
    if (!expression || !complete_object || !owner) return NULL;
    if (expression == complete_object) {
        Expr* replacement = expr_ident(owner->name, expression->loc);
        replacement->ident_decl = owner;
        replacement->type = owner->type;
        *replaced = true;
        return replacement;
    }
    switch (expression->kind) {
        case EXPR_MEMBER:
        case EXPR_PTR_MEMBER:
            copy = ast_arena_alloc(sizeof(*copy));
            *copy = *expression;
            copy->member_base = gen64_static_reference_subobject_rebase(
                expression->member_base, complete_object, owner,
                &child_replaced);
            if (!copy->member_base || !child_replaced) return expression;
            *replaced = true;
            return copy;
        case EXPR_CXX_MEMBER_PTR_DOT:
            copy = ast_arena_alloc(sizeof(*copy));
            *copy = *expression;
            copy->binary_lhs = gen64_static_reference_subobject_rebase(
                expression->binary_lhs, complete_object, owner,
                &child_replaced);
            if (!copy->binary_lhs || !child_replaced) return expression;
            *replaced = true;
            return copy;
        case EXPR_CAST:
            copy = ast_arena_alloc(sizeof(*copy));
            *copy = *expression;
            copy->cast_expr = gen64_static_reference_subobject_rebase(
                expression->cast_expr, complete_object, owner,
                &child_replaced);
            if (!copy->cast_expr || !child_replaced) return expression;
            *replaced = true;
            return copy;
        case EXPR_COMMA:
            copy = ast_arena_alloc(sizeof(*copy));
            *copy = *expression;
            copy->binary_lhs = gen64_static_reference_subobject_rebase(
                expression->binary_lhs, complete_object, owner,
                &child_replaced);
            {
                bool rhs_replaced = false;
                copy->binary_rhs = gen64_static_reference_subobject_rebase(
                    expression->binary_rhs, complete_object, owner,
                    &rhs_replaced);
                if (!copy->binary_lhs || !copy->binary_rhs ||
                    (!child_replaced && !rhs_replaced)) return expression;
                *replaced = true;
            }
            return copy;
        case EXPR_COND:
            copy = ast_arena_alloc(sizeof(*copy));
            *copy = *expression;
            {
                bool then_replaced = false;
                bool else_replaced = false;
                copy->cond_then = gen64_static_reference_subobject_rebase(
                    expression->cond_then, complete_object, owner,
                    &then_replaced);
                copy->cond_else = gen64_static_reference_subobject_rebase(
                    expression->cond_else, complete_object, owner,
                    &else_replaced);
                if (!copy->cond_then || !copy->cond_else ||
                    (!then_replaced && !else_replaced)) return expression;
                *replaced = true;
            }
            return copy;
        default:
            return expression;
    }
}

static void gen64_static_reference_owner_vtable_init(
    Module* mod, Type* type, Decl* owner) {
    if (!mod || !type || !owner ||
        !gen64_type_has_vtable_storage(type)) {
        return;
    }
    /* Keep RBP as the live CFA base while initializing this static object. */
    emit64_push_reg(mod, RDI);
    gen64_reference_temporary_owner_address(mod, owner);
    emit64_mov_reg_reg(mod, RDI, RAX);
    gen64_local_vtable_init(mod, type, RDI, 0);
    emit64_pop_reg(mod, RDI);
}

static void gen64_conditional_reference_temporary_store_tag(
    Module* mod, Decl* owner, int tag) {
    emit64_push_reg(mod, RAX);
    gen64_reference_temporary_owner_address(mod, owner);
    emit64_add_reg_imm(
        mod, RAX, owner->var_reference_temporary_variant_offset);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_mov_reg_imm32(mod, RDX, (uint32_t)tag);
    emit64_store_typed(mod, RCX, 0, RDX, type_int);
    emit64_pop_reg(mod, RAX);
}

static bool gen64_conditional_reference_temporary_tree(
    Module* mod, Decl* declaration,
    const CxxConditionalXvaluePlan* plan);

static bool gen64_conditional_reference_temporary_wrapper(
    Module* mod, Decl* declaration, Expr* expression, Expr* source,
    const CxxConditionalXvaluePlan* wrapped_plan) {
    if (!mod || !declaration || !expression || !source || !wrapped_plan) {
        return false;
    }
    if (expression == source) {
        return gen64_conditional_reference_temporary_tree(
            mod, declaration, wrapped_plan);
    }
    switch (expression->kind) {
        case EXPR_CAST:
            if (!expression->cast_expr ||
                !gen64_conditional_reference_temporary_wrapper(
                    mod, declaration, expression->cast_expr, source,
                    wrapped_plan)) {
                return false;
            }
            if (expression->cxx_cast_kind == CXX_CAST_DYNAMIC &&
                expression->cxx_dynamic_cast_runtime) {
                gen64_cxx_dynamic_cast_runtime(mod, expression);
            } else {
                gen64_cxx_reference_adjustment_force(mod, expression);
            }
            return true;
        case EXPR_COMMA:
            if (!expression->binary_lhs || !expression->binary_rhs) {
                return false;
            }
            gen64_expr(mod, expression->binary_lhs);
            return gen64_conditional_reference_temporary_wrapper(
                mod, declaration, expression->binary_rhs, source,
                wrapped_plan);
        case EXPR_MEMBER:
            if (!expression->member_base ||
                !gen64_conditional_reference_temporary_wrapper(
                    mod, declaration, expression->member_base, source,
                    wrapped_plan)) {
                return false;
            }
            if (expression->cxx_virtual_base_member_access) {
                int end_label;
                if (!expression->cxx_virtual_base_source_class ||
                    expression->cxx_virtual_base_pointer_offset < 0 ||
                    expression->cxx_virtual_base_index < 0 ||
                    expression->cxx_virtual_base_index >=
                        expression->cxx_virtual_base_source_class
                            ->virtual_base_count) {
                    rcc_error(expression->loc,
                              "conditional xvalue virtual-base member metadata is incomplete");
                    return false;
                }
                end_label = new_label64();
                emit64_test_reg_reg(mod, RAX, RAX);
                emit64_jcc_label(mod, CC64_E, end_label);
                emit64_mov_reg_mem(
                    mod, RDX, RAX,
                    expression->cxx_virtual_base_pointer_offset);
                emit64_mov_reg_mem(
                    mod, RCX, RDX,
                    expression->cxx_virtual_base_index * 8);
                emit64_add_reg_reg(mod, RAX, RCX);
                if (expression->cxx_virtual_base_nested_adjustment != 0) {
                    emit64_add_reg_imm(
                        mod, RAX,
                        expression->cxx_virtual_base_nested_adjustment);
                }
                emit64_label(mod, end_label);
            } else if (expression->member_field &&
                       expression->member_field->offset != 0) {
                emit64_add_reg_imm(
                    mod, RAX, expression->member_field->offset);
            }
            if (expression->member_field &&
                expression->member_field->type &&
                expression->member_field->type->is_reference) {
                emit64_mov_reg_mem(mod, RAX, RAX, 0);
            }
            return true;
        case EXPR_CXX_MEMBER_PTR_DOT:
            if (!expression->binary_lhs || !expression->binary_rhs ||
                !gen64_conditional_reference_temporary_wrapper(
                    mod, declaration, expression->binary_lhs, source,
                    wrapped_plan)) {
                return false;
            }
            if (expression->cxx_virtual_base_member_access) {
                if (!expression->cxx_virtual_base_source_class ||
                    expression->cxx_virtual_base_pointer_offset < 0 ||
                    expression->cxx_virtual_base_index < 0 ||
                    expression->cxx_virtual_base_index >=
                        expression->cxx_virtual_base_source_class
                            ->virtual_base_count) {
                    rcc_error(expression->loc,
                              "conditional xvalue member-pointer metadata is incomplete");
                    return false;
                }
                emit64_mov_reg_mem(
                    mod, RDX, RAX,
                    expression->cxx_virtual_base_pointer_offset);
                emit64_mov_reg_mem(
                    mod, RCX, RDX,
                    expression->cxx_virtual_base_index * 8);
                emit64_add_reg_reg(mod, RAX, RCX);
                if (expression->cxx_virtual_base_nested_adjustment != 0) {
                    emit64_add_reg_imm(
                        mod, RAX,
                        expression->cxx_virtual_base_nested_adjustment);
                }
            }
            if (expression->cxx_pointer_adjustment_valid &&
                expression->cxx_pointer_adjustment != 0) {
                emit64_add_reg_imm(
                    mod, RAX, expression->cxx_pointer_adjustment);
            }
            emit64_push_reg(mod, RAX);
            gen64_expr(mod, expression->binary_rhs);
            emit64_pop_reg(mod, RCX);
            emit64_add_reg_reg(mod, RAX, RCX);
            return true;
        default:
            return false;
    }
}

static bool gen64_conditional_reference_temporary_tree(
    Module* mod, Decl* declaration,
    const CxxConditionalXvaluePlan* plan) {
    Decl* owner = declaration
        ? declaration->var_reference_temporary_owner : NULL;
    if (!mod || !declaration || !owner || !plan) {
        return false;
    }
    if (plan->kind == CXX_CONDITIONAL_XVALUE_PLAN_WRAPPER) {
        return gen64_conditional_reference_temporary_wrapper(
            mod, declaration, plan->expression, plan->source,
            plan->wrapped_plan);
    }
    if (plan->kind == CXX_CONDITIONAL_XVALUE_PLAN_BRANCH) {
        if (!plan->expression || plan->expression->kind != EXPR_COND ||
            !plan->expression->cond_test || !plan->then_plan ||
            !plan->else_plan) {
            return false;
        }
        int else_label = new_label64();
        int done_label = new_label64();
        gen64_expr(mod, plan->expression->cond_test);
        gen64_truth_value(mod, plan->expression->cond_test->type);
        emit64_test_reg_reg(mod, RAX, RAX);
        emit64_jcc_label(mod, CC64_E, else_label);
        if (!gen64_conditional_reference_temporary_tree(
                mod, declaration, plan->then_plan)) {
            return false;
        }
        emit64_jmp_label(mod, done_label);
        emit64_label(mod, else_label);
        if (!gen64_conditional_reference_temporary_tree(
                mod, declaration, plan->else_plan)) {
            return false;
        }
        emit64_label(mod, done_label);
        return true;
    }
    if (plan->kind != CXX_CONDITIONAL_XVALUE_PLAN_LEAF ||
        !plan->expression || !plan->type) {
        return false;
    }
    if (plan->source) {
        if (plan->type->size <= 0 ||
            (plan->type->kind != TYPE_STRUCT &&
             plan->type->kind != TYPE_UNION) ||
            !gen64_static_reference_aggregate_into_owner(
                mod, declaration, plan->source, plan->type)) {
            rcc_error(declaration->loc,
                      "conditional reference temporary has no complete class source");
            return false;
        }
        gen64_static_reference_owner_vtable_init(mod, plan->type, owner);
        gen64_reference_temporary_owner_address(mod, owner);
        gen64_cxx_reference_adjustment_force(mod, plan->expression);
    } else {
        if (plan->type->kind != TYPE_STRUCT &&
            plan->type->kind != TYPE_UNION) {
            rcc_error(declaration->loc,
                      "conditional reference named arm is not a class xvalue");
            return false;
        }
        gen64_lvalue(mod, plan->expression);
    }
    gen64_conditional_reference_temporary_store_tag(
        mod, owner, (int)plan->tag);
    return true;
}

static bool gen64_conditional_reference_temporary_initializer(
    Module* mod, Decl* declaration) {
    Decl* owner = declaration
        ? declaration->var_reference_temporary_owner : NULL;
    const CxxConditionalXvaluePlan* plan = declaration
        ? declaration->var_reference_temporary_plan : NULL;
    if (!mod || !declaration || !owner || !plan ||
        (plan->kind != CXX_CONDITIONAL_XVALUE_PLAN_BRANCH &&
         plan->kind != CXX_CONDITIONAL_XVALUE_PLAN_WRAPPER) ||
        !plan->contains_temporary ||
        !owner->var_reference_temporary_alternate_type ||
        owner->var_reference_temporary_variant_offset < 0) {
        return false;
    }
    return gen64_conditional_reference_temporary_tree(mod, declaration, plan);
}

static bool gen64_static_reference_temporary_initializer(
    Module* mod, Decl* declaration) {
    Decl* owner = declaration
        ? declaration->var_reference_temporary_owner : NULL;
    Expr* initializer = declaration ? declaration->var_init : NULL;
    Expr* source = declaration
        ? declaration->var_reference_temporary_source : NULL;
    Type* type = owner ? owner->type : NULL;
    bool conditional_variant = owner &&
        owner->var_reference_temporary_alternate_type != NULL;
    if (!source) source = gen64_reference_temporary_source(initializer);
    if (!source) source = initializer;
    if (!mod || !declaration || !owner || !source || !type) return false;

    if (conditional_variant) {
        if (!gen64_conditional_reference_temporary_initializer(
                mod, declaration)) {
            return false;
        }
    } else if (gen64_is_aggregate(type) || type->kind == TYPE_ARRAY) {
        if (!gen64_static_reference_aggregate_into_owner(
                mod, declaration, source, type)) {
            return false;
        }
    } else {
        gen64_expr(mod, source);
        if (gen64_is_floating(type)) {
            gen64_convert_to_float_fenv(mod, source->type, type, source);
        } else if (type_is_integer(type) || type->kind == TYPE_ENUM) {
            emit64_normalize_atomic_value(mod, RAX, type);
        }
        emit64_push_reg(mod, RAX);
        gen64_decl_storage_address(mod, owner);
        emit64_mov_reg_reg(mod, RCX, RAX);
        emit64_pop_reg(mod, RAX);
        emit64_store_typed(mod, RCX, 0, RAX, type);
    }

    if (!conditional_variant) {
        gen64_static_reference_owner_vtable_init(mod, type, owner);
    }

    if (declaration->var_reference_temporary_source) {
        bool replaced = false;
        Expr* subobject = gen64_static_reference_subobject_rebase(
            initializer, declaration->var_reference_temporary_source, owner,
            &replaced);
        if (!subobject || !replaced) {
            rcc_error(declaration->loc,
                      "cannot rebase static reference subobject for '%s'",
                      declaration->name);
            return false;
        }
        gen64_lvalue(mod, subobject);
    } else if (!conditional_variant) {
        gen64_decl_storage_address(mod, owner);
        gen64_cxx_reference_adjustment_force(mod, initializer);
    }
    emit64_push_reg(mod, RAX);
    gen64_decl_storage_address(mod, declaration);
    emit64_mov_reg_reg(mod, RCX, RAX);
    emit64_pop_reg(mod, RAX);
    emit64_store_typed(mod, RCX, 0, RAX, declaration->type);
    return true;
}

static StaticLocalCleanup* gen64_find_static_local_cleanup(
    Module* mod, Decl* declaration) {
    for (StaticLocalCleanup* item = mod ? mod->static_local_cleanups : NULL;
         item; item = item->next) {
        if (item->declaration == declaration) return item;
    }
    return NULL;
}

static void gen64_register_static_local_cleanup(
    Module* mod, Decl* declaration) {
    StaticLocalCleanup* cleanup = gen64_find_static_local_cleanup(
        mod, declaration);
    Decl* cleanup_object = declaration &&
            declaration->var_reference_temporary_owner
        ? declaration->var_reference_temporary_owner : declaration;
    int registered;
    if (!cleanup) return;
    gen64_symbol_address(mod, cleanup->callback_name, 0u);
    emit64_mov_reg_reg(mod, RDI, RAX);
    gen64_decl_storage_address(mod, cleanup_object);
    emit64_mov_reg_reg(mod, RSI, RAX);
    gen64_symbol_address(mod, "__dso_handle", 0u);
    emit64_mov_reg_reg(mod, RDX, RAX);
    gen64_cxx_exception_call(mod, declaration->var_is_thread_local
        ? "__cxa_thread_atexit" : "__cxa_atexit");
    emit64_cmp_reg_imm(mod, RAX, 0);
    registered = new_label64();
    emit64_jcc_label(mod, CC64_E, registered);
    gen64_cxx_exception_call(mod, "abort");
    emit64_label(mod, registered);
}

static bool gen64_guarded_static_initializer(
    Module* mod, Decl* declaration) {
    Decl* guard = declaration
        ? declaration->var_reference_temporary_guard : NULL;
    CleanupCodegen64* guard_cleanup;
    int done;
    if (!mod || !declaration || !guard) return false;
    done = new_label64();
    gen64_decl_storage_address(mod, guard);
    emit64_mov_reg_reg(mod, RDI, RAX);
    gen64_cxx_exception_call(mod, "__cxa_guard_acquire");
    emit64_test_reg_reg(mod, RAX, RAX);
    emit64_jcc_label(mod, CC64_E, done);

    guard_cleanup = rcc_alloc(sizeof(*guard_cleanup));
    memset(guard_cleanup, 0, sizeof(*guard_cleanup));
    guard_cleanup->guard_abort = guard;
    guard_cleanup->previous = active_cleanups64;
    guard_cleanup->exception_frame_offset =
        active_cxx_exception_cleanup_frame_offset64;
    active_cleanups64 = guard_cleanup;
    gen64_cxx_guard_exception_register(mod, guard_cleanup);

    if (declaration->var_reference_temporary_owner) {
        if (!gen64_static_reference_temporary_initializer(
                mod, declaration)) {
            rcc_error(declaration->loc,
                      "cannot initialize static reference temporary for '%s'",
                      declaration->name);
            return false;
        }
    } else if (declaration->var_dynamic_initializer &&
               declaration->var_init &&
               !gen64_global_initializer(mod, declaration)) {
        rcc_error(declaration->loc,
                  "cannot initialize guarded static-duration object '%s'",
                  declaration->name);
        return false;
    }
    gen64_cleanups_until(mod, guard_cleanup);
    discard64_cleanups_until(guard_cleanup);
    gen64_register_static_local_cleanup(mod, declaration);
    if (guard_cleanup->exception_registered) {
        gen64_cxx_guard_exception_unregister(mod, guard_cleanup);
        guard_cleanup->exception_registered = false;
    }
    gen64_decl_storage_address(mod, guard);
    emit64_mov_reg_reg(mod, RDI, RAX);
    gen64_cxx_exception_call(mod, "__cxa_guard_release");
    active_cleanups64 = guard_cleanup->previous;
    rcc_free(guard_cleanup);
    emit64_label(mod, done);
    return true;
}

static void codegen_emit_global_init64_group(
    Module* mod, GlobalInitializer* initializers, uint16_t priority) {
    char name_buffer[64];
    const char* name;
    GlobalInitializer* initializer;
    Type* old_return_type;
    CleanupCodegen64* old_cleanups;
    VLAScopeCodegen64* old_vla_scopes;
    VLAScopeCodegen64* old_break_vla;
    VLAScopeCodegen64* old_continue_vla;
    uint32_t start;
    int stack_size;
    if (!mod || !initializers) return;
    int name_length = snprintf(name_buffer, sizeof(name_buffer),
        "__rcc_global_init_priority_%05u", (unsigned)priority);
    if (name_length < 0 || (size_t)name_length >= sizeof(name_buffer)) {
        rcc_fatal("global initializer priority symbol exceeds limits");
    }
    name = rcc_intern(name_buffer);
    stack_size = codegen_assign_global_initializer_storage(
        initializers, 8);
    if (stack_size > INT_MAX - 15) {
        rcc_error((SourceLoc){"<global-init>", 0, 0},
                  "global initializer frame exceeds compiler limits");
        return;
    }
    stack_size = (stack_size + 15) & ~15;
    start = code_offset(mod);
    add_func_def64(name, start);
    emit64_push_reg(mod, RBP);
    emit64_mov_reg_reg(mod, RBP, RSP);
    gen64_static_stack_frame(mod, stack_size);
    gen64_clear_call_temporary_owners(mod);
    old_return_type = current_function_return_type64;
    current_function_return_type64 = NULL;
    old_cleanups = active_cleanups64;
    old_vla_scopes = active_vla_scopes64;
    old_break_vla = break_vla_marker64;
    old_continue_vla = continue_vla_marker64;
    active_cleanups64 = NULL;
    active_vla_scopes64 = NULL;
    break_vla_marker64 = NULL;
    continue_vla_marker64 = NULL;
    for (initializer = initializers; initializer;
         initializer = initializer->next) {
        CleanupCodegen64* full_expression_marker = active_cleanups64;
        if (!gen64_global_initializer(mod, initializer->declaration)) {
            rcc_error((SourceLoc){"<global-init>", 0, 0},
                      "cannot lower deferred global initializer");
        }
        gen64_cleanups_until(mod, full_expression_marker);
        discard64_cleanups_until(full_expression_marker);
    }
    gen64_vla_scopes_until(mod, NULL);
    active_cleanups64 = old_cleanups;
    active_vla_scopes64 = old_vla_scopes;
    break_vla_marker64 = old_break_vla;
    continue_vla_marker64 = old_continue_vla;
    current_function_return_type64 = old_return_type;
    emit64_mov_reg_imm32(mod, RAX, 0u);
    emit64_leave(mod);
    emit64_ret(mod);
    /* Priority callbacks are translation-unit local.  Keep the suffix in
     * their object-local symbol names so rld can still sort init-array
     * relocations across objects without collisions between TUs. */
    module_add_symbol(mod, name, start, true, MODULE_SYMBOL_CODE, false);
    codegen_add_init_array_entry(mod, name);
}

static void codegen_emit_global_init64_compat(
    Module* mod, const GlobalInitializerGroup* groups, size_t group_count) {
    const char* name = "__rcc_global_init";
    uint32_t start;
    if (!mod || !groups || group_count == 0u) return;
    start = code_offset(mod);
    add_func_def64(name, start);
    emit64_push_reg(mod, RBP);
    emit64_mov_reg_reg(mod, RBP, RSP);
    for (size_t index = 0u; index < group_count; ++index) {
        char group_name[64];
        uint32_t call_offset;
        int length = snprintf(group_name, sizeof(group_name),
            "__rcc_global_init_priority_%05u",
            (unsigned)groups[index].priority);
        if (length < 0 || (size_t)length >= sizeof(group_name)) {
            rcc_fatal("global initializer compatibility symbol exceeds limits");
            return;
        }
        emit_byte(mod, 0xE8);
        call_offset = code_offset(mod);
        emit_dword(mod, 0u);
        add_func_call_ref64(rcc_intern(group_name), call_offset);
    }
    emit64_mov_reg_imm32(mod, RAX, 0u);
    emit64_leave(mod);
    emit64_ret(mod);
    module_add_symbol(mod, name, start, true, MODULE_SYMBOL_CODE, false);
}

static void codegen_emit_global_init64(Module* mod) {
    size_t group_count = 0u;
    GlobalInitializerGroup* groups =
        codegen_group_global_initializers(mod, &group_count);
    for (size_t index = 0u; index < group_count; ++index) {
        codegen_emit_global_init64_group(
            mod, groups[index].initializers, groups[index].priority);
    }
    codegen_emit_global_init64_compat(mod, groups, group_count);
    codegen_free_global_initializer_groups(groups, group_count);
}

static void codegen_emit_static_local_cleanups64(Module* mod) {
    for (StaticLocalCleanup* item = mod ? mod->static_local_cleanups : NULL;
         item; item = item->next) {
        Type* old_return_type = current_function_return_type64;
        CleanupCodegen64* old_cleanups = active_cleanups64;
        VLAScopeCodegen64* old_vla_scopes = active_vla_scopes64;
        VLAScopeCodegen64* old_break_vla = break_vla_marker64;
        VLAScopeCodegen64* old_continue_vla = continue_vla_marker64;
        int stack_size = 0;
        uint32_t start;
        codegen_reset_cleanup_plan_frame_offsets(
            item->declaration->var_cleanups);
        codegen_assign_cleanup_plan(item->declaration->var_cleanups,
                                    &stack_size, 8);
        if (stack_size > INT_MAX - 15) {
            rcc_error(item->declaration->loc,
                      "static cleanup frame exceeds compiler limits");
            continue;
        }
        stack_size = (stack_size + 15) & ~15;
        start = code_offset(mod);
        add_func_def64(item->callback_name, start);
        emit64_push_reg(mod, RBP);
        emit64_mov_reg_reg(mod, RBP, RSP);
        gen64_static_stack_frame(mod, stack_size);
        current_function_return_type64 = NULL;
        active_cleanups64 = NULL;
        active_vla_scopes64 = NULL;
        break_vla_marker64 = NULL;
        continue_vla_marker64 = NULL;
        gen64_cxx_cleanup_plan(mod, item->declaration->var_cleanups,
                               false, INT_MAX);
        discard64_cleanups_until(NULL);
        discard64_vla_scopes_until(NULL);
        active_cleanups64 = old_cleanups;
        active_vla_scopes64 = old_vla_scopes;
        break_vla_marker64 = old_break_vla;
        continue_vla_marker64 = old_continue_vla;
        current_function_return_type64 = old_return_type;
        emit64_mov_reg_imm32(mod, RAX, 0u);
        emit64_leave(mod);
        emit64_ret(mod);
        module_add_symbol(mod, item->callback_name, start, true,
                          MODULE_SYMBOL_CODE, false);
    }
}

void codegen_emit_static_cleanup_callbacks64(Module* mod) {
    if (!mod) return;
    codegen_emit_static_local_cleanups64(mod);
    resolve_func_calls64(mod);
    resolve_labels64(mod);
}

static void codegen_emit_cxx_array_placement_cleanup_thunks64(Module* mod) {
    static const int argument_registers[] = {RDI, RSI, RDX, RCX, R8, R9};
    for (CxxArrayPlacementCleanupThunk* thunk =
             mod ? mod->cxx_array_placement_cleanup_thunks : NULL;
         thunk; thunk = thunk->next) {
        TypeParam* parameter = thunk->deallocation_function &&
                thunk->deallocation_function->type &&
                thunk->deallocation_function->type->kind == TYPE_FUNC
            ? thunk->deallocation_function->type->params : NULL;
        size_t argument_count = 0u;
        size_t stack_bytes = 0u;
        size_t outgoing_bytes;
        size_t gp_cursor = 1u;
        size_t fp_cursor = 0u;
        size_t record_field_offset = 8u;
        size_t placement_count;
        Gen64PlacementCallArg64* arguments;
        uint32_t start;
        while (parameter) {
            ++argument_count;
            parameter = parameter->next;
        }
        if (argument_count == 0u || argument_count > (size_t)INT_MAX / 8u - 1u) {
            rcc_fatal("C++ placement cleanup thunk has invalid parameters");
        }
        placement_count = argument_count - 1u;
        if (placement_count > SIZE_MAX / sizeof(*arguments)) {
            rcc_fatal("C++ placement cleanup argument layout is too large");
        }
        arguments = placement_count != 0u
            ? rcc_alloc(placement_count * sizeof(*arguments)) : NULL;
        if (placement_count != 0u && !arguments) {
            rcc_fatal("C++ placement cleanup argument layout is unavailable");
        }
        parameter = thunk->deallocation_function->type->params;
        if (parameter) parameter = parameter->next; /* deallocation pointer */
        for (size_t index = 0u; index < placement_count;
             ++index, parameter = parameter->next) {
            size_t slot_alignment = parameter->type &&
                    parameter->type->align > 8
                ? (size_t)parameter->type->align : 8u;
            size_t remainder;
            arguments[index].type = parameter->type;
            arguments[index].argument = NULL;
            gen64_layout_placement_call_argument(
                parameter->type, &arguments[index].abi,
                &gp_cursor, &fp_cursor);
            if (slot_alignment > RCC_MAX_SUPPORTED_ALIGNMENT ||
                (slot_alignment & (slot_alignment - 1u)) != 0u) {
                rcc_free(arguments);
                rcc_fatal("C++ placement cleanup alignment is unsupported");
            }
            remainder = record_field_offset & (slot_alignment - 1u);
            if (remainder != 0u) {
                record_field_offset += slot_alignment - remainder;
            }
            arguments[index].record_offset = record_field_offset;
            arguments[index].abi.temp_offset = (int)record_field_offset;
            record_field_offset += (size_t)arguments[index].abi.storage;
            if (arguments[index].abi.memory) {
                size_t stack_alignment = parameter->type &&
                        parameter->type->align > 8
                    ? (size_t)parameter->type->align : 8u;
                remainder = stack_bytes & (stack_alignment - 1u);
                if (remainder != 0u) {
                    stack_bytes += stack_alignment - remainder;
                }
                if (stack_bytes > (size_t)INT_MAX -
                        (size_t)arguments[index].abi.storage) {
                    rcc_free(arguments);
                    rcc_fatal("C++ placement cleanup stack area is too large");
                }
                arguments[index].abi.stack_offset = (int)stack_bytes;
                stack_bytes += (size_t)arguments[index].abi.storage;
            }
        }
        if (stack_bytes > (size_t)INT_MAX - 15u) {
            rcc_free(arguments);
            rcc_fatal("C++ placement cleanup stack arguments are too large");
        }
        outgoing_bytes = (stack_bytes + 15u) & ~(size_t)15u;
        if ((code_offset(mod) & 1u) != 0u) emit_byte(mod, 0x90);
        start = code_offset(mod);
        add_func_def64(thunk->callback_name, start);
        emit64_push_reg(mod, RBP);
        emit64_mov_reg_reg(mod, RBP, RSP);
        if (outgoing_bytes != 0u) {
            emit64_sub_reg_imm(mod, RSP, (uint32_t)outgoing_bytes);
        }
        emit64_mov_reg_reg(mod, R10, RDI);
        if (outgoing_bytes != 0u) {
            for (size_t byte_offset = 0u; byte_offset < outgoing_bytes;
                 byte_offset += 8u) {
                emit64_mov_reg_imm32(mod, RAX, 0u);
                emit64_mov_mem_reg(mod, RSP, (int)byte_offset, RAX);
            }
        }
        for (size_t index = 0u; index < placement_count; ++index) {
            Gen64CallArg* layout = &arguments[index].abi;
            if (!layout->memory) continue;
            if (layout->is_aggregate) {
                gen64_copy_memory(
                    mod, RSP, layout->stack_offset, R10,
                    (int)arguments[index].record_offset, layout->storage);
            } else {
                emit64_mov_reg_mem(
                    mod, RAX, R10,
                    (int)arguments[index].record_offset);
                emit64_mov_mem_reg(mod, RSP, layout->stack_offset, RAX);
            }
        }
        gp_cursor = 1u;
        fp_cursor = 0u;
        for (size_t index = 0u; index < placement_count; ++index) {
            Gen64PlacementCallArg64* argument = &arguments[index];
            Gen64CallArg* layout = &argument->abi;
            if (layout->memory) continue;
            if (layout->is_aggregate) {
                for (int unit = 0; unit < layout->aggregate.count; ++unit) {
                    int source_offset = (int)argument->record_offset +
                        unit * 8;
                    if (layout->aggregate.classes[unit] ==
                        GEN64_CLASS_INTEGER) {
                        emit64_mov_reg_mem(
                            mod, argument_registers[gp_cursor++], R10,
                            source_offset);
                    } else {
                        emit64_mov_xmm_from_memory(
                            mod, (int)fp_cursor++, R10, source_offset, 8);
                    }
                }
            } else if (argument->type->is_reference ||
                       layout->indirect_class) {
                emit64_mov_reg_mem(
                    mod, argument_registers[gp_cursor++], R10,
                    (int)argument->record_offset);
            } else if (gen64_is_floating(argument->type)) {
                emit64_mov_xmm_from_memory(
                    mod, (int)fp_cursor++, R10,
                    (int)argument->record_offset,
                    gen64_float_width(argument->type));
            } else {
                emit64_mov_reg_mem(
                    mod, argument_registers[gp_cursor++], R10,
                    (int)argument->record_offset);
            }
        }
        emit64_mov_reg_mem(mod, RDI, R10, 0);
        emit_byte(mod, 0xE8);
        {
            uint32_t call_offset = code_offset(mod);
            emit_dword(mod, 0u);
            add_func_call_ref64(
                decl_link_name((Decl*)thunk->deallocation_function),
                call_offset);
        }
        if (outgoing_bytes != 0u) {
            emit64_add_reg_imm(mod, RSP, (uint32_t)outgoing_bytes);
        }
        emit64_leave(mod);
        emit64_ret(mod);
        module_add_symbol(mod, thunk->callback_name, start, true,
                          MODULE_SYMBOL_CODE, false);
        module_set_symbol_size(mod, thunk->callback_name,
                               code_offset(mod) - start);
        rcc_free(arguments);
    }
}

static void codegen_emit_global_fini64(Module* mod) {
    const char* name = "__rcc_global_fini";
    GlobalFinalizer* finalizer;
    Type* old_return_type;
    CleanupCodegen64* old_cleanups;
    VLAScopeCodegen64* old_vla_scopes;
    VLAScopeCodegen64* old_break_vla;
    VLAScopeCodegen64* old_continue_vla;
    uint32_t start;
    int stack_size;
    if (!mod || !mod->global_finalizers) return;
    stack_size = codegen_assign_global_cleanup_storage(
        mod->global_finalizers, 8);
    if (stack_size > INT_MAX - 15) {
        rcc_error((SourceLoc){"<global-fini>", 0, 0},
                  "global cleanup stack frame exceeds compiler limits");
        return;
    }
    stack_size = (stack_size + 15) & ~15;
    start = code_offset(mod);
    add_func_def64(name, start);
    emit64_push_reg(mod, RBP);
    emit64_mov_reg_reg(mod, RBP, RSP);
    gen64_static_stack_frame(mod, stack_size);
    old_return_type = current_function_return_type64;
    current_function_return_type64 = NULL;
    old_cleanups = active_cleanups64;
    old_vla_scopes = active_vla_scopes64;
    old_break_vla = break_vla_marker64;
    old_continue_vla = continue_vla_marker64;
    active_cleanups64 = NULL;
    active_vla_scopes64 = NULL;
    break_vla_marker64 = NULL;
    continue_vla_marker64 = NULL;
    for (finalizer = mod->global_finalizers; finalizer;
         finalizer = finalizer->next) {
        if (finalizer->plan) {
            gen64_cxx_cleanup_plan(mod, finalizer->plan, false, INT_MAX);
            continue;
        }
        if (!finalizer->expression) {
            rcc_error((SourceLoc){"<global-fini>", 0, 0},
                      "cannot lower deferred global finalizer");
            continue;
        }
        gen64_expr(mod, finalizer->expression);
    }
    gen64_cleanups_until(mod, NULL);
    gen64_vla_scopes_until(mod, NULL);
    active_cleanups64 = old_cleanups;
    active_vla_scopes64 = old_vla_scopes;
    break_vla_marker64 = old_break_vla;
    continue_vla_marker64 = old_continue_vla;
    current_function_return_type64 = old_return_type;
    emit64_mov_reg_imm32(mod, RAX, 0u);
    emit64_leave(mod);
    emit64_ret(mod);
    module_add_symbol(mod, name, start, true, MODULE_SYMBOL_CODE, false);
    codegen_add_fini_array_entry(mod, name);
}

static Type* codegen64_switch_control_type(Type* type) {
    if (!type || type->kind == TYPE_ENUM || type->kind < TYPE_INT) {
        return type_int;
    }
    return type;
}

static uint64_t codegen64_switch_case_bits(Expr* expression,
                                           Type* control_type) {
    int64_t value = 0;
    unsigned width = type_integer_width(control_type);
    if (width == 0u) width = 32u;
    uint64_t bits;
    (void)expr_eval_integer_constant(expression, &value);
    bits = (uint64_t)value;
    if (width < 64u) {
        uint64_t mask = (UINT64_C(1) << width) - 1u;
        bits &= mask;
        if (control_type && !control_type->is_unsigned &&
            (bits & (UINT64_C(1) << (width - 1u))) != 0u) {
            bits |= ~mask;
        }
    }
    return bits;
}

static void codegen64_collect_switch_cases(
    Stmt* statement, SwitchCodegenContext64* context) {
    if (!statement) return;
    switch (statement->kind) {
        case STMT_SWITCH:
            return;
        case STMT_CASE: {
            SwitchCaseCodegen64* item = rcc_alloc(sizeof(*item));
            item->statement = statement;
            item->bits = codegen64_switch_case_bits(statement->case_val,
                                                     context->control_type);
            item->label = new_label64();
            item->next = context->cases;
            context->cases = item;
            codegen64_collect_switch_cases(statement->case_stmt, context);
            return;
        }
        case STMT_DEFAULT:
            context->default_statement = statement;
            context->default_label = new_label64();
            codegen64_collect_switch_cases(statement->default_stmt, context);
            return;
        case STMT_BLOCK:
            for (StmtList* item = statement->block_stmts; item;
                 item = item->next) {
                codegen64_collect_switch_cases(item->stmt, context);
            }
            return;
        case STMT_IF:
            codegen64_collect_switch_cases(statement->if_then, context);
            codegen64_collect_switch_cases(statement->if_else, context);
            return;
        case STMT_WHILE:
        case STMT_DO:
            codegen64_collect_switch_cases(statement->while_body, context);
            return;
        case STMT_FOR:
            codegen64_collect_switch_cases(statement->for_body, context);
            return;
        case STMT_LABEL:
            codegen64_collect_switch_cases(statement->label_stmt, context);
            return;
        case STMT_TRY:
            codegen64_collect_switch_cases(statement->try_body, context);
            for (CxxCatch* handler = statement->try_catches; handler;
                 handler = handler->next) {
                codegen64_collect_switch_cases(handler->body, context);
            }
            return;
        default:
            return;
    }
}

static SwitchCaseCodegen64* codegen64_find_switch_case(
    SwitchCodegenContext64* context, Stmt* statement) {
    SwitchCaseCodegen64* item = context ? context->cases : NULL;
    while (item && item->statement != statement) item = item->next;
    return item;
}

static void codegen64_release_switch_cases(SwitchCaseCodegen64* item) {
    while (item) {
        SwitchCaseCodegen64* next = item->next;
        rcc_free(item);
        item = next;
    }
}

static int codegen64_asm_register(const char* constraint)
{
    if (!constraint) return -1;
    while (*constraint == '=' || *constraint == '+' || *constraint == '&') {
        ++constraint;
    }
    if (strcmp(constraint, "{eax}") == 0 ||
        strcmp(constraint, "{rax}") == 0) return RAX;
    if (strcmp(constraint, "{ebx}") == 0 ||
        strcmp(constraint, "{rbx}") == 0) return RBX;
    if (strcmp(constraint, "{ecx}") == 0 ||
        strcmp(constraint, "{rcx}") == 0) return RCX;
    if (strcmp(constraint, "{edx}") == 0 ||
        strcmp(constraint, "{rdx}") == 0) return RDX;
    if (strcmp(constraint, "{esi}") == 0 ||
        strcmp(constraint, "{rsi}") == 0) return RSI;
    if (strcmp(constraint, "{edi}") == 0 ||
        strcmp(constraint, "{rdi}") == 0) return RDI;
    if (strcmp(constraint, "{r8}") == 0) return R8;
    if (strcmp(constraint, "{r9}") == 0) return R9;
    if (strcmp(constraint, "{r10}") == 0) return R10;
    switch (*constraint) {
        case 'a': return RAX;
        case 'b': return RBX;
        case 'c': return RCX;
        case 'd': return RDX;
        case 'S': return RSI;
        case 'D': return RDI;
        case 'q': return RAX; /* Byte register; sema assigns the actual
                               * register from the byte class. */
        case 'r':
        case 'X': return R10;
        case 'g': return R10; /* Select the register alternative of GCC g. */
        case 'i':
        case 'n': return -2;  /* Integer constant */
        default: return -1;
    }
}

/* The CC64 condition code for a condition-code output operand
 * ("=@ccz" and friends), or -1 when the operand is not one. */
static int codegen64_asm_cc_condition(const AsmOperand* operand)
{
    const char* name;
    if (!operand) return -1;
    name = operand->constraint;
    if (!name) return -1;
    while (*name == '=' || *name == '+' || *name == '&') ++name;
    if (name[0] != '@' || name[1] != 'c' || name[2] != 'c') return -1;
    name += 3;
    if (strcmp(name, "o") == 0) return CC64_O;
    if (strcmp(name, "no") == 0) return CC64_NO;
    if (strcmp(name, "b") == 0 || strcmp(name, "c") == 0 ||
        strcmp(name, "nae") == 0) return CC64_B;
    if (strcmp(name, "ae") == 0 || strcmp(name, "nc") == 0 ||
        strcmp(name, "nb") == 0) return CC64_AE;
    if (strcmp(name, "e") == 0 || strcmp(name, "z") == 0) return CC64_E;
    if (strcmp(name, "ne") == 0 || strcmp(name, "nz") == 0) return CC64_NE;
    if (strcmp(name, "be") == 0 || strcmp(name, "na") == 0) return CC64_BE;
    if (strcmp(name, "a") == 0 || strcmp(name, "nbe") == 0) return CC64_A;
    if (strcmp(name, "s") == 0) return CC64_S;
    if (strcmp(name, "ns") == 0) return CC64_NS;
    if (strcmp(name, "p") == 0 || strcmp(name, "pe") == 0) return CC64_P;
    if (strcmp(name, "np") == 0 || strcmp(name, "po") == 0) return CC64_NP;
    if (strcmp(name, "l") == 0 || strcmp(name, "nge") == 0) return CC64_L;
    if (strcmp(name, "ge") == 0 || strcmp(name, "nl") == 0) return CC64_GE;
    if (strcmp(name, "le") == 0 || strcmp(name, "ng") == 0) return CC64_LE;
    if (strcmp(name, "g") == 0 || strcmp(name, "nle") == 0) return CC64_G;
    return -1;
}

static const char* codegen64_asm_constraint_name(const char* constraint)
{
    if (!constraint) return NULL;
    while (*constraint == '=' || *constraint == '+' || *constraint == '&') {
        ++constraint;
    }
    return constraint;
}

static bool codegen64_asm_constraint_is_port(const char* constraint)
{
    const char* name = codegen64_asm_constraint_name(constraint);
    return name && strcmp(name, "Nd") == 0;
}

static int codegen64_asm_register_for_operand(const char* constraint,
                                              Expr* expression)
{
    int64_t value;
    const char* name = codegen64_asm_constraint_name(constraint);
    if (expression && expression->kind == EXPR_IDENT &&
        expression->ident_decl && expression->ident_decl->kind == DECL_VAR &&
        expression->ident_decl->var_register_name && name &&
        (strcmp(name, "r") == 0 || strcmp(name, "X") == 0 ||
         strcmp(name, "g") == 0)) {
        char fixed_constraint[40];
        int written = snprintf(fixed_constraint, sizeof(fixed_constraint),
                               "{%s}",
                               expression->ident_decl->var_register_name);
        if (written < 0 || (size_t)written >= sizeof(fixed_constraint)) {
            return -1;
        }
        return codegen64_asm_register(fixed_constraint);
    }
    if (!codegen64_asm_constraint_is_port(constraint)) {
        return codegen64_asm_register(constraint);
    }
    if (expression && expr_eval_integer_constant(expression, &value) &&
        value >= 0 && value <= 255) {
        return -2;  /* The Nd alternative is an 8-bit port immediate. */
    }
    return RDX;      /* Non-constant and out-of-range ports use %dx. */
}

static int codegen64_asm_operand_register(const AsmOperand* operand)
{
    if (!operand) return -1;
    if (operand->assigned_gpr >= 64 && operand->assigned_gpr < 80) {
        return operand->assigned_gpr;
    }
    switch (operand->assigned_gpr) {
        case 0: return RAX;
        case 1: return RBX;
        case 2: return RCX;
        case 3: return RDX;
        case 4: return RSI;
        case 5: return RDI;
        case 6: return R10;
        case 8: return R8;
        case 9: return R9;
        case 11: return R11;
        case -2: return -1;
        default:
            return codegen64_asm_register_for_operand(operand->constraint,
                                                      operand->expr);
    }
}

static bool codegen64_asm_is_xmm_register(int reg) {
    return reg >= 64 && reg < 80;
}

static int codegen64_asm_xmm_operand_width(const AsmOperand* operand) {
    return operand && operand->expr && operand->expr->type &&
           operand->expr->type->kind == TYPE_FLOAT ? 4 : 8;
}

static const char* codegen64_asm_register_name(int reg)
{
    static const char* const xmm_names[] = {
        "%xmm0", "%xmm1", "%xmm2", "%xmm3", "%xmm4", "%xmm5",
        "%xmm6", "%xmm7", "%xmm8", "%xmm9", "%xmm10", "%xmm11",
        "%xmm12", "%xmm13", "%xmm14", "%xmm15"
    };
    if (reg >= 64 && reg < 80) return xmm_names[reg - 64];
    switch (reg) {
        case RAX: return "%rax";
        case RCX: return "%rcx";
        case RDX: return "%rdx";
        case RBX: return "%rbx";
        case RSP: return "%rsp";
        case RBP: return "%rbp";
        case RSI: return "%rsi";
        case RDI: return "%rdi";
        case R8: return "%r8";
        case R9: return "%r9";
        case R10: return "%r10";
        case R11: return "%r11";
        default: return NULL;
    }
}

static const char* codegen64_asm_register_name_width(int reg, char modifier)
{
    if (reg >= 64 && reg < 80) {
        return modifier ? NULL : codegen64_asm_register_name(reg);
    }
    if (!modifier) return codegen64_asm_register_name(reg);
    if (modifier == 'q') return codegen64_asm_register_name(reg);
    if (modifier == 'b') {
        switch (reg) {
            case RAX: return "%al";
            case RCX: return "%cl";
            case RDX: return "%dl";
            case RBX: return "%bl";
            case RSP: return "%spl";
            case RBP: return "%bpl";
            case RSI: return "%sil";
            case RDI: return "%dil";
            case R8: return "%r8b";
            case R9: return "%r9b";
            case R10: return "%r10b";
            case R11: return "%r11b";
            default: return NULL;
        }
    }
    if (modifier == 'w') {
        switch (reg) {
            case RAX: return "%ax";
            case RCX: return "%cx";
            case RDX: return "%dx";
            case RBX: return "%bx";
            case RSP: return "%sp";
            case RBP: return "%bp";
            case RSI: return "%si";
            case RDI: return "%di";
            case R8: return "%r8w";
            case R9: return "%r9w";
            case R10: return "%r10w";
            case R11: return "%r11w";
            default: return NULL;
        }
    }
    if (modifier == 'k') {
        switch (reg) {
            case RAX: return "%eax";
            case RCX: return "%ecx";
            case RDX: return "%edx";
            case RBX: return "%ebx";
            case RSP: return "%esp";
            case RBP: return "%ebp";
            case RSI: return "%esi";
            case RDI: return "%edi";
            case R8: return "%r8d";
            case R9: return "%r9d";
            case R10: return "%r10d";
            case R11: return "%r11d";
            default: return NULL;
        }
    }
    return NULL;
}

static bool codegen64_asm_memory_operand(const AsmOperand* operand) {
    const char* name = operand
        ? codegen64_asm_constraint_name(operand->constraint) : NULL;
    return name && strcmp(name, "m") == 0;
}

static bool codegen64_asm_memory_frame_offset(const AsmOperand* operand,
                                              int* offset_out) {
    Decl* declaration;
    Expr* expression = operand ? operand->expr : NULL;
    if (!expression || expression->kind != EXPR_IDENT || !offset_out) {
        return false;
    }
    declaration = expression->ident_decl;
    if (!declaration ||
        (declaration->kind != DECL_PARAM &&
         (declaration->kind != DECL_VAR || declaration->var_is_global ||
          declaration->var_is_static_local || declaration->var_is_thread_local)) ||
        (declaration->type && declaration->type->is_reference) ||
        declaration->var_register_name) {
        return false;
    }
    *offset_out = declaration->var_offset;
    return true;
}

static bool codegen64_asm_memory_needs_address_register(
    const AsmOperand* operand) {
    int offset;
    return !codegen64_asm_memory_frame_offset(operand, &offset);
}

static char* codegen64_asm_memory_text(const AsmOperand* operand,
                                      SourceLoc loc) {
    char buffer[48];
    int offset;
    int written;
    int address_register;
    const char* register_name;
    char* text;
    if (codegen64_asm_memory_frame_offset(operand, &offset)) {
        written = snprintf(buffer, sizeof(buffer), "%d(%%rbp)", offset);
    } else {
        address_register = codegen64_asm_operand_register(operand);
        register_name = codegen64_asm_register_name(address_register);
        if (!register_name) {
            rcc_error(loc,
                      "AMD64 inline asm memory operand has no address register");
            return NULL;
        }
        written = snprintf(buffer, sizeof(buffer), "(%s)", register_name);
    }
    if (written < 0 || (size_t)written >= sizeof(buffer)) {
        rcc_error(loc, "AMD64 inline asm memory operand is too large");
        return NULL;
    }
    text = rcc_alloc((size_t)written + 1u);
    memcpy(text, buffer, (size_t)written + 1u);
    return text;
}

static void codegen64_asm_free_memory_texts(char** texts, int count) {
    if (!texts) return;
    for (int index = 0; index < count; ++index) rcc_free(texts[index]);
    rcc_free(texts);
}

static bool codegen64_asm_parse_register_width(const char* text, size_t length,
                                               int* reg, int* width)
{
    if (!text || !reg || !width) return false;
    if (length > 0u && text[0] == '%') {
        ++text;
        --length;
    }
    if (length == 2u && strncmp(text, "al", 2u) == 0) {
        *reg = RAX; *width = 1; return true;
    }
    if (length == 2u && strncmp(text, "cl", 2u) == 0) {
        *reg = RCX; *width = 1; return true;
    }
    if (length == 2u && strncmp(text, "dl", 2u) == 0) {
        *reg = RDX; *width = 1; return true;
    }
    if (length == 2u && strncmp(text, "bl", 2u) == 0) {
        *reg = RBX; *width = 1; return true;
    }
    if (length == 3u && strncmp(text, "spl", 3u) == 0) {
        *reg = RSP; *width = 1; return true;
    }
    if (length == 3u && strncmp(text, "bpl", 3u) == 0) {
        *reg = RBP; *width = 1; return true;
    }
    if (length == 3u && strncmp(text, "sil", 3u) == 0) {
        *reg = RSI; *width = 1; return true;
    }
    if (length == 3u && strncmp(text, "dil", 3u) == 0) {
        *reg = RDI; *width = 1; return true;
    }
    if (length == 4u && strncmp(text, "r10b", 4u) == 0) {
        *reg = R10; *width = 1; return true;
    }
    if (length == 2u && strncmp(text, "ax", 2u) == 0) {
        *reg = RAX; *width = 2; return true;
    }
    if (length == 2u && strncmp(text, "cx", 2u) == 0) {
        *reg = RCX; *width = 2; return true;
    }
    if (length == 2u && strncmp(text, "dx", 2u) == 0) {
        *reg = RDX; *width = 2; return true;
    }
    if (length == 2u && strncmp(text, "bx", 2u) == 0) {
        *reg = RBX; *width = 2; return true;
    }
    if (length == 2u && strncmp(text, "sp", 2u) == 0) {
        *reg = RSP; *width = 2; return true;
    }
    if (length == 2u && strncmp(text, "bp", 2u) == 0) {
        *reg = RBP; *width = 2; return true;
    }
    if (length == 2u && strncmp(text, "si", 2u) == 0) {
        *reg = RSI; *width = 2; return true;
    }
    if (length == 2u && strncmp(text, "di", 2u) == 0) {
        *reg = RDI; *width = 2; return true;
    }
    if (length == 4u && strncmp(text, "r10w", 4u) == 0) {
        *reg = R10; *width = 2; return true;
    }
    if (length == 3u && strncmp(text, "eax", 3u) == 0) {
        *reg = RAX; *width = 4; return true;
    }
    if (length == 3u && strncmp(text, "ecx", 3u) == 0) {
        *reg = RCX; *width = 4; return true;
    }
    if (length == 3u && strncmp(text, "edx", 3u) == 0) {
        *reg = RDX; *width = 4; return true;
    }
    if (length == 3u && strncmp(text, "ebx", 3u) == 0) {
        *reg = RBX; *width = 4; return true;
    }
    if (length == 3u && strncmp(text, "esp", 3u) == 0) {
        *reg = RSP; *width = 4; return true;
    }
    if (length == 3u && strncmp(text, "ebp", 3u) == 0) {
        *reg = RBP; *width = 4; return true;
    }
    if (length == 3u && strncmp(text, "esi", 3u) == 0) {
        *reg = RSI; *width = 4; return true;
    }
    if (length == 3u && strncmp(text, "edi", 3u) == 0) {
        *reg = RDI; *width = 4; return true;
    }
    if (length == 4u && strncmp(text, "r10d", 4u) == 0) {
        *reg = R10; *width = 4; return true;
    }
    if (length == 3u && strncmp(text, "rax", 3u) == 0) {
        *reg = RAX; *width = 8; return true;
    }
    if (length == 3u && strncmp(text, "rcx", 3u) == 0) {
        *reg = RCX; *width = 8; return true;
    }
    if (length == 3u && strncmp(text, "rdx", 3u) == 0) {
        *reg = RDX; *width = 8; return true;
    }
    if (length == 3u && strncmp(text, "rbx", 3u) == 0) {
        *reg = RBX; *width = 8; return true;
    }
    if (length == 3u && strncmp(text, "rsp", 3u) == 0) {
        *reg = RSP; *width = 8; return true;
    }
    if (length == 3u && strncmp(text, "rbp", 3u) == 0) {
        *reg = RBP; *width = 8; return true;
    }
    if (length == 3u && strncmp(text, "rsi", 3u) == 0) {
        *reg = RSI; *width = 8; return true;
    }
    if (length == 3u && strncmp(text, "rdi", 3u) == 0) {
        *reg = RDI; *width = 8; return true;
    }
    if (length == 3u && strncmp(text, "r10", 3u) == 0) {
        *reg = R10; *width = 8; return true;
    }
    {
        static const char* const extended_names[8][4] = {
            {"r8b", "r8w", "r8d", "r8"},
            {"r9b", "r9w", "r9d", "r9"},
            {"r10b", "r10w", "r10d", "r10"},
            {"r11b", "r11w", "r11d", "r11"},
            {"r12b", "r12w", "r12d", "r12"},
            {"r13b", "r13w", "r13d", "r13"},
            {"r14b", "r14w", "r14d", "r14"},
            {"r15b", "r15w", "r15d", "r15"}
        };
        static const int widths[4] = {1, 2, 4, 8};
        for (int reg_index = 0; reg_index < 8; ++reg_index) {
            for (int width_index = 0; width_index < 4; ++width_index) {
                size_t name_length = strlen(
                    extended_names[reg_index][width_index]);
                if (length == name_length &&
                    strncmp(text, extended_names[reg_index][width_index],
                            name_length) == 0) {
                    *reg = R8 + reg_index;
                    *width = widths[width_index];
                    return true;
                }
            }
        }
    }
    return false;
}

static bool codegen64_asm_parse_immediate_width(const char* text,
                                                size_t length, int width,
                                                uint64_t* value) {
    char immediate_text[128];
    char* end;
    unsigned long long parsed;
    unsigned long long maximum;
    long long minimum;
    if (!text || length <= 1u || length >= sizeof(immediate_text) ||
        text[0] != '$' || !value) return false;
    switch (width) {
        case 1: maximum = UINT8_MAX; minimum = INT8_MIN; break;
        case 2: maximum = UINT16_MAX; minimum = INT16_MIN; break;
        case 4: maximum = UINT32_MAX; minimum = INT32_MIN; break;
        case 8: maximum = ULLONG_MAX; minimum = LLONG_MIN; break;
        default: return false;
    }
    memcpy(immediate_text, text + 1u, length - 1u);
    immediate_text[length - 1u] = '\0';
    errno = 0;
    if (immediate_text[0] == '-') {
        long long signed_value = strtoll(immediate_text, &end, 0);
        if (errno == ERANGE || end == immediate_text || *end != '\0' ||
            signed_value < minimum) return false;
        *value = (uint64_t)signed_value;
        return true;
    }
    parsed = strtoull(immediate_text, &end, 0);
    if (errno == ERANGE || end == immediate_text || *end != '\0' ||
        parsed > maximum) return false;
    *value = (uint64_t)parsed;
    return true;
}

static bool codegen64_asm_parse_memory(const char* text, size_t length,
                                       int* base, int32_t* displacement)
{
    size_t open = 0u;
    size_t register_begin;
    size_t register_length;
    char offset_text[64];
    char* end;
    long long offset = 0;
    int register_width;
    while (open < length && text[open] != '(') ++open;
    if (open == length || length < open + 4u || text[length - 1u] != ')') {
        return false;
    }
    register_begin = open + 1u;
    register_length = length - register_begin - 1u;
    while (register_begin < length - 1u &&
           (text[register_begin] == ' ' || text[register_begin] == '\t')) {
        ++register_begin;
        --register_length;
    }
    while (register_length > 0u &&
           (text[register_begin + register_length - 1u] == ' ' ||
            text[register_begin + register_length - 1u] == '\t')) {
        --register_length;
    }
    if (!codegen64_asm_parse_register_width(text + register_begin,
            register_length, base, &register_width) || register_width != 8) {
        return false;
    }
    while (open > 0u && (text[open - 1u] == ' ' || text[open - 1u] == '\t')) {
        --open;
    }
    if (open > 0u) {
        size_t offset_length = open;
        if (offset_length >= sizeof(offset_text)) return false;
        memcpy(offset_text, text, offset_length);
        offset_text[offset_length] = '\0';
        end = NULL;
        offset = strtoll(offset_text, &end, 0);
        if (end == offset_text || *end != '\0' ||
            offset < INT32_MIN || offset > INT32_MAX) return false;
    }
    *displacement = (int32_t)offset;
    return true;
}

static bool codegen64_asm_parse_segment_absolute_memory(
    const char* text, size_t length, uint8_t* segment_prefix,
    int32_t* displacement)
{
    char offset_text[64];
    char* end;
    long long offset;
    size_t offset_length;

    if (!text || !segment_prefix || !displacement || length <= 4u ||
        text[0] != '%') return false;
    if (length >= 4u && memcmp(text, "%fs:", 4u) == 0) {
        *segment_prefix = 0x64u;
    } else if (length >= 4u && memcmp(text, "%gs:", 4u) == 0) {
        *segment_prefix = 0x65u;
    } else {
        return false;
    }

    offset_length = length - 4u;
    if (offset_length == 0u || offset_length >= sizeof(offset_text)) {
        return false;
    }
    memcpy(offset_text, text + 4u, offset_length);
    offset_text[offset_length] = '\0';
    errno = 0;
    offset = strtoll(offset_text, &end, 0);
    if (errno == ERANGE || end == offset_text || *end != '\0' ||
        offset < INT32_MIN || offset > INT32_MAX) return false;
    *displacement = (int32_t)offset;
    return true;
}

static void codegen64_asm_emit_segment_absolute_memory(
    Module* mod, uint8_t segment_prefix, int destination,
    int32_t displacement)
{
    emit_byte(mod, segment_prefix);
    emit_rex(mod, true, destination, 0, 0);
    emit_byte(mod, 0x8B);
    emit_byte(mod, modrm64(0, destination, 4));
    emit_byte(mod, 0x25); /* no base or index, followed by disp32 */
    emit_dword(mod, (uint32_t)displacement);
}

static void codegen64_asm_emit_modrm_memory(Module* mod, int reg, int base,
                                            int32_t displacement)
{
    int mode;
    int low_base = base & 7;
    bool sib = low_base == 4;
    if (displacement == 0 && low_base != 5) mode = 0;
    else if (displacement >= INT8_MIN && displacement <= INT8_MAX) mode = 1;
    else mode = 2;
    if (mode == 0 && low_base == 5) mode = 1;
    emit_byte(mod, modrm64(mode, reg, sib ? 4 : low_base));
    if (sib) emit_byte(mod, 0x20 | low_base);
    if (mode == 1) emit_byte(mod, (uint8_t)displacement);
    else if (mode == 2) emit_dword(mod, (uint32_t)displacement);
}

static bool codegen64_asm_parse_vector_register(const char* text,
                                                size_t length, int* reg,
                                                int* width) {
    unsigned index;
    size_t prefix_length;
    if (!text || !reg || !width) return false;
    if (length > 0u && text[0] == '%') {
        ++text;
        --length;
    }
    if (length >= 4u && memcmp(text, "xmm", 3u) == 0) {
        prefix_length = 3u;
        *width = 16;
    } else if (length >= 4u && memcmp(text, "ymm", 3u) == 0) {
        prefix_length = 3u;
        *width = 32;
    } else {
        return false;
    }
    if (length == prefix_length + 1u &&
        text[prefix_length] >= '0' && text[prefix_length] <= '9') {
        index = (unsigned)(text[prefix_length] - '0');
    } else if (length == prefix_length + 2u &&
               text[prefix_length] == '1' &&
               text[prefix_length + 1u] >= '0' &&
               text[prefix_length + 1u] <= '5') {
        index = 10u + (unsigned)(text[prefix_length + 1u] - '0');
    } else {
        return false;
    }
    *reg = (int)index;
    return true;
}

static bool codegen64_asm_emit_scalar_sse(Module* mod, const char* text,
                                          size_t length) {
    typedef struct ScalarSseInstruction {
        const char* name;
        uint8_t prefix;
        uint8_t opcode;
        bool move;
    } ScalarSseInstruction;
    static const ScalarSseInstruction instructions[] = {
        {"movss", 0xF3, 0x10, true}, {"movsd", 0xF2, 0x10, true},
        {"addss", 0xF3, 0x58, false}, {"addsd", 0xF2, 0x58, false},
        {"subss", 0xF3, 0x5C, false}, {"subsd", 0xF2, 0x5C, false},
        {"mulss", 0xF3, 0x59, false}, {"mulsd", 0xF2, 0x59, false},
        {"divss", 0xF3, 0x5E, false}, {"divsd", 0xF2, 0x5E, false}
    };
    size_t mnemonic_length = 0u;
    size_t source_begin;
    size_t source_length;
    size_t destination_begin;
    size_t destination_length;
    size_t comma;
    int source_register = -1;
    int source_width = 0;
    int destination_register = -1;
    int destination_width = 0;
    int base = -1;
    int32_t displacement = 0;
    const ScalarSseInstruction* instruction = NULL;

    while (mnemonic_length < length && text[mnemonic_length] != ' ' &&
           text[mnemonic_length] != '\t') {
        ++mnemonic_length;
    }
    for (size_t index = 0u;
         index < sizeof(instructions) / sizeof(instructions[0]); ++index) {
        if (mnemonic_length == strlen(instructions[index].name) &&
            memcmp(text, instructions[index].name, mnemonic_length) == 0) {
            instruction = &instructions[index];
            break;
        }
    }
    if (!instruction || mnemonic_length == length) return false;
    source_begin = mnemonic_length;
    while (source_begin < length &&
           (text[source_begin] == ' ' || text[source_begin] == '\t')) {
        ++source_begin;
    }
    comma = source_begin;
    while (comma < length && text[comma] != ',') ++comma;
    if (comma == length) return false;
    source_length = comma - source_begin;
    while (source_length > 0u &&
           (text[source_begin + source_length - 1u] == ' ' ||
            text[source_begin + source_length - 1u] == '\t')) {
        --source_length;
    }
    destination_begin = comma + 1u;
    while (destination_begin < length &&
           (text[destination_begin] == ' ' ||
            text[destination_begin] == '\t')) {
        ++destination_begin;
    }
    destination_length = length - destination_begin;
    while (destination_length > 0u &&
           (text[destination_begin + destination_length - 1u] == ' ' ||
            text[destination_begin + destination_length - 1u] == '\t')) {
        --destination_length;
    }

    bool source_is_register = codegen64_asm_parse_vector_register(
        text + source_begin, source_length, &source_register, &source_width);
    if (source_is_register && source_width != 16) return false;
    bool destination_is_register = codegen64_asm_parse_vector_register(
        text + destination_begin, destination_length,
        &destination_register, &destination_width);
    if (destination_is_register && destination_width != 16) return false;
    bool source_is_memory = !source_is_register &&
        codegen64_asm_parse_memory(text + source_begin, source_length,
                                   &base, &displacement);

    if (instruction->move) {
        if (destination_is_register && source_is_register) {
            emit64_sse128_reg(mod, destination_register, source_register,
                              instruction->prefix, instruction->opcode);
            return true;
        }
        if (destination_is_register && source_is_memory) {
            emit64_sse128_memory(mod, destination_register, base,
                                 displacement, instruction->prefix,
                                 instruction->opcode);
            return true;
        }
        if (!destination_is_register && source_is_register &&
            codegen64_asm_parse_memory(text + destination_begin,
                                       destination_length, &base,
                                       &displacement)) {
            emit64_sse128_memory(mod, source_register, base, displacement,
                                 instruction->prefix, 0x11);
            return true;
        }
        return false;
    }
    if (!destination_is_register) return false;
    if (source_is_register) {
        emit64_sse128_reg(mod, destination_register, source_register,
                          instruction->prefix, instruction->opcode);
        return true;
    }
    if (source_is_memory) {
        emit64_sse128_memory(mod, destination_register, base, displacement,
                             instruction->prefix, instruction->opcode);
        return true;
    }
    return false;
}

static bool codegen64_asm_emit_vector_move(Module* mod, const char* text,
                                           size_t length) {
    size_t mnemonic_length;
    size_t comma;
    size_t first_begin;
    size_t first_length;
    size_t second_begin;
    size_t second_length;
    size_t cursor;
    int first_register;
    int first_width;
    int second_register;
    int second_width;
    int vector_register;
    int base;
    int32_t displacement;
    bool avx;
    bool load;
    uint8_t opcode;

    if (length >= 8u && memcmp(text, "vmovdqu", 7u) == 0 &&
        (text[7] == ' ' || text[7] == '\t')) {
        avx = true;
        mnemonic_length = 7u;
    } else if (length >= 7u && memcmp(text, "movdqu", 6u) == 0 &&
               (text[6] == ' ' || text[6] == '\t')) {
        avx = false;
        mnemonic_length = 6u;
    } else {
        return false;
    }
    cursor = mnemonic_length;
    while (cursor < length && (text[cursor] == ' ' || text[cursor] == '\t')) {
        ++cursor;
    }
    first_begin = cursor;
    comma = first_begin;
    while (comma < length && text[comma] != ',') ++comma;
    if (comma == length) return false;
    first_length = comma - first_begin;
    while (first_length > 0u &&
           (text[first_begin + first_length - 1u] == ' ' ||
            text[first_begin + first_length - 1u] == '\t')) {
        --first_length;
    }
    second_begin = comma + 1u;
    while (second_begin < length &&
           (text[second_begin] == ' ' || text[second_begin] == '\t')) {
        ++second_begin;
    }
    second_length = length - second_begin;
    while (second_length > 0u &&
           (text[second_begin + second_length - 1u] == ' ' ||
            text[second_begin + second_length - 1u] == '\t')) {
        --second_length;
    }

    if (codegen64_asm_parse_vector_register(text + first_begin,
                                             first_length, &first_register,
                                             &first_width) &&
        codegen64_asm_parse_memory(text + second_begin, second_length,
                                   &base, &displacement)) {
        load = false;
        vector_register = first_register;
        if (first_width != (avx ? 32 : 16)) return false;
    } else if (codegen64_asm_parse_memory(text + first_begin, first_length,
                                          &base, &displacement) &&
               codegen64_asm_parse_vector_register(
                   text + second_begin, second_length, &second_register,
                   &second_width)) {
        load = true;
        vector_register = second_register;
        if (second_width != (avx ? 32 : 16)) return false;
    } else {
        return false;
    }

    opcode = load ? 0x6Fu : 0x7Fu;
    if (avx) {
        uint8_t vex_r = vector_register >= 8 ? 0u : 0x80u;
        uint8_t vex_b = base >= 8 ? 0u : 0x20u;
        emit_byte(mod, 0xC4u);
        emit_byte(mod, (uint8_t)(vex_r | 0x40u | vex_b | 0x01u));
        emit_byte(mod, 0x7Eu); /* 256-bit, F3 prefix, reserved vvvv */
    } else {
        emit_byte(mod, 0xF3u);
        emit_rex(mod, false, vector_register, 0, base);
        emit_byte(mod, 0x0Fu);
    }
    emit_byte(mod, opcode);
    codegen64_asm_emit_modrm_memory(mod, vector_register, base,
                                    displacement);
    return true;
}

static bool codegen64_asm_parse_control_register(const char* text,
                                                 size_t length, int* control)
{
    if (!text || !control) return false;
    if (length > 0u && text[0] == '%') {
        ++text;
        --length;
    }
    if (length != 3u || text[0] != 'c' || text[1] != 'r' ||
        text[2] < '0' || text[2] > '4') return false;
    *control = text[2] - '0';
    return true;
}

static bool codegen64_asm_parse_io_register(const char* text, size_t length,
                                            int* reg, int* width)
{
    if (!text || !reg || !width) return false;
    if (length > 0u && text[0] == '%') {
        ++text;
        --length;
    }
    if (length == 2u && strncmp(text, "al", 2u) == 0) {
        *reg = RAX; *width = 1; return true;
    }
    if (length == 2u && strncmp(text, "ax", 2u) == 0) {
        *reg = RAX; *width = 2; return true;
    }
    if (length == 3u && strncmp(text, "eax", 3u) == 0) {
        *reg = RAX; *width = 4; return true;
    }
    if (length == 2u && strncmp(text, "dx", 2u) == 0) {
        *reg = RDX; *width = 2; return true;
    }
    if (length == 3u && strncmp(text, "edx", 3u) == 0) {
        *reg = RDX; *width = 4; return true;
    }
    return false;
}

static bool codegen64_asm_parse_port(const char* text, size_t length,
                                     bool* immediate, uint8_t* value)
{
    char operand[64];
    char* end;
    long long parsed;
    int reg;
    int width;
    if (!text || !immediate || !value || length == 0u) return false;
    if (length < sizeof(operand) && text[0] == '$') {
        memcpy(operand, text, length);
        operand[length] = '\0';
        parsed = strtoll(operand + 1, &end, 0);
        if (length < 2u || end == operand + 1 || *end != '\0' ||
            parsed < 0 || parsed > 255) return false;
        *immediate = true;
        *value = (uint8_t)parsed;
        return true;
    }
    if (!codegen64_asm_parse_io_register(text, length, &reg, &width) ||
        reg != RDX || width != 2) return false;
    *immediate = false;
    *value = 0;
    return true;
}

static int codegen64_asm_format_immediate(char* buffer, size_t capacity,
                                         int64_t value, char modifier)
{
    if (modifier == 'n') {
        if (value > 0) {
            return snprintf(buffer, capacity, "%lld", (long long)-value);
        }
        if (value < 0) {
            uint64_t magnitude = (uint64_t)(-(value + 1)) + UINT64_C(1);
            return snprintf(buffer, capacity, "%llu",
                            (unsigned long long)magnitude);
        }
        return snprintf(buffer, capacity, "0");
    }
    return snprintf(buffer, capacity, modifier == 'c' ? "%lld" : "$%lld",
                    (long long)value);
}

static char* codegen64_asm_expand_template(const char* source,
                                            const int* registers,
                                            const int64_t* immediate_values,
                                            const bool* immediate_flags,
                                            const char* const* memory_texts,
                                            const bool* memory_flags,
                                            int operand_count, SourceLoc loc)
{
    size_t source_length;
    size_t capacity;
    char* expanded;
    size_t read = 0u;
    size_t write = 0u;

    if (!source) source = "";
    source_length = strlen(source);
    if (operand_count < 0 ||
        (size_t)operand_count >
            (SIZE_MAX - source_length - 1u) / 24u) {
        rcc_fatal("AMD64 inline asm template is too large");
        return NULL;
    }
    capacity = source_length + (size_t)operand_count * 24u + 1u;
    expanded = rcc_alloc(capacity);
    while (source[read]) {
        const char* name;
        if (source[read] != '%') {
            expanded[write++] = source[read++];
            continue;
        }
        if (source[read + 1u] == '%') {
            expanded[write++] = '%';
            read += 2u;
            continue;
        }
        char modifier = 0;
        size_t index_start = read + 1u;
        if (source[index_start] == 'b' || source[index_start] == 'w' ||
            source[index_start] == 'k' || source[index_start] == 'q' ||
            source[index_start] == 'c' || source[index_start] == 'n') {
            modifier = source[index_start++];
        }
        if (source[index_start] < '0' || source[index_start] > '9') {
            rcc_error(loc, "inline asm placeholder must be %% or %%N");
            rcc_free(expanded);
            return NULL;
        }
        {
            uint64_t index = 0u;
            size_t digit = index_start;
            while (source[digit] >= '0' && source[digit] <= '9') {
                if (index > (UINT64_MAX - 9u) / 10u) {
                    index = UINT64_MAX;
                    break;
                }
                index = index * 10u + (uint64_t)(source[digit] - '0');
                ++digit;
            }
            if (index >= (uint64_t)operand_count) {
                rcc_error(loc,
                          "AMD64 inline asm operand placeholder index is out of range");
                rcc_free(expanded);
                return NULL;
            }
            if (memory_flags && memory_flags[(size_t)index]) {
                const char* memory_text = memory_texts
                    ? memory_texts[(size_t)index] : NULL;
                if (modifier) {
                    rcc_error(loc,
                              "inline asm register/immediate modifier requires a non-memory operand");
                    rcc_free(expanded);
                    return NULL;
                }
                if (!memory_text) {
                    rcc_error(loc,
                              "AMD64 inline asm memory operand has no address");
                    rcc_free(expanded);
                    return NULL;
                }
                while (*memory_text) expanded[write++] = *memory_text++;
                read = digit;
                continue;
            }
            if (immediate_flags && immediate_flags[(size_t)index]) {
                char immediate[32];
                if (modifier == 'q') {
                    rcc_error(loc,
                              "inline asm %%qN register modifier requires a register operand");
                    rcc_free(expanded);
                    return NULL;
                }
                int written = codegen64_asm_format_immediate(
                    immediate, sizeof(immediate), immediate_values[index],
                    modifier);
                if (written < 0 || (size_t)written >= sizeof(immediate)) {
                    rcc_error(loc,
                              "AMD64 inline asm immediate operand is too large");
                    rcc_free(expanded);
                    return NULL;
                }
                for (int character = 0; character < written; ++character) {
                    expanded[write++] = immediate[character];
                }
                read = digit;
                continue;
            }
            if (modifier == 'c' || modifier == 'n') {
                rcc_error(loc, modifier == 'c'
                    ? "inline asm %%cN modifier requires a constant operand"
                    : "inline asm %%nN modifier requires a constant operand");
                rcc_free(expanded);
                return NULL;
            }
            if (!registers || !(name = codegen64_asm_register_name_width(
                    registers[(size_t)index], modifier))) {
                rcc_error(loc,
                          "AMD64 inline asm placeholder width is not available for this register");
                rcc_free(expanded);
                return NULL;
            }
            while (*name) expanded[write++] = *name++;
            read = digit;
        }
    }
    expanded[write] = '\0';
    return expanded;
}

static bool codegen64_asm_no_operands(const char* text, size_t length,
                                       const char* mnemonic)
{
    size_t mnemonic_length = strlen(mnemonic);
    return length == mnemonic_length &&
           strncmp(text, mnemonic, mnemonic_length) == 0;
}

static bool codegen64_asm_emit_string_instruction(Module* mod,
                                                   const char* text,
                                                   size_t length,
                                                   bool repeat)
{
    uint8_t opcode;
    int width = 4;
    bool recognized = false;

    if (length == 5u && memcmp(text, "movsb", 5u) == 0) {
        opcode = 0xA4;
        width = 1;
        recognized = true;
    } else if ((length == 5u && memcmp(text, "movsw", 5u) == 0) ||
               (length == 5u && memcmp(text, "movsl", 5u) == 0) ||
               (length == 5u && memcmp(text, "movsd", 5u) == 0) ||
               (length == 5u && memcmp(text, "movsq", 5u) == 0)) {
        opcode = 0xA5;
        width = text[4] == 'w' ? 2 : text[4] == 'q' ? 8 : 4;
        recognized = true;
    } else if (length == 5u && memcmp(text, "stosb", 5u) == 0) {
        opcode = 0xAA;
        width = 1;
        recognized = true;
    } else if ((length == 5u && memcmp(text, "stosw", 5u) == 0) ||
               (length == 5u && memcmp(text, "stosl", 5u) == 0) ||
               (length == 5u && memcmp(text, "stosd", 5u) == 0) ||
               (length == 5u && memcmp(text, "stosq", 5u) == 0)) {
        opcode = 0xAB;
        width = text[4] == 'w' ? 2 : text[4] == 'q' ? 8 : 4;
        recognized = true;
    }
    if (!recognized) return false;
    if (repeat) emit_byte(mod, 0xF3);
    if (width == 2) emit_byte(mod, 0x66);
    if (width == 8) emit_byte(mod, 0x48);
    emit_byte(mod, opcode);
    return true;
}

static bool codegen64_asm_parse_int(const char* text, size_t length,
                                    uint8_t* immediate_out)
{
    char operand[64];
    char* end;
    long long parsed;
    size_t cursor = 3u;
    size_t operand_length;

    if (length < 4u || strncmp(text, "int", 3u) != 0 ||
        (text[3] != ' ' && text[3] != '\t')) return false;
    while (cursor < length && (text[cursor] == ' ' || text[cursor] == '\t')) {
        ++cursor;
    }
    operand_length = length - cursor;
    while (operand_length > 0u &&
           (text[cursor + operand_length - 1u] == ' ' ||
            text[cursor + operand_length - 1u] == '\t')) {
        --operand_length;
    }
    if (operand_length < 2u || operand_length >= sizeof(operand)) return false;
    memcpy(operand, text + cursor, operand_length);
    operand[operand_length] = '\0';
    if (operand[0] != '$' || !operand[1]) return false;
    parsed = strtoll(operand + 1, &end, 0);
    if (end == operand + 1 || *end != '\0' || parsed < -128 ||
        parsed > 255) return false;
    *immediate_out = (uint8_t)parsed;
    return true;
}

static bool codegen64_asm_emit_mov(Module* mod, const char* text,
                                   size_t length)
{
    size_t cursor = 3u;
    size_t comma;
    size_t source_begin;
    size_t source_length;
    size_t destination_begin;
    size_t destination_length;
    int source;
    int destination;
    int source_width;
    int destination_width;
    int source_control;
    int destination_control;
    int32_t displacement;
    uint64_t immediate_value;
    int mnemonic_width = 0;
    uint8_t segment_prefix;

    if (length < 4u || strncmp(text, "mov", 3u) != 0) return false;
    if (length >= 5u && (text[4] == ' ' || text[4] == '\t')) {
        switch (text[3]) {
            case 'b': mnemonic_width = 1; break;
            case 'w': mnemonic_width = 2; break;
            case 'l': mnemonic_width = 4; break;
            case 'q': mnemonic_width = 8; break;
            default: return false;
        }
        cursor = 4u;
    } else if (text[3] != ' ' && text[3] != '\t') {
        return false;
    }
    while (cursor < length && (text[cursor] == ' ' || text[cursor] == '\t')) {
        ++cursor;
    }
    source_begin = cursor;
    comma = source_begin;
    while (comma < length && text[comma] != ',') ++comma;
    if (comma == length) return false;
    source_length = comma - source_begin;
    while (source_length > 0u &&
           (text[source_begin + source_length - 1u] == ' ' ||
            text[source_begin + source_length - 1u] == '\t')) {
        --source_length;
    }
    destination_begin = comma + 1u;
    while (destination_begin < length &&
           (text[destination_begin] == ' ' || text[destination_begin] == '\t')) {
        ++destination_begin;
    }
    destination_length = length - destination_begin;
    while (destination_length > 0u &&
           (text[destination_begin + destination_length - 1u] == ' ' ||
            text[destination_begin + destination_length - 1u] == '\t')) {
        --destination_length;
    }
    if (codegen64_asm_parse_control_register(text + source_begin,
                                             source_length, &source_control) &&
        codegen64_asm_parse_register_width(text + destination_begin,
                                            destination_length, &destination,
                                            &destination_width)) {
        if (destination_width != 8 ||
            (mnemonic_width && mnemonic_width != 8)) return false;
        emit_rex(mod, false, source_control, 0, destination);
        emit_byte(mod, 0x0F);
        emit_byte(mod, 0x20);
        emit_byte(mod, modrm64(3, source_control, destination));
        return true;
    }
    if (codegen64_asm_parse_register_width(text + source_begin,
                                            source_length, &source,
                                            &source_width) &&
        codegen64_asm_parse_control_register(text + destination_begin,
                                             destination_length,
                                             &destination_control)) {
        if (source_width != 8 ||
            (mnemonic_width && mnemonic_width != 8)) return false;
        emit_rex(mod, false, destination_control, 0, source);
        emit_byte(mod, 0x0F);
        emit_byte(mod, 0x22);
        emit_byte(mod, modrm64(3, destination_control, source));
        return true;
    }
    if (codegen64_asm_parse_segment_absolute_memory(
            text + source_begin, source_length, &segment_prefix,
            &displacement) &&
        codegen64_asm_parse_register_width(text + destination_begin,
                                            destination_length, &destination,
                                            &destination_width)) {
        if (destination_width != 8 ||
            (mnemonic_width && mnemonic_width != destination_width)) {
            return false;
        }
        codegen64_asm_emit_segment_absolute_memory(
            mod, segment_prefix, destination, displacement);
        return true;
    }
    if (codegen64_asm_parse_register_width(text + source_begin,
                                            source_length, &source,
                                            &source_width) &&
        codegen64_asm_parse_memory(text + destination_begin,
                                   destination_length, &destination,
                                   &displacement)) {
        if (mnemonic_width && mnemonic_width != source_width) return false;
        if (source_width == 2) emit_byte(mod, 0x66);
        emit_rex(mod, source_width == 8, source, 0, destination);
        emit_byte(mod, source_width == 1 ? 0x88 : 0x89);
        codegen64_asm_emit_modrm_memory(mod, source, destination,
                                        displacement);
        return true;
    }
    if (codegen64_asm_parse_memory(text + source_begin, source_length,
                                   &source, &displacement) &&
        codegen64_asm_parse_register_width(text + destination_begin,
                                            destination_length, &destination,
                                            &destination_width)) {
        if (mnemonic_width && mnemonic_width != destination_width) {
            return false;
        }
        if (destination_width == 2) emit_byte(mod, 0x66);
        emit_rex(mod, destination_width == 8, destination, 0, source);
        emit_byte(mod, destination_width == 1 ? 0x8A : 0x8B);
        codegen64_asm_emit_modrm_memory(mod, destination, source,
                                        displacement);
        return true;
    }
    if (codegen64_asm_parse_register_width(text + destination_begin,
                                            destination_length, &destination,
                                            &destination_width) &&
        (!mnemonic_width || mnemonic_width == destination_width) &&
        codegen64_asm_parse_immediate_width(text + source_begin,
                                             source_length, destination_width,
                                             &immediate_value)) {
        if (destination_width == 1) {
            emit_rex(mod, false, 0, 0, destination);
            if (destination >= 4 && destination < 8) emit_byte(mod, 0x40);
            emit_byte(mod, (uint8_t)(0xB0 + (destination & 7)));
            emit_byte(mod, (uint8_t)immediate_value);
        } else {
            if (destination_width == 2) emit_byte(mod, 0x66);
            emit_rex(mod, destination_width == 8, 0, 0, destination);
            emit_byte(mod, (uint8_t)(0xB8 + (destination & 7)));
            if (destination_width == 2) {
                emit_word(mod, (uint16_t)immediate_value);
            } else {
                emit_dword(mod, (uint32_t)immediate_value);
                if (destination_width == 8) {
                    emit_dword(mod, (uint32_t)(immediate_value >> 32));
                }
            }
        }
        return true;
    }
    if (codegen64_asm_parse_memory(text + destination_begin,
                                    destination_length, &destination,
                                    &displacement) &&
        mnemonic_width == 8 &&
        codegen64_asm_parse_immediate_width(text + source_begin,
                                             source_length, 8,
                                             &immediate_value) &&
        (int64_t)immediate_value ==
            (int64_t)(int32_t)(uint32_t)immediate_value) {
        emit_rex(mod, true, 0, 0, destination);
        emit_byte(mod, 0xC7);
        codegen64_asm_emit_modrm_memory(mod, 0, destination, displacement);
        emit_dword(mod, (uint32_t)immediate_value);
        return true;
    }
    if (!codegen64_asm_parse_register_width(text + source_begin,
                                            source_length, &source,
                                            &source_width) ||
        !codegen64_asm_parse_register_width(text + destination_begin,
                                            destination_length, &destination,
                                            &destination_width) ||
        source_width != destination_width ||
        (mnemonic_width && mnemonic_width != source_width)) return false;
    if (source_width == 8) {
        emit64_mov_reg_reg(mod, destination, source);
    } else {
        if (source_width == 2) emit_byte(mod, 0x66);
        emit_rex(mod, false, source, 0, destination);
        emit_byte(mod, source_width == 1 ? 0x88 : 0x89);
        emit_byte(mod, modrm64(3, source, destination));
    }
    return true;
}

static bool codegen64_asm_emit_addl_immediate(Module* mod, const char* text,
                                              size_t length) {
    size_t cursor = 5u;
    size_t comma;
    size_t immediate_length;
    size_t destination_begin;
    size_t destination_length;
    uint64_t immediate;
    int destination;
    int destination_width;
    int32_t displacement;
    bool memory_destination;
    int opcode;
    if (length < cursor || memcmp(text, "addl ", cursor) != 0) return false;
    while (cursor < length && (text[cursor] == ' ' || text[cursor] == '\t')) {
        ++cursor;
    }
    comma = cursor;
    while (comma < length && text[comma] != ',') ++comma;
    if (comma == length) return false;
    immediate_length = comma - cursor;
    while (immediate_length > 0u &&
           (text[cursor + immediate_length - 1u] == ' ' ||
            text[cursor + immediate_length - 1u] == '\t')) {
        --immediate_length;
    }
    destination_begin = comma + 1u;
    while (destination_begin < length &&
           (text[destination_begin] == ' ' || text[destination_begin] == '\t')) {
        ++destination_begin;
    }
    destination_length = length - destination_begin;
    while (destination_length > 0u &&
           (text[destination_begin + destination_length - 1u] == ' ' ||
            text[destination_begin + destination_length - 1u] == '\t')) {
        --destination_length;
    }
    if (!codegen64_asm_parse_immediate_width(text + cursor, immediate_length,
                                              4, &immediate)) return false;
    memory_destination = codegen64_asm_parse_memory(
        text + destination_begin, destination_length,
        &destination, &displacement);
    if (!memory_destination &&
        (!codegen64_asm_parse_register_width(text + destination_begin,
                                              destination_length,
                                              &destination,
                                              &destination_width) ||
         destination_width != 4)) {
        return false;
    }
    if ((int64_t)immediate >= INT8_MIN && (int64_t)immediate <= INT8_MAX) {
        opcode = 0x83;
    } else {
        opcode = 0x81;
    }
    emit_rex(mod, false, 0, 0, destination);
    emit_byte(mod, (uint8_t)opcode);
    if (memory_destination) {
        codegen64_asm_emit_modrm_memory(mod, 0, destination, displacement);
    } else {
        emit_byte(mod, modrm64(3, 0, destination));
    }
    if (opcode == 0x83) emit_byte(mod, (uint8_t)immediate);
    else emit_dword(mod, (uint32_t)immediate);
    return true;
}

static bool codegen64_asm_emit_cmp_immediate(Module* mod, const char* text,
                                            size_t length) {
    static const struct {
        const char* mnemonic;
        int width;
    } forms[] = {
        {"cmpb", 1}, {"cmpw", 2}, {"cmpl", 4}, {"cmpq", 8}
    };
    size_t mnemonic_length = 0u;
    int width = 0;
    size_t cursor;
    size_t comma;
    size_t immediate_length;
    size_t destination_begin;
    size_t destination_length;
    uint64_t immediate;
    int destination;
    int destination_width = 0;
    int32_t displacement = 0;
    bool memory_destination;
    bool short_immediate;
    uint8_t opcode;

    for (size_t index = 0u; index < sizeof(forms) / sizeof(forms[0]); ++index) {
        size_t candidate_length = strlen(forms[index].mnemonic);
        if (length > candidate_length &&
            memcmp(text, forms[index].mnemonic, candidate_length) == 0 &&
            (text[candidate_length] == ' ' ||
             text[candidate_length] == '\t')) {
            mnemonic_length = candidate_length;
            width = forms[index].width;
            break;
        }
    }
    if (width == 0) return false;
    cursor = mnemonic_length;
    while (cursor < length && (text[cursor] == ' ' || text[cursor] == '\t')) {
        ++cursor;
    }
    comma = cursor;
    while (comma < length && text[comma] != ',') ++comma;
    if (comma == length) return false;
    immediate_length = comma - cursor;
    while (immediate_length > 0u &&
           (text[cursor + immediate_length - 1u] == ' ' ||
            text[cursor + immediate_length - 1u] == '\t')) {
        --immediate_length;
    }
    destination_begin = comma + 1u;
    while (destination_begin < length &&
           (text[destination_begin] == ' ' ||
            text[destination_begin] == '\t')) {
        ++destination_begin;
    }
    destination_length = length - destination_begin;
    while (destination_length > 0u &&
           (text[destination_begin + destination_length - 1u] == ' ' ||
            text[destination_begin + destination_length - 1u] == '\t')) {
        --destination_length;
    }
    if (!codegen64_asm_parse_immediate_width(
            text + cursor, immediate_length, width, &immediate)) {
        return false;
    }
    memory_destination = codegen64_asm_parse_memory(
        text + destination_begin, destination_length,
        &destination, &displacement);
    if (!memory_destination &&
        (!codegen64_asm_parse_register_width(
             text + destination_begin, destination_length, &destination,
             &destination_width) || destination_width != width)) {
        return false;
    }
    if (width == 8 && (int64_t)immediate !=
                          (int64_t)(int32_t)(uint32_t)immediate) {
        return false;
    }
    short_immediate = width != 1 &&
        (int64_t)immediate >= INT8_MIN && (int64_t)immediate <= INT8_MAX;
    opcode = width == 1 ? 0x80u : short_immediate ? 0x83u : 0x81u;
    if (width == 2) emit_byte(mod, 0x66u);
    emit_rex(mod, width == 8, 0, 0, destination);
    emit_byte(mod, opcode);
    if (memory_destination) {
        codegen64_asm_emit_modrm_memory(mod, 7, destination, displacement);
    } else {
        emit_byte(mod, modrm64(3, 7, destination));
    }
    if (opcode == 0x80u || opcode == 0x83u) {
        emit_byte(mod, (uint8_t)immediate);
    } else if (width == 2) {
        emit_word(mod, (uint16_t)immediate);
    } else {
        emit_dword(mod, (uint32_t)immediate);
    }
    return true;
}

static bool codegen64_asm_emit_alu_immediate(Module* mod, const char* text,
                                              size_t length)
{
    size_t mnemonic_length;
    int extension;
    int width;
    size_t cursor;
    size_t comma;
    size_t immediate_length;
    size_t destination_begin;
    size_t destination_length;
    uint64_t immediate;
    int destination;
    int destination_width;

    if (length >= 5u && strncmp(text, "subq", 4u) == 0) {
        mnemonic_length = 4u; extension = 5; width = 8;
    } else if (length >= 5u && strncmp(text, "andq", 4u) == 0) {
        mnemonic_length = 4u; extension = 4; width = 8;
    } else if (length >= 4u && strncmp(text, "orq", 3u) == 0) {
        mnemonic_length = 3u; extension = 1; width = 8;
    } else {
        return false;
    }
    if (length <= mnemonic_length ||
        (text[mnemonic_length] != ' ' && text[mnemonic_length] != '\t')) {
        return false;
    }
    cursor = mnemonic_length + 1u;
    while (cursor < length && (text[cursor] == ' ' || text[cursor] == '\t'))
        ++cursor;
    comma = cursor;
    while (comma < length && text[comma] != ',') ++comma;
    if (comma == length) return false;
    immediate_length = comma - cursor;
    while (immediate_length > 0u &&
           (text[cursor + immediate_length - 1u] == ' ' ||
            text[cursor + immediate_length - 1u] == '\t'))
        --immediate_length;
    destination_begin = comma + 1u;
    while (destination_begin < length &&
           (text[destination_begin] == ' ' || text[destination_begin] == '\t'))
        ++destination_begin;
    destination_length = length - destination_begin;
    while (destination_length > 0u &&
           (text[destination_begin + destination_length - 1u] == ' ' ||
            text[destination_begin + destination_length - 1u] == '\t'))
        --destination_length;
    if (!codegen64_asm_parse_register_width(text + destination_begin,
                                             destination_length, &destination,
                                             &destination_width) ||
        destination_width != width ||
        !codegen64_asm_parse_immediate_width(text + cursor, immediate_length,
                                              8, &immediate) ||
        (int64_t)immediate != (int64_t)(int32_t)(uint32_t)immediate) {
        return false;
    }
    emit_rex(mod, true, 0, 0, destination);
    emit_byte(mod, 0x81);
    emit_byte(mod, modrm64(3, extension, destination));
    emit_dword(mod, (uint32_t)immediate);
    return true;
}

static bool codegen64_asm_emit_fxsave(Module* mod, const char* text,
                                      size_t length)
{
    int base;
    int32_t displacement;
    int extension;
    if (length >= 8u && memcmp(text, "fxsave ", 7u) == 0) {
        extension = 0;
    } else if (length >= 9u && memcmp(text, "fxrstor ", 8u) == 0) {
        extension = 1;
    } else {
        return false;
    }
    if (!codegen64_asm_parse_memory(text + (extension == 0 ? 7u : 8u),
                                    length - (extension == 0 ? 7u : 8u),
                                    &base, &displacement)) return false;
    emit_rex(mod, false, 0, 0, base);
    emit_byte(mod, 0x0F);
    emit_byte(mod, 0xAE);
    codegen64_asm_emit_modrm_memory(mod, extension, base, displacement);
    return true;
}

static bool codegen64_asm_emit_call(Module* mod, const char* text,
                                    size_t length)
{
    char name[256];
    size_t cursor = 5u;
    if (length <= cursor || memcmp(text, "call ", cursor) != 0 ||
        length - cursor >= sizeof(name)) return false;
    if (!((text[cursor] >= 'a' && text[cursor] <= 'z') ||
          (text[cursor] >= 'A' && text[cursor] <= 'Z') ||
          text[cursor] == '_' || text[cursor] == '.' || text[cursor] == '$')) {
        return false;
    }
    for (; cursor < length; ++cursor) {
        char c = text[cursor];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '$')) {
            return false;
        }
    }
    memcpy(name, text + 5u, length - 5u);
    name[length - 5u] = '\0';
    emit_byte(mod, 0xE8);
    {
        uint32_t displacement_offset = (uint32_t)code_offset(mod);
        emit_dword(mod, 0u);
        add_func_call_ref64(rcc_intern(name), displacement_offset);
    }
    return true;
}

static bool codegen64_asm_emit_pushq(Module* mod, const char* text,
                                     size_t length)
{
    int reg;
    int width;
    if (length <= 6u || memcmp(text, "pushq ", 6u) != 0 ||
        !codegen64_asm_parse_register_width(text + 6u, length - 6u,
                                             &reg, &width) || width != 8) {
        return false;
    }
    emit64_push_reg(mod, reg);
    return true;
}

static bool codegen64_asm_emit_lea(Module* mod, const char* text,
                                   size_t length)
{
    size_t cursor;
    size_t comma;
    size_t source_length;
    size_t destination_begin;
    size_t destination_length;
    int base;
    int destination;
    int width;
    int32_t displacement;
    if (length >= 5u && strncmp(text, "leaq", 4u) == 0 &&
        (text[4] == ' ' || text[4] == '\t')) {
        cursor = 4u;
    } else if (length >= 4u && strncmp(text, "lea", 3u) == 0 &&
               (text[3] == ' ' || text[3] == '\t')) {
        cursor = 3u;
    } else {
        return false;
    }
    while (cursor < length && (text[cursor] == ' ' || text[cursor] == '\t')) {
        ++cursor;
    }
    comma = cursor;
    while (comma < length && text[comma] != ',') ++comma;
    if (comma == length) return false;
    source_length = comma - cursor;
    while (source_length > 0u &&
           (text[cursor + source_length - 1u] == ' ' ||
            text[cursor + source_length - 1u] == '\t')) --source_length;
    destination_begin = comma + 1u;
    while (destination_begin < length &&
           (text[destination_begin] == ' ' || text[destination_begin] == '\t')) {
        ++destination_begin;
    }
    destination_length = length - destination_begin;
    while (destination_length > 0u &&
           (text[destination_begin + destination_length - 1u] == ' ' ||
            text[destination_begin + destination_length - 1u] == '\t')) {
        --destination_length;
    }
    if (!codegen64_asm_parse_memory(text + cursor, source_length, &base,
                                    &displacement) ||
        !codegen64_asm_parse_register_width(text + destination_begin,
                                             destination_length,
                                             &destination, &width) ||
        width != 8) return false;
    emit_rex(mod, true, destination, 0, base);
    emit_byte(mod, 0x8D);
    codegen64_asm_emit_modrm_memory(mod, destination, base, displacement);
    return true;
}

static bool codegen64_asm_emit_test_xor(Module* mod, const char* text,
                                        size_t length, const char* mnemonic,
                                        uint8_t opcode)
{
    size_t mnemonic_length = strlen(mnemonic);
    size_t cursor;
    size_t comma;
    size_t first_length;
    size_t second_begin;
    size_t second_length;
    int source;
    int destination;
    int source_width;
    int destination_width;
    int expected_width = 0;
    char width_suffix = 0;
    if (length <= mnemonic_length ||
        strncmp(text, mnemonic, mnemonic_length) != 0 ||
        (text[mnemonic_length] != ' ' && text[mnemonic_length] != '\t')) {
        return false;
    }
    cursor = mnemonic_length + 1u;
    while (cursor < length && (text[cursor] == ' ' || text[cursor] == '\t')) {
        ++cursor;
    }
    comma = cursor;
    while (comma < length && text[comma] != ',') ++comma;
    if (comma == length) return false;
    first_length = comma - cursor;
    while (first_length > 0u &&
           (text[cursor + first_length - 1u] == ' ' ||
            text[cursor + first_length - 1u] == '\t')) --first_length;
    second_begin = comma + 1u;
    while (second_begin < length &&
           (text[second_begin] == ' ' || text[second_begin] == '\t')) {
        ++second_begin;
    }
    second_length = length - second_begin;
    while (second_length > 0u &&
           (text[second_begin + second_length - 1u] == ' ' ||
            text[second_begin + second_length - 1u] == '\t')) --second_length;
    if (!codegen64_asm_parse_register_width(text + cursor, first_length,
                                             &source, &source_width) ||
        !codegen64_asm_parse_register_width(text + second_begin,
                                             second_length, &destination,
                                             &destination_width) ||
        source_width != destination_width) return false;
    if (strncmp(mnemonic, "test", 4u) == 0 && mnemonic_length == 5u) {
        width_suffix = mnemonic[4];
    } else if (strncmp(mnemonic, "xor", 3u) == 0 &&
               mnemonic_length == 4u) {
        width_suffix = mnemonic[3];
    }
    if (width_suffix) {
        expected_width = width_suffix == 'b' ? 1 :
                         width_suffix == 'w' ? 2 :
                         width_suffix == 'l' ? 4 :
                         width_suffix == 'q' ? 8 : 0;
        if (expected_width == 0 || source_width != expected_width) return false;
    }
    if (source_width == 1) {
        --opcode;
    } else if (source_width == 2) {
        emit_byte(mod, 0x66);
    }
    emit_rex(mod, source_width == 8, source, 0, destination);
    emit_byte(mod, opcode);
    emit_byte(mod, modrm64(3, source, destination));
    return true;
}

static bool codegen64_asm_emit_indirect_jump(Module* mod, const char* text,
                                             size_t length)
{
    size_t cursor = 4u;
    int reg;
    int width;
    if (length < 6u || strncmp(text, "jmp ", 4u) != 0 || text[4] != '*') {
        return false;
    }
    ++cursor;
    while (cursor < length && (text[cursor] == ' ' || text[cursor] == '\t')) {
        ++cursor;
    }
    if (!codegen64_asm_parse_register_width(text + cursor, length - cursor,
                                             &reg, &width) || width != 8) {
        return false;
    }
    emit_rex(mod, false, 0, 0, reg);
    emit_byte(mod, 0xFF);
    emit_byte(mod, modrm64(3, 4, reg));
    return true;
}

static bool codegen64_asm_parse_numeric_label(const char* text, size_t length,
                                               unsigned* number)
{
    size_t cursor = 0u;
    unsigned value = 0u;
    if (!text || !number) return false;
    while (cursor < length && (text[cursor] == ' ' || text[cursor] == '\t')) {
        ++cursor;
    }
    if (cursor == length || text[cursor] < '0' || text[cursor] > '9') {
        return false;
    }
    while (cursor < length && text[cursor] >= '0' && text[cursor] <= '9') {
        unsigned digit = (unsigned)(text[cursor] - '0');
        if (value > (UINT_MAX - digit) / 10u) return false;
        value = value * 10u + digit;
        ++cursor;
    }
    while (cursor < length && (text[cursor] == ' ' || text[cursor] == '\t')) {
        ++cursor;
    }
    if (cursor + 1u != length || text[cursor] != ':') return false;
    *number = value;
    return true;
}

static bool codegen64_asm_parse_numeric_branch(const char* text,
                                                size_t length,
                                                int* condition,
                                                unsigned* number,
                                                bool* forward)
{
    size_t cursor;
    size_t mnemonic_length;
    const char* mnemonic;
    unsigned value = 0u;
    if (length >= 4u && strncmp(text, "jmp ", 4u) == 0) {
        mnemonic = text;
        mnemonic_length = 4u;
        *condition = -1;
    } else if (length >= 4u &&
        (strncmp(text, "jnz ", 4u) == 0 ||
         strncmp(text, "jne ", 4u) == 0)) {
        mnemonic = text;
        mnemonic_length = 4u;
        *condition = CC64_NE;
    } else if (length >= 3u &&
               (strncmp(text, "jz ", 3u) == 0 ||
                strncmp(text, "je ", 3u) == 0)) {
        mnemonic = text;
        mnemonic_length = 3u;
        *condition = CC64_E;
    } else {
        return false;
    }
    (void)mnemonic;
    cursor = mnemonic_length;
    while (cursor < length && (text[cursor] == ' ' || text[cursor] == '\t')) {
        ++cursor;
    }
    if (cursor == length || text[cursor] < '0' || text[cursor] > '9') {
        return false;
    }
    while (cursor < length && text[cursor] >= '0' && text[cursor] <= '9') {
        unsigned digit = (unsigned)(text[cursor] - '0');
        if (value > (UINT_MAX - digit) / 10u) return false;
        value = value * 10u + digit;
        ++cursor;
    }
    if (cursor + 1u != length ||
        (text[cursor] != 'f' && text[cursor] != 'b')) return false;
    *number = value;
    *forward = text[cursor] == 'f';
    return true;
}

static bool codegen64_asm_emit_io(Module* mod, const char* text,
                                  size_t length, const char* mnemonic,
                                  int width, bool is_input)
{
    size_t mnemonic_length = strlen(mnemonic);
    size_t cursor;
    size_t comma;
    size_t first_begin;
    size_t first_length;
    size_t second_begin;
    size_t second_length;
    bool port_immediate;
    uint8_t port;
    int value_reg;
    int value_width;
    if (length <= mnemonic_length ||
        strncmp(text, mnemonic, mnemonic_length) != 0 ||
        (text[mnemonic_length] != ' ' && text[mnemonic_length] != '\t')) {
        return false;
    }
    cursor = mnemonic_length + 1u;
    while (cursor < length && (text[cursor] == ' ' || text[cursor] == '\t')) {
        ++cursor;
    }
    first_begin = cursor;
    comma = first_begin;
    while (comma < length && text[comma] != ',') ++comma;
    if (comma == length) return false;
    first_length = comma - first_begin;
    while (first_length > 0u &&
           (text[first_begin + first_length - 1u] == ' ' ||
            text[first_begin + first_length - 1u] == '\t')) {
        --first_length;
    }
    second_begin = comma + 1u;
    while (second_begin < length &&
           (text[second_begin] == ' ' || text[second_begin] == '\t')) {
        ++second_begin;
    }
    second_length = length - second_begin;
    while (second_length > 0u &&
           (text[second_begin + second_length - 1u] == ' ' ||
            text[second_begin + second_length - 1u] == '\t')) {
        --second_length;
    }
    if (is_input) {
        if (!codegen64_asm_parse_port(text + first_begin, first_length,
                                      &port_immediate, &port) ||
            !codegen64_asm_parse_io_register(text + second_begin,
                                              second_length, &value_reg,
                                              &value_width) ||
            value_reg != RAX || value_width != width) return false;
    } else {
        if (!codegen64_asm_parse_io_register(text + first_begin, first_length,
                                             &value_reg, &value_width) ||
            value_reg != RAX || value_width != width ||
            !codegen64_asm_parse_port(text + second_begin, second_length,
                                      &port_immediate, &port)) return false;
    }
    if (width == 2) emit_byte(mod, 0x66);
    if (is_input) {
        emit_byte(mod, port_immediate ? (width == 1 ? 0xE4 : 0xE5)
                                      : (width == 1 ? 0xEC : 0xED));
    } else {
        emit_byte(mod, port_immediate ? (width == 1 ? 0xE6 : 0xE7)
                                      : (width == 1 ? 0xEE : 0xEF));
    }
    if (port_immediate) emit_byte(mod, port);
    return true;
}

static bool codegen64_asm_emit_memory_group(Module* mod, const char* text,
                                            size_t length,
                                            const char* mnemonic,
                                            uint8_t opcode_first,
                                            int opcode_second,
                                            int group_extension) {
    size_t mnemonic_length = strlen(mnemonic);
    size_t operand_begin = mnemonic_length;
    int base;
    int32_t displacement;
    while (operand_begin < length &&
           (text[operand_begin] == ' ' || text[operand_begin] == '\t')) {
        ++operand_begin;
    }
    if (operand_begin == mnemonic_length || operand_begin == length ||
        strncmp(text, mnemonic, mnemonic_length) != 0 ||
        !codegen64_asm_parse_memory(text + operand_begin,
                                    length - operand_begin,
                                    &base, &displacement)) {
        return false;
    }
    emit_rex(mod, false, 0, 0, base);
    emit_byte(mod, opcode_first);
    if (opcode_second >= 0) emit_byte(mod, (uint8_t)opcode_second);
    codegen64_asm_emit_modrm_memory(mod, group_extension, base,
                                    displacement);
    return true;
}

static bool codegen64_asm_parse_x87_register(const char* text, size_t length,
                                             int* index) {
    if (!text || !index) return false;
    if (length == 3u && memcmp(text, "%st", 3u) == 0) {
        *index = 0;
        return true;
    }
    if (length != 6u || memcmp(text, "%st(", 4u) != 0 ||
        text[4] < '0' || text[4] > '7' || text[5] != ')') return false;
    *index = text[4] - '0';
    return true;
}

static bool codegen64_asm_emit_x87_memory(Module* mod, const char* text,
                                          size_t length) {
    static const struct {
        const char* name;
        uint8_t opcode;
        uint8_t extension;
    } instructions[] = {
        {"flds", 0xD9, 0}, {"fldl", 0xDD, 0},
        {"fsts", 0xD9, 2}, {"fstl", 0xDD, 2},
        {"fstps", 0xD9, 3}, {"fstpl", 0xDD, 3}
    };
    size_t mnemonic_length = 0u;
    size_t operand_begin;
    int base;
    int32_t displacement;

    while (mnemonic_length < length && text[mnemonic_length] != ' ' &&
           text[mnemonic_length] != '\t') ++mnemonic_length;
    for (size_t index = 0u;
         index < sizeof(instructions) / sizeof(instructions[0]); ++index) {
        size_t expected = strlen(instructions[index].name);
        if (mnemonic_length != expected ||
            memcmp(text, instructions[index].name, expected) != 0) continue;
        operand_begin = mnemonic_length;
        while (operand_begin < length &&
               (text[operand_begin] == ' ' || text[operand_begin] == '\t')) {
            ++operand_begin;
        }
        if (operand_begin == length ||
            !codegen64_asm_parse_memory(text + operand_begin,
                                        length - operand_begin, &base,
                                        &displacement)) return false;
        emit_rex(mod, false, instructions[index].extension, 0, base);
        emit_byte(mod, instructions[index].opcode);
        codegen64_asm_emit_modrm_memory(mod, instructions[index].extension,
                                        base, displacement);
        return true;
    }
    return false;
}

static bool codegen64_asm_emit_x87_pop_binary(Module* mod, const char* text,
                                              size_t length) {
    static const struct {
        const char* name;
        uint8_t opcode;
    } instructions[] = {
        {"faddp", 0xC0}, {"fmulp", 0xC8}, {"fsubp", 0xE8},
        {"fdivp", 0xF8}
    };
    size_t mnemonic_length = 0u;
    size_t first_begin;
    size_t first_length;
    size_t second_begin;
    size_t second_length;
    size_t comma;
    int source_index;
    int destination_index;
    const uint8_t* opcode = NULL;

    while (mnemonic_length < length && text[mnemonic_length] != ' ' &&
           text[mnemonic_length] != '\t') ++mnemonic_length;
    for (size_t index = 0u;
         index < sizeof(instructions) / sizeof(instructions[0]); ++index) {
        if (mnemonic_length == strlen(instructions[index].name) &&
            memcmp(text, instructions[index].name, mnemonic_length) == 0) {
            opcode = &instructions[index].opcode;
            break;
        }
    }
    if (!opcode || mnemonic_length == length) return false;
    first_begin = mnemonic_length;
    while (first_begin < length &&
           (text[first_begin] == ' ' || text[first_begin] == '\t')) {
        ++first_begin;
    }
    comma = first_begin;
    while (comma < length && text[comma] != ',') ++comma;
    if (comma == length) return false;
    first_length = comma - first_begin;
    while (first_length > 0u &&
           (text[first_begin + first_length - 1u] == ' ' ||
            text[first_begin + first_length - 1u] == '\t')) --first_length;
    second_begin = comma + 1u;
    while (second_begin < length &&
           (text[second_begin] == ' ' || text[second_begin] == '\t')) {
        ++second_begin;
    }
    second_length = length - second_begin;
    while (second_length > 0u &&
           (text[second_begin + second_length - 1u] == ' ' ||
            text[second_begin + second_length - 1u] == '\t')) --second_length;
    if (!codegen64_asm_parse_x87_register(text + first_begin, first_length,
                                          &source_index) || source_index != 0 ||
        !codegen64_asm_parse_x87_register(text + second_begin, second_length,
                                          &destination_index)) return false;
    emit_byte(mod, 0xDE);
    emit_byte(mod, (uint8_t)(*opcode + destination_index));
    return true;
}

static bool codegen64_asm_emit_x87_pop_store(Module* mod, const char* text,
                                             size_t length) {
    size_t operand_begin = 4u;
    int index;
    if (length < 5u || memcmp(text, "fstp", 4u) != 0 ||
        (text[4] != ' ' && text[4] != '\t')) return false;
    while (operand_begin < length &&
           (text[operand_begin] == ' ' || text[operand_begin] == '\t')) {
        ++operand_begin;
    }
    if (!codegen64_asm_parse_x87_register(text + operand_begin,
                                          length - operand_begin, &index)) {
        return false;
    }
    emit_byte(mod, 0xDD);
    emit_byte(mod, (uint8_t)(0xD8 + index));
    return true;
}

static bool codegen64_asm_emit_extended_state(Module* mod, const char* text,
                                              size_t length,
                                              const char* mnemonic,
                                              int group_extension) {
    size_t mnemonic_length = strlen(mnemonic);
    size_t operand_begin = mnemonic_length;
    int base;
    int32_t displacement;
    while (operand_begin < length &&
           (text[operand_begin] == ' ' || text[operand_begin] == '\t')) {
        ++operand_begin;
    }
    if (operand_begin == mnemonic_length || operand_begin == length ||
        strncmp(text, mnemonic, mnemonic_length) != 0 ||
        !codegen64_asm_parse_memory(text + operand_begin,
                                    length - operand_begin,
                                    &base, &displacement)) {
        return false;
    }
    emit_rex(mod, true, 0, 0, base);
    emit_byte(mod, 0x0Fu);
    emit_byte(mod, 0xAEu);
    codegen64_asm_emit_modrm_memory(mod, group_extension, base,
                                    displacement);
    return true;
}

/* cmpxchg src, r/m: 0F B0 (byte) or 0F B1, with the source register in
 * the ModRM reg field.  The atomic helpers in the C++ headers spell it
 * with an explicit width suffix and usually under a lock prefix. */
static bool codegen64_asm_emit_cmpxchg(Module* mod, const char* text,
                                       size_t length, bool lock_prefix)
{
    size_t cursor;
    size_t comma;
    size_t first_length;
    size_t second_begin;
    size_t second_length;
    int source;
    int source_width;
    int width;
    char suffix = 0;
    if (length < 8u || strncmp(text, "cmpxchg", 7u) != 0) return false;
    cursor = 7u;
    if (text[cursor] == 'b' || text[cursor] == 'w' ||
        text[cursor] == 'l' || text[cursor] == 'q') {
        suffix = text[cursor];
        ++cursor;
    }
    if (cursor >= length ||
        (text[cursor] != ' ' && text[cursor] != '\t')) return false;
    while (cursor < length && (text[cursor] == ' ' || text[cursor] == '\t')) {
        ++cursor;
    }
    comma = cursor;
    while (comma < length && text[comma] != ',') ++comma;
    if (comma == length) return false;
    first_length = comma - cursor;
    while (first_length > 0u &&
           (text[cursor + first_length - 1u] == ' ' ||
            text[cursor + first_length - 1u] == '\t')) --first_length;
    second_begin = comma + 1u;
    while (second_begin < length &&
           (text[second_begin] == ' ' || text[second_begin] == '\t')) {
        ++second_begin;
    }
    second_length = length - second_begin;
    while (second_length > 0u &&
           (text[second_begin + second_length - 1u] == ' ' ||
            text[second_begin + second_length - 1u] == '\t')) {
        --second_length;
    }
    if (!codegen64_asm_parse_register_width(text + cursor, first_length,
                                            &source, &source_width)) {
        return false;
    }
    /* The template expansion prints a register's full name (%rcx) even
     * for a byte operand, so the written register width need not match
     * the suffixed operation width; the register identity is what the
     * encoding consumes. */
    width = suffix == 'b' ? 1 : suffix == 'w' ? 2 :
            suffix == 'l' ? 4 : suffix == 'q' ? 8 : source_width;
    {
        int destination;
        int destination_width;
        int base;
        int32_t displacement;
        if (codegen64_asm_parse_register_width(
                text + second_begin, second_length,
                &destination, &destination_width)) {
            (void)destination_width;
            if (lock_prefix) emit_byte(mod, 0xF0);
            if (width == 2) emit_byte(mod, 0x66);
            emit_rex(mod, width == 8, source, 0, destination);
            emit_byte(mod, 0x0F);
            emit_byte(mod, width == 1 ? 0xB0 : 0xB1);
            emit_byte(mod, modrm64(3, source, destination));
            return true;
        }
        if (!codegen64_asm_parse_memory(text + second_begin, second_length,
                                        &base, &displacement)) {
            return false;
        }
        if (lock_prefix) emit_byte(mod, 0xF0);
        if (width == 2) emit_byte(mod, 0x66);
        emit_rex(mod, width == 8, source, 0, base);
        emit_byte(mod, 0x0F);
        emit_byte(mod, width == 1 ? 0xB0 : 0xB1);
        codegen64_asm_emit_modrm_memory(mod, source, base, displacement);
        return true;
    }
}

/* xchg src, r/m: 86 (byte) or 87, same operand layout as cmpxchg.
 * Also cmpxchg8b r/m64: 0F C7 /1, the one-operand form the atomic
 * helpers use for double-width compare-and-exchange. */
static bool codegen64_asm_emit_xchg(Module* mod, const char* text,
                                    size_t length, bool lock_prefix)
{
    size_t cursor;
    size_t comma;
    size_t first_length;
    size_t second_begin;
    size_t second_length;
    int source;
    int source_width;
    int width;
    char suffix = 0;
    if (length >= 10u && strncmp(text, "cmpxchg8b", 9u) == 0 &&
        (text[9] == ' ' || text[9] == '\t')) {
        int base;
        int32_t displacement;
        cursor = 9u;
        while (cursor < length &&
               (text[cursor] == ' ' || text[cursor] == '\t')) ++cursor;
        if (!codegen64_asm_parse_memory(text + cursor, length - cursor,
                                        &base, &displacement)) {
            return false;
        }
        if (lock_prefix) emit_byte(mod, 0xF0);
        emit_rex(mod, false, 1, 0, base);
        emit_byte(mod, 0x0F);
        emit_byte(mod, 0xC7);
        codegen64_asm_emit_modrm_memory(mod, 1, base, displacement);
        return true;
    }
    if (length < 5u || strncmp(text, "xchg", 4u) != 0) return false;
    cursor = 4u;
    if (text[cursor] == 'b' || text[cursor] == 'w' ||
        text[cursor] == 'l' || text[cursor] == 'q') {
        suffix = text[cursor];
        ++cursor;
    }
    if (cursor >= length ||
        (text[cursor] != ' ' && text[cursor] != '\t')) return false;
    while (cursor < length && (text[cursor] == ' ' || text[cursor] == '\t')) {
        ++cursor;
    }
    comma = cursor;
    while (comma < length && text[comma] != ',') ++comma;
    if (comma == length) return false;
    first_length = comma - cursor;
    while (first_length > 0u &&
           (text[cursor + first_length - 1u] == ' ' ||
            text[cursor + first_length - 1u] == '\t')) --first_length;
    second_begin = comma + 1u;
    while (second_begin < length &&
           (text[second_begin] == ' ' || text[second_begin] == '\t')) {
        ++second_begin;
    }
    second_length = length - second_begin;
    while (second_length > 0u &&
           (text[second_begin + second_length - 1u] == ' ' ||
            text[second_begin + second_length - 1u] == '\t')) {
        --second_length;
    }
    if (!codegen64_asm_parse_register_width(text + cursor, first_length,
                                            &source, &source_width)) {
        return false;
    }
    /* The template expansion prints a register's full name (%rcx) even
     * for a byte operand, so the written register width need not match
     * the suffixed operation width; the register identity is what the
     * encoding consumes. */
    width = suffix == 'b' ? 1 : suffix == 'w' ? 2 :
            suffix == 'l' ? 4 : suffix == 'q' ? 8 : source_width;
    {
        int destination;
        int destination_width;
        int base;
        int32_t displacement;
        if (codegen64_asm_parse_register_width(
                text + second_begin, second_length,
                &destination, &destination_width)) {
            (void)destination_width;
            if (lock_prefix) emit_byte(mod, 0xF0);
            if (width == 2) emit_byte(mod, 0x66);
            emit_rex(mod, width == 8, source, 0, destination);
            emit_byte(mod, width == 1 ? 0x86 : 0x87);
            emit_byte(mod, modrm64(3, source, destination));
            return true;
        }
        if (!codegen64_asm_parse_memory(text + second_begin, second_length,
                                        &base, &displacement)) {
            return false;
        }
        if (lock_prefix) emit_byte(mod, 0xF0);
        if (width == 2) emit_byte(mod, 0x66);
        emit_rex(mod, width == 8, source, 0, base);
        emit_byte(mod, width == 1 ? 0x86 : 0x87);
        codegen64_asm_emit_modrm_memory(mod, source, base, displacement);
        return true;
    }
}

static bool codegen64_emit_asm_instruction(Module* mod, const char* text,
                                           size_t length, bool lock_prefix)
{
    uint8_t immediate;
    bool repeat_prefix = false;

    while (length > 0u && (*text == ' ' || *text == '\t' ||
                           *text == '\r')) {
        ++text;
        --length;
    }
    while (length > 0u && (text[length - 1u] == ' ' ||
                           text[length - 1u] == '\t' ||
                           text[length - 1u] == '\r')) {
        --length;
    }
    if (length == 0u) return true;
    if (lock_prefix) {
        if (length == 14u && strncmp(text, "orl $0, (%rsp)", length) == 0) {
            emit_byte(mod, 0xF0);
            emit_byte(mod, 0x83);
            emit_byte(mod, 0x0C);
            emit_byte(mod, 0x24);
            emit_byte(mod, 0x00);
            return true;
        }
        if (codegen64_asm_emit_cmpxchg(mod, text, length, true)) {
            return true;
        }
        if (codegen64_asm_emit_xchg(mod, text, length, true)) {
            return true;
        }
        return false;
    }
    if (length >= 4u && memcmp(text, "rep ", 4u) == 0) {
        text += 4u;
        length -= 4u;
        while (length > 0u && (*text == ' ' || *text == '\t')) {
            ++text;
            --length;
        }
        repeat_prefix = true;
    }
    if (codegen64_asm_emit_string_instruction(mod, text, length,
                                               repeat_prefix)) {
        return true;
    }
    if (repeat_prefix) return false;
    if (codegen64_asm_emit_scalar_sse(mod, text, length)) return true;
    if (codegen64_asm_emit_vector_move(mod, text, length)) return true;
    if (codegen64_asm_no_operands(text, length, "fld1")) {
        emit_byte(mod, 0xD9);
        emit_byte(mod, 0xE8);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "fwait")) {
        emit_byte(mod, 0x9B);
        return true;
    }
    if (codegen64_asm_emit_x87_memory(mod, text, length) ||
        codegen64_asm_emit_x87_pop_binary(mod, text, length) ||
        codegen64_asm_emit_x87_pop_store(mod, text, length)) return true;
    if (codegen64_asm_no_operands(text, length, "vzeroupper")) {
        emit_byte(mod, 0xC5u);
        emit_byte(mod, 0xF8u);
        emit_byte(mod, 0x77u);
        return true;
    }
    if (codegen64_asm_emit_memory_group(mod, text, length, "fnstenv",
                                        0xD9u, -1, 6) ||
        codegen64_asm_emit_extended_state(mod, text, length, "xsave64", 4) ||
        codegen64_asm_emit_extended_state(mod, text, length, "xrstor64", 5) ||
        codegen64_asm_emit_memory_group(mod, text, length, "fldenv",
                                        0xD9u, -1, 4) ||
        codegen64_asm_emit_memory_group(mod, text, length, "fnstcw",
                                        0xD9u, -1, 7) ||
        codegen64_asm_emit_memory_group(mod, text, length, "fldcw",
                                        0xD9u, -1, 5) ||
        codegen64_asm_emit_memory_group(mod, text, length, "fnstsw",
                                        0xDDu, -1, 7) ||
        codegen64_asm_emit_memory_group(mod, text, length, "stmxcsr",
                                        0x0Fu, 0xAE, 3) ||
        codegen64_asm_emit_memory_group(mod, text, length, "ldmxcsr",
                                        0x0Fu, 0xAE, 2)) {
        return true;
    }
    if (codegen64_asm_emit_io(mod, text, length, "inb", 1, true) ||
        codegen64_asm_emit_io(mod, text, length, "inw", 2, true) ||
        codegen64_asm_emit_io(mod, text, length, "inl", 4, true) ||
        codegen64_asm_emit_io(mod, text, length, "outb", 1, false) ||
        codegen64_asm_emit_io(mod, text, length, "outw", 2, false) ||
        codegen64_asm_emit_io(mod, text, length, "outl", 4, false)) {
        return true;
    }
    if (codegen64_asm_emit_mov(mod, text, length)) return true;
    if (codegen64_asm_emit_cmpxchg(mod, text, length, false)) return true;
    if (codegen64_asm_emit_xchg(mod, text, length, false)) return true;
    if (codegen64_asm_emit_lea(mod, text, length)) return true;
    if (codegen64_asm_emit_addl_immediate(mod, text, length) ||
        codegen64_asm_emit_cmp_immediate(mod, text, length) ||
        codegen64_asm_emit_alu_immediate(mod, text, length) ||
        codegen64_asm_emit_fxsave(mod, text, length) ||
        codegen64_asm_emit_pushq(mod, text, length) ||
        codegen64_asm_emit_call(mod, text, length)) return true;
    if (codegen64_asm_emit_test_xor(mod, text, length, "test", 0x85) ||
        codegen64_asm_emit_test_xor(mod, text, length, "testb", 0x85) ||
        codegen64_asm_emit_test_xor(mod, text, length, "testw", 0x85) ||
        codegen64_asm_emit_test_xor(mod, text, length, "testl", 0x85) ||
        codegen64_asm_emit_test_xor(mod, text, length, "testq", 0x85) ||
        codegen64_asm_emit_test_xor(mod, text, length, "xor", 0x31) ||
        codegen64_asm_emit_test_xor(mod, text, length, "xorb", 0x31) ||
        codegen64_asm_emit_test_xor(mod, text, length, "xorw", 0x31) ||
        codegen64_asm_emit_test_xor(mod, text, length, "xorl", 0x31) ||
        codegen64_asm_emit_test_xor(mod, text, length, "xorq", 0x31)) {
        return true;
    }
    if (codegen64_asm_emit_indirect_jump(mod, text, length)) return true;
    if (codegen64_asm_no_operands(text, length, "syscall")) {
        emit_byte(mod, 0x0F);
        emit_byte(mod, 0x05);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "ud2")) {
        emit_byte(mod, 0x0F);
        emit_byte(mod, 0x0B);
        return true;
    }
    if (codegen64_asm_parse_int(text, length, &immediate)) {
        emit_byte(mod, 0xCD);
        emit_byte(mod, immediate);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "nop")) {
        emit_byte(mod, 0x90);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "pause")) {
        emit_byte(mod, 0xF3);
        emit_byte(mod, 0x90);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "emms")) {
        emit_byte(mod, 0x0F);
        emit_byte(mod, 0x77);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "cpuid")) {
        emit_byte(mod, 0x0F);
        emit_byte(mod, 0xA2);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "rdtsc")) {
        emit_byte(mod, 0x0F);
        emit_byte(mod, 0x31);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "rdtscp")) {
        emit_byte(mod, 0x0F);
        emit_byte(mod, 0x01);
        emit_byte(mod, 0xF9);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "xgetbv")) {
        emit_byte(mod, 0x0F);
        emit_byte(mod, 0x01);
        emit_byte(mod, 0xD0);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "rdmsr")) {
        emit_byte(mod, 0x0F);
        emit_byte(mod, 0x32);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "wrmsr")) {
        emit_byte(mod, 0x0F);
        emit_byte(mod, 0x30);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "int3")) {
        emit_byte(mod, 0xCC);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "cli")) {
        emit_byte(mod, 0xFA);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "sti")) {
        emit_byte(mod, 0xFB);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "cld")) {
        emit_byte(mod, 0xFC);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "std")) {
        emit_byte(mod, 0xFD);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "hlt")) {
        emit_byte(mod, 0xF4);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "ret")) {
        emit_byte(mod, 0xC3);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "pushfq")) {
        emit_byte(mod, 0x9C);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "popfq")) {
        emit_byte(mod, 0x9D);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "leave")) {
        emit_byte(mod, 0xC9);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "mfence")) {
        emit_byte(mod, 0x0F);
        emit_byte(mod, 0xAE);
        emit_byte(mod, 0xF0);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "lfence")) {
        emit_byte(mod, 0x0F);
        emit_byte(mod, 0xAE);
        emit_byte(mod, 0xE8);
        return true;
    }
    if (codegen64_asm_no_operands(text, length, "sfence")) {
        emit_byte(mod, 0x0F);
        emit_byte(mod, 0xAE);
        emit_byte(mod, 0xF8);
        return true;
    }
    return false;
}

static void gen64_asm_stmt(Module* mod, Stmt* stmt)
{
    typedef struct NumericAsmLabel {
        unsigned number;
        size_t line_index;
        int label;
    } NumericAsmLabel;
    AsmOperand* operand;
    AsmOperand** inputs;
    AsmOperand** memory_address_operands;
    int* registers;
    int* template_registers;
    int64_t* immediate_values;
    bool* immediate_flags;
    bool* memory_flags;
    char** template_memory_texts;
    int output_count = 0;
    int asm_input_count = 0;
    int input_count = 0;
    int memory_operand_count = 0;
    int memory_address_count = 0;
    int memory_address_index = 0;
    int input_index = 0;
    int template_index = 0;
    int template_count;
    bool preserve_rbx = false;
    const char* cursor;
    char* expanded_template;
    NumericAsmLabel numeric_labels[64];
    size_t numeric_label_count = 0u;
    size_t line_index = 0u;

    for (operand = stmt->asm_outputs; operand; operand = operand->next) {
        ++output_count;
        if (codegen64_asm_memory_operand(operand)) {
            ++memory_operand_count;
            if (codegen64_asm_memory_needs_address_register(operand)) {
                ++memory_address_count;
            }
            continue;
        }
        if (codegen64_asm_cc_condition(operand) >= 0) {
            /* A condition-code output has no register; it is
             * materialized with setcc after the template runs. */
            continue;
        }
        int reg = codegen64_asm_operand_register(operand);
        if (reg < 0) {
            rcc_error(stmt->loc,
                      "unsupported AMD64 inline asm output constraint '%s'",
                      operand->constraint);
            return;
        }
        if (operand->constraint[0] == '+') ++input_count;
        preserve_rbx = preserve_rbx || reg == RBX;
    }
    for (operand = stmt->asm_inputs; operand; operand = operand->next) {
        ++asm_input_count;
        if (codegen64_asm_memory_operand(operand)) {
            ++memory_operand_count;
            if (codegen64_asm_memory_needs_address_register(operand)) {
                ++memory_address_count;
            }
            continue;
        }
        int reg = codegen64_asm_operand_register(operand);
        if (reg != -2) ++input_count;
    }
    inputs = input_count > 0
        ? rcc_alloc((size_t)input_count * sizeof(*inputs)) : NULL;
    registers = input_count > 0
        ? rcc_alloc((size_t)input_count * sizeof(*registers)) : NULL;
    for (operand = stmt->asm_outputs; operand; operand = operand->next) {
        if (!codegen64_asm_memory_operand(operand) &&
            operand->constraint[0] == '+') {
            inputs[input_index] = operand;
            registers[input_index++] = codegen64_asm_operand_register(operand);
        }
    }
    for (operand = stmt->asm_inputs; operand; operand = operand->next) {
        if (codegen64_asm_memory_operand(operand)) continue;
        int reg = codegen64_asm_operand_register(operand);
        if (reg < 0 && reg != -2) {
            rcc_error(stmt->loc,
                      "unsupported AMD64 inline asm constraint '%s'",
                      operand->constraint);
            rcc_free(inputs);
            rcc_free(registers);
            return;
        }
        if (reg == -2) continue;
        inputs[input_index] = operand;
        registers[input_index++] = reg;
        preserve_rbx = preserve_rbx || reg == RBX;
    }
    memory_address_operands = memory_address_count > 0
        ? rcc_alloc((size_t)memory_address_count *
                    sizeof(*memory_address_operands)) : NULL;
    for (operand = stmt->asm_outputs; operand; operand = operand->next) {
        if (codegen64_asm_memory_operand(operand) &&
            codegen64_asm_memory_needs_address_register(operand)) {
            memory_address_operands[memory_address_index++] = operand;
        }
    }
    for (operand = stmt->asm_inputs; operand; operand = operand->next) {
        if (codegen64_asm_memory_operand(operand) &&
            codegen64_asm_memory_needs_address_register(operand)) {
            memory_address_operands[memory_address_index++] = operand;
        }
    }
    template_count = output_count + asm_input_count;
    template_registers = template_count > 0
        ? rcc_alloc((size_t)template_count * sizeof(*template_registers))
        : NULL;
    immediate_values = template_count > 0
        ? rcc_alloc((size_t)template_count * sizeof(*immediate_values))
        : NULL;
    immediate_flags = template_count > 0
        ? rcc_alloc((size_t)template_count * sizeof(*immediate_flags))
        : NULL;
    memory_flags = template_count > 0
        ? rcc_alloc((size_t)template_count * sizeof(*memory_flags)) : NULL;
    template_memory_texts = template_count > 0
        ? rcc_alloc((size_t)template_count * sizeof(*template_memory_texts))
        : NULL;
    for (int index = 0; index < template_count; ++index) {
        memory_flags[index] = false;
        template_memory_texts[index] = NULL;
    }
    for (operand = stmt->asm_outputs; operand; operand = operand->next) {
        immediate_flags[template_index] = false;
        if (codegen64_asm_memory_operand(operand)) {
            memory_flags[template_index] = true;
            template_memory_texts[template_index] =
                codegen64_asm_memory_text(operand, stmt->loc);
            template_registers[template_index] = -1;
        } else if (codegen64_asm_cc_condition(operand) >= 0) {
            /* Templates do not name condition-code operands with a
             * register; keep a harmless placeholder for the slot. */
            template_registers[template_index] = RAX;
        } else {
            template_registers[template_index] =
                codegen64_asm_operand_register(operand);
        }
        ++template_index;
    }
    for (operand = stmt->asm_inputs; operand; operand = operand->next) {
        if (codegen64_asm_memory_operand(operand)) {
            immediate_flags[template_index] = false;
            memory_flags[template_index] = true;
            template_memory_texts[template_index] =
                codegen64_asm_memory_text(operand, stmt->loc);
            template_registers[template_index] = -1;
            ++template_index;
            continue;
        }
        int reg = codegen64_asm_operand_register(operand);
        immediate_flags[template_index] = reg == -2;
        if (reg == -2 &&
            !expr_eval_integer_constant(operand->expr,
                                        &immediate_values[template_index])) {
            rcc_error(operand->expr->loc,
                      "inline asm immediate input must be an integer constant expression");
            rcc_free(immediate_flags);
            rcc_free(immediate_values);
            rcc_free(template_registers);
            rcc_free(memory_flags);
            codegen64_asm_free_memory_texts(template_memory_texts,
                                             template_count);
            rcc_free(memory_address_operands);
            rcc_free(inputs);
            rcc_free(registers);
            return;
        }
        template_registers[template_index++] =
            codegen64_asm_operand_register(operand);
    }
    for (AsmClobber* clobber = stmt->asm_clobbers; clobber;
         clobber = clobber->next) {
        preserve_rbx = preserve_rbx ||
            strcmp(clobber->reg, "rbx") == 0 ||
            strcmp(clobber->reg, "ebx") == 0 ||
            strcmp(clobber->reg, "bx") == 0;
    }

    expanded_template = stmt->asm_basic
        ? rcc_strdup(stmt->asm_template ? stmt->asm_template : "")
        : codegen64_asm_expand_template(
              stmt->asm_template ? stmt->asm_template : "",
              template_registers, immediate_values, immediate_flags,
              (const char* const*)template_memory_texts, memory_flags,
              template_count, stmt->loc);
    if (!expanded_template) {
        rcc_free(immediate_flags);
        rcc_free(immediate_values);
        rcc_free(template_registers);
        rcc_free(memory_flags);
        codegen64_asm_free_memory_texts(template_memory_texts,
                                         template_count);
        rcc_free(memory_address_operands);
        rcc_free(inputs);
        rcc_free(registers);
        return;
    }

    if (preserve_rbx) emit64_push_reg(mod, RBX);
    for (int index = 0; index < input_count; ++index) {
        gen64_expr(mod, inputs[index]->expr);
        emit64_push_reg(mod, RAX);
    }
    for (int index = 0; index < memory_address_count; ++index) {
        gen64_lvalue(mod, memory_address_operands[index]->expr);
        emit64_push_reg(mod, RAX);
    }
    for (int index = memory_address_count - 1; index >= 0; --index) {
        emit64_pop_reg(mod,
                       codegen64_asm_operand_register(
                           memory_address_operands[index]));
    }
    for (int index = input_count - 1; index >= 0; --index) {
        if (codegen64_asm_is_xmm_register(registers[index])) {
            emit64_pop_reg(mod, RAX);
            emit64_mov_xmm_from_gpr(mod, registers[index] - 64, RAX,
                                    codegen64_asm_xmm_operand_width(
                                        inputs[index]));
        } else {
            emit64_pop_reg(mod, registers[index]);
        }
    }

    /* Resolve GNU numeric local labels before emitting instructions so the
     * normal code generator can lay out and patch their relative branches. */
    cursor = expanded_template;
    while (*cursor) {
        const char* begin;
        size_t length;
        unsigned number;
        while (*cursor == ';' || *cursor == '\n') ++cursor;
        begin = cursor;
        while (*cursor && *cursor != ';' && *cursor != '\n') ++cursor;
        length = (size_t)(cursor - begin);
        while (length > 0u && (begin[length - 1u] == '\r' ||
                               begin[length - 1u] == ' ' ||
                               begin[length - 1u] == '\t')) --length;
        if (codegen64_asm_parse_numeric_label(begin, length, &number)) {
            if (numeric_label_count == sizeof(numeric_labels) /
                                           sizeof(numeric_labels[0])) {
                rcc_error(stmt->loc, "too many numeric labels in AMD64 inline asm");
                goto asm_cleanup;
            }
            numeric_labels[numeric_label_count].number = number;
            numeric_labels[numeric_label_count].line_index = line_index;
            numeric_labels[numeric_label_count].label = new_label64();
            ++numeric_label_count;
        }
        ++line_index;
    }

    bool lock_prefix = false;
    cursor = expanded_template;
    line_index = 0u;
    while (*cursor) {
        const char* begin;
        size_t length;
        unsigned number;
        int condition;
        bool forward;
        while (*cursor == ';' || *cursor == '\n') ++cursor;
        begin = cursor;
        while (*cursor && *cursor != ';' && *cursor != '\n') ++cursor;
        length = (size_t)(cursor - begin);
        while (length > 0u && (*begin == ' ' || *begin == '\t' ||
                               *begin == '\r')) {
            ++begin;
            --length;
        }
        if (codegen64_asm_parse_numeric_label(begin, length, &number)) {
            for (size_t label_index = 0u;
                 label_index < numeric_label_count; ++label_index) {
                if (numeric_labels[label_index].number == number &&
                    numeric_labels[label_index].line_index == line_index) {
                    emit64_label(mod, numeric_labels[label_index].label);
                    break;
                }
            }
            ++line_index;
            lock_prefix = false;
            continue;
        }
        if (codegen64_asm_parse_numeric_branch(begin, length, &condition,
                                               &number, &forward)) {
            size_t selected = SIZE_MAX;
            for (size_t label_index = 0u;
                 label_index < numeric_label_count; ++label_index) {
                NumericAsmLabel* candidate = &numeric_labels[label_index];
                if (candidate->number != number) continue;
                if (forward && candidate->line_index > line_index &&
                    (selected == SIZE_MAX || candidate->line_index <
                        numeric_labels[selected].line_index)) {
                    selected = label_index;
                } else if (!forward && candidate->line_index < line_index &&
                           (selected == SIZE_MAX || candidate->line_index >
                               numeric_labels[selected].line_index)) {
                    selected = label_index;
                }
            }
            if (selected == SIZE_MAX) {
                rcc_error(stmt->loc,
                          "unresolved numeric label in AMD64 inline asm branch");
                break;
            }
            if (condition < 0) {
                emit64_jmp_label(mod, numeric_labels[selected].label);
            } else {
                emit64_jcc_label(mod, condition,
                                 numeric_labels[selected].label);
            }
            ++line_index;
            lock_prefix = false;
            continue;
        }
        if (length == 4u && strncmp(begin, "lock", 4u) == 0) {
            lock_prefix = true;
            ++line_index;
            continue;
        }
        if (!codegen64_emit_asm_instruction(mod, begin, length, lock_prefix)) {
            rcc_error(stmt->loc,
                      "unsupported AMD64 inline asm instruction '%.*s'",
                      (int)length, begin);
            break;
        }
        lock_prefix = false;
        ++line_index;
    }

    for (operand = stmt->asm_outputs; operand; operand = operand->next) {
        if (codegen64_asm_memory_operand(operand)) continue;
        int cc_condition = codegen64_asm_cc_condition(operand);
        if (cc_condition >= 0) {
            /* Materialize the flags the template left behind into a
             * zero-extended byte, then store it like any output. */
            emit64_xor_reg_reg(mod, RAX, RAX);
            emit64_setcc(mod, cc_condition, RAX);
            emit64_push_reg(mod, RAX);
            gen64_lvalue(mod, operand->expr);
            emit64_mov_reg_reg(mod, RCX, RAX);
            emit64_pop_reg(mod, RAX);
            emit64_store_typed(mod, RCX, 0, RAX, operand->expr->type);
            continue;
        }
        int output_register = codegen64_asm_operand_register(operand);
        if (codegen64_asm_is_xmm_register(output_register)) {
            emit64_mov_gpr_from_xmm(mod, RAX, output_register - 64,
                                    codegen64_asm_xmm_operand_width(operand));
            emit64_push_reg(mod, RAX);
        } else {
            emit64_push_reg(mod, output_register);
        }
        gen64_lvalue(mod, operand->expr);
        emit64_mov_reg_reg(mod, RCX, RAX);
        emit64_pop_reg(mod, RAX);
        emit64_store_typed(mod, RCX, 0, RAX, operand->expr->type);
    }
    if (preserve_rbx) emit64_pop_reg(mod, RBX);
asm_cleanup:
    rcc_free(expanded_template);
    rcc_free(immediate_flags);
    rcc_free(immediate_values);
    rcc_free(template_registers);
    rcc_free(memory_flags);
    codegen64_asm_free_memory_texts(template_memory_texts, template_count);
    rcc_free(memory_address_operands);
    rcc_free(inputs);
    rcc_free(registers);
}

/* Keep C++ default initialization from zeroing scalar subobjects as a side
 * effect of constructor, DMI, or vptr setup.  Value initialization and
 * aggregate initialization retain their own zero-initialization rules. */
static bool gen64_local_initializer_requires_zero(
    Type* type, const Expr* initializer) {
    if (!rcc_parser_is_cxx_mode()) return true;
    if (!initializer) return false;
    if (initializer->kind == EXPR_COMPOUND &&
        (initializer->compound_constructor ||
         initializer->compound_cxx_default_member_init_only ||
         initializer->compound_copy_init)) {
        return false;
    }
    if (type && (type->kind == TYPE_STRUCT || type->kind == TYPE_UNION) &&
        initializer->kind == EXPR_CALL && initializer->type &&
        type_is_compatible(type, initializer->type)) {
        return false;
    }
    return true;
}

static void gen64_stmt(Module* mod, Stmt* stmt) {
    uint32_t debug_line_start;
    if (!stmt) return;
    debug_line_start = code_offset(mod);
    stmt->debug_line_valid = false;
    stmt->debug_code_start = debug_line_start;
    stmt->debug_code_end = debug_line_start;

    switch (stmt->kind) {
        case STMT_EXPR:
            if (stmt->expr) {
                CleanupCodegen64* full_expression_marker = active_cleanups64;
                gen64_expr(mod, stmt->expr);
                gen64_cleanups_until(mod, full_expression_marker);
                discard64_cleanups_until(full_expression_marker);
            }
            break;

        case STMT_BLOCK: {
            CleanupCodegen64* marker = active_cleanups64;
            VLAScopeCodegen64* vla_marker = active_vla_scopes64;
            if (!stmt->block_no_scope) {
                stmt->debug_code_start = code_offset(mod);
            }
            if (!stmt->block_no_scope && stmt->vla_stack_offset < 0) {
                emit64_mov_mem_reg(mod, RBP, stmt->vla_stack_offset, RSP);
            }
            for (StmtList* s = stmt->block_stmts; s; s = s->next) {
                gen64_stmt(mod, s->stmt);
            }
            if (!stmt->block_no_scope) {
                gen64_cleanups_until(mod, marker);
                discard64_cleanups_until(marker);
                gen64_vla_scopes_until(mod, vla_marker);
                discard64_vla_scopes_until(vla_marker);
            }
            if (!stmt->block_no_scope && stmt->vla_stack_offset < 0) {
                emit64_mov_reg_mem(mod, RSP, RBP, stmt->vla_stack_offset);
            }
            if (!stmt->block_no_scope) {
                stmt->debug_code_end = code_offset(mod);
            }
            break;
        }

        case STMT_IF: {
            CleanupCodegen64* full_expression_marker = active_cleanups64;
            int false_cleanup_label = new_label64();
            int then_label = new_label64();
            int else_label = new_label64();
            int end_label = new_label64();

            gen64_expr(mod, stmt->if_cond);
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_jcc_label(mod, CC64_E, false_cleanup_label);
            gen64_cleanups_until(mod, full_expression_marker);
            emit64_jmp_label(mod, then_label);
            emit64_label(mod, false_cleanup_label);
            gen64_cleanups_until(mod, full_expression_marker);
            emit64_jmp_label(mod, else_label);
            discard64_cleanups_until(full_expression_marker);

            emit64_label(mod, then_label);
            gen64_scoped_stmt(mod, stmt->if_then);

            if (stmt->if_else) {
                emit64_jmp_label(mod, end_label);
            }

            emit64_label(mod, else_label);

            if (stmt->if_else) {
                gen64_scoped_stmt(mod, stmt->if_else);
                emit64_label(mod, end_label);
            }
            break;
        }

        case STMT_WHILE: {
            CleanupCodegen64* loop_marker = active_cleanups64;
            VLAScopeCodegen64* vla_loop_marker = active_vla_scopes64;
            CleanupCodegen64* old_break_cleanup = break_cleanup_marker64;
            CleanupCodegen64* old_continue_cleanup =
                continue_cleanup_marker64;
            VLAScopeCodegen64* old_break_vla = break_vla_marker64;
            VLAScopeCodegen64* old_continue_vla = continue_vla_marker64;
            int start_label = new_label64();
            int end_label = new_label64();
            int false_cleanup_label = new_label64();
            int body_label = new_label64();
            int old_break = break_label64;
            int old_continue = continue_label64;
            break_label64 = end_label;
            continue_label64 = start_label;
            break_cleanup_marker64 = loop_marker;
            continue_cleanup_marker64 = loop_marker;
            break_vla_marker64 = vla_loop_marker;
            continue_vla_marker64 = vla_loop_marker;

            emit64_label(mod, start_label);
            CleanupCodegen64* full_expression_marker = active_cleanups64;
            gen64_expr(mod, stmt->while_cond);
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_jcc_label(mod, CC64_E, false_cleanup_label);
            gen64_cleanups_until(mod, full_expression_marker);
            emit64_jmp_label(mod, body_label);
            emit64_label(mod, false_cleanup_label);
            gen64_cleanups_until(mod, full_expression_marker);
            emit64_jmp_label(mod, end_label);
            discard64_cleanups_until(full_expression_marker);

            emit64_label(mod, body_label);
            gen64_scoped_stmt(mod, stmt->while_body);

            emit64_jmp_label(mod, start_label);
            emit64_label(mod, end_label);

            break_label64 = old_break;
            continue_label64 = old_continue;
            break_cleanup_marker64 = old_break_cleanup;
            continue_cleanup_marker64 = old_continue_cleanup;
            break_vla_marker64 = old_break_vla;
            continue_vla_marker64 = old_continue_vla;
            break;
        }

        case STMT_DO: {
            CleanupCodegen64* loop_marker = active_cleanups64;
            VLAScopeCodegen64* vla_loop_marker = active_vla_scopes64;
            CleanupCodegen64* old_break_cleanup = break_cleanup_marker64;
            CleanupCodegen64* old_continue_cleanup =
                continue_cleanup_marker64;
            VLAScopeCodegen64* old_break_vla = break_vla_marker64;
            VLAScopeCodegen64* old_continue_vla = continue_vla_marker64;
            int start_label = new_label64();
            int end_label = new_label64();
            int cond_label = new_label64();
            int true_cleanup_label = new_label64();
            int old_break = break_label64;
            int old_continue = continue_label64;
            break_label64 = end_label;
            continue_label64 = cond_label;
            break_cleanup_marker64 = loop_marker;
            continue_cleanup_marker64 = loop_marker;
            break_vla_marker64 = vla_loop_marker;
            continue_vla_marker64 = vla_loop_marker;

            emit64_label(mod, start_label);
            gen64_scoped_stmt(mod, stmt->while_body);

            emit64_label(mod, cond_label);
            CleanupCodegen64* full_expression_marker = active_cleanups64;
            gen64_expr(mod, stmt->while_cond);
            emit64_test_reg_reg(mod, RAX, RAX);
            emit64_jcc_label(mod, CC64_NE, true_cleanup_label);
            gen64_cleanups_until(mod, full_expression_marker);
            emit64_jmp_label(mod, end_label);
            emit64_label(mod, true_cleanup_label);
            gen64_cleanups_until(mod, full_expression_marker);
            emit64_jmp_label(mod, start_label);
            discard64_cleanups_until(full_expression_marker);

            emit64_label(mod, end_label);

            break_label64 = old_break;
            continue_label64 = old_continue;
            break_cleanup_marker64 = old_break_cleanup;
            continue_cleanup_marker64 = old_continue_cleanup;
            break_vla_marker64 = old_break_vla;
            continue_vla_marker64 = old_continue_vla;
            break;
        }

        case STMT_FOR: {
            CleanupCodegen64* marker = active_cleanups64;
            VLAScopeCodegen64* vla_marker = active_vla_scopes64;
            CleanupCodegen64* old_break_cleanup = break_cleanup_marker64;
            CleanupCodegen64* old_continue_cleanup =
                continue_cleanup_marker64;
            VLAScopeCodegen64* old_break_vla = break_vla_marker64;
            VLAScopeCodegen64* old_continue_vla = continue_vla_marker64;
            int start_label = new_label64();
            int end_label = new_label64();
            int inc_label = new_label64();
            int old_break = break_label64;
            int old_continue = continue_label64;
            break_label64 = end_label;
            continue_label64 = inc_label;

            if (stmt->vla_stack_offset < 0) {
                emit64_mov_mem_reg(mod, RBP, stmt->vla_stack_offset, RSP);
            }
            if (stmt->for_init) {
                gen64_stmt(mod, stmt->for_init);
            }
            break_cleanup_marker64 = active_cleanups64;
            continue_cleanup_marker64 = active_cleanups64;
            break_vla_marker64 = vla_marker;
            continue_vla_marker64 = active_vla_scopes64;

            emit64_label(mod, start_label);

            if (stmt->for_cond) {
                CleanupCodegen64* full_expression_marker = active_cleanups64;
                int false_cleanup_label = new_label64();
                int body_label = new_label64();
                gen64_expr(mod, stmt->for_cond);
                emit64_test_reg_reg(mod, RAX, RAX);
                emit64_jcc_label(mod, CC64_E, false_cleanup_label);
                gen64_cleanups_until(mod, full_expression_marker);
                emit64_jmp_label(mod, body_label);
                emit64_label(mod, false_cleanup_label);
                gen64_cleanups_until(mod, full_expression_marker);
                emit64_jmp_label(mod, end_label);
                discard64_cleanups_until(full_expression_marker);
                emit64_label(mod, body_label);
            }

            gen64_scoped_stmt(mod, stmt->for_body);

            emit64_label(mod, inc_label);
            if (stmt->for_inc) {
                CleanupCodegen64* full_expression_marker = active_cleanups64;
                gen64_expr(mod, stmt->for_inc);
                gen64_cleanups_until(mod, full_expression_marker);
                discard64_cleanups_until(full_expression_marker);
            }

            emit64_jmp_label(mod, start_label);
            emit64_label(mod, end_label);
            gen64_cleanups_until(mod, marker);
            discard64_cleanups_until(marker);
            gen64_vla_scopes_until(mod, vla_marker);
            discard64_vla_scopes_until(vla_marker);
            if (stmt->vla_stack_offset < 0) {
                emit64_mov_reg_mem(mod, RSP, RBP, stmt->vla_stack_offset);
            }

            break_label64 = old_break;
            continue_label64 = old_continue;
            break_cleanup_marker64 = old_break_cleanup;
            continue_cleanup_marker64 = old_continue_cleanup;
            break_vla_marker64 = old_break_vla;
            continue_vla_marker64 = old_continue_vla;
            break;
        }

        case STMT_SWITCH: {
            SwitchCodegenContext64 context = {0};
            SwitchCodegenContext64* old_switch = current_switch_codegen64;
            CleanupCodegen64* switch_marker = active_cleanups64;
            VLAScopeCodegen64* vla_switch_marker = active_vla_scopes64;
            CleanupCodegen64* old_break_cleanup = break_cleanup_marker64;
            VLAScopeCodegen64* old_break_vla = break_vla_marker64;
            int old_break = break_label64;
            int end_label = new_label64();
            context.control_type = codegen64_switch_control_type(
                stmt->switch_expr ? stmt->switch_expr->type : NULL);
            context.default_label = -1;
            context.previous = old_switch;
            codegen64_collect_switch_cases(stmt->switch_body, &context);

            CleanupCodegen64* full_expression_marker = active_cleanups64;
            gen64_expr(mod, stmt->switch_expr);
            emit64_sub_reg_imm(mod, RSP, 16);
            emit64_mov_mem_reg(mod, RSP, 0, RAX);
            gen64_cleanups_until(mod, full_expression_marker);
            discard64_cleanups_until(full_expression_marker);
            emit64_mov_reg_mem(mod, RAX, RSP, 0);
            emit64_add_reg_imm(mod, RSP, 16);
            for (SwitchCaseCodegen64* item = context.cases; item;
                 item = item->next) {
                uint64_t signed_imm32 = (uint64_t)(int64_t)(int32_t)item->bits;
                if (item->bits == signed_imm32) {
                    emit64_cmp_reg_imm(mod, RAX, (int32_t)item->bits);
                } else {
                    emit64_mov_reg_imm64(mod, RCX, item->bits);
                    emit64_cmp_reg_reg(mod, RAX, RCX);
                }
                emit64_jcc_label(mod, CC64_E, item->label);
            }
            emit64_jmp_label(mod, context.default_label >= 0
                ? context.default_label : end_label);

            break_label64 = end_label;
            break_cleanup_marker64 = switch_marker;
            break_vla_marker64 = vla_switch_marker;
            current_switch_codegen64 = &context;
            gen64_stmt(mod, stmt->switch_body);
            current_switch_codegen64 = old_switch;
            break_label64 = old_break;
            break_cleanup_marker64 = old_break_cleanup;
            break_vla_marker64 = old_break_vla;
            emit64_label(mod, end_label);
            codegen64_release_switch_cases(context.cases);
            break;
        }

        case STMT_CASE: {
            SwitchCaseCodegen64* item = codegen64_find_switch_case(
                current_switch_codegen64, stmt);
            if (item) emit64_label(mod, item->label);
            gen64_stmt(mod, stmt->case_stmt);
            break;
        }

        case STMT_DEFAULT:
            if (current_switch_codegen64 &&
                current_switch_codegen64->default_statement == stmt) {
                emit64_label(mod, current_switch_codegen64->default_label);
            }
            gen64_stmt(mod, stmt->default_stmt);
            break;

        case STMT_GOTO:
            if (!gen64_cleanup_count(mod, stmt->goto_cleanup_count)) {
                rcc_error(stmt->loc, "invalid C++ goto cleanup path");
                break;
            }
            if (!gen64_vla_count(mod, stmt->goto_vla_count)) {
                rcc_error(stmt->loc, "invalid VLA goto path");
                break;
            }
            emit64_jmp_label(mod, codegen64_named_label(stmt->goto_label));
            break;

        case STMT_LABEL:
            emit64_label(mod, codegen64_named_label(stmt->label_name));
            gen64_stmt(mod, stmt->label_stmt);
            break;

        case STMT_RETURN:
            {
            CleanupCodegen64* full_expression_marker = active_cleanups64;
            if (stmt->return_val) {
                if (current_function_return_type64 &&
                    current_function_return_type64->kind == TYPE_PTR &&
                    current_function_return_type64->is_reference) {
                    /* C++ references use the pointer ABI.  A reference
                     * return carries the lvalue address, not its value. */
                    if (stmt->return_reference_temporary_offset < 0) {
                        if (!gen64_local_initializer(
                                mod, current_function_return_type64->base,
                                stmt->return_val,
                                stmt->return_reference_temporary_offset)) {
                            rcc_error(stmt->loc,
                                      "cannot materialize scalar reference return");
                        }
                        emit64_lea(mod, RAX, RBP,
                                   stmt->return_reference_temporary_offset);
                    } else {
                        gen64_lvalue(mod, stmt->return_val);
                        gen64_cxx_reference_adjustment(
                            mod, stmt->return_val);
                    }
                } else if (current_function_return_type64 &&
                    (current_function_return_type64->kind == TYPE_STRUCT ||
                     current_function_return_type64->kind == TYPE_UNION ||
                     current_function_return_type64->kind == TYPE_VECTOR ||
                     type_is_cxx_member_function_pointer(
                         current_function_return_type64))) {
                    int size = current_function_return_type64->size;
                    Gen64AggregateClass return_class =
                        gen64_classify_aggregate(
                            current_function_return_type64);
                    if (current_function_return_type64->kind == TYPE_VECTOR ||
                        type_is_cxx_member_function_pointer(
                            current_function_return_type64)) {
                        gen64_expr(mod, stmt->return_val);
                    } else if (type_is_complex(
                                   current_function_return_type64) &&
                               !gen64_expr_is_lvalue(stmt->return_val) &&
                               !gen64_expr_is_xvalue(stmt->return_val)) {
                        gen64_expr(mod, stmt->return_val);
                    } else if (stmt->return_val->kind == EXPR_VA_ARG) {
                        gen64_expr(mod, stmt->return_val);
                    } else {
                        gen64_lvalue(mod, stmt->return_val);
                    }
                    emit64_mov_reg_reg(mod, RCX, RAX);
                    if (return_class.memory) {
                        int offset = 0;
                        emit64_mov_reg_mem(mod, R11, RBP,
                                           current_function_sret_offset64);
                        while (offset + 8 <= size) {
                            emit64_mov_reg_mem(mod, RAX, RCX, offset);
                            emit64_mov_mem_reg(mod, R11, offset, RAX);
                            offset += 8;
                        }
                        while (offset < size) {
                            emit64_load_typed(mod, RAX, RCX, offset,
                                              type_uchar);
                            emit64_store_typed(mod, R11, offset, RAX,
                                               type_uchar);
                            ++offset;
                        }
                        emit64_mov_reg_reg(mod, RAX, R11);
                    } else {
                        int gp_return = 0;
                        int fp_return = 0;
                        for (int index = 0; index < return_class.count;
                             ++index) {
                            if (return_class.classes[index] ==
                                GEN64_CLASS_INTEGER) {
                                emit64_mov_reg_mem(
                                    mod,
                                    gp_return++ == 0 ? RAX : RDX,
                                    RCX, index * 8);
                            } else {
                                emit64_mov_xmm_from_memory(
                                    mod, fp_return++, RCX, index * 8, 8);
                            }
                        }
                    }
                } else {
                    Type* source_type = stmt->return_val->type;
                    bool floating_conversion =
                        (gen64_is_floating(source_type) &&
                         type_is_integer(current_function_return_type64)) ||
                        (type_is_integer(source_type) &&
                         gen64_is_floating(current_function_return_type64)) ||
                        (gen64_is_floating(source_type) &&
                         gen64_is_floating(current_function_return_type64));
                    if (floating_conversion) {
                        Expr converted_return = {0};
                        converted_return.kind = EXPR_CAST;
                        converted_return.loc = stmt->return_val->loc;
                        converted_return.fenv_round_mode =
                            stmt->return_val->fenv_round_mode;
                        converted_return.type =
                            current_function_return_type64;
                        converted_return.cast_type =
                            current_function_return_type64;
                        converted_return.cast_expr = stmt->return_val;
                        gen64_expr(mod, &converted_return);
                    } else {
                        gen64_expr(mod, stmt->return_val);
                    }
                }
                if (type_is_integer(current_function_return_type64) ||
                    (current_function_return_type64 &&
                     current_function_return_type64->kind == TYPE_ENUM)) {
                    emit64_normalize_atomic_value(
                        mod, RAX, current_function_return_type64);
                }
            }
            if (stmt->return_val && active_cleanups64 !=
                    full_expression_marker) {
                emit64_push_reg(mod, RAX);
                emit64_push_reg(mod, RDX);
                gen64_cleanups_until(mod, full_expression_marker);
                discard64_cleanups_until(full_expression_marker);
                emit64_pop_reg(mod, RDX);
                emit64_pop_reg(mod, RAX);
            }
            if (active_cxx_exception_frame_offset64 != INT_MAX) {
                if (stmt->return_val) {
                    emit64_push_reg(mod, RAX);
                    emit64_push_reg(mod, RDX);
                }
                gen64_cxx_exception_release_frame(
                    mod, active_cxx_exception_frame_offset64);
                if (stmt->return_val) {
                    emit64_pop_reg(mod, RDX);
                    emit64_pop_reg(mod, RAX);
                }
            }
            if (active_cleanups64) {
                if (stmt->return_val) {
                    emit64_push_reg(mod, RAX);
                    emit64_push_reg(mod, RDX);
                }
                gen64_cleanups_until(mod, NULL);
                if (stmt->return_val) {
                    emit64_pop_reg(mod, RDX);
                    emit64_pop_reg(mod, RAX);
                }
            }
            gen64_vla_scopes_until(mod, NULL);
            gen64_cxx_destroy_current_function_subobjects(mod);
            if (stmt->return_val &&
                gen64_is_floating(current_function_return_type64)) {
                emit64_mov_xmm_from_gpr(
                    mod, 0, RAX,
                    gen64_float_width(current_function_return_type64));
            }
            gen64_function_epilogue(
                mod, current_function_va_overflow_base_offset64);
            break;
            }

        case STMT_BREAK:
            if (break_label64 >= 0) {
                gen64_cleanups_until(mod, break_cleanup_marker64);
                gen64_vla_scopes_until(mod, break_vla_marker64);
                emit64_jmp_label(mod, break_label64);
            }
            break;

        case STMT_CONTINUE:
            if (continue_label64 >= 0) {
                gen64_cleanups_until(mod, continue_cleanup_marker64);
                gen64_vla_scopes_until(mod, continue_vla_marker64);
                emit64_jmp_label(mod, continue_label64);
            }
            break;

        case STMT_DECL: {
            Decl* d = stmt->decl;
            if (d && d->kind == DECL_TYPEDEF) {
                gen64_typeof_runtime_evaluations(mod, d->typedef_type);
                gen64_vla_typedef_bound_evaluations(
                    mod, d->typedef_type, d, false);
                break;
            }
            if (d->kind == DECL_VAR && d->var_is_static_local &&
                d->var_reference_temporary_guard) {
                if (!gen64_guarded_static_initializer(mod, d)) {
                    rcc_error(d->loc,
                              "cannot initialize static object for '%s'",
                              d->name);
                }
                break;
            }
            if (d->kind == DECL_VAR &&
                (d->var_is_static_local || d->var_is_block_extern)) break;
            CleanupCodegen64* initializer_marker = active_cleanups64;
            if (d->kind == DECL_VAR && !d->var_is_vla &&
                d->var_vla_extent_count > 0) {
                int extent_slot = 0;
                gen64_typeof_runtime_evaluations(mod, d->type);
                gen64_vla_extents(mod, d->type, NULL, NULL, d,
                                  &extent_slot);
            }
            if (d->kind == DECL_VAR && d->var_is_vla) {
                gen64_vla_alloc(mod, d);
                record64_vla_scope(d);
            } else if (d->kind == DECL_VAR &&
                       (d->var_init ||
                       (d->type &&
                        gen64_type_has_vtable_storage(d->type)))) {
                    if (d->type && d->var_init &&
                        gen64_local_initializer_requires_zero(
                            d->type, d->var_init) &&
                        (d->type->kind == TYPE_ARRAY ||
                                d->type->kind == TYPE_STRUCT ||
                                d->type->kind == TYPE_UNION ||
                                d->type->kind == TYPE_VECTOR)) {
                    gen64_zero_local_storage(mod, d->var_offset,
                                             (size_t)d->type->size);
                }
                if (d->var_init &&
                    d->var_reference_temporary_offset < 0 &&
                    d->var_reference_temporary_owner &&
                    d->var_reference_temporary_owner
                        ->var_reference_temporary_alternate_type) {
                    if (!gen64_conditional_reference_temporary_initializer(
                            mod, d)) {
                        rcc_error(
                            d->loc,
                            "cannot initialize conditional reference temporary for '%s'",
                            d->name);
                    } else {
                        emit64_store_typed(
                            mod, RBP, d->var_offset, RAX, d->type);
                    }
                } else if (d->var_init &&
                    d->var_reference_temporary_offset < 0) {
                    Expr* temporary_source =
                        d->var_reference_temporary_source
                            ? d->var_reference_temporary_source
                            : gen64_reference_temporary_source(d->var_init);
                    Expr* initializer = temporary_source
                        ? temporary_source : d->var_init;
                    Type* temporary_type = d->var_reference_temporary_owner
                        ? d->var_reference_temporary_owner->type
                        : d->type->base;
                    if (!d->var_reference_temporary_owner &&
                        initializer->type &&
                        (initializer->type->kind == TYPE_STRUCT ||
                         initializer->type->kind == TYPE_UNION ||
                         initializer->type->kind == TYPE_VECTOR)) {
                        temporary_type = initializer->type;
                    }
                    bool call_result_storage = temporary_type &&
                        (temporary_type->kind == TYPE_STRUCT ||
                         temporary_type->kind == TYPE_UNION ||
                         temporary_type->kind == TYPE_VECTOR) &&
                        initializer->kind == EXPR_CALL &&
                        initializer->call_result_offset ==
                            d->var_reference_temporary_offset;
                    if (!call_result_storage && temporary_type &&
                        (temporary_type->kind == TYPE_STRUCT ||
                         temporary_type->kind == TYPE_UNION ||
                         temporary_type->kind == TYPE_VECTOR)) {
                        gen64_zero_local_storage(
                            mod, d->var_reference_temporary_offset,
                            (size_t)temporary_type->size);
                    }
                    if (call_result_storage) {
                        gen64_expr(mod, initializer);
                    } else if (!gen64_local_initializer(
                                   mod, temporary_type, initializer,
                                   d->var_reference_temporary_offset)) {
                        rcc_error(
                            d->loc,
                            "cannot initialize reference temporary for '%s'",
                            d->name);
                    }
                    if (!call_result_storage) {
                        gen64_local_vtable_init(
                            mod, temporary_type, RBP,
                            d->var_reference_temporary_offset);
                    }
                    if (d->var_reference_temporary_source) {
                        bool replaced = false;
                        Expr* subobject =
                            gen64_static_reference_subobject_rebase(
                                d->var_init,
                                d->var_reference_temporary_source,
                                d->var_reference_temporary_owner,
                                &replaced);
                        if (!subobject || !replaced) {
                            rcc_error(d->loc,
                                      "cannot rebase local reference subobject for '%s'",
                                      d->name);
                            return;
                        }
                        gen64_lvalue(mod, subobject);
                    } else {
                        emit64_lea(mod, RAX, RBP,
                                   d->var_reference_temporary_offset);
                        gen64_cxx_reference_adjustment_force(mod, d->var_init);
                    }
                    emit64_store_typed(mod, RBP, d->var_offset, RAX, d->type);
                } else if (d->var_init &&
                           !gen64_local_initializer(mod, d->type, d->var_init,
                                                    d->var_offset)) {
                    rcc_error(d->loc, "unsupported local initializer for '%s'",
                              d->name);
                }
                gen64_local_vtable_init(mod, d->type, RBP,
                                        d->var_offset);
            }
            gen64_cleanups_until(mod, initializer_marker);
            discard64_cleanups_until(initializer_marker);
            if (d->kind == DECL_VAR && d->var_cleanup) {
                CleanupCodegen64* cleanup = rcc_alloc(sizeof(*cleanup));
                cleanup->expression = d->var_cleanup;
                cleanup->previous = active_cleanups64;
                cleanup->guard_abort = NULL;
                cleanup->declaration = d;
                cleanup->exception_frame_offset =
                    active_cxx_exception_cleanup_frame_offset64;
                cleanup->exception_registered = false;
                cleanup->static_initializer_rollback = false;
                active_cleanups64 = cleanup;
                if (cxx_exception_cleanup_registration_enabled64 &&
                    active_cxx_exception_cleanup_frame_offset64 != INT_MAX) {
                    gen64_cxx_exception_register_cleanup(mod, cleanup);
                }
            }
            if (d->kind == DECL_VAR && d->var_cleanups) {
                CleanupCodegen64* cleanup = rcc_alloc(sizeof(*cleanup));
                cleanup->plan = d->var_cleanups;
                cleanup->previous = active_cleanups64;
                cleanup->guard_abort = NULL;
                cleanup->declaration = d;
                cleanup->exception_frame_offset =
                    active_cxx_exception_cleanup_frame_offset64;
                cleanup->exception_registered = false;
                cleanup->static_initializer_rollback = false;
                active_cleanups64 = cleanup;
                if (cxx_exception_cleanup_registration_enabled64 &&
                    active_cxx_exception_cleanup_frame_offset64 != INT_MAX &&
                    gen64_cxx_cleanup_plan_registerable(d->var_cleanups)) {
                    gen64_cxx_exception_register_plan(
                        mod, d->var_cleanups,
                        active_cxx_exception_cleanup_frame_offset64);
                    cleanup->exception_registered = true;
                }
            }
            break;
        }

        case STMT_NULL:
            break;

        case STMT_ASM:
            gen64_asm_stmt(mod, stmt);
            break;

        case STMT_TRY:
            gen64_cxx_try(mod, stmt);
            break;

        case STMT_THROW:
            gen64_cxx_throw(mod, stmt);
            break;

        default:
            /* Keep the backend total over the AST instead of treating a new
             * statement kind as an empty statement. */
            rcc_error(stmt ? stmt->loc : (SourceLoc){"<statement>", 0, 0},
                      "unsupported statement kind in AMD64 code generation");
            break;
    }
    stmt->debug_code_end = code_offset(mod);
    if (mod->debug_legacy_statement_lines &&
        stmt->loc.line > 0 && code_offset(mod) > debug_line_start) {
        stmt->debug_line_offset = debug_line_start;
        stmt->debug_line_valid = true;
    }
}

/* ═══════════════════════════════════════
 * Function Code Generation (64-bit)
 * ═══════════════════════════════════════ */

static bool gen64_shift_local_offsets(Stmt* statement, int shift) {
    if (!statement || shift == 0) return true;
    switch (statement->kind) {
        case STMT_BLOCK:
            for (StmtList* item = statement->block_stmts; item;
                 item = item->next) {
                if (!gen64_shift_local_offsets(item->stmt, shift)) {
                    return false;
                }
            }
            return true;
        case STMT_IF:
            return gen64_shift_local_offsets(statement->if_then, shift) &&
                   gen64_shift_local_offsets(statement->if_else, shift);
        case STMT_WHILE:
        case STMT_DO:
            return gen64_shift_local_offsets(statement->while_body, shift);
        case STMT_FOR:
            return gen64_shift_local_offsets(statement->for_init, shift) &&
                   gen64_shift_local_offsets(statement->for_body, shift);
        case STMT_SWITCH:
            return gen64_shift_local_offsets(statement->switch_body, shift);
        case STMT_CASE:
            return gen64_shift_local_offsets(statement->case_stmt, shift);
        case STMT_DEFAULT:
            return gen64_shift_local_offsets(statement->default_stmt, shift);
        case STMT_LABEL:
            return gen64_shift_local_offsets(statement->label_stmt, shift);
        case STMT_TRY:
            if (statement->try_frame_offset < 0) {
                int64_t shifted = (int64_t)statement->try_frame_offset - shift;
                if (shifted < INT_MIN) {
                    rcc_error(statement->loc,
                              "function stack frame exceeds compiler limits");
                    return false;
                }
                statement->try_frame_offset = (int)shifted;
            }
            if (!gen64_shift_local_offsets(statement->try_body, shift)) {
                return false;
            }
            for (CxxCatch* handler = statement->try_catches; handler;
                 handler = handler->next) {
                if (!gen64_shift_local_offsets(handler->body, shift)) {
                    return false;
                }
            }
            return true;
        case STMT_DECL:
            if (statement->decl && statement->decl->kind == DECL_VAR &&
                !statement->decl->var_is_global &&
                statement->decl->var_offset < 0) {
                int64_t shifted = (int64_t)statement->decl->var_offset - shift;
                if (shifted < INT_MIN) {
                    rcc_error(statement->decl->loc,
                              "function stack frame exceeds compiler limits");
                    return false;
                }
                statement->decl->var_offset = (int)shifted;
            }
            return true;
        default:
            return true;
    }
}

static bool gen64_local_parameter_overlap_shift(
    Stmt* statement, int64_t parameter_frame_size, int64_t* shift,
    int* alignment) {
    if (!statement || !shift || !alignment) return true;
    switch (statement->kind) {
        case STMT_BLOCK:
            for (StmtList* item = statement->block_stmts; item;
                 item = item->next) {
                if (!gen64_local_parameter_overlap_shift(
                        item->stmt, parameter_frame_size, shift, alignment)) {
                    return false;
                }
            }
            return true;
        case STMT_IF:
            return gen64_local_parameter_overlap_shift(
                       statement->if_then, parameter_frame_size, shift,
                       alignment) &&
                   gen64_local_parameter_overlap_shift(
                       statement->if_else, parameter_frame_size, shift,
                       alignment);
        case STMT_WHILE:
        case STMT_DO:
            return gen64_local_parameter_overlap_shift(
                statement->while_body, parameter_frame_size, shift,
                alignment);
        case STMT_FOR:
            return gen64_local_parameter_overlap_shift(
                       statement->for_init, parameter_frame_size, shift,
                       alignment) &&
                   gen64_local_parameter_overlap_shift(
                       statement->for_body, parameter_frame_size, shift,
                       alignment);
        case STMT_SWITCH:
            return gen64_local_parameter_overlap_shift(
                statement->switch_body, parameter_frame_size, shift,
                alignment);
        case STMT_CASE:
            return gen64_local_parameter_overlap_shift(
                statement->case_stmt, parameter_frame_size, shift,
                alignment);
        case STMT_DEFAULT:
            return gen64_local_parameter_overlap_shift(
                statement->default_stmt, parameter_frame_size, shift,
                alignment);
        case STMT_LABEL:
            return gen64_local_parameter_overlap_shift(
                statement->label_stmt, parameter_frame_size, shift,
                alignment);
        case STMT_TRY:
            if (!gen64_local_parameter_overlap_shift(
                    statement->try_body, parameter_frame_size, shift,
                    alignment)) {
                return false;
            }
            for (CxxCatch* handler = statement->try_catches; handler;
                 handler = handler->next) {
                if (!gen64_local_parameter_overlap_shift(
                        handler->body, parameter_frame_size, shift,
                        alignment)) {
                    return false;
                }
            }
            return true;
        case STMT_DECL: {
            Decl* declaration = statement->decl;
            int64_t occupied_end;
            int local_alignment;
            if (!declaration || declaration->kind != DECL_VAR ||
                declaration->var_is_global || declaration->var_is_vla ||
                declaration->var_offset >= 0 || !declaration->type ||
                declaration->type->size <= 0) {
                return true;
            }
            occupied_end = (int64_t)declaration->var_offset +
                           declaration->type->size;
            if (occupied_end + parameter_frame_size > *shift) {
                *shift = occupied_end + parameter_frame_size;
            }
            local_alignment = declaration->type->has_explicit_alignment &&
                              declaration->type->align > 4
                ? declaration->type->align : 4;
            if (local_alignment > *alignment) *alignment = local_alignment;
            return true;
        }
        default:
            return true;
    }
}

static void gen64_function(Module* mod, Decl* decl) {
    static const int argument_registers[] = {RDI, RSI, RDX, RCX, R8, R9};
    int64_t original_parameter_size = 0;
    Type* return_type = decl->type && decl->type->kind == TYPE_FUNC
        ? decl->type->ret_type : NULL;
    bool aggregate_return = return_type && gen64_is_aggregate(return_type);
    Gen64AggregateClass return_class;
    if (aggregate_return) {
        return_class = gen64_classify_aggregate(return_type);
    } else {
        return_class = gen64_empty_aggregate_class();
    }
    bool memory_result = aggregate_return && return_class.memory;
    bool variadic = decl->type && decl->type->kind == TYPE_FUNC &&
                    decl->type->variadic;
    int64_t parameter_frame_size = (memory_result ? 8 : 0) +
                                   (variadic ? 176 : 0);
    int va_reg_save_offset = variadic ? -(int)parameter_frame_size : 0;
    int local_frame_alignment = 16;
    bool aligned_frame_rebase = false;
    int register_cursor = memory_result ? 1 : 0;
    int float_register_cursor = 0;
    int stack_cursor = 16; /* saved RBP + return address */
    int stack_size;
    int frame_base_spill_offset = 0;
    Type* old_return_type;
    CleanupCodegen64* old_cleanups;
    VLAScopeCodegen64* old_vla_scopes;
    VLAScopeCodegen64* old_break_vla;
    VLAScopeCodegen64* old_continue_vla;
    int old_sret_offset;
    bool old_variadic;
    int old_va_gp_offset;
    int old_va_fp_offset;
    int old_va_overflow_offset;
    int old_va_overflow_base_offset;
    int old_va_reg_save_offset;
    int old_active_frame_offset;
    Decl* old_function_decl;
    DeclList implicit_this_parameter;
    DeclList* all_parameters = decl->func_params;
    if (!decl->func_body) return;

    /* A naked function is an assembly-owned entry point.  It must not receive
     * the normal frame, argument spills, or return epilogue. */
    if (decl->func_is_naked) {
        gen64_stmt(mod, decl->func_body);
        return;
    }

    {
        int64_t ignored_overlap_shift = 0;
        if (!gen64_local_parameter_overlap_shift(
                decl->func_body, parameter_frame_size,
                &ignored_overlap_shift, &local_frame_alignment)) {
            return;
        }
    }
    aligned_frame_rebase = local_frame_alignment > 16;

    if (decl->func_this_param) {
        implicit_this_parameter.decl = decl->func_this_param;
        implicit_this_parameter.next = decl->func_params;
        all_parameters = &implicit_this_parameter;
    }

    for (DeclList* parameter = all_parameters; parameter;
         parameter = parameter->next) {
        Decl* value = parameter->decl;
        bool indirect_class = gen64_cxx_indirect_parameter(value->type);
        int vla_dimensions = value->param_array_type &&
            gen64_type_has_vla_any(value->param_array_type)
            ? gen64_vla_dimension_count(value->param_array_type) : 0;
        int size = value->type && value->type->size > 0
            ? value->type->size : 8;
        int aggregate = !indirect_class && value->type &&
            (value->type->kind == TYPE_STRUCT ||
             value->type->kind == TYPE_UNION ||
             value->type->kind == TYPE_ARRAY ||
             type_is_cxx_member_function_pointer(value->type));
        int units = aggregate ? (size + 7) / 8 : 1;
        int64_t storage = indirect_class ? 8
            : aggregate ? (int64_t)units * 8
                        : ((int64_t)size + 3) & ~INT64_C(3);
        if (value->kind == DECL_PARAM) {
            value->param_is_cxx_indirect = indirect_class;
        }
        original_parameter_size += size;
        original_parameter_size = (original_parameter_size + 3) &
                                  ~INT64_C(3);
        if (vla_dimensions > 0) {
            storage += (int64_t)vla_dimensions * 8;
        }
        parameter_frame_size += storage;
        if (parameter_frame_size > INT_MAX) {
            rcc_error(decl->loc, "function stack frame exceeds compiler limits");
            return;
        }
        value->var_offset = -(int)parameter_frame_size;
        if (vla_dimensions > 0) {
            value->var_vla_extent_offset = value->var_offset + 8;
            value->var_vla_extent_count = vla_dimensions;
        }
    }
    if (parameter_frame_size > original_parameter_size &&
        !gen64_shift_local_offsets(
            decl->func_body,
            (int)(parameter_frame_size - original_parameter_size))) {
        return;
    }
    {
        int64_t overlap_shift = 0;
        int overlap_alignment = 4;
        if (!gen64_local_parameter_overlap_shift(
                decl->func_body, parameter_frame_size, &overlap_shift,
                &overlap_alignment)) {
            return;
        }
        if (overlap_shift > 0) {
            if (overlap_alignment > 1) {
                int64_t remainder = overlap_shift % overlap_alignment;
                if (remainder != 0) {
                    overlap_shift += overlap_alignment - remainder;
                }
            }
            if (overlap_shift > INT_MAX) {
                rcc_error(decl->loc,
                          "function stack frame exceeds compiler limits");
                return;
            }
            if (!gen64_shift_local_offsets(decl->func_body,
                                           (int)overlap_shift)) {
                return;
            }
        }
    }
    stack_size = codegen_required_local_bytes(decl->func_body);
    if (parameter_frame_size > stack_size) {
        if (parameter_frame_size > INT_MAX) {
            rcc_error(decl->loc, "function stack frame exceeds compiler limits");
            return;
        }
        stack_size = (int)parameter_frame_size;
    }
    for (DeclList* parameter = decl->func_params; parameter;
         parameter = parameter->next) {
        if (parameter->decl && parameter->decl->var_cleanups) {
            codegen_assign_cleanup_plan(parameter->decl->var_cleanups,
                                        &stack_size, 8);
        }
    }
    stack_size = codegen_assign_local_vla_extent_slots(
        decl->func_body, stack_size, 8);
    stack_size = codegen_assign_compound_storage(decl->func_body, stack_size,
                                                 8);
    stack_size = codegen_assign_cxx_constructor_storage(
        decl, stack_size, 8);
    if (aligned_frame_rebase) {
        if (stack_size > INT_MAX - 23) {
            rcc_error(decl->loc,
                      "function stack frame exceeds compiler limits");
            return;
        }
        stack_size += 8;
    }
    if (stack_size > INT_MAX - 15) {
        rcc_error(decl->loc, "function stack frame exceeds compiler limits");
        return;
    }
    stack_size = (stack_size + 15) & ~15;
    if (aligned_frame_rebase) frame_base_spill_offset = -stack_size;

    /* Function prologue */
    emit64_push_reg(mod, RBP);
    emit64_mov_reg_reg(mod, RBP, RSP);
    if (aligned_frame_rebase) {
        emit64_mov_reg_reg(mod, R11, RBP);
        emit64_mov_reg_mem(mod, RAX, RBP, 0);
        emit64_mov_mem_reg(mod, RBP, -8, RAX);
        emit64_mov_reg_mem(mod, RAX, RBP, 8);
        emit64_mov_mem_reg(mod, RBP, -16, RAX);
        emit64_mov_reg_imm32(mod, RAX, 0);
        for (int probe = 0;
             probe < (local_frame_alignment - 1 + 4095) / 4096;
             ++probe) {
            emit64_sub_reg_imm(mod, RSP, 4096);
            emit64_mov_mem_reg(mod, RSP, 0, RAX);
        }
        emit64_mov_reg_reg(mod, RAX, R11);
        emit64_mov_reg_imm64(
            mod, R10, ~(uint64_t)(local_frame_alignment - 1));
        emit64_and_reg_reg(mod, RAX, R10);
        emit64_mov_reg_reg(mod, RSP, RAX);
        emit64_mov_reg_mem(mod, R10, R11, -8);
        emit64_mov_reg_mem(mod, RAX, R11, -16);
        emit64_mov_mem_reg(mod, RSP, 0, R10);
        emit64_mov_mem_reg(mod, RSP, 8, RAX);
        emit64_mov_reg_reg(mod, RBP, RSP);
    }
    gen64_static_stack_frame(mod, stack_size);
    if (aligned_frame_rebase) {
        emit64_mov_mem_reg(mod, RBP, frame_base_spill_offset, R11);
    }
    gen64_clear_call_temporary_owners(mod);
    if (memory_result) {
        emit64_mov_mem_reg(mod, RBP, -8, RDI);
    }
    if (variadic) {
        for (int index = 0; index < 6; ++index) {
            emit64_mov_mem_reg(mod, RBP, va_reg_save_offset + index * 8,
                               argument_registers[index]);
        }
        for (int index = 0; index < 8; ++index) {
            /* Scalar C variadic arguments use only the low 32/64 bits of
             * each XMM register. Keep the ABI-mandated 16-byte slot spacing
             * so va_arg can advance fp_offset independently of width. */
            emit64_mov_memory_from_xmm(
                mod, RBP, va_reg_save_offset + 48 + index * 16,
                index, 8);
        }
    }

    /* Sema reserves parameter storage as part of the function frame. Rebuild
     * the full SysV classification and spill every incoming argument before
     * the body so ordinary identifier/member code remains independent of
     * caller-saved registers. */
    register_cursor = memory_result ? 1 : 0;
    float_register_cursor = 0;
    stack_cursor = 16;
    for (DeclList* parameter = all_parameters; parameter;
         parameter = parameter->next) {
        Decl* value = parameter->decl;
        int size = value->type && value->type->size > 0
            ? value->type->size : 8;
        bool indirect_class = gen64_cxx_indirect_parameter(value->type);
        bool aggregate = !indirect_class &&
                         gen64_is_aggregate(value->type);
        Gen64AggregateClass classification;
        if (aggregate) {
            classification = gen64_classify_aggregate(value->type);
        } else {
            classification = gen64_empty_aggregate_class();
        }
        int gp_count = 0;
        int fp_count = 0;
        bool memory_argument = false;
        if (aggregate && !classification.memory) {
            for (int index = 0; index < classification.count; ++index) {
                if (classification.classes[index] == GEN64_CLASS_INTEGER) {
                    ++gp_count;
                } else if (classification.classes[index] ==
                           GEN64_CLASS_SSE) {
                    ++fp_count;
                }
            }
            memory_argument = register_cursor + gp_count > 6 ||
                              float_register_cursor + fp_count > 8;
        } else if (aggregate) {
            memory_argument = true;
        } else if (value->type && gen64_is_floating(value->type)) {
            memory_argument = float_register_cursor >= 8;
        } else {
            memory_argument = register_cursor >= 6;
        }
        if (!memory_argument && value->type && gen64_is_floating(value->type)) {
            int width = gen64_float_width(value->type);
            emit64_mov_memory_from_xmm(
                mod, RBP, value->var_offset,
                float_register_cursor++, width);
            continue;
        }
        if (!memory_argument && aggregate) {
            for (int index = 0; index < classification.count; ++index) {
                if (classification.classes[index] == GEN64_CLASS_INTEGER) {
                    emit64_mov_mem_reg(
                        mod, RBP, value->var_offset + index * 8,
                        argument_registers[register_cursor++]);
                } else {
                    emit64_mov_gpr_from_xmm(
                        mod, RAX, float_register_cursor++, 8);
                    emit64_mov_mem_reg(
                        mod, RBP, value->var_offset + index * 8, RAX);
                }
            }
        } else if (!memory_argument) {
            if (indirect_class) {
                emit64_mov_mem_reg(
                    mod, RBP, value->var_offset,
                    argument_registers[register_cursor++]);
            } else {
                emit64_store_typed(mod, RBP, value->var_offset,
                                   argument_registers[register_cursor++],
                                   value->type);
            }
        } else {
            int storage = indirect_class ? 8
                : aggregate ? gen64_aggregate_storage(value->type)
                                     : (size + 7) & ~7;
            int incoming_stack_base = RBP;
            if (aligned_frame_rebase) {
                emit64_mov_reg_mem(mod, R11, RBP,
                                   frame_base_spill_offset);
                incoming_stack_base = R11;
            }
            if (indirect_class) {
                emit64_mov_reg_mem(mod, RAX, incoming_stack_base,
                                   stack_cursor);
                emit64_mov_mem_reg(mod, RBP, value->var_offset, RAX);
            } else if (aggregate) {
                gen64_copy_memory(mod, RBP, value->var_offset,
                                  incoming_stack_base, stack_cursor, size);
            } else if (value->type && gen64_is_floating(value->type)) {
                emit64_mov_xmm_from_memory(
                    mod, 0, incoming_stack_base, stack_cursor,
                    gen64_float_width(value->type));
                emit64_mov_memory_from_xmm(
                    mod, RBP, value->var_offset, 0,
                    gen64_float_width(value->type));
            } else {
                emit64_load_typed(mod, RAX, incoming_stack_base,
                                  stack_cursor, value->type);
                emit64_store_typed(mod, RBP, value->var_offset, RAX,
                                   value->type);
            }
            stack_cursor += storage;
        }
    }

    gen64_vla_parameter_extents(mod, decl);

    /* Generate body */
    old_function_decl = current_function_decl64;
    current_function_decl64 = decl;
    old_return_type = current_function_return_type64;
    old_active_frame_offset = active_cxx_exception_frame_offset64;
    old_sret_offset = current_function_sret_offset64;
    old_variadic = current_function_variadic64;
    old_va_gp_offset = current_function_va_gp_offset64;
    old_va_fp_offset = current_function_va_fp_offset64;
    old_va_overflow_offset = current_function_va_overflow_offset64;
    old_va_overflow_base_offset =
        current_function_va_overflow_base_offset64;
    old_va_reg_save_offset = current_function_va_reg_save_offset64;
    current_function_sret_offset64 = memory_result ? -8 : 0;
    current_function_return_type64 = return_type;
    active_cxx_exception_frame_offset64 = INT_MAX;
    active_cxx_exception_cleanup_marker64 = NULL;
    active_cxx_exception_cleanup_frame_offset64 = INT_MAX;
    cxx_exception_cleanup_registration_enabled64 = false;
    current_function_variadic64 = variadic;
    current_function_va_gp_offset64 = register_cursor * 8;
    if (current_function_va_gp_offset64 > 48) {
        current_function_va_gp_offset64 = 48;
    }
    current_function_va_fp_offset64 = 48 + float_register_cursor * 16;
    if (current_function_va_fp_offset64 > 176) {
        current_function_va_fp_offset64 = 176;
    }
    current_function_va_overflow_offset64 = stack_cursor;
    current_function_va_overflow_base_offset64 =
        aligned_frame_rebase ? frame_base_spill_offset : 0;
    current_function_va_reg_save_offset64 = va_reg_save_offset;
    old_cleanups = active_cleanups64;
    old_vla_scopes = active_vla_scopes64;
    old_break_vla = break_vla_marker64;
    old_continue_vla = continue_vla_marker64;
    active_cleanups64 = NULL;
    active_vla_scopes64 = NULL;
    break_vla_marker64 = NULL;
    continue_vla_marker64 = NULL;
    named_codegen_labels64 = NULL;
    for (DeclList* parameter = decl->func_params; parameter;
         parameter = parameter->next) {
        if (parameter->decl && parameter->decl->var_cleanups) {
            CleanupCodegen64* cleanup = rcc_alloc(sizeof(*cleanup));
            cleanup->plan = parameter->decl->var_cleanups;
            cleanup->previous = active_cleanups64;
            cleanup->guard_abort = NULL;
            cleanup->declaration = parameter->decl;
            cleanup->exception_frame_offset = INT_MAX;
            cleanup->exception_registered = false;
            cleanup->static_initializer_rollback = false;
            active_cleanups64 = cleanup;
            if (gen64_cxx_cleanup_plan_registerable(cleanup->plan)) {
                gen64_cxx_exception_register_plan(
                    mod, cleanup->plan, INT_MAX);
                cleanup->exception_registered = true;
            }
        }
    }
    /* Constructor storage initialization is emitted by the complete-object
     * caller.  The constructor symbol itself contains only the user body;
     * this lets a derived constructor invoke a base constructor without
     * reconstructing virtual bases that the most-derived caller already
     * initialized. */
    gen64_stmt(mod, decl->func_body);
    gen64_cleanups_until(mod, NULL);
    gen64_cxx_destroy_current_function_subobjects(mod);
    discard64_cleanups_until(NULL);
    discard64_vla_scopes_until(NULL);
    active_cleanups64 = old_cleanups;
    active_vla_scopes64 = old_vla_scopes;
    break_vla_marker64 = old_break_vla;
    continue_vla_marker64 = old_continue_vla;
    codegen64_release_named_labels();
    current_function_return_type64 = old_return_type;
    current_function_decl64 = old_function_decl;
    active_cxx_exception_frame_offset64 = old_active_frame_offset;
    active_cxx_exception_cleanup_marker64 = NULL;
    active_cxx_exception_cleanup_frame_offset64 = INT_MAX;
    cxx_exception_cleanup_registration_enabled64 = false;
    current_function_sret_offset64 = old_sret_offset;
    current_function_variadic64 = old_variadic;
    current_function_va_gp_offset64 = old_va_gp_offset;
    current_function_va_fp_offset64 = old_va_fp_offset;
    current_function_va_overflow_offset64 = old_va_overflow_offset;
    current_function_va_overflow_base_offset64 =
        old_va_overflow_base_offset;
    current_function_va_reg_save_offset64 = old_va_reg_save_offset;

    /* Function epilogue */
    emit64_mov_reg_imm32(mod, RAX, 0);
    gen64_function_epilogue(
        mod, aligned_frame_rebase ? frame_base_spill_offset : 0);
}

static void codegen_emit_cxx_vtable_thunks64_in_namespace(
    Module* mod, CxxNamespace* ns) {
    if (!mod || !ns) return;
    for (int class_index = 0; class_index < ns->class_count; ++class_index) {
        CxxClass* cls = ns->classes[class_index];
        if (!cls) continue;
        for (int table_index = 0;
             table_index < cls->secondary_vtable_count; ++table_index) {
            CxxSecondaryVtable* table = &cls->secondary_vtables[table_index];
            int base_offset;
            if (!table->entries || table->size <= 0) {
                continue;
            }
            if (table->is_virtual_base) {
                if (table->virtual_base_index < 0 ||
                    table->virtual_base_index >= cls->virtual_base_count ||
                    !cls->virtual_bases ||
                    cls->virtual_bases[table->virtual_base_index].offset < 0) {
                    continue;
                }
                base_offset =
                    cls->virtual_bases[table->virtual_base_index].offset;
            } else {
                if (table->base_index < 0 || !cls->base_offsets ||
                    table->base_index >= cls->base_count) {
                    continue;
                }
                base_offset = cls->base_offsets[table->base_index];
            }
            for (int slot = 0; slot < table->size; ++slot) {
                CxxVtableEntry* entry = &table->entries[slot];
                uint32_t jump_offset;
                uint32_t start;
                if (!entry->entry_symbol || !entry->method ||
                    !entry->method->decl ||
                    !entry->method->decl->link_name) {
                    continue;
                }
                start = code_offset(mod);
                add_func_def64(entry->entry_symbol, start);
                module_add_symbol(mod, entry->entry_symbol, start, true,
                                  MODULE_SYMBOL_CODE, true);
                /* SysV passes the secondary-base pointer in RDI.  Adjust it
                 * to the complete derived object and tail-jump to the real
                 * override, preserving all other argument registers. */
                emit64_sub_reg_imm(mod, RDI, (int32_t)base_offset);
                emit_byte(mod, 0xE9);
                jump_offset = code_offset(mod);
                emit_dword(mod, 0u);
                add_func_call_ref64(decl_link_name(entry->method->decl),
                                    jump_offset);
            }
        }
    }
    for (CxxNamespace* child = ns->children; child; child = child->next) {
        codegen_emit_cxx_vtable_thunks64_in_namespace(mod, child);
    }
}

void codegen_emit_cxx_vtable_thunks64(Module* mod, CxxNamespace* ns) {
    codegen_emit_cxx_vtable_thunks64_in_namespace(mod, ns);
}

/* ═══════════════════════════════════════
 * Main Entry for 64-bit Code Generation
 * ═══════════════════════════════════════ */

/* Mirrors codegen_lazy_static_inline in codegen.c: a C `static inline`
 * definition is generated only when the module references it. */
static bool codegen_lazy_static_inline64(const Decl* declaration) {
    return declaration->kind == DECL_FUNC && declaration->func_body &&
           !declaration->is_module_imported_record &&
           declaration->storage == STORAGE_STATIC &&
           declaration->func_is_inline && !declaration->func_has_cxx_linkage;
}

static bool codegen_function_defined64(const char* name) {
    for (FuncDef64* def = func_defs64; def; def = def->next) {
        if (strcmp(def->name, name) == 0) return true;
    }
    return false;
}

static bool codegen_function_referenced64(const Module* mod, const char* name) {
    for (FuncCallRef64* ref = func_call_refs64; ref; ref = ref->next) {
        if (strcmp(ref->function_name, name) == 0) return true;
    }
    for (int index = 0; index < mod->reloc_count; ++index) {
        const char* target = mod->relocs_arr[index].symbol_name;
        if (target && strcmp(target, name) == 0) return true;
    }
    return false;
}

Module* rcc_codegen64(AST* ast) {
    Module* mod = codegen_new();
    mod->debug_ast = ast;
    mod->debug_statement_ranges = true;
    mod->debug_legacy_statement_lines = true;

    /* Reset label counter */
    label_counter64 = 0;
    active_static_reference_result_call64 = NULL;
    active_static_reference_result_symbol64 = NULL;
    active_static_reference_result_decl64 = NULL;
    label_refs64 = NULL;
    label_defs64 = NULL;
    func_call_refs64 = NULL;
    func_defs64 = NULL;

    codegen_emit_global_data(mod, ast);

    /* First pass: add undefined symbols for external declarations */
    for (DeclList* d = ast->decls; d; d = d->next) {
        if (d->decl->kind == DECL_FUNC &&
            (!d->decl->func_body ||
             d->decl->is_module_imported_record)) {
            /* External function declaration */
            module_add_symbol(mod, decl_link_name(d->decl), 0, false,
                              MODULE_SYMBOL_CODE, true);
            if (d->decl->is_weak) {
                module_mark_symbol_weak_any(mod, decl_link_name(d->decl));
            }
        }
    }

    /* Second pass: generate code for each defined function.  Non-inline
     * definitions are generated in the first round; a static inline is
     * generated once a module reference names it, and rounds repeat while a
     * newly generated body adds such a reference. */
    {
    bool first_round = true;
    for (;;) {
    bool progressed = false;
    for (DeclList* d = ast->decls; d; d = d->next) {
        bool lazy = codegen_lazy_static_inline64(d->decl);
        if (d->decl->kind == DECL_FUNC && d->decl->func_body &&
            !d->decl->is_module_imported_record &&
            (lazy
                 ? (!codegen_function_defined64(decl_link_name(d->decl)) &&
                    codegen_function_referenced64(
                        mod, decl_link_name(d->decl)))
                 : first_round)) {
            if (lazy) progressed = true;
            /* Itanium member-function pointers reserve the low bit of a
             * direct function address to distinguish virtual slots. */
            if ((code_offset(mod) & 1u) != 0u) {
                emit_byte(mod, 0x90);
            }
            /* Record function start offset */
            uint32_t func_start = code_offset(mod);

            add_func_def64(decl_link_name(d->decl), func_start);

            if (strcmp(d->decl->name, "main") == 0) {
                mod->entry_point = func_start;
            }
            gen64_function(mod, d->decl);

            /* Add symbol for function */
            module_add_symbol(mod, decl_link_name(d->decl), func_start, true,
                              MODULE_SYMBOL_CODE,
                             d->decl->storage != STORAGE_STATIC);
            module_set_symbol_size(mod, decl_link_name(d->decl),
                                   code_offset(mod) - func_start);
            module_set_symbol_source(mod, decl_link_name(d->decl),
                                     d->decl->loc);
            if (d->decl->is_weak || (d->decl->func_is_inline &&
                                     d->decl->func_has_cxx_linkage)) {
                module_mark_symbol_weak(mod, decl_link_name(d->decl));
            }
        }
    }
    if (!first_round && !progressed) break;
    first_round = false;
    }
    }

    codegen_emit_static_local_cleanups64(mod);
    codegen_emit_global_init64(mod);
    codegen_emit_global_fini64(mod);
    codegen_emit_cxx_array_placement_cleanup_thunks64(mod);

    codegen_emit_cxx_vtables(mod);

    resolve_func_calls64(mod);

    /* Resolve label references */
    resolve_labels64(mod);

    /* These temporary lists are needed only while patching this module. */
    codegen_release_resolution_lists64();

    return mod;
}

#endif /* 64-bit code */
