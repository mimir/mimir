#include "driver.h"

int main(void) {
    RUN(rec_self, 1, 3);
    RUN(rec_mutual, 1, 3);
    RUN(rec_mutual_known, 1, 3);
    RUN(rec_select_loop, 1, 3);
    RUN(rec_loop_inside, 1, 3);
    RUN(rec_loop_carried, 1, 3);
    RUN(rec_chain, 1, 3);
    RUN(rec_pullback_pow, 1, 3);
    return 0;
}
