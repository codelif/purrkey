#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "purrkeyd.h"

#ifdef __APPLE__
#define KEYS_SOCK run_path("purrkey-keys.sock")
#else
#define KEYS_SOCK "/run/purrkey-keys.sock"
#endif

static uint8_t part[2];
static size_t part_n;

static void on_retry(lsrc_t *s, void *u);

static void retry(void) { loop_once(5000000, on_retry, NULL); }

// the helper writes 2 byte counts back to back, a read can split one
static void on_keys(lsrc_t *s, int fd, int re, void *u) {
    uint8_t b[64];
    ssize_t r = recv(fd, b, sizeof b, MSG_DONTWAIT);
    if (r > 0) {
        for (ssize_t i = 0; i < r; i++) {
            part[part_n++] = b[i];
            if (part_n == 2) {
                uint16_t n;
                memcpy(&n, part, 2);
                st.keys += n;
                part_n = 0;
            }
        }
        st_dirty(false);
        return;
    }
    if (r < 0 && errno == EAGAIN)
        return;
    say("keys: helper went away");
    loop_free(s);
    close(fd);
    st.have &= ~H_KEYS;
    retry();
}

static int try_connect(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -errno;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s", KEYS_SOCK);
    if (connect(fd, (void *)&a, sizeof a) < 0) {
        int e = errno;
        close(fd);
        return -e;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    part_n = 0;
    loop_io(fd, L_IN, on_keys, NULL);
    st.have |= H_KEYS;
    say("keys: connected");
    return 0;
}

static void on_retry(lsrc_t *s, void *u) {
    if (try_connect() < 0)
        retry();
}

int keys_init(void) {
    int r = try_connect();
    if (r < 0) {
        retry();
        return r;
    }
    return 0;
}
