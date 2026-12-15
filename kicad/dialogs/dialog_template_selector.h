/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2012 Brian Sidebotham <brian.sidebotham@gmail.com>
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

#ifndef PROJECT_TEMPLATE_SELECTOR_H
#define PROJECT_TEMPLATE_SELECTOR_H

#include <dialogs/dialog_template_selector_base.h>
#include <widgets/webview_panel.h>
#include "project_template.h"

#include <memory>
#include <vector>
#include <utility>
#include <wx/filename.h>
#include <wx/fswatcher.h>
#include <wx/notebook.h>
#include <wx/timer.h>
#include <wx/webview.h>

class DIALOG_TEMPLATE_SELECTOR;
class TEMPLATE_WIDGET;


/**
 * A widget displaying a recently used template with a small icon and title.
 */
class TEMPLATE_MRU_WIDGET : public wxPanel
{
public:
    TEMPLATE_MRU_WIDGET( wxWindow* aParent, DIALOG_TEMPLATE_SELECTOR* aDialog,
                         const wxString& aPath, const wxString& aTitle, const wxBitmap& aIcon );

    wxString GetTemplatePath() const { return m_templatePath; }

protected:
    void OnClick( wxMouseEvent& event );
    void OnDoubleClick( wxMouseEvent& event );
    void OnEnter( wxMouseEvent& event );
    void OnLeave( wxMouseEvent& event );

private:
    DIALOG_TEMPLATE_SELECTOR* m_dialog;
    wxString                  m_templatePath;
};


class TEMPLATE_WIDGET : public TEMPLATE_WIDGET_BASE
{
public:
    enum class CATEGORY
    {
        USER,
        SYSTEM,
        BROWSED
    };

    TEMPLATE_WIDGET( wxWindow* aParent, DIALOG_TEMPLATE_SELECTOR* aDialog );

    /**
     * Set the project template for this widget, which will determine the icon and title
     * associated with this project template widget
     */
    void SetTemplate( PROJECT_TEMPLATE* aTemplate );

    PROJECT_TEMPLATE* GetTemplate() { return m_currTemplate; }

    /// The template directory, the identity used for recent and pinned templates.
    wxString GetTemplatePath() const;

    void SetPinned( bool aPinned );
    bool IsPinned() const { return m_pinned; }

    void Select();
    void SelectWithoutStateChange();
    void Unselect();

    void SetDescription( const wxString& aDescription );
    wxString GetDescription() const { return m_description; }

    void SetCategory( CATEGORY aCategory ) { m_category = aCategory; }
    CATEGORY GetCategory() const { return m_category; }

    // Convenience shim retained for callers that only care whether the template
    // sits in the user-writable directory (controls edit/duplicate availability).
    bool IsUserTemplate() const { return m_category == CATEGORY::USER; }

protected:
    void OnMouse( wxMouseEvent& event );
    void OnDoubleClick( wxMouseEvent& event );
    void OnSize( wxSizeEvent& event );
    void onRightClick( wxMouseEvent& event );
    void onEditTemplate( wxCommandEvent& event );
    void onOpenFolder( wxCommandEvent& event );
    void onDuplicateTemplate( wxCommandEvent& event );
    void onTogglePinned( wxCommandEvent& event );

public:
    bool IsSelected() const { return m_selected; }

protected:
    DIALOG_TEMPLATE_SELECTOR* m_dialog;
    wxWindow*                 m_parent;
    wxPanel*                  m_panel;
    bool                      m_selected;
    bool                      m_pinned;
    CATEGORY                  m_category;
    wxString                  m_description;

    PROJECT_TEMPLATE*         m_currTemplate;
};


class DIALOG_TEMPLATE_SELECTOR : public DIALOG_TEMPLATE_SELECTOR_BASE
{
    friend class TEMPLATE_WIDGET;

public:
    DIALOG_TEMPLATE_SELECTOR( wxWindow* aParent, const wxPoint& aPos, const wxSize& aSize,
                              const wxString& aUserTemplatesPath,
                              const wxString& aSystemTemplatesPath,
                              const wxString& aDefaultTemplatesPath,
                              const std::vector<wxString>& aRecentTemplates,
                              const wxString& aBrowsedTemplatesPath = wxEmptyString );

    ~DIALOG_TEMPLATE_SELECTOR();

    PROJECT_TEMPLATE* GetSelectedTemplate();
    wxString GetProjectToEdit() const { return m_projectToEdit; }

    void SetWidget( TEMPLATE_WIDGET* aWidget );
    void SelectTemplateByPath( const wxString& aPath );
    void SelectTemplateByPath( const wxString& aPath, bool aKeepMRUVisible );
    wxString GetUserTemplatesPath() const { return m_userTemplatesPath; }

    /// Last directory chosen via the "Browse..." button so the caller can persist it.
    wxString GetBrowsedTemplatesPath() const { return m_browsedTemplatesPath; }

    void SetProjectToEdit( const wxString& aPath ) { m_projectToEdit = aPath; }

    bool IsTemplatePinned( const wxString& aPath ) const;
    void SetTemplatePinned( const wxString& aPath, bool aPinned );

    void RefreshTemplateList();

protected:
    void OnSearchCtrl( wxCommandEvent& event ) override;
    void OnSearchCtrlCancel( wxCommandEvent& event ) override;
    void OnFilterChanged( wxCommandEvent& event ) override;
    void OnBackClicked( wxCommandEvent& event ) override;

    void OnSearchTimer( wxTimerEvent& event );
    void OnRefreshTimer( wxTimerEvent& event );
    void OnWebViewLoaded( wxWebViewEvent& event );
    void OnScrolledTemplatesSize( wxSizeEvent& event );

    void OnFileSystemEvent( wxFileSystemWatcherEvent& event );
    void OnSysColourChanged( wxSysColourChangedEvent& event );
    void OnActivate( wxActivateEvent& aEvent );

private:
    class REFRESH_GUARD
    {
    public:
        explicit REFRESH_GUARD( DIALOG_TEMPLATE_SELECTOR* aDialog );
        ~REFRESH_GUARD();

    private:
        DIALOG_TEMPLATE_SELECTOR* m_dialog;
    };

    enum class DialogState { Initial, Preview, MRUWithPreview };

    void SetState( DialogState aState );
    void EnsurePreviewSplit();
    void BuildMRUList();
    void BuildTemplateList();
    void SortTemplateWidgets();
    void ApplyFilter();
    void LoadTemplatePreview( PROJECT_TEMPLATE* aTemplate );
    void SetupFileWatcher();
    wxString ExtractDescription( const wxFileName& aHtmlFile );
    void ShowWelcomeHtml();
    void EnsureWebViewCreated();
    void onBrowseClicked( wxCommandEvent& aEvent ) override;
    void onClearBrowsedClicked( wxCommandEvent& aEvent ) override;
    void updateBrowsedPathLabel();

    /// Returns true if the browsed path is empty or duplicates one of the standard
    /// template directories (after normalization).
    bool browsedPathIsDuplicate() const;

    DialogState                                  m_state;
    TEMPLATE_WIDGET*                             m_selectedWidget;
    PROJECT_TEMPLATE*                            m_selectedTemplate;

    wxString                                     m_userTemplatesPath;
    wxString                                     m_systemTemplatesPath;
    wxString                                     m_defaultTemplatesPath;
    wxString                                     m_browsedTemplatesPath;
    std::vector<wxString>                        m_recentTemplates;
    std::vector<wxString>                        m_pinnedTemplates;

    std::vector<std::unique_ptr<PROJECT_TEMPLATE>> m_templates;
    std::vector<TEMPLATE_WIDGET*>                m_templateWidgets;
    std::vector<TEMPLATE_MRU_WIDGET*>            m_mruWidgets;

    wxTimer                                      m_searchTimer;
    wxTimer                                      m_refreshTimer;
    int                                          m_refreshPauseCount;
    bool                                         m_refreshPending;
    bool                                         m_wasDeactivated;
    wxDateTime                                   m_builtAt;

    wxFileSystemWatcher*                         m_watcher;

    wxString                                     m_projectToEdit;

    WEBVIEW_PANEL*                               m_webviewPanel;
    bool                                         m_loadingExternalHtml;

    int                                          m_previewSashPos;
};

#endif
