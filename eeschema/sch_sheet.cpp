/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2016 Jean-Pierre Charras, jp.charras at wanadoo.fr
 * Copyright (C) 2023 CERN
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

#include <cstdlib>
#include <optional>

#include <bitmaps.h>
#include <core/mirror.h>
#include <core/kicad_algo.h>
#include <sch_draw_panel.h>
#include <trigo.h>
#include <sch_edit_frame.h>
#include <plotters/plotter.h>
#include <sch_plotter.h>
#include <string_utils.h>
#include <common.h>
#include <advanced_config.h>
#include <widgets/msgpanel.h>
#include <math/util.h>      // for KiROUND
#include <geometry/geometry_utils.h>
#include <increment.h>
#include <api/api_enums.h>
#include <api/api_utils.h>
#include <api/schematic/schematic_types.pb.h>
#include <sch_sheet.h>
#include <sch_sheet_path.h>
#include <sch_sheet_pin.h>
#include <sch_no_connect.h>
#include <sch_symbol.h>
#include <sch_painter.h>
#include <schematic.h>
#include <settings/settings_manager.h>
#include <trace_helpers.h>
#include <validators.h>
#include <properties/property_validators.h>
#include <properties/property.h>
#include <properties/property_mgr.h>
#include <diff_merge/property_value_converter.h>
#include <pgm_base.h>
#include <wx/log.h>


class SCH_SHEET_FIELD_PROPERTY : public PROPERTY_BASE
{
public:
    SCH_SHEET_FIELD_PROPERTY( const wxString& aName ) :
            PROPERTY_BASE( aName ),
            m_name( aName )
    {
        SetGroup( _HKI( "Fields" ) );

        if( aName == GetDefaultFieldName( FIELD_T::SHEET_REF_SUFFIX, UNTRANSLATED ) )
        {
            SetValidator( []( const wxAny&& aValue, EDA_ITEM* ) -> VALIDATOR_RESULT
                          {
                              wxString value;

                              if( !aValue.GetAs( &value ) )
                                  return {};

                              wxString msg = GetFieldValidationErrorMessage( FIELD_T::SHEET_REF_SUFFIX, value );

                              if( msg.empty() )
                                  return {};

                              return std::make_unique<VALIDATION_ERROR_MSG>( msg );
                          } );
        }
    }

    size_t OwnerHash() const override { return TYPE_HASH( SCH_SHEET ); }
    size_t BaseHash() const override { return TYPE_HASH( SCH_SHEET ); }
    size_t TypeHash() const override { return TYPE_HASH( wxString ); }

private:
    void setter( void* obj, wxAny& v ) override
    {
        wxString value;

        if( !v.GetAs( &value ) )
            return;

        SCH_SHEET* sheet = static_cast<SCH_SHEET*>( obj );
        SCH_FIELD* field = sheet->GetField( m_name );

        wxString              variantName;
        const SCH_SHEET_PATH* sheetPath = nullptr;

        if( sheet->Schematic() )
        {
            variantName = sheet->Schematic()->GetCurrentVariant();
            sheetPath = &sheet->Schematic()->CurrentSheet();
        }

        if( !field )
            field = sheet->AddField( SCH_FIELD( sheet, FIELD_T::SHEET_USER, m_name ) );

        field->SetText( value, sheetPath, variantName );
    }

    wxAny getter( const void* obj ) const override
    {
        const SCH_SHEET* sheet = static_cast<const SCH_SHEET*>( obj );
        const SCH_FIELD* field = sheet->GetField( m_name );

        if( !field )
            return wxAny();

        wxString              variantName;
        const SCH_SHEET_PATH* sheetPath = nullptr;

        if( sheet->Schematic() )
        {
            variantName = sheet->Schematic()->GetCurrentVariant();
            sheetPath = &sheet->Schematic()->CurrentSheet();
        }

        wxString text;

        if( !variantName.IsEmpty() && sheetPath )
            text = field->GetText( sheetPath, variantName );
        else
            text = field->GetText();

        return wxAny( text );
    }

private:
    wxString m_name;
};


SCH_SHEET::SCH_SHEET( EDA_ITEM* aParent, const VECTOR2I& aPos, VECTOR2I aSize ) :
        SCH_ITEM( aParent, SCH_SHEET_T ),
        m_excludedFromSim( false ),
        m_excludedFromBOM( false ),
        m_excludedFromBoard( false ),
        m_DNP( false )
{
    m_layer = LAYER_SHEET;
    m_pos = aPos;
    m_size = aSize;
    m_screen = nullptr;

    m_borderWidth = 0;
    m_borderColor = COLOR4D::UNSPECIFIED;
    m_backgroundColor = COLOR4D::UNSPECIFIED;
    m_fieldsAutoplaced = AUTOPLACE_AUTO;

    m_fields.emplace_back( this, FIELD_T::SHEET_NAME, GetDefaultFieldName( FIELD_T::SHEET_NAME, TRANSLATED ) );
    m_fields.emplace_back( this, FIELD_T::SHEET_FILENAME, GetDefaultFieldName( FIELD_T::SHEET_FILENAME, TRANSLATED ) );

    AutoplaceFields( nullptr, m_fieldsAutoplaced );
}


void SCH_SHEET::Serialize( google::protobuf::Any& aContainer ) const
{
    using namespace kiapi::common;
    using namespace kiapi::common::types;
    using namespace kiapi::schematic::types;

    SheetSymbol sheet;

    sheet.mutable_id()->set_value( m_Uuid.AsStdString() );
    PackVector2( *sheet.mutable_position(), GetPosition(), schIUScale );
    PackVector2( *sheet.mutable_size(), GetSize(), schIUScale );
    sheet.set_locked( IsLocked() ? LockedState::LS_LOCKED : LockedState::LS_UNLOCKED );
    sheet.set_fields_autoplaced( GetFieldsAutoplaced() != AUTOPLACE_NONE );
    sheet.set_exclude_from_sim( GetExcludedFromSim() );
    sheet.set_exclude_from_bom( GetExcludedFromBOM() );
    sheet.set_exclude_from_board( GetExcludedFromBoard() );
    sheet.set_dnp( GetDNP() );

    StrokeAttributes* borderStroke = sheet.mutable_border_stroke();
    PackDistance( *borderStroke->mutable_width(), GetBorderWidth(), schIUScale );
    borderStroke->set_style( ToProtoEnum<LINE_STYLE, StrokeLineStyle>( LINE_STYLE::SOLID ) );

    if( GetBorderColor() != COLOR4D::UNSPECIFIED )
        PackColor( *borderStroke->mutable_color(), GetBorderColor() );

    GraphicFillAttributes* fill = sheet.mutable_fill();
    fill->set_fill_type( GetBackgroundColor() == COLOR4D::UNSPECIFIED ? GraphicFillType::GFT_UNFILLED
                                                                      : GraphicFillType::GFT_FILLED_WITH_COLOR );

    if( GetBackgroundColor() != COLOR4D::UNSPECIFIED )
        PackColor( *fill->mutable_color(), GetBackgroundColor() );

    GetField( FIELD_T::SHEET_NAME )->Serialize( *sheet.mutable_name_field(), schIUScale );
    GetField( FIELD_T::SHEET_FILENAME )->Serialize( *sheet.mutable_filename_field(), schIUScale );

    for( const SCH_FIELD& field : GetFields() )
    {
        if( field.IsMandatory() )
            continue;

        field.Serialize( *sheet.add_user_fields(), schIUScale );
    }

    for( const SCH_SHEET_PIN* pin : GetPins() )
        pin->Serialize( *sheet.add_pins() );

    kiapi::common::PackCustomProperties( sheet.mutable_custom_properties(), *this );

    if( !aContainer.PackFrom( sheet ) )
        wxFAIL_MSG( wxT( "Failed to pack SCH_SHEET" ) );
}


bool SCH_SHEET::Deserialize( const google::protobuf::Any& aContainer )
{
    using namespace kiapi::common;
    using namespace kiapi::common::types;
    using namespace kiapi::schematic::types;

    SheetSymbol sheet;

    if( !aContainer.UnpackTo( &sheet ) )
        return false;

    if( SCH_SCREEN* screen = GetParentScreen() )
        screen->BumpConnectivityRevision();

    const_cast<::KIID&>( m_Uuid ) = ::KIID( sheet.id().value() );
    SetPosition( UnpackVector2( sheet.position(), schIUScale ) );
    SetSize( UnpackVector2( sheet.size(), schIUScale ) );
    SetLocked( sheet.locked() == LockedState::LS_LOCKED );
    SetFieldsAutoplaced( sheet.fields_autoplaced() ? AUTOPLACE_AUTO : AUTOPLACE_NONE );
    SetExcludedFromSim( sheet.exclude_from_sim() );
    SetExcludedFromBOM( sheet.exclude_from_bom() );
    SetExcludedFromBoard( sheet.exclude_from_board() );
    SetDNP( sheet.dnp() );
    kiapi::common::UnpackCustomProperties( sheet.custom_properties(), *this );

    SetBorderWidth( UnpackDistance( sheet.border_stroke().width(), schIUScale ) );
    SetBorderColor( sheet.border_stroke().has_color() ? UnpackColor( sheet.border_stroke().color() )
                                                      : COLOR4D::UNSPECIFIED );

    if( sheet.fill().fill_type() == GraphicFillType::GFT_UNFILLED || !sheet.fill().has_color() )
        SetBackgroundColor( COLOR4D::UNSPECIFIED );
    else
        SetBackgroundColor( UnpackColor( sheet.fill().color() ) );

    for( SCH_SHEET_PIN* pin : m_pins )
        delete pin;

    m_pins.clear();

    m_fields.clear();
    m_fields.emplace_back( this, FIELD_T::SHEET_NAME, GetDefaultFieldName( FIELD_T::SHEET_NAME, TRANSLATED ) );
    m_fields.emplace_back( this, FIELD_T::SHEET_FILENAME, GetDefaultFieldName( FIELD_T::SHEET_FILENAME, TRANSLATED ) );

    GetField( FIELD_T::SHEET_NAME )->Deserialize( sheet.name_field(), schIUScale );
    GetField( FIELD_T::SHEET_FILENAME )->Deserialize( sheet.filename_field(), schIUScale );

    for( const auto& field : sheet.user_fields() )
    {
        m_fields.emplace_back( this, FIELD_T::SHEET_USER );
        m_fields.back().Deserialize( field, schIUScale );
    }

    for( const auto& pinProto : sheet.pins() )
    {
        std::unique_ptr<SCH_SHEET_PIN> pin = std::make_unique<SCH_SHEET_PIN>( this );

        if( !pin->Deserialize( pinProto ) )
            return false;

        AddPin( pin.release() );
    }

    kiapi::common::UnpackCustomProperties( sheet.custom_properties(), *this );
    return true;
}


SCH_SHEET::SCH_SHEET( const SCH_SHEET& aSheet ) :
    SCH_ITEM( aSheet )
{
    m_pos = aSheet.m_pos;
    m_size = aSheet.m_size;
    m_layer = aSheet.m_layer;
    const_cast<KIID&>( m_Uuid ) = aSheet.m_Uuid;
    m_fields = aSheet.m_fields;
    m_fieldsAutoplaced = aSheet.m_fieldsAutoplaced;
    m_screen = aSheet.m_screen;

    m_excludedFromSim = aSheet.m_excludedFromSim;
    m_excludedFromBOM = aSheet.m_excludedFromBOM;
    m_excludedFromBoard = aSheet.m_excludedFromBoard;
    m_DNP = aSheet.m_DNP;

    m_borderWidth = aSheet.m_borderWidth;
    m_borderColor = aSheet.m_borderColor;
    m_backgroundColor = aSheet.m_backgroundColor;
    m_instances = aSheet.m_instances;

    for( SCH_SHEET_PIN* pin : aSheet.m_pins )
    {
        m_pins.emplace_back( new SCH_SHEET_PIN( *pin ) );
        m_pins.back()->SetParent( this );
    }

    for( SCH_FIELD& field : m_fields )
        field.SetParent( this );

    if( m_screen )
        m_screen->IncRefCount();
}


SCH_SHEET::~SCH_SHEET()
{
    // also, look at the associated sheet & its reference count
    // perhaps it should be deleted also.
    if( m_screen )
    {
        m_screen->DecRefCount();

        if( m_screen->GetRefCount() == 0 )
            delete m_screen;
    }

    // We own our pins; delete them
    for( SCH_SHEET_PIN* pin : m_pins )
        delete pin;
}


std::vector<PROPERTY_BASE*> SCH_SHEET::GetDynamicProperties() const
{
    std::vector<PROPERTY_BASE*> props;

    auto getOrCreate = [&]( const wxString& aName )
    {
        auto it = m_dynamicPropertyCache.find( aName );

        if( it == m_dynamicPropertyCache.end() )
        {
            auto prop = std::make_unique<SCH_SHEET_FIELD_PROPERTY>( aName );
            it = m_dynamicPropertyCache.emplace( aName, std::move( prop ) ).first;
        }

        return it->second.get();
    };


    for( const SCH_FIELD& field : GetFields() )
    {
        if( field.IsMandatory() )
        {
            if( field.IsPrivate() )
                continue;

            const wxString& name = field.GetUntranslatedName();

            if( PROPERTY_MANAGER::Instance().GetProperty( TYPE_HASH( SCH_SHEET ), name ) )
                continue;

            props.push_back( getOrCreate( name ) );
        }
    }

    std::vector<const SCH_FIELD*> userFields;

    for( const SCH_FIELD& field : GetFields() )
    {
        if( field.IsMandatory() )
            continue;

        if( field.IsPrivate() )
            continue;

        userFields.push_back( &field );
    }

    std::ranges::sort( userFields,
                       []( const SCH_FIELD* a, const SCH_FIELD* b )
                       {
                           return a->GetUntranslatedName().CmpNoCase( b->GetUntranslatedName() ) < 0;
                       } );

    for( const SCH_FIELD* field : userFields )
    {
        const wxString& name = field->GetUntranslatedName();
        props.push_back( getOrCreate( name ) );
    }

    for( PROPERTY_BASE* prop : GetCustomPropertiesAsInspectables() )
        props.push_back( prop );

    return props;
}


EDA_ITEM* SCH_SHEET::Clone() const
{
    return new SCH_SHEET( *this );
}


void SCH_SHEET::SetScreen( SCH_SCREEN* aScreen )
{
    if( aScreen == m_screen )
        return;

    if( m_screen != nullptr )
    {
        m_screen->DecRefCount();

        if( m_screen->GetRefCount() == 0 )
        {
            delete m_screen;
            m_screen = nullptr;
        }
    }

    m_screen = aScreen;

    if( m_screen )
        m_screen->IncRefCount();
}


void SCH_SHEET::SyncUuidToScreen()
{
    wxCHECK_RET( m_screen, wxS( "Cannot sync a sheet UUID without a screen" ) );

    const_cast<KIID&>( m_Uuid ) = m_screen->GetUuid();
}


int SCH_SHEET::GetScreenCount() const
{
    if( m_screen == nullptr )
        return 0;

    return m_screen->GetRefCount();
}


bool SCH_SHEET::IsVirtualRootSheet() const
{
    wxCHECK_MSG( Schematic(), false, "Can't call IsVirtualRootSheet without setting a schematic" );

    return m_Uuid == niluuid;
}


bool SCH_SHEET::IsTopLevelSheet() const
{
    wxCHECK_MSG( Schematic(), false, "Can't call IsTopLevelSheet without setting a schematic" );

    return Schematic()->IsTopLevelSheet( this );
}


void SCH_SHEET::GetContextualTextVars( wxArrayString* aVars ) const
{
    auto add =
            [&]( const wxString& aVar )
            {
                if( !alg::contains( *aVars, aVar ) )
                    aVars->push_back( aVar );
            };

    for( const SCH_FIELD& field : m_fields )
    {
        if( field.IsMandatory() )
            add( field.GetUntranslatedName().Upper() );
        else
            add( field.GetName() );
    }

    SCH_SHEET_PATH sheetPath = findSelf();

    if( sheetPath.size() >= 2 )
    {
        sheetPath.pop_back();
        sheetPath.Last()->GetContextualTextVars( aVars );
    }
    else if( Schematic() )
    {
        Schematic()->GetContextualTextVars( aVars );
    }

    add( wxT( "#" ) );
    add( wxT( "##" ) );
    add( wxT( "SHEETPATH" ) );
    add( wxT( "EXCLUDE_FROM_BOM" ) );
    add( wxT( "EXCLUDE_FROM_BOARD" ) );
    add( wxT( "EXCLUDE_FROM_SIM" ) );
    add( wxT( "DNP" ) );
    add( wxT( "ERC_ERROR <message_text>" ) );
    add( wxT( "ERC_WARNING <message_text>" ) );

    AppendCustomPropertyTextVars( aVars );

    if( m_screen )
        m_screen->GetTitleBlock().GetContextualTextVars( aVars );
}


bool SCH_SHEET::ResolveTextVar( const SCH_SHEET_PATH* aPath, wxString* token, int aDepth ) const
{
    wxCHECK( aPath, false );

    SCHEMATIC* schematic = Schematic();

    if( !schematic )
        return false;

    if( token->Contains( ':' ) )
    {
        if( schematic->ResolveCrossReference( token, aDepth + 1 ) )
            return true;
    }

    for( const SCH_FIELD& field : m_fields )
    {
        wxString fieldName = field.IsMandatory() ? field.GetUntranslatedName().Upper()
                                                 : field.GetName();

        if( token->IsSameAs( fieldName ) )
        {
            // Sheet instances (and their variant fields) are keyed by the parent path
            SCH_SHEET_PATH parentPath = *aPath;

            if( !parentPath.empty() && parentPath.Last() == this )
                parentPath.pop_back();

            *token = field.GetShownText( &parentPath, INTERNAL, schematic->GetCurrentVariant(), aDepth + 1 );
            return true;
        }
    }

    PROJECT* project = &schematic->Project();
    wxString variant = schematic->GetCurrentVariant();

    // We cannot resolve text variables initially on load as we need to first load the screen and
    // then parse the hierarchy.  So skip the resolution if the screen isn't set yet
    if( m_screen && m_screen->GetTitleBlock().TextVarResolver( token, project, INTERNAL ) )
        return true;

    if( token->IsSameAs( wxT( "#" ) ) )
    {
        *token = wxString::Format( "%s", aPath->GetPageNumber() );
        return true;
    }
    else if( token->IsSameAs( wxT( "##" ) ) )
    {
        *token = wxString::Format( wxT( "%d" ), (int) schematic->Hierarchy().size() );
        return true;
    }
    else if( token->IsSameAs( wxT( "SHEETPATH" ) ) )
    {
        *token = aPath->PathHumanReadable();
        return true;
    }
    else if( token->IsSameAs( wxT( "EXCLUDE_FROM_BOM" ) ) )
    {
        *token = wxEmptyString;

        if( aPath->GetExcludedFromBOM( variant ) || this->ResolveExcludedFromBOM( aPath, variant ) )
            *token = wxS( "Excluded from BOM" );

        return true;
    }
    else if( token->IsSameAs( wxT( "EXCLUDE_FROM_BOARD" ) ) )
    {
        *token = wxEmptyString;

        if( aPath->GetExcludedFromBoard( variant ) || this->ResolveExcludedFromBoard( aPath, variant ) )
            *token = wxS( "Excluded from board" );

        return true;
    }
    else if( token->IsSameAs( wxT( "EXCLUDE_FROM_SIM" ) ) )
    {
        *token = wxEmptyString;

        if( aPath->GetExcludedFromSim( variant ) || this->ResolveExcludedFromSim( aPath, variant ) )
            *token = wxS( "Excluded from simulation" );

        return true;
    }
    else if( token->IsSameAs( wxT( "DNP" ) ) )
    {
        *token = wxEmptyString;

        if( aPath->GetDNP( variant ) || this->ResolveDNP( aPath, variant ) )
            *token = wxS( "DNP" );

        return true;
    }
    else if( token->StartsWith( wxS( "PROPERTY." ) ) )
    {
        wxString propertyName = token->AfterFirst( '.' );

        std::vector<PROPERTY_BASE*> dynamicProperties = GetDynamicProperties();
        PROPERTY_BASE* property = FindPropertyForTextVar( TYPE_HASH( *this ), dynamicProperties, propertyName );

        if( !property && propertyName.Contains( wxS( "_" ) ) )
        {
            propertyName.Replace( wxS( "_" ), wxS( " " ) );
            property = FindPropertyForTextVar( TYPE_HASH( *this ), dynamicProperties, propertyName );
        }

        if( !property || property->IsHiddenFromPropertiesManager() )
            return false;

        PROPERTY_MANAGER& propMgr = PROPERTY_MANAGER::Instance();

        if( !propMgr.IsAvailableFor( TYPE_HASH( *this ), property, const_cast<SCH_SHEET*>( this ) ) )
            return false;

        wxAny sourceValue = Get( property );
        KICAD_DIFF::DIFF_VALUE value = KICAD_DIFF::WxAnyToDiffValue( sourceValue, property );

        if( value.GetType() == KICAD_DIFF::DIFF_VALUE::T::NONE )
            return false;

        *token = value.ToDisplayString( EDA_UNITS::MILS, schIUScale );
        return true;
    }

    // See if parent can resolve it (these will recurse to ancestors)

    if( aPath->size() >= 2 )
    {
        SCH_SHEET_PATH path = *aPath;
        path.pop_back();

        if( path.Last()->ResolveTextVar( &path, token, aDepth + 1 ) )
            return true;
    }
    else
    {
        if( schematic->ResolveTextVar( aPath, token, aDepth + 1 ) )
            return true;
    }

    return false;
}


void SCH_SHEET::swapData( SCH_ITEM* aItem )
{
    wxCHECK_RET( aItem->Type() == SCH_SHEET_T,
                 wxString::Format( wxT( "SCH_SHEET object cannot swap data with %s object." ),
                                   aItem->GetClass() ) );

    SCH_SHEET* sheet = ( SCH_SHEET* ) aItem;

    std::swap( m_pos, sheet->m_pos );
    std::swap( m_size, sheet->m_size );
    m_fields.swap( sheet->m_fields );
    m_pins.swap( sheet->m_pins );

    // Update parent pointers after swapping.
    for( SCH_SHEET_PIN* sheetPin : m_pins )
        sheetPin->SetParent( this );

    for( SCH_SHEET_PIN* sheetPin : sheet->m_pins )
        sheetPin->SetParent( sheet );

    for( SCH_FIELD& field : m_fields )
        field.SetParent( this );

    for( SCH_FIELD& field : sheet->m_fields )
        field.SetParent( sheet );

    std::swap( m_excludedFromSim, sheet->m_excludedFromSim );
    std::swap( m_excludedFromBOM, sheet->m_excludedFromBOM );
    std::swap( m_excludedFromBoard, sheet->m_excludedFromBoard );
    std::swap( m_DNP, sheet->m_DNP );

    std::swap( m_borderWidth, sheet->m_borderWidth );
    std::swap( m_borderColor, sheet->m_borderColor );
    std::swap( m_backgroundColor, sheet->m_backgroundColor );
    std::swap( m_instances, sheet->m_instances );
}


SCH_FIELD* SCH_SHEET::GetField( FIELD_T aFieldType )
{
    if( SCH_FIELD* field = FindField( m_fields, aFieldType ) )
        return field;

    m_fields.emplace_back( this, aFieldType );
    return &m_fields.back();
}


const SCH_FIELD* SCH_SHEET::GetField( FIELD_T aFieldType ) const
{
    return FindField( m_fields, aFieldType );
}


wxString SCH_SHEET::GetRefSuffix( const SCH_SHEET_PATH& aParentPath ) const
{
    const SCH_FIELD* suffixField = GetField( FIELD_T::SHEET_REF_SUFFIX );

    if( !suffixField )
        return wxEmptyString;

    return ResolveRefSuffix( suffixField->GetText(), aParentPath );
}


wxString SCH_SHEET::ResolveRefSuffix( const wxString& aText, const SCH_SHEET_PATH& aParentPath ) const
{
    if( aText.IsEmpty() )
        return wxEmptyString;

    const SCH_FIELD* suffixField = GetField( FIELD_T::SHEET_REF_SUFFIX );
    const int maxDepth = ADVANCED_CFG::GetCfg().m_ResolveTextRecursionDepth;
    int       depth = 0;

    // Only base user fields on this path resolve, so every input reaches the cache through a commit
    std::function<bool( wxString* )> resolver =
            [&]( wxString* aToken ) -> bool
            {
                const SCH_FIELD* field = GetField( *aToken );

                for( size_t ii = aParentPath.size(); !field && ii > 0; --ii )
                    field = std::as_const( *aParentPath.at( ii - 1 ) ).GetField( *aToken );

                // Saves rewrite the mandatory file name field without a commit
                if( !field || field == suffixField || field->IsMandatory() )
                    return false;

                wxString value = UnescapeString( field->GetText() );

                if( value.Contains( wxS( "${" ) ) && depth < maxDepth )
                {
                    ++depth;
                    value = ExpandTextVars( value, &resolver, FOR_ERC_DRC, depth );
                    --depth;
                }

                *aToken = value;
                return true;
            };

    // INTERNAL would drop fields named like ERC_WARNING*, which are ordinary fields here
    wxString suffix = ExpandTextVars( UnescapeString( aText ), &resolver, FOR_ERC_DRC );
    FinalizeTextVarExpansion( suffix, INTERNAL );
    return suffix;
}


wxString SCH_SHEET::NextRefSuffix( const wxString& aSuffix, const std::set<wxString>& aInUse,
                                   const std::function<bool( const wxString& )>& aIsTaken )
{
    auto taken =
            [&]( const wxString& aCandidate )
            {
                return aInUse.contains( aCandidate ) || ( aIsTaken && aIsTaken( aCandidate ) );
            };

    if( aSuffix.IsEmpty() || !taken( aSuffix ) )
        return aSuffix;

    auto splitTail =
            []( const wxString& aText, auto aIsTailChar ) -> size_t
            {
                size_t stem = aText.length();

                while( stem > 0 && aIsTailChar( aText[stem - 1] ) )
                    --stem;

                return stem;
            };

    auto isDigit = []( wxUniChar c ) { return c >= '0' && c <= '9'; };
    auto isUpper = []( wxUniChar c ) { return c >= 'A' && c <= 'Z'; };
    auto isLower = []( wxUniChar c ) { return c >= 'a' && c <= 'z'; };

    size_t digitStem = splitTail( aSuffix, isDigit );

    if( digitStem < aSuffix.length() )
    {
        wxString stem = aSuffix.Left( digitStem );
        size_t   width = aSuffix.length() - digitStem;
        wxULongLong_t highest = 0;

        for( const wxString& used : aInUse )
        {
            wxULongLong_t value = 0;

            if( used.StartsWith( stem ) && used.length() > stem.length()
                    && splitTail( used, isDigit ) == stem.length()
                    && used.Mid( stem.length() ).ToULongLong( &value ) )
            {
                highest = std::max( highest, value );
            }
        }

        // A wrapped counter restarts at zero, so it still needs the in-use check
        for( wxULongLong_t next = highest + 1; ; ++next )
        {
            wxString candidate = stem + wxString::Format( wxS( "%0*" wxLongLongFmtSpec "u" ), (int) width, next );

            if( !taken( candidate ) )
                return candidate;
        }
    }

    // Longer letter runs are words such as _LEFT, not a series
    auto letterSeries =
            [&]( auto aIsLetter, bool aLower ) -> std::optional<wxString>
            {
                static const wxString alphabet = wxS( "ABCDEFGHIJKLMNOPQRSTUVWXYZ" );

                size_t stem = splitTail( aSuffix, aIsLetter );
                size_t run = aSuffix.length() - stem;

                if( run == 0 || run > 2 )
                    return std::nullopt;

                wxString prefix = aSuffix.Left( stem );
                int      highest = -1;

                for( const wxString& used : aInUse )
                {
                    size_t usedStem = splitTail( used, aIsLetter );

                    if( usedStem == stem && used.length() - usedStem <= 2 && used.StartsWith( prefix ) )
                        highest = std::max( highest, IndexFromAlphabetic( used.Mid( stem ).Upper(), alphabet ) );
                }

                // Overflow such as _ZZ to _AAA leaves the series, so skip what it already holds
                for( int next = highest + 1; ; ++next )
                {
                    wxString letters = AlphabeticFromIndex( next, alphabet, true );

                    if( aLower )
                        letters.MakeLower();

                    if( !taken( prefix + letters ) )
                        return prefix + letters;
                }
            };

    if( std::optional<wxString> next = letterSeries( isUpper, false ) )
        return *next;

    if( std::optional<wxString> next = letterSeries( isLower, true ) )
        return *next;

    return aSuffix;
}


wxString SCH_SHEET::GetFullRefSuffixProp() const
{
    const SCHEMATIC* schematic = Schematic();

    if( !schematic )
        return wxEmptyString;

    SCH_SHEET_PATH path = schematic->CurrentSheet();
    path.push_back( const_cast<SCH_SHEET*>( this ) );
    return schematic->GetRefSuffix( path );
}


SCH_FIELD* SCH_SHEET::GetField( const wxString& aFieldName )
{
    return FindField( m_fields, aFieldName );
}


const SCH_FIELD* SCH_SHEET::GetField( const wxString& aFieldName ) const
{
    return FindField( m_fields, aFieldName );
}


int SCH_SHEET::GetNextFieldOrdinal() const
{
    return NextFieldOrdinal( m_fields );
}


void SCH_SHEET::SetFields( const std::vector<SCH_FIELD>& aFields )
{
    m_fields = aFields;

    // Make sure that we get the UNIX variant of the file path
    SetFileName( GetField( FIELD_T::SHEET_FILENAME )->GetText() );
}


SCH_FIELD* SCH_SHEET::AddField( const SCH_FIELD& aField )
{
    m_fields.emplace_back( aField );

    invalidateConnectivity();

    return &m_fields.back();
}


void SCH_SHEET::SetFieldText( SCH_FIELD* aField, const wxString& aFieldName, const wxString& aFieldText,
                              const SCH_SHEET_PATH* aPath, const wxString& aVariantName )
{
    switch( aField->GetId() )
    {
    case FIELD_T::SHEET_FILENAME:
    {
        // File names are stored using unix separators.
        wxString tmp = aFieldText;
        tmp.Replace( wxT( "\\" ), wxT( "/" ) );
        GetField( FIELD_T::SHEET_FILENAME )->SetText( tmp );
        break;
    }

    case FIELD_T::SHEET_NAME:
    case FIELD_T::SHEET_REF_SUFFIX:
        aField->SetText( aFieldText );
        break;

    default:
    {
        wxString defaultText = aField->GetText( aPath );

        if( aVariantName.IsEmpty() )
        {
            if( aFieldText != defaultText )
                aField->SetText( aFieldText );
        }
        else
        {
            SCH_SHEET_INSTANCE* instance = getInstance( *aPath );

            wxCHECK( instance, /* void */ );

            bool changed = false;

            if( instance->m_Variants.contains( aVariantName ) )
            {
                auto& fields = instance->m_Variants[aVariantName].m_Fields;

                if( aFieldText != defaultText )
                {
                    auto [entry, inserted] = fields.try_emplace( aFieldName, aFieldText );
                    changed = inserted || std::exchange( entry->second, aFieldText ) != aFieldText;
                }
                else
                {
                    changed = fields.erase( aFieldName ) != 0;
                }
            }
            else if( aFieldText != defaultText )
            {
                SCH_SHEET_VARIANT newVariant( aVariantName );

                newVariant.InitializeAttributes( *this );
                newVariant.m_Fields[aFieldName] = aFieldText;
                instance->m_Variants.insert( std::make_pair( aVariantName, newVariant ) );
                changed = true;
            }

            if( changed )
                invalidateConnectivity();
        }

        break;
    }
    }
}


void SCH_SHEET::SetFieldText( const wxString& aFieldName, const wxString& aFieldText, const SCH_SHEET_PATH* aPath,
                              const wxString& aVariantName )
{
    wxCHECK_MSG( !aFieldName.IsEmpty(), /* void */, wxT( "Can't set text on a field with no name!" ) );

    SCH_FIELD* field = GetField( aFieldName );

    wxCHECK_MSG( field, /* void */, wxT( "Can't set text on a field not yet added to the sheet!" ) );

    SetFieldText( field, aFieldName, aFieldText, aPath, aVariantName );
}


wxString SCH_SHEET::GetFieldText( const SCH_FIELD* aField, const wxString& aFieldName, const SCH_SHEET_PATH* aPath,
                                  const wxString& aVariantName ) const
{
    switch( aField->GetId() )
    {
    case FIELD_T::REFERENCE:
    case FIELD_T::FOOTPRINT:
    case FIELD_T::SHEET_REF_SUFFIX:
        return aField->GetText();
        break;

    default:
        if( aVariantName.IsEmpty() )
        {
            return aField->GetText();
        }
        else
        {
            const SCH_SHEET_INSTANCE* instance = getInstance( *aPath );

            if( instance && instance->m_Variants.contains( aVariantName )
                && instance->m_Variants.at( aVariantName ).m_Fields.contains( aFieldName ) )
            {
                return instance->m_Variants.at( aVariantName ).m_Fields.at( aFieldName );
            }
        }

        break;
    }

    return aField->GetText();
}


wxString SCH_SHEET::GetFieldText( const wxString& aFieldName, const SCH_SHEET_PATH* aPath,
                                  const wxString& aVariantName ) const
{
    wxCHECK_MSG( !aFieldName.IsEmpty(), wxEmptyString, wxT( "Can't get text from a field with no name!" ) );

    const SCH_FIELD* field = GetField( aFieldName );

    wxCHECK_MSG( field, wxEmptyString, wxT( "Can't get text from a field not yet added to the sheet!" ) );

    return GetFieldText( field, aFieldName, aPath, aVariantName );
}


void SCH_SHEET::AddPin( SCH_SHEET_PIN* aSheetPin )
{
    wxCHECK2( aSheetPin != nullptr, return );
    wxASSERT( aSheetPin->Type() == SCH_SHEET_PIN_T );

    if( SCH_SCREEN* screen = GetParentScreen() )
        screen->BumpConnectivityRevision();

    aSheetPin->SetParent( this );
    m_pins.push_back( aSheetPin );
    renumberPins();
}


void SCH_SHEET::RemovePin( const SCH_SHEET_PIN* aSheetPin )
{
    wxCHECK2( aSheetPin != nullptr, return );
    wxASSERT( aSheetPin->Type() == SCH_SHEET_PIN_T );

    for( auto i = m_pins.begin(); i < m_pins.end(); ++i )
    {
        if( *i == aSheetPin )
        {
            if( SCH_SCREEN* screen = GetParentScreen() )
                screen->BumpConnectivityRevision();

            m_pins.erase( i );
            delete aSheetPin;

            renumberPins();
            return;
        }
    }
}


bool SCH_SHEET::HasPin( const wxString& aName ) const
{
    for( SCH_SHEET_PIN* pin : m_pins )
    {
        if( pin->GetText().Cmp( aName ) == 0 )
            return true;
    }

    return false;
}


bool SCH_SHEET::doIsConnected( const VECTOR2I& aPosition ) const
{
    for( SCH_SHEET_PIN* sheetPin : m_pins )
    {
        if( sheetPin->GetPosition() == aPosition )
            return true;
    }

    return false;
}


bool SCH_SHEET::IsVerticalOrientation() const
{
    int leftRight = 0;
    int topBottom = 0;

    for( SCH_SHEET_PIN* pin : m_pins )
    {
        switch( pin->GetSide() )
        {
        case SHEET_SIDE::LEFT:   leftRight++; break;
        case SHEET_SIDE::RIGHT:  leftRight++; break;
        case SHEET_SIDE::TOP:    topBottom++; break;
        case SHEET_SIDE::BOTTOM: topBottom++; break;
        default:                              break;
        }
    }

    return topBottom > 0 && leftRight == 0;
}


bool SCH_SHEET::HasUndefinedPins() const
{
    if( !m_screen )
        return false;

    for( SCH_SHEET_PIN* pin : m_pins )
    {
        /* Search the schematic for a hierarchical label corresponding to this sheet label. */
        const SCH_HIERLABEL* HLabel = nullptr;

        for( SCH_ITEM* aItem : m_screen->Items().OfType( SCH_HIER_LABEL_T ) )
        {
            if( !pin->GetText().Cmp( static_cast<SCH_HIERLABEL*>( aItem )->GetText() ) )
            {
                HLabel = static_cast<SCH_HIERLABEL*>( aItem );
                break;
            }
        }

        if( HLabel == nullptr ) // Corresponding hierarchical label not found.
            return true;
    }

    return false;
}


int bumpToNextGrid( const int aVal, const int aDirection )
{
    constexpr int gridSize = schIUScale.MilsToIU( 50 );

    int base = aVal / gridSize;
    int excess = abs( aVal % gridSize );

    // Use floor division for negative coordinates between grid lines.
    if( aVal < 0 && excess > 0 )
        --base;

    if( aDirection > 0 )
    {
        return ( base + 1 ) * gridSize;
    }
    else if( excess > 0 )
    {
        return ( base ) * gridSize;
    }
    else
    {
        return ( base - 1 ) * gridSize;
    }
}


int SCH_SHEET::GetMinWidth( bool aFromLeft ) const
{
    int pinsLeft = m_pos.x + m_size.x;
    int pinsRight = m_pos.x;

    for( SCH_SHEET_PIN* pin : m_pins)
    {
        SHEET_SIDE edge = pin->GetSide();

        if( edge == SHEET_SIDE::TOP || edge == SHEET_SIDE::BOTTOM )
        {
            BOX2I pinRect = pin->GetBoundingBox();

            pinsLeft = std::min( pinsLeft, pinRect.GetLeft() );
            pinsRight = std::max( pinsRight, pinRect.GetRight() );
        }
    }

    pinsLeft = bumpToNextGrid( pinsLeft, -1 );
    pinsRight = bumpToNextGrid( pinsRight, 1 );

    int pinMinWidth;

    if( pinsLeft >= pinsRight )
        pinMinWidth = 0;
    else if( aFromLeft )
        pinMinWidth = pinsRight - m_pos.x;
    else
        pinMinWidth = m_pos.x + m_size.x - pinsLeft;

    return std::max( pinMinWidth, schIUScale.MilsToIU( MIN_SHEET_WIDTH ) );
}


int SCH_SHEET::GetMinHeight( bool aFromTop ) const
{
    int pinsTop = m_pos.y + m_size.y;
    int pinsBottom = m_pos.y;

    for( SCH_SHEET_PIN* pin : m_pins )
    {
        SHEET_SIDE edge = pin->GetSide();

        if( edge == SHEET_SIDE::RIGHT || edge == SHEET_SIDE::LEFT )
        {
            BOX2I pinRect = pin->GetBoundingBox();

            pinsTop = std::min( pinsTop, pinRect.GetTop() );
            pinsBottom = std::max( pinsBottom, pinRect.GetBottom() );
        }
    }

    pinsTop = bumpToNextGrid( pinsTop, -1 );
    pinsBottom = bumpToNextGrid( pinsBottom, 1 );

    int pinMinHeight;

    if( pinsTop >= pinsBottom )
        pinMinHeight = 0;
    else if( aFromTop )
        pinMinHeight = pinsBottom - m_pos.y;
    else
        pinMinHeight = m_pos.y + m_size.y - pinsTop;

    return std::max( pinMinHeight, schIUScale.MilsToIU( MIN_SHEET_HEIGHT ) );
}


void SCH_SHEET::CleanupSheet()
{
    if( SCH_SCREEN* screen = GetParentScreen() )
        screen->BumpConnectivityRevision();

    if( !m_screen )
        return;

    std::vector<SCH_SHEET_PIN*> pins = m_pins;

    m_pins.clear();

    for( SCH_SHEET_PIN* pin : pins )
    {
        /* Search the schematic for a hierarchical label corresponding to this sheet label. */
        const SCH_HIERLABEL* HLabel = nullptr;

        for( SCH_ITEM* aItem : m_screen->Items().OfType( SCH_HIER_LABEL_T ) )
        {
            if( pin->GetText().CmpNoCase( static_cast<SCH_HIERLABEL*>( aItem )->GetText() ) == 0 )
            {
                HLabel = static_cast<SCH_HIERLABEL*>( aItem );
                break;
            }
        }

        if( HLabel )
            m_pins.push_back( pin );
        else
            delete pin;
    }
}


SCH_SHEET_PIN* SCH_SHEET::GetPin( const VECTOR2I& aPosition )
{
    for( SCH_SHEET_PIN* pin : m_pins )
    {
        if( pin->HitTest( aPosition ) )
            return pin;
    }

    return nullptr;
}


int SCH_SHEET::GetPenWidth() const
{
    if( GetBorderWidth() > 0 )
        return GetBorderWidth();

    if( Schematic() )
        return Schematic()->Settings().m_DefaultLineWidth;

    return schIUScale.MilsToIU( DEFAULT_LINE_WIDTH_MILS );
}


void SCH_SHEET::AutoplaceFields( SCH_SCREEN* aScreen, AUTOPLACE_ALGO aAlgo )
{
    SCH_FIELD* sheetNameField = GetField( FIELD_T::SHEET_NAME );
    VECTOR2I   textSize = sheetNameField->GetTextSize();
    int        borderMargin = KiROUND( GetPenWidth() / 2.0 ) + 4;
    int        margin = borderMargin + KiROUND( std::max( textSize.x, textSize.y ) * 0.5 );

    if( IsVerticalOrientation() )
    {
        sheetNameField->SetTextPos( m_pos + VECTOR2I( -margin, m_size.y ) );
        sheetNameField->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
        sheetNameField->SetVertJustify( GR_TEXT_V_ALIGN_BOTTOM );
        sheetNameField->SetTextAngle( ANGLE_VERTICAL );
    }
    else
    {
        sheetNameField->SetTextPos( m_pos + VECTOR2I( 0, -margin ) );
        sheetNameField->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
        sheetNameField->SetVertJustify( GR_TEXT_V_ALIGN_BOTTOM );
        sheetNameField->SetTextAngle( ANGLE_HORIZONTAL );
    }

    SCH_FIELD* sheetFilenameField = GetField( FIELD_T::SHEET_FILENAME );

    textSize = sheetFilenameField->GetTextSize();
    margin = borderMargin + KiROUND( std::max( textSize.x, textSize.y ) * 0.4 );

    if( IsVerticalOrientation() )
    {
        sheetFilenameField->SetTextPos( m_pos + VECTOR2I( m_size.x + margin, m_size.y ) );
        sheetFilenameField->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
        sheetFilenameField->SetVertJustify( GR_TEXT_V_ALIGN_TOP );
        sheetFilenameField->SetTextAngle( ANGLE_VERTICAL );
    }
    else
    {
        sheetFilenameField->SetTextPos( m_pos + VECTOR2I( 0, m_size.y + margin ) );
        sheetFilenameField->SetHorizJustify( GR_TEXT_H_ALIGN_LEFT );
        sheetFilenameField->SetVertJustify( GR_TEXT_V_ALIGN_TOP );
        sheetFilenameField->SetTextAngle( ANGLE_HORIZONTAL );
    }

    if( aAlgo == AUTOPLACE_AUTO || aAlgo == AUTOPLACE_MANUAL )
        m_fieldsAutoplaced = aAlgo;
}


std::vector<int> SCH_SHEET::ViewGetLayers() const
{
    // Sheet pins are drawn by their parent sheet, so the parent needs to draw to LAYER_DANGLING
    return { LAYER_DANGLING,    LAYER_HIERLABEL, LAYER_SHEETNAME,        LAYER_SHEETFILENAME,
             LAYER_SHEETFIELDS, LAYER_SHEET,     LAYER_SHEET_BACKGROUND, LAYER_SELECTION_SHADOWS };
}


const BOX2I SCH_SHEET::GetBodyBoundingBox() const
{
    VECTOR2I end;
    BOX2I    box( m_pos, m_size );
    int      lineWidth = GetPenWidth();
    int      textLength = 0;

    // Calculate bounding box X size:
    end.x = std::max( m_size.x, textLength );

    // Calculate bounding box pos:
    end.y = m_size.y;
    end += m_pos;

    box.SetEnd( end );
    box.Inflate( lineWidth / 2 );

    return box;
}


const BOX2I SCH_SHEET::GetBoundingBox() const
{
    BOX2I bbox = GetBodyBoundingBox();

    for( const SCH_FIELD& field : m_fields )
        if( field.IsVisible() )
            bbox.Merge( field.GetBoundingBox() );

    for( const SCH_SHEET_PIN* pin : m_pins )
        bbox.Merge( pin->GetBoundingBox() );

    return bbox;
}


VECTOR2I SCH_SHEET::GetRotationCenter() const
{
    BOX2I box( m_pos, m_size );
    return box.GetCenter();
}


int SCH_SHEET::SymbolCount() const
{
    int n = 0;

    if( m_screen )
    {
        for( SCH_ITEM* aItem : m_screen->Items().OfType( SCH_SYMBOL_T ) )
        {
            SCH_SYMBOL* symbol = (SCH_SYMBOL*) aItem;

            if( !symbol->IsPower() )
                n++;
        }

        for( SCH_ITEM* aItem : m_screen->Items().OfType( SCH_SHEET_T ) )
            n += static_cast<const SCH_SHEET*>( aItem )->SymbolCount();
    }

    return n;
}


bool SCH_SHEET::SearchHierarchy( const wxString& aFilename, SCH_SCREEN** aScreen )
{
    if( m_screen )
    {
        // Only check the root sheet once and don't recurse.
        if( !GetParent() )
        {
            if( m_screen && m_screen->GetFileName().Cmp( aFilename ) == 0 )
            {
                *aScreen = m_screen;
                return true;
            }
        }

        for( SCH_ITEM* aItem : m_screen->Items().OfType( SCH_SHEET_T ) )
        {
            SCH_SHEET*  sheet  = static_cast<SCH_SHEET*>( aItem );
            SCH_SCREEN* screen = sheet->m_screen;

            // Must use the screen's path (which is always absolute) rather than the
            // sheet's (which could be relative).
            if( screen && screen->GetFileName().Cmp( aFilename ) == 0 )
            {
                *aScreen = screen;
                return true;
            }

            if( sheet->SearchHierarchy( aFilename, aScreen ) )
                return true;
        }
    }

    return false;
}


bool SCH_SHEET::LocatePathOfScreen( SCH_SCREEN* aScreen, SCH_SHEET_PATH* aList )
{
    if( m_screen )
    {
        aList->push_back( this );

        if( m_screen == aScreen )
            return true;

        for( EDA_ITEM* item : m_screen->Items().OfType( SCH_SHEET_T ) )
        {
            SCH_SHEET* sheet = static_cast<SCH_SHEET*>( item );

            if( sheet->LocatePathOfScreen( aScreen, aList ) )
                return true;
        }

        aList->pop_back();
    }

    return false;
}


int SCH_SHEET::CountSheets( const wxString& aFilename ) const
{
    int count = 0;

    if( m_screen )
    {
        if( m_screen->GetFileName().Cmp( aFilename ) == 0 )
            count++;

        for( SCH_ITEM* aItem : m_screen->Items().OfType( SCH_SHEET_T ) )
            count += static_cast<SCH_SHEET*>( aItem )->CountSheets( aFilename );
    }

    return count;
}


int SCH_SHEET::CountSheets() const
{
    // Virtual root starts at count 1, but real subsheet symbols only count if
    // they have an actual underlying screen.
    int count = ( m_screen || m_Uuid == niluuid ) ? 1 : 0;

    if( m_screen )
    {
        for( SCH_ITEM* aItem : m_screen->Items().OfType( SCH_SHEET_T ) )
            count += static_cast<SCH_SHEET*>( aItem )->CountSheets();
    }

    return count;
}


int SCH_SHEET::CountActiveSheets() const
{
    int count = CountSheets();

    if( IsVirtualRootSheet() )
        count--;

    return count;
}


void SCH_SHEET::GetMsgPanelInfo( EDA_DRAW_FRAME* aFrame, std::vector<MSG_PANEL_ITEM>& aList )
{
    // Don't use GetShownText(); we want to see the variable references here
    aList.emplace_back( _( "Sheet Name" ), KIUI::EllipsizeStatusText( aFrame, GetName() ) );

    SCH_EDIT_FRAME* schframe = dynamic_cast<SCH_EDIT_FRAME*>( aFrame );
    SCH_SHEET_PATH* currentSheet = nullptr;
    wxString        currentVariant;

    if( schframe )
    {
        SCH_SHEET_PATH path = schframe->GetCurrentSheet();
        path.push_back( this );
        currentSheet = &schframe->GetCurrentSheet();
        currentVariant = Schematic() ? Schematic()->GetCurrentVariant() : wxString();

        aList.emplace_back( _( "Hierarchical Path" ), path.PathHumanReadable( false, true ) );
    }

    // Don't use GetShownText(); we want to see the variable references here
    aList.emplace_back( _( "File Name" ), KIUI::EllipsizeStatusText( aFrame, GetFileName() ) );

    wxArrayString msgs;
    wxString      msg;

    if( GetExcludedFromSim() )
        msgs.Add( _( "Simulation" ) );

    if( GetExcludedFromBOM() )
        msgs.Add( _( "BOM" ) );

    if( GetExcludedFromBoard() )
        msgs.Add( _( "Board" ) );

    if( GetDNP( currentSheet, currentVariant ) )
        msgs.Add( _( "DNP" ) );

    msg = wxJoin( msgs, '|' );
    msg.Replace( '|', wxS( ", " ) );

    if( !msg.empty() )
        aList.emplace_back( _( "Exclude from" ), msg );
}


std::map<SCH_SHEET_PIN*, SCH_NO_CONNECT*> SCH_SHEET::GetNoConnects() const
{
    std::map<SCH_SHEET_PIN*, SCH_NO_CONNECT*> noConnects;

    SCH_SCREEN* screen = dynamic_cast<SCH_SCREEN*>( GetParent() );

    // A top level sheet is parented to the root sheet rather than to the root screen, so reach
    // the screen that holds this sheet through the parent sheet instead
    if( !screen )
    {
        if( SCH_SHEET* parentSheet = dynamic_cast<SCH_SHEET*>( GetParent() ) )
            screen = parentSheet->GetScreen();
    }

    if( screen )
    {
        for( SCH_SHEET_PIN* sheetPin : m_pins )
        {
            // The query also returns markers which only come near the pin
            for( SCH_ITEM* noConnect : screen->Items().Overlapping( SCH_NO_CONNECT_T, sheetPin->GetTextPos() ) )
            {
                if( noConnect->GetPosition() == sheetPin->GetTextPos() )
                    noConnects[sheetPin] = static_cast<SCH_NO_CONNECT*>( noConnect );
            }
        }
    }

    return noConnects;
}


void SCH_SHEET::SetPositionIgnoringPins( const VECTOR2I& aPosition )
{
    VECTOR2I delta = aPosition - m_pos;

    m_pos = aPosition;

    for( SCH_FIELD& field : m_fields )
        field.Move( delta );
}


void SCH_SHEET::Move( const VECTOR2I& aMoveVector )
{
    m_pos += aMoveVector;

    for( SCH_SHEET_PIN* pin : m_pins )
        pin->Move( aMoveVector );

    for( SCH_FIELD& field : m_fields )
        field.Move( aMoveVector );
}


void SCH_SHEET::Rotate( const VECTOR2I& aCenter, bool aRotateCCW )
{
    VECTOR2I prev = m_pos;

    RotatePoint( m_pos, aCenter, aRotateCCW ? ANGLE_90 : ANGLE_270 );
    RotatePoint( &m_size.x, &m_size.y, aRotateCCW ? ANGLE_90 : ANGLE_270 );

    if( m_size.x < 0 )
    {
        m_pos.x += m_size.x;
        m_size.x = -m_size.x;
    }

    if( m_size.y < 0 )
    {
        m_pos.y += m_size.y;
        m_size.y = -m_size.y;
    }

    // Pins must be rotated first as that's how we determine vertical vs horizontal
    // orientation for auto-placement
    for( SCH_SHEET_PIN* sheetPin : m_pins )
        sheetPin->Rotate( aCenter, aRotateCCW );

    if( m_fieldsAutoplaced == AUTOPLACE_AUTO || m_fieldsAutoplaced == AUTOPLACE_MANUAL )
    {
        AutoplaceFields( nullptr, m_fieldsAutoplaced );
    }
    else
    {
        // Move the fields to the new position because the parent itself has moved.
        for( SCH_FIELD& field : m_fields )
        {
            VECTOR2I pos = field.GetTextPos();
            pos.x -= prev.x - m_pos.x;
            pos.y -= prev.y - m_pos.y;
            field.SetTextPos( pos );
        }
    }
}


void SCH_SHEET::MirrorVertically( int aCenter )
{
    int dy = m_pos.y;

    MIRROR( m_pos.y, aCenter );
    m_pos.y -= m_size.y;
    dy -= m_pos.y;     // 0,dy is the move vector for this transform

    for( SCH_SHEET_PIN* sheetPin : m_pins )
        sheetPin->MirrorVertically( aCenter );

    for( SCH_FIELD& field : m_fields )
    {
        VECTOR2I pos = field.GetTextPos();
        pos.y -= dy;
        field.SetTextPos( pos );
    }
}


void SCH_SHEET::MirrorHorizontally( int aCenter )
{
    int dx = m_pos.x;

    MIRROR( m_pos.x, aCenter );
    m_pos.x -= m_size.x;
    dx -= m_pos.x;     // dx,0 is the move vector for this transform

    for( SCH_SHEET_PIN* sheetPin : m_pins )
        sheetPin->MirrorHorizontally( aCenter );

    for( SCH_FIELD& field : m_fields )
    {
        VECTOR2I pos = field.GetTextPos();
        pos.x -= dx;
        field.SetTextPos( pos );
    }
}


void SCH_SHEET::SetPosition( const VECTOR2I& aPosition )
{
    // Remember the sheet and all pin sheet positions must be
    // modified. So use Move function to do that.
    Move( aPosition - m_pos );
}


void SCH_SHEET::Resize( const VECTOR2I& aSize )
{
    if( aSize == m_size )
        return;

    m_size = aSize;

    // Move the fields if we're in autoplace mode
    if( m_fieldsAutoplaced == AUTOPLACE_AUTO || m_fieldsAutoplaced == AUTOPLACE_MANUAL )
        AutoplaceFields( nullptr, m_fieldsAutoplaced );

    // Move the sheet labels according to the new sheet size.
    for( SCH_SHEET_PIN* sheetPin : m_pins )
        sheetPin->ConstrainOnEdge( sheetPin->GetPosition(), false );
}


bool SCH_SHEET::Matches( const EDA_SEARCH_DATA& aSearchData, void* aAuxData ) const
{
    // Sheets are searchable via the child field and pin item text.
    return false;
}


void SCH_SHEET::renumberPins()
{
    int id = 2;

    for( SCH_SHEET_PIN* pin : m_pins )
    {
        pin->SetNumber( id );
        id++;
    }
}


SCH_SHEET_PATH SCH_SHEET::findSelf() const
{
    wxCHECK_MSG( Schematic(), SCH_SHEET_PATH(), "Can't call findSelf without a schematic" );

    SCH_SHEET_PATH sheetPath = Schematic()->CurrentSheet();

    while( !sheetPath.empty() && sheetPath.Last() != this )
        sheetPath.pop_back();

    if( sheetPath.empty() )
    {
        // If we weren't in the hierarchy, then we must be a child of the current sheet.
        sheetPath = Schematic()->CurrentSheet();
        sheetPath.push_back( const_cast<SCH_SHEET*>( this ) );
    }

    return sheetPath;
}


void SCH_SHEET::GetEndPoints( std::vector <DANGLING_END_ITEM>& aItemList )
{
    for( SCH_SHEET_PIN* sheetPin : m_pins )
    {
        wxCHECK2_MSG( sheetPin->Type() == SCH_SHEET_PIN_T, continue,
                      wxT( "Invalid item in schematic sheet pin list.  Bad programmer!" ) );

        sheetPin->GetEndPoints( aItemList );
    }
}


bool SCH_SHEET::UpdateDanglingState( std::vector<DANGLING_END_ITEM>& aItemListByType,
                                     std::vector<DANGLING_END_ITEM>& aItemListByPos,
                                     const SCH_SHEET_PATH*           aPath )
{
    bool changed = false;

    for( SCH_SHEET_PIN* sheetPin : m_pins )
        changed |= sheetPin->UpdateDanglingState( aItemListByType, aItemListByPos );

    return changed;
}


bool SCH_SHEET::HasConnectivityChanges( const SCH_ITEM* aItem, const SCH_SHEET_PATH* aInstance ) const
{
    // Do not compare to ourself.
    if( aItem == this )
        return false;

    const SCH_SHEET* sheet = dynamic_cast<const SCH_SHEET*>( aItem );

    // Don't compare against a different SCH_ITEM.
    wxCHECK( sheet, false );

    if( GetPosition() != sheet->GetPosition() )
        return true;

    // Technically this cannot happen because undo/redo does not support reloading sheet
    // file association changes.  This was just added so that it doesn't get missed should
    // we ever fix the undo/redo issue.
    if( ( GetFileName() != sheet->GetFileName() ) || ( GetName() != sheet->GetName() ) )
        return true;

    if( m_pins.size() != sheet->m_pins.size() )
        return true;

    for( size_t i = 0; i < m_pins.size(); i++ )
    {
        if( m_pins[i]->HasConnectivityChanges( sheet->m_pins[i] ) )
            return true;
    }

    return false;
}


std::vector<VECTOR2I> SCH_SHEET::GetConnectionPoints() const
{
    std::vector<VECTOR2I> retval;

    for( SCH_SHEET_PIN* sheetPin : m_pins )
        retval.push_back( sheetPin->GetPosition() );

    return retval;
}


INSPECT_RESULT SCH_SHEET::Visit( INSPECTOR aInspector, void* testData, const std::vector<KICAD_T>& aScanTypes )
{
    for( KICAD_T scanType : aScanTypes )
    {
        // If caller wants to inspect my type
        if( scanType == SCH_LOCATE_ANY_T || scanType == Type() )
        {
            if( INSPECT_RESULT::QUIT == aInspector( this, nullptr ) )
                return INSPECT_RESULT::QUIT;
        }

        if( scanType == SCH_LOCATE_ANY_T || scanType == SCH_FIELD_T )
        {
            // Test the sheet fields.
            for( SCH_FIELD& field : m_fields )
            {
                if( INSPECT_RESULT::QUIT == aInspector( &field, this ) )
                    return INSPECT_RESULT::QUIT;
            }
        }

        if( scanType == SCH_LOCATE_ANY_T || scanType == SCH_SHEET_PIN_T )
        {
            // Test the sheet labels.
            for( SCH_SHEET_PIN* sheetPin : m_pins )
            {
                if( INSPECT_RESULT::QUIT == aInspector( sheetPin, this ) )
                    return INSPECT_RESULT::QUIT;
            }
        }
    }

    return INSPECT_RESULT::CONTINUE;
}


void SCH_SHEET::RunOnChildren( const std::function<void( SCH_ITEM* )>& aFunction, RECURSE_MODE aMode )
{
    for( SCH_FIELD& field : m_fields )
        aFunction( &field );

    for( SCH_SHEET_PIN* pin : m_pins )
        aFunction( pin );
}


wxString SCH_SHEET::GetItemDescription( UNITS_PROVIDER* aUnitsProvider, bool aFull ) const
{
    const SCH_FIELD* sheetnameField = GetField( FIELD_T::SHEET_NAME );

    return wxString::Format( _( "Hierarchical Sheet '%s'" ),
                             aFull ? sheetnameField->GetShownText( FOR_GUI )
                                   : KIUI::EllipsizeMenuText( sheetnameField->GetText() ) );
}


BITMAPS SCH_SHEET::GetMenuImage() const
{
    return BITMAPS::add_hierarchical_subsheet;
}


bool SCH_SHEET::HitTest( const VECTOR2I& aPosition, int aAccuracy ) const
{
    BOX2I rect = GetBodyBoundingBox();

    rect.Inflate( aAccuracy );

    return rect.Contains( aPosition );
}


bool SCH_SHEET::HitTest( const BOX2I& aRect, bool aContained, int aAccuracy ) const
{
    BOX2I rect = aRect;

    rect.Inflate( aAccuracy );

    if( aContained )
        return rect.Contains( GetBodyBoundingBox() );

    return rect.Intersects( GetBodyBoundingBox() );
}


bool SCH_SHEET::HitTest( const SHAPE_LINE_CHAIN& aPoly, bool aContained ) const
{
    return KIGEOM::BoxHitTest( aPoly, GetBodyBoundingBox(), aContained );
}


void SCH_SHEET::Plot( PLOTTER* aPlotter, bool aBackground, const SCH_PLOT_OPTS& aPlotOpts,
                      int aUnit, int aBodyStyle, const VECTOR2I& aOffset, bool aDimmed )
{
    if( aBackground && !aPlotter->GetColorMode() )
        return;

    SCH_RENDER_SETTINGS* renderSettings = getRenderSettings( aPlotter );
    COLOR4D              borderColor = GetBorderColor();
    COLOR4D              backgroundColor = GetBackgroundColor();
    SCH_SHEET_PATH       instance;
    wxString             variantName;

    if( Schematic() )
    {
        instance = Schematic()->CurrentSheet();
        variantName = Schematic()->GetCurrentVariant();
    }

    bool dnp = GetDNP( &instance, variantName );

    if( renderSettings->m_OverrideItemColors || borderColor == COLOR4D::UNSPECIFIED )
        borderColor = aPlotter->RenderSettings()->GetLayerColor( LAYER_SHEET );

    if( renderSettings->m_OverrideItemColors || backgroundColor == COLOR4D::UNSPECIFIED )
        backgroundColor = aPlotter->RenderSettings()->GetLayerColor( LAYER_SHEET_BACKGROUND );

    if( borderColor.m_text && Schematic() )
        borderColor = COLOR4D( ResolveText( *borderColor.m_text, &Schematic()->CurrentSheet() ) );

    if( backgroundColor.m_text && Schematic() )
        backgroundColor = COLOR4D( ResolveText( *backgroundColor.m_text, &Schematic()->CurrentSheet() ) );

    if( aDimmed || dnp )
    {
        borderColor.Desaturate();
        borderColor = borderColor.Mix( backgroundColor, 0.5f );
    }

    if( aBackground && backgroundColor.a > 0.0 )
    {
        aPlotter->SetColor( backgroundColor );
        aPlotter->Rect( m_pos, m_pos + m_size, FILL_T::FILLED_SHAPE, 1, 0 );
    }
    else
    {
        aPlotter->SetColor( borderColor );

        int penWidth = GetEffectivePenWidth( getRenderSettings( aPlotter ) );
        aPlotter->Rect( m_pos, m_pos + m_size, FILL_T::NO_FILL, penWidth, 0 );
    }

    // Make the sheet object a clickable hyperlink (e.g. for PDF plotter)
    if( aPlotOpts.m_PDFHierarchicalLinks )
    {
        aPlotter->HyperlinkBox( GetBoundingBox(), EDA_TEXT::GotoPageHref( findSelf().GetPageNumber() ) );
    }
    else if( aPlotOpts.m_PDFPropertyPopups )
    {
        std::vector<wxString> properties;

        properties.emplace_back( EDA_TEXT::GotoPageHref( findSelf().GetPageNumber() ) );

        for( const SCH_FIELD& field : GetFields() )
        {
            properties.emplace_back( wxString::Format( wxT( "!%s = %s" ),
                                                       field.GetName(),
                                                       field.GetShownText( FOR_GUI ) ) );
        }

        aPlotter->HyperlinkMenu( GetBoundingBox(), properties );
    }

    // Plot sheet pins
    for( SCH_SHEET_PIN* sheetPin : m_pins )
        sheetPin->Plot( aPlotter, aBackground, aPlotOpts, aUnit, aBodyStyle, aOffset, aDimmed || dnp );

    // Plot the fields
    for( SCH_FIELD& field : m_fields )
        field.Plot( aPlotter, aBackground, aPlotOpts, aUnit, aBodyStyle, aOffset, aDimmed || dnp );

    if( dnp && renderSettings->m_ShowDNPMarkers )
    {
        BOX2I    bbox = GetBodyBoundingBox();
        BOX2I    pins = GetBoundingBox();
        VECTOR2D margins( std::max( bbox.GetX() - pins.GetX(), pins.GetEnd().x - bbox.GetEnd().x ),
                          std::max( bbox.GetY() - pins.GetY(), pins.GetEnd().y - bbox.GetEnd().y ) );
        int      strokeWidth = 3.0 * schIUScale.MilsToIU( DEFAULT_LINE_WIDTH_MILS );

        margins.x = std::max( margins.x * 0.6, margins.y * 0.3 );
        margins.y = std::max( margins.y * 0.6, margins.x * 0.3 );
        bbox.Inflate( KiROUND( margins.x ), KiROUND( margins.y ) );

        aPlotter->SetColor( renderSettings->GetLayerColor( LAYER_DNP_MARKER ) );

        aPlotter->ThickSegment( bbox.GetOrigin(), bbox.GetEnd(), strokeWidth, nullptr );

        aPlotter->ThickSegment( bbox.GetOrigin() + VECTOR2I( bbox.GetWidth(), 0 ),
                                bbox.GetOrigin() + VECTOR2I( 0, bbox.GetHeight() ),
                                strokeWidth, nullptr );
    }
}


SCH_SHEET& SCH_SHEET::operator=( const SCH_ITEM& aItem )
{
    wxCHECK_MSG( Type() == aItem.Type(), *this,
                 wxT( "Cannot assign object type " ) + aItem.GetClass() + wxT( " to type " ) + GetClass() );

    if( &aItem != this )
    {
        SCH_ITEM::operator=( aItem );

        SCH_SHEET* sheet = (SCH_SHEET*) &aItem;

        m_pos = sheet->m_pos;
        m_size = sheet->m_size;
        m_fields = sheet->m_fields;

        // Reparent fields after assignment to new sheet.
        for( SCH_FIELD& field : m_fields )
            field.SetParent( this );

        for( SCH_SHEET_PIN* pin : m_pins )
            delete pin;

        m_pins.clear();

        for( SCH_SHEET_PIN* pin : sheet->m_pins )
        {
            m_pins.emplace_back( new SCH_SHEET_PIN( *pin ) );
            m_pins.back()->SetParent( this );
        }

        m_instances.clear();

        for( const SCH_SHEET_INSTANCE& instance : sheet->m_instances )
            m_instances.emplace_back( instance );
    }

    return *this;
}


bool SCH_SHEET::operator <( const SCH_ITEM& aItem ) const
{
    if( Type() != aItem.Type() )
        return Type() < aItem.Type();

    const SCH_SHEET* otherSheet = static_cast<const SCH_SHEET*>( &aItem );

    if( GetName() != otherSheet->GetName() )
        return GetName() < otherSheet->GetName();

    if( GetFileName() != otherSheet->GetFileName() )
        return GetFileName() < otherSheet->GetFileName();

    return false;
}


// By value, so a path taken from m_instances survives the erase
void SCH_SHEET::RemoveInstance( KIID_PATH aInstancePath )
{
    // Search for an existing path and remove it if found (should not occur)
    // (search from back to avoid invalidating iterator on remove)
    for( int ii = (int) m_instances.size() - 1; ii >= 0; --ii )
    {
        if( m_instances[ii].m_Path == aInstancePath )
        {
            wxLogTrace( traceSchSheetPaths, "Removing sheet instance:\n"
                                            "    sheet path %s\n"
                                            "    page %s, from project %s.",
                        aInstancePath.AsString(),
                        m_instances[ii].m_PageNumber,
                        m_instances[ii].m_ProjectName );

            m_instances.erase( m_instances.begin() + ii );
        }
    }
}


// By value, so an argument taken from m_instances survives the removal
void SCH_SHEET::AddInstance( SCH_SHEET_INSTANCE aInstance )
{
    if( getInstance( aInstance.m_Path ) )
        RemoveInstance( aInstance.m_Path );

    m_instances.emplace_back( std::move( aInstance ) );

}


bool SCH_SHEET::addInstance( const KIID_PATH& aPath )
{
    for( const SCH_SHEET_INSTANCE& instance : m_instances )
    {
        // if aSheetPath is found, nothing to do:
        if( instance.m_Path == aPath )
            return false;
    }

    wxLogTrace( traceSchSheetPaths, wxT( "Adding instance `%s` to sheet `%s`." ), aPath.AsString(),
                GetName().IsEmpty() ? wxString( wxT( "root" ) ) : GetName() );

    SCH_SHEET_INSTANCE instance;

    instance.m_Path = aPath;

    // This entry does not exist: add it with an empty page number.
    m_instances.emplace_back( instance );
    return true;
}


bool SCH_SHEET::getInstance( SCH_SHEET_INSTANCE& aInstance, const KIID_PATH& aSheetPath, bool aTestFromEnd ) const
{
    for( const SCH_SHEET_INSTANCE& instance : m_instances )
    {
        if( !aTestFromEnd )
        {
            if( instance.m_Path == aSheetPath )
            {
                aInstance = instance;
                return true;
            }
        }
        else if( instance.m_Path.EndsWith( aSheetPath ) )
        {
            aInstance = instance;
            return true;
        }
    }

    return false;
}


SCH_SHEET_INSTANCE* SCH_SHEET::getInstance( const KIID_PATH& aSheetPath )
{
    for( SCH_SHEET_INSTANCE& instance : m_instances )
    {
        if( instance.m_Path == aSheetPath )
            return &instance;
    }

    return nullptr;
}


const SCH_SHEET_INSTANCE* SCH_SHEET::getInstance( const KIID_PATH& aSheetPath ) const
{
    for( const SCH_SHEET_INSTANCE& instance : m_instances )
    {
        if( instance.m_Path == aSheetPath )
            return &instance;
    }

    return nullptr;
}


bool SCH_SHEET::HasRootInstance() const
{
    for( const SCH_SHEET_INSTANCE& instance : m_instances )
    {
        if( instance.m_Path.size() == 0 )
            return true;
    }

    return false;
}


const SCH_SHEET_INSTANCE& SCH_SHEET::GetRootInstance() const
{
    for( const SCH_SHEET_INSTANCE& instance : m_instances )
    {
        if( instance.m_Path.size() == 0 )
            return instance;
    }

    wxFAIL;

    static SCH_SHEET_INSTANCE dummy;

    return dummy;
}


wxString SCH_SHEET::getPageNumber( const KIID_PATH& aParentPath ) const
{
    wxString pageNumber;

    for( const SCH_SHEET_INSTANCE& instance : m_instances )
    {
        if( instance.m_Path == aParentPath )
        {
            pageNumber = instance.m_PageNumber;
            break;
        }
    }

    return pageNumber;
}


void SCH_SHEET::setPageNumber( const KIID_PATH& aPath, const wxString& aPageNumber )
{
    for( SCH_SHEET_INSTANCE& instance : m_instances )
    {
        if( instance.m_Path == aPath )
        {
            instance.m_PageNumber = aPageNumber;
            break;
        }
    }
}


bool SCH_SHEET::HasHierarchyChanges( const SCH_SHEET& aOther ) const
{
    return GetName() != aOther.GetName()
            || GetFileName() != aOther.GetFileName()
            || GetScreen() != aOther.GetScreen()
            || HasPageNumberChanges( aOther )
            || HasRefSuffixChanges( aOther );
}


bool SCH_SHEET::HasRefSuffixChanges( const SCH_SHEET& aOther ) const
{
    const SCHEMATIC* schematic = Schematic() ? Schematic() : aOther.Schematic();

    if( !GetField( FIELD_T::SHEET_REF_SUFFIX ) && !aOther.GetField( FIELD_T::SHEET_REF_SUFFIX )
        && !( schematic && schematic->HasRefSuffixFields() ) )
    {
        return false;
    }

    // A suffix can resolve any sheet field on its path, so every field edit may move one
    return !std::ranges::equal( m_fields, aOther.m_fields,
                                []( const SCH_FIELD& a, const SCH_FIELD& b )
                                {
                                    return a.GetName() == b.GetName() && a.GetText() == b.GetText();
                                } );
}


void SCH_SHEET::SetDescendantsModified()
{
    SCH_SCREENS screens( this );

    for( SCH_SCREEN* screen = screens.GetFirst(); screen; screen = screens.GetNext() )
        screen->SetContentModified();
}


bool SCH_SHEET::HasPinIdentityChanges( const SCH_SHEET& aOther ) const
{
    return !std::ranges::equal( m_pins, aOther.m_pins, {}, &SCH_SHEET_PIN::m_Uuid, &SCH_SHEET_PIN::m_Uuid );
}


bool SCH_SHEET::HasPageNumberChanges( const SCH_SHEET& aOther ) const
{
    // Avoid self comparison.
    if( &aOther == this )
        return false;

    // A difference in the instance data count implies a page numbering change.
    if( GetInstances().size() != aOther.GetInstances().size() )
        return true;

    std::vector<SCH_SHEET_INSTANCE> instances = GetInstances();
    std::vector<SCH_SHEET_INSTANCE> otherInstances = aOther.GetInstances();

    // Sorting may not be necessary but there is no guarantee that sheet
    // instance data will be in the correct KIID_PATH order.  We should
    // probably use a std::map instead of a std::vector to store the sheet
    // instance data.
    std::sort( instances.begin(), instances.end(),
               []( const SCH_SHEET_INSTANCE& aLhs, const SCH_SHEET_INSTANCE& aRhs )
               {
                   if( aLhs.m_Path > aRhs.m_Path )
                       return true;

                   return false;
               } );
    std::sort( otherInstances.begin(), otherInstances.end(),
               []( const SCH_SHEET_INSTANCE& aLhs, const SCH_SHEET_INSTANCE& aRhs )
               {
                   if( aLhs.m_Path > aRhs.m_Path )
                       return true;

                   return false;
               } );

    auto itThis = instances.begin();
    auto itOther = otherInstances.begin();

    while( itThis != instances.end() )
    {
        if( itThis->m_Path == itOther->m_Path
            && itThis->m_PageNumber != itOther->m_PageNumber )
        {
            return true;
        }

        itThis++;
        itOther++;
    }

    return false;
}


int SCH_SHEET::ComparePageNum( const wxString& aPageNumberA, const wxString& aPageNumberB )
{
    if( aPageNumberA == aPageNumberB )
        return 0; // A == B

    // First sort numerically if the page numbers are integers
    long pageA, pageB;
    bool isIntegerPageA = aPageNumberA.ToLong( &pageA );
    bool isIntegerPageB = aPageNumberB.ToLong( &pageB );

    if( isIntegerPageA && isIntegerPageB )
    {
        if( pageA != pageB )
            return pageA < pageB ? -1 : 1;
    }
    else if( isIntegerPageA )
    {
        // Numerical page numbers always before strings
        return -1; //A < B
    }
    else if( isIntegerPageB )
    {
        return 1; // A > B
    }
    else
    {
        // If not numeric, then sort as strings using natural sort
        int result = StrNumCmp( aPageNumberA, aPageNumberB );

        if( result != 0 )
            return result / std::abs( result );
    }

    // Spellings of one number such as "1" and "01" still need an antisymmetric order
    return aPageNumberA.Cmp( aPageNumberB ) < 0 ? -1 : 1;
}


bool SCH_SHEET::operator==( const SCH_ITEM& aOther ) const
{
    if( Type() != aOther.Type() )
        return false;

    const SCH_SHEET* other = static_cast<const SCH_SHEET*>( &aOther );

    if( m_pos != other->m_pos )
        return false;

    if( m_size != other->m_size )
        return false;

    if( GetExcludedFromSim() != other->GetExcludedFromSim() )
        return false;

    if( GetExcludedFromBOM() != other->GetExcludedFromBOM() )
        return false;

    if( GetExcludedFromBoard() != other->GetExcludedFromBoard() )
        return false;

    if( GetDNP() != other->GetDNP() )
        return false;

    if( GetBorderColor() != other->GetBorderColor() )
        return false;

    if( GetBackgroundColor() != other->GetBackgroundColor() )
        return false;

    if( GetBorderWidth() != other->GetBorderWidth() )
        return false;

    if( GetFields().size() != other->GetFields().size() )
        return false;

    for( size_t i = 0; i < GetFields().size(); ++i )
    {
        if( GetFields()[i] != other->GetFields()[i] )
            return false;
    }

    if( GetPins().size() != other->GetPins().size() )
        return false;

    for( size_t ii = 0; ii < GetPins().size(); ++ii )
    {
        if( !GetPins()[ii]->operator==( other->GetPins()[ii] ) )
            return false;
    }

    return true;
}


double SCH_SHEET::Similarity( const SCH_ITEM& aOther ) const
{
    if( Type() != aOther.Type() )
        return 0.0;

    const SCH_SHEET* other = static_cast<const SCH_SHEET*>( &aOther );

    if( m_screen && other->m_screen )
        return m_screen->GetFileName() == other->m_screen->GetFileName() ? 1.0 : 0.0;

    if( !m_screen && !other->m_screen )
        return GetFileName() == other->GetFileName() ? 1.0 : 0.0;

    return 0.0;
}


void SCH_SHEET::AddVariant( const SCH_SHEET_PATH& aInstance, const SCH_SHEET_VARIANT& aVariant )
{
    SCH_SHEET_INSTANCE* instance = getInstance( aInstance );

    // The instance path must already exist.
    if( !instance )
        return;

    if( instance->m_Variants.insert( std::make_pair( aVariant.m_Name, aVariant ) ).second )
        invalidateConnectivity();
}


void SCH_SHEET::DeleteVariant( const KIID_PATH& aPath, const wxString& aVariantName )
{
    SCH_SHEET_INSTANCE* instance = getInstance( aPath );

    // The instance path must already exist.
    if( !instance || !instance->m_Variants.contains( aVariantName ) )
        return;

    instance->m_Variants.erase( aVariantName );

    invalidateConnectivity();
}


void SCH_SHEET::ClearVariantField( const KIID_PATH& aPath, const wxString& aVariantName,
                                   const wxString& aFieldName )
{
    SCH_SHEET_INSTANCE* instance = getInstance( aPath );

    if( !instance || !instance->m_Variants.contains( aVariantName ) )
        return;

    if( instance->m_Variants[aVariantName].m_Fields.erase( aFieldName ) )
        invalidateConnectivity();
}


void SCH_SHEET::RenameVariant( const KIID_PATH& aPath, const wxString& aOldName, const wxString& aNewName )
{
    SCH_SHEET_INSTANCE* instance = getInstance( aPath );

    // The instance path must already exist and contain the old variant.
    if( aOldName == aNewName || !instance || !instance->m_Variants.contains( aOldName ) )
        return;

    // Get the variant data, update the name, and re-insert with new key
    SCH_SHEET_VARIANT variant = instance->m_Variants[aOldName];
    variant.m_Name = aNewName;
    instance->m_Variants.erase( aOldName );

    // Key on the copy, aNewName may live in the erased variant
    instance->m_Variants.emplace( variant.m_Name, variant );

    invalidateConnectivity();
}


void SCH_SHEET::CopyVariant( const KIID_PATH& aPath, const wxString& aSourceVariant, const wxString& aNewVariant )
{
    SCH_SHEET_INSTANCE* instance = getInstance( aPath );

    // The instance path must already exist and contain the source variant.
    if( !instance || !instance->m_Variants.contains( aSourceVariant ) )
        return;

    // Copy the variant data with a new name
    SCH_SHEET_VARIANT variant = instance->m_Variants[aSourceVariant];
    variant.m_Name = aNewVariant;

    if( instance->m_Variants.insert( std::make_pair( aNewVariant, variant ) ).second )
        invalidateConnectivity();
}


void SCH_SHEET::setVariantAttribute( bool aEnable, const SCH_SHEET_PATH* aInstance, const wxString& aVariantName,
                                     bool SCH_SHEET::*aBase, bool SCH_SHEET_VARIANT::*aOverride )
{
    bool* attribute = &( this->*aBase );

    if( aInstance && !aVariantName.IsEmpty() )
    {
        SCH_SHEET_INSTANCE* instance = getInstance( *aInstance );

        if( !instance )
        {
            // Fileless sheets are absent from the hierarchy, so their placement record may not
            // have been created yet.  Create it lazily so variants can be stored on the sheet.
            addInstance( aInstance->Path() );
            instance = getInstance( *aInstance );
        }

        wxCHECK_MSG( instance, /* void */,
                     wxString::Format( wxS( "Cannot set attribute for invalid sheet path '%s'." ),
                                       aInstance->PathHumanReadable() ) );

        auto variant = instance->m_Variants.find( aVariantName );

        if( variant == instance->m_Variants.end() )
        {
            if( aEnable == this->*aBase )
                return;

            SCH_SHEET_VARIANT newVariant( aVariantName );
            newVariant.InitializeAttributes( *this );
            newVariant.*aOverride = aEnable;
            AddVariant( *aInstance, newVariant );
            return;
        }

        attribute = &( variant->second.*aOverride );
    }

    if( *attribute == aEnable )
        return;

    *attribute = aEnable;
    invalidateConnectivity();
}


void SCH_SHEET::SetDNP( bool aEnable, const SCH_SHEET_PATH* aInstance, const wxString& aVariantName )
{
    setVariantAttribute( aEnable, aInstance, aVariantName, &SCH_SHEET::m_DNP, &SCH_SHEET_VARIANT::m_DNP );
}


bool SCH_SHEET::GetDNP( const SCH_SHEET_PATH* aInstance, const wxString& aVariantName ) const
{
    if( !aInstance || aVariantName.IsEmpty() )
        return m_DNP;

    const SCH_SHEET_INSTANCE* instance = getInstance( aInstance->Path() );

    if( !instance )
        return m_DNP;

    if( auto it = instance->m_Variants.find( aVariantName ); it != instance->m_Variants.end() )
        return it->second.m_DNP;

    // If the variant has not been defined, return the default DNP setting.
    return m_DNP;
}


bool SCH_SHEET::GetDNPProp() const
{
    return GetDNP( &Schematic()->CurrentSheet(), Schematic()->GetCurrentVariant() );
}


void SCH_SHEET::SetDNPProp( bool aEnable )
{
    SetDNP( aEnable, &Schematic()->CurrentSheet(), Schematic()->GetCurrentVariant() );
}


void SCH_SHEET::SetExcludedFromSim( bool aEnable, const SCH_SHEET_PATH* aInstance, const wxString& aVariantName )
{
    setVariantAttribute( aEnable, aInstance, aVariantName, &SCH_SHEET::m_excludedFromSim,
                         &SCH_SHEET_VARIANT::m_ExcludedFromSim );
}


bool SCH_SHEET::GetExcludedFromSim( const SCH_SHEET_PATH* aInstance, const wxString& aVariantName ) const
{
    if( !aInstance || aVariantName.IsEmpty() )
        return m_excludedFromSim;

    const SCH_SHEET_INSTANCE* instance = getInstance( aInstance->Path() );

    if( !instance )
        return m_excludedFromSim;

    if( auto it = instance->m_Variants.find( aVariantName ); it != instance->m_Variants.end() )
        return it->second.m_ExcludedFromSim;

    // If the variant has not been defined, return the default DNP setting.
    return m_excludedFromSim;
}


bool SCH_SHEET::GetExcludedFromSimProp() const
{
    return GetExcludedFromSim( &Schematic()->CurrentSheet(), Schematic()->GetCurrentVariant() );
}


void SCH_SHEET::SetExcludedFromSimProp( bool aEnable )
{
    SetExcludedFromSim( aEnable, &Schematic()->CurrentSheet(), Schematic()->GetCurrentVariant() );
}


void SCH_SHEET::SetExcludedFromBOM( bool aEnable, const SCH_SHEET_PATH* aInstance, const wxString& aVariantName )
{
    setVariantAttribute( aEnable, aInstance, aVariantName, &SCH_SHEET::m_excludedFromBOM,
                         &SCH_SHEET_VARIANT::m_ExcludedFromBOM );
}


bool SCH_SHEET::GetExcludedFromBOM( const SCH_SHEET_PATH* aInstance, const wxString& aVariantName ) const
{
    if( !aInstance || aVariantName.IsEmpty() )
        return m_excludedFromBOM;

    const SCH_SHEET_INSTANCE* instance = getInstance( aInstance->Path() );

    if( !instance )
        return m_excludedFromBOM;

    if( auto it = instance->m_Variants.find( aVariantName ); it != instance->m_Variants.end() )
        return it->second.m_ExcludedFromBOM;

    // If the variant has not been defined, return the default DNP setting.
    return m_excludedFromBOM;
}


bool SCH_SHEET::GetExcludedFromBOMProp() const
{
    return GetExcludedFromBOM( &Schematic()->CurrentSheet(), Schematic()->GetCurrentVariant() );
}


void SCH_SHEET::SetExcludedFromBOMProp( bool aEnable )
{
    SetExcludedFromBOM( aEnable, &Schematic()->CurrentSheet(), Schematic()->GetCurrentVariant() );
}


#if defined(DEBUG)

void SCH_SHEET::Show( int nestLevel, std::ostream& os ) const
{
    // XML output:
    wxString s = GetClass();

    NestedSpace( nestLevel, os ) << '<' << s.Lower().mb_str() << ">" << " sheet_name=\""
                                 << TO_UTF8( GetName() ) << '"' << ">\n";

    // show all the pins, and check the linked list integrity
    for( SCH_SHEET_PIN* sheetPin : m_pins )
        sheetPin->Show( nestLevel + 1, os );

    NestedSpace( nestLevel, os ) << "</" << s.Lower().mb_str() << ">\n" << std::flush;
}

#endif

static struct SCH_SHEET_DESC
{
    SCH_SHEET_DESC()
    {
        PROPERTY_MANAGER& propMgr = PROPERTY_MANAGER::Instance();
        REGISTER_TYPE( SCH_SHEET );
        propMgr.InheritsAfter( TYPE_HASH( SCH_SHEET ), TYPE_HASH( SCH_ITEM ) );

        propMgr.AddProperty( new PROPERTY<SCH_SHEET, wxString>( _HKI( "Sheet Name" ),
                    &SCH_SHEET::SetName, &SCH_SHEET::GetName ) )
                .SetValidator( []( const wxAny&& aValue, EDA_ITEM* ) -> VALIDATOR_RESULT
                                {
                                    wxString value;

                                    if( !aValue.GetAs( &value ) )
                                        return {};

                                    wxString msg = GetFieldValidationErrorMessage( FIELD_T::SHEET_NAME, value );

                                    if( msg.empty() )
                                        return {};

                                    return std::make_unique<VALIDATION_ERROR_MSG>( msg );
                                } );

        propMgr.AddProperty( new PROPERTY<SCH_SHEET, wxString>( _HKI( "Full Suffix" ),
                    NO_SETTER( SCH_SHEET, wxString ), &SCH_SHEET::GetFullRefSuffixProp ) )
                .SetAvailableFunc( []( INSPECTABLE* aObject )
                                   {
                                       SCH_SHEET* sheet = dynamic_cast<SCH_SHEET*>( aObject );
                                       return sheet && !sheet->GetFullRefSuffixProp().IsEmpty();
                                   } );

        propMgr.AddProperty( new PROPERTY<SCH_SHEET, int>( _HKI( "Border Width" ),
                    &SCH_SHEET::SetBorderWidth, &SCH_SHEET::GetBorderWidth, PROPERTY_DISPLAY::PT_SIZE ) );

        propMgr.AddProperty( new PROPERTY<SCH_SHEET, COLOR4D>( _HKI( "Border Color" ),
                    &SCH_SHEET::SetBorderColor, &SCH_SHEET::GetBorderColor ) );

        propMgr.AddProperty( new PROPERTY<SCH_SHEET, COLOR4D>( _HKI( "Background Color" ),
                    &SCH_SHEET::SetBackgroundColor, &SCH_SHEET::GetBackgroundColor ) );

        const wxString groupAttributes = _HKI( "Attributes" );

        propMgr.AddProperty( new PROPERTY<SCH_SHEET, bool>( _HKI( "Exclude From Board" ),
                    &SCH_SHEET::SetExcludedFromBoardProp, &SCH_SHEET::GetExcludedFromBoardProp ),
                    groupAttributes );
        propMgr.AddProperty( new PROPERTY<SCH_SHEET, bool>( _HKI( "Exclude From Simulation" ),
                    &SCH_SHEET::SetExcludedFromSimProp, &SCH_SHEET::GetExcludedFromSimProp ),
                    groupAttributes );
        propMgr.AddProperty( new PROPERTY<SCH_SHEET, bool>( _HKI( "Exclude From Bill of Materials" ),
                    &SCH_SHEET::SetExcludedFromBOMProp, &SCH_SHEET::GetExcludedFromBOMProp ),
                    groupAttributes );
        propMgr.AddProperty( new PROPERTY<SCH_SHEET, bool>( _HKI( "Do not Populate" ),
                    &SCH_SHEET::SetDNPProp, &SCH_SHEET::GetDNPProp ),
                    groupAttributes );
    }
} _SCH_SHEET_DESC;
