// Counters behind `-X attr:prof-gen`; link this file into the instrumented program.
//
// The profile is a text file of one record per line:
//   mimprof <version>
//   b <site> <target> <count> <work>                               a branch went to a target
//   r <site> <operand> <target> <count> <min> <max> (<value> <count>){4}  what one operand was then
//   t <site> <target> <count> <work> <n> (<operand> <value>){n}      what all operands were together
// A site with the top bit set is of the early stage; an operand is named by a hash of its shape.
// The `Nat` parameters of a function are a site of their own with the single target ENTRY.
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VERSION 1
#define CAP     (1u << 16)
#define TOPS    8 // values tracked per operand
#define SHOWN   4 // of which the profile lists the most frequent
#define TUPLES  8 // tuples tracked per branch target
#define ARITY   6 // operands per tuple
#define ENTRY   0xffffffffu

// `work` counts the branches of any kind that ran while this was the latest early target taken.
static struct {
    uint32_t site, target;
    uint64_t count, work;
} branches[CAP];

// What one operand of a branch condition was when the branch went to `target`.
static struct {
    uint32_t site, operand, target;
    uint64_t total, min, max, value[TOPS], count[TOPS];
} seen[CAP];

// What all operands of a branch were together when it went to `target`.
static struct {
    uint32_t site, target, n, operand[ARITY];
    uint64_t total, value[TUPLES][ARITY], count[TUPLES], work[TUPLES];
} tuples[CAP];

static atomic_flag lock = ATOMIC_FLAG_INIT;
static int registered;
static int dropped;                              ///< A table was full: some records are missing.
static int64_t current = -1;                     ///< The latest early target taken, as an index into `branches`.
static int64_t entered = -1, entered_tuple = -1; ///< The latest function entered: its `tuples` slot and tuple.

static void acquire(void) {
    while (atomic_flag_test_and_set_explicit(&lock, memory_order_acquire)) {}
}

static void release(void) { atomic_flag_clear_explicit(&lock, memory_order_release); }

static int early(uint32_t site) { return site >> 31; }

static uint32_t mix(uint32_t h, uint32_t x) { return (h ^ x) * 2654435761u; }

// Open addressing with a bounded probe: a full table drops the record instead of spinning forever.
#define FIND(table, used, same, hash)                                                    \
    for (uint32_t i = 0, h = (hash) & (CAP - 1); i != CAP; ++i, h = (h + 1) & (CAP - 1)) \
        if (!(table[h].used) || (same)) return (int64_t)h;                               \
    dropped = 1;                                                                         \
    return -1;

static int64_t find_branch(uint32_t site, uint32_t target) {
    FIND(branches, count || branches[h].work, branches[h].site == site && branches[h].target == target,
         mix(site, target))
}

static int64_t find_seen(uint32_t site, uint32_t operand, uint32_t target) {
    FIND(seen, total, seen[h].site == site && seen[h].operand == operand && seen[h].target == target,
         mix(mix(site, operand), target))
}

static int64_t find_tuples(uint32_t site, uint32_t target) {
    FIND(tuples, total, tuples[h].site == site && tuples[h].target == target, mix(mix(site, target), 7))
}

static int64_t add_branch(uint32_t site, uint32_t target, uint64_t count, uint64_t work) {
    int64_t h = find_branch(site, target);
    if (h < 0) return h;
    branches[h].site   = site;
    branches[h].target = target;
    branches[h].count += count;
    branches[h].work += work;
    return h;
}

// Space-Saving: a new value takes over the rarest slot and inherits its count, so that a frequent value
// that shows up late still rises to the top; a count may be too high by what its slot held before.
static int top_slot(const uint64_t* counts, int n) {
    int min = 0;
    for (int i = 1; i != n; ++i)
        if (counts[i] < counts[min]) min = i;
    return min;
}

static void add_top(uint64_t* values, uint64_t* counts, uint64_t value, uint64_t count) {
    for (int i = 0; i != TOPS; ++i)
        if (counts[i] && values[i] == value) {
            counts[i] += count;
            return;
        }
    int min     = top_slot(counts, TOPS);
    values[min] = value;
    counts[min] += count;
}

static void add_seen(uint32_t site, uint32_t operand, uint32_t target, uint64_t total, uint64_t min, uint64_t max) {
    int64_t h = find_seen(site, operand, target);
    if (h < 0) return;
    if (!seen[h].total) seen[h].min = UINT64_MAX;
    seen[h].site    = site;
    seen[h].operand = operand;
    seen[h].target  = target;
    seen[h].total += total;
    if (min < seen[h].min) seen[h].min = min;
    if (max > seen[h].max) seen[h].max = max;
}

// Does `operand` take more values than its record can tell apart?
static int varies(uint32_t site, uint32_t operand, uint32_t target) {
    int64_t h = find_seen(site, operand, target);
    if (h < 0 || !seen[h].total) return 0;
    for (int i = 0; i != TOPS; ++i)
        if (!seen[h].count[i]) return 0;
    return 1;
}

// Takes the `k`-th operand out of the tuples of `tuples[h]` and merges those that only differed in it.
static void drop_operand(int64_t h, uint32_t k) {
    uint32_t n = --tuples[h].n;
    for (uint32_t i = k; i != n; ++i)
        tuples[h].operand[i] = tuples[h].operand[i + 1];
    for (int j = 0; j != TUPLES; ++j)
        for (uint32_t i = k; i != n; ++i)
            tuples[h].value[j][i] = tuples[h].value[j][i + 1];
    for (int j = 1; j != TUPLES; ++j)
        for (int i = 0; i != j && tuples[h].count[j]; ++i)
            if (tuples[h].count[i] && !memcmp(tuples[h].value[i], tuples[h].value[j], n * sizeof(uint64_t))) {
                tuples[h].count[i] += tuples[h].count[j];
                tuples[h].work[i] += tuples[h].work[j];
                tuples[h].count[j] = tuples[h].work[j] = 0;
            }
}

// Counts a tuple and returns its slot within `tuples[h]`, or -1.
// The record keeps the operands it started with or fewer: when it runs out of slots, an operand that takes too
// many values to tell which go together drops out, so that the others still can.
static int add_tuple(uint32_t site,
                     uint32_t target,
                     uint32_t n,
                     const uint32_t* operands,
                     const uint64_t* values,
                     uint64_t count,
                     uint64_t work,
                     int64_t* slot) {
    int64_t h = find_tuples(site, target);
    if (slot) *slot = h;
    if (h < 0) return -1;
    if (!tuples[h].total) {
        tuples[h].site   = site;
        tuples[h].target = target;
        tuples[h].n      = n;
        memcpy(tuples[h].operand, operands, n * sizeof *operands);
    }
    tuples[h].total += count;

    for (;;) {
        uint64_t mine[ARITY];
        for (uint32_t i = 0; i != tuples[h].n; ++i) {
            uint32_t k = 0;
            while (k != n && operands[k] != tuples[h].operand[i])
                ++k;
            if (k == n) return -1; // another program wrote this record: its operands are not ours
            mine[i] = values[k];
        }

        int at = -1, free = -1;
        for (int i = 0; i != TUPLES && at < 0; ++i)
            if (!tuples[h].count[i])
                free = free < 0 ? i : free;
            else if (!memcmp(tuples[h].value[i], mine, tuples[h].n * sizeof *mine))
                at = i;
        if (at < 0 && free < 0 && tuples[h].n > 1) {
            uint32_t k = 0;
            while (k != tuples[h].n && !varies(site, tuples[h].operand[k], target))
                ++k;
            if (k != tuples[h].n) {
                drop_operand(h, k);
                continue;
            }
        }
        if (at < 0) {
            at = free >= 0 ? free : top_slot(tuples[h].count, TUPLES);
            memcpy(tuples[h].value[at], mine, tuples[h].n * sizeof *mine);
        }
        tuples[h].count[at] += count;
        tuples[h].work[at] += work;
        return at;
    }
}

// Adds to what an earlier run left behind, so several training runs accumulate.
static void dump(void) {
    const char* path = getenv("MIM_PROF");
    if (!path) path = "mim.prof";

    acquire();
    FILE* f = fopen(path, "r");
    if (f) {
        char line[1024];
        uint32_t version = 0, a, b, c, n;
        unsigned long long w, x, y, z;
        int at;
        while (fgets(line, sizeof line, f)) {
            if (sscanf(line, "mimprof %u", &version) == 1) continue;
            if (version != VERSION) break;
            if (sscanf(line, "b %u %u %llu %llu", &a, &b, &x, &w) == 4) {
                add_branch(a, b, x, w);
            } else if (sscanf(line, "r %u %u %u %llu %llu %llu%n", &a, &b, &c, &x, &y, &z, &at) == 6) {
                add_seen(a, b, c, x, y, z);
                int64_t h = find_seen(a, b, c);
                unsigned long long value, count;
                for (int used; h >= 0 && sscanf(line + at, "%llu %llu%n", &value, &count, &used) == 2; at += used)
                    if (count) add_top(seen[h].value, seen[h].count, value, count);
            } else if (sscanf(line, "t %u %u %llu %llu %u%n", &a, &b, &x, &w, &n, &at) == 5 && n <= ARITY) {
                uint32_t operands[ARITY];
                uint64_t values[ARITY];
                unsigned long long value;
                uint32_t i = 0;
                for (int used; i != n && sscanf(line + at, "%u %llu%n", &operands[i], &value, &used) == 2; at += used)
                    values[i++] = value;
                if (i == n) add_tuple(a, b, n, operands, values, x, w, 0);
            }
        }
        fclose(f);
    }

    f = fopen(path, "w");
    if (f) {
        fprintf(f, "mimprof %u\n", VERSION);
        for (uint32_t i = 0; i != CAP; ++i)
            if (branches[i].count || branches[i].work)
                fprintf(f, "b %u %u %llu %llu\n", branches[i].site, branches[i].target,
                        (unsigned long long)branches[i].count, (unsigned long long)branches[i].work);
        for (uint32_t i = 0; i != CAP; ++i) {
            if (!seen[i].total) continue;
            fprintf(f, "r %u %u %u %llu %llu %llu", seen[i].site, seen[i].operand, seen[i].target,
                    (unsigned long long)seen[i].total, (unsigned long long)seen[i].min,
                    (unsigned long long)seen[i].max);
            uint64_t counts[TOPS];
            memcpy(counts, seen[i].count, sizeof counts);
            for (int j = 0; j != SHOWN; ++j) {
                int top = 0;
                for (int k = 1; k != TOPS; ++k)
                    if (counts[k] > counts[top]) top = k;
                fprintf(f, " %llu %llu", (unsigned long long)(counts[top] ? seen[i].value[top] : 0),
                        (unsigned long long)counts[top]);
                counts[top] = 0;
            }
            fputc('\n', f);
        }
        for (uint32_t i = 0; i != CAP; ++i)
            for (int j = 0; tuples[i].total && j != TUPLES; ++j) {
                if (!tuples[i].count[j]) continue;
                fprintf(f, "t %u %u %llu %llu %u", tuples[i].site, tuples[i].target,
                        (unsigned long long)tuples[i].count[j], (unsigned long long)tuples[i].work[j], tuples[i].n);
                for (uint32_t k = 0; k != tuples[i].n; ++k)
                    fprintf(f, " %u %llu", tuples[i].operand[k], (unsigned long long)tuples[i].value[j][k]);
                fputc('\n', f);
            }
        fclose(f);
    }
    if (dropped) fprintf(stderr, "mim profile: a table of %u entries was full; some records are missing\n", CAP);
    release();
}

static void init(void) {
    if (registered) return;
    registered = 1;
    atexit(dump);
}

static void record(uint32_t site, uint32_t target, uint32_t n, const uint32_t* operands, const uint64_t* values) {
    for (uint32_t i = 0; i != n; ++i) {
        add_seen(site, operands[i], target, 1, values[i], values[i]);
        int64_t h = find_seen(site, operands[i], target);
        if (h >= 0) add_top(seen[h].value, seen[h].count, values[i], 1);
    }
}

uint32_t mim_prof_hit(uint32_t site, uint32_t target) {
    acquire();
    init();
    int64_t h = add_branch(site, target, 1, 0);
    if (early(site) && h >= 0) current = h;
    if (current >= 0) ++branches[current].work;
    if (entered >= 0 && entered_tuple >= 0) ++tuples[entered].work[entered_tuple];
    release();
    return target;
}

// What the `n` operands of `site` were when it went to `target`; unused operands are 0.
uint64_t mim_prof_seen(uint32_t site,
                       uint32_t target,
                       uint32_t n,
                       uint32_t o0,
                       uint64_t v0,
                       uint32_t o1,
                       uint64_t v1,
                       uint32_t o2,
                       uint64_t v2,
                       uint32_t o3,
                       uint64_t v3,
                       uint32_t o4,
                       uint64_t v4,
                       uint32_t o5,
                       uint64_t v5) {
    uint32_t operands[ARITY] = {o0, o1, o2, o3, o4, o5};
    uint64_t values[ARITY]   = {v0, v1, v2, v3, v4, v5};
    if (n > ARITY) n = ARITY;
    acquire();
    init();
    record(site, target, n, operands, values);
    add_tuple(site, target, n, operands, values, 1, 0, 0);
    release();
    return 0;
}

// What the first `n` `Nat` parameters of the function `site` are on this call; their operands are their positions.
// Every branch up to the next such call counts as work for these values.
uint64_t mim_prof_value(uint32_t site,
                        uint32_t n,
                        uint32_t o0,
                        uint64_t v0,
                        uint32_t o1,
                        uint64_t v1,
                        uint32_t o2,
                        uint64_t v2,
                        uint32_t o3,
                        uint64_t v3,
                        uint32_t o4,
                        uint64_t v4,
                        uint32_t o5,
                        uint64_t v5) {
    uint32_t operands[ARITY] = {o0, o1, o2, o3, o4, o5};
    uint64_t values[ARITY]   = {v0, v1, v2, v3, v4, v5};
    if (n > ARITY) n = ARITY;
    acquire();
    init();
    record(site, ENTRY, n, operands, values);
    entered_tuple = add_tuple(site, ENTRY, n, operands, values, 1, 0, &entered);
    release();
    return 0;
}

// The early stage calls the counters by names of its own; its sites carry the top bit.
uint32_t mim_prof_hit_early(uint32_t site, uint32_t target) { return mim_prof_hit(site, target); }

uint64_t mim_prof_seen_early(uint32_t site,
                             uint32_t target,
                             uint32_t n,
                             uint32_t o0,
                             uint64_t v0,
                             uint32_t o1,
                             uint64_t v1,
                             uint32_t o2,
                             uint64_t v2,
                             uint32_t o3,
                             uint64_t v3,
                             uint32_t o4,
                             uint64_t v4,
                             uint32_t o5,
                             uint64_t v5) {
    return mim_prof_seen(site, target, n, o0, v0, o1, v1, o2, v2, o3, v3, o4, v4, o5, v5);
}
