/*
 * Aurora3DS guest fixture: a real .3dsx linked with unmodified libctru.
 *
 * libctru's crt0, heaps, TLS, locks and threads run as shipped. Only the weak
 * __appInit/__appExit are replaced, because they start system services over
 * IPC, which Aurora3DS does not implement yet.
 *
 * Built by .github/workflows/fixtures.yml. Any unexpected result ends in
 * svcBreak; success ends in a normal exit from main.
 */
#include <3ds.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROUNDS 4

void __appInit(void) {}
void __appExit(void) {}

static LightLock lock;
static LightEvent ready;
static CondVar never;
static int shared_total;
static __thread int thread_value = 7;

static void say(const char *text) { svcOutputDebugString(text, strlen(text)); }
static void require(bool condition) {
    if (!condition) svcBreak(USERBREAK_ASSERT);
}

/* Sleeping inside the lock forces the other thread to wait in the arbiter. */
static void add_rounds(int amount) {
    for (int i = 0; i < ROUNDS; ++i) {
        LightLock_Lock(&lock);
        const int before = shared_total;
        svcSleepThread(100000);
        shared_total = before + amount;
        LightLock_Unlock(&lock);
    }
}

static void worker(void *argument) {
    require(thread_value == 7);
    thread_value = (int)argument;
    say("ctru: worker start");
    LightEvent_Signal(&ready);
    add_rounds(10);
    require(thread_value == (int)argument);
    threadExit(42);
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    char text[96];
    say("ctru: main start");

    char *block = malloc(100000);
    require(block != NULL);
    memset(block, 0x5A, 100000);
    require(block[0] == 0x5A && block[99999] == 0x5A);
    free(block);

    volatile float two = 2.0f;
    volatile double third = 1.0 / 3.0;
    snprintf(text, sizeof(text), "ctru: sqrt(2)=%.4f 1/3=%.6f %s", sqrtf(two), third, "ok");
    say(text);

    LightLock_Init(&lock);
    LightEvent_Init(&ready, RESET_ONESHOT);
    CondVar_Init(&never);

    s32 priority = 0;
    require(R_SUCCEEDED(svcGetThreadPriority(&priority, CUR_THREAD_HANDLE)));
    Thread thread = threadCreate(worker, (void *)99, 8 * 1024, priority - 1, -2, false);
    require(thread != NULL);
    LightEvent_Wait(&ready);
    say("ctru: main saw worker");
    add_rounds(1);
    require(R_SUCCEEDED(threadJoin(thread, U64_MAX)));
    require(threadGetExitCode(thread) == 42);
    threadFree(thread);
    require(thread_value == 7);
    snprintf(text, sizeof(text), "ctru: total=%d", shared_total);
    say(text);

    LightLock_Lock(&lock);
    require(CondVar_WaitTimeout(&never, &lock, 1000000) != 0);
    LightLock_Unlock(&lock);

    say("ctru: all ok");
    return 0;
}
