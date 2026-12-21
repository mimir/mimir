// Drives the counters of prof_rt.c directly; one call of this program is one training run.
#include <stdint.h>

uint32_t mim_prof_hit(uint32_t site, uint32_t target);
uint32_t mim_prof_hit_early(uint32_t site, uint32_t target);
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
                       uint64_t v5);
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
                        uint64_t v5);

#define EARLY (1u << 31)

static void seen2(uint32_t site, uint32_t target, uint64_t a, uint64_t b) {
    mim_prof_seen(site, target, 2, 5, a, 6, b, 0, 0, 0, 0, 0, 0, 0, 0);
}

int main(void) {
    // A late branch ahead of every early one: no path to count it for.
    mim_prof_hit(40, 0);

    // An early branch goes to target 0 once and runs 8 late branches there.
    // Operand 5 is 2, 3, 4 once and 9 five times; operand 6 is 1 whenever operand 5 is 9, and else 0.
    mim_prof_hit_early(EARLY | 10, 0);
    for (int i = 0; i != 8; ++i) {
        mim_prof_hit(20, 1);
        seen2(20, 1, i < 3 ? 2 + i : 9, i >= 3);
    }

    // It goes to target 1 three times and runs 20 late branches there each time.
    // Operand 5 takes eleven values, of which 100 is as frequent as the others together: it must come out on top,
    // although only eight values fit.
    for (int n = 0; n != 3; ++n) {
        mim_prof_hit_early(EARLY | 10, 1);
        for (int i = 0; i != 20; ++i) {
            mim_prof_hit(30, 0);
            seen2(30, 0, i % 2 ? 100 : (uint64_t)(i / 2), 7);
        }
    }

    // A value that only shows up once the record is full of others must still rise to the top.
    for (int i = 0; i != 8; ++i) {
        mim_prof_hit(60, 0);
        mim_prof_seen(60, 0, 1, 5, 1 + i, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    }
    for (int i = 0; i != 40; ++i) {
        mim_prof_hit(60, 0);
        mim_prof_seen(60, 0, 1, 5, i % 2 ? 100 + i : 500, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    }

    // Operand 5 differs in every case, operand 6 is 3 or 4 by turns.
    // No record can tell 40 pairs apart, so operand 5 drops out of the tuples and operand 6 keeps its two values.
    for (int i = 0; i != 40; ++i) {
        mim_prof_hit(70, 0);
        seen2(70, 0, 1000 + i, 3 + i % 2);
    }

    // A function whose two sizes are (8, 8) on nine calls with one branch each, and (64, 32) once with 91 branches.
    for (int i = 0; i != 10; ++i) {
        int big = i == 4;
        mim_prof_value(77, 2, 0, big ? 64 : 8, 1, big ? 32 : 8, 0, 0, 0, 0, 0, 0, 0, 0);
        for (int j = 0; j != (big ? 91 : 1); ++j)
            mim_prof_hit(50, 0);
    }
    return 0;
}
