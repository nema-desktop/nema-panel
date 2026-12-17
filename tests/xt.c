/* xt Super_L+space : press the chord with raw XTEST key events (no keysym remapping tricks, like a physical keyboard) */
#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>
#include <X11/XF86keysym.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
int main(int c, char **v){ Display *d=XOpenDisplay(0); KeyCode k[8]; int n=0; char b[128]; strncpy(b,v[1],127); b[127]=0;
 for(char*t=strtok(b,"+");t&&n<8;t=strtok(0,"+")){KeySym s=XStringToKeysym(t); k[n]=XKeysymToKeycode(d,s); if(!k[n]){fprintf(stderr,"no key %s\n",t);return 1;} n++;}
 for(int i=0;i<n;i++){XTestFakeKeyEvent(d,k[i],True,0);XFlush(d);usleep(30000);}
 for(int i=n-1;i>=0;i--){XTestFakeKeyEvent(d,k[i],False,0);XFlush(d);usleep(30000);}
 XSync(d,False); return 0;}
