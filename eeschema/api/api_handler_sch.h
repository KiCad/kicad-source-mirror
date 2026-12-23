/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2024 Jon Evans <jon@craftyjon.com>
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

#ifndef KICAD_API_HANDLER_SCH_H
#define KICAD_API_HANDLER_SCH_H

#include <api/api_handler_editor.h>
#include <api/sch_context.h>
#include <api/common/commands/annotation_commands.pb.h>
#include <api/internal/cross_probe_commands.pb.h>
#include <api/common/commands/editor_commands.pb.h>
#include <api/common/commands/project_commands.pb.h>
#include <api/common/commands/library_commands.pb.h>
#include <google/protobuf/empty.pb.h>
#include <api/common/commands/variant_commands.pb.h>
#include <api/common/tasks.pb.h>
#include <api/schematic/schematic_commands.pb.h>
#include <api/schematic/schematic_jobs.pb.h>
#include <api/schematic/schematic_tasks.pb.h>
#include <kiid.h>
#include <kiway.h>

using namespace kiapi;
using namespace kiapi::common;

using google::protobuf::Empty;

class SCH_EDIT_FRAME;
class SCH_ITEM;
class SCH_SHEET;


class API_HANDLER_SCH : public API_HANDLER_EDITOR
{
public:
    API_HANDLER_SCH( SCH_EDIT_FRAME* aFrame );
    API_HANDLER_SCH( std::shared_ptr<SCH_CONTEXT> aContext, SCH_EDIT_FRAME* aFrame = nullptr );

    bool HandleInternalApiRequest( const std::string& aRequest, std::string& aResponse ) override;

protected:
    virtual bool processApiRequest( KIWAY::FACE_T aFace, const std::string& aRequest, std::string& aResponse );

    std::optional<ApiResponseStatus> checkForHeadless( const std::string& aCommandName ) const;

    std::unique_ptr<COMMIT> createCommit() override;

    kiapi::common::types::DocumentType thisDocumentType() const override
    {
        return kiapi::common::types::DOCTYPE_SCHEMATIC;
    }

    const EDA_IU_SCALE& getIuScale() const override { return schIUScale; }

    tl::expected<bool, ApiResponseStatus> validateDocumentInternal( const DocumentSpecifier& aDocument ) const override;

    std::optional<SCH_ITEM*> getItemById( const KIID& aId, SCH_SHEET_PATH* aPathOut = nullptr ) const;

    HANDLER_RESULT<std::unique_ptr<EDA_ITEM>> createItemForType( KICAD_T aType,
                                                                 EDA_ITEM* aContainer );

    HANDLER_RESULT<types::ItemRequestStatus> handleCreateUpdateItemsInternal( bool aCreate,
            const std::string& aClientName,
            const types::ItemHeader &aHeader,
            const google::protobuf::RepeatedPtrField<google::protobuf::Any>& aItems,
            std::function<void(commands::ItemStatus, google::protobuf::Any)> aItemHandler,
            const kiapi::common::API_CAPABILITY_SET& aActiveCapabilities ) override;

    void deleteItemsInternal( std::map<KIID, ItemDeletionStatus>& aItemsToDelete,
                              const std::string& aClientName ) override;

    std::optional<EDA_ITEM*> getItemFromDocument( const DocumentSpecifier& aDocument,
                                                  const KIID& aId ) override;

    std::optional<TITLE_BLOCK*> getTitleBlock( const DocumentSpecifier& aDocument ) override;

    std::optional<PAGE_INFO> getPageSettings( const DocumentSpecifier& aDocument ) override;

    bool setPageSettings( const DocumentSpecifier& aDocument, const PAGE_INFO& aPageInfo ) override;

    wxString getDrawingSheetFileName() override;

    void setDrawingSheetFileName( const wxString& aFileName ) override;

    void onModified() override;

    void onNetSettingsChanged() override;

    SCH_CONTEXT* context() const { return m_context.get(); }

    TOOL_MANAGER* toolManager() const { return context()->GetToolManager(); }

    PROJECT& project() const { return context()->Prj(); }

private:
    HANDLER_RESULT<google::protobuf::Empty> handleSaveDocument(
            const HANDLER_CONTEXT<commands::SaveDocument>& aCtx );
    HANDLER_RESULT<google::protobuf::Empty> handleSaveDocumentAs(
            const HANDLER_CONTEXT<commands::SaveDocumentAs>& aCtx );

    HANDLER_RESULT<google::protobuf::Empty> handleSaveCopyOfDocument(
            const HANDLER_CONTEXT<commands::SaveCopyOfDocument>& aCtx );

    HANDLER_RESULT<google::protobuf::Empty>
    handleRevertDocument( const HANDLER_CONTEXT<commands::RevertDocument>& aCtx );

    HANDLER_RESULT<commands::SavedDocumentResponse>
    handleSaveDocumentToString( const HANDLER_CONTEXT<commands::SaveDocumentToString>& aCtx );

    HANDLER_RESULT<commands::SavedSelectionResponse>
    handleSaveSelectionToString( const HANDLER_CONTEXT<commands::SaveSelectionToString>& aCtx );

    HANDLER_RESULT<commands::CreateItemsResponse>
    handleParseAndCreateItemsFromString(
            const HANDLER_CONTEXT<commands::ParseAndCreateItemsFromString>& aCtx );

    HANDLER_RESULT<commands::GetOpenDocumentsResponse>
    handleGetOpenDocuments( const HANDLER_CONTEXT<commands::GetOpenDocuments>& aCtx );

    HANDLER_RESULT<commands::GetItemsResponse> handleGetItems( const HANDLER_CONTEXT<commands::GetItems>& aCtx );

    HANDLER_RESULT<commands::GetItemsResponse>
    handleGetItemsById( const HANDLER_CONTEXT<commands::GetItemsById>& aCtx );

    HANDLER_RESULT<commands::SelectionResponse>
    handleGetSelection( const HANDLER_CONTEXT<commands::GetSelection>& aCtx );

    HANDLER_RESULT<Empty> handleClearSelection( const HANDLER_CONTEXT<commands::ClearSelection>& aCtx );

    HANDLER_RESULT<commands::SelectionResponse>
    handleAddToSelection( const HANDLER_CONTEXT<commands::AddToSelection>& aCtx );

    HANDLER_RESULT<commands::SelectionResponse>
    handleRemoveFromSelection( const HANDLER_CONTEXT<commands::RemoveFromSelection>& aCtx );

    HANDLER_RESULT<Empty> handleFocusOnItems( const HANDLER_CONTEXT<commands::FocusOnItems>& aCtx );

    HANDLER_RESULT<types::RunJobResponse>
    handleRunSchematicJobExportSvg( const HANDLER_CONTEXT<kiapi::schematic::jobs::RunSchematicJobExportSvg>& aCtx );

    HANDLER_RESULT<types::RunJobResponse>
    handleRunSchematicJobExportDxf( const HANDLER_CONTEXT<kiapi::schematic::jobs::RunSchematicJobExportDxf>& aCtx );

    HANDLER_RESULT<types::RunJobResponse>
    handleRunSchematicJobExportPdf( const HANDLER_CONTEXT<kiapi::schematic::jobs::RunSchematicJobExportPdf>& aCtx );

    HANDLER_RESULT<types::RunJobResponse>
    handleRunSchematicJobExportPs( const HANDLER_CONTEXT<kiapi::schematic::jobs::RunSchematicJobExportPs>& aCtx );

    HANDLER_RESULT<types::RunJobResponse>
    handleRunSchematicJobExportPng( const HANDLER_CONTEXT<kiapi::schematic::jobs::RunSchematicJobExportPng>& aCtx );

    HANDLER_RESULT<types::RunJobResponse> handleRunSchematicJobExportNetlist(
            const HANDLER_CONTEXT<kiapi::schematic::jobs::RunSchematicJobExportNetlist>& aCtx );

    HANDLER_RESULT<types::RunJobResponse>
    handleRunSchematicJobExportBOM( const HANDLER_CONTEXT<kiapi::schematic::jobs::RunSchematicJobExportBOM>& aCtx );

    HANDLER_RESULT<kiapi::schematic::commands::SchematicHierarchyResponse>
    handleGetSchematicHierarchy( const HANDLER_CONTEXT<kiapi::schematic::commands::GetSchematicHierarchy>& aCtx );

    void packSheetInstance( kiapi::schematic::types::SheetInstance* aInstance, SCH_SHEET_PATH& aPath,
                            SCH_SHEET* aSheet );

    /// Serializes a schematic item into @p aOut, using path-aware packing for symbols and sheets.
    /// Returns false if the item could not be packed (e.g. a symbol/sheet missing instance data).
    bool packSchItem( google::protobuf::Any& aOut, SCH_ITEM* aItem, const SCH_SHEET_PATH& aPath );

    HANDLER_RESULT<kiapi::schematic::commands::SchematicNetlistResponse>
    handleGetSchematicNetlist( const HANDLER_CONTEXT<kiapi::schematic::commands::GetSchematicNetlist>& aCtx );

    HANDLER_RESULT<kiapi::common::commands::BackAnnotationResponse>
    handleUpdateSchematicFromBoard( const HANDLER_CONTEXT<kiapi::common::commands::UpdateSchematicFromBoard>& aCtx );

    HANDLER_RESULT<kiapi::internal::CrossProbeAnnounceResponse>
    handleCrossProbeAnnounce( const HANDLER_CONTEXT<kiapi::internal::CrossProbeAnnounce>& aCtx );

    HANDLER_RESULT<kiapi::internal::SyncSelectionResponse>
    handleSyncSelection( const HANDLER_CONTEXT<kiapi::internal::SyncSelection>& aCtx );

    HANDLER_RESULT<kiapi::internal::HighlightNetsResponse> handleHighlightNets(
            const HANDLER_CONTEXT<kiapi::internal::HighlightNets>& aCtx );

    HANDLER_RESULT<commands::VariantsResponse> handleGetVariants( const HANDLER_CONTEXT<commands::GetVariants>& aCtx );
    HANDLER_RESULT<Empty> handleAddVariant( const HANDLER_CONTEXT<commands::AddVariant>& aCtx );
    HANDLER_RESULT<Empty> handleDeleteVariant( const HANDLER_CONTEXT<commands::DeleteVariant>& aCtx );
    HANDLER_RESULT<Empty> handleRenameVariant( const HANDLER_CONTEXT<commands::RenameVariant>& aCtx );
    HANDLER_RESULT<Empty> handleCopyVariant( const HANDLER_CONTEXT<commands::CopyVariant>& aCtx );
    HANDLER_RESULT<Empty> handleSetVariantDescription( const HANDLER_CONTEXT<commands::SetVariantDescription>& aCtx );
    HANDLER_RESULT<Empty> handleSetCurrentVariant( const HANDLER_CONTEXT<commands::SetCurrentVariant>& aCtx );
    HANDLER_RESULT<commands::CurrentVariantResponse>
    handleGetCurrentVariant( const HANDLER_CONTEXT<commands::GetCurrentVariant>& aCtx );
    HANDLER_RESULT<commands::ExpandTextVariablesResponse>
    handleExpandTextVariables( const HANDLER_CONTEXT<commands::ExpandTextVariables>& aCtx );

    HANDLER_RESULT<kiapi::common::commands::PlaceFromLibraryResponse> handlePlaceSymbolFromLibrary(
            const HANDLER_CONTEXT<kiapi::schematic::commands::PlaceSymbolFromLibrary>& aCtx );
    HANDLER_RESULT<kiapi::common::tasks::StartTaskResponse> handleStartErcTask(
            const HANDLER_CONTEXT<kiapi::schematic::tasks::StartErcTask>& aCtx );

    HANDLER_RESULT<kiapi::schematic::tasks::ErcTaskResult> handleGetErcTaskResult(
            const HANDLER_CONTEXT<kiapi::schematic::tasks::GetErcTaskResult>& aCtx );

    class ERC_TASK;

    SCHEMATIC* schematic() const;

    SCH_EDIT_FRAME* frame() const;

    void filterValidSchTypes( std::set<KICAD_T>& aTypeList );

    /// Returns the sheet path's screen when one is given and it is found, or null.
    /// Otherwise, returns the editor's current sheet (or root sheet in headless mode).
    SCH_SCREEN* resolveScreenFromDocument( const DocumentSpecifier& aDocument ) const;

protected:

    HANDLER_RESULT<commands::GetDocumentModifiedStateResponse>
    handleGetDocumentModifiedState( const HANDLER_CONTEXT<commands::GetDocumentModifiedState>& aCtx ) override;

private:

    std::shared_ptr<SCH_CONTEXT> m_context;
    static std::set<KICAD_T>     s_allowedTypes;
};


#endif //KICAD_API_HANDLER_SCH_H
