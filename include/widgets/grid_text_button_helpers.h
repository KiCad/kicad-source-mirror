/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2021 CERN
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

#ifndef GRID_TEXT_BUTTON_HELPERS_H
#define GRID_TEXT_BUTTON_HELPERS_H

#include <widgets/grid_icon_text_helpers.h>

#include <functional>
#include <memory>

#include <wx/combo.h>
#include <wx/generic/gridctrl.h>
#include <wx/generic/grideditors.h>
#include <search_stack.h>
#include <widgets/grid_text_helpers.h>
#include <kicommon.h>


class wxGrid;
class WX_GRID;
class DIALOG_SHIM;
class EMBEDDED_FILES;


struct GRID_CELL_URL_EDITOR_CONTEXT
{
    // Files searched when opening an embedded URI, in most-global to most-local order.  Files will be
    // searched from the top of the "stack" (ie: back of the std::vector).  For a lib symbol row, this is
    // going to go up the parent symbol.
    std::vector<EMBEDDED_FILES*> m_filesStack;

    // All the things that are going to end up having the newly selected file embeddeded in them. E.g.
    // you have a lib symbol table row with a collapsed bunch of symbols and you select a datasheet for
    // one of them, it should be embedded in all of them.
    std::vector<EMBEDDED_FILES*> m_embedTargets;
};


KICOMMON_API GRID_CELL_URL_EDITOR_CONTEXT
MakeGridCellUrlEditorContext( const std::vector<EMBEDDED_FILES*>& aEmbedTargets,
                              const std::vector<EMBEDDED_FILES*>& aAdditionalLookupFiles = {} );


KICOMMON_API bool SelectFootprintFromChooser( DIALOG_SHIM* aDialog, wxString& aFootprint,
                                              const wxString& aSymbolNetlist = wxEmptyString );


class KICOMMON_API GRID_CELL_SYMBOL_ID_EDITOR : public GRID_CELL_TEXT_BUTTON
{
public:
    GRID_CELL_SYMBOL_ID_EDITOR( DIALOG_SHIM* aParent,
                                const wxString& aPreselect = wxEmptyString ) :
            m_dlg( aParent ),
            m_preselect( aPreselect )
    { }

    wxGridCellEditor* Clone() const override
    {
        return new GRID_CELL_SYMBOL_ID_EDITOR( m_dlg, m_preselect );
    }

    void Create( wxWindow* aParent, wxWindowID aId, wxEvtHandler* aEventHandler ) override;

protected:
    DIALOG_SHIM* m_dlg;
    wxString     m_preselect;
};


class KICOMMON_API GRID_CELL_FPID_EDITOR : public GRID_CELL_TEXT_BUTTON
{
public:
    GRID_CELL_FPID_EDITOR( DIALOG_SHIM* aParent, const std::function<wxString( int )>& aSymbolNetlistProvider = {} ) :
            m_dlg( aParent ),
            m_symbolNetlistProvider( aSymbolNetlistProvider )
    { }

    wxGridCellEditor* Clone() const override { return new GRID_CELL_FPID_EDITOR( m_dlg, m_symbolNetlistProvider ); }

    void Create( wxWindow* aParent, wxWindowID aId, wxEvtHandler* aEventHandler ) override;

protected:
    DIALOG_SHIM* m_dlg;

    std::function<wxString( int )> m_symbolNetlistProvider;
};


class KICOMMON_API GRID_CELL_URL_EDITOR : public GRID_CELL_TEXT_BUTTON
{
public:
    GRID_CELL_URL_EDITOR( DIALOG_SHIM* aParent, SEARCH_STACK* aSearchStack = nullptr,
                          std::vector<EMBEDDED_FILES*> aFilesStack = {} ) :
            m_dlg( aParent ),
            m_searchStack( aSearchStack ),
            m_contextProvider(
                    [aFilesStack]( int )
                    {
                        std::vector<EMBEDDED_FILES*> embedTargets;

                        if( !aFilesStack.empty() )
                            embedTargets.push_back( aFilesStack.back() );

                        return MakeGridCellUrlEditorContext( embedTargets, aFilesStack );
                    } )
    { }

    GRID_CELL_URL_EDITOR( DIALOG_SHIM* aParent, SEARCH_STACK* aSearchStack,
                          const std::function<GRID_CELL_URL_EDITOR_CONTEXT( int )>& aContextProvider ) :
            m_dlg( aParent ),
            m_searchStack( aSearchStack ),
            m_contextProvider( aContextProvider )
    { }

    /**
     * Set the text variable expansion for a cell, which the cell cannot do itself.
     */
    void SetUriResolver( const std::function<wxString( int, int, const wxString& )>& aResolver )
    {
        m_uriResolver = aResolver;
    }

    wxGridCellEditor* Clone() const override
    {
        GRID_CELL_URL_EDITOR* editor = new GRID_CELL_URL_EDITOR( m_dlg, m_searchStack, m_contextProvider );
        editor->m_uriResolver = m_uriResolver;
        return editor;
    }

    void Create( wxWindow* aParent, wxWindowID aId, wxEvtHandler* aEventHandler ) override;

protected:
    DIALOG_SHIM*  m_dlg;
    SEARCH_STACK* m_searchStack; // No ownership.

    std::function<GRID_CELL_URL_EDITOR_CONTEXT( int )> m_contextProvider;
    std::function<wxString( int, int, const wxString& )> m_uriResolver;
};


/**
 *  Editor for wxGrid cells that adds a file/folder browser to the grid input field
 */
class KICOMMON_API GRID_CELL_PATH_EDITOR : public GRID_CELL_TEXT_BUTTON
{
public:
    /**
     * @param aParentDialog
     * @param aGrid
     * @param aCurrentDir is current directory the path editor will open at
     * @param aNormalize indicates whether to normalize the selected path (replace part of path
     *                   with variables or relative path)
     * @param aNormalizeBasePath is the path to use when trying to base variables (generally
     *                           current project path)
     * @param aFileFilterFn a callback which provides a file extension(s) filter.
     * @param aEmbedCallback
     */
    GRID_CELL_PATH_EDITOR( DIALOG_SHIM* aParentDialog, WX_GRID* aGrid, wxString* aCurrentDir,
                           bool aNormalize, const wxString& aNormalizeBasePath,
                           std::function<wxString( WX_GRID* grid, int row )> aFileFilterFn,
                           std::function<wxString( const wxString& )> aEmbedCallback = nullptr ) :
            m_dlg( aParentDialog ),
            m_grid( aGrid ),
            m_currentDir( aCurrentDir ),
            m_normalize( aNormalize ),
            m_normalizeBasePath( aNormalizeBasePath ),
            m_fileFilterFn( std::move( aFileFilterFn ) ),
            m_embedCallback( std::move( aEmbedCallback ) )
    { }

    /**
     * @param aParentDialog
     * @param aGrid
     * @param aCurrentDir is current directory the path editor will open at
     * @param aFileFilter is the file extension(s) to filter by. If empty, the path editor will
     *                    switch to folder mode instead of file.
     * @param aNormalize indicates whether to normalize the selected path (replace part of path
     *                   with variables or relative path)
     * @param aNormalizeBasePath is the path to use when trying to base variables (generally
     *                           current project path)
     * @param aEmbedCallback
     */
    GRID_CELL_PATH_EDITOR( DIALOG_SHIM* aParentDialog, WX_GRID* aGrid, wxString* aCurrentDir,
                           const wxString& aFileFilter, bool aNormalize = false,
                           const wxString& aNormalizeBasePath = wxEmptyString,
                           std::function<wxString( const wxString& )> aEmbedCallback = nullptr ) :
            m_dlg( aParentDialog ),
            m_grid( aGrid ),
            m_currentDir( aCurrentDir ),
            m_normalize( aNormalize ),
            m_normalizeBasePath( aNormalizeBasePath ),
            m_fileFilter( aFileFilter ),
            m_embedCallback( std::move( aEmbedCallback ) )
    { }

    wxGridCellEditor* Clone() const override
    {
        if( m_fileFilterFn )
        {
            return new GRID_CELL_PATH_EDITOR( m_dlg, m_grid, m_currentDir, m_normalize,
                                              m_normalizeBasePath, m_fileFilterFn, m_embedCallback );
        }
        else
        {
            return new GRID_CELL_PATH_EDITOR( m_dlg, m_grid, m_currentDir, m_fileFilter,
                                              m_normalize, m_normalizeBasePath, m_embedCallback );
        }
    }

    void Create( wxWindow* aParent, wxWindowID aId, wxEvtHandler* aEventHandler ) override;

protected:
    DIALOG_SHIM* m_dlg;
    WX_GRID*     m_grid;
    wxString*    m_currentDir;
    bool         m_normalize;
    wxString     m_normalizeBasePath;

    wxString                                            m_fileFilter;
    std::function<wxString( WX_GRID* aGrid, int aRow )> m_fileFilterFn;
    std::function<wxString( const wxString& )>          m_embedCallback;
};


/**
* A cell editor which runs a provided function when the grid cell button is clicked.
*
* The function has the signature (int, int) -> void. The passed parameters are the (row, col) of the
* clicked grid cell
*/
class KICOMMON_API GRID_CELL_RUN_FUNCTION_EDITOR : public GRID_CELL_TEXT_BUTTON, public GRID_CELL_NULLABLE_INTERFACE
{
public:
    GRID_CELL_RUN_FUNCTION_EDITOR( DIALOG_SHIM* aParent, const std::function<void( int, int )> aFunction,
                                   BITMAPS aButtonBitmap, const bool aIsNullable = false ) :
            GRID_CELL_NULLABLE_INTERFACE( aIsNullable ),
            m_dlg( aParent ),
            m_row( -1 ),
            m_col( -1 ),
            m_function( aFunction ),
            m_buttonBitmap( aButtonBitmap )
    {
    }

    wxGridCellEditor* Clone() const override
    {
        return new GRID_CELL_RUN_FUNCTION_EDITOR( m_dlg, m_function, m_buttonBitmap, IsNullable() );
    }

    void Create( wxWindow* aParent, wxWindowID aId, wxEvtHandler* aEventHandler ) override;
    void BeginEdit( int aRow, int aCol, wxGrid* aGrid ) override;


protected:
    DIALOG_SHIM* m_dlg;
    int          m_row;
    int          m_col;
    std::function<void( int, int )> m_function;
    BITMAPS                         m_buttonBitmap;
};

#endif  // GRID_TEXT_BUTTON_HELPERS_H
