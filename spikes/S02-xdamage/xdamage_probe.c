// S02 spike: does X Damage on the root window distinguish DP-5 changes from eDP changes?
// usage: xdamage_probe <seconds> <x> <y> <w> <h>   (rect = virtual output region in root coords)
#define _POSIX_C_SOURCE 200809L
#include <X11/Xlib.h>
#include <X11/extensions/Xdamage.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <poll.h>
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec/1e9;}
int main(int argc,char**argv){
  if(argc<6){fprintf(stderr,"usage: %s secs x y w h\n",argv[0]);return 1;}
  double secs=atof(argv[1]); int rx=atoi(argv[2]),ry=atoi(argv[3]),rw=atoi(argv[4]),rh=atoi(argv[5]);
  Display*d=XOpenDisplay(NULL); if(!d){fprintf(stderr,"no display\n");return 1;}
  int ev,er; if(!XDamageQueryExtension(d,&ev,&er)){fprintf(stderr,"no damage ext\n");return 1;}
  Window root=DefaultRootWindow(d);
  Damage dmg=XDamageCreate(d,root,XDamageReportRawRectangles);
  long n_all=0,n_hit=0; double area_hit=0,area_all=0; long full=0;
  double t0=now(); int fd=ConnectionNumber(d);
  while(now()-t0<secs){
    while(XPending(d)){
      XEvent e; XNextEvent(d,&e);
      if(e.type==ev+XDamageNotify){
        XDamageNotifyEvent*de=(XDamageNotifyEvent*)&e;
        int x=de->area.x,y=de->area.y,w=de->area.width,h=de->area.height;
        n_all++; area_all+=(double)w*h;
        int ix0=x>rx?x:rx, iy0=y>ry?y:ry, ix1=(x+w)<(rx+rw)?(x+w):(rx+rw), iy1=(y+h)<(ry+rh)?(y+h):(ry+rh);
        if(ix1>ix0&&iy1>iy0){n_hit++; area_hit+=(double)(ix1-ix0)*(iy1-iy0);}
        if(w>=rx+rw && h>=rh) full++;
      }
    }
    struct pollfd p={fd,POLLIN,0}; poll(&p,1,20);
  }
  printf("damage events=%ld hit_virtual_rect=%ld full_screen_rects=%ld area_all_MP=%.1f area_hit_MP=%.1f\n",
         n_all,n_hit,full,area_all/1e6,area_hit/1e6);
  return 0;
}
