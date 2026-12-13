// Spike tool: event-mode relative-1 vblank requests with a 100 ms watchdog.
// A request not delivered within 100 ms is abandoned (fd reopened) and re-armed.
// Prints every delivered vblank (t_ms since start) and every abandoned request.
#include <xf86drm.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
static long long t0;
static long long now_ms(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (t.tv_sec*1000000LL+t.tv_nsec/1000)/1000;}
static int got; static unsigned seq;
static void cb(int fd, unsigned s, unsigned sec, unsigned usec, void *d){(void)fd;(void)sec;(void)usec;(void)d;got=1;seq=s;}
int main(int argc,char**argv){
  const char*node=argc>1?argv[1]:"/dev/dri/card2"; int idx=argc>2?atoi(argv[2]):1; int secs=argc>3?atoi(argv[3]):40;
  t0=now_ms(); int fd=open(node,O_RDWR|O_CLOEXEC); if(fd<0){perror("open");return 1;}
  int armed=0; long long armed_at=0; int delivered=0, abandoned=0, einval=0;
  while(now_ms()-t0 < secs*1000LL){
    if(!armed){
      drmVBlank v={0}; v.request.type=DRM_VBLANK_RELATIVE|DRM_VBLANK_EVENT|((idx<<DRM_VBLANK_HIGH_CRTC_SHIFT)&DRM_VBLANK_HIGH_CRTC_MASK); v.request.sequence=1;
      if(drmWaitVBlank(fd,&v)!=0){ einval++; usleep(50000); continue; }
      armed=1; armed_at=now_ms();
    }
    struct pollfd p={fd,POLLIN,0}; int r=poll(&p,1,20);
    if(r>0){ drmEventContext c={0}; c.version=2; c.vblank_handler=cb; got=0; drmHandleEvent(fd,&c);
      if(got){ delivered++; printf("%lld ms vblank seq=%u after_arm=%lld\n", now_ms()-t0, seq, now_ms()-armed_at); armed=0; usleep(80000);} }
    else if(now_ms()-armed_at>100){ abandoned++; printf("%lld ms ABANDON (no event in 100 ms)\n", now_ms()-t0);
      close(fd); fd=open(node,O_RDWR|O_CLOEXEC); armed=0; }
    fflush(stdout);
  }
  printf("summary delivered=%d abandoned=%d arm_errors=%d\n",delivered,abandoned,einval);
  return 0;
}
