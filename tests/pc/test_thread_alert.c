/* pc/wine-kit/patches/1910: Wine's thread alerts sleep on a word by _umtx_op, as on Linux and macOS, not on a kqueue per
 * thread. The two functions come out of the patch itself (thread_alert.inc, made by tests/run.sh); FreeBSD's _umtx_op is
 * played by macOS's or Linux's own, with FreeBSD's rules: relative times, ETIMEDOUT, EINVAL for a time it wouldn't take. The
 * alert and the wait around them are Wine's own lines for USE_FUTEX. More threads than a PS5 process has kqueues (256). */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/futex.h>
#include <sys/syscall.h>
#endif
typedef int LONG;
typedef unsigned int UINT;
static uint64_t ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }
static atomic_long calls, wrong;
#ifdef __APPLE__
extern int __ulock_wait(uint32_t op, void *addr, uint64_t value, uint32_t us);
extern int __ulock_wake(uint32_t op, void *addr, uint64_t value);
#endif
int _umtx_op(void *obj, int op, unsigned long val, void *uaddr, void *uaddr2)
{
    calls++;
    if (op == 16) { /* UMTX_OP_WAKE_PRIVATE */
#ifdef __APPLE__
        while (val--) __ulock_wake(1, obj, 0);
#else
        syscall(SYS_futex, obj, FUTEX_WAKE_PRIVATE, (int)val, 0, 0, 0);
#endif
        return 0;
    }
    if (op != 15 || val > UINT32_MAX) { wrong++; errno = EINVAL; return -1; } /* UMTX_OP_WAIT_UINT_PRIVATE */
    struct { struct timespec timeout; uint32_t flags, clockid; } *t = uaddr2;
    if (t && ((uintptr_t)uaddr != sizeof(*t) || t->flags || t->clockid != 4 || t->timeout.tv_sec < 0 || t->timeout.tv_nsec < 0 || t->timeout.tv_nsec >= 1000000000)) {
        wrong++; errno = EINVAL; return -1;
    }
    const uint64_t us = t ? (uint64_t)t->timeout.tv_sec * 1000000 + (uint64_t)(t->timeout.tv_nsec + 999) / 1000 : 0;
    if (__atomic_load_n((uint32_t *)obj, __ATOMIC_SEQ_CST) != (uint32_t)val) return 0;
#ifdef __APPLE__
    int r = __ulock_wait(1, obj, val, us > UINT32_MAX ? UINT32_MAX : (uint32_t)us);
#else
    struct timespec rel = {(time_t)(us / 1000000), (long)(us % 1000000) * 1000};
    int r = (int)syscall(SYS_futex, obj, FUTEX_WAIT_PRIVATE, (int)val, t ? &rel : NULL, 0, 0);
    if (r < 0 && errno == EAGAIN) return 0;
#endif
    if (r < 0) return -1;
    return 0;
}
#include "thread_alert.inc"

#define THREADS 600
#define exchange(p, v) __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST)
static LONG entry[THREADS + 1];
static void alert(int i) { if (!exchange(&entry[i], 1)) futex_wake_one(&entry[i]); } /* NtAlertThreadByThreadId */
static int waits(int i, int64_t us) /* NtWaitForAlertByThreadId: 1 alerted, 0 the time is over; us < 0: for good */
{
    const uint64_t end = ns() + (uint64_t)us * 1000;
    while (!exchange(&entry[i], 0)) {
        int ret;
        if (us >= 0) {
            const uint64_t now = ns(), left = now < end ? end - now : 0;
            struct timespec t = {(time_t)(left / 1000000000), (long)(left % 1000000000) / 100 * 100};
            ret = futex_wait(&entry[i], 0, &t);
        } else ret = futex_wait(&entry[i], 0, NULL);
        if (ret == -1 && errno == ETIMEDOUT) return 0;
    }
    return 1;
}
static atomic_int up, over;
static void *sleeper(void *arg)
{
    const int i = (int)(intptr_t)arg;
    up++;
    for (int round = 0; round < 20; round++) {
        if (!waits(i, round & 1 ? 30000000 : -1)) { wrong++; break; }
        over++;
    }
    return NULL;
}
static int bad;
#define CHECK(what, ...) do { const int ok_ = (what); printf("%s ", ok_ ? "ok  " : "FAIL"); printf(__VA_ARGS__); printf("\n"); bad += !ok_; } while (0)
int main(void)
{
    alarm(50);
    alert(0); alert(0);
    CHECK(waits(0, -1) == 1 && !entry[0] && calls == 1, "an alert before the wait is kept, once, and one system call does for both");
    uint64_t t = ns();
    CHECK(waits(0, 0) == 0 && ns() - t < 50000000, "a wait of no time is over at once, without the kernel");
    t = ns();
    CHECK(waits(0, 20000) == 0 && ns() - t >= 19000000, "a wait of 20 ms ends after %.1f", (double)(ns() - t) / 1e6);
    struct timespec far = {(time_t)0x7fffffff * 4, 0}; /* what INT64_MAX ticks give: for good, as before */
    entry[0] = 1;
    CHECK(futex_wait(&entry[0], 0, &far) == 0 && !wrong, "a time no kernel takes is for good");
    entry[0] = 0;
    pthread_t thread[THREADS + 1];
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 65536);
    for (intptr_t i = 1; i <= THREADS; i++) assert(!pthread_create(&thread[i], &attr, sleeper, (void *)i));
    while (up < THREADS) usleep(1000);
    usleep(20000);
    CHECK(over == 0, "%d threads sleep, 256 kqueues would have been too few", THREADS);
    for (int round = 0; round < 20; round++) {
        for (int i = 1; i <= THREADS; i++) alert(i);
        for (int n = 0; over < (round + 1) * THREADS && n < 20000; n++) usleep(500);
    }
    CHECK(over == 20 * THREADS && !wrong, "every one woke for each of its 20 alerts (%d)", (int)over);
    for (int i = 1; i <= THREADS; i++) pthread_join(thread[i], NULL);
    printf(bad ? "thread alert: %d failed\n" : "thread alert: all passed\n", bad);
    return bad ? 1 : 0;
}
