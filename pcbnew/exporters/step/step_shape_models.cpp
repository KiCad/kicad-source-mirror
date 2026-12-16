/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "step_shape_models.h"

#include <base_units.h>
#include <geometry/shape_poly_set.h>
#include <occ_failure_message.h>

#include <fstream>
#include <mutex>
#include <sstream>

#include <wx/filename.h>

#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBndLib.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
#include <Bnd_Box.hxx>
#include <BRep_Builder.hxx>
#include <TopoDS_Compound.hxx>
#include <Message.hxx>
#include <Message_PrinterOStream.hxx>
#include <Quantity_Color.hxx>
#include <STEPCAFControl_Writer.hxx>
#include <Standard_Version.hxx>
#include <TDocStd_Document.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Wire.hxx>
#include <XCAFApp_Application.hxx>
#include <XCAFDoc_ColorTool.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <gp_Ax1.hxx>
#include <gp_Ax2.hxx>
#include <gp_Dir.hxx>
#include <gp_Pnt.hxx>
#include <gp_Trsf.hxx>
#include <gp_Vec.hxx>


// Footprint libraries are read on several threads, and none of the kernel work may be entered
// twice at once: the OCAF application is a singleton whose document list this adds to, and the
// STEP writer is not safe to run in parallel either
static std::mutex g_occMutex;


/**
 * Write the shapes to a STEP model held in memory, with g_occMutex already held.
 */
static bool writeShapesToStepModel( const std::vector<std::pair<TopoDS_Shape, KIGFX::COLOR4D>>& aShapes,
                                    std::vector<char>& aStepData, wxString* aError )
{
    if( aShapes.empty() )
        return false;

    wxString tmpPath;
    bool     ok = false;

    try
    {
        Handle( XCAFApp_Application ) app = XCAFApp_Application::GetApplication();
        Handle( TDocStd_Document ) doc;

        // The format name the STEP exporter uses, which is the one XCAFApp_Application publishes
        app->NewDocument( "MDTV-XCAF", doc );

        if( doc.IsNull() )
            return false;

        Handle( XCAFDoc_ShapeTool ) shapeTool = XCAFDoc_DocumentTool::ShapeTool( doc->Main() );
        Handle( XCAFDoc_ColorTool ) colorTool = XCAFDoc_DocumentTool::ColorTool( doc->Main() );

        if( shapeTool.IsNull() || colorTool.IsNull() )
            return false;

        for( const auto& [shape, shapeColor] : aShapes )
        {
            // A shape made of several solids, a marking of separate contours for instance, is
            // added whole: as an assembly its colour would be set on a label that carries no
            // geometry of its own and nothing would come out coloured
            TDF_Label solidLabel = shapeTool->AddShape( shape, Standard_False );

            if( solidLabel.IsNull() )
                return false;

            Quantity_Color color( shapeColor.r, shapeColor.g, shapeColor.b, Quantity_TOC_RGB );

            colorTool->SetColor( solidLabel, color, XCAFDoc_ColorSurf );
        }

        // OpenCASCADE reports through a messenger of its own, which has no business writing to
        // the console of the application embedding it
        Message::DefaultMessenger()->RemovePrinters( STANDARD_TYPE( Message_PrinterOStream ) );

        STEPCAFControl_Writer writer;

        writer.SetColorMode( true );

        if( writer.Transfer( doc ) )
        {
#if OCC_VERSION_HEX >= 0x070700
            std::ostringstream stepStream;

            if( writer.WriteStream( stepStream ) == IFSelect_RetDone )
            {
                const std::string step = stepStream.str();

                aStepData.assign( step.begin(), step.end() );
                ok = !aStepData.empty();
            }
#else
            // Writing to a stream arrived in OpenCASCADE 7.7, so the model takes a trip through
            // a temporary file here. The writer names the file through the narrow API, which is
            // why a temporary directory that is not ASCII fails.
            tmpPath = wxFileName::CreateTempFileName( wxT( "kicad_step_shape" ) );

            if( !tmpPath.IsEmpty() && writer.Write( tmpPath.utf8_str() ) == IFSelect_RetDone )
            {
                std::ifstream stepFile( tmpPath.fn_str(), std::ios::binary );

                aStepData.assign( std::istreambuf_iterator<char>( stepFile ), std::istreambuf_iterator<char>() );

                ok = !aStepData.empty();
            }
#endif
        }
    }
    catch( const Standard_Failure& e )
    {
        if( aError )
            *aError = wxString::FromUTF8( OccFailureMessage( e ) );

        ok = false;
    }

    if( !tmpPath.IsEmpty() )
        wxRemoveFile( tmpPath );

    return ok;
}


static bool wireFromChain( const SHAPE_LINE_CHAIN& aChain, int aZ, TopoDS_Wire& aWire )
{
    if( aChain.PointCount() < 3 )
        return false;

    BRepBuilderAPI_MakePolygon polygon;

    for( int ii = 0; ii < aChain.PointCount(); ii++ )
    {
        const VECTOR2I& point = aChain.CPoint( ii );

        // The y axis points the other way in a model than it does on the board
        polygon.Add( gp_Pnt( pcbIUScale.IUTomm( point.x ), pcbIUScale.IUTomm( -point.y ), pcbIUScale.IUTomm( aZ ) ) );
    }

    polygon.Close();

    if( !polygon.IsDone() )
        return false;

    aWire = polygon.Wire();

    return true;
}


static TopoDS_Shape tiltSolid( const TopoDS_Shape& aShape, const STEP_SOLID& aSolid )
{
    // The y axis points the other way in a model than it does on the board
    const gp_Pnt anchor( pcbIUScale.IUTomm( aSolid.centre.x ), pcbIUScale.IUTomm( -aSolid.centre.y ),
                         pcbIUScale.IUTomm( aSolid.tiltAnchorZ ) );

    gp_Trsf aboutX;
    gp_Trsf aboutY;

    aboutX.SetRotation( gp_Ax1( anchor, gp_Dir( 1, 0, 0 ) ), DEG2RAD( aSolid.tiltX ) );
    aboutY.SetRotation( gp_Ax1( anchor, gp_Dir( 0, 1, 0 ) ), DEG2RAD( aSolid.tiltY ) );

    // OCC applies the right hand side first, so x is tilted before y. The copy is wanted: left in
    // place the shape would only carry a location, which AddShape() takes as a reference instead of
    // a shape of its own, and the colour would be set on a label holding no geometry.
    BRepBuilderAPI_Transform transform( aShape, aboutY * aboutX, true );

    return transform.IsDone() ? transform.Shape() : aShape;
}


static TopoDS_Shape makeSolid( const STEP_SOLID& aSolid )
{
    TopoDS_Shape shape;

    switch( aSolid.kind )
    {
    case STEP_SOLID::KIND::EXTRUSION:
    {
        if( aSolid.topZ <= aSolid.bottomZ )
            return shape;

        // A shape may be made of several contours, a logo or a marking for instance, and each
        // of them is extruded on its own
        TopoDS_Compound extrusions;
        BRep_Builder    builder;
        int             built = 0;

        builder.MakeCompound( extrusions );

        for( int ii = 0; ii < aSolid.outline.OutlineCount(); ii++ )
        {
            TopoDS_Wire outer;

            if( !wireFromChain( aSolid.outline.COutline( ii ), aSolid.bottomZ, outer ) )
                continue;

            BRepBuilderAPI_MakeFace face( outer );

            if( !face.IsDone() )
                continue;

            for( int jj = 0; jj < aSolid.outline.HoleCount( ii ); jj++ )
            {
                TopoDS_Wire hole;

                if( wireFromChain( aSolid.outline.CHole( ii, jj ), aSolid.bottomZ, hole ) )
                    face.Add( TopoDS::Wire( hole.Reversed() ) );
            }

            if( !face.IsDone() )
                continue;

            BRepPrimAPI_MakePrism prism( face, gp_Vec( 0, 0, pcbIUScale.IUTomm( aSolid.topZ - aSolid.bottomZ ) ) );

            if( !prism.IsDone() )
                continue;

            builder.Add( extrusions, prism.Shape() );
            built++;
        }

        if( built == 0 )
            return shape;

        shape = extrusions;
        break;
    }

    case STEP_SOLID::KIND::CYLINDER:
    {
        if( aSolid.radius <= 0 || aSolid.topZ <= aSolid.bottomZ )
            return shape;

        gp_Ax2 base( gp_Pnt( pcbIUScale.IUTomm( aSolid.centre.x ), pcbIUScale.IUTomm( -aSolid.centre.y ),
                             pcbIUScale.IUTomm( aSolid.bottomZ ) ),
                     gp_Dir( 0, 0, 1 ) );

        shape = BRepPrimAPI_MakeCylinder( base, pcbIUScale.IUTomm( aSolid.radius ),
                                          pcbIUScale.IUTomm( aSolid.topZ - aSolid.bottomZ ) );
        break;
    }

    case STEP_SOLID::KIND::SPHERE:
    {
        if( aSolid.radius <= 0 )
            return shape;

        gp_Pnt centre( pcbIUScale.IUTomm( aSolid.centre.x ), pcbIUScale.IUTomm( -aSolid.centre.y ),
                       pcbIUScale.IUTomm( ( aSolid.bottomZ + aSolid.topZ ) / 2 ) );

        shape = BRepPrimAPI_MakeSphere( centre, pcbIUScale.IUTomm( aSolid.radius ) );
        break;
    }
    }

    if( !shape.IsNull() && aSolid.IsTilted() )
        shape = tiltSolid( shape, aSolid );

    return shape;
}


static bool boxesTouch( const Bnd_Box& aFirst, const Bnd_Box& aSecond )
{
    if( aFirst.IsVoid() || aSecond.IsVoid() )
        return false;

    // A hair of slack, so solids that only share a face count as touching
    Bnd_Box grown = aFirst;

    grown.Enlarge( 1e-4 );

    return !grown.IsOut( aSecond );
}


bool BuildStepModel( const std::vector<STEP_SOLID>& aSolids, std::vector<char>& aStepData, wxString* aError )
{
    std::vector<std::pair<TopoDS_Shape, KIGFX::COLOR4D>> shapes;

    std::lock_guard<std::mutex> lock( g_occMutex );

    try
    {
        std::vector<TopoDS_Shape>   solids;
        std::vector<Bnd_Box>        boxes;
        std::vector<KIGFX::COLOR4D> colors;
        std::vector<double>         volumes;

        for( const STEP_SOLID& solid : aSolids )
        {
            TopoDS_Shape shape = makeSolid( solid );

            if( shape.IsNull() )
                continue;

            Bnd_Box box;

            BRepBndLib::Add( shape, box );

            double xMin, yMin, zMin, xMax, yMax, zMax;

            box.Get( xMin, yMin, zMin, xMax, yMax, zMax );

            solids.push_back( shape );
            boxes.push_back( box );
            colors.push_back( solid.color );
            volumes.push_back( ( xMax - xMin ) * ( yMax - yMin ) * ( zMax - zMin ) );
        }

        if( solids.empty() )
            return false;

        // Gather the solids that touch, directly or through another, so a component comes out
        // as one body instead of a pile of parts
        std::vector<int> group( solids.size(), -1 );
        int              groupCount = 0;

        for( size_t ii = 0; ii < solids.size(); ii++ )
        {
            if( group[ii] < 0 )
                group[ii] = groupCount++;

            for( size_t jj = ii + 1; jj < solids.size(); jj++ )
            {
                if( group[jj] == group[ii] || !boxesTouch( boxes[ii], boxes[jj] ) )
                    continue;

                const int merged = group[jj];

                if( merged < 0 )
                {
                    group[jj] = group[ii];
                }
                else
                {
                    for( size_t kk = 0; kk < solids.size(); kk++ )
                    {
                        if( group[kk] == merged )
                            group[kk] = group[ii];
                    }
                }
            }
        }

        for( int id = 0; id < groupCount; id++ )
        {
            TopoDS_Shape   fused;
            KIGFX::COLOR4D color = KIGFX::COLOR4D::UNSPECIFIED;
            double         largest = -1.0;

            for( size_t ii = 0; ii < solids.size(); ii++ )
            {
                if( group[ii] != id )
                    continue;

                if( fused.IsNull() )
                {
                    fused = solids[ii];
                }
                else
                {
                    BRepAlgoAPI_Fuse fuse( fused, solids[ii] );

                    // A fuse that fails must not take the solids with it, so they are kept
                    // beside one another instead
                    if( fuse.IsDone() && !fuse.Shape().IsNull() )
                    {
                        fused = fuse.Shape();
                    }
                    else
                    {
                        TopoDS_Compound unfused;
                        BRep_Builder    builder;

                        builder.MakeCompound( unfused );
                        builder.Add( unfused, fused );
                        builder.Add( unfused, solids[ii] );

                        fused = unfused;
                    }
                }

                if( volumes[ii] > largest )
                {
                    largest = volumes[ii];
                    color = colors[ii];
                }
            }

            if( !fused.IsNull() )
                shapes.emplace_back( fused, color );
        }
    }
    catch( const Standard_Failure& e )
    {
        if( aError )
            *aError = wxString::FromUTF8( OccFailureMessage( e ) );

        return false;
    }

    return writeShapesToStepModel( shapes, aStepData, aError );
}
