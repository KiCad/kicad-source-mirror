/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2026 Regents Burgess <regents.burgess@gmail.com>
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

/**
 * @file kinng_version_shim.h
 * @brief Provides compatibility between NNG v1 and NNG v2 APIs.
 *
 * NNG v2 introduced breaking API changes.  This shim exists to support building KiCad against
 * either NNG version; it should be removed once all supported platforms provide NNG v2.
 *
 * Separate from kinng.h to both isolate functionality related to bridging NNG versions and to
 * avoid wxWidgets inclusion - see mdw/runtime/CMakeLists.txt.
 */

#ifndef KINNG_VERSION_SHIM_H
#define KINNG_VERSION_SHIM_H

#include <nng/nng.h>

#if NNG_MAJOR_VERSION == 1
// IWYU pragma: begin_exports
#include <nng/protocol/reqrep0/rep.h>
#include <nng/protocol/reqrep0/req.h>
#include <nng/supplemental/util/platform.h>
// IWYU pragma: end_exports
#endif


inline void KINNG_CloseSocket( nng_socket aSocket )
{
#if NNG_MAJOR_VERSION >= 2
    nng_socket_close( aSocket );
#else
    nng_close( aSocket );
#endif
}


inline void KINNG_SendAio( nng_socket aSocket, nng_aio* aAio )
{
#if NNG_MAJOR_VERSION >= 2
    nng_socket_send( aSocket, aAio );
#else
    nng_send_aio( aSocket, aAio );
#endif
}


inline const char* KINNG_StrError( int aError )
{
#if NNG_MAJOR_VERSION >= 2
    return nng_strerror( static_cast<nng_err>( aError ) );
#else
    return nng_strerror( aError );
#endif
}


inline void KINNG_RecvAio( nng_socket aSocket, nng_aio* aAio )
{
#if NNG_MAJOR_VERSION >= 2
    nng_socket_recv( aSocket, aAio );
#else
    nng_recv_aio( aSocket, aAio );
#endif
}

/**
 * Paired initialization and termination of NNG v2.  Does nothing if NNG v1 is being used.
 *
 * NNG v2 is initialized during construction.  If initialization was successful, an NNG v2
 * termination call will be made during destruction.  See nng_init() and nng_fini() for more info
 * on NNG v2 library initialization and termination requirements.
 */
class KINNG_INIT_FINI_PAIR
{
public:
    KINNG_INIT_FINI_PAIR()
#if NNG_MAJOR_VERSION >= 2
            :
            m_initResult( nng_init( nullptr ) )
#endif
    {
    }


    ~KINNG_INIT_FINI_PAIR()
    {
#if NNG_MAJOR_VERSION >= 2
        if( m_initResult == 0 )
            nng_fini();
#endif
    }


    KINNG_INIT_FINI_PAIR( const KINNG_INIT_FINI_PAIR& ) = delete;

    KINNG_INIT_FINI_PAIR& operator=( const KINNG_INIT_FINI_PAIR& ) = delete;

    /**
     * Returns 0 with NNG v1 and the result of NNG initialization with NNG v2.
     */
    int InitResult() const { return m_initResult; }

private:
    int m_initResult = 0;
};

#endif
