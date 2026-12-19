# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# ui_model: the UI's plain, JUCE-free part (issue #76): the frame layout
# maths, the bottom-row switcher, the view model over the engine and the
# control primitives' logic (issue #77). Links
# engine only, so tests_app_fast checks it without JUCE; the app's
# components (app/src/ui) draw from it.

add_library(ui_model STATIC
    src/about_view.cpp
    src/assign_mode.cpp
    src/chop_steps.cpp
    src/clip_bar.cpp
    src/clip_text.cpp
    src/control_dump.cpp
    src/controls.cpp
    src/cpu_monitor.cpp
    src/export_panel.cpp
    src/factory_sounds.cpp
    src/feedback.cpp
    src/frame_layout.cpp
    src/get_voices.cpp
    src/fx_clipboard.cpp
    src/free_knob.cpp
    src/from_set.cpp
    src/from_set_panel.cpp
    src/gif_decoder.cpp
    src/help_topics.cpp
    src/hum_preview.cpp
    src/hum_sing.cpp
    src/import_sound.cpp
    src/instruments.cpp
    src/keymap_edit.cpp
    src/launch.cpp
    src/layer_cache.cpp
    src/licence_view.cpp
    src/macro_knobs.cpp
    src/mapping_list.cpp
    src/master_tab.cpp
    src/midi_fx_row.cpp
    src/mod_brackets.cpp
    src/mod_targets.cpp
    src/panel_knobs.cpp
    src/rate_source.cpp
    src/modulators.cpp
    src/note_name.cpp
    src/own_sounds.cpp
    src/recent_sets.cpp
    src/recovery.cpp
    src/scene_clip_list.cpp
    src/scenes_view.cpp
    src/set_history.cpp
    src/set_session.cpp
    src/shape.cpp
    src/shape_controls.cpp
    src/shortcut.cpp
    src/slice_edit.cpp
    src/song_chain.cpp
    src/speech_panel.cpp
    src/spectrum.cpp
    src/spectrum_demo.cpp
    src/spectrum_taps.cpp
    src/switcher.cpp
    src/sound_in.cpp
    src/top_bar.cpp
    src/track_fx.cpp
    src/track_row_edits.cpp
    src/tracks_row.cpp
    src/trim_audition.cpp
    src/view_state.cpp
    src/view_model.cpp
    src/view_model_scenes.cpp
    src/visuals.cpp
    src/gl_shaders.cpp
    src/warp_edit.cpp
    src/window_placement.cpp)
add_library(pun::ui_model ALIAS ui_model)

target_include_directories(ui_model PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(ui_model PUBLIC engine)

pun_target_defaults(ui_model)
pun_precompile_std(ui_model)
