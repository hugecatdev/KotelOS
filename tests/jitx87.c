/*
 * Биты результатов x87 при четырёх режимах округления и трёх точностях.
 * Обычные и особые значения, преобразования туда и обратно, операции с памятью и стеком.
 * Сравнение с хостом выполняет tests/jitcheck.py.
 */
#include <stdio.h>
#include <stdint.h>

typedef struct __attribute__((packed)) {
    uint8_t bytes[10];
} Ext;
static uint32_t mix(uint32_t n, const void *p, int len) {
    for (int k = 0; k < len; k++)
        n = n * 31 + ((const unsigned char *)p)[k];
    return n;
}
/* После умножения результат может не помещаться в 24 или 53 значащих бита.
 * Сохраняем обе версии без промежуточного округления в коде теста. */
static uint32_t store_product(uint32_t h, uint64_t x, uint64_t y) {
    uint32_t single;
    uint64_t dbl;
    __asm__ volatile("fldl %2\n\tfmull %3\n\tfsts %0\n\tfstpl %1"
                     : "=m"(single), "=m"(dbl)
                     : "m"(x), "m"(y)
                     : "st", "memory");
    h = mix(h, &single, sizeof(single));
    return mix(h, &dbl, sizeof(dbl));
}

#define MEMOP(w, op, x, y)                                                                                   \
    do {                                                                                                     \
        Ext z;                                                                                               \
        __asm__ volatile("fld" #w " %1\n\t" #op #w " %2\n\tfstpt %0"                                         \
                         : "=m"(z)                                                                           \
                         : "m"(x), "m"(y)                                                                    \
                         : "st", "memory");                                                                  \
        h = mix(h, &z, sizeof(z));                                                                           \
    } while (0)
#define REGOP(w, op, x, y)                                                                                   \
    do {                                                                                                     \
        Ext z;                                                                                               \
        __asm__ volatile("fld" #w " %1\n\tfld" #w " %2\n\t" #op " %%st,%%st(1)\n\tfstpt %0"                  \
                         : "=m"(z)                                                                           \
                         : "m"(x), "m"(y)                                                                    \
                         : "st", "st(1)", "memory");                                                         \
        h = mix(h, &z, sizeof(z));                                                                           \
    } while (0)
#define LOAD(w, x)                                                                                           \
    do {                                                                                                     \
        Ext z;                                                                                               \
        __typeof__(x) back;                                                                                  \
        __asm__ volatile("fld" #w " %2\n\tfst" #w " %1\n\tfstpt %0"                                          \
                         : "=m"(z), "=m"(back)                                                               \
                         : "m"(x)                                                                            \
                         : "st", "memory");                                                                  \
        h = mix(h, &z, sizeof(z));                                                                           \
        h = mix(h, &back, sizeof(back));                                                                     \
    } while (0)
#define GROUP(w, x, y)                                                                                       \
    do {                                                                                                     \
        LOAD(w, x);                                                                                          \
        MEMOP(w, fadd, x, y);                                                                                \
        MEMOP(w, fmul, x, y);                                                                                \
        MEMOP(w, fsub, x, y);                                                                                \
        MEMOP(w, fsubr, x, y);                                                                               \
        MEMOP(w, fdiv, x, y);                                                                                \
        MEMOP(w, fdivr, x, y);                                                                               \
        REGOP(w, faddp, x, y);                                                                               \
        REGOP(w, fmulp, x, y);                                                                               \
    } while (0)
static uint64_t bits[] = {0,
                          1ULL << 63,
                          1,
                          1ULL << 52,
                          (1ULL << 52) - 1,
                          0x7fefffffffffffffULL,
                          0x7ff0000000000000ULL,
                          0xfff0000000000000ULL,
                          0x7ff8000012345678ULL,
                          0x7ff0000000123456ULL};
static uint32_t bits32[] = {0,           1U << 31,    1,           1U << 23,    (1U << 23) - 1,
                            0x7f7fffffU, 0x7f800000U, 0xff800000U, 0x7fc01234U, 0x7f812345U};
int main(void) {
    uint16_t orig;
    __asm__ volatile("fnstcw %0" : "=m"(orig));
    for (unsigned rc = 0; rc < 4; rc++)
        for (unsigned pc = 0; pc < 4; pc++)
            if (pc != 1) {
                uint16_t cw = 0x7f | (pc << 8) | (rc << 10);
                __asm__ volatile("fnclex; fldcw %0" ::"m"(cw));
                uint32_t h = 17;
                for (uint32_t i = 0; i < 19000; i++) {
                    uint32_t a = 0x3ec10591u + 7 * i, b = 0xbfff0000u - 47 * i;
                    uint64_t x = 0x401226a399a88619ULL + i * 451029ULL,
                             y = 0xbfedce7bf93c1421ULL - i * 720911ULL;
                    h = store_product(h, x, y);
                    if ((i % 19) == 1) {
                        unsigned k = i % 10;
                        a = bits32[k];
                        x = bits[k];
                    }
                    GROUP(s, a, b);
                    GROUP(l, x, y);
                }
                printf("%04x %08x\n", cw, h);
            }
    __asm__ volatile("fnclex; fldcw %0" ::"m"(orig));
    puts("FPU-DONE");
    return 0;
}
