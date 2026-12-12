/* SPDX-License-Identifier: MIT */
/* 3.0.0 values were found offline by matching 2.0.1 code against the 3.0.0 binary
   (research notes: compat-3.0.0/addresses-3.0.0.txt and struct-offsets-3.0.0.txt). */
#include "game_layout.h"

#include <string.h>

static const GameLayout LAYOUT_2_0_1 = {
    .version = "2.0.1", .build_id = "76a489f3bd3642fa5e18bd83d32c98bacc5f7d0e", .text_end = 0x2749480,

    .game = 0x3561710, .ui = 0x3561780, .table = 0x35618f0, .input = 0x3561718, .display = 0x35618d0,
    .players = 0x3561928, .saved = 0x3561930, .object_pool = 0x3561680, .world = 0x34efc98,
    .params = 0x36ca678, .nc_callback = 0x36d6ef0, .texture_manager = 0x36d6f68,
    .alloc_tag = 0x34aa6a0, .title_got = 0x3483e98,

    .vt_canvas_owner = 0x3333078, .vt_guide = 0x3333740, .vt_combined_view = 0x3401ca8,
    .vt_combined_packet = 0x33fcb98, .vt_combined_receiver = 0x3434cb0,

    .guest_alloc = 0x2747930, .guest_alloc_call = 0x1121ee8, .texture_create = 0x1796810,
    .canvas_remove_label = 0x1039d5c, .canvas_remove_dispatch = 0xebe6fc,
    .canvas_player = 0xa6fd58, .canvas_open = 0xe75028,
    .combined_view_load = 0x1f65878, .combined_staging = 0x223792c,
    .combined_writer = 0x1f9ccc8, .combined_submit = 0x22377e0,
    .levels_return_a = 0xf65a78, .levels_return_b = 0x1045824, .levels_saved_return = 0xf665f4,
    .trace_helper_b = 0xf657b8, .lifetime_consume_caller = 0xebedd8,
    .nc_constructed_return = 0x1031d10, .nc_consume_return = 0x103c3ec,
    .overlay_caller = 0xa71370, .overlay_scale = 0xeaf4e0, .overlay_want = 0xa7e320,
    .overlay_unwant = 0xa7e660, .title_open = 0xabb16c, .title_fill = 0xa80440,
    .title_apply = 0xa80700, .pane_visible = 0xa7b720, .game_object_fn = 0x2df72c,
    .player_getter = 0x2e4084,
    .map_returns = {0xf63bd4, 0xf63bf0, 0xf63c0c, 0xf63c28},
    .map_call_begin = 0xf63580, .map_call_end = 0xf67014, .map_mask_caller = 0xf63f20,
    .map_cone_caller = 0xf6455c, .map_full_caller = 0xf663e8, .map_records_fn = 0x6005b0,
    .guide_fill = 0xec5de0, .guide_layout = 0xec54a0, .part_fill = 0xec6800,
    .part_measure = 0xec6640, .part_pair_fill = 0xec6ca0, .part_pair_measure = 0xec6f00,
    .part_replace = 0xa708b0, .part_lookup = 0xa6f92c, .part_icon = 0xa7dbcc,
    .part_text = 0xf35f20, .part_position = 0xa7a280, .part_show = 0xa70ad8,
    .widget_dismiss = 0xe74780,

    .str_minimap_texture = 0x278ee3f, .str_queue_finish = 0x27704ec,
    .snapshot_names = {0x27a5381, 0x27703bf, 0x279371d, 0x2778ba7, 0x27703d8, 0x27703f0, 0x27cbe2a, 0x27e9b0f},
    .nvn = {
        {0x34a6ab0, 0x36cc268}, {0x34a6aa8, 0x36cc260}, {0x34a6ab8, 0x36cc270}, {0x34a6ac0, 0x36cc278},
        {0x34a6ae8, 0x36cc2a0}, {0x34a6b08, 0x36cc2c0}, {0x34a6b18, 0x36cc2d0}, {0x34a67f0, 0x36cbfa8},
        {0x34a67e8, 0x36cbfa0}, {0x34a68a0, 0x36cc058}, {0x34a68b8, 0x36cc070}, {0x34a68c0, 0x36cc078},
        {0x34a63c0, 0x36ccaa0}, {0x34a63f0, 0x36ccad8}, {0x34a6400, 0x36ccb20}, {0x34a6408, 0x36ccb28},
        {0x34a6578, 0x36cce20}, {0x34a7498, 0x36ccf08}, {0x34a7548, 0x36ccff0}, {0x34a7568, 0x36cd010},
    },

    .game_stage = 0x18, .game_permissions = 0x8c, .game_object = 0x98, .game_object_slot = 0x238,
    .game_mode = 0x24,
    .ui_renderer = 0x1200, .map_record = 0x63bd0, .saved_map_records = 0x4a5428,
    .players_local = 0x30, .players_vector = 0x2b8, .players_capacity = 0x2c0, .players_count = 0x2c4,
    .table_count = 0x2b70, .guide_table = 0x1048, .guide_rows = 0x1050, .guide_table_count = 0x20a,
    .guide_row_action = 0, .input_actions = 0xcd8, .ui_texture_selector = 0x358, .minimap_widget_type = 118,
};

static const GameLayout LAYOUT_3_0_0 = {
    .version = "3.0.0", .build_id = "24b7f2793553d9d274609fdd0db4b90f032c50db", .text_end = 0x288f600,

    .game = 0x36e3c50, .ui = 0x36e3ca8, .table = 0x36e3e38, .input = 0x36e3c58, .display = 0x36e3e18,
    .players = 0x36e3e70, .saved = 0x36e3e78, .object_pool = 0x36e3bc0, .world = 0x3671fd8,
    .params = 0x3852568, .nc_callback = 0x385fc30, .texture_manager = 0x385fca8,
    .alloc_tag = 0x36223a0, .title_got = 0x35fa8b8,

    .vt_canvas_owner = 0x34a9080, .vt_guide = 0x34a9748, .vt_combined_view = 0x35785d0,
    .vt_combined_packet = 0x35734c0, .vt_combined_receiver = 0x35ab5d8,

    .guest_alloc = 0x288dab0, .guest_alloc_call = 0x1267d68, .texture_create = 0x18dcab0,
    .canvas_remove_label = 0x115921c, .canvas_remove_dispatch = 0xfb9bdc,
    .canvas_player = 0xb52398, .canvas_open = 0xf69a68,
    .combined_view_load = 0x20abb18, .combined_staging = 0x237daac,
    .combined_writer = 0x20e2f68, .combined_submit = 0x237d960,
    .levels_return_a = 0x1078d78, .levels_return_b = 0x1164bc4, .levels_saved_return = 0x10798f4,
    .trace_helper_b = 0x1078ab8, .lifetime_consume_caller = 0xfba2b8,
    .nc_constructed_return = 0x1150e50, .nc_consume_return = 0x115b8ec,
    .overlay_caller = 0xb539b0, .overlay_scale = 0xfa6060, .overlay_want = 0xb612a0,
    .overlay_unwant = 0xb615e0, .title_open = 0xba0e6c, .title_fill = 0xb633c0,
    .title_apply = 0xb63680, .pane_visible = 0xb5e660, .game_object_fn = 0x30c890,
    .player_getter = 0x3129c8,
    .map_returns = {0x1076ed4, 0x1076ef0, 0x1076f0c, 0x1076f28},
    .map_call_begin = 0x1076880, .map_call_end = 0x107a314, .map_mask_caller = 0x1077220,
    .map_cone_caller = 0x107785c, .map_full_caller = 0x10796e8, .map_records_fn = 0x672250,
    .guide_fill = 0xfc11c0, .guide_layout = 0xfc0880, .part_fill = 0xfc1be0,
    .part_measure = 0xfc1a20, .part_pair_fill = 0xfc2080, .part_pair_measure = 0xfc22e0,
    .part_replace = 0xb52ef0, .part_lookup = 0xb51f6c, .part_icon = 0xb60b54,
    .part_text = 0x10349c0, .part_position = 0xb5d1c0, .part_show = 0xb53118,
    .widget_dismiss = 0xf691c0,

    .str_minimap_texture = 0x28d53cd, .str_queue_finish = 0x28b6884,
    .snapshot_names = {0x28eba9b, 0x28b6757, 0x28d9cf9, 0x28bef8a, 0x28b6770, 0x28b6788, 0x2912861, 0x293075b},
    .nvn = {
        {0x361e7b0, 0x3854fd8}, {0x361e7a8, 0x3854fd0}, {0x361e7b8, 0x3854fe0}, {0x361e7c0, 0x3854fe8},
        {0x361e7e8, 0x3855010}, {0x361e808, 0x3855030}, {0x361e818, 0x3855040}, {0x361e4f0, 0x3854d18},
        {0x361e4e8, 0x3854d10}, {0x361e5a0, 0x3854dc8}, {0x361e5b8, 0x3854de0}, {0x361e5c0, 0x3854de8},
        {0x361e0c0, 0x3855810}, {0x361e0f0, 0x3855848}, {0x361e100, 0x3855890}, {0x361e108, 0x3855898},
        {0x361e278, 0x3855b90}, {0x361f198, 0x3855c78}, {0x361f248, 0x3855d60}, {0x361f268, 0x3855d80},
    },

    /* permissions: Recompia 3.0.0 mapping GameMgr.permissions. input_actions: Input::GetActionButton.
       minimap_widget_type: not seen in code, assumed unchanged. game_mode: the 2.0.1 load-mode
       field was not found in 3.0.0, so the scene comparison leaves it out. guide_rows: DB slot
       0x20a -> 0x244 (table_slots.out); its rows gained 2 leading bytes, so the action id
       moved from +0 to +2 (guide_layout main+0xfc0a84 ldur [row,#2]). ui_texture_selector: the title message entries are still
       0x380 bytes with the selector at +0x358 (title_fill main+0xb633c0). */
    .game_stage = 0x30, .game_permissions = 0xac, .game_object = 0xb8, .game_object_slot = 0x240,
    .game_mode = 0,
    .ui_renderer = 0x1208, .map_record = 0x64fd0, .saved_map_records = 0x4b1d48,
    .players_local = 0x38, .players_vector = 0x4e0, .players_capacity = 0x4e8, .players_count = 0x4ec,
    .table_count = 0x2e50, .guide_table = 0x1218, .guide_rows = 0x1220, .guide_table_count = 0x244,
    .guide_row_action = 2, .input_actions = 0xd38, .ui_texture_selector = 0x358, .minimap_widget_type = 118,
};

const GameLayout *game_layout = &LAYOUT_2_0_1;

/* The build ID as the host gives it: the 20 bytes, optionally followed by zero bytes up to 32. */
static int same_build(const char *id, const char *expected) {
    const size_t n = strlen(expected);
    if (strncmp(id, expected, n)) return 0;
    if (!id[n]) return 1;
    if (strlen(id) != 64) return 0;
    for (const char *p = id + n; *p; ++p) if (*p != '0') return 0;
    return 1;
}

const GameLayout *game_layout_find(const char *version, const char *build_id) {
    static const GameLayout *const all[] = {&LAYOUT_2_0_1, &LAYOUT_3_0_0};
    if (!version || !build_id) return NULL;
    for (unsigned i = 0; i < sizeof all / sizeof *all; ++i)
        if (!strcmp(version, all[i]->version) && same_build(build_id, all[i]->build_id)) return all[i];
    return NULL;
}

void game_layout_use(const GameLayout *layout) { if (layout) game_layout = layout; }
