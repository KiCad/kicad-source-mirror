/*
* This program source code file is part of KiCad, a free EDA CAD application.
*
* Copyright (C) 2020 Mark Roszko <mark.roszko@gmail.com>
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

#include <kiplatform/app.h>

#include <pthread.h>
#include <unistd.h>

#include <libproc.h>
#include <sys/proc_info.h>

#import <ApplicationServices/ApplicationServices.h>
#import <CoreGraphics/CoreGraphics.h>

#include <wx/string.h>
#include <wx/sysopt.h>


bool KIPLATFORM::APP::Init()
{
    // KiCad relies on showing the file type selector in a few places; force it to be shown
    wxSystemOptions::SetOption( wxS( "osx.openfiledialog.always-show-types" ), 1 );
    return true;
}


void KIPLATFORM::APP::EnableDarkMode( bool aForce )
{
}


bool KIPLATFORM::APP::AttachConsole( bool aTryAlloc )
{
    // Not implemented on this platform
    return true;
}


bool KIPLATFORM::APP::RegisterApplicationRestart( const wxString& aCommandLine )
{
    // Not implemented on this platform
    return true;
}


bool KIPLATFORM::APP::UnregisterApplicationRestart()
{
    // Not implemented on this platform
    return true;
}


bool KIPLATFORM::APP::SupportsShutdownBlockReason()
{
    return false;
}


void KIPLATFORM::APP::RemoveShutdownBlockReason( wxWindow* aWindow )
{
}


void KIPLATFORM::APP::SetShutdownBlockReason( wxWindow* aWindow, const wxString& aReason )
{
}


void KIPLATFORM::APP::ForceTimerMessagesToBeCreatedIfNecessary()
{
}


void KIPLATFORM::APP::AddDynamicLibrarySearchPath( const wxString& aPath )
{
}


/**
 * Returns true if aPid is aRootPid or is a descendant of aRootPid.
 */
static bool isProcessInTree( pid_t aPid, pid_t aRootPid )
{
    pid_t current = aPid;

    for( int depth = 0; depth < 64 && current > 1; ++depth )
    {
        if( current == aRootPid )
            return true;

        struct proc_bsdinfo info = {};

        if( proc_pidinfo( current, PROC_PIDTBSDINFO, 0, &info, sizeof( info ) )
            != static_cast<int>( sizeof( info ) ) )
        {
            return false;
        }

        current = static_cast<pid_t>( info.pbi_ppid );
    }

    return false;
}


/**
 * Finds the PID of a process in the tree rooted at aRootPid that owns a visible on-screen window.
 */
static pid_t findWindowOwnerPid( long aRootPid )
{
    if( aRootPid <= 0 )
        return 0;

    CFArrayRef windows = CGWindowListCopyWindowInfo(
            kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
            kCGNullWindowID );

    if( !windows )
        return 0;

    pid_t found = 0;

    for( CFIndex i = 0; i < CFArrayGetCount( windows ); ++i )
    {
        CFDictionaryRef info =
                static_cast<CFDictionaryRef>( CFArrayGetValueAtIndex( windows, i ) );

        CFNumberRef ownerPid =
                static_cast<CFNumberRef>( CFDictionaryGetValue( info, kCGWindowOwnerPID ) );
        long pid = 0;

        if( !ownerPid || !CFNumberGetValue( ownerPid, kCFNumberLongType, &pid ) || pid <= 0 )
            continue;

        CFNumberRef alphaRef =
                static_cast<CFNumberRef>( CFDictionaryGetValue( info, kCGWindowAlpha ) );
        double alpha = 1.0;

        if( alphaRef && CFNumberGetValue( alphaRef, kCFNumberDoubleType, &alpha ) && alpha <= 0.0 )
            continue;

        CFDictionaryRef boundsRef =
                static_cast<CFDictionaryRef>( CFDictionaryGetValue( info, kCGWindowBounds ) );
        CGRect bounds = CGRectZero;

        if( boundsRef && CGRectMakeWithDictionaryRepresentation( boundsRef, &bounds )
            && ( bounds.size.width <= 1.0 || bounds.size.height <= 1.0 ) )
        {
            continue;
        }

        if( isProcessInTree( static_cast<pid_t>( pid ), static_cast<pid_t>( aRootPid ) ) )
        {
            found = static_cast<pid_t>( pid );
            break;
        }
    }

    CFRelease( windows );
    return found;
}


bool KIPLATFORM::APP::ProcessHasWindow( long aPid )
{
    // In case the launched process was a wrapper that spawned a child
    return findWindowOwnerPid( aPid ) != 0;
}


bool KIPLATFORM::APP::ActivateProcess( long aPid )
{
    pid_t windowPid = findWindowOwnerPid( aPid );

    if( windowPid <= 0 )
        return false;

    static bool s_promptedForAccessibility = false;

    const void* keys[] = { kAXTrustedCheckOptionPrompt };
    const void* values[] = { s_promptedForAccessibility ? kCFBooleanFalse : kCFBooleanTrue };
    CFDictionaryRef options = CFDictionaryCreate(
            kCFAllocatorDefault, keys, values, 1,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks );

    if( !options )
        return false;

    s_promptedForAccessibility = true;
    bool isTrusted = AXIsProcessTrustedWithOptions( options );
    CFRelease( options );

    if( !isTrusted )
        return false;

    AXUIElementRef appElement = AXUIElementCreateApplication( windowPid );

    if( !appElement )
        return false;

    AXError error = AXUIElementSetAttributeValue( appElement, kAXFrontmostAttribute, kCFBooleanTrue );
    CFRelease( appElement );

    return error == kAXErrorSuccess;
}


bool KIPLATFORM::APP::SetCurrentThreadPriority( bool aRaise )
{
    sched_param param{};
    int         policy = 0;

    if( pthread_getschedparam( pthread_self(), &policy, &param ) != 0 )
        return false;

    param.sched_priority = aRaise ? sched_get_priority_max( policy ) : sched_get_priority_min( policy );

    return pthread_setschedparam( pthread_self(), policy, &param ) == 0;
}


void KIPLATFORM::APP::TerminateWithCode( int aExitCode )
{
    _exit( aExitCode );
}
