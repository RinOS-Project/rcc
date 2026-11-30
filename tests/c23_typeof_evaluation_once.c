/* C23 typeof / typeof_unqual evaluation rules that are fixed by the standard:
 * - a typeof operand whose type is not variably modified is not evaluated;
 * - a variably modified typeof operand is evaluated once per declaration that names it;
 * - typeof_unqual removes top-level qualifiers and keeps the rest of the type.
 * Unspecified ordering inside a declaration is deliberately not asserted. */

static int non_vm_operand_not_evaluated(void) {
    int n = 4;
    typeof(n++) a = 5;
    typeof(n++) b;
    if (n != 4) return 1;
    if (a != 5) return 2;
    b = 9;
    if (b != 9) return 3;
    return 0;
}

static int vm_operand_evaluated_once_per_declaration(void) {
    int n = 2;
    typeof(int[n++]) first, second;
    if (n != 3) return 10 + n;
    if (sizeof(first) != 2u * sizeof(int)) return 20;
    if (sizeof(second) != 2u * sizeof(int)) return 21;
    return 0;
}

static int vm_operand_in_sizeof_is_evaluated_at_its_use(void) {
    int n = 3;
    typeof(int[n]) array;
    n = 6;
    if (sizeof(array) != 3u * sizeof(int)) return 30;
    if (n != 6) return 31;
    return 0;
}

static int typeof_unqual_removes_top_level_qualifiers(void) {
    const int ci = 7;
    typeof_unqual(const int) plain = 0;
    typeof(const int) keeps = ci;
    plain = plain + 1;
    if (plain != 1) return 40;
    if (keeps != 7) return 41;
    typeof_unqual(const volatile int) also_plain = 2;
    also_plain = also_plain + 1;
    if (also_plain != 3) return 42;
    return 0;
}

int main(void) {
    int result = non_vm_operand_not_evaluated();
    if (result) return result;
    result = vm_operand_evaluated_once_per_declaration();
    if (result) return result;
    result = vm_operand_in_sizeof_is_evaluated_at_its_use();
    if (result) return result;
    return typeof_unqual_removes_top_level_qualifiers();
}
