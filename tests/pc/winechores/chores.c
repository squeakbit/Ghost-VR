/* SPDX-License-Identifier: GPL-3.0-or-later
 * The chores of Microsoft's parallel_for in the Visual C++ runtimes Ghost VR ships (pc/wine-kit/patches/1912): every chore
 * runs once, on no more threads than the scheduler has processors, and a chore that waits for another one, in any of the
 * ways the runtime can see, doesn't keep that one from running.
 *   chores.exe <path of msvcr100, msvcr110, msvcr120 or concrt140.dll> */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

struct chore { const void *vtable; void (__cdecl *proc)(struct chore *); void *collection; void (__cdecl *wrapper)(struct chore *); void *unk[6]; void *arg; LONG ran; };
struct collection { void *room[40]; };
#ifdef _WIN64
#define MEMBER "QEAA"
#define P "PE"
#else
#define MEMBER "QAE"
#define P "P"
#endif
static struct collection *(__thiscall *ctor)(struct collection *, void *);
static void (__thiscall *dtor)(struct collection *), (__thiscall *schedule)(struct collection *, struct chore *), (__thiscall *unblock)(void *);
static int (__stdcall *run_and_wait)(struct collection *, struct chore *);
static unsigned (__cdecl *processors)(void);
static void (__cdecl *yield)(void), (__cdecl *block)(void), (__cdecl *oversubscribe)(BOOLEAN);
static void *(__cdecl *current)(void);
static unsigned N;

static struct collection *__thiscall as_in_the_header(struct collection *c, void *token) {
    (void)token;
    memset(c, 0, sizeof *c);
    ((LONG *)&c->room[4])[1] = 0x80000000; /* _M_finishedChores: nothing waited for yet */
    return c;
}
static LONG tids[4096], threads, running, most_running;
static void seen(void) {
    const LONG me = GetCurrentThreadId();
    LONG n = threads;
    for (LONG i = 0; i < n; i++) if (tids[i] == me) return;
    tids[InterlockedIncrement(&threads) - 1] = me; /* each thread writes only its own id */
}
static void enter(void) {
    seen();
    const LONG n = InterlockedIncrement(&running);
    for (LONG m = most_running; n > m && InterlockedCompareExchange(&most_running, n, m) != m; m = most_running) ;
}
static void leave(void) { InterlockedDecrement(&running); }
static void busy(int us) {
    LARGE_INTEGER hz, a, b;
    QueryPerformanceFrequency(&hz), QueryPerformanceCounter(&a);
    do QueryPerformanceCounter(&b); while ((b.QuadPart - a.QuadPart) * 1000000 < us * hz.QuadPart);
}
/* a loop of n chores, the last of them run by the caller like a parallel_for does; how many didn't run exactly once */
static int loop(int n, void (__cdecl *proc)(struct chore *), void *arg) {
    struct collection c;
    struct chore *q = calloc(n, sizeof *q);
    int bad = 0;
    ctor(&c, NULL);
    for (int i = 0; i < n; i++) q[i].proc = proc, q[i].arg = arg;
    for (int i = 0; i < n - 1; i++) schedule(&c, &q[i]);
    run_and_wait(&c, &q[n - 1]);
    if (dtor) dtor(&c);
    for (int i = 0; i < n; i++) bad += q[i].ran != 1;
    free(q);
    return bad;
}
static LONG wrong;
static void __cdecl small(struct chore *c) { enter(); busy(5); InterlockedIncrement(&c->ran); leave(); }
static void __cdecl nested(struct chore *c) {
    seen();
    const int depth = (int)(INT_PTR)c->arg;
    InterlockedExchangeAdd(&wrong, loop(6, depth ? nested : small, (void *)(INT_PTR)(depth - 1)));
    InterlockedIncrement(&c->ran);
}
/* the first 2N chores wait for the ones behind them */
static struct wait { LONG next, half; void *volatile ctx[1024]; HANDLE ev[1024]; volatile LONG flag[1024]; } w;
static void __cdecl blocks(struct chore *c) {
    const LONG i = InterlockedIncrement(&w.next) - 1;
    seen();
    if (i < w.half) { w.ctx[i] = current(); block(); }
    else { while (!w.ctx[i - w.half]) Sleep(0); unblock(w.ctx[i - w.half]); }
    InterlockedIncrement(&c->ran);
}
static void __cdecl yields(struct chore *c) {
    const LONG i = InterlockedIncrement(&w.next) - 1;
    seen();
    if (i < w.half) while (!w.flag[i]) yield();
    else w.flag[i - w.half] = 1;
    InterlockedIncrement(&c->ran);
}
static void __cdecl waits(struct chore *c) {
    const LONG i = InterlockedIncrement(&w.next) - 1;
    seen();
    if (i < w.half) { oversubscribe(TRUE); WaitForSingleObject(w.ev[i], INFINITE); oversubscribe(FALSE); }
    else SetEvent(w.ev[i - w.half]);
    InterlockedIncrement(&c->ran);
}
static int waiting(void (__cdecl *proc)(struct chore *)) {
    memset(&w, 0, sizeof w);
    w.half = 2 * N;
    for (LONG i = 0; i < w.half; i++) w.ev[i] = CreateEventA(NULL, TRUE, FALSE, NULL);
    const int bad = loop(4 * N, proc, NULL);
    for (LONG i = 0; i < w.half; i++) CloseHandle(w.ev[i]);
    return bad;
}
static DWORD WINAPI caller(void *arg) {
    for (int i = 0; i < 100; i++) InterlockedExchangeAdd(&wrong, loop(N, small, NULL));
    return 0;
}
struct job { const char *name; int (*run)(void); LONG threads; };
static int t_flat(void) { int bad = 0; for (int i = 0; i < 400; i++) bad += loop(N, small, NULL); return bad; }
static int t_nested(void) { wrong = 0; int bad = 0; for (int i = 0; i < 10; i++) bad += loop(6, nested, (void *)2); return bad + wrong; }
static int t_callers(void) {
    HANDLE h[8]; wrong = 0;
    for (int i = 0; i < 8; i++) h[i] = CreateThread(NULL, 0, caller, NULL, 0, NULL);
    for (int i = 0; i < 8; i++) WaitForSingleObject(h[i], INFINITE), CloseHandle(h[i]);
    return wrong;
}
static int t_blocks(void) { return waiting(blocks); }
static int t_yields(void) { return waiting(yields); }
static int t_waits(void) { return waiting(waits); }
static int result;
static DWORD WINAPI runner(void *p) { result = ((struct job *)p)->run(); return 0; }

int main(int argc, char **argv) {
    HMODULE dll = LoadLibraryA(argc > 1 ? argv[1] : "msvcr110.dll");
#define GET(v, name) (v = dll ? (void *)GetProcAddress(dll, name) : NULL) || (printf("FAIL no %s\n", name), exit(2), 0)
#define COLLECTION "_StructuredTaskCollection@details@Concurrency@@"
    ctor = dll ? (void *)GetProcAddress(dll, "??0" COLLECTION MEMBER "@" P "AV_CancellationTokenState@12@@Z") : NULL;
    if (!ctor) ctor = as_in_the_header; /* msvcr100: a program has it compiled in */
    dtor = dll ? (void *)GetProcAddress(dll, "??1" COLLECTION MEMBER "@XZ") : NULL; /* msvcr110 has none: the header's is inline */
    GET(schedule, "?_Schedule@" COLLECTION MEMBER "X" P "AV_UnrealizedChore@23@@Z");
#ifdef _WIN64
    GET(run_and_wait, "?_RunAndWait@" COLLECTION "QEAA?AW4_TaskCollectionStatus@23@PEAV_UnrealizedChore@23@@Z");
    GET(current, "?CurrentContext@Context@Concurrency@@SAPEAV12@XZ");
#else
    GET(run_and_wait, "?_RunAndWait@" COLLECTION "QAG?AW4_TaskCollectionStatus@23@PAV_UnrealizedChore@23@@Z");
    GET(current, "?CurrentContext@Context@Concurrency@@SAPAV12@XZ");
#endif
    GET(processors, "?GetNumberOfVirtualProcessors@CurrentScheduler@Concurrency@@SAIXZ");
    GET(yield, "?Yield@Context@Concurrency@@SAXXZ");
    GET(block, "?Block@Context@Concurrency@@SAXXZ");
    GET(oversubscribe, "?Oversubscribe@Context@Concurrency@@SAX_N@Z");
    current();
    N = processors();
    unblock = (*(void (__thiscall ***)(void *))current())[3]; /* Context: GetId, GetVirtualProcessorId, GetScheduleGroupId, Unblock */
    printf("%u processors\n", N);
    /* threads allowed: the callers' own and one for each processor; a chore that waits lets another thread start */
    struct job jobs[] = {{"400 loops, one after the other", t_flat, 1 + N}, {"loops in loops in loops", t_nested, 0}, {"8 threads with loops of their own", t_callers, 8 + N},
        {"chores that block until a later one lets them go on", t_blocks, 0}, {"chores that yield until a later one has run", t_yields, 0}, {"chores that say they will wait, and do", t_waits, 0}};
    int bad = 0;
    for (unsigned i = 0; i < sizeof jobs / sizeof *jobs; i++) {
        const DWORD t = GetTickCount();
        threads = running = most_running = 0;
        HANDLE h = CreateThread(NULL, 0, runner, &jobs[i], 0, NULL);
        if (WaitForSingleObject(h, 8000)) { printf("HANG %s\n", jobs[i].name); fflush(stdout); _exit(1); }
        CloseHandle(h);
        /* the pool may hand a worker's place to another of its threads, so what counts is how many work at a time */
        const int ok = !result && (!jobs[i].threads || most_running <= jobs[i].threads);
        printf("%s %s: %d wrong, %ld threads, %ld at a time, %lu ms\n", ok ? "ok  " : "FAIL", jobs[i].name, result, threads, most_running, GetTickCount() - t), bad += !ok;
    }
    printf(bad ? "%d FAILED\n" : "chores: all passed\n", bad);
    fflush(stdout);
    _exit(bad != 0);
}
