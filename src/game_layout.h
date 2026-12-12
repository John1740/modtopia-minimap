/* SPDX-License-Identifier: MIT */
/* Everything the mod reads from the game's main module that differs between game versions:
   global variables, vtables, code addresses, strings and struct field offsets, as offsets
   from main's base. check_start picks one table from the game version and build ID;
   until then the 2.0.1 table is selected, which the unit tests rely on. */
#ifndef MINIMAP_GAME_LAYOUT_H
#define MINIMAP_GAME_LAYOUT_H

#include <stdint.h>

enum { LAYOUT_NVN_PROCS = 20, LAYOUT_SNAPSHOT_NAMES = 8, LAYOUT_MAP_RETURNS = 4 };

typedef struct GameLayout {
    const char *version;
    const char *build_id;          /* main's 20-byte build ID, hex */
    uint32_t text_end;             /* end of main's code */

    /* Global pointer variables. */
    uint32_t game, ui, table, input, display, players, saved, object_pool,
             world, params, nc_callback, texture_manager, alloc_tag, title_got;

    /* Vtables. */
    uint32_t vt_canvas_owner, vt_guide, vt_combined_view, vt_combined_packet, vt_combined_receiver;

    /* Code: functions the mod calls, and return addresses or call sites it compares with. */
    uint32_t guest_alloc, guest_alloc_call, texture_create;
    uint32_t canvas_remove_label, canvas_remove_dispatch, canvas_player, canvas_open;
    uint32_t combined_view_load, combined_staging, combined_writer, combined_submit;
    uint32_t levels_return_a, levels_return_b, levels_saved_return, trace_helper_b;
    uint32_t lifetime_consume_caller;
    uint32_t nc_constructed_return, nc_consume_return;
    uint32_t overlay_caller, overlay_scale, overlay_want, overlay_unwant,
             title_open, title_fill, title_apply, pane_visible, game_object_fn, player_getter;
    uint32_t map_returns[LAYOUT_MAP_RETURNS];
    uint32_t map_call_begin, map_call_end, map_mask_caller, map_cone_caller, map_full_caller;
    uint32_t map_records_fn;
    uint32_t guide_fill, guide_layout, part_fill, part_measure, part_pair_fill, part_pair_measure,
             part_replace, part_lookup, part_icon, part_text, part_position, part_show, widget_dismiss;

    /* Strings and NVN procedure GOT slots {got, slot}. */
    uint32_t str_minimap_texture, str_queue_finish, snapshot_names[LAYOUT_SNAPSHOT_NAMES];
    struct { uint32_t got, slot; } nvn[LAYOUT_NVN_PROCS];

    /* Struct field offsets. */
    uint32_t game_stage, game_permissions, game_object, game_object_slot;
    uint32_t game_mode;            /* compared between scenes; 0: not read on this version */
    uint32_t ui_renderer, map_record, saved_map_records;
    uint32_t players_local, players_vector, players_capacity, players_count;
    uint32_t table_count, guide_table, guide_rows, guide_table_count, input_actions, ui_texture_selector;
    uint32_t guide_row_action;     /* offset of the u16 action id in a key-guide row */
    uint32_t minimap_widget_type;
} GameLayout;

extern const GameLayout *game_layout;
#define G game_layout

/* The table for this game version and build ID (hex, with or without zero padding), or NULL. */
const GameLayout *game_layout_find(const char *version, const char *build_id);
void game_layout_use(const GameLayout *layout);

#endif
