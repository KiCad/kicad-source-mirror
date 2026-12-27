/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2021 Andrew Lutsenko, anlutsenko at gmail dot com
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
// kicad_curl_easy.h **must be** included before any wxWidgets header to avoid conflicts
// at least on Windows/msys2
#include "kicad_curl/kicad_curl.h"
#include "kicad_curl/kicad_curl_easy.h"

#include <kiid.h>
#include <paths.h>
#include "pcm_task_manager.h"
#include <reporter.h>
#include <wx_filename.h>

#include <forward_list>
#include <fstream>
#include <thread>
#include <unordered_set>
#include <wx/dir.h>
#include <wx/filename.h>
#include <wx/msgdlg.h>
#include <wx/regex.h>
#include <wx/sstream.h>
#include <wx/wfstream.h>
#include <wx/zipstrm.h>


void compile_keep_on_update_regex( const PCM_PACKAGE& pkg, const PACKAGE_VERSION& ver,
                                   std::forward_list<wxRegEx>& aKeepOnUpdate )
{
    auto compile_regex = [&]( const wxString& regex )
    {
        aKeepOnUpdate.emplace_front( regex, wxRE_DEFAULT );

        if( !aKeepOnUpdate.front().IsValid() )
            aKeepOnUpdate.pop_front();
    };

    std::for_each( pkg.keep_on_update.begin(), pkg.keep_on_update.end(), compile_regex );
    std::for_each( ver.keep_on_update.begin(), ver.keep_on_update.end(), compile_regex );
}


PCM_TASK_MANAGER::STATUS PCM_TASK_MANAGER::DownloadAndInstall( const PCM_PACKAGE& aPackage, const wxString& aVersion,
                                           const wxString& aRepositoryId, const bool isUpdate )
{
    PCM_TASK download_task = [aPackage, aVersion, aRepositoryId, isUpdate, this]() -> PCM_TASK_MANAGER::STATUS
    {
        wxFileName file_path( PATHS::GetUserCachePath(), "" );
        file_path.AppendDir( "pcm" );
        file_path.SetFullName( wxString::Format( "%s_v%s.zip", aPackage.identifier, aVersion ) );

        auto find_pkgver = std::find_if( aPackage.versions.begin(), aPackage.versions.end(),
                                         [&aVersion]( const PACKAGE_VERSION& pv )
                                         {
                                             return pv.version == aVersion;
                                         } );

        if( find_pkgver == aPackage.versions.end() )
        {
            m_reporter->PCMReport( wxString::Format( _( "Version %s of package %s not found!" ),
                                                     aVersion, aPackage.identifier ),
                                   RPT_SEVERITY_ERROR );
            return PCM_TASK_MANAGER::STATUS::FAILED;
        }

        if( !wxDirExists( file_path.GetPath() )
            && !wxFileName::Mkdir( file_path.GetPath(), wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL ) )
        {
            m_reporter->PCMReport( _( "Unable to create download directory!" ),
                                   RPT_SEVERITY_ERROR );
            return PCM_TASK_MANAGER::STATUS::FAILED;
        }

        int code = downloadFile( file_path.GetFullPath(), *find_pkgver->download_url );

        if( code != CURLE_OK )
        {
            // Cleanup after ourselves and exit
            wxRemoveFile( file_path.GetFullPath() );
            return PCM_TASK_MANAGER::STATUS::FAILED;
        }

        PCM_TASK install_task = [aPackage, aVersion, aRepositoryId, file_path, isUpdate, this]()
        {
            return installDownloadedPackage( aPackage, aVersion, aRepositoryId, file_path, isUpdate );
        };

        m_install_queue.push( install_task );

        return PCM_TASK_MANAGER::STATUS::SUCCESS;
    };

    m_download_queue.push( download_task );
    return PCM_TASK_MANAGER::STATUS::SUCCESS;
}


int PCM_TASK_MANAGER::downloadFile( const wxString& aFilePath, const wxString& url )
{
    TRANSFER_CALLBACK callback = [&]( size_t dltotal, size_t dlnow, size_t ultotal, size_t ulnow )
    {
        if( dltotal > 1024 )
            m_reporter->SetDownloadProgress( dlnow, dltotal );
        else
            m_reporter->SetDownloadProgress( 0.0, 0.0 );

        return m_reporter->IsCancelled();
    };

    std::ofstream out( aFilePath.ToUTF8(), std::ofstream::binary );

    KICAD_CURL_EASY curl;
    curl.SetOutputStream( &out );
    curl.SetURL( url.ToUTF8().data() );
    curl.SetFollowRedirects( true );
    curl.SetTransferCallback( callback, 250000L );

    m_reporter->PCMReport( wxString::Format( _( "Downloading package url: '%s'" ), url ),
                           RPT_SEVERITY_INFO );

    int code = curl.Perform();

    out.close();

    uint64_t download_total;

    if( CURLE_OK == curl.GetTransferTotal( download_total ) )
        m_reporter->SetDownloadProgress( download_total, download_total );

    if( code != CURLE_OK && code != CURLE_ABORTED_BY_CALLBACK )
    {
        m_reporter->PCMReport( wxString::Format( _( "Failed to download url %s\n%s" ), url,
                                                 curl.GetErrorText( code ) ),
                               RPT_SEVERITY_ERROR );
    }

    return code;
}


PCM_TASK_MANAGER::STATUS PCM_TASK_MANAGER::installDownloadedPackage( const PCM_PACKAGE& aPackage,
                                                 const wxString&    aVersion,
                                                 const wxString&    aRepositoryId,
                                                 const wxFileName& aFilePath, const bool isUpdate )
{
    auto pkgver = std::find_if( aPackage.versions.begin(), aPackage.versions.end(),
                                [&aVersion]( const PACKAGE_VERSION& pv )
                                {
                                    return pv.version == aVersion;
                                } );

    if( pkgver == aPackage.versions.end() )
    {
        m_reporter->PCMReport( wxString::Format( _( "Version %s of package %s not found!" ),
                                                 aVersion, aPackage.identifier ),
                               RPT_SEVERITY_ERROR );
        return PCM_TASK_MANAGER::STATUS::FAILED;
    }

    const std::optional<wxString>& hash = pkgver->download_sha256;
    bool                             hash_match = true;

    if( hash )
    {
        std::ifstream stream( aFilePath.GetFullPath().fn_str(), std::ios::binary );
        hash_match = m_pcm->VerifyHash( stream, *hash );
    }

    if( !hash_match )
    {
        m_reporter->PCMReport( wxString::Format( _( "Downloaded archive hash for package "
                                                    "%s does not match repository entry. "
                                                    "This may indicate a problem with the "
                                                    "package, if the issue persists "
                                                    "report this to repository maintainers." ),
                                                 aPackage.name ),
                               RPT_SEVERITY_ERROR );
        wxRemoveFile( aFilePath.GetFullPath() );
        return PCM_TASK_MANAGER::STATUS::FAILED;
    }
    else
    {
        m_reporter->PCMReport(
                wxString::Format( _( "Installing package '%s'." ), aPackage.name ),
                RPT_SEVERITY_INFO );

        if( !installArchive( aFilePath.GetFullPath(), aPackage, *pkgver, isUpdate, true ) )
        {
            wxRemoveFile( aFilePath.GetFullPath() );
            return PCM_TASK_MANAGER::STATUS::FAILED;
        }

        m_pcm->MarkInstalled( aPackage, pkgver->version, aRepositoryId );

        std::unique_lock lock( m_changed_package_types_guard );
        m_changed_package_types.insert( aPackage.type );
    }

    wxRemoveFile( aFilePath.GetFullPath() );
    return PCM_TASK_MANAGER::STATUS::SUCCESS;
}


bool PCM_TASK_MANAGER::extract( const wxString& aFilePath, const wxString& aPackageId, const wxString& aStagingPath,
                                FILE_MOVES& aStagedFiles, bool isMultiThreaded )
{
    wxFFileInputStream stream( aFilePath );
    wxZipInputStream   zip( stream );

    wxLogNull no_wx_logging;

    int entries = zip.GetTotalEntries();
    int extracted = 0;

    wxArchiveEntry* entry = zip.GetNextEntry();

    if( !zip.IsOk() )
    {
        m_reporter->PCMReport( _( "Error extracting file!" ), RPT_SEVERITY_ERROR );
        return false;
    }

    // Namespace delimiter changed on disk to allow flat loading of Python modules
    wxString clean_package_id = aPackageId;
    clean_package_id.Replace( '.', '_' );

    for( ; entry; entry = zip.GetNextEntry() )
    {
        wxArrayString path_parts;

        if( !WX_FILENAME::SplitArchiveEntryName( entry->GetName(), path_parts ) )
        {
            m_reporter->PCMReport( wxString::Format( _( "Package archive entry '%s' would be extracted outside "
                                                        "of the package directory." ),
                                                     entry->GetName() ),
                                   RPT_SEVERITY_ERROR );
            return false;
        }

        if( entry->IsDir() || path_parts.size() < 2
            || PCM_PACKAGE_DIRECTORIES.find( path_parts[0] ) == PCM_PACKAGE_DIRECTORIES.end() )
        {
            // Ignore directory entries, files in the root of the archive and files outside of
            // package dirs.
            continue;
        }

        // Transform paths from
        // <PackageRoot>/$folder/$contents
        // To
        // $KICAD7_3RD_PARTY/$folder/$package_id/$contents
        path_parts.Insert( clean_package_id, 1 );

        wxFileName target;

        if( !WX_FILENAME::ResolveArchiveEntryPath( m_pcm->Get3rdPartyPath(), wxJoin( path_parts, '/', (wxChar) 0 ),
                                                   target ) )
        {
            m_reporter->PCMReport( wxString::Format( _( "Package archive entry '%s' would be extracted outside "
                                                        "of the package directory." ),
                                                     entry->GetName() ),
                                   RPT_SEVERITY_ERROR );
            return false;
        }

        // Numbered names keep the plugin scanner from finding a staged plugin.json
        wxString fullname = wxString::Format( wxS( "%s%zu" ), aStagingPath, aStagedFiles.size() );
        aStagedFiles.emplace_back( fullname, target.GetFullPath() );

        wxTempFileOutputStream out( fullname );

        // The size and CRC are only checked when an entry is read to its end
        zip.Read( out );

        if( zip.GetLastError() != wxSTREAM_EOF || !out.IsOk() || !out.Commit() )
        {
            m_reporter->PCMReport( _( "Error extracting file!" ), RPT_SEVERITY_ERROR );
            return false;
        }

#ifndef __WXMSW__
        if( const wxZipEntry* zipEntry = dynamic_cast<const wxZipEntry*>( entry ) )
        {
            int exec = zipEntry->GetMode() & ( wxPOSIX_USER_EXECUTE | wxPOSIX_GROUP_EXECUTE | wxPOSIX_OTHERS_EXECUTE );

            wxStructStat stat;

            if( exec && wxStat( fullname, &stat ) == 0 )
                wxChmod( fullname, stat.st_mode | exec );
        }
#endif

        extracted++;
        m_reporter->SetPackageProgress( extracted, entries );

        if( !isMultiThreaded )
            m_reporter->KeepRefreshing( false );

        if( m_reporter->IsCancelled() )
            break;
    }

    zip.CloseEntry();

    if( m_reporter->IsCancelled() )
    {
        m_reporter->PCMReport( _( "Aborting package installation." ), RPT_SEVERITY_INFO );
        return false;
    }

    // A damaged directory also ends the loop, and an archive without package files installs nothing
    if( zip.GetLastError() != wxSTREAM_EOF || extracted == 0 )
    {
        m_reporter->PCMReport( _( "Error extracting file!" ), RPT_SEVERITY_ERROR );
        return false;
    }

    m_reporter->SetPackageProgress( entries, entries );

    return true;
}


PCM_TASK_MANAGER::STATUS PCM_TASK_MANAGER::InstallFromFile( wxWindow*       aParent,
                                                            const wxString& aFilePath )
{
    wxFFileInputStream stream( aFilePath );

    if( !stream.IsOk() )
    {
        wxLogError( _( "Could not open archive file." ) );
        return PCM_TASK_MANAGER::STATUS::FAILED;
    }

    wxZipInputStream zip( stream );

    if( !zip.IsOk() )
    {
        wxLogError( _( "Invalid archive file format." ) );
        return PCM_TASK_MANAGER::STATUS::FAILED;
    }

    nlohmann::json metadata;

    for( wxArchiveEntry* entry = zip.GetNextEntry(); entry != nullptr; entry = zip.GetNextEntry() )
    {
        // Find and load metadata.json
        if( entry->GetName() != "metadata.json" )
            continue;

        wxStringOutputStream strStream;

        zip.Read( strStream );

        if( zip.GetLastError() == wxSTREAM_EOF )
        {
            try
            {
                metadata = nlohmann::json::parse( strStream.GetString().ToUTF8().data() );
                m_pcm->ValidateJson( metadata );
            }
            catch( const std::exception& e )
            {
                wxLogError( wxString::Format( _( "Unable to parse package metadata:\n\n%s" ),
                                              e.what() ) );
                break;
            }
        }
    }

    if( metadata.empty() )
    {
        wxLogError( _( "Archive does not contain a valid metadata.json file" ) );
        return PCM_TASK_MANAGER::STATUS::FAILED;
    }

    PCM_PACKAGE package = metadata.get<PCM_PACKAGE>();
    PLUGIN_CONTENT_MANAGER::PreparePackage( package );

    if( package.versions.size() != 1 )
    {
        wxLogError( _( "Archive metadata must have a single version defined" ) );
        return PCM_TASK_MANAGER::STATUS::FAILED;
    }

    if( !package.versions[0].compatible
        && wxMessageBox( _( "This package version is incompatible with your KiCad version or "
                            "platform. Are you sure you want to install it anyway?" ),
                         _( "Install package" ), wxICON_EXCLAMATION | wxYES_NO, aParent )
                   != wxYES )
    {
        return PCM_TASK_MANAGER::STATUS::FAILED;
    }

    bool                                      isUpdate = false;
    const std::vector<PCM_INSTALLATION_ENTRY> installed_packages = m_pcm->GetInstalledPackages();

    if( std::find_if( installed_packages.begin(), installed_packages.end(),
                      [&]( const PCM_INSTALLATION_ENTRY& entry )
                      {
                          return entry.package.identifier == package.identifier;
                      } )
        != installed_packages.end() )
    {
        if( wxMessageBox(
                    wxString::Format(
                            _( "Package with identifier %s is already installed. "
                               "Would you like to update it to the version from selected file?" ),
                            package.identifier ),
                    _( "Update package" ), wxICON_EXCLAMATION | wxYES_NO, aParent )
            != wxYES )
            return PCM_TASK_MANAGER::STATUS::INITIALIZED;

        isUpdate = true;
    }

    m_reporter = std::make_unique<DIALOG_PCM_PROGRESS>( aParent, false );
#ifdef __WXMAC__
    m_reporter->ShowWindowModal();
#else
    m_reporter->Show();
#endif

    const bool installed = installArchive( aFilePath, package, package.versions[0], isUpdate, false );

    if( installed )
        m_pcm->MarkInstalled( package, package.versions[0].version, "" );

    m_reporter->SetFinished();
    m_pcm->ShowApiEnablePromptIfNeeded();

    // Keep the reporting dialog open if we failed to install
    m_reporter->KeepRefreshing( !installed && !m_reporter->IsCancelled() );

    m_reporter->Destroy();
    m_reporter.reset();

    aParent->Raise();

    if( !installed )
        return PCM_TASK_MANAGER::STATUS::FAILED;

    std::unique_lock lock( m_changed_package_types_guard );
    m_changed_package_types.insert( package.type );
    return PCM_TASK_MANAGER::STATUS::SUCCESS;
}


bool PCM_TASK_MANAGER::installArchive( const wxString& aFilePath, const PCM_PACKAGE& aPackage,
                                       const PACKAGE_VERSION& aVersion, bool isUpdate, bool isMultiThreaded )
{
    // Staging next to the packages lets files move into place without a copy
    wxFileName staging( m_pcm->Get3rdPartyPath(), "" );
    staging.AppendDir( wxS( "." ) + KIID().AsString() );
    staging.Mkdir( wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL );

    FILE_MOVES staged;

    if( !extract( aFilePath, aPackage.identifier, staging.GetFullPath(), staged, isMultiThreaded ) )
    {
        staging.Rmdir( wxPATH_RMDIR_RECURSIVE );
        return false;
    }

    wxLogNull no_wx_logging;

    // wxRegEx is not CopyConstructible hence the weird choice of forward_list
    std::forward_list<wxRegEx> keep_on_update;

    if( isUpdate )
        compile_keep_on_update_regex( aPackage, aVersion, keep_on_update );

    // Namespace delimiter changed on disk to allow flat loading of Python modules
    wxString clean_package_id = aPackage.identifier;
    clean_package_id.Replace( '.', '_' );

    int path_prefix_len = m_pcm->Get3rdPartyPath().Length();

    std::vector<wxFileName> package_dirs;

    for( const wxString& dir : PCM_PACKAGE_DIRECTORIES )
    {
        wxFileName d( m_pcm->Get3rdPartyPath(), "" );
        d.AppendDir( dir );
        d.AppendDir( clean_package_id );
        package_dirs.push_back( d );
    }

    auto remove_empty_dirs = [&]()
    {
        for( const wxFileName& d : package_dirs )
            d.Rmdir( wxPATH_RMDIR_FULL );
    };

    FILE_MOVES moved;

    auto move_file = [&]( const wxString& aFrom, const wxString& aTo ) -> bool
    {
        if( wxFileExists( aTo ) )
            return false;

        wxFileName::Mkdir( wxPathOnly( aTo ), wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL );

        // A locked file can be copied but not removed, and wxRenameFile calls that a success
        if( !wxRenameFile( aFrom, aTo, false ) || wxFileExists( aFrom ) )
        {
            wxRemoveFile( aTo );
            m_reporter->PCMReport( wxString::Format( _( "Failed to move file '%s' to '%s'." ), aFrom, aTo ),
                                   RPT_SEVERITY_ERROR );
            return false;
        }

        moved.emplace_back( aFrom, aTo );
        return true;
    };

    auto back_up = [&]( const wxString& aFile ) -> bool
    {
        return move_file( aFile, wxString::Format( wxS( "%sold%zu" ), staging.GetFullPath(), moved.size() ) );
    };

    auto replace_files = [&]() -> bool
    {
        if( isUpdate )
        {
            wxArrayString files;

            for( const wxFileName& d : package_dirs )
                wxDir::GetAllFiles( d.GetFullPath(), &files, wxEmptyString, wxDIR_DEFAULT | wxDIR_NO_FOLLOW );

            for( const wxString& file : files )
            {
                wxString relative = file.Mid( path_prefix_len );
                relative.Replace( "\\", "/" );

                bool keep = std::any_of( keep_on_update.begin(), keep_on_update.end(),
                                         [&]( const wxRegEx& re )
                                         {
                                             return re.Matches( relative );
                                         } );

                if( !keep && !back_up( file ) )
                    return false;
            }

            remove_empty_dirs();
        }

        for( const auto& [from, to] : staged )
        {
            if( ( wxFileExists( to ) && !back_up( to ) ) || !move_file( from, to ) )
                return false;
        }

        return true;
    };

    const bool installed = replace_files();
    bool       restored = true;

    if( !installed )
    {
        bool prune = true;

        for( auto it = moved.rbegin(); it != moved.rend(); ++it )
        {
            const auto& [from, to] = *it;

            if( from.StartsWith( staging.GetFullPath() ) )
            {
                wxRemoveFile( to );
                prune = true;
                continue;
            }

            // A directory of the new version can have the name of an old file
            if( prune )
                remove_empty_dirs();

            prune = false;

            wxFileName::Mkdir( wxPathOnly( from ), wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL );

            if( !wxRenameFile( to, from, false ) )
            {
                m_reporter->PCMReport( wxString::Format( _( "Failed to move file '%s' to '%s'." ), to, from ),
                                       RPT_SEVERITY_ERROR );
                restored = false;
            }
        }

        remove_empty_dirs();
    }

    // The staging directory holds the only copy of a file that could not be restored
    if( restored )
        staging.Rmdir( wxPATH_RMDIR_RECURSIVE );

    return installed;
}


void PCM_TASK_MANAGER::deletePackageDirectories( const wxString& aPackageId )
{
    // Namespace delimiter changed on disk to allow flat loading of Python modules
    wxString clean_package_id = aPackageId;
    clean_package_id.Replace( '.', '_' );

    for( const wxString& dir : PCM_PACKAGE_DIRECTORIES )
    {
        wxFileName d( m_pcm->Get3rdPartyPath(), "" );
        d.AppendDir( dir );
        d.AppendDir( clean_package_id );

        if( !d.DirExists() )
            continue;

        m_reporter->PCMReport( wxString::Format( _( "Removing directory %s" ), d.GetPath() ),
                               RPT_SEVERITY_INFO );

        if( !d.Rmdir( wxPATH_RMDIR_RECURSIVE ) )
        {
            m_reporter->PCMReport(
                    wxString::Format( _( "Failed to remove directory %s" ), d.GetPath() ),
                    RPT_SEVERITY_ERROR );
        }
    }
}


PCM_TASK_MANAGER::STATUS PCM_TASK_MANAGER::Uninstall( const PCM_PACKAGE& aPackage )
{
    PCM_TASK task = [aPackage, this]
    {
        deletePackageDirectories( aPackage.identifier );

        m_pcm->MarkUninstalled( aPackage );

        std::unique_lock lock( m_changed_package_types_guard );
        m_changed_package_types.insert( aPackage.type );

        m_reporter->PCMReport(
                wxString::Format( _( "Package %s uninstalled" ), aPackage.name ),
                RPT_SEVERITY_INFO );
        return PCM_TASK_MANAGER::STATUS::SUCCESS;
    };

    m_install_queue.push( task );
    return PCM_TASK_MANAGER::STATUS::SUCCESS;
}


void PCM_TASK_MANAGER::RunQueue( wxWindow* aParent )
{
    m_reporter = std::make_unique<DIALOG_PCM_PROGRESS>( aParent );

    m_reporter->SetNumPhases( m_download_queue.size() + m_install_queue.size() );
#ifdef __WXMAC__
    m_reporter->ShowWindowModal();
#else
    m_reporter->Show();
#endif

    wxSafeYield();

    std::mutex              mutex;
    std::condition_variable condvar;
    bool                    download_complete = false;
    int                     count_tasks = 0;
    int                     count_failed_tasks = 0;
    int                     count_success_tasks = 0;

    std::thread download_thread(
            [&]()
            {
                while( !m_download_queue.empty() && !m_reporter->IsCancelled() )
                {
                    PCM_TASK task;
                    m_download_queue.pop( task );
                    PCM_TASK_MANAGER::STATUS task_status = task();

                    count_tasks++;

                    if( task_status == PCM_TASK_MANAGER::STATUS::SUCCESS )
                        count_success_tasks++;
                    else if( task_status != PCM_TASK_MANAGER::STATUS::INITIALIZED )
                        count_failed_tasks++;

                    m_reporter->AdvancePhase();

                    condvar.notify_all();
                }

                std::unique_lock<std::mutex> lock( mutex );
                download_complete = true;
                condvar.notify_all();
            } );

    std::thread install_thread(
            [&]()
            {
                std::unique_lock<std::mutex> lock( mutex );

                do
                {
                    condvar.wait( lock,
                                  [&]()
                                  {
                                      return download_complete || !m_install_queue.empty()
                                             || m_reporter->IsCancelled();
                                  } );

                    lock.unlock();

                    while( !m_install_queue.empty() && !m_reporter->IsCancelled() )
                    {
                        PCM_TASK task;
                        m_install_queue.pop( task );
                        PCM_TASK_MANAGER::STATUS task_status = task();

                        count_tasks++;

                        if( task_status == PCM_TASK_MANAGER::STATUS::SUCCESS )
                            count_success_tasks++;
                        else if( task_status != PCM_TASK_MANAGER::STATUS::INITIALIZED )
                            count_failed_tasks++;

                        m_reporter->AdvancePhase();
                    }

                    lock.lock();

                } while( ( !m_install_queue.empty() || !download_complete )
                         && !m_reporter->IsCancelled() );

                if( count_failed_tasks != 0 )
                {
                    m_reporter->PCMReport(
                            wxString::Format( _( "%d out of %d operations failed." ), count_failed_tasks, count_tasks ),
                            RPT_SEVERITY_INFO );
                }
                else
                {
                    if( count_success_tasks == count_tasks )
                    {
                        m_reporter->PCMReport( _( "All operations completed successfully." ), RPT_SEVERITY_INFO );
                    }
                    else
                    {
                        m_reporter->PCMReport(
                                wxString::Format( _( "%d out of %d operations were initialized but not successful." ),
                                                    count_tasks - count_success_tasks, count_tasks ),
                                RPT_SEVERITY_INFO );
                    }
                }

                m_reporter->SetFinished();
            } );

    m_reporter->KeepRefreshing( true );

    download_thread.join();
    install_thread.join();

    // Show deferred API enable prompt when threads are done
    m_pcm->ShowApiEnablePromptIfNeeded();

    // Destroy the reporter only after the threads joined
    // Incase the reporter terminated due to cancellation
    m_reporter->Destroy();
    m_reporter.reset();

    aParent->Raise();
}
