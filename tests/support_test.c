/* SPDX-License-Identifier: MIT */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../src/support.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static unsigned messages,logs;
static char last[500];
static void log_line(MtMod *m,int level,const char *s){(void)m;assert(level==MT_LOG_WARN);++logs;snprintf(last,sizeof last,"%s",s);}
static int notify(MtMod *m,const char *s,double seconds){(void)m;assert(strstr(s,"current game log")&&seconds>0);++messages;return MT_OK;}
int main(void){
    MtHost h={.size=sizeof h,.log=log_line,.notify=notify};support_init(&h,NULL);
    assert(!support_frame(0)&&!logs&&!messages);
    support_observe(SUPPORT_WRITE,0,1,2);assert(!support_frame(1));
    support_observe(SUPPORT_WRITE,1,1,2);support_observe(SUPPORT_WRITE,200,9,10);
    support_observe(SUPPORT_CANVAS_LOSS,1,3,4);
    assert(support_frame(2)&&logs==2&&messages==1&&strstr(last,"canvas-lifecycle-observation-lost"));
    support_observe(SUPPORT_WRITE,999,1,2);assert(!support_frame(3)&&logs==2&&messages==1);
    support_observe(SUPPORT_VIEW_LIMIT,1,4096,0);assert(support_frame(4)&&logs==3&&messages==1);
    assert(!support_frame(602)&&messages==2);assert(!support_frame(603)&&messages==2);
    support_observe(SUPPORT_REASONS,1,0,0);assert(!support_frame(604));
    h.notify=NULL;support_init(&h,NULL);support_observe(SUPPORT_ZOOM,1,0,0);
    assert(support_frame(0)&&logs==4&&messages==2&&strstr(last,"zoom-update-failed"));
    puts("Support: core warnings independent of extended logging, zero/duplicate suppression, coalescing, delayed notification, missing notification API and reason bounds: PASS");return 0;
}
