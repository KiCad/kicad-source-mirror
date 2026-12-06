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
 * along with this program; if not, you may find one here:
 * http://www.gnu.org/licenses/old-licenses/gpl-2.0.html
 * or you may search the http://www.gnu.org website for the version 2 license,
 * or you may write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA
 */

#include <mdw/mdw_backend_supervisor.h>
#include <mdw/mdw_proto_convert.h>

#include <git/git_config_handler.h>
#include <git/kigit_platform.h>
#include <kiid.h>
#include <trace_helpers.h>

#include <wx/filename.h>
#include <wx/log.h>
#include <wx/utils.h>

#include <nng/nng.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined( __unix__ ) || defined( __APPLE__ )
#include <cerrno>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#elif defined( _WIN32 )
#include <windows.h>

// MinGW headers hide it unless the build targets Windows 10
#ifndef PROC_THREAD_ATTRIBUTE_JOB_LIST
#define PROC_THREAD_ATTRIBUTE_JOB_LIST ProcThreadAttributeValue( 13, FALSE, TRUE, FALSE )
#endif
#endif


/// The restart policy counts attempts on a monotonic clock, so wall-clock jumps
/// cannot make a crash loop look like an idle backend
static std::int64_t monotonicNowMs()
{
    using namespace std::chrono;

    return duration_cast<milliseconds>( steady_clock::now().time_since_epoch() ).count();
}


MDW_BACKEND_SUPERVISOR::MDW_BACKEND_SUPERVISOR( const MDW_BACKEND_MANIFEST& aManifest,
                                                const MDW_BACKEND_CONTEXT& aContext ) :
        m_manifest( aManifest ),
        m_context( aContext )
{
#if defined( _WIN32 )
    // The job closes with the last handle to it, a crash included, and kills the backend instead of orphaning it
    m_job = CreateJobObjectW( nullptr, nullptr );

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;

    if( m_job && !SetInformationJobObject( m_job, JobObjectExtendedLimitInformation, &limits, sizeof( limits ) ) )
    {
        CloseHandle( m_job );
        m_job = nullptr;
    }
#endif
}


MDW_BACKEND_SUPERVISOR::~MDW_BACKEND_SUPERVISOR()
{
    Shutdown();

#if defined( _WIN32 )
    // A child that outlived Shutdown() ends with the job
    if( m_process )
        CloseHandle( m_process );

    if( m_job )
        CloseHandle( m_job );

    // Its pipes are not files, so the directory can go before the child does
    if( !m_runtimeDir.IsEmpty() )
        wxFileName::Rmdir( m_runtimeDir, wxPATH_RMDIR_RECURSIVE );
#endif
}


/// True when an ipc:// url fits the platform's socket address, about 104 bytes on macOS and 108 on Linux, and
/// NNG_MAXADDRLEN for a Windows named pipe
static bool ipcUrlFits( const wxString& aUrl )
{
#if defined( __unix__ ) || defined( __APPLE__ )
    // sun_path also holds the terminating NUL
    const size_t limit = sizeof( sockaddr_un::sun_path );
#else
    const size_t limit = NNG_MAXADDRLEN;
#endif

    const wxString prefix = wxS( "ipc://" );
    const size_t   pathBytes = aUrl.Mid( prefix.length() ).utf8_string().size();

    return aUrl.StartsWith( prefix ) && pathBytes < limit;
}


/// The directory under which each spawn gets its private socket directory
static wxString runtimeRoot()
{
#if defined( __unix__ ) || defined( __APPLE__ )
    wxString dir;

    if( !wxGetEnv( wxS( "XDG_RUNTIME_DIR" ), &dir ) || dir.IsEmpty() )
    {
        // The temp dir on macOS is long enough on its own to overflow sun_path, so use a
        // per-user directory under /tmp that only this user can enter
        dir = wxString::Format( wxS( "/tmp/kicad-mdw-%lu" ), static_cast<unsigned long>( getuid() ) );

        if( mkdir( dir.utf8_string().c_str(), 0700 ) != 0 && errno != EEXIST )
            return wxEmptyString;
    }

    struct stat st;

    // Another user could have created it first, or pointed the environment at it, to hijack the sockets
    if( lstat( dir.utf8_string().c_str(), &st ) != 0 || !S_ISDIR( st.st_mode ) || st.st_uid != getuid()
        || ( st.st_mode & 077 ) != 0 )
    {
        return wxEmptyString;
    }

    return dir;
#else
    return wxFileName::GetTempDir();
#endif
}


#if defined( _WIN32 )
/// aArg quoted so the child's C runtime reads it back unchanged
static wxString quoteArgument( const wxString& aArg )
{
    wxString quoted = wxS( "\"" );
    size_t   slashes = 0;

    for( wxUniChar c : aArg )
    {
        if( c == '\\' )
        {
            ++slashes;
            continue;
        }

        // Backslashes escape only before a quote, which needs one more of its own
        quoted.Append( '\\', c == '"' ? 2 * slashes + 1 : slashes );
        quoted += c;
        slashes = 0;
    }

    // Doubled so the closing quote is not escaped
    quoted.Append( '\\', 2 * slashes );
    quoted += '"';

    return quoted;
}
#endif


/// Launch a child in aDir, when set, without wxExecute, which may only run on the main thread while every
/// launch and restart happens on a worker. Returns the pid, or 0 on failure. On Windows the child runs
/// in aJob and aProcess receives its handle, which the caller must close
static long spawnDetached( const std::vector<wxString>& aArgv, const wxEnvVariableHashMap& aEnv, const wxString& aDir,
                           void* aJob, void*& aProcess )
{
    aProcess = nullptr;

#if defined( __unix__ ) || defined( __APPLE__ )
    std::vector<std::string> argStrings;
    std::vector<std::string> envStrings;
    const std::string        dir = aDir.utf8_string();

    for( const wxString& arg : aArgv )
        argStrings.push_back( arg.utf8_string() );

    for( const auto& [name, value] : aEnv )
        envStrings.push_back( ( name + wxS( "=" ) + value ).utf8_string() );

    // Everything the child touches is built before fork, which leaves it only
    // async-signal-safe calls in a multithreaded parent
    std::vector<char*> argvPtrs;
    std::vector<char*> envPtrs;

    for( std::string& arg : argStrings )
        argvPtrs.push_back( arg.data() );

    for( std::string& var : envStrings )
        envPtrs.push_back( var.data() );

    argvPtrs.push_back( nullptr );
    envPtrs.push_back( nullptr );

    struct rlimit limits;
    int           maxFd = 1024;

    if( getrlimit( RLIMIT_NOFILE, &limits ) == 0 && limits.rlim_cur != RLIM_INFINITY )
        maxFd = static_cast<int>( std::min<rlim_t>( limits.rlim_cur, 1 << 20 ) );

    pid_t pid = fork();

    if( pid == 0 )
    {
        // The child must not inherit the parent's sockets and files
        for( int fd = 3; fd < maxFd; ++fd )
            close( fd );

        if( !dir.empty() && chdir( dir.c_str() ) != 0 )
            _exit( 127 );

        execve( argvPtrs[0], argvPtrs.data(), envPtrs.data() );
        _exit( 127 );
    }

    return pid > 0 ? static_cast<long>( pid ) : 0;
#elif defined( _WIN32 )
    wxString commandLine;

    for( const wxString& arg : aArgv )
    {
        if( !commandLine.IsEmpty() )
            commandLine += wxS( " " );

        commandLine += quoteArgument( arg );
    }

    std::vector<wxString> names;

    for( const auto& [name, value] : aEnv )
        names.push_back( name );

    // CreateProcessW requires the block sorted case-insensitively by name
    std::sort( names.begin(), names.end(),
               []( const wxString& aLhs, const wxString& aRhs )
               {
                   return aLhs.CmpNoCase( aRhs ) < 0;
               } );

    std::wstring envBlock;

    for( const wxString& name : names )
    {
        envBlock += ( name + wxS( "=" ) + aEnv.find( name )->second ).ToStdWstring();
        envBlock.push_back( L'\0' );
    }

    envBlock.push_back( L'\0' );

    // A backend outside the job would outlive a crashed KiCad
    if( !aJob )
        return 0;

    SIZE_T attributeBytes = 0;
    InitializeProcThreadAttributeList( nullptr, 1, 0, &attributeBytes );

    std::vector<char>            attributeStorage( attributeBytes );
    LPPROC_THREAD_ATTRIBUTE_LIST attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>( attributeStorage.data() );

    if( !InitializeProcThreadAttributeList( attributes, 1, 0, &attributeBytes ) )
        return 0;

    std::wstring        cmd = commandLine.ToStdWstring();
    std::wstring        dir = aDir.ToStdWstring();
    HANDLE              job = aJob;
    STARTUPINFOEXW      startup = {};
    PROCESS_INFORMATION info = {};

    startup.StartupInfo.cb = sizeof( startup );
    startup.lpAttributeList = attributes;

    // Born in the job, so a KiCad exit at any moment takes the backend with it
    bool created =
            UpdateProcThreadAttribute( attributes, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job, sizeof( job ), nullptr,
                                       nullptr )
            && CreateProcessW( nullptr, cmd.data(), nullptr, nullptr, FALSE,
                               CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
                               envBlock.data(), dir.empty() ? nullptr : dir.c_str(), &startup.StartupInfo, &info );
    DWORD error = created ? ERROR_SUCCESS : GetLastError();

    DeleteProcThreadAttributeList( attributes );

    if( !created )
    {
        wxLogTrace( traceMdw, wxS( "MDW backend could not start in its job (error %lu)" ), error );
        return 0;
    }

    CloseHandle( info.hThread );
    aProcess = info.hProcess;
    return static_cast<long>( info.dwProcessId );
#else
    return 0;
#endif
}


bool MDW_BACKEND_SUPERVISOR::makeRuntimeDir()
{
    const wxString root = runtimeRoot();

    if( root.IsEmpty() )
    {
        wxLogTrace( traceMdw, wxS( "MDW supervisor has no private runtime directory" ) );
        return false;
    }

    // Eight hex digits keep the socket paths short, and Mkdir refuses a name already taken
    wxString token = KIID().AsString();
    wxFileName dir;

    for( int attempt = 0; attempt < 8 && dir.GetPath().IsEmpty(); ++attempt )
    {
        wxFileName candidate( root, wxEmptyString );
        candidate.AppendDir( KIID().AsString().Left( 8 ) );

        if( candidate.Mkdir( 0700 ) )
            dir = candidate;
    }

    if( dir.GetPath().IsEmpty() )
    {
        wxLogTrace( traceMdw, wxS( "MDW supervisor could not create a runtime dir under %s" ), root );
        return false;
    }

    {
        std::lock_guard<std::mutex> lock( m_backendMutex );
        m_runtimeDir = dir.GetPath();

#if defined( _WIN32 )
        static std::atomic<unsigned long> spawns{ 0 };
        m_spawnSerial = ++spawns;
#endif
    }

    m_channelToken = token;
    m_controlUrl = IpcUrl( wxS( "control.sock" ) );

    // control.sock is the longest name the session places in this directory
    if( !ipcUrlFits( m_controlUrl ) )
    {
        wxLogTrace( traceMdw, wxS( "MDW runtime dir %s is too long for a socket path" ), m_runtimeDir );
        terminateProcess();
        return false;
    }

    return true;
}


bool MDW_BACKEND_SUPERVISOR::spawnProcess()
{
    // A child that outlived its kill still owns the handle and directory a new spawn would overwrite
    if( !reapSurvivor() )
    {
        wxLogTrace( traceMdw, wxS( "MDW backend %ld still running; not starting another" ), m_pid );
        return false;
    }

    // A relative program would be found from whatever folder the child starts in
    if( m_manifest.command.empty() || !MdwIsAbsolutePath( m_manifest.command.front() ) )
    {
        wxLogTrace( traceMdw, wxS( "MDW manifest %s names no absolute program" ), m_manifest.backend_id );
        return false;
    }

    if( !makeRuntimeDir() )
        return false;

    wxString eventsUrl = IpcUrl( wxS( "events.sock" ) );

    std::vector<wxString> argv = m_manifest.command;

    argv.insert( argv.end(),
                 { wxS( "--kicad-mdw" ), wxS( "--control" ), m_controlUrl, wxS( "--events" ), eventsUrl,
                   wxS( "--parent-pid" ), wxString::Format( wxS( "%ld" ), static_cast<long>( wxGetProcessId() ) ) } );

    // The channel token travels in the environment, never on the command line
    wxEnvVariableHashMap env;
    wxGetEnvMap( &env );
    env[wxS( "KICAD_MDW_TOKEN" )] = m_channelToken;

    m_pid = spawnDetached( argv, env, m_manifest.working_dir, m_job, m_process );

    if( m_pid <= 0 )
    {
        wxLogTrace( traceMdw, wxS( "MDW supervisor failed to launch %s" ), m_manifest.command.front() );
        return false;
    }

    return true;
}


std::shared_ptr<MDW_BACKEND> MDW_BACKEND_SUPERVISOR::Backend() const
{
    std::lock_guard<std::mutex> lock( m_backendMutex );
    return m_backend;
}


wxString MDW_BACKEND_SUPERVISOR::IpcUrl( const wxString& aSocketName ) const
{
    std::lock_guard<std::mutex> lock( m_backendMutex );

    if( m_runtimeDir.IsEmpty() )
        return wxEmptyString;

#if defined( _WIN32 )
    // %TEMP% can exceed NNG's limit or the ANSI code page of the backend's argv, so it stays out of the name
    // The pid and serial make the name unique and the random leaf keeps it from being guessed
    return wxString::Format( wxS( "ipc://kicad-mdw-%ld-%lu-%s-%s" ), static_cast<long>( wxGetProcessId() ),
                             m_spawnSerial, m_runtimeDir.AfterLast( wxFileName::GetPathSeparator() ), aSocketName );
#else
    return wxS( "ipc://" ) + m_runtimeDir + wxFileName::GetPathSeparator() + aSocketName;
#endif
}


std::shared_ptr<MDW_BACKEND> MDW_BACKEND_SUPERVISOR::exchangeBackend( std::shared_ptr<MDW_BACKEND> aBackend )
{
    std::lock_guard<std::mutex> lock( m_backendMutex );
    std::swap( m_backend, aBackend );
    return aBackend;
}


MDW_RESULT MDW_BACKEND_SUPERVISOR::Launch( int aHandshakeTimeoutMs )
{
    m_shutdownRequested = false;

    const wxString   name = m_manifest.display_name.IsEmpty() ? m_manifest.backend_id : m_manifest.display_name;
    const MDW_RESULT notStarted =
            MDW_RESULT::Fail( MDW_ERROR_CODE::NETWORK, wxString::Format( _( "%s could not be started." ), name ) );

    if( !spawnProcess() )
        return notStarted;

    auto              backend = std::make_shared<MDW_BACKEND>( m_controlUrl.utf8_string(), m_channelToken );
    kicad::mdw::Hello hello = makeHello();
    backend->SetOutcomeHook( outcomeHook() );
    backend->SetBoundServer( m_manifest.server_scheme, m_manifest.binds_project_repository
                                                               && m_context.role == kicad::mdw::BR_PROJECT
                                                               && !m_context.projectPath.IsEmpty() );

    if( !backend->Start() )
    {
        terminateProcess();
        return notStarted;
    }

    bool       answered = false;
    MDW_RESULT handshake = backend->Handshake( hello, aHandshakeTimeoutMs, &answered );

    if( !handshake.IsOk() )
    {
        wxLogTrace( traceMdw, wxS( "MDW handshake with %s failed" ), m_manifest.backend_id );
        backend->Stop();
        terminateProcess();

        // A backend that never answered the Hello never started, whatever ended the wait
        // A cancel made here stays one, for the caller that asked for it
        if( !answered )
            return handshake.error == MDW_ERROR_CODE::CANCELLED ? handshake : notStarted;

        // A backend that refused to start has no operation outcome for a caller to act on
        const wxString& why = handshake.message.IsEmpty() ? notStarted.message : handshake.message;
        MDW_RESULT      refused = MDW_RESULT::Fail( MDW_ERROR_CODE::NETWORK, why );

        refused.detail = handshake.detail;
        return refused;
    }

    // Published only once usable, so no other thread sees a half-started backend
    exchangeBackend( std::move( backend ) );
    m_online.store( true );

    return handshake;
}


kicad::mdw::Hello MDW_BACKEND_SUPERVISOR::makeHello()
{
    kicad::mdw::Hello hello;
    hello.mutable_workspace()->set_workspace_id( MdwToUtf8( m_context.workspaceId ) );
    hello.mutable_workspace()->set_locator( MdwToUtf8( m_context.locator ) );
    hello.mutable_workspace()->set_role( m_context.role );
    hello.mutable_workspace()->set_login_endpoint( MdwToUtf8( m_context.loginEndpoint ) );

    if( !m_context.projectPath.IsEmpty() )
        hello.mutable_workspace()->set_local_root( MdwToUtf8( wxFileName( m_context.projectPath ).GetPath() ) );

    // The repository's own author is read by the backend, so Set Author applies without a restart
    COMMON_SETTINGS::GIT preference{};
    preference.useDefaultAuthor = true;

    if( auto& getPreference = KIGIT::PlatformServices().getAuthorPreference )
        preference = getPreference();

    GitUserConfig local;
    GitUserConfig global;
    KIGIT::ReadAuthorConfig( nullptr, local, global );

    GitUserConfig author = KIGIT::ResolveAuthor( preference, GitUserConfig(), global );

    if( author.hasName || author.hasEmail )
    {
        hello.mutable_author()->set_display_name( MdwToUtf8( author.authorName ) );
        hello.mutable_author()->set_email( MdwToUtf8( author.authorEmail ) );
    }

    return hello;
}


void MDW_BACKEND_SUPERVISOR::SetOutcomeListener( MDW_OUTCOME_HOOK aListener )
{
    std::lock_guard<std::mutex> lock( m_outcomeRelay->mutex );
    m_outcomeRelay->listener = std::move( aListener );
}


MDW_OUTCOME_HOOK MDW_BACKEND_SUPERVISOR::outcomeHook() const
{
    return [relay = m_outcomeRelay]( const MDW_RESULT& aResult, MDW_SEND_ORDER aSent )
    {
        // Held while the listener runs, so clearing it waits for this delivery to finish
        std::lock_guard<std::mutex> lock( relay->mutex );

        if( relay->listener )
            relay->listener( aResult, aSent );
    };
}


bool MDW_BACKEND_SUPERVISOR::Ping( int aTimeoutMs )
{
    std::shared_ptr<MDW_BACKEND> backend = Backend();

    if( !backend )
        return false;

    bool alive = backend->Ping( aTimeoutMs );
    m_online.store( alive );

    return alive;
}


void MDW_BACKEND_SUPERVISOR::awaitExit( const std::vector<MDW_BACKEND_SUPERVISOR*>& aSupervisors,
                                        std::chrono::milliseconds                   aTimeout )
{
    const auto deadline = std::chrono::steady_clock::now() + aTimeout;

    while( true )
    {
        bool running = false;

        // Reaped rather than probed, as an exited child stays a zombie that still looks alive until reaped
        for( MDW_BACKEND_SUPERVISOR* supervisor : aSupervisors )
            running |= supervisor->m_pid > 0 && !supervisor->reapIfExited();

        if( !running || std::chrono::steady_clock::now() >= deadline )
            return;

        std::this_thread::sleep_for( std::chrono::milliseconds( 10 ) );
    }
}


void MDW_BACKEND_SUPERVISOR::terminateAll( const std::vector<MDW_BACKEND_SUPERVISOR*>& aSupervisors )
{
#if defined( __unix__ ) || defined( __APPLE__ )
    for( MDW_BACKEND_SUPERVISOR* supervisor : aSupervisors )
    {
        if( supervisor->m_pid > 0 && !supervisor->reapIfExited() )
            wxKill( supervisor->m_pid, wxSIGTERM );
    }

    awaitExit( aSupervisors, std::chrono::seconds( 3 ) );

    for( MDW_BACKEND_SUPERVISOR* supervisor : aSupervisors )
    {
        if( supervisor->m_pid > 0 )
        {
            wxKill( supervisor->m_pid, wxSIGKILL );

            int status = 0;

            while( waitpid( static_cast<pid_t>( supervisor->m_pid ), &status, 0 ) < 0 && errno == EINTR )
                ;

            supervisor->m_pid = 0;
        }
    }
#elif defined( _WIN32 )
    // A windowless backend never sees wxKill's soft close, so waiting on one would only delay the hard kill
    for( MDW_BACKEND_SUPERVISOR* supervisor : aSupervisors )
    {
        if( supervisor->m_pid > 0 && !supervisor->reapIfExited() )
            TerminateProcess( supervisor->m_process, 1 );
    }

    // One wait for all of them, so several stuck backends cost no more than one
    awaitExit( aSupervisors, std::chrono::seconds( 2 ) );
#endif

    for( MDW_BACKEND_SUPERVISOR* supervisor : aSupervisors )
    {
        // Kept until its exit is seen, so its handle and directory are cleaned up later rather than forgotten
        if( supervisor->m_pid > 0 )
        {
            wxLogTrace( traceMdw, wxS( "MDW backend %ld outlived its kill" ), supervisor->m_pid );
            continue;
        }

        // Each spawn mints its own directory, so the old one only holds dead sockets
        wxString dir;

        {
            std::lock_guard<std::mutex> lock( supervisor->m_backendMutex );
            std::swap( dir, supervisor->m_runtimeDir );
        }

        if( !dir.IsEmpty() )
            wxFileName::Rmdir( dir, wxPATH_RMDIR_RECURSIVE );
    }
}


void MDW_BACKEND_SUPERVISOR::ShutdownAll( const std::vector<MDW_BACKEND_SUPERVISOR*>& aSupervisors )
{
    const std::chrono::milliseconds           byeGrace( 2000 );
    std::vector<MDW_BACKEND_SUPERVISOR*>      stopping;
    std::vector<MDW_BACKEND_SUPERVISOR*>      asked;
    std::vector<std::shared_ptr<MDW_BACKEND>> backends;

    for( MDW_BACKEND_SUPERVISOR* supervisor : aSupervisors )
    {
        // A child that outlived the first kill would cost another full wait on every later call
        if( std::exchange( supervisor->m_shutdownRequested, true ) )
        {
            // One that has exited since leaves its handle and directory to clean up without a wait
            supervisor->reapSurvivor();
            continue;
        }

        stopping.push_back( supervisor );
        supervisor->m_online.store( false );

        if( std::shared_ptr<MDW_BACKEND> backend = supervisor->exchangeBackend( nullptr ) )
        {
            backend->Bye( static_cast<int>( byeGrace.count() ) );
            backends.push_back( std::move( backend ) );
            asked.push_back( supervisor );
        }
    }

    // Every backend has its Bye before any is waited on, so they exit together
#if defined( _WIN32 )
    // No soft kill follows on Windows, so this wait keeps the time one gave a backend finishing its cleanup
    awaitExit( asked, byeGrace + std::chrono::seconds( 3 ) );
#else
    awaitExit( asked, byeGrace );
#endif

    // Not sooner, since stopping the transport aborts a Bye still in flight
    for( std::shared_ptr<MDW_BACKEND>& backend : backends )
        backend->Stop();

    terminateAll( stopping );
}


bool MDW_BACKEND_SUPERVISOR::reapSurvivor()
{
    if( m_pid > 0 && !reapIfExited() )
        return false;

    terminateProcess();
    return true;
}


bool MDW_BACKEND_SUPERVISOR::reapIfExited()
{
    if( m_pid <= 0 )
        return false;

#if defined( __unix__ ) || defined( __APPLE__ )
    int   status = 0;
    pid_t reaped = waitpid( static_cast<pid_t>( m_pid ), &status, WNOHANG );

    // Zero means still running and EINTR says nothing, so only a reaped child or the ECHILD of one
    // reaped elsewhere counts as gone
    if( reaped == 0 || ( reaped < 0 && errno != ECHILD ) )
        return false;
#elif defined( _WIN32 )
    if( WaitForSingleObject( m_process, 0 ) != WAIT_OBJECT_0 )
        return false;

    CloseHandle( m_process );
    m_process = nullptr;
#endif

    m_pid = 0;

    return true;
}


bool MDW_BACKEND_SUPERVISOR::CrashDetected()
{
    if( m_shutdownRequested || !reapIfExited() )
        return false;

    m_online.store( false );

    wxLogTrace( traceMdw, wxS( "MDW backend %s exited without being asked to" ), m_manifest.backend_id );

    return true;
}


bool MDW_BACKEND_SUPERVISOR::Restart( int aHandshakeTimeoutMs )
{
    if( m_gaveUp || m_shutdownRequested )
        return false;

    int delay = m_restartPolicy.NextDelayMs( monotonicNowMs() );

    if( delay < 0 )
    {
        m_gaveUp = true;
        m_online.store( false );

        wxLogTrace( traceMdw, wxS( "MDW backend %s restarted too often; leaving it offline" ), m_manifest.backend_id );

        return false;
    }

    // No Bye, since the dead process cannot answer it
    m_online.store( false );

    if( std::shared_ptr<MDW_BACKEND> backend = exchangeBackend( nullptr ) )
        backend->Stop();

    if( delay > 0 )
        std::this_thread::sleep_for( std::chrono::milliseconds( delay ) );

    terminateProcess();

    return Launch( aHandshakeTimeoutMs ).IsOk();
}
