/* Сравнение и копирование в обычной памяти. Первый проход прогревает JIT. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

enum { N = 64 * 1024, DISTANCE = 13 };
static unsigned char a[N + DISTANCE] __attribute__((aligned(4096)));
static unsigned char b[N] __attribute__((aligned(4096)));

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + 1.e-9 * t.tv_nsec;
}

int main(void) {
    for (unsigned pass = 0; pass <= 3; pass++) {
        memset(a, 0x41, N);
        a[N - 1] = 0x42;
        memcpy(b, a, N);
        double t = now();
        for (int i = 0; i < 4096; i++) {
            const unsigned char *p = a;
            unsigned n = N, found;
            __asm__ volatile("repne scasb" : "+D"(p), "+c"(n), "=@ccz"(found) : "a"(0x42) : "memory");
            if (!found || n || p != a + N) return 1;
        }
        t = now() - t;
        if (pass) printf("TIME scasb %u %.6f OK\n", pass, t);

        t = now();
        for (int i = 0; i < 4096; i++) {
            const unsigned char *p = a, *q = b;
            unsigned n = N, equal;
            __asm__ volatile("repe cmpsb" : "+S"(p), "+D"(q), "+c"(n), "=@ccz"(equal) : : "memory");
            if (!equal || n || p != a + N || q != b + N) return 2;
        }
        t = now() - t;
        if (pass) printf("TIME cmpsb %u %.6f OK\n", pass, t);

        t = now();
        for (int i = 0; i < 32768; i++) {
            const unsigned char *p = a;
            unsigned n = N, v = 0;
            __asm__ volatile("rep lodsb" : "+S"(p), "+c"(n), "+a"(v) : : "memory");
            if (v != 0x42 || n || p != a + N) return 3;
        }
        t = now() - t;
        if (pass) printf("TIME lodsb %u %.6f OK\n", pass, t);

        // Перекрывающиеся диапазоны. Каждый блок копирует только что записанный.
        for (int i = 0; i < DISTANCE; i++) a[i] = 1 + i;
        t = now();
        for (int i = 0; i < 4096; i++) {
            const unsigned char *p = a;
            unsigned char *q = a + DISTANCE;
            unsigned n = N;
            __asm__ volatile("rep movsb" : "+S"(p), "+D"(q), "+c"(n) : : "memory");
            if (n || p != a + N || q != a + N + DISTANCE) return 4;
        }
        t = now() - t;
        for (int i = 0; i < N + DISTANCE; i++)
            if (a[i] != 1 + i % DISTANCE) return 5;
        if (pass) printf("TIME movsb %u %.6f OK\n", pass, t);
    }
    return 0;
}
