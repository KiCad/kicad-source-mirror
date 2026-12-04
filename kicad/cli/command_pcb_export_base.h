/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2022 Mark Roszko <mark.roszko@gmail.com>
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

#ifndef COMMAND_EXPORT_PCB_BASE_H
#define COMMAND_EXPORT_PCB_BASE_H

#include "command.h"
#include <i18n_utility.h>

class JOB_EXPORT_PCB_FAB;

namespace CLI
{
#define ARG_BLACKANDWHITE "--black-and-white"
#define ARG_BLACKANDWHITE_DESC _HKI( "Black and white only" )

#define ARG_SKETCH_PADS_ON_FAB_LAYERS "--sketch-pads-on-fab-layers"
#define ARG_SKETCH_PADS_ON_FAB_LAYERS_DESC _HKI( "Draw pad outlines on front and back fab layers" )

#define ARG_SKETCH_PAD_NUMBERS "--sketch-pad-numbers"
#define ARG_SKETCH_PAD_NUMBERS_DESC _HKI( "Plot pad numbers on top of sketched pads on fab layers" )

#define ARG_HIDE_DNP_FPS_ON_FAB_LAYERS "--hide-DNP-footprints-on-fab-layers"
#define ARG_HIDE_DNP_FPS_ON_FAB_LAYERS_DESC _HKI( "Don't plot text & graphics of DNP footprints on fab layers" )
#define ARG_SKETCH_DNP_FPS_ON_FAB_LAYERS "--sketch-DNP-footprints-on-fab-layers"
#define ARG_SKETCH_DNP_FPS_ON_FAB_LAYERS_DESC _HKI( "Plot graphics of DNP footprints in sketch mode on fab layers" )
#define ARG_CROSSOUT_DNP_FPS_ON_FAB_LAYERS "--crossout-DNP-footprints-on-fab-layers"
#define ARG_CROSSOUT_DNP_FPS_ON_FAB_LAYERS_DESC                                                                        \
    _HKI( "Plot an 'X' over the courtyard of DNP footprints on fab layers, and strikeout their reference "             \
          "designators" )

#define ARG_DRILL_SHAPE_OPTION "--drill-shape-opt"
#define ARG_DRILL_SHAPE_OPTION_DESC                                                                                    \
    _HKI( "Set pad/via drill shape option (0 = no shape, 1 = small shape, 2 = actual shape)" )

#define ARG_NEGATIVE "--negative"
#define ARG_NEGATIVE_SHORT "-n"
#define ARG_NEGATIVE_DESC _HKI( "Plot as negative (useful for directly etching from the export)" )

#define ARG_LAYERS "--layers"
#define ARG_EXCLUDE_REFDES "--exclude-refdes"
#define ARG_EXCLUDE_VALUE "--exclude-value"
#define ARG_THEME "--theme"
#define ARG_INCLUDE_BORDER_TITLE "--include-border-title"
#define ARG_SUBTRACT_SOLDERMASK "--subtract-soldermask"
#define ARG_MIRROR "--mirror"

#define ARG_FLIP_BOTTOM_PADS "--flip-bottom-pads"
#define ARG_UNIQUE_PINS "--unique-pins"
#define ARG_UNIQUE_FOOTPRINTS "--unique-footprints"
#define ARG_USE_DRILL_ORIGIN "--use-drill-origin"
#define ARG_STORE_ORIGIN_COORD "--store-origin-coord"

#define ARG_COMMON_LAYERS "--common-layers"

#define ARG_SCALE "--scale"
#define ARG_SCALE_DESC _HKI( "Scale for the PCB, not for the border and title. Use 0 for autoscale" )

#define ARG_BACKGROUND_COLOR "--bg-color"
#define ARG_BACKGROUND_COLOR_DESC                                                                                      \
    _HKI( "Background color, can be in hex #rrggbb, #rrggbbaa; or css rgb(r,g,b), rgba(r,g,b,a) format" )

#define ARG_USE_THEME_BACKGROUND "--use-theme-background"
#define ARG_USE_THEME_BACKGROUND_DESC                                                                                  \
    _HKI( "Use the color theme background color instead of a transparent background." )

#define ARG_CHECK_ZONES "--check-zones"
#define ARG_CHECK_ZONES_DESC _HKI( "Check and refill zones if required" )
#define ARG_FAB_UNITS "--units"
#define ARG_PRECISION "--precision"
#define ARG_BOM_COL_MFG_PN "--bom-col-mfg-pn"
#define ARG_DATA_SET "--data-set"
#define ARG_SECTIONS "--sections"
#define ARG_NET_NAMES "--net-names"

struct PCB_EXPORT_BASE_COMMAND : public COMMAND
{
    PCB_EXPORT_BASE_COMMAND( const std::string& aName, IO_TYPE aInputType = IO_TYPE::FILE,
                             IO_TYPE aOutputType = IO_TYPE::FILE );

protected:
    void addLayerArg();
    void addCommonLayersArg();
    /// aJob says which data sets the format supports  aDataSetAlias is a second name for the flag
    void addFabExportArgs( const JOB_EXPORT_PCB_FAB& aJob, const std::string& aDataSetAlias = {} );
    void applyFabExportArgs( JOB_EXPORT_PCB_FAB& aJob );
};
} // namespace CLI

#endif
