#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <unistd.h>

#define APPIMAGE "/opt/osu-lazer/osu.AppImage"

// yama drops the grant on fork, so exec the appimage directly instead of the package's sh wrapper
int main(int argc, char **argv) {
    if (prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0) < 0)
        perror("purrkey-osu: prctl");
    setenv("APPIMAGELAUNCHER_DISABLE", "1", 1);
    setenv("OSU_EXTERNAL_UPDATE_PROVIDER", "1", 1);
    setenv("OSU_EXTERNAL_UPDATE_STREAM", "lazer", 1);
    if (access(APPIMAGE, X_OK)) {
        fprintf(stderr, "purrkey-osu: %s missing, falling back to /usr/bin/osu-lazer (tosu won't see osu)\n", APPIMAGE);
        argv[0] = "/usr/bin/osu-lazer";
    } else {
        argv[0] = APPIMAGE;
    }
    execv(argv[0], argv);
    fprintf(stderr, "purrkey-osu: %s: %s\n", argv[0], strerror(errno));
    return 127;
}
