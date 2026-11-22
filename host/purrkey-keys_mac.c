#include <ApplicationServices/ApplicationServices.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "loop.h"

// only this binary holds input monitoring, purrkeyd just gets key counts, never keys
#define BATCH_US 50000
#define MAXCLI 4

static lsrc_t *flush;
static int cli[MAXCLI] = {-1, -1, -1, -1};
static uint16_t pending;
static CFMachPortRef tap;
static bool asked;

static void on_flush(lsrc_t *s, void *u) {
    for (int i = 0; i < MAXCLI; i++) {
        if (cli[i] < 0)
            continue;
        ssize_t r = send(cli[i], &pending, sizeof pending, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (r < 0 ? errno != EAGAIN : r != sizeof pending) {
            close(cli[i]);
            cli[i] = -1;
        }
    }
    pending = 0;
}

static CGEventRef on_key(CGEventTapProxy p, CGEventType t, CGEventRef e, void *u) {
    if (t == kCGEventTapDisabledByTimeout || t == kCGEventTapDisabledByUserInput) {
        CGEventTapEnable(tap, true);
        return e;
    }
    if (t == kCGEventKeyDown && !CGEventGetIntegerValueField(e, kCGKeyboardEventAutorepeat) && pending < 0xFFFF) {
        if (!pending++)
            loop_timer_set(flush, loop_now() + BATCH_US);
    }
    return e;
}

static void on_try(lsrc_t *s, void *u) {
    tap = CGEventTapCreate(kCGHIDEventTap, kCGHeadInsertEventTap, kCGEventTapOptionListenOnly,
                           CGEventMaskBit(kCGEventKeyDown), on_key, NULL);
    if (!tap) {
        // one prompt pointing at system settings, then keep checking until it's granted
        if (!asked) {
            fprintf(stderr, "purrkey-keys: needs input monitoring, asking\n");
            CGRequestListenEventAccess();
            asked = true;
        }
        loop_timer_set(s, loop_now() + 5000000);
        return;
    }
    CFRunLoopSourceRef src = CFMachPortCreateRunLoopSource(NULL, tap, 0);
    CFRunLoopAddSource(CFRunLoopGetMain(), src, kCFRunLoopCommonModes);
    CFRelease(src);
    fprintf(stderr, "purrkey-keys: listening\n");
}

static void on_accept(lsrc_t *s, int lf, int re, void *u) {
    int c = accept(lf, NULL, NULL);
    if (c < 0)
        return;
    fcntl(c, F_SETFL, fcntl(c, F_GETFL) | O_NONBLOCK);
    fcntl(c, F_SETFD, FD_CLOEXEC);
    for (int i = 0; i < MAXCLI; i++)
        if (cli[i] < 0) {
            cli[i] = c;
            return;
        }
    close(c);
}

static void on_signal(lsrc_t *s, void *u) { loop_exit(0); }

int main(void) {
    char dir[200];
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    if (!confstr(_CS_DARWIN_USER_TEMP_DIR, dir, sizeof dir))
        return fprintf(stderr, "purrkey-keys: no user temp dir\n"), 1;
    snprintf(a.sun_path, sizeof a.sun_path, "%spurrkey-keys.sock", dir);
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stderr, NULL, _IOLBF, 0);

    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0)
        return perror("purrkey-keys: socket"), 1;
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    fcntl(s, F_SETFD, FD_CLOEXEC);
    unlink(a.sun_path);
    mode_t old = umask(0077);
    int r = bind(s, (void *)&a, sizeof a);
    umask(old);
    if (r < 0 || listen(s, 4) < 0)
        return perror("purrkey-keys: bind"), 1;

    if (loop_init() < 0)
        return 1;
    loop_signal(SIGTERM, on_signal, NULL);
    loop_signal(SIGINT, on_signal, NULL);
    loop_io(s, L_IN, on_accept, NULL);
    flush = loop_timer(L_NEVER, on_flush, NULL);
    loop_timer(0, on_try, NULL);
    int rc = loop_run();
    unlink(a.sun_path);
    return rc;
}
