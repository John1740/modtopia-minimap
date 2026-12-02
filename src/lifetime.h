#pragma once
#include <modtopia/modtopia.h>
#include <stdint.h>
void lifetime_init(const MtHost *,MtMod *,uint64_t);
void lifetime_frame(uint64_t);
void lifetime_queue(uint64_t,uint64_t,uint64_t);
void lifetime_consume(MtHookCtx *);
void lifetime_lookup(MtHookCtx *);
void lifetime_dump(const char *);
int lifetime_hook(MtHookCtx *,void *);
