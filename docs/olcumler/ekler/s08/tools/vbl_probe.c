// Scratch tool: blocking relative-1 vblank waits on a CRTC index, print elapsed + seq.
#include <xf86drm.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
static long long now_us(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec*1000000LL+t.tv_nsec/1000;}
int main(int argc,char**argv){
  int idx=argc>2?atoi(argv[2]):1, n=argc>3?atoi(argv[3]):40, gap=argc>4?atoi(argv[4]):100;
  int fd=open(argc>1?argv[1]:"/dev/dri/card2",O_RDWR|O_CLOEXEC); if(fd<0){perror("open");return 1;}
  long long t0=now_us();
  for(int i=0;i<n;i++){
    drmVBlank v={0}; v.request.type=DRM_VBLANK_RELATIVE|((idx<<DRM_VBLANK_HIGH_CRTC_SHIFT)&DRM_VBLANK_HIGH_CRTC_MASK); v.request.sequence=1;
    long long a=now_us(); int r=drmWaitVBlank(fd,&v); long long b=now_us();
    printf("%6lld ms rc=%d seq=%u wait_us=%lld\n",(a-t0)/1000,r,r==0?v.reply.sequence:0,b-a); fflush(stdout);
    usleep(gap*1000);
  }
  return 0;
}
