/* Optional beta troubleshooting. Bounded samples; no guest writes, extra guest calls or files. */
#include "triage.h"
#include "trace.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

typedef struct { uint64_t frame,pointer,head,extra,inner,metadata; unsigned ok; uint16_t flags; } Event;
typedef struct {
    bool zoom_enabled,zoom_valid,active;unsigned phase;
    char reason[40];float player[3],origin[2],extent[2],texture[2],zoom;
    uint64_t zoom_calls,expanded,expand_fail,resources,ui,bad_ui;
    Event events[2][8];unsigned next[2];
} Snapshot;
static const MtHost *host;static MtMod *self;
static atomic_bool enabled;
static atomic_flag guard=ATOMIC_FLAG_INIT;
static atomic_uint_fast64_t frame_now,skipped,warning_frame;
static Snapshot state;
static uint64_t last_report;
static bool read_at(uint64_t a,void *v,size_t n) {
    return a && a<=UINT64_MAX-n && host->mem_read(a,v,n)==MT_OK;
}
static bool lock(void) {
    if (!atomic_flag_test_and_set_explicit(&guard,memory_order_acquire)) return true;
    atomic_fetch_add_explicit(&skipped,1,memory_order_relaxed);return false;
}
static void unlock(void) { atomic_flag_clear_explicit(&guard,memory_order_release); }
void triage_init(const MtHost *h,MtMod *mod) {
    host=h;self=mod;memset(&state,0,sizeof state);last_report=0;
    atomic_store(&enabled,false);atomic_store(&frame_now,0);atomic_store(&skipped,0);atomic_store(&warning_frame,UINT64_MAX);
    atomic_flag_clear(&guard);
}
void triage_zoom(const char *reason,const float *player,const float *origin,const float *extent,const float *texture,float zoom) {
    if (!atomic_load_explicit(&enabled,memory_order_relaxed)||!lock()) return;
    snprintf(state.reason,sizeof state.reason,"%s",reason);++state.zoom_calls;
    if (player) {memcpy(state.player,player,12);memcpy(state.origin,origin,8);memcpy(state.extent,extent,8);memcpy(state.texture,texture,8);state.zoom=zoom;}
    unlock();
}
bool triage_enabled(void) { return atomic_load_explicit(&enabled,memory_order_relaxed); }
void triage_view(bool zoom_enabled,bool zoom_valid,bool active,unsigned phase) {
    if(!atomic_load_explicit(&enabled,memory_order_relaxed)||!lock())return;
    state.zoom_enabled=zoom_enabled;state.zoom_valid=zoom_valid;state.active=active;state.phase=phase;unlock();
}
void triage_expand(bool ok) {
    if (!atomic_load_explicit(&enabled,memory_order_relaxed)||!lock()) return;
    if (ok) ++state.expanded;else ++state.expand_fail;unlock();
}
int triage_hook(MtHookCtx *ctx,void *user) {
    if (!atomic_load_explicit(&enabled,memory_order_relaxed)) return MT_CONTINUE;
    unsigned kind=(unsigned)(uintptr_t)user;if(kind>1) return MT_CONTINUE;
    trace_hook(ctx,user);
    Event e={.frame=atomic_load_explicit(&frame_now,memory_order_relaxed)};
    e.pointer=host->reg_get(ctx,kind?24:0);
    e.extra=host->reg_get(ctx,kind?27:20);
    uint64_t head=0;
    e.ok=read_at(e.pointer,&head,8);e.head=head;
    if (kind) {if(!read_at(e.pointer+0x40,&e.metadata,8)) e.ok=0;read_at(e.pointer+8,&e.inner,8);read_at(e.pointer+0x36,&e.flags,2);}
    if (!lock()) return MT_CONTINUE;
    if(kind){++state.ui;if(!e.ok)++state.bad_ui;}else ++state.resources;
    state.events[kind][state.next[kind]++%8]=e;unlock();
    /* At most one suspicious-pointer warning per120frames. Report before
       native code resumes; this is evidence, not a crash guard or a fix. */
    if(kind&&!e.ok) {
        uint64_t previous=atomic_load_explicit(&warning_frame,memory_order_relaxed);
        if((previous==UINT64_MAX||e.frame-previous>=120) &&
           atomic_compare_exchange_strong(&warning_frame,&previous,e.frame)) {
            char line[256];snprintf(line,sizeof line,"MinimapTrace suspicious-ui-texture frame=%llu pointer=%llx head=%llx batch_index=%llu",
                (unsigned long long)e.frame,(unsigned long long)e.pointer,(unsigned long long)e.head,(unsigned long long)e.extra);
            host->log(self,MT_LOG_WARN,line);
        }
    }
    return MT_CONTINUE;
}
void triage_frame(uint64_t frame,bool force) {
    atomic_store_explicit(&frame_now,frame,memory_order_relaxed);
    bool active=host->config_bool(self,"extended_log")!=0;
    bool changed=atomic_exchange_explicit(&enabled,active,memory_order_relaxed)!=active;
    if(!force && (!active || (!changed && frame-last_report<120)))return;
    if(!lock())return;
    Snapshot s=state;unlock();last_report=frame;
    char line[1000];
    snprintf(line,sizeof line,"MinimapTrace v=0.3.0 frame=%llu logging=%d map=%d pokemon=%d scale=%.3f configured_view_distance=%.6f zoom_enabled=%d zoom_valid=%d active=%d phase=%u corner=%s visibility_key=%s zoom_key=%s status_key=%s counters(zoom/expanded/expand_fail/resource/ui/bad_ui/skipped)=%llu/%llu/%llu/%llu/%llu/%llu/%llu reason=%s effective_zoom=%.6f player=(%.3f,%.3f,%.3f) origin=(%.3f,%.3f) extent=(%.3f,%.3f) texture=(%.3f,%.3f)",
      (unsigned long long)frame,active,host->config_bool(self,"map_enabled"),host->config_bool(self,"pokemon_markers"),host->config_number(self,"map_scale"),host->config_number(self,"map_view_distance"),s.zoom_enabled,s.zoom_valid,s.active,s.phase,host->config_string(self,"map_corner"),host->config_string(self,"toggle_key"),host->config_string(self,"zoom_key"),host->config_string(self,"status_key"),
      (unsigned long long)s.zoom_calls,(unsigned long long)s.expanded,(unsigned long long)s.expand_fail,(unsigned long long)s.resources,(unsigned long long)s.ui,(unsigned long long)s.bad_ui,(unsigned long long)atomic_load(&skipped),s.reason,s.zoom,s.player[0],s.player[1],s.player[2],s.origin[0],s.origin[1],s.extent[0],s.extent[1],s.texture[0],s.texture[1]);
    host->log(self,MT_LOG_INFO,line);
    for(unsigned k=0;k<2;++k)for(unsigned j=0;j<8;++j){
        if(j>=s.next[k])break;
        unsigned start=s.next[k]>8?s.next[k]%8:0;const Event *e=&s.events[k][(start+j)%8];
        snprintf(line,sizeof line,"MinimapTrace recent kind=%s frame=%llu pointer=%llx head=%llx readable=%u native_index=%llu inner=%llx metadata=%llx flags=%04x",k?"ui-texture":"pokemon-resource",(unsigned long long)e->frame,(unsigned long long)e->pointer,(unsigned long long)e->head,e->ok,(unsigned long long)e->extra,(unsigned long long)e->inner,(unsigned long long)e->metadata,e->flags);
        host->log(self,MT_LOG_INFO,line);
    }
}
