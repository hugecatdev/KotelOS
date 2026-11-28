// Цена перехода в ядро в госте: системные вызовы, ошибки страниц, fork, переключение процессов.
// Сборка: .cache/i686-linux-musl-cross/bin/i686-linux-musl-gcc -O2 -static -o build/kb tests/kb.c
// (tests/kprof.py и tests/kentry.py собирают сами). Аргумент - одна часть: loop getppid clock read pipe fault fork switch
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static double now(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

#define REPORT(name, n, t, unit, k) printf("%-22s %9.0f %s\n", name, (t) / (n) * (k), unit)

int main(int argc, char **argv) {
	const char *only = argc > 1 ? argv[1] : "";
	double t;
	volatile unsigned long sink = 0;
	char buf[64];
	if (!*only || !strcmp(only, "loop")) {  // опора: простой целочисленный цикл
		unsigned long n = 20000000, x = 1;
		t = now();
		for (unsigned long i = 0; i < n; i++) x = x * 1103515245 + i;
		sink = x;
		REPORT("int-loop/iter", n, now() - t, "ns", 1e9);
	}
	if (!*only || !strcmp(only, "getppid")) {
		int n = 100000;
		t = now();
		for (int i = 0; i < n; i++) sink += getppid();
		REPORT("getppid", n, now() - t, "ns", 1e9);
		t = now();
		for (int i = 0; i < n; i++) sink += syscall(SYS_getppid);
		REPORT("getppid (int 0x80)", n, now() - t, "ns", 1e9);
	}
	if (!*only || !strcmp(only, "clock")) {
		struct timespec ts;
		int n = 100000;
		t = now();
		for (int i = 0; i < n; i++) clock_gettime(CLOCK_MONOTONIC, &ts);
		REPORT("clock_gettime", n, now() - t, "ns", 1e9);
	}
	if (!*only || !strcmp(only, "read")) {
		int fd = open("/dev/zero", O_RDONLY), n = 100000;
		t = now();
		for (int i = 0; i < n; i++) sink += read(fd, buf, 64);
		REPORT("read 64 /dev/zero", n, now() - t, "ns", 1e9);
		close(fd);
	}
	if (!*only || !strcmp(only, "pipe")) {
		int p[2], n = 50000;
		pipe(p);
		t = now();
		for (int i = 0; i < n; i++) { write(p[1], buf, 64); sink += read(p[0], buf, 64); }
		REPORT("pipe write+read", n, now() - t, "ns", 1e9);
		close(p[0]); close(p[1]);
	}
	if (!*only || !strcmp(only, "fault")) {  // первая запись в анонимную страницу
		int n = 8192;
		char *m = mmap(0, n * 4096L, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		t = now();
		for (int i = 0; i < n; i++) m[i * 4096L] = 1;
		REPORT("page fault (anon)", n, now() - t, "ns", 1e9);
		t = now();
		for (int i = 0; i < n; i++) sink += m[i * 4096L];
		REPORT("touch mapped page", n, now() - t, "ns", 1e9);
		munmap(m, n * 4096L);
	}
	if (!*only || !strcmp(only, "fork")) {
		int n = 300;
		t = now();
		for (int i = 0; i < n; i++) {
			pid_t p = fork();
			if (!p) _exit(0);
			waitpid(p, 0, 0);
		}
		REPORT("fork+exit+wait", n, now() - t, "us", 1e6);
	}
	if (!*only || !strcmp(only, "switch")) {  // переключение процессов: пинг-понг по двум каналам
		int a[2], b[2], n = 20000;
		pipe(a); pipe(b);
		pid_t p = fork();
		if (!p) {
			for (int i = 0; i < n; i++) { read(a[0], buf, 1); write(b[1], buf, 1); }
			_exit(0);
		}
		t = now();
		for (int i = 0; i < n; i++) { write(a[1], buf, 1); read(b[0], buf, 1); }
		REPORT("ping-pong round trip", n, now() - t, "ns", 1e9);
		waitpid(p, 0, 0);
	}
	return sink == 42;
}
