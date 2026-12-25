/*
 * REP STOSB/W/D в обе стороны. Проверяем память, ECX, EDI и DF, в том числе при
 * остановке на защищённой странице и повторном выполнении с места отказа.
 * Сравнение с хостом выполняет tests/jitcheck.py.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#include <ucontext.h>

enum { PAGE = 4096, LEN = 7 * PAGE };
static uint8_t expected[LEN], *mapping, *readonly;
static volatile uint32_t fault_addr, expected_edi, expected_ecx, expected_df;
static volatile int n_faults;
static int total;
static void handle_fault(int sig, siginfo_t *si, void *u) {
    ucontext_t *ctx = u;
    greg_t *r = ctx->uc_mcontext.gregs;
    if (sig != SIGSEGV || (uintptr_t)si->si_addr != fault_addr || (uint32_t)r[REG_EDI] != expected_edi ||
        (uint32_t)r[REG_ECX] != expected_ecx || ((r[REG_EFL] >> 10) & 1) != expected_df || ++n_faults > 64)
        _exit(10);
    if (mprotect(readonly, PAGE, PROT_READ | PROT_WRITE)) _exit(11);
}

#define REP_STOS(direction, op)                                                                              \
    __asm__ volatile(direction "\n\trep " #op "\n\tpushfl\n\tpopl %2\n\tcld"                                 \
                     : "+D"(p), "+c"(n), "=r"(flags)                                                         \
                     : "a"(value)                                                                            \
                     : "cc", "memory")
/* Компилятор рассчитывает, что за пределами asm флаг DF сброшен. */
#define STOS(op)                                                                                             \
    do {                                                                                                     \
        if (backwards)                                                                                       \
            REP_STOS("std", op);                                                                             \
        else                                                                                                 \
            REP_STOS("cld", op);                                                                             \
    } while (0)

static int probe(int step, int backwards, int offset, unsigned count, uint32_t value, int protect) {
    memset(mapping, 0x6d, LEN);
    memset(expected, 0x6d, LEN);
    for (unsigned i = 0; i < count; i++)
        memcpy(expected + offset + i * step, &value, step);
    uint8_t *start = mapping + offset, *end = start + count * step;
    uint8_t *p = backwards && count ? end - step : start;
    if (protect) {
        readonly = mapping + 3 * PAGE;
        // На стыке страниц адрес первого недоступного байта может отличаться от EDI.
        unsigned first = (readonly - start + (backwards ? PAGE - 1 : 0)) / step;
        expected_edi = (uintptr_t)(start + first * step);
        fault_addr = backwards ? expected_edi : (uintptr_t)readonly;
        expected_ecx = backwards ? first + 1 : count - first;
        expected_df = backwards;
        if (mprotect(readonly, PAGE, PROT_READ)) return 3;
    }
    unsigned n = count, flags;
    if (step == 4) {
        STOS(stosl);
    } else if (step == 2) {
        STOS(stosw);
    } else {
        STOS(stosb);
    }
    total++;
    if (n || p != (backwards && count ? start - step : end) || (int)((flags >> 10) & 1) != backwards ||
        memcmp(expected, mapping, LEN)) {
        printf("FAIL step=%d df=%d off=%d count=%u value=%08x guard=%d\n", step, backwards, offset, count,
               value, protect);
        return 2;
    }
    return 0;
}

int main(void) {
    struct sigaction sa = {.sa_sigaction = handle_fault, .sa_flags = SA_SIGINFO};
    sigaction(SIGSEGV, &sa, NULL);
    mapping = mmap(NULL, LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED) return 4;
    uint32_t patterns[] = {0, 0xffffffff, 0x12121212, 0xff00eeee, 0x84858283};
    for (int w = 1; w <= 4; w *= 2) {
        unsigned counts[] = {0, 1, 7, PAGE / w - 1, PAGE / w, PAGE / w + 1, 3 * PAGE / w + 11};
        for (int rev = 0; rev < 2; rev++) {
            for (int j = 0; j < 5; j++) {
                for (int off = PAGE - 4; off <= PAGE + 3; off++) {
                    for (int i = 0; i < 7; i++) {
                        int r = probe(w, rev, off, counts[i], patterns[j], 0);
                        if (r) return r;
                    }
                }
            }
            for (int j = 0; j <= 1; j++)
                for (int k = 0; k < w; k++) {
                    int r = probe(w, rev, PAGE + k, 4 * PAGE / w, j ? patterns[4] : patterns[2], 1);
                    if (r) return r;
                }
        }
    }
    printf("cases=%d faults=%d\n", total, n_faults);
    if (n_faults != 28) return 5;
    puts("STOS-OK");
    return 0;
}
