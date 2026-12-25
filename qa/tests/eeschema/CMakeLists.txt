#
# This program source code file is part of KiCad, a free EDA CAD application.
#
# Copyright (C) 2017 CERN
# @author Alejandro García Montoro <alejandro.garciamontoro@gmail.com>
# Copyright (C) 2022-2023, 2024 KiCad Developers, see AUTHORS.txt for contributors.
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License
# as published by the Free Software Foundation; either version 2
# of the License, or (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.


include_directories( BEFORE ${INC_BEFORE} )

include_directories(
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/pcbnew
    # symbol_edit_frame.h (white-box tested by the tab regression tests) includes
    # <symbol_tree_pane.h>, which lives under eeschema/widgets.
    ${CMAKE_SOURCE_DIR}/eeschema/widgets
    # Symbol editor white-box tests include <symbol_edit_frame.h>.
    ${CMAKE_SOURCE_DIR}/eeschema/symbol_editor
    # dialog_sim_model.h (white-box tested for issue 23687) includes <dialog_sim_model_base.h>.
    ${CMAKE_SOURCE_DIR}/eeschema/dialogs
    ${CMAKE_SOURCE_DIR}/common/dialogs
    ${CMAKE_SOURCE_DIR}/qa/mocks/include
    ${CMAKE_SOURCE_DIR}/qa/qa_utils
    ${CMAKE_SOURCE_DIR}/qa
    ${INC_AFTER}
    )

set( QA_EESCHEMA_SRCS
    # need the mock Pgm for many functions
    ${CMAKE_SOURCE_DIR}/qa/mocks/kicad/common_mocks.cpp

    # The main test entry points
    test_module.cpp

    # Base internal units (1=100nm) testing.
    test_connectivity_export.cpp
    test_connectivity_engine.cpp
    test_connectivity_publish.cpp
    test_sch_biu.cpp
    test_diff_canvas_context.cpp
    test_mathplot_layers.cpp
    test_smith_chart_math.cpp

    # Shared between programs, but dependent on the BIU
    ${CMAKE_SOURCE_DIR}/qa/tests/common/test_format_units.cpp
    ${CMAKE_SOURCE_DIR}/qa/tests/common/test_array_options.cpp

    sch_io/altium/test_altium_parser_sch.cpp
    sch_io/altium/test_altium_sch_import.cpp
    sch_io/database/test_sch_io_database_cycle.cpp
    sch_io/pads/test_pads_sch_parser.cpp
    sch_io/pads/test_pads_sch_import.cpp
    sch_io/pads/test_pads_sch_binary_reader.cpp
    sch_io/pads/test_pads_sch_binary_parser.cpp
    sch_io/pads/test_pads_sch_sdb.cpp
    sch_io/geda/test_geda_sch_import.cpp
    sch_io/diptrace/test_diptrace_sch_import.cpp
    sch_io/pcad/test_pcad_sch_import.cpp
    sch_io/easyeda/test_easyeda_sch_import.cpp
    sch_io/orcad/test_orcad_sch_import.cpp
    sch_io/cadstar/test_issue14447_arc_connection.cpp
    sch_io/cadstar/test_issue26025_pin_renumber.cpp
    sch_io/cadstar/test_issue26030_net_label_split.cpp
    sch_io/cadstar/test_issue26031_wire_over_pin.cpp
    sch_io/test_sch_io_cancel.cpp
    sch_io/kicad_sexpr/test_sch_io_kicad_sexpr_leak_cache.cpp

    erc/test_erc_annotation.cpp
    erc/test_erc_empty_label.cpp
    erc/test_erc_empty_power_value.cpp
    erc/test_erc_fileless_sheet.cpp
    erc/test_erc_four_way.cpp
	erc/test_erc_label_not_connected.cpp
	erc/test_erc_multiple_pin_to_pin.cpp
	erc/test_erc_rule_area.cpp
	erc/test_erc_stacking_pins.cpp
    erc/test_erc_label_names.cpp
	erc/test_erc_global_labels.cpp
	erc/test_erc_no_connect.cpp
    erc/test_erc_unconnected_pins.cpp
    erc/test_erc_label_connectivity.cpp
    erc/test_erc_connectivity_refresh.cpp
    erc/test_erc_hierarchy_connectivity.cpp
    erc/test_erc_hierarchical_schematics.cpp
    erc/test_erc_label_multiple_wires.cpp
    erc/test_erc_marker_counts.cpp
    erc/test_erc_shared_pin_multiunit.cpp
    erc/test_erc_unconnected_wire_endpoints.cpp
    erc/test_erc_bus_conflicts.cpp
    erc/test_erc_wire_bus_entry.cpp
    erc/test_erc_ground_pins.cpp
    erc/test_erc_netclasses.cpp
    erc/test_erc_field_names.cpp
    erc/test_erc_footprint_paths.cpp
    erc/test_erc_pin_map_capture.cpp
    erc/test_erc_off_grid.cpp
    erc/test_erc_pin_syntax.cpp
    erc/test_erc_implicit_power.cpp
    erc/test_erc_bus_member_label_local_pins.cpp
    erc/test_erc_marker_deduplication.cpp
    erc/test_erc_net_chain_pin_to_pin.cpp
    erc/test_erc_pin_context.cpp
    erc/test_erc_power_pin_marker_location.cpp
    erc/test_erc_lib_part_not_released.cpp
    erc/test_erc_lib_symbol_mismatch.cpp
    erc/test_erc_lib_symbol_field_position.cpp
    erc/test_erc_footprint_filters.cpp
    erc/test_erc_text_var_issue24442.cpp

    test_schematic_text_var_reactive.cpp
    test_annotation_refdes_tracker_units.cpp
    test_annotation_units_conflicts.cpp
    test_issue24314_power_flag_designators.cpp
    test_annotation_units_integration.cpp
    test_connectivity_algo.cpp
    test_lib_symbol_jumper_pins.cpp
    test_connectivity_bus.cpp
    test_connectivity_facade.cpp
    test_connectivity_navigation.cpp
    test_connectivity_pin_name.cpp
    test_connectivity_claims.cpp
    test_connectivity_dump.cpp
    test_connectivity_facts.cpp
    test_connectivity_text.cpp
    test_connectivity_reference.cpp
    test_connectivity_loader.cpp
    test_connectivity_revision.cpp
    test_bus_migration_gate.cpp
    test_bus_migration_precondition.cpp
    test_issue15792_bus_breakout_hierarchy.cpp
    test_issue18119_bus_hierarchy.cpp
    test_issue18299_bus_member_rename.cpp
    test_issue23840_bus_group_to_vector.cpp
    test_issue25634_bus_group_prefix.cpp
    test_issue19951_directive_label_coincident.cpp
    test_issue20173_paste_subsheet.cpp
    test_issue21401_paste_pin_numbers.cpp
    test_issue21798_bus_sheet_copy.cpp
    test_issue21821_sheet_copy_refs.cpp
    test_issue22286_pin_alternate.cpp
    test_issue22620_group_annotation.cpp
    test_issue24335_group_move_ancestor.cpp
    test_sch_item_swap_group.cpp
    test_issue22651_sheet_annotation.cpp
    test_issue22864_align_sheet_pins.cpp
    test_issue22938_local_power.cpp
    test_issue23058_jumper_pin_groups.cpp
    test_issue23143_junction_midpoint.cpp
    test_issue23403_shared_subsheet_screen.cpp
    test_issue24870_top_level_sheet_delete.cpp
    test_issue22576_subsheet_standalone.cpp
    test_issue22694_global_hier_label.cpp
    test_issue24044_expression_net_names.cpp
    test_issue24134_bus_fork_at_entry.cpp
    test_issue23719_global_label_chain.cpp
    test_issue24107_multiunit_grouping.cpp
    test_issue24072_symbol_arc_edit_mode.cpp
    test_issue24290_local_labels_across_top_sheets.cpp
    test_issue24217_cli_variant_export.cpp
    test_issue24409_cli_hierarchical_instances.cpp
    test_issue25978_operating_point_voltages.cpp
    test_issue24760_plot_page_numbers.cpp
    test_issue24858_variant_persistence.cpp
    test_issue24915_job_variant_fields.cpp
    test_issue24943_variant_unit_sync.cpp
    test_issue25119_bom_netlist_variant.cpp
    test_issue25868_cli_variant_symbol_libs.cpp
    test_issue25198_multi_top_level_plot.cpp
    test_job_export_sch_plot_path.cpp
    test_issue25869_variant_lib_symbols.cpp
    test_issue24961_group_promotion.cpp
    test_issue24663_sheet_dnp_fields.cpp
    test_issue25112_shared_sheet_field_scope.cpp
    test_issue25209_derived_body_styles.cpp
    test_issue25280_pin_sync_units.cpp
    test_issue25223_rule_area_netclass_stale.cpp
    test_issue25508_intersheet_refs_recursion.cpp
    test_issue25469_empty_sheet_pin_name.cpp
    test_issue24360_root_sheetname.cpp
    test_unique_sheet_name.cpp
    test_unique_group_name.cpp
    test_issue1441_bom_default_filename.cpp
    test_issue16915_bus_netclass.cpp
    test_issue24220_hierarchical_bus_netclass.cpp
    test_issue24297_http_migrate.cpp
    test_issue24477_http_network_loss.cpp
    test_issue23023_http_fields.cpp
    test_http_lib_connection.cpp
    test_http_lib_plugin.cpp
    http_lib_fake_server.cpp
    test_issue24403_directive_label_i18n.cpp
    test_issue24606_derived_symbol_fields.cpp
    test_issue25606_derived_symbol_footprint.cpp
    test_issue25900_delete_base_symbol.cpp
    test_issue23687_sim_value_field.cpp
    test_issue9673_bus_alias_highlighting.cpp
    test_nc_pin_connectivity.cpp
    test_crossing_label.cpp
    test_eagle_plugin.cpp
    test_link_imported_footprints.cpp
    test_sch_footprint_field_reconciler.cpp
    test_symbol_import_reconciler.cpp
    test_easyedapro_v3_import.cpp
    test_easyedapro_v3_plugin.cpp
    test_jumper_groups.cpp
    test_junction_helpers.cpp
    test_junction_place.cpp
    test_issue18346_junction_fixup.cpp
    test_issue25583_equidistant_pins.cpp
    test_bus_alias_whitespace.cpp
    test_bus_entry_concurrency.cpp
    test_bus_net_name_determinism.cpp
    test_bus_parsing.cpp
    test_sch_differ.cpp
    test_sch_merge_applier.cpp
    test_mdw_placed_parts.cpp
    test_mdw_workspace_row_item.cpp
    test_sym_digest.cpp
    test_sym_lib_differ.cpp
    test_label_bus_connectivity.cpp
    test_label_bounding_box.cpp
    test_lib_part.cpp
    test_issue23743_sync_derived_fields.cpp
    test_ee_grid_helper.cpp
    test_ee_snap_pipeline.cpp
    test_sch_view_layer_order.cpp
    test_netlist_exporter_kicad.cpp
    test_issue24330_netlist_pin_truncation.cpp
    test_ee_item.cpp
    test_sch_downgrade.cpp
    test_sch_downgrade_oracle.cpp
    test_incremental_netlister.cpp
    test_legacy_power_symbols.cpp
    test_history_autosave_legacy.cpp
    test_sch_api_enums.cpp
    test_sch_api_handler.cpp
    test_sch_api_annotation.cpp
    test_sch_api_hittest.cpp
    test_sch_api_proto.cpp
    test_sch_commit.cpp
    test_shape_corner_radius.cpp
    test_sch_group.cpp
    test_pin_numbers.cpp
    test_pin_map.cpp
    test_pin_map_roundtrip.cpp
    test_pin_map_instance_override.cpp
    test_pin_map_resolver.cpp
    test_pin_map_erc.cpp
    test_pin_map_netlist.cpp
    test_sch_netclass.cpp
    test_sch_pin.cpp
    test_sch_rule_area_destruction.cpp
    test_sch_rule_area_directive_visibility.cpp
    test_sch_rtree.cpp
    test_sch_reference_list.cpp
    test_sch_screen.cpp
    test_sch_sheet.cpp
    test_issue24972_sheet_pin_constrain.cpp
    test_sch_sheet_path.cpp
    test_schematic_root_input.cpp
    test_sch_sheet_list.cpp
    test_sch_symbol.cpp
    test_sch_table.cpp
    test_sch_textbox.cpp
    test_import_net_map.cpp
    test_schematic.cpp
    test_flat_hierarchy.cpp
    test_multi_top_level_sheets.cpp
    test_save_load_schematic.cpp
    test_sch_line_ending_io.cpp
    test_sch_ellipse_roundtrip.cpp
    test_project_name_instances.cpp
    test_legacy_load.cpp
    test_outdated_symbols.cpp
    test_symbol_library_adapter.cpp
    test_symbol_library_manager.cpp
    test_symbol_editor_tabs.cpp
    test_symbol_import_manager.cpp
    test_stacked_pin_nomenclature.cpp
    test_stacked_pin_conversion.cpp
    test_pin_stacked_layout.cpp
    test_pin_text_overlap.cpp
    test_pin_number_default_style_clearance.cpp
    test_pin_number_display.cpp
    test_remote_symbol_download_security.cpp
    test_remote_symbol_import.cpp
    test_remote_symbol_load_from_payload.cpp
    test_backannotate_unit_swap.cpp
    test_netlist_exporter_xml_chain_gating.cpp
    test_netlist_exporter_xml_stacked.cpp
    test_netlist_exporter_xml_terminal_pins.cpp
    test_netlist_exporter_xml_unit_fields.cpp
    test_netlist_exporter_xml_nested_groups.cpp
    test_resolve_drivers.cpp
    test_hierarchy_driver_ranking.cpp
    test_saveas_copy_subsheets.cpp
    test_update_items_connectivity.cpp
    test_design_block_duplicate.cpp
    test_symbol_library.cpp
    test_symbol_library_parse_error.cpp
    test_symbol_embedded_files.cpp
    test_symbol_svg_export.cpp
    test_schematic_clipboard_export.cpp
    test_autoplace_fields.cpp
    test_field_case_conflicts.cpp
    test_variant_symbol_compatibility.cpp
    test_ref_suffix.cpp
    test_sheet_suffix_properties.cpp
    test_variant_field_resolution.cpp
    test_sch_dynamic_properties.cpp

    # Net Chains test suite
    net_chains/test_net_chains.cpp
    net_chains/test_net_chains_remove.cpp
    net_chains/test_net_chains_branching.cpp
    net_chains/test_net_chains_class_color.cpp
    net_chains/test_net_chain_remove_rename.cpp
    net_chains/test_net_chain_save_root_only.cpp
    net_chains/test_net_chain_resolve_terminals.cpp
    net_chains/test_net_chain_hierarchical_roundtrip.cpp
    net_chains/test_net_chain_manual.cpp
    net_chains/test_net_chain_recalc_refresh.cpp
    net_chains/test_net_chain_synthetic_filter.cpp
    net_chains/test_net_chain_rollback.cpp
)

# DipTrace schematic import tests that exercise proprietary reference designs kept outside the
# source tree. The file is intentionally not committed; include it only when a developer has it.
if( EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/sch_io/diptrace/test_diptrace_sch_import_local.cpp" )
    list( APPEND QA_EESCHEMA_SRCS sch_io/diptrace/test_diptrace_sch_import_local.cpp )
endif()

# Database library tests need a live ODBC driver, so gate them the same way the common suite does.
if( KICAD_TEST_DATABASE_LIBRARIES )
    list( APPEND QA_EESCHEMA_SRCS sch_io/database/test_sch_io_database.cpp )

    set_source_files_properties( sch_io/database/test_sch_io_database.cpp PROPERTIES
            COMPILE_DEFINITIONS
            "QA_DBLIB_SETTINGS_PATH=(\"${CMAKE_SOURCE_DIR}/qa/data/dblib/qa_dblib.kicad_dbl\")"
            )
endif()

if( WIN32 )
    # We want to declare a resource manifest on Windows to enable UTF8 mode
    # Without UTF8 mode, some random IO tests may fail, we set the active code page on normal
    # kicad to UTF8 as well.
    if( MINGW )
        # QA_EESCHEMA_RESOURCES variable is set by the macro.
        mingw_resource_compiler( qa_eeschema )
    else()
        set( QA_EESCHEMA_RESOURCES ${CMAKE_SOURCE_DIR}/resources/msw/qa_eeschema.rc )
    endif()
endif()

add_executable( qa_eeschema
    ${QA_EESCHEMA_SRCS}
    ${QA_EESCHEMA_RESOURCES}
)

target_link_libraries( qa_eeschema
PRIVATE
    eeschema_kiface_objects
    common
    kicommon
    pads_common
    kimath
    qa_utils
    qa_schematic_utils
    markdown_lib
    ${GDI_PLUS_LIBRARIES}
    Boost::headers
    Boost::unit_test_framework
)

# Eeschema tests, so pretend to be eeschema (for units, etc)
target_compile_definitions( qa_eeschema
    PUBLIC EESCHEMA
)

kicad_add_boost_test( qa_eeschema qa_eeschema )

setup_qa_env( qa_eeschema )
