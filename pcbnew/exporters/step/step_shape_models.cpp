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
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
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
#include <gp_Ax2.hxx>
#include <gp_Dir.hxx>
#include <gp_Pnt.hxx>
#include <gp_Vec.hxx>


/**
 * Write one shape to a STEP model held in memory.
 *
 * OpenCASCADE raises Standard_Failure, which does not derive from std::exception, so a caller
 * that catches the usual exceptions would not catch this. Everything the kernel touches is
 * therefore guarded here, and the caller is handed a message instead.
 */
static bool writeShapeToStepModel( const TopoDS_Shape& aShape, const KIGFX::COLOR4D& aColor,
                                   std::vector<char>& aStepData, wxString* aError )
{
    if( aShape.IsNull() )
        return false;

    wxString tmpPath;
    bool     ok = false;

    try
    {
        // Footprint libraries are read on several threads, and none of what follows may be
        // entered twice at once: the OCAF application is a singleton whose document list this
        // adds to, and the STEP writer is not safe to run in parallel either
        static std::mutex occMutex;

        std::lock_guard<std::mutex> lock( occMutex );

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

        TDF_Label solidLabel = shapeTool->AddShape( aShape );

        if( solidLabel.IsNull() )
            return false;

        Quantity_Color color( aColor.r, aColor.g, aColor.b, Quantity_TOC_RGB );

        colorTool->SetColor( solidLabel, color, XCAFDoc_ColorSurf );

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


bool BuildExtrudedStepModel( const SHAPE_POLY_SET& aOutline, int aBottomZ, int aTopZ, const KIGFX::COLOR4D& aColor,
                             std::vector<char>& aStepData, wxString* aError )
{
    if( aOutline.OutlineCount() != 1 || aTopZ <= aBottomZ )
        return false;

    TopoDS_Shape shape;

    try
    {
        TopoDS_Wire outer;

        if( !wireFromChain( aOutline.COutline( 0 ), aBottomZ, outer ) )
            return false;

        BRepBuilderAPI_MakeFace face( outer );

        if( !face.IsDone() )
            return false;

        for( int ii = 0; ii < aOutline.HoleCount( 0 ); ii++ )
        {
            TopoDS_Wire hole;

            if( !wireFromChain( aOutline.CHole( 0, ii ), aBottomZ, hole ) )
                return false;

            face.Add( TopoDS::Wire( hole.Reversed() ) );
        }

        if( !face.IsDone() )
            return false;

        BRepPrimAPI_MakePrism prism( face, gp_Vec( 0, 0, pcbIUScale.IUTomm( aTopZ - aBottomZ ) ) );

        if( !prism.IsDone() )
            return false;

        shape = prism;
    }
    catch( const Standard_Failure& e )
    {
        if( aError )
            *aError = wxString::FromUTF8( OccFailureMessage( e ) );

        return false;
    }

    return writeShapeToStepModel( shape, aColor, aStepData, aError );
}


bool BuildCylinderStepModel( int aRadius, int aBottomZ, int aTopZ, const KIGFX::COLOR4D& aColor,
                             std::vector<char>& aStepData, wxString* aError )
{
    if( aRadius <= 0 || aTopZ <= aBottomZ )
        return false;

    TopoDS_Shape shape;

    try
    {
        gp_Ax2 base( gp_Pnt( 0, 0, pcbIUScale.IUTomm( aBottomZ ) ), gp_Dir( 0, 0, 1 ) );

        shape = BRepPrimAPI_MakeCylinder( base, pcbIUScale.IUTomm( aRadius ), pcbIUScale.IUTomm( aTopZ - aBottomZ ) );
    }
    catch( const Standard_Failure& e )
    {
        if( aError )
            *aError = wxString::FromUTF8( OccFailureMessage( e ) );

        return false;
    }

    return writeShapeToStepModel( shape, aColor, aStepData, aError );
}


bool BuildSphereStepModel( int aRadius, int aCentreZ, const KIGFX::COLOR4D& aColor, std::vector<char>& aStepData,
                           wxString* aError )
{
    if( aRadius <= 0 )
        return false;

    TopoDS_Shape shape;

    try
    {
        shape = BRepPrimAPI_MakeSphere( gp_Pnt( 0, 0, pcbIUScale.IUTomm( aCentreZ ) ), pcbIUScale.IUTomm( aRadius ) );
    }
    catch( const Standard_Failure& e )
    {
        if( aError )
            *aError = wxString::FromUTF8( OccFailureMessage( e ) );

        return false;
    }

    return writeShapeToStepModel( shape, aColor, aStepData, aError );
}
