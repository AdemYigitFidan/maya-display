// Spike tool: emulate maya-hostd's resolve() polling: drmModeGetResources + drmModeGetConnector
// (probing variant) on every connector every <ms> for <secs>.
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
int main(int argc, char **argv) {
    int ms = argc > 2 ? atoi(argv[2]) : 50, secs = argc > 3 ? atoi(argv[3]) : 10;
    int fd = open(argc > 1 ? argv[1] : "/dev/dri/card2", O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("open"); return 1; }
    int n = secs * 1000 / ms;
    for (int i = 0; i < n; i++) {
        drmModeRes *r = drmModeGetResources(fd);
        if (r) {
            for (int c = 0; c < r->count_connectors; c++) {
                drmModeConnector *k = drmModeGetConnector(fd, r->connectors[c]);
                if (k) drmModeFreeConnector(k);
            }
            drmModeFreeResources(r);
        }
        usleep((useconds_t)ms * 1000);
    }
    return 0;
}
