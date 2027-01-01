/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 1992-2013 jp.charras at wanadoo.fr
 * Copyright (C) 2013 SoftPLC Corporation, Dick Hollenbeck <dick@softplc.com>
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

#ifndef NETLIST_EXPORTER_H
#define NETLIST_EXPORTER_H

#include <schematic.h>

#include <functional>
#include <map>
#include <set>
#include <optional>
#include <unordered_map>

class SCH_SYMBOL;
class SCH_PIN;
class LIB_SYMBOL;
class REPORTER;
class KIWAY;

/**
 * Track unique wxStrings and is useful in telling if a string has been seen before.
 */
class UNIQUE_STRINGS
{
public:
    /**
     * Erase the record.
     */
    void Clear()  {  m_set.clear();  }

    /**
     * @return true if \a aString already exists in the set, otherwise return false and
     *         add \a aString to the set for next time.
     */
    bool Lookup( const wxString& aString )
    {
        std::pair<us_iterator, bool> pair = m_set.insert( aString );

        return !pair.second;
    }

    std::set<wxString>      m_set;    ///< set of wxStrings already found

    typedef std::set<wxString>::iterator us_iterator;
};

/**
 * Used by std:set<LIB_SYMBOL*> instantiation which uses #LIB_SYMBOL name as its key.
 */
struct LIB_SYMBOL_LESS_THAN
{
    // a "less than" test on two LIB_SYMBOLs (.m_name wxStrings)
    bool operator()( LIB_SYMBOL* const& libsymbol1, LIB_SYMBOL* const& libsymbol2 ) const;
};


struct PIN_INFO
{
    PIN_INFO( const wxString& aPinNumber, const wxString& aNetName, const wxString& aPinName,
              const wxString& aSourcePin = wxEmptyString ) :
            num( aPinNumber ),
            netName( aNetName ),
            pinName( aPinName ),
            srcPin( aSourcePin )
    {}

    wxString num; ///< Resolved footprint pad number.
    wxString netName;
    wxString pinName;
    wxString srcPin; ///< Original symbol pin number that mapped to this pad (issue #2282).
};


/**
 * An abstract class used for the netlist exporters that Eeschema supports.
 */
using EXPORT_EXCLUSION = std::function<bool( const SCH_SYMBOL*, const SCH_SHEET_PATH& )>;


class NETLIST_EXPORTER_BASE
{
public:
    NETLIST_EXPORTER_BASE( SCHEMATIC* aSchematic, KIWAY* aKiway ) :
            m_schematic( aSchematic ),
            m_kiway( aKiway )
    {
        wxASSERT( aSchematic );

        m_exportVariant = aSchematic->GetCurrentVariant();
    }

    virtual ~NETLIST_EXPORTER_BASE() = default;

    /**
     * Write to specified output file.
     */
    bool WriteNetlist( const wxString& aOutFileName, unsigned aNetlistOptions, REPORTER& aReporter );

    /**
     * Build up a string that describes a command line for executing a child process.
     *
     * The input and output file names along with any options to the executable are all possibly
     * in the returned string.
     *
     * @param aFormatString holds:
     *   <ul>
     *   <li>the name of the external program
     *   <li>any options needed by that program
     *   <li>formatting sequences, see below.
     *   </ul>
     *
     * @param aNetlistFile is the name of the input file for the external program, that is a
     *                     intermediate netlist file in xml format.
     * @param aFinalFile is the name of the output file that the user expects.
     * @param aProjectDirectory is used for %P replacement, it should omit the trailing '/'.
     *
     *  <p> Supported formatting sequences and their meaning:
     *  <ul>
     *  <li> %B => base filename of selected output file, minus
     *       path and extension.
     *  <li> %I => complete filename and path of the temporary
     *       input file.
     *  <li> %O => complete filename and path of the user chosen
     *       output file.
     *  <li> %P => project directory, without name and without trailing '/'
     *  </ul>
     */
    static wxString MakeCommandLine( const wxString& aFormatString, const wxString& aNetlistFile,
                                     const wxString& aFinalFile,
                                     const wxString& aProjectDirectory );

protected:
    class CONNECTIVITY_SCOPE
    {
    public:
        explicit CONNECTIVITY_SCOPE( NETLIST_EXPORTER_BASE& aExporter );
        ~CONNECTIVITY_SCOPE();
        CONNECTIVITY_SCOPE( const CONNECTIVITY_SCOPE& ) = delete;
        CONNECTIVITY_SCOPE& operator=( const CONNECTIVITY_SCOPE& ) = delete;

    private:
        NETLIST_EXPORTER_BASE& m_exporter;
    };

    virtual bool writeNetlist( const wxString& aOutFileName, unsigned aNetlistOptions, REPORTER& aReporter )
    {
        return false;
    }

    struct EXPORT_NET
    {
        wxString name;
        bool hasNoConnect = false;
        std::vector<std::pair<SCH_PIN*, SCH_SHEET_PATH>> pins;
    };

    void rebuildConnectivity();
    std::optional<wxString> itemNetName( const SCH_ITEM& aItem, const SCH_SHEET_PATH& aPath ) const;
    SCH_SHEET_LIST m_exportSheets;
    std::vector<EXPORT_NET> m_exportNets;
    std::map<SCH_SHEET_PATH, std::unordered_map<KIID, wxString>> m_exportItemNets;
    unsigned m_connectivityDepth = 0;

    /**
     * Find a symbol from the DrawList and builds its pin list.
     *
     * This list is sorted by pin number. The symbol is the next actual symbol after \a aSymbol.
     * Power symbols and virtual symbols that have their reference designators starting with
     * '#' are skipped.
     */
    std::vector<PIN_INFO> CreatePinList( SCH_SYMBOL* aSymbol, const SCH_SHEET_PATH& aSheetPath,
                                         const EXPORT_EXCLUSION& aExcluded = nullptr );

    /**
     * Check if the given symbol should be processed for netlisting.
     *
     * Prevent processing multi-unit symbols more than once, etc.
     *
     * @param aItem is a symbol to check
     * @param aSheetPath is the sheet to check the symbol for
     * @param aExcluded tells which symbol instances the export leaves out, so they never claim a package
     * @return the symbol if it should be processed, or nullptr
     */
    SCH_SYMBOL* findNextSymbol( EDA_ITEM* aItem, const SCH_SHEET_PATH& aSheetPath,
                                const EXPORT_EXCLUSION& aExcluded = nullptr );

    using PACKAGE_UNIT_HANDLER = std::function<void( const SCH_SYMBOL*, const SCH_SHEET_PATH& )>;

    /**
     * Call \a aHandler for each exported unit of the package \a aSymbol belongs to, on every sheet.
     */
    void forEachPackageUnit( const SCH_SYMBOL* aSymbol, const SCH_SHEET_PATH& aSheetPath,
                             const EXPORT_EXCLUSION& aExcluded, const PACKAGE_UNIT_HANDLER& aHandler ) const;

    /**
     * @return true if an exported unit on another sheet owns this package's footprint.  The owner is the lowest
     *         unit, among those on a sheet whose suffix names the package if there are any.
     */
    bool packageOwnedElsewhere( const SCH_SYMBOL* aSymbol, const SCH_SHEET_PATH& aSheetPath,
                                const EXPORT_EXCLUSION& aExcluded ) const;

    /**
     * @return the exclusion of footprint exporters, which leave out symbols excluded from the board.
     */
    EXPORT_EXCLUSION boardExclusion() const;

    /**
     * @return true if the symbol, its rule areas, or a sheet above it excludes it from the board.
     */
    bool excludedFromBoard( const SCH_ITEM* aSymbol, const SCH_SHEET_PATH& aSheetPath ) const;

    /**
     * Drop the board-excluded nodes of a net, then sort the rest by reference and pin number
     * and remove the duplicates a multi-unit part leaves across subgraphs.
     */
    void prepareBoardNetNodes( std::vector<std::pair<SCH_PIN*, SCH_SHEET_PATH>>& aNodes ) const;

    /**
     * Erase duplicate pins.
     *
     * (This is a list of pins found in the whole schematic, for a single symbol.) These
     * duplicate pins were put in list because some pins (power pins...) are found more than
     * once when in "multiple symbols per package" symbols. For instance, a 74ls00 has 4 symbols,
     * and therefore the VCC pin and GND pin appears 4 times in the list.
     * Note: this list *MUST* be sorted by pin number (.m_PinNum member value)
     * Also set the m_Flag member of "removed" NETLIST_OBJECT pin item to 1
     */
    void eraseDuplicatePins( std::vector<PIN_INFO>& pins );

    /// Resolve @a aPin to its pad number(s) and append a PIN_INFO for each (issue #2282).
    void appendResolvedPins( std::vector<PIN_INFO>& aPins, const SCH_PIN* aPin, const SCH_SHEET_PATH& aSheetPath,
                             const wxString& aNetName );

    /// Resolve @a aPin to its effective pad number(s) for every netlist path (issue #2282).
    std::vector<wxString> resolvePadNumbers( const SCH_PIN* aPin, const SCH_SHEET_PATH& aSheetPath ) const;

    const std::set<wxString>& footprintPads( const wxString& aFootprintId ) const;

    /**
     * Find all units for symbols with multiple symbols per package.
     *
     * Search the entire design for all units of \a aSymbol based on matching reference
     * designator, and for each unit, add all its pins to the sorted pin list.
     */
    void findAllUnitsOfSymbol( SCH_SYMBOL* aSchSymbol, const SCH_SHEET_PATH& aSheetPath,
                               std::vector<PIN_INFO>& aPins, const EXPORT_EXCLUSION& aExcluded = nullptr );

protected:
    /// Used for "multiple symbols per package" symbols to avoid processing a lib symbol more than once
    UNIQUE_STRINGS                              m_referencesAlreadyFound;

    /// unique library symbols used. LIB_SYMBOL items are sorted by names
    std::set<LIB_SYMBOL*, LIB_SYMBOL_LESS_THAN> m_libParts;


    SCHEMATIC*      m_schematic;        /// The schematic we're generating a netlist for
    wxString        m_exportVariant;    /// The variant of the schematic to export

    KIWAY*          m_kiway = nullptr;

    mutable std::map<wxString, std::set<wxString>> m_footprintPadCache;
};

#endif
