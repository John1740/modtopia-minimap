#pragma once
#include <modtopia/modtopia.h>
#include <stdbool.h>
void trace_init(const MtHost *,MtMod *,uint64_t);
void trace_frame(uint64_t);
int trace_hook(MtHookCtx *,void *);
void trace_queue(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
void trace_dump(const char *);
