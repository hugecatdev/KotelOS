/* Заполнение буфера через REP STOSD. Первый из четырёх проходов прогревает JIT. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static unsigned char m[128 * 1024 + 64] __attribute__((aligned(4096)));
static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + 1.e-9 * t.tv_nsec;
}

static int run(unsigned n, unsigned size, unsigned align, uint32_t v, const char *name) {
    for (unsigned j = 0; j < 4; j++) {
        memset(m, 0x21, sizeof(m));
        double t = now();
        for (unsigned i = 0; i < n; i++) {
            void *p = m + align;
            unsigned c = size / 4;
            __asm__ volatile("rep stosl" : "+D"(p), "+c"(c) : "a"(v) : "memory");
        }
        t = now() - t;
        if (m[align + size] != 0x21) return 1;
        for (unsigned i = 0; i < size; i += 4)
            if (memcmp(m + align + i, &v, 4)) return 2;
        if (j) printf("TIME %s %d %.6f OK\n", name, j, t);
    }
    return 0;
}

int main(void) {
    return run(12000, 128 * 1024, 0, 0, "zero") || run(5000, 128 * 1024, 0, 0x1839afd9, "color") ||
           run(240, 128 * 1024, 1, 0x1839afd9, "unaligned") || run(1300000, 256, 0, 0xa0feff77, "short");
}
