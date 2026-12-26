/* Сравнить строковые инструкции x86 с поэлементной моделью. Код собирается и
 * запускается tests/jitcheck.py и на настоящем i386, и в госте под JIT. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

enum { PAGE = 4096, LEN = 12 * PAGE };
enum op { MOVE, LOAD, SCAN_EQ, SCAN_NE, CMP_EQ, CMP_NE };
static unsigned char *ram, ref[LEN];
static unsigned cases;
static volatile unsigned faults, bad_addr, want_esi, want_edi, want_ecx, want_df;
static unsigned char *volatile guard;

static void fault(int sig, siginfo_t *si, void *u) {
    ucontext_t *ctx = u;
    greg_t *r = ctx->uc_mcontext.gregs;
    /* В момент отказа проверяем позицию повтора и DF. Арифметические флаги
     * сверяем после завершения команды, включая повтор после SIGSEGV. */
    if (sig != SIGSEGV || (uintptr_t)si->si_addr != bad_addr || (unsigned)r[REG_ESI] != want_esi ||
        (unsigned)r[REG_EDI] != want_edi || (unsigned)r[REG_ECX] != want_ecx ||
        ((r[REG_EFL] >> 10) & 1) != want_df || ++faults > 256)
        _exit(10);
    if (mprotect(guard, PAGE, PROT_READ | PROT_WRITE)) _exit(11);
}

#define RUN(dir, op)                                                                                         \
    __asm__ volatile("cmp %%eax, %%eax\n\t" dir "\n\t" op "\n\tpushfl\n\tpopl %4\n\tcld"                     \
                     : "+S"(s), "+D"(d), "+c"(n), "+a"(ax), "=r"(flags)                                      \
                     :                                                                                       \
                     : "cc", "memory")
#define EXEC(op)                                                                                             \
    do {                                                                                                     \
        if (rev) RUN("std", op);                                                                             \
        else RUN("cld", op);                                                                                 \
    } while (0)
#define WIDTH(op)                                                                                            \
    do {                                                                                                     \
        if (w == 1) EXEC(op "b");                                                                            \
        else if (w == 2) EXEC(op "w");                                                                       \
        else EXEC(op "l");                                                                                   \
    } while (0)

static unsigned get(const unsigned char *p, int w) {
    unsigned v = 0;
    memcpy(&v, p, w);
    return v;
}

static unsigned cmp_flags(unsigned a, unsigned b, unsigned mask) {
    unsigned sign = (mask >> 1) + 1, diff = (a - b) & mask;
    return (a < b) | ((!__builtin_parity(diff & 255)) << 2) | ((a ^ b ^ diff) & 16) |
           ((!diff) << 6) | ((!!(diff & sign)) << 7) | ((!!((a ^ b) & (a ^ diff) & sign)) << 11);
}

/* Для MOVE pos задаёт расстояние от источника до назначения по ходу движения.
 * Для SCAS/CMPS это номер элемента, на котором повтор должен остановиться. */
static int probe(enum op op, int w, int rev, int off, int count, int pos, int protect) {
    int read_src = op == MOVE || op == LOAD || op == CMP_EQ || op == CMP_NE;
    int use_dst = op != LOAD, backwards = rev && count;
    int step = rev ? -w : w;
    int src = 2 * PAGE + off, dst = 7 * PAGE + off + 1;
    if (op == MOVE) dst = src + (rev ? -pos : pos);
    int base_s = src + (backwards ? (count - 1) * w : 0);
    int base_d = dst + (backwards ? (count - 1) * w : 0);
    unsigned mask = ~0u >> (32 - 8 * w), ax = 0x91bde700u + off;
    unsigned expected_ax = ax, expected_flags = 0x44;
    for (int i = 0; i < count; ++i) {
        unsigned a = read_src ? i * 0x010f6521u + 0x4398249bu : ax;
        /* Различается один из байтов слова. SIMD должен выбрать целый элемент. */
        unsigned bit = 1u << ((i + (unsigned)off) % (8 * w));
        unsigned b = (op == SCAN_EQ || op == CMP_EQ) == (i == pos) ? a ^ bit : a;
        if (read_src) memcpy(ram + base_s + i * step, &a, w);
        if (op >= SCAN_EQ) memcpy(ram + base_d + i * step, &b, w);
    }
    int start = (dst < src ? dst : src) - 1;
    int length = (dst > src ? dst : src) + count * w + 1 - start;
    if (op == MOVE) memcpy(ref + start, ram + start, length);
    int used = 0;
    while (used < count) {
        unsigned char *a = ram + base_s + used * step, *b = ram + base_d + used * step;
        used++;
        if (op == MOVE) {
            unsigned v = get(ref + (a - ram), w);
            memcpy(ref + (b - ram), &v, w);
        } else if (op == LOAD) {
            expected_ax = (ax & ~mask) | get(a, w);
        } else {
            unsigned x = read_src ? get(a, w) : ax & mask, y = get(b, w);
            expected_flags = cmp_flags(x, y, mask);
            if ((op == SCAN_EQ || op == CMP_EQ) != (x == y)) break;
        }
    }
    unsigned char *s = ram + base_s, *d = ram + base_d;
    unsigned n = count, flags, before = faults;
    int expect_fault = 0;
    if (protect) {
        int base = protect == 1 ? src : dst;
        int page = protect == 1 || op == MOVE ? 3 * PAGE : 8 * PAGE;
        int first = (page + (rev ? PAGE - 1 : 0) - base) / w;
        int done = rev ? count - 1 - first : first;
        expect_fault = used > done;
        guard = ram + page;
        want_esi = (uintptr_t)(s + read_src * done * step);
        want_edi = (uintptr_t)(d + use_dst * done * step);
        want_ecx = count - done;
        want_df = rev;
        bad_addr = (uintptr_t)(rev ? ram + base + first * w : guard);
        if (mprotect(guard, PAGE, op == MOVE ? PROT_READ : PROT_NONE)) return 3;
    }
    switch (op) {
    case MOVE:    WIDTH("rep movs"); break;
    case LOAD:    WIDTH("rep lods"); break;
    case SCAN_EQ: WIDTH("repe scas"); break;
    case SCAN_NE: WIDTH("repne scas"); break;
    case CMP_EQ:  WIDTH("repe cmps"); break;
    case CMP_NE:  WIDTH("repne cmps"); break;
    }
    if (protect && !expect_fault && mprotect(guard, PAGE, PROT_READ | PROT_WRITE)) return 3;
    cases++;
    if (s != ram + base_s + read_src * used * step || d != ram + base_d + use_dst * used * step ||
        n != (unsigned)(count - used) || ax != expected_ax || (flags & 0xcd5) != (expected_flags | (rev << 10)) ||
        faults != before + expect_fault || (op == MOVE && memcmp(ram + start, ref + start, length))) {
        printf("FAIL op=%d w=%d df=%d off=%d count=%d pos=%d guard=%d n=%u ax=%x flags=%x\n",
               op, w, rev, off, count, pos, protect, n, ax, flags & 0xcd5);
        return 2;
    }
    return 0;
}

int main(void) {
    struct sigaction sa = {.sa_sigaction = fault, .sa_flags = SA_SIGINFO};
    if (sigaction(SIGSEGV, &sa, NULL)) return 1;
    ram = mmap(NULL, LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ram == MAP_FAILED) return 4;
    for (int w = 1; w <= 4; w *= 2) {
        for (int rev = 0; rev < 2; rev++) {
            for (int off = -4; off <= 4; off++) {
                for (int op = MOVE; op <= CMP_NE; op++) {
                    if (probe(op, w, rev, off, 0, 0, 0)) return 5;
                    if (probe(op, w, rev, off, 1, 1, 0)) return 5;
                    if (probe(op, w, rev, off, 2 * PAGE / w + 11, op == MOVE ? 16 : PAGE / w + 3, 0)) return 5;
                    if (op >= SCAN_EQ)
                        for (int k = 0; k <= 35; k++)
                            if (probe(op, w, rev, off, 35, k, 0)) return 6;
                }
                int delta[] = {-23, -4, -1, 0, 1, 2, 3, 4, 5, 7, 8, 15, 16, 29, 32, 63, 64, 65, 87};
                for (unsigned j = 0; j < sizeof(delta) / sizeof(*delta); j++)
                    if (probe(MOVE, w, rev, off, 101, delta[j], 0)) return 7;
            }
            for (int off = 0; off < w; off++) {
                for (int op = MOVE; op <= CMP_NE; op++) {
                    if (op == LOAD || op >= CMP_EQ)
                        if (probe(op, w, rev, off, 3 * PAGE / w, -1, 1)) return 8;
                    if (op != LOAD)
                        if (probe(op, w, rev, off, 3 * PAGE / w, op == MOVE ? 3 : -1, 2)) return 9;
                    /* Сравнение заканчивается перед закрытой страницей, без SIGSEGV. */
                    if (op >= SCAN_EQ)
                        if (probe(op, w, rev, off, 3 * PAGE / w, PAGE / w - 3, 2)) return 10;
                    if (op >= CMP_EQ)
                        if (probe(op, w, rev, off, 3 * PAGE / w, PAGE / w - 3, 1)) return 11;
                }
            }
        }
    }
    printf("cases=%u faults=%u\n", cases, faults);
    puts("STRINGS-OK");
    return 0;
}
