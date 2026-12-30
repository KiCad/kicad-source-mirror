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

#include "command.h"
#include <cli/exit_codes.h>
#include <wx/crt.h>
#include <macros.h>
#include <reporter.h>
#include <string_utils.h>

#include <sstream>


CLI::COMMAND::COMMAND( const std::string& aName, bool aShortHelpArg ) :
        m_name( aName ),
        m_argParser( aName, "", argparse::default_arguments::none ),
        m_hasInputArg( false ),
        m_hasOutputArg( false ),
        m_hasDrawingSheetArg( false ),
        m_hasDefineArg( false ),
        m_hasVariantArg( false ),
        m_variantsRequireOutputToken( true )

{
    argparse::Argument& helpArg = aShortHelpArg ? m_argParser.add_argument( ARG_HELP_SHORT, ARG_HELP )
                                                : m_argParser.add_argument( ARG_HELP );

    helpArg.help( UTF8STDSTR( ARG_HELP_DESC ) ).flag().nargs( 0 );
}


void CLI::COMMAND::PrintHelp()
{
    std::stringstream ss;
    ss << m_argParser;
    wxPrintf( From_UTF8( ss.str().c_str() ) );
}


int CLI::COMMAND::Perform( KIWAY& aKiway )
{
    if( m_argParser[ ARG_HELP ] == true )
    {
        PrintHelp();

        return 0;
    }

    if ( m_hasInputArg )
    {
        m_argInput = From_UTF8( m_argParser.get<std::string>( ARG_INPUT ).c_str() );
    }

    if( m_hasOutputArg )
    {
        m_argOutput = From_UTF8( m_argParser.get<std::string>( ARG_OUTPUT ).c_str() );
    }

    if( m_hasDrawingSheetArg )
    {
        m_argDrawingSheet = From_UTF8( m_argParser.get<std::string>( ARG_DRAWING_SHEET ).c_str() );
    }

    if( m_hasDefineArg )
    {
        std::vector<std::string> defines = m_argParser.get<std::vector<std::string>>( ARG_DEFINE_VAR_LONG );

        for( const std::string& def : defines )
        {
            wxString str = From_UTF8( def.c_str() );
            wxString value;
            wxString name = str.BeforeFirst( '=', &value );

            if( name.IsEmpty() || name == str )
            {
                CLI_REPORTER::GetInstance().Report(
                        wxString::Format( _( "Invalid variable definition '%s', expected KEY=VALUE" ), str ),
                        RPT_SEVERITY_ERROR );
                return EXIT_CODES::ERR_ARGS;
            }

            m_argDefineVars[name] = value;
        }
    }

    if( m_hasVariantArg && m_argParser.is_used( ARG_VARIANT ) )
    {
        std::vector<std::string> variantNames = m_argParser.get<std::vector<std::string>>( ARG_VARIANT );

        for( const std::string& name : variantNames )
            m_argVariantNames.push_back( From_UTF8( name ) );

        if( m_variantsRequireOutputToken
            && m_argVariantNames.size() > 1
            && m_hasOutputArg
            && !m_argOutput.IsEmpty() )
        {
            if( !m_argOutput.Contains( wxS( "${VARIANT}" ) ) )
            {
                wxFprintf( stderr, _( "When specifying multiple variants, the output path must contain "
                                      "${VARIANT} to generate separate output files for each variant.\n" ) );
                return EXIT_CODES::ERR_ARGS;
            }
        }
    }

    return doPerform( aKiway );
}


int CLI::COMMAND::doPerform( KIWAY& aKiway )
{
    // default case if we aren't overloaded, just print the help
    PrintHelp();

    return EXIT_CODES::OK;
}


void CLI::COMMAND::addCommonArgs( bool aInput, bool aOutput, IO_TYPE aInputType, IO_TYPE aOutputType )
{
    m_hasInputArg = aInput;
    m_hasOutputArg = aOutput;

    if( aInput )
    {
        switch( aInputType )
        {
            case IO_TYPE::FILE:
            {
                m_argParser.add_argument( ARG_INPUT )
                        .help( UTF8STDSTR( _( "Input file" ) ) )
                        .metavar( "INPUT_FILE" );
                break;
            }
            case IO_TYPE::DIRECTORY:
            {
                m_argParser.add_argument( ARG_INPUT )
                        .help( UTF8STDSTR( _( "Input directory" ) ) )
                        .metavar( "INPUT_DIR" );
                break;
            }
            case IO_TYPE::FILE_OR_DIRECTORY:
            {
                m_argParser.add_argument( ARG_INPUT )
                        .help( UTF8STDSTR( _( "Input file or directory" ) ) )
                        .metavar( "INPUT_FILE_OR_DIR" );
                break;
            }
            // no default
            }
    }

    if( aOutput )
    {
        switch( aOutputType )
        {
        case IO_TYPE::FILE:
        {
            m_argParser.add_argument( "-o", ARG_OUTPUT )
                    .default_value( std::string() )
                    .help( UTF8STDSTR( _( "Output file" ) ) )
                    .metavar( "OUTPUT_FILE" );
            break;
        }
        case IO_TYPE::DIRECTORY:
        {
            m_argParser.add_argument( "-o", ARG_OUTPUT )
                    .default_value( std::string() )
                    .help( UTF8STDSTR( _( "Output directory" ) ) )
                    .metavar( "OUTPUT_DIR" );
            break;
        }
        case IO_TYPE::FILE_OR_DIRECTORY:
        {
            m_argParser.add_argument( "-o", ARG_OUTPUT )
                    .default_value( std::string() )
                    .help( UTF8STDSTR( _( "Output file or directory" ) ) )
                    .metavar( "OUTPUT_FILE_OR_DIR" );
            break;
        }
            // no default
        }
    }
}


void CLI::COMMAND::addDrawingSheetArg()
{
    m_hasDrawingSheetArg = true;

    m_argParser.add_argument( ARG_DRAWING_SHEET )
            .default_value( std::string() )
            .help( UTF8STDSTR( _( "Path to drawing sheet, this overrides any existing project "
                                  "defined sheet when used" ) ) )
            .metavar( "SHEET_PATH" );
}


void CLI::COMMAND::addDefineArg()
{
    m_hasDefineArg = true;

    m_argParser.add_argument( ARG_DEFINE_VAR_LONG, ARG_DEFINE_VAR_SHORT )
            .append()
            .help( UTF8STDSTR( _( "Overrides or adds project variables, can be used multiple times to "
                                  "declare multiple variables.\n"
                                  "Use in the format of '--define-var key=value' or '-D key=value'" ) ) )
            .metavar( "KEY=VALUE" );
}


void CLI::COMMAND::addVariantsArg( bool aRequireOutputToken )
{
    m_hasVariantArg = true;
    m_variantsRequireOutputToken = aRequireOutputToken;

    m_argParser.add_argument( ARG_VARIANT )
            .default_value( std::vector<std::string>() )
            .append()
            .help( UTF8STDSTR( _( "The variant name(s) to output, can be used multiple times to specify "
                                  "multiple variants.\n"
                                  "When specifying multiple variants, use ${VARIANT} in the output path to "
                                  "generate separate files for each variant.\n"
                                  "When no --variant argument is provided, the default variant is output." ) ) );
}
