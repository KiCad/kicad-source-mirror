/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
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

#include <database/database_backend.h>

#include <database/access_fast_exit.h>
#include <database/database_lib_settings.h>
#include <atomic>
#include <chrono>
#include <stdexcept>
#include <wx/intl.h>

#include "odbc_backend.h"
#include "db_backend_support.h"
#include "sqlite_backend.h"

#ifdef _WIN32
#include "ace_backend.h"
#endif


namespace
{
// Each worker thread owns its driver, so a connection is opened, used and closed only there
thread_local std::unique_ptr<ODBC_BACKEND> t_driver;


/// Runs ODBC calls on a worker, so a driver that never returns cannot hold the caller
class ODBC_WORKER_BACKEND : public DATABASE_BACKEND
{
public:
    explicit ODBC_WORKER_BACKEND( DATABASE_SOURCE aSource ) :
            m_source( std::move( aSource ) ),
            m_bound( DB_WORKER_THREAD::CallerBound( m_source.timeout ) ),
            m_worker(
                    "odbc:" + ( m_source.connection_string.empty() ? m_source.dsn : m_source.connection_string ),
                    nullptr,
                    []()
                    {
                        t_driver.reset();
                    },
                    false, MarkAccessWorkerAbandoned )
    {
        m_worker.SetShutdownBound( m_bound );
    }

    bool Connect() override
    {
        return run(
                false,
                []( ODBC_BACKEND& aDriver, DB_JOB_CONTEXT& )
                {
                    return aDriver.Connect();
                },
                nullptr, true );
    }

    void Disconnect() override
    {
        m_connected = false;

        if( m_worker.HasLiveThread() )
        {
            m_worker.RunCleanup(
                    []()
                    {
                        t_driver.reset();
                    },
                    m_bound );
        }
    }

    bool IsConnected() const override { return m_connected; }

    bool ListTables( std::vector<std::string>& aTables ) override
    {
        return readInto( aTables,
                         []( ODBC_BACKEND& aDriver, std::vector<std::string>& aOut )
                         {
                             return aDriver.ListTables( aOut );
                         } );
    }

    bool ListColumns( const std::string& aTable, std::vector<std::string>& aColumns ) override
    {
        return readInto( aColumns,
                         [aTable]( ODBC_BACKEND& aDriver, std::vector<std::string>& aOut )
                         {
                             return aDriver.ListColumns( aTable, aOut );
                         } );
    }

    std::optional<DB_TABLE_INFO> DescribeTable( const std::string& aTable ) override
    {
        return run( std::optional<DB_TABLE_INFO>(),
                    [aTable]( ODBC_BACKEND& aDriver, DB_JOB_CONTEXT& )
                    {
                        return aDriver.DescribeTable( aTable );
                    } );
    }

    std::optional<bool> ReadRow( const DB_TABLE_INFO& aTable, const std::vector<std::string>& aColumns,
                                 const std::string& aKeyColumn, const std::string& aKey,
                                 std::vector<std::string>& aLabels, std::vector<DB_VALUE>& aRow ) override
    {
        auto labels = std::make_shared<std::vector<std::string>>();
        auto row = std::make_shared<std::vector<DB_VALUE>>();

        std::optional<bool> found =
                run( std::optional<bool>( false ),
                     [=]( ODBC_BACKEND& aDriver, DB_JOB_CONTEXT& )
                     {
                         return aDriver.ReadRow( aTable, aColumns, aKeyColumn, aKey, *labels, *row );
                     } );

        if( found.value_or( false ) )
        {
            aLabels = std::move( *labels );
            aRow = std::move( *row );
        }

        return found;
    }

    bool ReadTable( const DB_TABLE_INFO& aTable, const std::vector<std::string>& aColumns, size_t aMaxRows,
                    std::vector<std::string>& aLabels, const DB_ROW_SINK& aSink ) override
    {
        aLabels.clear();

        DB_READ_DELIVERY delivery( aLabels, aSink );

        bool ok = run(
                false,
                [aTable, aColumns, aMaxRows, labels = delivery.Labels(), bound = m_bound]( ODBC_BACKEND&   aDriver,
                                                                                           DB_JOB_CONTEXT& aContext )
                {
                    auto flushBy = std::chrono::steady_clock::now() + bound / 2;

                    auto emit = [&]( std::vector<DB_VALUE>&& aRow )
                    {
                        bool accepted = aContext.Emit( std::move( aRow ) );

                        // A server that sends rows slowly would otherwise look stuck before a batch fills
                        if( accepted && std::chrono::steady_clock::now() >= flushBy )
                        {
                            accepted = aContext.Flush();
                            flushBy = std::chrono::steady_clock::now() + bound / 2;
                        }

                        // Throwing ends the driver's row loop once the caller gave up
                        if( !accepted )
                            throw std::runtime_error( "the rows were not accepted" );
                    };

                    return aDriver.ReadTable( aTable, aColumns, aMaxRows, *labels, emit ) && aContext.Flush();
                },
                delivery.Sink() );

        if( ok )
        {
            delivery.Finish();
            return true;
        }

        aLabels.clear();

        if( delivery.SinkThrew() )
        {
            m_lastFailure = DB_FAILURE::UNKNOWN;
            m_lastError = DB_READ_DELIVERY::SinkFailureMessage();
        }

        return false;
    }

    std::string GetLastError() const override { return m_lastError; }

    DB_FAILURE GetLastFailure() const override { return m_lastFailure; }

private:
    /// Fills aOut through a copy, since an abandoned job may still write to it
    template <typename JOB>
    bool readInto( std::vector<std::string>& aOut, JOB aJob )
    {
        auto out = std::make_shared<std::vector<std::string>>();

        aOut.clear();

        bool ok = run( false,
                       [out, aJob]( ODBC_BACKEND& aDriver, DB_JOB_CONTEXT& )
                       {
                           return aJob( aDriver, *out );
                       } );

        if( ok )
            aOut = std::move( *out );

        return ok;
    }

    template <typename T, typename JOB>
    T run( T aFallback, JOB aJob, const DB_ROW_SINK* aSink = nullptr, bool aConnect = false )
    {
        // A fresh worker would only report an unopened driver and hide why the connection was lost
        if( !aConnect && !m_connected )
            return aFallback;

        struct REPLY
        {
            T           value;
            bool        connected;
            DB_FAILURE  failure;
            std::string error;
        };

        std::optional<REPLY> reply = m_worker.Run<REPLY>(
                [source = m_source, aJob]( DB_JOB_CONTEXT& aContext )
                {
                    // On Windows the constructor already queries the driver manager
                    if( !t_driver )
                    {
                        t_driver = std::make_unique<ODBC_BACKEND>( source.dsn, source.username, source.password,
                                                                   source.connection_string, source.timeout );
                    }

                    ODBC_BACKEND& odbc = *t_driver;
                    T             value = aJob( odbc, aContext );

                    return REPLY{ std::move( value ), odbc.IsConnected(), odbc.GetLastFailure(), odbc.GetLastError() };
                },
                m_bound, aSink );

        if( reply )
        {
            m_connected = reply->connected;
            m_lastFailure = reply->failure;
            m_lastError = std::move( reply->error );
            return std::move( reply->value );
        }

        const DB_WORKER_FAILURE failure = DescribeWorkerOutcome( m_worker.LastOutcome(), m_source.Describe() );

        // An abandoned thread closes its connection when the driver returns, and the next call starts a new one
        if( failure.connection != DB_WORKER_FAILURE::CONNECTION::KEEP )
            m_connected = false;

        m_lastFailure = failure.failure;
        m_lastError = failure.message;
        return aFallback;
    }

    DATABASE_SOURCE           m_source;
    std::chrono::milliseconds m_bound;
    DB_WORKER_THREAD          m_worker;

    std::atomic<bool> m_connected{ false };
    DB_FAILURE        m_lastFailure = DB_FAILURE::UNKNOWN;
    std::string       m_lastError;
};
} // namespace


DB_BACKEND_RESULT DATABASE_BACKEND::Create( const DATABASE_SOURCE& aSource, const wxString& aBasePath )
{
    const DATABASE_SOURCE source = aSource.Expanded( aBasePath );

    switch( source.type )
    {
    case DATABASE_SOURCE_TYPE::ODBC:
        return { std::make_unique<ODBC_WORKER_BACKEND>( source ), DB_FAILURE::UNKNOWN, std::string() };

    case DATABASE_SOURCE_TYPE::SQLITE:
        return { std::make_unique<SQLITE_BACKEND>( source.path, source.timeout ), DB_FAILURE::UNKNOWN,
                 std::string() };

    case DATABASE_SOURCE_TYPE::ACCESS:
#ifdef _WIN32
        // A probe still running is waited on once, by Connect
        if( ACE_BACKEND::ProviderState() == ACE_BACKEND::PROVIDER_STATE::MISSING )
            return { nullptr, DB_FAILURE::PROVIDER_MISSING, ACE_BACKEND::ProviderMissingMessage() };

        return { std::make_unique<ACE_BACKEND>( source.path, source.password, source.timeout ), DB_FAILURE::UNKNOWN,
                 std::string() };
#else
        return { nullptr, DB_FAILURE::NOT_SUPPORTED_ON_PLATFORM,
                 utf8( wxString::Format( _( "source type '%s' is only available on Windows" ), wxS( "access" ) ) ) };
#endif

    case DATABASE_SOURCE_TYPE::INVALID:
        break;
    }

    return { nullptr, DB_FAILURE::INVALID_TYPE,
             utf8( wxString::Format( _( "unknown source type '%s'" ), wxString::FromUTF8( source.type_name ) ) ) };
}


bool DATABASE_BACKEND::ListColumns( const std::string& aTable, std::vector<std::string>& aColumns )
{
    aColumns.clear();

    std::optional<DB_TABLE_INFO> info = DescribeTable( aTable );

    // DescribeTable clears the error first, so an absent table leaves none and lists no columns
    if( !info )
        return GetLastError().empty();

    for( const DB_COLUMN& column : info->columns )
        aColumns.push_back( column.name );

    return true;
}
