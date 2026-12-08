/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2024 Mark Roszko <mark.roszko@gmail.com>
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

#ifndef JOB_EXPORT_PCB_IPC2581_H
#define JOB_EXPORT_PCB_IPC2581_H

#include <kicommon.h>
#include "job_export_pcb_fab.h"

class KICOMMON_API JOB_EXPORT_PCB_IPC2581 : public JOB_EXPORT_PCB_FAB
{
public:
    JOB_EXPORT_PCB_IPC2581();
    wxString GetDefaultDescription() const override;
    wxString GetSettingsDialogTitle() const override;

    void SetDefaultOutputPath( const wxString& aReferenceName );

    void FromJson( const nlohmann::json& aJson ) override;
    bool SupportsDataSet( DATA_SET aDataSet ) const override;

    std::optional<wxString> GetVariantName() const override
    {
        return m_variantNames.empty() ? std::nullopt : std::optional<wxString>( m_variantNames.front() );
    }

    enum class IPC2581_VERSION
    {
        B,
        C
    };

    enum class REF_DES
    {
        INCLUDE,
        OMIT
    };

public:
    IPC2581_VERSION m_version;

    bool            m_compress;

    wxString        m_colInternalId;
    wxString        m_colMfg;
    wxString        m_colDistPn;
    wxString        m_colDist;
    wxString        m_bomRev;

    REF_DES         m_refDes = REF_DES::INCLUDE;
};

#endif
