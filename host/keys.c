#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "catd.h"

#define KEYS_SOCK "/run/catkeys.sock"

static int on_retry(sd_event_source *s, uint64_t u, void *x);

static void retry(void) { sd_event_add_time_relative(ev, NULL, CLOCK_MONOTONIC, 5000000, 0, on_retry, NULL); }

static int on_keys(sd_event_source *s, int fd, uint32_t re, void *u) {
    uint16_t n;
    ssize_t r = recv(fd, &n, sizeof n, MSG_DONTWAIT);
    if (r == sizeof n) {
        st.keys += n;
        st_dirty(false);
        return 0;
    }
    if (r < 0 && errno == EAGAIN)
        return 0;
    say("keys: helper went away");
    sd_event_source_disable_unref(s);
    close(fd);
    st.have &= ~H_KEYS;
    retry();
    return 0;
}

static int try_connect(void) {
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    struct sockaddr_un a = {.sun_family = AF_UNIX, .sun_path = KEYS_SOCK};
    if (connect(fd, (void *)&a, sizeof a) < 0) {
        int e = errno;
        close(fd);
        return -e;
    }
    sd_event_add_io(ev, NULL, fd, EPOLLIN, on_keys, NULL);
    st.have |= H_KEYS;
    say("keys: connected");
    return 0;
}

static int on_retry(sd_event_source *s, uint64_t u, void *x) {
    if (try_connect() < 0)
        retry();
    return 0;
}

int keys_init(void) {
    int r = try_connect();
    if (r < 0) {
        retry();
        return r;
    }
    return 0;
}
