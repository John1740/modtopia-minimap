/* SPDX-License-Identifier: MIT */
#include "support.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
static const MtHost *host;static MtMod *self;
static atomic_uint_fast64_t seen,pending;
static struct {uint64_t total,a,b;} first[SUPPORT_REASONS];
static bool notification_waiting,notified;
static uint64_t last_notification;
static const char *const reasons[SUPPORT_REASONS]={
    "game-memory-write-failed","region-title-update-failed","terrain-binding-failed",
    "position-update-failed","scale-update-failed","marker-update-failed",
    "availability-query-failed","composition-update-failed","draw-order-update-failed",
    "zoom-update-failed","canvas-lifecycle-observation-lost","canvas-open-unconfirmed",
    "canvas-native-cleanup-still-pending","diagnostic-map-view-budget-exceeded",
    "diagnostic-view-class-untracked","pokemon-layer-write-refused",
    "diagnostic-map-submission-route-untracked","diagnostic-map-source-identity-unmatched"
};
void support_init(const MtHost *h,MtMod *m){host=h;self=m;memset(first,0,sizeof first);atomic_store(&seen,0);atomic_store(&pending,0);notification_waiting=notified=false;last_notification=0;}
void support_observe(unsigned reason,uint64_t total,uint64_t a,uint64_t b){
    if(reason>=SUPPORT_REASONS||!total)return;uint64_t bit=UINT64_C(1)<<reason;
    if(!(atomic_fetch_or_explicit(&seen,bit,memory_order_relaxed)&bit)){
        first[reason].total=total;first[reason].a=a;first[reason].b=b;
        atomic_fetch_or_explicit(&pending,bit,memory_order_release);
    }
}
bool support_frame(uint64_t frame){
    uint64_t mask=atomic_exchange_explicit(&pending,0,memory_order_acq_rel);
    if(!host)return false;
    if(mask){notification_waiting=true;
        for(unsigned i=0;i<SUPPORT_REASONS;++i)if(mask&(UINT64_C(1)<<i)){
            char line[480];snprintf(line,sizeof line,"MinimapSupport incident reason=%s frame=%llu cumulative_total=%llu context_a=%llx context_b=%llx; please-send-current-game-log-before-restarting; classification=unexpected-observation-not-confirmed-crash-cause",
                reasons[i],(unsigned long long)frame,(unsigned long long)first[i].total,(unsigned long long)first[i].a,(unsigned long long)first[i].b);
            host->log(self,MT_LOG_WARN,line);
        }
    }
    if(notification_waiting&&(!notified||frame-last_notification>=600)){
        notification_waiting=false;notified=true;last_notification=frame;
        if(MT_HOST_HAS(host,notify)&&host->notify)
            host->notify(self,"Minimap recorded an unexpected issue. Please send John the current game log before restarting.",12.0);
    }
    return mask!=0;
}
