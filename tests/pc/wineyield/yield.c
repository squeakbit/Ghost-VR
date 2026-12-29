/* SPDX-License-Identifier: GPL-3.0-or-later
 * Microsoft's parallel_for waits with Concurrency::Context::Yield, on a console's scheduler: a thread keeps its core
 * until it gives it up (Fallout 4 VR after New Game, /gvr 674). The scheduler is simulated: so many cores, and a thread
 * of this test only runs while it holds one. SwitchToThread and Sleep, as the DLL under test calls them, hand the core
 * on: SwitchToThread to a waiting thread of the same or a higher priority, Sleep to any.
 *   yield.exe <path of msvcr100, msvcr110, msvcr120 or concrt140.dll> [stop at the first hang] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#define CORES 13
#define THREADS 64
static CRITICAL_SECTION cs;
static int free_cores;
static struct waiter { HANDLE go; int prio, order, on; } q[THREADS];
static int order;
static volatile LONG sleeps, switches, stop;
static int deaf;        /* SwitchToThread hands nothing on: no one has measured that it does between a console's FIFO threads */
static __thread int me, prio;

/* the next waiting thread of at least this priority, the highest and then the longest waiting first */
static int next_waiter(int at_least) {
    int best = -1;
    for (int i = 0; i < THREADS; i++)
        if (q[i].on && q[i].prio >= at_least && (best < 0 || q[i].prio > q[best].prio || (q[i].prio == q[best].prio && q[i].order < q[best].order))) best = i;
    return best;
}
static void take_core(void) {
    EnterCriticalSection(&cs);
    if (free_cores) { free_cores--; LeaveCriticalSection(&cs); return; }
    q[me].prio = prio, q[me].order = order++, q[me].on = 1;
    LeaveCriticalSection(&cs);
    WaitForSingleObject(q[me].go, INFINITE);
}
static void give_core(void) {
    EnterCriticalSection(&cs);
    const int n = next_waiter(-100);
    if (n >= 0) q[n].on = 0, SetEvent(q[n].go);
    else free_cores++;
    LeaveCriticalSection(&cs);
}
static BOOL WINAPI sim_switch(void) {
    InterlockedIncrement(&switches);
    if (deaf) return FALSE;
    EnterCriticalSection(&cs);
    const int n = next_waiter(prio);
    if (n >= 0) {
        q[n].on = 0, SetEvent(q[n].go);
        q[me].prio = prio, q[me].order = order++, q[me].on = 1;
    }
    LeaveCriticalSection(&cs);
    if (n >= 0) WaitForSingleObject(q[me].go, INFINITE);
    return n >= 0;
}
static void WINAPI sim_sleep(DWORD ms) {
    InterlockedIncrement(&sleeps);
    give_core();
    Sleep(ms);
    take_core();
}

/* the DLLs built with patches/1912 sleep for less than a millisecond, with ntdll's */
static LONG WINAPI sim_delay(BOOLEAN alertable, const LARGE_INTEGER *time) {
    (void)alertable;
    sim_sleep(time->QuadPart > -10000 ? 1 : (DWORD)(-time->QuadPart / 10000));
    return 0;
}

static void (__cdecl *yield)(void);
static volatile LONG given, ran;

/* The loop in Microsoft's ppl.h that calls it (_Worker_proxy::_Receive_range): _SpinWait::_SpinOnce until the part has
 * come, which yields once in 4000 turns, and each turn asks whether the other thread is blocked. On a PS5 with every core
 * busy 4000 turns take 55 to 110 us (llvm-mca for its processor, two threads to a core), so that long between two yields
 * here as well, in the units the DLL counts in: processor cycles, of which a PS5 has 1.596 GHz. */
struct spinwait { ULONG spin, unknown; int state; void (__cdecl *yield)(void); void *room[4]; };
static void *(__thiscall *sw_ctor)(struct spinwait *, void (__cdecl *)(void));
static BOOLEAN (__thiscall *sw_once)(struct spinwait *);
static BOOLEAN (__thiscall *is_blocked)(const void *);
static void *(__cdecl *current_context)(void *);
static int use_loop, left_there; /* what a program's stack had where its own constructor writes nothing, -1: the DLL's constructor */
#define CYCLES_4000 160000ull /* 100 us */
static void wait_as_the_header(void)
{
    struct spinwait sw = {0};
    void *context[2] = {0};
    current_context(context);
    /* The constructor is inline in Microsoft's concrt.h, so a program has its own: it writes the function and the state,
     * and leaves _M_currentSpin and _M_currentYield to the DLL's _SetSpinCount (Fallout 4 VR, 0x1428b0830) */
    if (left_there < 0) sw_ctor(&sw, yield);
    else memset(&sw, 0xa5, sizeof sw), sw.unknown = left_there, sw.state = 0, sw.yield = yield;
    ULONGLONG from = __builtin_ia32_rdtsc();
    for (unsigned turn = 1; !given && !stop; turn++) {
        is_blocked(context);
        sw_once(&sw);
        if (turn % 100) continue;
        while (__builtin_ia32_rdtsc() - from < CYCLES_4000 / 40) ;
        from = __builtin_ia32_rdtsc();
    }
}
static int called;
static void __cdecl counted(void) { called++; }
struct arg { int id, prio; };
static struct arg args[THREADS];
/* a thread of the parallel_for that waits for the part of the range it asked another for */
static DWORD WINAPI thief(void *p) {
    const struct arg *a = p;
    me = a->id, prio = a->prio;
    take_core();
    if (use_loop) wait_as_the_header();
    while (!given && !stop) yield();
    if (given) InterlockedIncrement(&ran);
    give_core();
    return 0;
}
/* the one that gives it, once it has a core */
static DWORD WINAPI giver(void *p) {
    const struct arg *a = p;
    me = a->id, prio = a->prio;
    take_core();
    given = 1;
    give_core();
    return 0;
}

static int waits(int thieves, int giver_prio, DWORD limit, DWORD *took, double *busy) {
    HANDLE h[THREADS];
    FILETIME a, b, k0, u0, k1, u1;
    given = ran = stop = sleeps = switches = 0;
    free_cores = CORES, order = 0;
    memset(q, 0, sizeof q);
    for (int i = 0; i < THREADS; i++) q[i].go = CreateEventA(NULL, FALSE, FALSE, NULL);
    GetProcessTimes(GetCurrentProcess(), &a, &b, &k0, &u0);
    const DWORD t = GetTickCount();
    for (int i = 0; i < thieves; i++) args[i] = (struct arg){i, 0}, h[i] = CreateThread(NULL, 0, thief, &args[i], 0, NULL);
    Sleep(50);
    args[thieves] = (struct arg){thieves, giver_prio};
    h[thieves] = CreateThread(NULL, 0, giver, &args[thieves], 0, NULL);
    const DWORD end = GetTickCount() + limit;
    while (ran < thieves && GetTickCount() < end) Sleep(5);
    const int ok = ran == thieves;
    *took = GetTickCount() - t;
    GetProcessTimes(GetCurrentProcess(), &a, &b, &k1, &u1);
    #define T(f) ((double)(((ULONGLONG)(f).dwHighDateTime << 32) | (f).dwLowDateTime) / 1e4)
    *busy = *took ? (T(k1) + T(u1) - T(k0) - T(u0)) / *took : 0;
    stop = 1; /* a hang is over once the threads that hold the cores leave */
    for (int i = 0; i <= thieves; i++) WaitForSingleObject(h[i], 5000), CloseHandle(h[i]);
    for (int i = 0; i < THREADS; i++) CloseHandle(q[i].go);
    return ok;
}

static int hook(HMODULE dll, const char *name, void *with) {
    BYTE *b = (BYTE *)dll;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew);
    IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(b + nt->OptionalHeader.DataDirectory[1].VirtualAddress);
    int n = 0;
    for (; d->Name; d++) {
        IMAGE_THUNK_DATA *o = (IMAGE_THUNK_DATA *)(b + d->OriginalFirstThunk), *f = (IMAGE_THUNK_DATA *)(b + d->FirstThunk);
        for (; o->u1.AddressOfData; o++, f++)
            if (!IMAGE_SNAP_BY_ORDINAL(o->u1.Ordinal) && !strcmp((char *)((IMAGE_IMPORT_BY_NAME *)(b + o->u1.AddressOfData))->Name, name)) {
                DWORD old;
                VirtualProtect(f, sizeof *f, PAGE_READWRITE, &old);
                f->u1.Function = (ULONG_PTR)with, n++;
            }
    }
    return n;
}

int main(int argc, char **argv) {
    HMODULE dll = LoadLibraryA(argc > 1 ? argv[1] : "msvcr110.dll");
    char path[MAX_PATH] = "";
    if (dll) GetModuleFileNameA(dll, path, sizeof path);
    yield = dll ? (void *)GetProcAddress(dll, "?Yield@Context@Concurrency@@SAXXZ") : NULL;
    void (__cdecl *spin)(void) = dll ? (void *)GetProcAddress(dll, "?_SpinYield@Context@Concurrency@@SAXXZ") : NULL;
    if (!yield || !spin) { printf("FAIL no DLL to test (%lu)\n", GetLastError()); return 2; }
    printf("%s at %p\n", path, dll);
    /* the real functions first: it has to come back, on any stack, as often as it is called */
    for (int i = 0; i < 5000; i++) yield(), spin();
    /* a DLL without one of them doesn't call it; one that gave way some other way would hang below */
    hook(dll, "SwitchToThread", sim_switch), hook(dll, "Sleep", sim_sleep), hook(dll, "NtDelayExecution", sim_delay);
    InitializeCriticalSection(&cs);
    DWORD took;
    double busy;
    int bad = 0, ok;
#define SAY(what) printf("%s %s: %s, %lu ms, %.1f cores busy, gave way %ld times, slept %ld\n", ok ? "ok  " : "HANG", what, ok ? "all went on" : "nobody went on", took, busy, switches, sleeps), bad += !ok; if (bad && argc > 2) return 1
    ok = waits(8, 0, 4000, &took, &busy);
    SAY("8 threads wait on 13 cores");
    ok = waits(17, 0, 4000, &took, &busy);
    SAY("17 threads wait on 13 cores");
    ok = waits(17, -1, 4000, &took, &busy);
    SAY("17 wait, the thread with the work has a lower priority");
    deaf = 1;
    ok = waits(17, 0, 4000, &took, &busy);
    SAY("17 wait, and SwitchToThread hands nothing on");
    deaf = 0;
    /* a small DLL made from patches/1903 alone has no _SpinWait */
    #define GET(v, name) (v = (void *)GetProcAddress(dll, name))
#ifdef _WIN64
    if (GET(sw_ctor, "??0?$_SpinWait@$00@details@Concurrency@@QEAA@P6AXXZ@Z") && GET(sw_once, "?_SpinOnce@?$_SpinWait@$00@details@Concurrency@@QEAA_NXZ") &&
        GET(is_blocked, "?_IsSynchronouslyBlocked@_Context@details@Concurrency@@QEBA_NXZ") && GET(current_context, "?_CurrentContext@_Context@details@Concurrency@@SA?AV123@XZ")) {
#else
    if (GET(sw_ctor, "??0?$_SpinWait@$00@details@Concurrency@@QAE@P6AXXZ@Z") && GET(sw_once, "?_SpinOnce@?$_SpinWait@$00@details@Concurrency@@QAE_NXZ") &&
        GET(is_blocked, "?_IsSynchronouslyBlocked@_Context@details@Concurrency@@QBE_NXZ") && GET(current_context, "?_CurrentContext@_Context@details@Concurrency@@SA?AV123@XZ")) {
#endif
        use_loop = 1, left_there = -1;
        ok = waits(17, 0, 4000, &took, &busy);
        SAY("17 wait in the header's own loop");
        left_there = 0;
        ok = waits(17, 0, 4000, &took, &busy);
        SAY("17 wait in it as a program has it compiled in, 0 left on the stack");
        left_there = 0x7ffe;
        ok = waits(17, 0, 4000, &took, &busy);
        SAY("17 wait in it as a program has it compiled in, something else left there");
        left_there = -1;
        ok = waits(17, -1, 4000, &took, &busy);
        SAY("17 wait in it, the thread with the work has a lower priority");
        deaf = 1;
        ok = waits(17, 0, 4000, &took, &busy);
        SAY("17 wait in it, and SwitchToThread hands nothing on");
        deaf = use_loop = 0;
    }
    /* _SpinWait<1> yields once a round of its turns and then says no once; _SpinWait<0> never does */
#ifdef _WIN64
    BOOLEAN (*once[2])(struct spinwait *) = {(void *)GetProcAddress(dll, "?_SpinOnce@?$_SpinWait@$0A@@details@Concurrency@@QEAA_NXZ"), (void *)GetProcAddress(dll, "?_SpinOnce@?$_SpinWait@$00@details@Concurrency@@QEAA_NXZ")};
    void (*set[2])(struct spinwait *, unsigned) = {(void *)GetProcAddress(dll, "?_SetSpinCount@?$_SpinWait@$0A@@details@Concurrency@@QEAAXI@Z"), (void *)GetProcAddress(dll, "?_SetSpinCount@?$_SpinWait@$00@details@Concurrency@@QEAAXI@Z")};
#else
    BOOLEAN (__thiscall *once[2])(struct spinwait *) = {(void *)GetProcAddress(dll, "?_SpinOnce@?$_SpinWait@$0A@@details@Concurrency@@QAE_NXZ"), (void *)GetProcAddress(dll, "?_SpinOnce@?$_SpinWait@$00@details@Concurrency@@QAE_NXZ")};
    void (__thiscall *set[2])(struct spinwait *, unsigned) = {(void *)GetProcAddress(dll, "?_SetSpinCount@?$_SpinWait@$0A@@details@Concurrency@@QAEXI@Z"), (void *)GetProcAddress(dll, "?_SetSpinCount@?$_SpinWait@$00@details@Concurrency@@QAEXI@Z")};
#endif
    for (int kind = 0; once[0] && once[1] && set[0] && set[1] && kind < 2; kind++) {
        for (int left = 0; left < 2; left++) {
            struct spinwait sw = {.unknown = left ? 0x7ffe : 0, .yield = counted};
            int no = 0, turns = 0;
            called = 0;
            set[kind](&sw, 10);
            ok = sw.spin == 10 && sw.unknown == (ULONG)kind && sw.state == 1;
            while (no < 3 && turns < 100000) no += !once[kind](&sw), turns++;
            ok = ok && no == 3 && called == (kind ? 3 : 0);
            printf("%s _SpinWait<%d>, %s left there: 3 rounds, yielded %d times\n", ok ? "ok  " : "FAIL", kind, left ? "something" : "0", called), bad += !ok;
        }
    }
    /* a wait of 0.1 ms is over before it sleeps; the Mac may stop this thread in the middle of a few of them */
    me = 0, prio = 0, free_cores = CORES - 1, sleeps = 0;
    LARGE_INTEGER hz, from, now;
    QueryPerformanceFrequency(&hz);
    int calls = 0;
    for (int r = 0; r < 50; r++) {
        QueryPerformanceCounter(&from);
        do yield(), calls++, QueryPerformanceCounter(&now); while (now.QuadPart - from.QuadPart < hz.QuadPart / 10000);
        Sleep(3);
    }
    ok = sleeps <= 5;
    printf("%s 50 short waits, %d calls: slept %ld times\n", ok ? "ok  " : "FAIL", calls, sleeps), bad += !ok;
    printf(bad ? "%d FAILED\n" : "yield: all passed\n", bad);
    return bad != 0;
}
