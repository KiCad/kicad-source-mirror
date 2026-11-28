/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.TXT for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 3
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

#ifndef GIT_PROGRESS_H_
#define GIT_PROGRESS_H_

#include <progress_reporter.h>
#include <import_export.h>

#include <memory>

class APIEXPORT GIT_PROGRESS
{
public:
    void SetProgressReporter( std::unique_ptr<PROGRESS_REPORTER> aProgressReporter )
    {
        m_progressReporter = std::move( aProgressReporter );
    }

    /// Returns false when the user pressed the reporter's cancel button.
    bool ReportProgress( int aCurrent, int aTotal, const wxString& aMessage )
    {
        if( m_progressReporter )
        {
            // A transfer reports a zero total until the server announces the object count, and a full gauge
            // hides an auto-hiding window while checkout still runs, so pulse in both cases
            const bool pulse = aTotal == 0 || aCurrent >= aTotal;

            m_progressReporter->SetIndeterminate( pulse );

            if( !pulse )
                m_progressReporter->SetCurrentProgress( static_cast<double>( aCurrent ) / aTotal );

            m_progressReporter->Report( aMessage );

            return m_progressReporter->KeepRefreshing();
        }

        return true;
    }

    virtual void UpdateProgress( int aCurrent, int aTotal, const wxString& aMessage ) {};


protected:
    std::unique_ptr<PROGRESS_REPORTER> m_progressReporter;
};

#endif // GIT_PROGRESS_H__
