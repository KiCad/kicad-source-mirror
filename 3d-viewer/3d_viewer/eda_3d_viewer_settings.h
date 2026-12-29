/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2020 Jon Evans <jon@craftyjon.com>
 * Copyright (C) 2023 CERN
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef EDA_3D_VIEWER_SETTINGS_H_
#define EDA_3D_VIEWER_SETTINGS_H_

#include <3d_enums.h>
#include <plugins/3dapi/xv3d_types.h>
#include <settings/app_settings.h>
#include <settings/parameters.h>
#include <project/board_project_settings.h>


#define FOLLOW_PCB           wxT( "follow_pcb_editor" )
#define FOLLOW_PLOT_SETTINGS wxT( "follow_plot_settings" )
#define LEGACY_PRESET_FLAG   wxT( "legacy_preset_flag" )
#define LEGACY_COLORS_PRESET wxT( "legacy colors" )

enum class ANTIALIASING_MODE;


struct LAYER_PRESET_3D
{
    LAYER_PRESET_3D( const wxString& aName = wxEmptyString );

    LAYER_PRESET_3D( const wxString& aName, const std::bitset<LAYER_3D_END>& aLayers,
                     const std::map<int, KIGFX::COLOR4D>& aColors ) :
            name( aName ),
            layers( aLayers ),
            colors( aColors )
    {
    }

    /// @return true for the migrated colors preset, which older versions named in the user's language.
    bool IsLegacyColors() const;

    wxString                      name;          ///< A name for this layer set
    std::bitset<LAYER_3D_END>     layers;
    std::map<int, KIGFX::COLOR4D> colors;
};


class PARAM_LAYER_PRESET_3D : public PARAM_LAMBDA<nlohmann::json>
{
public:
    PARAM_LAYER_PRESET_3D( const std::string& aPath, std::vector<LAYER_PRESET_3D>* aPresetList );

private:
    nlohmann::json presetsToJson();

    void jsonToPresets( const nlohmann::json& aJson );

private:
    std::vector<LAYER_PRESET_3D>* m_presets;

    std::map<int, wxString>       m_layerToLayerNameMap;
    std::map<wxString, int>       m_layerNameToLayerMap;
};


class EDA_3D_VIEWER_SETTINGS : public APP_SETTINGS_BASE
{
public:
    struct AUI_PANELS
    {
        int  right_panel_width;
        bool show_layer_manager;
    };

    struct RENDER_SETTINGS
    {
        RENDER_ENGINE     engine;
        GRID3D_TYPE       grid_type;
        ANTIALIASING_MODE opengl_AA_mode;
        MATERIAL_MODE     material_mode;

        bool opengl_AA_disableOnMove;
        bool opengl_thickness_disableOnMove;
        bool opengl_microvias_disableOnMove;
        bool opengl_holes_disableOnMove;
        bool opengl_render_bbox_only_OnMove;
        bool opengl_copper_thickness;
        float board_layer_thickness_scale;
        bool show_model_bbox;
        bool show_off_board_silk;
        bool highlight_on_rollover;
        KIGFX::COLOR4D opengl_selection_color;

        bool raytrace_anti_aliasing;
        bool raytrace_backfloor;
        bool raytrace_post_processing;
        bool raytrace_procedural_textures;
        bool raytrace_reflections;
        bool raytrace_refractions;
        bool raytrace_shadows;

        int raytrace_nrsamples_shadows;
        int raytrace_nrsamples_reflections;
        int raytrace_nrsamples_refractions;

        float raytrace_spread_shadows;
        float raytrace_spread_reflections;
        float raytrace_spread_refractions;

        int raytrace_recursivelevel_reflections;
        int raytrace_recursivelevel_refractions;

        KIGFX::COLOR4D raytrace_lightColorCamera;
        KIGFX::COLOR4D raytrace_lightColorTop;
        KIGFX::COLOR4D raytrace_lightColorBottom;
        std::vector<KIGFX::COLOR4D> raytrace_lightColor;
        std::vector<int> raytrace_lightElevation;   // -90 .. 90
        std::vector<int> raytrace_lightAzimuth;     // 0 .. 359

        bool show_adhesive;
        bool show_navigator;
        bool show_board_body;
        bool show_plated_barrels;
        bool show_comments;
        bool show_drawings;
        bool show_eco1;
        bool show_eco2;
        bool show_f_fab;
        bool show_b_fab;
        bool show_f_courtyard;
        bool show_b_courtyard;
        bool show_user[MAX_USER_DEFINED_LAYERS];
        bool show_footprints_insert;
        bool show_footprints_normal;
        bool show_footprints_virtual;
        bool show_footprints_not_in_posfile;
        bool show_footprints_dnp;
        bool show_silkscreen_top;
        bool show_silkscreen_bottom;
        bool show_soldermask_top;
        bool show_soldermask_bottom;
        bool show_solderpaste;
        bool show_copper_top;
        bool show_copper_bottom;
        bool show_copper_inner[MAX_CU_LAYERS - 2];
        bool show_zones;
        bool show_fp_references;
        bool show_fp_values;
        bool show_fp_text;
        bool subtract_mask_from_silk;
        bool clip_silk_on_via_annuli;
        bool differentiate_plated_copper;
        bool use_board_editor_copper_colors;    // OpenGL only
        bool show_missing_models; // Show placeholder for missing 3D models

        /**
         * return true if platted copper aeras and non platted copper areas must be drawn
         * using a different color
         */
        bool DifferentiatePlatedCopper()
        {
            if( engine == RENDER_ENGINE::OPENGL && use_board_editor_copper_colors )
                return false;

            return differentiate_plated_copper;
        }
    };

    /**
     * Common settings for all 3D viewers
     */
    struct CAMERA_SETTINGS
    {
        bool            animation_enabled;
        int             moving_speed_multiplier;
        double          rotation_increment;
    };

    /**
     * Settings for the main 3D viewer (and not previews)
     */
    struct VIEWER_SETTINGS
    {
        PROJECTION_TYPE projection_mode;
    };

    /**
     * Settings for a 3D preview panel (e.g. footprint model preview),
     * as opposed to the main 3D viewer.
     */
    struct PREVIEW_SETTINGS
    {
        PROJECTION_TYPE projection_mode;
        bool            show_board_body;
    };

    struct EXPORT_IMAGE_SETTINGS
    {
        int    width;
        int    height;
        double x_resolution;
        double y_resolution;
        int    size_units;
        int    resolution_units;
        bool   lock_aspect_ratio;
    };

    EDA_3D_VIEWER_SETTINGS();

    virtual ~EDA_3D_VIEWER_SETTINGS() {}

    /**
     * Find a preset by its stored name.
     *
     * The legacy colors preset is also found by its label, as older jobs refer to it that way.
     */
    LAYER_PRESET_3D* FindPreset( const wxString& aName );

    /**
     * Return the name to show for a preset, translated if it is the legacy colors preset.
     *
     * No two presets share a label, and FindPreset() accepts it.
     */
    wxString GetPresetLabel( const LAYER_PRESET_3D& aPreset ) const;

    bool MigrateFromLegacy( wxConfigBase* aLegacyConfig ) override;

public:
    AUI_PANELS            m_AuiPanels;
    RENDER_SETTINGS       m_Render;
    CAMERA_SETTINGS       m_Camera;
    VIEWER_SETTINGS       m_Viewer;
    PREVIEW_SETTINGS      m_Preview;
    EXPORT_IMAGE_SETTINGS m_ExportImage;

    bool                         m_UseStackupColors;
    std::vector<LAYER_PRESET_3D> m_LayerPresets;
    wxString                     m_CurrentPreset;

protected:
    std::string getLegacyFrameName() const override { return "Viewer3DFrameName"; }

private:
    bool migrateSchema0to1();
};


#endif
