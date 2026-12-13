// Scratch tool: hold an amdgpu stable pstate (MIN_SCLK) for N seconds on a render node.
#include <amdgpu.h>
#include <amdgpu_drm.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
int main(int argc, char **argv) {
    const char *node = argc > 1 ? argv[1] : "/dev/dri/renderD129";
    int secs = argc > 2 ? atoi(argv[2]) : 30;
    int fd = open(node, O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("open"); return 1; }
    uint32_t maj, min; amdgpu_device_handle dev;
    if (amdgpu_device_initialize(fd, &maj, &min, &dev)) { fprintf(stderr, "dev init failed\n"); return 1; }
    amdgpu_context_handle ctx;
    if (amdgpu_cs_ctx_create(dev, &ctx)) { fprintf(stderr, "ctx create failed\n"); return 1; }
    uint32_t cur = 0;
    int r = amdgpu_cs_ctx_stable_pstate(ctx, AMDGPU_CTX_OP_SET_STABLE_PSTATE, AMDGPU_CTX_STABLE_PSTATE_MIN_SCLK, &cur);
    printf("set MIN_SCLK rc=%d; holding %d s\n", r, secs); fflush(stdout);
    sleep((unsigned)secs);
    amdgpu_cs_ctx_free(ctx); amdgpu_device_deinitialize(dev); close(fd);
    printf("released\n");
    return 0;
}
