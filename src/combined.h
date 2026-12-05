/* SPDX-License-Identifier: MIT */
#ifndef MINIMAP_COMBINED_H
#define MINIMAP_COMBINED_H
#include <modtopia/modtopia.h>
#include <stdbool.h>
int combined_init(const MtHost *,MtMod *,uint64_t);
void combined_frame(uint64_t);
void combined_dump(const char *);
void combined_canvas(MtHookCtx *,unsigned,uint64_t,uint64_t,uint64_t);
void combined_work(bool,uint64_t,uint64_t);
void combined_consume(MtHookCtx *);
void combined_admit(uint64_t,uint64_t,uint64_t,bool);
void combined_reset(MtHookCtx *,bool,bool);
void combined_bind(MtHookCtx *,bool);
void combined_command(MtHookCtx *,unsigned);
void combined_widget(MtHookCtx *,unsigned);
#endif
