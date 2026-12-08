/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2023 Mark Roszko <mark.roszko@gmail.com>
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

#include <jobs/job.h>
#include <wx/filename.h>
#include <common.h>
#include <project.h>

JOB::JOB( const std::string& aType, bool aOutputIsDirectory ) :
        m_type( aType ),
        m_varOverrides(),
        m_tempOutputDirectory(),
        m_outputPath(),
        m_outputPathIsDirectory( aOutputIsDirectory ),
        m_description(),
        m_workingOutputPath()
{
    m_params.emplace_back( new JOB_PARAM<wxString>( "description",
                                                    &m_description, m_description ) );

    if( m_outputPathIsDirectory )
    {
        m_params.emplace_back( new JOB_PARAM<wxString>( "output_dir",
                                                        &m_outputPath, m_outputPath ) );
    }
    else
    {
        m_params.emplace_back( new JOB_PARAM<wxString>( "output_filename",
                                                        &m_outputPath, m_outputPath ) );
    }
}


JOB::~JOB()
{
    for( JOB_PARAM_BASE* param : m_params )
        delete param;

    m_params.clear();
}


void JOB::FromJson( const nlohmann::json& j )
{
    for( JOB_PARAM_BASE* param : m_params )
        param->FromJson( j );
}


void JOB::ToJson( nlohmann::json& j ) const
{
    for( JOB_PARAM_BASE* param : m_params )
        param->ToJson( j );
}


wxString JOB::GetDefaultDescription() const
{
    return wxEmptyString;
}


wxString JOB::GetSettingsDialogTitle() const
{
    return _( "Job Settings" );
}


void JOB::SetTempOutputDirectory( const wxString& aBase )
{
    m_tempOutputDirectory = aBase;
}


void PrependDirectoryToPath( wxFileName& aFileName, const wxString aDirPath )
{
    wxFileName fn( aDirPath + wxFileName::GetPathSeparator() + aFileName.GetFullPath() );

    aFileName = fn;
}


wxString JOB::ResolveOutputPath( const wxString& aPath, bool aPathIsDirectory, PROJECT* aProject ) const
{
    std::function<bool( wxString* )> textResolver =
            [&]( wxString* token ) -> bool
            {
                if( TextVarOverrideResolver( token ) )
                    return true;

                if( m_titleBlock.TextVarResolver( token, aProject, INTERNAL ) )
                    return true;

                if( aProject )
                    return aProject->TextVarResolver( token );

                return false;
            };

    wxString outPath = ExpandPathVariables( aPath, aProject, &textResolver );

    if( !m_tempOutputDirectory.IsEmpty() )
    {
        if( aPathIsDirectory )
        {
            wxFileName fn( outPath );

            // Absolute directories are used as given, like absolute file paths
            if( outPath.IsEmpty() )
                fn.AssignDir( m_tempOutputDirectory );
            else if( fn.IsAbsolute() )
                fn.AssignDir( outPath );
            else
                PrependDirectoryToPath( fn, m_tempOutputDirectory );

            return fn.GetFullPath();
        }
        else
        {
            wxFileName fn( outPath );
            if( fn.IsAbsolute() )
            {
                // uhhh, do nothing
                // its a full path passed by cli, so we return as-is
                // the job handlers should have fixed empty paths
            }
            else
            {
                PrependDirectoryToPath( fn, m_tempOutputDirectory );
            }

            return fn.GetFullPath();
        }
    }

    return outPath;
}


wxString JOB::AppendDefaultFileName( const wxString& aPath, const wxString& aDefaultName )
{
    if( aPath.IsEmpty() )
        return aPath;

    wxFileName fn( aPath );

    if( !fn.GetFullName().IsEmpty() )
    {
        if( !wxFileName::DirExists( aPath ) )
            return aPath;

        // An existing folder without a trailing separator parses as a file name
        fn.AssignDir( aPath );
    }

    fn.SetFullName( aDefaultName );

    return fn.GetFullPath();
}


wxString JOB::GetFullOutputPath( PROJECT* aProject ) const
{
    return ResolveOutputPath( m_workingOutputPath.IsEmpty() ? m_outputPath : m_workingOutputPath,
                              m_outputPathIsDirectory, aProject );
}


void JOB::SetConfiguredOutputPath( const wxString& aPath )
{
    m_outputPath = aPath;

    // A newly configured path must take precedence over any transient working path left over
    // from a prior run that fell back to a generated filename.
    m_workingOutputPath.clear();
}


std::map<wxString, wxString> JOB::GetVarOverrides() const
{
    std::map<wxString, wxString> overrides = m_varOverrides;

    // Read live, so a job edited after loading expands to the variant it now holds
    if( std::optional<wxString> variant = GetVariantName(); variant && !variant->IsEmpty() )
        overrides[wxS( "VARIANT" )] = *variant;

    return overrides;
}


bool JOB::TextVarOverrideResolver( wxString* aToken ) const
{
    wxCHECK( aToken, false );

    const std::map<wxString, wxString> overrides = GetVarOverrides();

    if( auto it = overrides.find( *aToken ); it != overrides.end() )
    {
        *aToken = it->second;
        return true;
    }

    return false;
}



KICOMMON_API void to_json( nlohmann::json& j, const JOB& f )
{
    f.ToJson( j );
}


KICOMMON_API void from_json( const nlohmann::json& j, JOB& f )
{
    f.FromJson( j );
}


JOB_PARAM_BASE::JOB_PARAM_BASE( const std::string& aJsonPath ) :
        m_jsonPath( aJsonPath )
{
}
