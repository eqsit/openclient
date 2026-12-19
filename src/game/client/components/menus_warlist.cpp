// War list settings adapted from TClient.
#include "menus.h"

#include <base/str.h>

#include <engine/font_icons.h>
#include <engine/shared/config.h>
#include <engine/textrender.h>

#include <game/client/animstate.h>
#include <game/client/gameclient.h>
#include <game/client/ui_listbox.h>
#include <game/localization.h>

#include <algorithm>
#include <deque>
#include <vector>

void CMenus::RenderSettingsWarList(CUIRect MainView)
{
	constexpr float Margin = 10.0f;
	constexpr float MarginSmall = 5.0f;
	constexpr float MarginExtraSmall = 2.5f;
	constexpr float LineSize = 20.0f;
	constexpr float HeadlineFontSize = 20.0f;
	constexpr float HeadlineHeight = HeadlineFontSize;
	constexpr float StandardFontSize = 14.0f;

	CWarList &WarList = GameClient()->m_WarList;
	auto &vEntries = WarList.m_vWarEntries;
	auto &vpTypes = WarList.m_WarTypes;
	static CLineInputBuffered<MAX_NAME_LENGTH> s_NameInput;
	static CLineInputBuffered<MAX_CLAN_LENGTH> s_ClanInput;
	static CLineInputBuffered<MAX_WARLIST_REASON_LENGTH> s_ReasonInput;
	static CLineInputBuffered<MAX_WARLIST_TYPE_LENGTH> s_TypeNameInput;
	static unsigned int s_ColorValue = ColorHSLA(0.0f, 0.0f, 1.0f).Pack(false);
	static bool s_IsClan = false;

	// Commands can replace, erase or move rows between frames. Keep keys, not pointers.
	static int s_SelectedEntry = -1;
	static char s_aSelectedName[MAX_NAME_LENGTH];
	static char s_aSelectedClan[MAX_CLAN_LENGTH];
	static char s_aSelectedReason[MAX_WARLIST_REASON_LENGTH];
	static char s_aSelectedGroup[MAX_WARLIST_TYPE_LENGTH];
	static char s_aSelectedType[MAX_WARLIST_TYPE_LENGTH] = "none";
	static CUi::SConfirmPopupContext s_Confirm;
	static char s_aRemoveType[MAX_WARLIST_TYPE_LENGTH];
	if(s_Confirm.m_Result == CUi::SConfirmPopupContext::CONFIRMED)
	{
		WarList.RemoveWarType(s_aRemoveType);
		s_Confirm.Reset();
	}
	if(s_SelectedEntry >= 0 && (s_SelectedEntry >= (int)vEntries.size() ||
		str_comp(vEntries[s_SelectedEntry].m_aName, s_aSelectedName) != 0 ||
		str_comp(vEntries[s_SelectedEntry].m_aClan, s_aSelectedClan) != 0 ||
		str_comp(vEntries[s_SelectedEntry].m_aReason, s_aSelectedReason) != 0 ||
		str_comp(vEntries[s_SelectedEntry].m_pWarType->m_aWarName, s_aSelectedGroup) != 0))
		s_SelectedEntry = -1;

	CWarType *pSelectedType = WarList.FindWarType(s_aSelectedType);
	auto SelectType = [&](CWarType *pType) {
		pSelectedType = pType;
		str_copy(s_aSelectedType, pType->m_aWarName);
		s_TypeNameInput.Set(pType->m_aWarName);
		s_ColorValue = color_cast<ColorHSLA>(pType->m_Color).Pack(false);
	};
	if(str_comp(s_aSelectedType, pSelectedType->m_aWarName) != 0)
		SelectType(pSelectedType);

	auto ActionButton = [this](CButtonContainer *pId, const char *pText, const CUIRect &Rect, bool Enabled) {
		Rect.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, (Enabled ? 0.5f : 0.25f) * Ui()->ButtonColorMul(pId)), IGraphics::CORNER_ALL, 5.0f);
		Ui()->DoLabel(&Rect, pText, 16.0f * CUi::ms_FontmodHeight, TEXTALIGN_MC);
		return Enabled && Ui()->DoButtonLogic(pId, 0, &Rect, BUTTONFLAG_LEFT);
	};
	auto Icon = [this](const CUIRect &Rect, const char *pText) {
		TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
		Ui()->DoLabel(&Rect, pText, 18.0f, TEXTALIGN_MC);
		TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
	};
	const bool SearchHotkey = !Ui()->IsPopupOpen() && !GameClient()->m_GameConsole.IsActive();
	CUIRect RightView, LeftView, Column1, Column2, Column3, Column4, Button, ButtonL, ButtonR, Label;

	MainView.HSplitTop(MarginSmall, nullptr, &MainView);
	MainView.VSplitMid(&LeftView, &RightView, Margin);
	LeftView.VSplitLeft(MarginSmall, nullptr, &LeftView);
	RightView.VSplitRight(MarginSmall, &RightView, nullptr);

	LeftView.VSplitMid(&Column1, &Column2, Margin);
	RightView.VSplitMid(&Column3, &Column4, Margin);
	const bool SearchPlayers = SearchHotkey && Ui()->MouseInside(&Column4);

	// ======WAR ENTRIES======
	{
		Column1.HSplitTop(HeadlineHeight, &Label, &Column1);
		Label.VSplitRight(25.0f, &Label, &Button);
		Ui()->DoLabel(&Label, Localize("War Entries"), HeadlineFontSize, TEXTALIGN_ML);
		Column1.HSplitTop(MarginSmall, nullptr, &Column1);

		static CButtonContainer s_ReverseEntries;
		static bool s_Reversed = true;
		if(Ui()->DoButton_FontIcon(&s_ReverseEntries, s_Reversed ? FontIcon::CHEVRON_UP : FontIcon::CHEVRON_DOWN, 0, &Button, BUTTONFLAG_LEFT))
		{
			s_Reversed = !s_Reversed;
		}

		CUIRect EntriesSearch;
		Column1.HSplitBottom(25.0f, &Column1, &EntriesSearch);
		EntriesSearch.HSplitTop(MarginSmall, nullptr, &EntriesSearch);

		// Filter the list
		static CLineInputBuffered<128> s_EntriesFilterInput;
		const char *pFilter = s_EntriesFilterInput.GetString();
		std::vector<int> vFiltered;
		for(int i = 0; i < (int)vEntries.size(); ++i)
		{
			const CWarEntry &Entry = vEntries[i];
			if(str_find_nocase(Entry.m_aName, pFilter) || str_find_nocase(Entry.m_aClan, pFilter) || str_find_nocase(Entry.m_pWarType->m_aWarName, pFilter))
				vFiltered.push_back(i);
		}
		if(s_Reversed)
			std::reverse(vFiltered.begin(), vFiltered.end());

		struct SEntryRow
		{
			CButtonContainer m_Delete;
			char m_aReason[MAX_WARLIST_REASON_LENGTH];
		};
		// Keep item IDs and tooltip text alive even if the entry vector changes this frame.
		static std::deque<SEntryRow> s_Rows;
		if(s_Rows.size() < vEntries.size())
			s_Rows.resize(vEntries.size());
		static CListBox s_EntriesListBox;
		s_EntriesListBox.DoStart(35.0f, vFiltered.size(), 1, 2, -1, &Column1);
		int RemoveEntry = -1;
		int OldRow = -1;
		for(int i = 0; i < (int)vFiltered.size(); ++i)
		{
			const int Index = vFiltered[i];
			const CWarEntry &Entry = vEntries[Index];
			SEntryRow &Row = s_Rows[Index];
			if(Index == s_SelectedEntry)
				OldRow = i;
			const CListboxItem Item = s_EntriesListBox.DoNextItem(Row.m_aReason, Index == s_SelectedEntry);
			if(!Item.m_Visible)
				continue;

			CUIRect EntryRect, DeleteButton, EntryTypeRect, WarType, ToolTip;
			Item.m_Rect.Margin(0.0f, &EntryRect);
			EntryRect.VSplitLeft(26.0f, &DeleteButton, &EntryRect);
			DeleteButton.HMargin(7.5f, &DeleteButton);
			DeleteButton.VSplitLeft(MarginSmall, nullptr, &DeleteButton);
			DeleteButton.VSplitRight(MarginExtraSmall, &DeleteButton, nullptr);

			if(Ui()->DoButton_FontIcon(&Row.m_Delete, FontIcon::TRASH, 0, &DeleteButton, BUTTONFLAG_LEFT))
				RemoveEntry = Index;

			const bool IsClan = Entry.m_aClan[0] != '\0';
			EntryRect.VSplitLeft(35.0f, &EntryTypeRect, &EntryRect);
			if(IsClan)
				Icon(EntryTypeRect, "\uF0C0"); // Users
			else
			{
				const CTeeRenderInfo TeeInfo = GetTeeRenderInfo(vec2(35.0f, 35.0f), "default", false, 0, 0);
				RenderTools()->RenderIdleTeeAtCenter(&TeeInfo, EntryTypeRect.Center(), EMOTE_NORMAL);
			}
			if(Entry.m_aReason[0])
			{
				EntryRect.VSplitRight(20.0f, &EntryRect, &ToolTip);
				Icon(ToolTip, FontIcon::COMMENT);
				str_copy(Row.m_aReason, Entry.m_aReason);
				Ui()->DoToolTip(Row.m_aReason, &ToolTip, Row.m_aReason);
			}

			EntryRect.HMargin(MarginExtraSmall, &EntryRect);
			EntryRect.HSplitMid(&EntryRect, &WarType, MarginSmall);

			Ui()->DoLabel(&EntryRect, IsClan ? Entry.m_aClan : Entry.m_aName, StandardFontSize, TEXTALIGN_ML);
			TextRender()->TextColor(Entry.m_pWarType->m_Color);
			Ui()->DoLabel(&WarType, Entry.m_pWarType->m_aWarName, StandardFontSize, TEXTALIGN_ML);
			TextRender()->TextColor(TextRender()->DefaultTextColor());
		}
		const int NewSelectedEntry = s_EntriesListBox.DoEnd();
		if(RemoveEntry >= 0)
		{
			WarList.RemoveWarEntry(&vEntries[RemoveEntry]);
			if(s_SelectedEntry == RemoveEntry)
				s_SelectedEntry = -1;
			else if(s_SelectedEntry > RemoveEntry)
				--s_SelectedEntry;
		}
		else if(NewSelectedEntry >= 0 && NewSelectedEntry < (int)vFiltered.size() && (NewSelectedEntry != OldRow || s_EntriesListBox.WasItemSelected()))
		{
			s_SelectedEntry = vFiltered[NewSelectedEntry];
			const CWarEntry &Entry = vEntries[s_SelectedEntry];
			str_copy(s_aSelectedName, Entry.m_aName);
			str_copy(s_aSelectedClan, Entry.m_aClan);
			str_copy(s_aSelectedReason, Entry.m_aReason);
			str_copy(s_aSelectedGroup, Entry.m_pWarType->m_aWarName);
			s_NameInput.Set(Entry.m_aName);
			s_ClanInput.Set(Entry.m_aClan);
			s_ReasonInput.Set(Entry.m_aReason);
			s_IsClan = Entry.m_aClan[0] != '\0';
			SelectType(Entry.m_pWarType);
		}
		Ui()->DoEditBox_Search(&s_EntriesFilterInput, &EntriesSearch, 14.0f, SearchHotkey && !SearchPlayers);
	}

	// ======WAR ENTRY EDITING======
	Column2.HSplitTop(HeadlineHeight, &Label, &Column2);
	Label.VSplitRight(25.0f, &Label, &Button);
	Ui()->DoLabel(&Label, Localize("Edit Entry"), HeadlineFontSize, TEXTALIGN_ML);
	Column2.HSplitTop(MarginSmall, nullptr, &Column2);
	Column2.HSplitTop(HeadlineFontSize, &Button, &Column2);

	Button.VSplitMid(&ButtonL, &ButtonR, MarginSmall);
	auto EntryField = [this](CLineInput &InputField, CUIRect Rect, bool Enabled, const char *pHint) {
		InputField.SetEmptyText(pHint);
		if(Enabled)
			Ui()->DoEditBox(&InputField, &Rect, 12.0f);
		else
		{
			Rect.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.25f), IGraphics::CORNER_ALL, 3.0f);
			Ui()->ClipEnable(&Rect);
			Rect.VMargin(2.0f, &Rect);
			InputField.Render(&Rect, 12.0f, TEXTALIGN_ML, false, -1.0f, 0.0f);
			Ui()->ClipDisable();
		}
	};
	EntryField(s_NameInput, ButtonL, !s_IsClan, Localize("Name"));
	EntryField(s_ClanInput, ButtonR, s_IsClan, Localize("Clan"));

	Column2.HSplitTop(MarginSmall, nullptr, &Column2);
	Column2.HSplitTop(LineSize, &Button, &Column2);
	Button.VSplitMid(&ButtonL, &ButtonR, MarginSmall);
	static unsigned char s_NameRadio, s_ClanRadio;
	if(DoButton_CheckBox(&s_NameRadio, Localize("Name"), !s_IsClan, &ButtonL))
		s_IsClan = false;
	if(DoButton_CheckBox(&s_ClanRadio, Localize("Clan"), s_IsClan, &ButtonR))
		s_IsClan = true;
	if(s_IsClan)
		s_NameInput.Clear();
	else
		s_ClanInput.Clear();

	Column2.HSplitTop(MarginSmall, nullptr, &Column2);
	Column2.HSplitTop(HeadlineFontSize, &Button, &Column2);
	s_ReasonInput.SetEmptyText(Localize("Reason"));
	Ui()->DoEditBox(&s_ReasonInput, &Button, 12.0f);

	static CButtonContainer s_AddButton, s_OverrideButton;

	Column2.HSplitTop(MarginSmall, nullptr, &Column2);
	Column2.HSplitTop(LineSize * 2.0f, &Button, &Column2);
	Button.VSplitMid(&ButtonL, &ButtonR, MarginSmall);

	const bool HasTarget = !s_NameInput.IsEmpty() || !s_ClanInput.IsEmpty();
	if(ActionButton(&s_OverrideButton, Localize("Override Entry"), ButtonL, HasTarget && s_SelectedEntry >= 0))
	{
		WarList.UpdateWarEntry(s_SelectedEntry, s_NameInput.GetString(), s_ClanInput.GetString(), s_ReasonInput.GetString(), pSelectedType);
		str_copy(s_aSelectedName, s_NameInput.GetString());
		str_copy(s_aSelectedClan, s_ClanInput.GetString());
		str_copy(s_aSelectedReason, s_ReasonInput.GetString());
		str_copy(s_aSelectedGroup, pSelectedType->m_aWarName);
	}
	if(ActionButton(&s_AddButton, Localize("Add Entry"), ButtonR, HasTarget))
	{
		WarList.AddWarEntry(s_NameInput.GetString(), s_ClanInput.GetString(), s_ReasonInput.GetString(), pSelectedType->m_aWarName);
		s_SelectedEntry = -1;
	}
	Column2.HSplitTop(MarginSmall, nullptr, &Column2);
	Column2.HSplitTop(HeadlineFontSize + MarginSmall, &Button, &Column2);
	Button.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.25f), IGraphics::CORNER_ALL, 3.0f);
	TextRender()->TextColor(pSelectedType->m_Color);
	Ui()->DoLabel(&Button, pSelectedType->m_aWarName, HeadlineFontSize, TEXTALIGN_MC);
	TextRender()->TextColor(TextRender()->DefaultTextColor());

	Column2.HSplitBottom(150.0f, nullptr, &Column2);

	Column2.HSplitTop(HeadlineHeight, &Label, &Column2);
	Ui()->DoLabel(&Label, Localize("Settings"), HeadlineFontSize, TEXTALIGN_ML);
	Column2.HSplitTop(MarginSmall, nullptr, &Column2);

	DoButton_CheckBoxAutoVMarginAndSet(&g_Config.m_TcWarListAllowDuplicates, Localize("Allow Duplicate Entries"), &g_Config.m_TcWarListAllowDuplicates, &Column2, LineSize);
	DoButton_CheckBoxAutoVMarginAndSet(&g_Config.m_TcWarList, Localize("Enable warlist"), &g_Config.m_TcWarList, &Column2, LineSize);
	DoButton_CheckBoxAutoVMarginAndSet(&g_Config.m_TcWarListChat, Localize("Colors in chat"), &g_Config.m_TcWarListChat, &Column2, LineSize);
	DoButton_CheckBoxAutoVMarginAndSet(&g_Config.m_TcWarListScoreboard, Localize("Colors in scoreboard"), &g_Config.m_TcWarListScoreboard, &Column2, LineSize);
	DoButton_CheckBoxAutoVMarginAndSet(&g_Config.m_TcWarListSpectate, Localize("Colors in spectate select"), &g_Config.m_TcWarListSpectate, &Column2, LineSize);
	DoButton_CheckBoxAutoVMarginAndSet(&g_Config.m_TcWarListShowClan, Localize("Show clan if war"), &g_Config.m_TcWarListShowClan, &Column2, LineSize);

	// ======WAR TYPE EDITING======

	Column3.HSplitTop(HeadlineHeight, &Label, &Column3);
	Ui()->DoLabel(&Label, Localize("War Groups"), HeadlineFontSize, TEXTALIGN_ML);
	Column3.HSplitTop(MarginSmall, nullptr, &Column3);

	CUIRect WarTypeList;
	Column3.HSplitBottom(180.0f, &WarTypeList, &Column3);
	int SelectedOldType = -1;
	static CListBox s_WarTypeListBox;
	s_WarTypeListBox.DoStart(25.0f, vpTypes.size(), 1, 2, -1, &WarTypeList, true, IGraphics::CORNER_ALL, true);
	struct SGroupRow
	{
		unsigned char m_Id;
		CButtonContainer m_Delete;
	};
	static std::deque<SGroupRow> s_GroupRows;
	if(s_GroupRows.size() < vpTypes.size())
		s_GroupRows.resize(vpTypes.size());
	for(int i = 0; i < (int)vpTypes.size(); ++i)
	{
		CWarType *pType = vpTypes[i];
		if(pType == pSelectedType)
			SelectedOldType = i;
		const CListboxItem Item = s_WarTypeListBox.DoNextItem(&s_GroupRows[i].m_Id, pType == pSelectedType);
		if(!Item.m_Visible)
			continue;

		CUIRect TypeRect, DeleteButton;
		Item.m_Rect.Margin(0.0f, &TypeRect);

		if(pType->m_Removable)
		{
			TypeRect.VSplitRight(20.0f, &TypeRect, &DeleteButton);
			DeleteButton.HSplitTop(20.0f, &DeleteButton, nullptr);
			DeleteButton.Margin(2.0f, &DeleteButton);
			if(Ui()->DoButton_FontIcon(&s_GroupRows[i].m_Delete, FontIcon::TRASH, 0, &DeleteButton, BUTTONFLAG_LEFT, IGraphics::CORNER_ALL, true, ColorRGBA(0.0f, 0.0f, 0.0f, 0.0f)))
			{
				str_copy(s_aRemoveType, pType->m_aWarName);
				char aMessage[256];
				str_format(aMessage, sizeof(aMessage), Localize("Are you sure that you want to remove '%s' from your war groups?"), s_aRemoveType);
				str_format(s_Confirm.m_aMessage, sizeof(s_Confirm.m_aMessage), "%s\n%s", Localize("Remove War Group"), aMessage);
				s_Confirm.YesNoButtons();
				Ui()->ShowPopupConfirm(Ui()->MouseX(), Ui()->MouseY(), &s_Confirm);
			}
		}
		TextRender()->TextColor(pType->m_Color);
		Ui()->DoLabel(&TypeRect, pType->m_aWarName, StandardFontSize, TEXTALIGN_ML);
		TextRender()->TextColor(TextRender()->DefaultTextColor());
	}
	const int NewSelectedType = s_WarTypeListBox.DoEnd();
	if(NewSelectedType >= 0 && NewSelectedType < (int)vpTypes.size() && (SelectedOldType != NewSelectedType || s_WarTypeListBox.WasItemSelected()))
		SelectType(vpTypes[NewSelectedType]);

	Column3.HSplitTop(MarginSmall, nullptr, &Column3);
	Column3.HSplitTop(HeadlineFontSize + MarginSmall, &Button, &Column3);
	s_TypeNameInput.SetEmptyText(Localize("Group Name"));
	Ui()->DoEditBox(&s_TypeNameInput, &Button, 12.0f);
	static CButtonContainer s_AddGroupButton, s_OverrideGroupButton, s_GroupColorPicker;

	Column3.HSplitTop(MarginSmall, nullptr, &Column3);
	DoLine_ColorPicker(&s_GroupColorPicker, 25.0f, 13.0f, 5.0f, &Column3, Localize("Color"), &s_ColorValue, ColorRGBA(1.0f, 1.0f, 1.0f), false);
	const ColorRGBA GroupColor = color_cast<ColorRGBA>(ColorHSLA(s_ColorValue, false));

	Column3.HSplitTop(LineSize * 2.0f, &Button, &Column3);
	Button.VSplitMid(&ButtonL, &ButtonR, MarginSmall);
	const char *pName = s_TypeNameInput.GetString();
	const bool ValidName = !s_TypeNameInput.IsEmpty() && str_comp(pName, "none") != 0;
	const CWarType *pExisting = WarList.FindWarType(pName);
	const bool Available = pExisting == WarList.m_pWarTypeNone;
	if(ActionButton(&s_OverrideGroupButton, Localize("Override Group"), ButtonL, ValidName && NewSelectedType > 0 && (Available || pExisting == pSelectedType)))
	{
		WarList.UpsertWarType(NewSelectedType, pName, GroupColor);
		SelectType(pSelectedType);
		if(s_SelectedEntry >= 0 && vEntries[s_SelectedEntry].m_pWarType == pSelectedType)
			str_copy(s_aSelectedGroup, pSelectedType->m_aWarName);
	}
	if(ActionButton(&s_AddGroupButton, Localize("Add Group"), ButtonR, ValidName && Available))
	{
		WarList.AddWarType(pName, GroupColor);
		SelectType(WarList.FindWarType(pName));
	}

	// ======ONLINE PLAYER LIST======

	Column4.HSplitTop(HeadlineHeight, &Label, &Column4);
	Ui()->DoLabel(&Label, Localize("Online Players"), HeadlineFontSize, TEXTALIGN_ML);
	Column4.HSplitTop(MarginSmall, nullptr, &Column4);
	CUIRect PlayerSearch;
	Column4.HSplitBottom(25.0f, &Column4, &PlayerSearch);
	PlayerSearch.HSplitTop(MarginSmall, nullptr, &PlayerSearch);
	static CLineInputBuffered<128> s_PlayerSearchInput;
	Ui()->DoEditBox_Search(&s_PlayerSearchInput, &PlayerSearch, 14.0f, SearchPlayers);

	int aPlayers[MAX_CLIENTS];
	int NumPlayers = 0;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(!GameClient()->m_Snap.m_apPlayerInfos[i])
			continue;

		const auto &Client = GameClient()->m_aClients[i];

		if(!str_find_nocase(Client.m_aName, s_PlayerSearchInput.GetString()) &&
			!str_find_nocase(Client.m_aClan, s_PlayerSearchInput.GetString()))
			continue;
		aPlayers[NumPlayers++] = i;
	}
	static CListBox s_PlayerListBox;
	static unsigned char s_aPlayerItemIds[MAX_CLIENTS];
	static CButtonContainer s_aNameButtons[MAX_CLIENTS], s_aClanButtons[MAX_CLIENTS];
	s_PlayerListBox.DoStart(30.0f, NumPlayers, 1, 2, -1, &Column4, true, IGraphics::CORNER_ALL, true);
	for(int Row = 0; Row < NumPlayers; ++Row)
	{
		const int i = aPlayers[Row];
		const auto &Client = GameClient()->m_aClients[i];
		const CListboxItem Item = s_PlayerListBox.DoNextItem(&s_aPlayerItemIds[i], false);
		if(!Item.m_Visible)
			continue;

		CUIRect PlayerRect, TeeRect, NameRect, ClanRect;
		Item.m_Rect.Margin(0.0f, &PlayerRect);
		PlayerRect.VSplitLeft(25.0f, &TeeRect, &PlayerRect);

		PlayerRect.VSplitMid(&NameRect, &ClanRect);
		PlayerRect = NameRect;
		PlayerRect.x = TeeRect.x;
		PlayerRect.w += TeeRect.w;
		TextRender()->TextColor(WarList.GetWarData(i).m_NameColor);
		ColorRGBA NameButtonColor = Ui()->CheckActiveItem(&s_aNameButtons[i]) ? ColorRGBA(1.0f, 1.0f, 1.0f, 0.75f) :
											(Ui()->HotItem() == &s_aNameButtons[i] ? ColorRGBA(1.0f, 1.0f, 1.0f, 0.33f) : ColorRGBA(1.0f, 1.0f, 1.0f, 0.0f));
		PlayerRect.Draw(NameButtonColor, IGraphics::CORNER_L, 5.0f);
		Ui()->DoLabel(&NameRect, Client.m_aName, StandardFontSize, TEXTALIGN_ML);
		if(Ui()->DoButtonLogic(&s_aNameButtons[i], false, &PlayerRect, BUTTONFLAG_LEFT))
		{
			s_IsClan = false;
			s_ClanInput.Clear();
			s_NameInput.Set(Client.m_aName);
		}

		TextRender()->TextColor(WarList.GetWarData(i).m_ClanColor);
		ColorRGBA ClanButtonColor = Ui()->CheckActiveItem(&s_aClanButtons[i]) ? ColorRGBA(1.0f, 1.0f, 1.0f, 0.75f) :
											(Ui()->HotItem() == &s_aClanButtons[i] ? ColorRGBA(1.0f, 1.0f, 1.0f, 0.33f) : ColorRGBA(1.0f, 1.0f, 1.0f, 0.0f));
		ClanRect.Draw(ClanButtonColor, IGraphics::CORNER_R, 5.0f);
		Ui()->DoLabel(&ClanRect, Client.m_aClan, StandardFontSize, TEXTALIGN_ML);
		if(Ui()->DoButtonLogic(&s_aClanButtons[i], false, &ClanRect, BUTTONFLAG_LEFT))
		{
			s_IsClan = true;
			s_NameInput.Clear();
			s_ClanInput.Set(Client.m_aClan);
		}
		TextRender()->TextColor(TextRender()->DefaultTextColor());

		CTeeRenderInfo TeeInfo = Client.m_RenderInfo;
		TeeInfo.m_Size = 25.0f;
		RenderTools()->RenderTee(CAnimState::GetIdle(), &TeeInfo, 0, vec2(1.0f, 0.0f), TeeRect.Center() + vec2(-1.0f, 2.5f));
	}
	s_PlayerListBox.DoEnd();
}
