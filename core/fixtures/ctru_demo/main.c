/*
 * Aurora3DS guest fixture: a real .3dsx linked with unmodified libctru.
 *
 * libctru's crt0, heaps, TLS, locks and threads run as shipped. The scoped
 * __appInit/__appExit call libctru's SRV, APT and HID lifecycle APIs. The
 * fixture polls buttons and touch once, then opens and reads a synthetic
 * read-only RomFS file through libctru FSUSER and FSFILE calls.
 *
 * Built by .github/workflows/fixtures.yml. Any unexpected result ends in
 * svcBreak; success ends in a normal exit from main.
 */
#include <3ds.h>
#include <3ds/services/apt.h>
#include <3ds/srv.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROUNDS 4

static Result srv_init_result;
static Result apt_init_result;
static Result hid_init_result;
static Result fs_init_result;

/* This fixture polls HID directly and does not need IRRST/New 3DS support. */
bool hidShouldUseIrrst(void) { return false; }

void __appInit(void) {
    srv_init_result = srvInit();
    apt_init_result = R_SUCCEEDED(srv_init_result) ? aptInit() : srv_init_result;
    hid_init_result = R_SUCCEEDED(apt_init_result) ? hidInit() : apt_init_result;
    fs_init_result = R_SUCCEEDED(hid_init_result) ? fsInit() : hid_init_result;
}

void __appExit(void) {
    if (R_SUCCEEDED(fs_init_result)) fsExit();
    if (R_SUCCEEDED(hid_init_result)) hidExit();
    if (R_SUCCEEDED(apt_init_result)) aptExit();
    if (R_SUCCEEDED(srv_init_result)) srvExit();
}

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
    require(R_SUCCEEDED(srv_init_result));
    say("ctru: srv init ok");
    require(R_SUCCEEDED(apt_init_result) && aptIsActive());
    say("ctru: apt init ok");
    require(R_SUCCEEDED(hid_init_result));
    say("ctru: hid init ok");
    hidScanInput();
    require(hidKeysHeld() == 0);
    touchPosition touch = {1, 1};
    circlePosition circle = {1, 1};
    hidTouchRead(&touch);
    hidCircleRead(&circle);
    require(touch.px == 0 && touch.py == 0);
    require(circle.dx == 0 && circle.dy == 0);
    say("ctru: hid scan ok");
    require(R_SUCCEEDED(fs_init_result));
    say("ctru: fs init ok");
    FS_Archive archive = 0;
    require(R_SUCCEEDED(FSUSER_OpenArchive(
        &archive, ARCHIVE_ROMFS, fsMakePath(PATH_EMPTY, NULL))));
    Handle file = 0;
    require(R_SUCCEEDED(FSUSER_OpenFile(
        &file, archive, fsMakePath(PATH_ASCII, "/payload.txt"),
        FS_OPEN_READ, 0)));
    u64 file_size = 0;
    require(R_SUCCEEDED(FSFILE_GetSize(file, &file_size)) && file_size == 6);
    char payload[6] = {0};
    u32 bytes_read = 0;
    require(R_SUCCEEDED(FSFILE_Read(file, &bytes_read, 1, payload, 5)) &&
            bytes_read == 5 && memcmp(payload, "urora", 5) == 0);
    require(R_SUCCEEDED(FSFILE_Close(file)));
    require(R_SUCCEEDED(FSUSER_CloseArchive(archive)));
    say("ctru: fs read ok");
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
