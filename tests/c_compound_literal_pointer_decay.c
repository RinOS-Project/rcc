/* An array compound literal is an ordinary expression: as a pointer initializer it decays to the
 * address of its storage. An unsized array compound literal takes its extent from its initializer
 * (C11 6.5.2.5). Each check returns a distinct non-zero code on failure. */

static int sized_literal_decays_to_pointer(void) {
    int *a = (int[2]){ 1, 2 };
    if (a[0] != 1 || a[1] != 2) return 1;
    return 0;
}

static int unsized_literal_extent_from_initializer(void) {
    int *a = (int[]){ 1, 2, 3 };
    if (a[0] != 1 || a[2] != 3) return 2;
    if (sizeof((int[]){ 1, 2, 3, 4 }) != 4u * sizeof(int)) return 3;
    return 0;
}

static int designated_unsized_literal_extent(void) {
    int *c = (int[]){ [2] = 5 };
    if (c[2] != 5 || c[0] != 0) return 4;
    if (sizeof((int[]){ [5] = 1 }) != 6u * sizeof(int)) return 5;
    return 0;
}

static int literal_storage_is_writable(void) {
    int *a = (int[]){ 10, 20 };
    a[1] = 25;
    if (a[1] != 25) return 6;
    return 0;
}

/* A file-scope compound literal has static storage and is an address constant. */
static int *static_literal = (int[]){ 4, 5, 6 };
static int *static_sized = (int[3]){ [2] = 9 };

static int file_scope_literal_is_address_constant(void) {
    if (static_literal[0] != 4 || static_literal[2] != 6) return 7;
    if (static_sized[2] != 9 || static_sized[0] != 0) return 8;
    static_literal[1] = 50;
    if (static_literal[1] != 50) return 9;
    return 0;
}

int main(void) {
    int result = sized_literal_decays_to_pointer();
    if (result) return result;
    result = unsized_literal_extent_from_initializer();
    if (result) return result;
    result = designated_unsized_literal_extent();
    if (result) return result;
    result = literal_storage_is_writable();
    if (result) return result;
    return file_scope_literal_is_address_constant();
}
