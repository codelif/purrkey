#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "purrkeyd.h"

// mediaremote needs an entitlement only apple binaries have, so the adapter rides inside /usr/bin/perl
#define LINE_MAX_ 65536

extern char **environ;

static pid_t child = -1;
static char *line;
static size_t line_n;
static bool dropping;
static char script[1024], framework[1024];

static void on_retry(lsrc_t *s, void *u);

static void set_playing(bool playing) {
    if (!(st.have & H_MUSIC) || playing != st.playing) {
        if (verbose)
            say("music: %s", playing ? "playing" : "stopped");
        st.playing = playing;
        st.have |= H_MUSIC;
        audio_capture(playing);
        st_dirty(false);
    }
}

// with --no-diff every line is the whole state, and a quote inside a json string is always escaped
static void handle(const char *l) { set_playing(strstr(l, "\"playing\":true") != NULL); }

static void on_out(lsrc_t *s, int fd, int re, void *u) {
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof buf);
    if (n <= 0) {
        if (n < 0 && errno == EAGAIN)
            return;
        loop_free(s);
        close(fd);
        int status;
        waitpid(child, &status, 0);
        child = -1;
        say("music: adapter exited, retrying");
        set_playing(false);
        loop_once(5000000, on_retry, NULL);
        return;
    }
    for (ssize_t i = 0; i < n; i++) {
        if (buf[i] != '\n') {
            if (line_n < LINE_MAX_ - 1)
                line[line_n++] = buf[i];
            else
                dropping = true;
            continue;
        }
        line[line_n] = 0;
        if (!dropping)
            handle(line);
        line_n = 0;
        dropping = false;
    }
}

static int spawn(void) {
    int p[2];
    if (pipe(p) < 0)
        return -errno;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, p[1], 1);
    posix_spawn_file_actions_addclose(&fa, p[0]);
    posix_spawn_file_actions_addclose(&fa, p[1]);
    char *argv[] = {"/usr/bin/perl", script, framework, "stream", "--no-diff", "--no-artwork", "--debounce=50", NULL};
    int r = posix_spawn(&child, argv[0], &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(p[1]);
    if (r) {
        close(p[0]);
        child = -1;
        return -r;
    }
    fcntl(p[0], F_SETFL, fcntl(p[0], F_GETFL) | O_NONBLOCK);
    fcntl(p[0], F_SETFD, FD_CLOEXEC);
    line_n = 0;
    dropping = false;
    loop_io(p[0], L_IN, on_out, NULL);
    return 0;
}

static void on_retry(lsrc_t *s, void *u) {
    if (spawn() < 0)
        loop_once(5000000, on_retry, NULL);
}

static void reap(void) {
    if (child > 0)
        kill(child, SIGTERM);
}

static bool bundle_path(char *out, size_t n, CFStringRef sub) {
    CFURLRef u = CFBundleCopyBundleURL(CFBundleGetMainBundle());
    if (!u)
        return false;
    CFURLRef full = CFURLCreateCopyAppendingPathComponent(NULL, u, sub, false);
    bool ok = full && CFURLGetFileSystemRepresentation(full, true, (UInt8 *)out, n);
    if (full)
        CFRelease(full);
    CFRelease(u);
    return ok && access(out, F_OK) == 0;
}

int music_init(void) {
    if (!bundle_path(script, sizeof script, CFSTR("Contents/Resources/mediaremote-adapter.pl")) ||
        !bundle_path(framework, sizeof framework, CFSTR("Contents/Frameworks/MediaRemoteAdapter.framework")))
        return -ENOENT;
    if (!(line = malloc(LINE_MAX_)))
        return -ENOMEM;
    atexit(reap);
    st.have |= H_MUSIC;
    int r = spawn();
    if (r < 0)
        loop_once(5000000, on_retry, NULL);
    return r;
}
