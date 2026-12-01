#pragma once
#include <modtopia/modtopia.h>
#include <stdbool.h>
void triage_init(const MtHost *,MtMod *);
void triage_frame(uint64_t,bool);
void triage_zoom(const char *,const float *,const float *,const float *,const float *,float);
void triage_expand(bool);
int triage_hook(MtHookCtx *,void *);
void triage_view(bool,bool,bool,unsigned);
bool triage_enabled(void);
