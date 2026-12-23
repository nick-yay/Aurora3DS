/*
 * Aurora3DS guest fixture: two threads, events, a timed wait and a sleep.
 * Rebuild threads_demo_elf.hpp with build-fixtures.ps1 after editing.
 *
 * Expected OutputDebugString sequence on success, followed by ExitProcess:
 *   aurora: main start
 *   aurora: worker waiting
 *   aurora: main created worker
 *   aurora: worker 5! = 120
 *   aurora: main resumed
 *   aurora: threads ok
 * Any unexpected result, value or thread order ends in svc Break.
 */
typedef unsigned int u32;
typedef int s32;
typedef long long s64;
typedef unsigned long long u64;

#define INFINITE (-1LL)
#define TIMEOUT_RESULT 0x09401BFEu
#define TICKS_PER_MS 268111u
#define WORKER_ARGUMENT 7u

static inline __attribute__((noreturn)) void exit_process(void) {
    __asm__ volatile("svc 0x03" : : : "memory");
    for (;;) {}
}
static inline __attribute__((noreturn)) void exit_thread(void) {
    __asm__ volatile("svc 0x09" : : : "memory");
    for (;;) {}
}
static inline __attribute__((noreturn)) void fail(void) {
    register u32 r0 __asm__("r0") = 1; /* break reason: assert */
    __asm__ volatile("svc 0x3C" : "+r"(r0) : : "r1", "r2", "r3", "r12", "memory", "cc");
    for (;;) {}
}
static inline s32 create_thread(u32 *out, s32 prio, void (*entry)(u32), u32 arg, void *top) {
    register u32 r0 __asm__("r0") = (u32)prio;
    register u32 r1 __asm__("r1") = (u32)entry;
    register u32 r2 __asm__("r2") = arg;
    register u32 r3 __asm__("r3") = (u32)top;
    register u32 r4 __asm__("r4") = (u32)-2;
    __asm__ volatile("svc 0x08" : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3) : "r"(r4) : "r12", "memory", "cc");
    *out = r1;
    return (s32)r0;
}
/* SleepThread has no result code. */
static inline void sleep_ns(s64 ns) {
    register u32 r0 __asm__("r0") = (u32)ns;
    register u32 r1 __asm__("r1") = (u32)((u64)ns >> 32);
    __asm__ volatile("svc 0x0A" : "+r"(r0), "+r"(r1) : : "r2", "r3", "r12", "memory", "cc");
}
static inline s32 create_event(u32 *out, u32 type) {
    register u32 r0 __asm__("r0") = 0;
    register u32 r1 __asm__("r1") = type;
    __asm__ volatile("svc 0x17" : "+r"(r0), "+r"(r1) : : "r2", "r3", "r12", "memory", "cc");
    *out = r1;
    return (s32)r0;
}
#define HANDLE_CALL(name, number)                                                        \
    static inline s32 name(u32 handle) {                                                 \
        register u32 r0 __asm__("r0") = handle;                                          \
        __asm__ volatile("svc " number : "+r"(r0) : : "r1", "r2", "r3", "r12", "memory", "cc"); \
        return (s32)r0;                                                                  \
    }
HANDLE_CALL(signal_event, "0x18")
HANDLE_CALL(close_handle, "0x23")
static inline u32 wait_one(u32 handle, s64 ns) {
    register u32 r0 __asm__("r0") = handle;
    register u32 r2 __asm__("r2") = (u32)ns;
    register u32 r3 __asm__("r3") = (u32)((u64)ns >> 32);
    __asm__ volatile("svc 0x24" : "+r"(r0), "+r"(r2), "+r"(r3) : : "r1", "r12", "memory", "cc");
    return r0;
}
static inline u64 system_tick(void) {
    register u32 r0 __asm__("r0");
    register u32 r1 __asm__("r1");
    __asm__ volatile("svc 0x28" : "=r"(r0), "=r"(r1) : : "r2", "r3", "r12", "memory", "cc");
    return ((u64)r1 << 32) | r0;
}
static inline s32 debug_string(const char *text, u32 length) {
    register u32 r0 __asm__("r0") = (u32)text;
    register u32 r1 __asm__("r1") = length;
    __asm__ volatile("svc 0x3D" : "+r"(r0), "+r"(r1) : : "r2", "r3", "r12", "memory", "cc");
    return (s32)r0;
}

#define LOG(text)                                             \
    do {                                                      \
        static const char message[] = text;                   \
        if (debug_string(message, sizeof(message) - 1) != 0) fail(); \
    } while (0)
/* Checks the interleaving in the guest and exposes it to the host. */
#define STEP(expected, text)                  \
    do {                                      \
        if (next_step != (expected)) fail();  \
        next_step = (expected) + 1;           \
        LOG(text);                            \
    } while (0)

/* Guest memory survives stop/start: _start initializes all of these. */
static volatile u32 next_step;
static volatile u32 factorial_input; /* volatile so 5! is computed at run time */
static u32 request, reply;

static u32 worker_stack[256] __attribute__((aligned(8)));

/* optnone keeps real recursion, which exercises BL, PUSH and POP {pc}. */
__attribute__((noinline, optnone)) static u32 factorial(u32 n) { return n < 2 ? 1 : n * factorial(n - 1); }

static void worker(u32 argument) {
    if (argument != WORKER_ARGUMENT) fail();
    STEP(1, "aurora: worker waiting");
    if (wait_one(request, INFINITE) != 0) fail();
    if (factorial(factorial_input) != 120) fail();
    STEP(3, "aurora: worker 5! = 120");
    if (signal_event(reply) != 0) fail();
    exit_thread();
}

/* Runs on the stack the session provides. */
__attribute__((used, noreturn)) void _start(void) {
    u32 thread;
    next_step = 1;
    factorial_input = 5;
    LOG("aurora: main start");
    if (create_event(&request, 0) != 0 || create_event(&reply, 0) != 0) fail();
    if (wait_one(reply, 1000) != TIMEOUT_RESULT) fail();
    /* 0x2F outranks main (0x30): the worker runs until it blocks on request. */
    if (create_thread(&thread, 0x2F, worker, WORKER_ARGUMENT, worker_stack + 256) != 0) fail();
    STEP(2, "aurora: main created worker");
    const u64 before = system_tick();
    sleep_ns(1000000);
    if (system_tick() - before < TICKS_PER_MS) fail();
    /* The worker preempts here and runs to ExitThread before main continues. */
    if (signal_event(request) != 0) fail();
    STEP(4, "aurora: main resumed");
    if (wait_one(reply, INFINITE) != 0 || wait_one(thread, INFINITE) != 0) fail();
    if (close_handle(thread) != 0 || close_handle(request) != 0 || close_handle(reply) != 0) fail();
    LOG("aurora: threads ok");
    exit_process();
}
