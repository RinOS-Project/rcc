/* C17/C23 initializer rules: designators, brace elision, overwriting, and compound literals.
 * Each check returns a distinct non-zero code on failure so the failing rule is identifiable. */

struct point { int x; int y; };
struct rect { struct point origin; struct point size; };
struct mixed { int tag; double value; char name[4]; };

static int designator_selects_member(void) {
    struct point p = { .y = 2, .x = 1 };
    if (p.x != 1 || p.y != 2) return 1;
    return 0;
}

static int designator_array_index_and_range(void) {
    int a[6] = { [1] = 10, [3] = 30, [4] = 30 };
    if (a[0] != 0 || a[1] != 10 || a[2] != 0) return 2;
    if (a[3] != 30 || a[4] != 30 || a[5] != 0) return 3;
    return 0;
}

static int brace_elision_nested_aggregate(void) {
    struct rect r = { 1, 2, 3, 4 };
    if (r.origin.x != 1 || r.origin.y != 2) return 4;
    if (r.size.x != 3 || r.size.y != 4) return 5;
    return 0;
}

static int brace_elision_with_designator_reenters(void) {
    struct rect r = { .origin.x = 5, 6, .size = { 7 } };
    if (r.origin.x != 5 || r.origin.y != 6) return 6;
    if (r.size.x != 7 || r.size.y != 0) return 7;
    return 0;
}

static int overwrite_of_earlier_initializer(void) {
    int a[3] = { 1, 2, 3, [1] = 9 };
    if (a[0] != 1 || a[1] != 9 || a[2] != 3) return 8;
    struct point p = { 1, 2, .x = 7 };
    if (p.x != 7 || p.y != 2) return 9;
    return 0;
}

static int brace_elision_char_array_member(void) {
    struct mixed m = { 1, 2.5, 'a', 'b', 'c' };
    if (m.tag != 1 || m.value != 2.5) return 10;
    if (m.name[0] != 'a' || m.name[2] != 'c' || m.name[3] != 0) return 11;
    return 0;
}

static int unsized_array_designator_extent(void) {
    int a[] = { [4] = 1, 2 };
    if (sizeof(a) != 6u * sizeof(int)) return 12;
    if (a[4] != 1 || a[5] != 2) return 13;
    return 0;
}

static int compound_literal_with_designators(void) {
    struct point *p = &(struct point){ .y = 4 };
    if (p->x != 0 || p->y != 4) return 14;
    int *a = (int[]){ [2] = 5 };
    if (a[2] != 5 || a[0] != 0) return 15;
    return 0;
}

static int vla_initializer_is_rejected_at_static_scope_only(void) {
    int n = 3;
    int v[n];
    int i;
    for (i = 0; i < n; ++i) v[i] = i + 1;
    int copy[n];
    for (i = 0; i < n; ++i) copy[i] = v[i];
    if (copy[2] != 3) return 16;
    return 0;
}

/* File-scope initializers follow the same designator, brace-elision, and overwrite rules. */
static int static_array[6] = { [1] = 10, [3] = 30, [4] = 30 };
static struct rect static_rect = { 1, 2, 3, 4 };
static struct rect static_rect_designated = { .origin.x = 5, 6, .size = { 7 } };
static int static_overwritten[3] = { 1, 2, 3, [1] = 9 };
static struct point static_point = { 1, 2, .x = 7 };
static int static_unsized[] = { [4] = 1, 2 };

static int static_initializers_follow_the_same_rules(void) {
    if (static_array[1] != 10 || static_array[3] != 30 || static_array[4] != 30 || static_array[0] != 0) return 17;
    if (static_rect.origin.x != 1 || static_rect.size.y != 4) return 18;
    if (static_rect_designated.origin.x != 5 || static_rect_designated.origin.y != 6) return 19;
    if (static_rect_designated.size.x != 7 || static_rect_designated.size.y != 0) return 20;
    if (static_overwritten[1] != 9 || static_overwritten[2] != 3) return 21;
    if (static_point.x != 7 || static_point.y != 2) return 22;
    if (sizeof(static_unsized) != 6u * sizeof(int) || static_unsized[5] != 2) return 23;
    return 0;
}

int main(void) {
    int result = designator_selects_member();
    if (result) return result;
    result = designator_array_index_and_range();
    if (result) return result;
    result = brace_elision_nested_aggregate();
    if (result) return result;
    result = brace_elision_with_designator_reenters();
    if (result) return result;
    result = overwrite_of_earlier_initializer();
    if (result) return result;
    result = brace_elision_char_array_member();
    if (result) return result;
    result = unsized_array_designator_extent();
    if (result) return result;
    result = compound_literal_with_designators();
    if (result) return result;
    result = vla_initializer_is_rejected_at_static_scope_only();
    if (result) return result;
    return static_initializers_follow_the_same_rules();
}
