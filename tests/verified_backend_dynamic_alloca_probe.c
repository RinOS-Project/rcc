/* Dynamic alloca/VLA stack-probe runtime coverage shared by the verified
 * and classic x86 backends.  Header-free C17 so the same source compiles
 * under both backends. */

static unsigned int expected_probe_sum(unsigned int bytes, unsigned int seed)
{
    unsigned int pages = (bytes + 4095u) / 4096u;
    unsigned int page;
    unsigned int sum = 0u;

    for (page = 0u; page < pages; ++page) {
        unsigned int offset = page * 4096u;
        sum += offset == bytes - 1u ? seed + 93u : page + seed;
    }
    return sum + seed + 93u;
}

static unsigned int probe_pages(unsigned int bytes, unsigned int seed)
{
    volatile unsigned char values[bytes];
    volatile unsigned int canary = 0x3c6ef372u;
    unsigned int offset;
    unsigned int sum = 0u;

    values[0] = (unsigned char)seed;
    for (offset = 0u; offset < bytes; offset += 4096u) {
        values[offset] = (unsigned char)(offset / 4096u + seed);
    }
    values[bytes - 1u] = (unsigned char)(seed + 93u);
    for (offset = 0u; offset < bytes; offset += 4096u) {
        sum += values[offset];
    }
    sum += values[bytes - 1u];
    if (canary != 0x3c6ef372u) return 0xffffffffu;
    return sum;
}

static unsigned int probe_aligned(unsigned int bytes, unsigned int seed)
{
    _Alignas(256) volatile unsigned char values[bytes];
    unsigned int offset;
    unsigned int sum = 0u;

    values[0] = (unsigned char)seed;
    for (offset = 0u; offset < bytes; offset += 4096u) {
        values[offset] = (unsigned char)(offset / 4096u + seed);
    }
    values[bytes - 1u] = (unsigned char)(seed + 93u);
    for (offset = 0u; offset < bytes; offset += 4096u) {
        sum += values[offset];
    }
    sum += values[bytes - 1u];
    if (((unsigned int)(unsigned long)values & 255u) != 0u) {
        return 0xfffffffeu;
    }
    return sum;
}

static unsigned int reclaim_rounds(unsigned int rounds)
{
    unsigned int round;

    for (round = 0u; round < rounds; ++round) {
        unsigned int bytes = 1u + (round * 4099u) % 40000u;
        unsigned int seed = round % 40u + 1u;
        if (probe_pages(bytes, seed) != expected_probe_sum(bytes, seed)) {
            return 100u + round;
        }
    }
    return 0u;
}

static const unsigned int probe_sizes[] = {
    1u, 2u, 4095u, 4096u, 4097u, 8191u, 8192u, 8193u,
    16383u, 16384u, 16385u, 20000u, 32769u, 65537u
};

int main(void)
{
    unsigned int index;
    unsigned int seed = 7u;
    unsigned int result;

    for (index = 0u; index < sizeof(probe_sizes) / sizeof(probe_sizes[0]); ++index) {
        unsigned int bytes = probe_sizes[index];
        if (probe_pages(bytes, seed) != expected_probe_sum(bytes, seed)) {
            return (int)(10u + index);
        }
        if (probe_aligned(bytes, seed) != expected_probe_sum(bytes, seed)) {
            return (int)(40u + index);
        }
        seed = seed + 11u;
    }
    result = reclaim_rounds(64u);
    if (result != 0u) return (int)(80u + (result - 100u));
    return 0;
}
