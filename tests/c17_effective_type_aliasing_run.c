typedef unsigned char Byte;
typedef unsigned int U32;

extern void* malloc(unsigned long size);
extern void free(void* pointer);
extern void* memcpy(void* destination, const void* source,
                    unsigned long size);
extern void* memmove(void* destination, const void* source,
                     unsigned long size);
extern void* realloc(void* pointer, unsigned long size);

typedef struct {
    U32 first;
    U32 second;
} Pair;

typedef union {
    U32 word;
    Byte bytes[4];
} WordRepresentation;

static int character_write_updates_allocated_object(void)
{
    U32* value = (U32*)malloc(sizeof(*value));
    U32 observed;
    if (!value) return 1;
    *value = 0x12345678u;
    ((Byte*)value)[1] = 0xabu;
    observed = *value;
    free(value);
    return observed != 0x1234ab78u;
}

static int partial_memcpy_preserves_representation(void)
{
    U32* source = (U32*)malloc(sizeof(*source));
    U32* destination = (U32*)malloc(sizeof(*destination));
    U32 observed;
    if (!source || !destination) {
        free(source);
        free(destination);
        return 1;
    }
    *source = 0x12345678u;
    *destination = 0x90abcdefu;
    memcpy((Byte*)destination + 2u, (const Byte*)source + 1u, 1u);
    observed = *destination;
    free(source);
    free(destination);
    return observed != 0x9056cdefu;
}

static int dynamic_memcpy_length_is_respected(unsigned long length)
{
    U32* source = (U32*)malloc(sizeof(*source));
    U32* destination = (U32*)malloc(sizeof(*destination));
    U32 observed;
    if (!source || !destination) {
        free(source);
        free(destination);
        return 1;
    }
    *source = 0x2468ace0u;
    *destination = 0x13579bdfu;
    memcpy(destination, source, length);
    observed = *destination;
    free(source);
    free(destination);
    return observed != (length == sizeof(*source)
                            ? 0x2468ace0u : 0x13579bdfu);
}

static int dynamic_memmove_length_is_respected(unsigned long length)
{
    Byte* value = (Byte*)malloc(4u);
    if (!value) return 1;
    value[0] = 1u;
    value[1] = 2u;
    value[2] = 3u;
    value[3] = 4u;
    memmove(value + 1u, value, length);
    if (value[0] != 1u || value[1] != 1u || value[2] != 2u ||
        (length >= 3u && value[3] != 3u)) {
        free(value);
        return 1;
    }
    free(value);
    return 0;
}

static int dynamic_realloc_preserves_valid_prefix(unsigned long size)
{
    U32* old_value = (U32*)malloc(sizeof(*old_value));
    U32* new_value;
    int failed;
    if (!old_value) return 1;
    *old_value = 0x31415926u;
    new_value = (U32*)realloc(old_value, size);
    if (!new_value) {
        free(old_value);
        return 1;
    }
    failed = size >= sizeof(*new_value) &&
        *new_value != 0x31415926u;
    free(new_value);
    return failed;
}

static int aggregate_copy_preserves_member_values(void)
{
    Pair source_value = {0x10203040u, 0x50607080u};
    Pair* source = (Pair*)malloc(sizeof(*source));
    Pair* destination = (Pair*)malloc(sizeof(*destination));
    int failed;
    if (!source || !destination) {
        free(source);
        free(destination);
        return 1;
    }
    *source = source_value;
    memcpy(destination, source, sizeof(*source));
    failed = destination->first != source_value.first ||
        destination->second != source_value.second;
    free(source);
    free(destination);
    return failed;
}

static int union_character_representation_is_visible(void)
{
    WordRepresentation value;
    value.word = 0x01020304u;
    return ((const Byte*)&value)[0] != 4u;
}

static int indirect_restrict_pointer_update_is_visible(void)
{
    int first = 13;
    int second = 29;
    int* restrict selected = &first;
    int* restrict *address = &selected;
    *address = &second;
    return *selected != 29 || first != 13;
}

static int cfg_join_memory_value_selects_predecessor(int choose_first)
{
    U32* value = (U32*)malloc(sizeof(*value));
    U32 observed;
    if (!value) return 1;
    if (choose_first) *value = 0x10203040u;
    else *value = 0x50607080u;
    observed = *value;
    free(value);
    return observed != (choose_first ? 0x10203040u : 0x50607080u);
}

static int cfg_join_copy_selects_predecessor(int choose_first)
{
    Pair first = {0x11223344u, 0x55667788u};
    Pair second = {0x99aabbccu, 0xddeeff00u};
    Pair* selected = (Pair*)malloc(sizeof(*selected));
    int failed;
    if (!selected) return 1;
    if (choose_first) memcpy(selected, &first, sizeof(first));
    else memcpy(selected, &second, sizeof(second));
    failed = selected->first !=
            (choose_first ? first.first : second.first) ||
        selected->second !=
            (choose_first ? first.second : second.second);
    free(selected);
    return failed;
}

static int restrict_pointer_join_keeps_parameter_origin(
    int* restrict first, int* restrict second, int choose_first)
{
    int* selected;
    int** selected_address = &selected;
    int before = *second;
    if (choose_first) *selected_address = first;
    else *selected_address = first + 1;
    *selected = 7;
    return before != *second;
}

static int restrict_pointer_join_runtime_case(int choose_first)
{
    int first[2] = {13, 17};
    int second = 29;
    return restrict_pointer_join_keeps_parameter_origin(
        first, &second, choose_first);
}

static int restrict_parameters_remain_disjoint(void)
{
    int first = 0;
    int second = 0;
    int* restrict left = &first;
    int* restrict right = &second;
    *left = 3;
    *right = 5;
    return *left != 3 || *right != 5;
}

int main(void)
{
    volatile unsigned long runtime_size = sizeof(U32);
    volatile unsigned long dynamic_memmove_size = 3u;
    volatile unsigned long dynamic_reallocation_size = 8u;
    return character_write_updates_allocated_object() |
        partial_memcpy_preserves_representation() |
        dynamic_memcpy_length_is_respected(runtime_size) |
        dynamic_memmove_length_is_respected(dynamic_memmove_size) |
        dynamic_realloc_preserves_valid_prefix(dynamic_reallocation_size) |
        aggregate_copy_preserves_member_values() |
        union_character_representation_is_visible() |
        indirect_restrict_pointer_update_is_visible() |
        cfg_join_memory_value_selects_predecessor(0) |
        cfg_join_memory_value_selects_predecessor(1) |
        cfg_join_copy_selects_predecessor(0) |
        cfg_join_copy_selects_predecessor(1) |
        restrict_pointer_join_runtime_case(0) |
        restrict_pointer_join_runtime_case(1) |
        restrict_parameters_remain_disjoint();
}
