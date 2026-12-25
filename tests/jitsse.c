/*
 * SSE/SSE2 в горячих блоках. Входы в регистре и в памяти, оба операнда в одном регистре,
 * верхние элементы XMM после скалярной операции. У отказа сверяем EIP и адрес данных.
 * Сравнение с хостом выполняет tests/jitcheck.py.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#include <ucontext.h>

typedef union __attribute__((aligned(16))) {
    uint32_t u[4];
    float f[4];
    double d[2];
} X;
static volatile X a[64], b[64];
static uint32_t hash(uint32_t s, const X *x) {
    for (int j = 0; j < 4; j++)
        s = (s ^ x->u[j]) * 16777619u;
    return s;
}

#define PROBE(op, d) TWO(#op, d)
#define TWO(op, d)                                                                                           \
    do {                                                                                                     \
        uint32_t h = 1;                                                                                      \
        for (unsigned i = 0; i < 160000; i++) {                                                              \
            X res[3];                                                                                        \
            __asm__ volatile("movaps %3,%%xmm0\n\t"                                                          \
                             "movaps %4,%%xmm1\n\t"                                                          \
                             "movaps %%xmm0,%%xmm2\n\t"                                                      \
                             "movaps %%xmm1,%%xmm3\n\t" op " %%xmm1,%%xmm0\n\t" op " %4,%%xmm2\n\t" op       \
                             " %%xmm3,%%xmm3\n\t"                                                            \
                             "movaps %%xmm0,%0\n\t"                                                          \
                             "movaps %%xmm2,%1\n\t"                                                          \
                             "movaps %%xmm3,%2"                                                              \
                             : "=m"(res[0]), "=m"(res[1]), "=m"(res[2])                                      \
                             : "m"(a[((i + 7) & 31) | (d)]), "m"(b[(i & 31) | (d)])                          \
                             : "xmm0", "xmm1", "xmm2", "xmm3");                                              \
            if (memcmp(&res[0], &res[1], 16)) return 1;                                                      \
            h = hash(hash(h, &res[0]), &res[2]);                                                             \
        }                                                                                                    \
        printf(op "=%08x ", h);                                                                              \
    } while (0)
#define ARITH(s, d)                                                                                          \
    PROBE(add##s, d);                                                                                        \
    PROBE(sub##s, d);                                                                                        \
    PROBE(mul##s, d);                                                                                        \
    PROBE(div##s, d);                                                                                        \
    PROBE(sqrt##s, d);                                                                                       \
    puts("")
#define LOGIC(s, d)                                                                                          \
    PROBE(and##s, d);                                                                                        \
    PROBE(andn##s, d);                                                                                       \
    PROBE(or##s, d);                                                                                         \
    PROBE(xor##s, d);                                                                                        \
    puts("")

// В x86 счётчик сдвига насыщается на ширине элемента. Проверяем обе стороны границы.
#define SHIFT(op, n)                                                                                         \
    do {                                                                                                     \
        uint32_t h = 1;                                                                                      \
        for (unsigned i = 0; i < 160000; i++) {                                                              \
            X res[3];                                                                                        \
            __asm__ volatile("movdqa %3,%%xmm0\n\t"                                                          \
                             "movdqa %3,%%xmm1\n\t"                                                          \
                             "movdqa %3,%%xmm2\n\t" #op " $3,%%xmm0\n\t" #op " $" #n "-1,%%xmm1\n\t" #op     \
                             " $" #n ",%%xmm2\n\t"                                                           \
                             "movdqa %%xmm0,%0\n\t"                                                          \
                             "movdqa %%xmm1,%1\n\t"                                                          \
                             "movdqa %%xmm2,%2"                                                              \
                             : "=m"(res[0]), "=m"(res[1]), "=m"(res[2])                                      \
                             : "m"(a[i & 31])                                                                \
                             : "xmm0", "xmm1", "xmm2");                                                      \
            h = hash(hash(hash(h, &res[0]), &res[1]), &res[2]);                                              \
        }                                                                                                    \
        printf(#op "=%08x ", h);                                                                             \
    } while (0)

static uint8_t *guard;
static volatile int faults, bad;
static uintptr_t expected;
static void fault(int sig, siginfo_t *si, void *v) {
    (void)sig;
    ucontext_t *u = v;
    if (expected != (uintptr_t)u->uc_mcontext.gregs[REG_EIP] || (uintptr_t)si->si_addr != (uintptr_t)guard ||
        faults++ > 16)
        _exit(7);
    if (mprotect(guard, 4096, PROT_READ | PROT_WRITE)) _exit(8);
}
extern char scalar_cross[], packed_cross[], load_cross[], store_cross[];
__attribute__((noinline, aligned(4096))) static void cross(uint8_t *p, X *out, const X *src) {
    __asm__ volatile("movaps %2,%%xmm1\n\t"
                     ".globl scalar_cross\nscalar_cross: addsd (%1),%%xmm1\n\t"
                     "movaps %%xmm1,%0"
                     : "=m"(*out)
                     : "r"(p), "m"(*src)
                     : "xmm1", "memory");
}

__attribute__((noinline, aligned(4096))) static void packed(uint8_t *p, X *out, const X *src) {
    __asm__ volatile("movaps %2,%%xmm1\n\t"
                     ".globl packed_cross\npacked_cross: mulpd (%1),%%xmm1\n\t"
                     "movaps %%xmm1,%0"
                     : "=m"(*out)
                     : "r"(p), "m"(*src)
                     : "xmm1", "memory");
}

__attribute__((noinline, aligned(4096))) static void copy16(void *dst, const void *src) {
    __asm__ volatile(".globl load_cross\nload_cross: movdqu (%1),%%xmm1\n\t"
                     ".globl store_cross\nstore_cross: movdqu %%xmm1,(%0)"
                     :
                     : "r"(dst), "r"(src)
                     : "xmm1", "memory");
}

static int check_faults(void) {
    struct sigaction sa = {.sa_sigaction = fault, .sa_flags = SA_SIGINFO};
    sigaction(SIGSEGV, &sa, NULL);
    uint8_t *p = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return 1;
    guard = p + 4096;
    X src = {.d = {1.5, 4.0}}, x;
    double v = 2.75;
    for (int test = 0; test < 2; test++) {
        if (test)
            memcpy(guard, &src, 16);
        else
            memcpy(guard - 3, &v, 8);
        expected = (uintptr_t)(test ? packed_cross : scalar_cross);
        for (unsigned i = 0; i < 1000000; i++) {
            if (i >= 800000 && i % 50000 == 0 && mprotect(guard, 4096, PROT_NONE)) return 1;
            if (test)
                packed(guard, &x, &src);
            else
                cross(guard - 3, &x, &src);
            if (x.d[0] != (test ? 2.25 : 4.25) || x.d[1] != (test ? 16 : 4)) bad++;
        }
    }
    for (int store = 0; store < 2; store++) {
        expected = (uintptr_t)(store ? store_cross : load_cross);
        for (unsigned i = 0; i < 500000; i++) {
            // Сначала обычный путь, затем все 15 положений поперёк границы страниц.
            uint8_t *addr = guard - (i < 300000 ? 37 : 1 + i % 15);
            src.u[0] = i;
            src.u[3] = ~i;
            if (!store) memcpy(addr, &src, 16);
            if (i >= 300000 && i % 50000 == 0 && mprotect(guard, 4096, PROT_NONE)) return 1;
            if (store) {
                copy16(addr, &src);
                memcpy(&x, addr, 16);
            } else
                copy16(&x, addr);
            if (memcmp(&src, &x, 16)) bad++;
        }
    }
    printf("faults=%d bad=%d\n", faults, bad);
    return faults != 16 || bad;
}

int main(void) {
    for (unsigned i = 0; i < 32; i++) {
        for (int j = 0; j < 4; j++) {
            a[i].f[j] = (((int)i - 18) * 7 - j) * 0.03125f;
            b[i].f[j] = (i * 5 + j + 1) * 0.015625f;
        }
        for (int j = 0; j < 2; j++) {
            a[32 + i].d[j] = (((int)i - 18) * 7 - j) * 0.03125;
            b[32 + i].d[j] = (i * 5 + j + 1) * 0.015625;
        }
    }
    ARITH(ss, 0);
    ARITH(sd, 32);
    ARITH(ps, 0);
    ARITH(pd, 32);
    LOGIC(ps, 0);
    LOGIC(pd, 32);
    PROBE(pand, 0);
    PROBE(pandn, 32);
    PROBE(por, 0);
    PROBE(pxor, 32);
    puts("");
    uint32_t v = 1;
    for (unsigned i = 0; i < 32; i++)
        for (unsigned j = 0; j < 4; j++) {
            a[i].u[j] = (v = v * 1664525u + 1013904223u);
            b[i].u[j] = (v = v * 1664525u + 1013904223u);
        }
    for (int j = 0; j < 4; j++) {
        a[7].u[j] = b[0].u[j] = 0x80008000;
        a[8].u[j] = 0x7fff7fff;
        b[1].u[j] = 0xffffffff;
    }
    PROBE(punpcklbw, 0);
    PROBE(punpcklwd, 0);
    PROBE(punpckhbw, 0);
    PROBE(punpckhwd, 0);
    PROBE(punpckhdq, 0);
    puts("");
    PROBE(punpcklqdq, 0);
    PROBE(punpckhqdq, 0);
    PROBE(packsswb, 0);
    PROBE(pcmpgtb, 0);
    PROBE(pcmpgtw, 0);
    puts("");
    PROBE(pcmpgtd, 0);
    PROBE(packuswb, 0);
    PROBE(packssdw, 0);
    PROBE(pcmpeqb, 0);
    PROBE(pcmpeqw, 0);
    puts("");
    PROBE(pcmpeqd, 0);
    PROBE(paddq, 0);
    PROBE(pmullw, 0);
    PROBE(psubusb, 0);
    PROBE(psubusw, 0);
    puts("");
    PROBE(pminub, 0);
    PROBE(paddusb, 0);
    PROBE(paddusw, 0);
    PROBE(pmaxub, 0);
    PROBE(pavgb, 0);
    puts("");
    PROBE(pavgw, 0);
    PROBE(psubsb, 0);
    PROBE(psubsw, 0);
    PROBE(pminsw, 0);
    PROBE(paddsb, 0);
    puts("");
    PROBE(paddsw, 0);
    PROBE(pmaxsw, 0);
    PROBE(pmaddwd, 0);
    PROBE(psubb, 0);
    PROBE(psubw, 0);
    puts("");
    PROBE(psubd, 0);
    PROBE(psubq, 0);
    PROBE(paddb, 0);
    PROBE(paddw, 0);
    PROBE(paddd, 0);
    puts("");
    PROBE(unpckhps, 0);
    PROBE(unpckhpd, 0);
    puts("");
    TWO("shufps $0x1b,", 0);
    TWO("shufpd $0xa5,", 0);
    TWO("pshufd $0x72,", 0);
    TWO("pshuflw $0x19,", 0);
    TWO("pshufhw $0x6c,", 0);
    puts("");
    SHIFT(psrlw, 16);
    SHIFT(psraw, 16);
    SHIFT(psllw, 16);
    puts("");
    SHIFT(psrld, 32);
    SHIFT(psrad, 32);
    SHIFT(pslld, 32);
    puts("");
    SHIFT(psrlq, 64);
    SHIFT(psllq, 64);
    puts("");
    if (check_faults()) return 2;
    puts("SIMD-OK");
    return 0;
}
