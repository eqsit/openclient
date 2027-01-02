/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com. */
#include "menus.h"

#include <base/str.h>

#include <engine/client.h>
#include <engine/discord.h>
#include <engine/font_icons.h>
#include <engine/shared/client_profile.h>
#include <engine/shared/config.h>
#include <engine/storage.h>

#include <game/client/components/key_binder.h>
#include <game/client/gameclient.h>
#include <game/client/ui.h>
#include <game/client/ui_listbox.h>
#include <game/client/ui_scrollregion.h>
#include <game/editor/editor.h>
#include <game/localization.h>

#include <algorithm>
#include <cmath>
#include <cstring>

// Layout recovered from KRX 0x1402482d0 and its six page renderers.
// Evidence and original conditional card sizes: research/easy-port-20261030/.
void CMenus::RenderSettingsKrx(CUIRect MainView)
{
	if(OpenKrx::g_NullStandalone)
	{
		RenderSettingsNull(MainView);
		return;
	}
	constexpr size_t NumProfiles = std::size(OpenKrx::PROFILE_NAMES);
	static CButtonContainer s_aProfiles[NumProfiles];
	CUIRect ProfileBar, ProfileButton;
	MainView.HSplitTop(28.0f, &ProfileBar, &MainView);
	for(size_t Index = 0; Index < NumProfiles; ++Index)
	{
		ProfileBar.VSplitLeft(MainView.w / NumProfiles, &ProfileButton, &ProfileBar);
		if(DoButton_MenuTab(&s_aProfiles[Index], OpenKrx::PROFILE_NAMES[Index],
			g_Config.m_OpenKrxAvoidProvider == static_cast<int>(Index), &ProfileButton, IGraphics::CORNER_ALL))
			GameClient()->SetFeatureProfile(Index);
	}
	MainView.HSplitTop(8.0f, nullptr, &MainView);
	if(OpenKrx::NullProfileActive())
	{
		if(g_Config.m_NullTasEnabled)
		{
			static bool s_TasTab = false;
			static CButtonContainer s_aTabs[2];
			CUIRect Tabs, Features, Tas;
			MainView.HSplitTop(24.0f, &Tabs, &MainView);
			MainView.HSplitTop(6.0f, nullptr, &MainView);
			Tabs.VSplitMid(&Features, &Tas, 3.0f);
			if(DoButton_MenuTab(&s_aTabs[0], Localize("Main"), !s_TasTab, &Features, IGraphics::CORNER_ALL))
				s_TasTab = false;
			if(DoButton_MenuTab(&s_aTabs[1], "TAS-Beta", s_TasTab, &Tas, IGraphics::CORNER_ALL))
				s_TasTab = true;
			if(s_TasTab)
			{
				RenderSettingsTas(MainView);
				return;
			}
		}
		RenderSettingsNull(MainView);
		return;
	}
	const bool Nrx = OpenKrx::NrxProfileActive();
	int &MenuTab = g_Config.m_KrxMenuTab;
	constexpr int DummyTab = 6;
	const char *const apTabs[] = {"Aimbot", "Misc", "Visuals & HUD", "Avoid", "TAS", "Settings", "Dummy"};
	constexpr int aTabOrder[] = {0, 1, DummyTab, 2, 3, 4, 5};
	static CButtonContainer s_aTabs[std::size(apTabs)];
	CUIRect Tabs, Button;
	MainView.HSplitTop(20.0f, &Tabs, &MainView);
	const float TabWidth = Tabs.w / (Nrx ? std::size(apTabs) : DummyTab);
	for(const int Index : aTabOrder)
	{
		if(Index >= DummyTab && !Nrx)
			continue;
		Tabs.VSplitLeft(TabWidth, &Button, &Tabs);
		// Match the KRX strip, with rounded corners at the two ends.
		const int Corners = Index == 0 ? IGraphics::CORNER_L : Index == 5 ? IGraphics::CORNER_R : IGraphics::CORNER_NONE;
		if(DoButton_MenuTab(&s_aTabs[Index], apTabs[Index], MenuTab == Index, &Button,
			   Corners, nullptr, nullptr, nullptr, nullptr, 4.0f))
			MenuTab = Index;
	}
	if(MenuTab < 0 || MenuTab > (Nrx ? DummyTab : DummyTab - 1))
		return;
	bool FlyPage = false;
	if(MenuTab == 3)
	{
		// Original Avoid page has a 20-unit agent dropdown after two 2-unit gaps.
		MainView.HSplitTop(4.0f, nullptr, &MainView);
		MainView.HSplitTop(20.0f, &Button, &MainView);
		static CUi::SDropDownState s_AgentDropDown;
		static CScrollRegion s_AgentDropDownScroll;
		s_AgentDropDown.m_SelectionPopupContext.m_pScrollRegion = &s_AgentDropDownScroll;
		const char *apAgents[] = {"Basic", "Legit", "Blatant", "Fent Bot", "Pilot Bot", Localize("Fly mode")};
		constexpr int FlyAgent = 5;
		const int Previous = OpenKrx::NrxFlySelected() ? FlyAgent : std::clamp(g_Config.m_AvoidAgentType, 0, 4);
		const int Agent = Ui()->DoDropDown(&Button, Previous, apAgents, Nrx ? 6 : 5, s_AgentDropDown);
		if(Agent != Previous && Nrx)
			g_Config.m_NrxFlySelected = Agent == FlyAgent;
		FlyPage = Agent == FlyAgent;
		if(!FlyPage && Agent != Previous && Agent != g_Config.m_AvoidAgentType)
			g_Config.m_AvoidAgentType = Agent;
		if(Agent == 0)
			return;
		if(Agent == 2)
		{
			RenderSettingsAvoid(MainView);
			return;
		}
	}

	static CScrollRegion s_aScrollRegions[std::size(apTabs)], s_FlyScroll;
	static CScrollRegion s_aAvoidScrollRegions[5];
	CScrollRegion &Scroll = FlyPage ? s_FlyScroll :
		MenuTab == 3 ? s_aAvoidScrollRegions[std::clamp(g_Config.m_AvoidAgentType, 0, 4)] :
		s_aScrollRegions[MenuTab];
	CScrollRegionParams Params;
	Params.m_ScrollUnit = 120.0f;
	Scroll.Begin(&MainView, &Params);
	CUIRect Left, Right, Body, Row;
	MainView.VSplitMid(&Left, &Right);
	if(MenuTab == 4)
		Left.VMargin(10.0f, &Left);
	else
		Right.VMargin(10.0f, &Right);
	const auto Card = [&](CUIRect &Column, float Height, const char *pTitle, const char *pHelpUrl = nullptr, bool *pShowOptions = nullptr) {
		Column.HSplitTop(10.0f, nullptr, &Column);
		CUIRect Panel, Header;
		Column.HSplitTop(Height, &Panel, &Column);
		if(!Scroll.AddRect(Panel))
			return false;
		Panel.Draw(ColorRGBA(1, 1, 1, 0.25f), IGraphics::CORNER_ALL, 10.0f);
		Panel.VMargin(10.0f, &Body);
		Body.HSplitTop(5.0f, nullptr, &Body);
		Body.HSplitTop(30.0f, &Header, &Body);
		if(pHelpUrl)
		{
			CUIRect Help;
			Header.VSplitRight(40.0f, &Header, &Help);
			static CButtonContainer s_aHelp[std::size(apTabs)];
			if(Ui()->DoButton_FontIcon(&s_aHelp[MenuTab], FontIcon::BOOK, 0, &Help, BUTTONFLAG_LEFT))
				Client()->ViewLink(pHelpUrl);
		}
		if(pShowOptions)
		{
			CUIRect Options;
			Header.VSplitRight(Header.w * 0.55f, &Header, &Options);
			Options.HMargin(5.0f, &Options);
			static CButtonContainer s_Options;
			if(DoButton_Menu(&s_Options, Localize("OpenKRX options"), *pShowOptions, &Options))
				*pShowOptions = !*pShowOptions;
		}
		Ui()->DoLabel(&Header, Localize(pTitle), 20.0f,
			MenuTab == 3 || MenuTab == 4 ? TEXTALIGN_TL : TEXTALIGN_ML);
		return true;
	};
	const auto Check = [&](int &Value, const char *pText, bool Indent = false, const char *pTip = nullptr) {
		Body.HSplitTop(20.0f, &Row, &Body);
		if(Indent)
			Row.VSplitLeft(20.0f, nullptr, &Row);
		if(DoButton_CheckBox(&Value, Localize(pText), Value, &Row))
			Value ^= 1;
		if(pTip)
			Ui()->DoToolTip(&Value, &Row, Localize(pTip), 340.0f);
	};
	const auto Slider = [&](int &Value, const char *pText, int Min, int Max, bool Indent = false, const char *pTip = nullptr, bool Logarithmic = false, unsigned Flags = CUi::SCROLLBAR_OPTION_NOCLAMPVALUE) {
		Body.HSplitTop(20.0f, &Row, &Body);
		if(Indent)
			Row.VSplitLeft(20.0f, nullptr, &Row);
		Ui()->DoScrollbarOption(&Value, &Value, &Row, Localize(pText), Min, Max,
			Logarithmic ? static_cast<const IScrollbarScale *>(&CUi::ms_LogarithmicScrollbarScale) : &CUi::ms_LinearScrollbarScale, Flags);
		if(pTip)
			Ui()->DoToolTip(&Value, &Row, Localize(pTip), 340.0f);
	};
	const auto LogSlider = [&](int &Value, const char *pText, int Min, int Max, bool Indent = false, const char *pTip = nullptr, unsigned Flags = CUi::SCROLLBAR_OPTION_NOCLAMPVALUE) {
		Slider(Value, pText, Min, Max, Indent, pTip, true, Flags);
	};
	const auto Text = [&](char *pValue, size_t Size, const char *pText, int Index, const char *pEmpty = nullptr) {
		static CLineInput s_aInputs[10];
		Body.HSplitTop(20.0f, &Row, &Body);
		CUIRect Label;
		if(pText && *pText)
		{
			Row.VSplitLeft(85.0f, &Label, &Row);
			Ui()->DoLabel(&Label, Localize(pText), 13.0f, TEXTALIGN_ML);
		}
		s_aInputs[Index].SetBuffer(pValue, Size);
		s_aInputs[Index].SetEmptyText(pEmpty ? Localize(pEmpty) : "");
		Ui()->DoClearableEditBox(&s_aInputs[Index], &Row, 13.0f);
	};
	const auto Pair = [&](int &First, const char *pFirst, int &Second, const char *pSecond,
				  const char *pFirstTip = nullptr, const char *pSecondTip = nullptr) {
		Body.HSplitTop(20.0f, &Row, &Body);
		CUIRect LeftRow, RightRow;
		Row.VSplitLeft(200.0f, &LeftRow, &RightRow);
		if(DoButton_CheckBox(&First, Localize(pFirst), First, &LeftRow))
			First ^= 1;
		if(DoButton_CheckBox(&Second, Localize(pSecond), Second, &RightRow))
			Second ^= 1;
		if(pFirstTip)
			Ui()->DoToolTip(&First, &LeftRow, Localize(pFirstTip), 340.0f);
		if(pSecondTip)
			Ui()->DoToolTip(&Second, &RightRow, Localize(pSecondTip), 340.0f);
	};
	const auto FlatSlider = [&](int &Value, const char *pText, int Min, int Max, const char *pTip = nullptr) {
		Body.HSplitTop(20.0f, &Row, &Body);
		CUIRect Label;
		Row.VSplitMid(&Label, &Row);
		char aLabel[256];
		if(&Value == &g_Config.m_KrxIdStealerSpeed)
			str_format(aLabel, sizeof(aLabel), Localize("Stealer Speed: %d sec"), Value);
		else
			str_format(aLabel, sizeof(aLabel), "%s: %d", Localize(pText), Value);
		Ui()->DoLabel(&Label, aLabel, 13.0f, TEXTALIGN_ML);
		// Truncation is intentional while dragging, but rounding a stored integer
		// through float every frame can change it just by scrolling past the row.
		const float Current = (std::clamp(Value, Min, Max) - Min) / (float)(Max - Min);
		const float Position = Ui()->DoScrollbarH(&Value, &Row, Current);
		if(Position != Current)
			Value = Min + (int)(Position * (Max - Min) + (Min == 0 ? .1f : 0.f));
		if(pTip)
			Ui()->DoToolTip(&Value, &Row, Localize(pTip), 340.0f);
	};
	static CButtonContainer s_aColorReset[32];
	const auto Color = [&](unsigned &Value, const char *pText, int Index, unsigned Default) {
		DoLine_ColorPicker(&s_aColorReset[Index], 25.0f, 14.0f, MenuTab == 4 ? 2.0f : 0.0f, &Body, Localize(pText), &Value,
			color_cast<ColorRGBA>(ColorHSLA(Default)), false);
	};
	const auto Choice = [&](int &Value, const char *pText, const char **ppNames, int Count, int Index, bool Indent = false) {
		static CUi::SDropDownState s_aDropDowns[40];
		static CScrollRegion s_aDropDownScrolls[40];
		Body.HSplitTop(20.0f, &Row, &Body);
		if(Indent)
			Row.VSplitLeft(20.0f, nullptr, &Row);
		CUIRect Label;
		if(pText && *pText)
		{
			const char *pLabel = Localize(pText);
			const float Width = Nrx ? std::min(Row.w * 0.55f, std::max(80.0f, TextRender()->TextWidth(13.0f, pLabel) + 10.0f)) : 80.0f;
			Row.VSplitLeft(Width, &Label, &Row);
			Ui()->DoLabel(&Label, pLabel, 13.0f, TEXTALIGN_ML);
		}
		s_aDropDowns[Index].m_SelectionPopupContext.m_pScrollRegion = &s_aDropDownScrolls[Index];
		Value = Ui()->DoDropDown(&Row, Value, ppNames, Count, s_aDropDowns[Index]);
	};
	const auto Key = [&](int Index, const char *pLabel, const char *pCommand) {
		char aNrxCommand[160] = "", aLegacyNrxCommand[160] = "";
		if(str_startswith(pCommand, "toggle krx_") || str_startswith(pCommand, "+toggle krx_"))
		{
			const char *pSpace = str_find(pCommand, " ");
			str_format(aNrxCommand, sizeof(aNrxCommand), "%.*s nrx_%s", static_cast<int>(pSpace - pCommand), pCommand, pSpace + 1);
			str_format(aLegacyNrxCommand, sizeof(aLegacyNrxCommand), "%.*s nlrx_%s", static_cast<int>(pSpace - pCommand), pCommand, pSpace + 1);
		}
		static CButtonContainer s_aKeys[24], s_aClear[24];
		CBindSlot Current = EMPTY_BIND_SLOT;
		for(int Modifier = 0; Modifier < KeyModifier::COMBINATION_COUNT; ++Modifier)
			for(int KeyIndex = 0; KeyIndex < KEY_LAST; ++KeyIndex)
				if(str_comp(GameClient()->m_Binds.Get(KeyIndex, Modifier), pCommand) == 0 ||
					(aNrxCommand[0] && str_comp(GameClient()->m_Binds.Get(KeyIndex, Modifier), aNrxCommand) == 0) ||
					(aLegacyNrxCommand[0] && str_comp(GameClient()->m_Binds.Get(KeyIndex, Modifier), aLegacyNrxCommand) == 0))
					Current = CBindSlot(KeyIndex, Modifier);
		Body.HSplitTop(20.0f, &Row, &Body);
		CUIRect Label;
		Row.VSplitLeft(135.0f, &Label, &Row);
		char aLabel[128];
		str_format(aLabel, sizeof(aLabel), "%s:", Localize(pLabel));
		Ui()->DoLabel(&Label, aLabel, 13.0f, MenuTab == 4 ? TEXTALIGN_TL : TEXTALIGN_ML);
		const auto Result = GameClient()->m_KeyBinder.DoKeyReader(&s_aKeys[Index], &s_aClear[Index], &Row, Current, false, false);
		if(!Result.m_Aborted && Result.m_Bind != Current)
		{
			if(Nrx && Result.m_Bind != EMPTY_BIND_SLOT)
			{
				int Count = 0;
				const auto *pTable = CNullBinds::Table(Count);
				for(int I = 0; I < Count; ++I)
				{
					const auto &Entry = pTable[I];
					if(Entry.m_pNrxOverride && (Entry.m_Kind == CNullBinds::KIND_TOGGLE || Entry.m_Kind == CNullBinds::KIND_FLY_HOLD) &&
						Entry.NrxSlot() == Result.m_Bind && GameClient()->m_NullBinds.Entitled(Entry))
					{
						PopupMessage(Localize("Key already used by NRX"), Localize(Entry.m_pName), Localize("OK"));
						Body.HSplitTop(2.0f, nullptr, &Body);
						return;
					}
				}
			}
			if(Current != EMPTY_BIND_SLOT)
				GameClient()->m_Binds.Bind(Current.m_Key, "", false, Current.m_ModifierMask);
			if(Result.m_Bind != EMPTY_BIND_SLOT)
				GameClient()->m_Binds.Bind(Result.m_Bind.m_Key, pCommand, false, Result.m_Bind.m_ModifierMask);
		}
		Body.HSplitTop(2.0f, nullptr, &Body);
	};

	const auto Bind = [&](int &Value, const char *pLabel, int Index, float LabelWidth = 135.0f) {
		static CButtonContainer s_aReaders[20], s_aClears[20];
		CUIRect Label;
		Body.HSplitTop(20.0f, &Row, &Body);
		Row.VSplitLeft(LabelWidth, &Label, &Row);
		Ui()->DoLabel(&Label, Localize(pLabel), 13.0f, TEXTALIGN_ML);
		Body.HSplitTop(2.0f, nullptr, &Body);
		const auto *pBinding = CNullBinds::FindNrxBinding(Value);
		if(!pBinding)
			return;
		const CBindSlot Current = pBinding->NrxSlot();
		const auto Result = GameClient()->m_KeyBinder.DoKeyReader(&s_aReaders[Index], &s_aClears[Index], &Row, Current, false, false);
		if(!Result.m_Aborted && Result.m_Bind != Current)
			pBinding->SetNrxSlot(Result.m_Bind);
	};

	if(Nrx && (MenuTab == 0 || MenuTab == DummyTab || FlyPage))
	{
		const auto Panel = [&](CUIRect &Column, const char *pTitle, int Rows, float Extra = 0.0f) {
			return Card(Column, 45.0f + 20.0f * Rows + Extra, pTitle);
		};
		if(MenuTab == 0)
		{
			if(Panel(Left, "Main", 5 + !!g_Config.m_NullAimbotSticky + !!g_Config.m_NullAimbotLead))
			{
				Check(g_Config.m_NullAimbot, "Enable");
				Check(g_Config.m_NullAimbotIgnoreFriends, "Never target a friend");
				Check(g_Config.m_NullAimbotSticky, "Stay on the current target");
				if(g_Config.m_NullAimbotSticky)
					Slider(g_Config.m_NullAimbotStickyMargin, "Target switch margin", 0, 90, true);
				Check(g_Config.m_NullAimbotLineOfSight, "Ignore targets behind a wall");
				Check(g_Config.m_NullAimbotLead, "Lead moving targets");
				if(g_Config.m_NullAimbotLead)
					Slider(g_Config.m_NullPingLead, "Ping compensation (ticks)", 0, 10, true);
			}
			if(Panel(Left, "Hotkeys", 2))
			{
				Bind(g_Config.m_NullBindAimbot, "Aimbot", 0);
				Bind(g_Config.m_NullBindAimbotHook, "Aimbot hook", 1);
			}
			if(Panel(Left, "Maximum knockback", 5))
			{
				Check(g_Config.m_NullAimbotKnockGun, "Pistol");
				Check(g_Config.m_NullAimbotKnockShotgun, "Shotgun");
				Check(g_Config.m_NullAimbotKnockGrenade, "Grenade");
				Check(g_Config.m_NullAimbotKnockLaser, "Laser");
				Slider(g_Config.m_NullAimbotKnockRange, "Max knockback range", 40, 800);
			}

			struct SWeapon
			{
				const char *m_pName;
				int &m_Enabled;
				int &m_Fov;
				int &m_Priority;
				int &m_Draw;
				int &m_Opacity;
			};
#define NRX_WEAPON(Name, Label) {Label, g_Config.m_NullAimbot##Name, g_Config.m_NullAimbotFov##Name, g_Config.m_NullAimbotPriority##Name, g_Config.m_NullAimbotDraw##Name, g_Config.m_NullAimbotAlpha##Name}
			const SWeapon aWeapons[] = {
				NRX_WEAPON(Hook, "Hook"), NRX_WEAPON(Hammer, "Hammer"), NRX_WEAPON(Gun, "Pistol"),
				NRX_WEAPON(Shotgun, "Shotgun"), NRX_WEAPON(Grenade, "Grenade"), NRX_WEAPON(Laser, "Laser"),
			};
#undef NRX_WEAPON
			const char *apRing[] = {Localize("Don't show"), Localize("Always show"), Localize("Show only when held")};
			for(int Index = 0; Index < static_cast<int>(std::size(aWeapons)); ++Index)
			{
				const auto &Weapon = aWeapons[Index];
				const bool Grenade = Index == 4;
				const bool Laser = Index == 5;
				const int Rows = 1 + (Weapon.m_Enabled ? 3 + !!Weapon.m_Draw + Grenade + Laser + (Laser && g_Config.m_NullAimbotWallbounce) : 0);
				if(!Panel(Right, Weapon.m_pName, Rows))
					continue;
				Check(Weapon.m_Enabled, "Enable");
				if(!Weapon.m_Enabled)
					continue;
				Slider(Weapon.m_Fov, "Field of view", 5, 360);
				Check(Weapon.m_Priority, Weapon.m_Priority ? "Target Priority: Closest to Player" : "Target Priority: Closest to Crosshair");
				Choice(Weapon.m_Draw, "Range ring", apRing, 3, 20 + Index);
				if(Weapon.m_Draw)
					Slider(Weapon.m_Opacity, "Ring opacity", 5, 100, true);
				if(Grenade)
					Check(g_Config.m_NullAimbotArc, "Lob grenades over walls");
				if(Laser)
				{
					Check(g_Config.m_NullAimbotWallbounce, "Bounce lasers off walls");
					if(g_Config.m_NullAimbotWallbounce)
						Slider(g_Config.m_NullAimbotWallbounceRays, "Wall bounce search angles", 24, 360, true);
				}
			}
		}
		else if(FlyPage)
		{
			if(Panel(Left, "Fly mode", 4, 25.0f))
			{
				Check(g_Config.m_NullFlyMode, "Enable");
				Slider(g_Config.m_NullFlyModeSpeed, "Marker speed", 50, 4000);
				Color(g_Config.m_NullFlyModeColor, "Marker color", 28, DefaultConfig::NullFlyModeColor);
				Bind(g_Config.m_NullBindFlyMode, "Fly Mode", 2);
				Bind(g_Config.m_NullBindFlyHold, "Fly Mode (hold)", 3);
			}
			if(Panel(Right, "Pathfinding", g_Config.m_NullFlyModePathfinder ? 5 : 1))
			{
				Check(g_Config.m_NullFlyModePathfinder, "Enable");
				if(g_Config.m_NullFlyModePathfinder)
				{
					Check(g_Config.m_NullFlyModePathDraw, "Show the route");
					Check(g_Config.m_NullFlyModePathAvoidFreeze, "Avoid freeze on route");
					Slider(g_Config.m_NullFlyModePathInterval, "Recalculate every", 1, 200);
					LogSlider(g_Config.m_NullFlyModePathNodes, "Search limit (tiles)", 500, 2000000);
				}
			}
			if(Panel(Right, "Simulation", 5))
			{
				Slider(g_Config.m_NullFlyModeHorizon, "Lookahead", 4, 80);
				Slider(g_Config.m_NullFlyModeSafetyTicks, "Safety ticks", 0, 60);
				Slider(g_Config.m_NullFlyModeHookAngles, "Surface scan resolution", 8, 128);
				Slider(g_Config.m_NullFlyModeSimRadius, "Simulated surroundings", 0, 4000);
				Check(g_Config.m_NullFlyModeProfile, "Report planning time to the console");
			}
		}
		else
		{
			static int s_AvoidAdvanced = 0;
			static int s_SerialAdvanced = 0;
			if(Panel(Left, "Avoid Freeze", 4 + (s_AvoidAdvanced ? 37 : 0)))
			{
				Check(g_Config.m_NullGodModeDummy, "Enable");
				Bind(g_Config.m_NullBindGodModeDummy, "Avoid Freeze", 4);
				Check(g_Config.m_NullGodModeIndicator, "Show the ring while it acts");
				Check(s_AvoidAdvanced, "Advanced settings");
				if(s_AvoidAdvanced)
				{
					Slider(g_Config.m_NullGodModeReact, "Activate when danger is within", 1, 200);
					Slider(g_Config.m_NullGodModeHysteresis, "Return control once safer by", 0, 200);
					Slider(g_Config.m_NullGodModeHorizon, "Watch your input for", 5, 200);
					Check(g_Config.m_NullGodModeLastMoment, "Wait until the last safe tick");
					Slider(g_Config.m_NullGodModeGrace, "Minimum safety margin", 1, 40);
					LogSlider(g_Config.m_NullGodModeFreezeCost, "Penalty per frozen tick", 0, 100000);
					Check(g_Config.m_NullGodModeLetGo, "Hook release");
					Slider(g_Config.m_NullGodModeCutHold, "Hold the release for", 0, 40, true);
					Slider(g_Config.m_NullGodModeCutWindow, "Evaluate a release over", 0, 200, true);
					Slider(g_Config.m_NullGodModeHold, "Hold position", 0, 200);
					Slider(g_Config.m_NullGodModeHoldSlack, "Allowed drift radius", 0, 400);
					Slider(g_Config.m_NullGodModeAnchorSpeed, "Your keys move it at", 0, 4000);
					Slider(g_Config.m_NullGodModeAnchorLeash, "Maximum lead distance", 16, 1000);
					Slider(g_Config.m_NullGodModeReactSpeed, "React earlier at high speed", 0, 400);
					Slider(g_Config.m_NullGodModeReactShock, "React earlier when hit", 0, 400);
					Slider(g_Config.m_NullGodModeReactHooked, "React earlier while hooked", 0, 100);
					Slider(g_Config.m_NullGodModeAntiKnockback, "Resist being dragged", 100, 2000);
					Slider(g_Config.m_NullGodModeVetoTicks, "Refuse a step off the edge within", 0, 20);
					Slider(g_Config.m_NullGodModeVetoFire, "Grenade safety (ticks)", 0, 60);
					Slider(g_Config.m_NullGodModePlanHorizon, "Plan a rescue over", 2, 60);
					Slider(g_Config.m_NullGodModeFollow, "Follow a rescue before re-planning for", 0, 40);
					Slider(g_Config.m_NullGodModeDeviation, "Respect for your input", 0, 5000);
					Slider(g_Config.m_NullGodModeContinuity, "Plan change cost", 0, 2000);
					Slider(g_Config.m_NullGodModeSettle, "End speed cost", 0, 2000);
					Slider(g_Config.m_NullGodModeTravel, "Travel cost", 0, 5000);
					Slider(g_Config.m_NullGodModeCoast, "Coast on after a rescue for", 0, 60);
					Check(g_Config.m_NullGodModeHandBack, "Reward returning control to you");
					Check(g_Config.m_NullGodModeDeep, "Fight harder in crowds");
					Slider(g_Config.m_NullGodModeDeepHorizon, "Simulate a rescue over", 10, 60, true);
					Slider(g_Config.m_NullGodModeDeepChain, "Extra search depth", 0, 12, true);
					LogSlider(g_Config.m_NullGodModeCommitment, "Prefer the smallest action", 0, 20000);
					LogSlider(g_Config.m_NullGodModeHookCost, "Prefer moving over hooking", 0, 20000);
					LogSlider(g_Config.m_NullGodModeTeeHookCost, "Avoid hooking players", 0, 20000);
					Slider(g_Config.m_NullGodModeHookAge, "Hook release cost", 0, 2000);
					LogSlider(g_Config.m_NullGodModeAirJump, "Air jump cost", 0, 20000);
					Slider(g_Config.m_NullGodModeWallCost, "Avoid ending up against a wall", 0, 2000);
					Slider(g_Config.m_NullGodModeChain, "Search deeper when stuck, from", 0, 12);
				}
			}
			if(Panel(Left, "Serial killer", 2 + (g_Config.m_NullSerialKillerDummy ? 8 + (s_SerialAdvanced ? 14 : 0) : 0)))
			{
				Check(g_Config.m_NullSerialKillerDummy, "Enable");
				Bind(g_Config.m_NullBindSerialDummy, "Serial killer", 5);
				if(g_Config.m_NullSerialKillerDummy)
				{
					const char *apPicks[] = {Localize("Nearest"), Localize("War list"), Localize("Attack list"), Localize("Same as main")};
					Choice(g_Config.m_NullSerialPickDummy, "Targets", apPicks, 4, 26);
					Slider(g_Config.m_NullSerialRange, "Chase targets within", 100, 4000);
					Check(g_Config.m_NullSerialHook, "Hold them with the hook");
					Check(g_Config.m_NullSerialHammer, "Hammer at point-blank range");
					Check(g_Config.m_NullSerialGrenade, "Use the grenade in between");
					Check(g_Config.m_NullSerialIgnoreFriends, "Never target a friend");
					Check(g_Config.m_NullSerialDraw, "Highlight the target");
					Check(s_SerialAdvanced, "Advanced settings");
					if(s_SerialAdvanced)
					{
						Check(g_Config.m_NullSerialOwn, "Let the dummy hunt your own tee");
						Check(g_Config.m_NullSerialAdvance, "Move on to the next target");
						Slider(g_Config.m_NullSerialLead, "Lead the target by", 0, 40);
						Slider(g_Config.m_NullSerialGiveUp, "Give up after being stuck for", 0, 500);
						Check(g_Config.m_NullSerialWakeGuard, "Never hammer a frozen player");
						Check(g_Config.m_NullSerialShove, "Push them toward the freeze");
						Slider(g_Config.m_NullSerialHaul, "Prefer dragging over hitting by", 0, 1000);
						Slider(g_Config.m_NullSerialCarry, "Carry a frozen player up to", 0, 3000);
						Slider(g_Config.m_NullSerialSafety, "Value its own footing by", 0, 1000);
						Slider(g_Config.m_NullSerialPress, "Value being right on top of them by", 0, 1000);
						Slider(g_Config.m_NullSerialForesight, "Value their possible retaliation by", 0, 2000);
						Slider(g_Config.m_NullSerialForesightRange, "Count targets within", 0, 2000);
						Check(g_Config.m_NullSerialNavigation, "Route planning");
						Slider(g_Config.m_NullSerialPathInterval, "Recalculate every", 1, 200);
					}
				}
			}
			if(Panel(Left, "Laser auto unfreeze", 2))
			{
				Check(g_Config.m_NullDummyLaserUnfreeze, "Enable");
				Bind(g_Config.m_NullBindDummyLaserUnfreeze, "Laser auto unfreeze", 6);
			}
			if(Panel(Left, "Dummy Fly", g_Config.m_KrxDummyFly ? 3 : 1))
			{
				Check(g_Config.m_KrxDummyFly, "Enable", false, "The dummy becomes your hammer-fly partner");
				if(g_Config.m_KrxDummyFly)
				{
					Check(g_Config.m_KrxDummyFlyHook, "Hook");
					Check(g_Config.m_KrxDummyFlyKinta, "Kinta");
				}
			}

			if(Panel(Right, "Resist dragging", g_Config.m_NullGodModeKnockback ? 5 : 1))
			{
				Check(g_Config.m_NullGodModeKnockback, "Enable");
				if(g_Config.m_NullGodModeKnockback)
				{
					const char *apHold[] = {Localize("Only when idle"), Localize("Also during a fight")};
					Choice(g_Config.m_NullGodModeKnockbackMode, "Mode", apHold, 2, 27);
					Slider(g_Config.m_NullGodModeKnockbackGrip, "Return strength (%)", 0, 2000);
					Slider(g_Config.m_NullGodModeKnockbackHold, "Return time (ticks)", 1, 300);
					Slider(g_Config.m_NullGodModeKnockbackClearance, "Freeze clearance", 0, 300);
				}
			}
			if(Panel(Right, "Hook counter", g_Config.m_NullGodModeHookCounter ? 5 : 2))
			{
				Check(g_Config.m_NullGodModeHookCounter, "Enable");
				Bind(g_Config.m_NullBindHookCounter, "Hook counter", 7);
				if(g_Config.m_NullGodModeHookCounter)
				{
					Slider(g_Config.m_NullGodModeHookCounterGap, "Hook counter offset", 16, 400);
					Slider(g_Config.m_NullGodModeHookCounterPull, "Hook counter strength (%)", 0, 300);
					Slider(g_Config.m_NullGodModeHookCounterArc, "Swing around them (pendulum)", 0, 100);
				}
			}
			struct SWeaponDefense
			{
				const char *m_pTitle;
				const char *m_pAnyone;
				int &m_Enabled;
				int &m_Key;
				int &m_Mode;
				int &m_Ticks;
				int &m_Cost;
				int &m_Ring;
			};
			const SWeaponDefense aDefenses[] = {
				{"Avoid hammers", "Anyone holding a hammer", g_Config.m_NullGodModeHammerDodge, g_Config.m_NullBindHammerDodge,
					g_Config.m_NullGodModeHammerDodgeMode, g_Config.m_NullGodModeHammerLookahead, g_Config.m_NullGodModeHammerCost, g_Config.m_NullGodModeHammerRing},
				{"Avoid rockets", "Anyone holding a rocket", g_Config.m_NullGodModeAvoidRocket, g_Config.m_NullBindAvoidRocket,
					g_Config.m_NullGodModeAvoidRocketMode, g_Config.m_NullGodModeAvoidRocketLookahead, g_Config.m_NullGodModeAvoidRocketCost, g_Config.m_NullGodModeAvoidRocketRing},
			};
			for(int Index = 0; Index < static_cast<int>(std::size(aDefenses)); ++Index)
			{
				const auto &Defense = aDefenses[Index];
				if(!Panel(Right, Defense.m_pTitle, Defense.m_Enabled ? 6 : 2))
					continue;
				Check(Defense.m_Enabled, "Enable");
				Bind(Defense.m_Key, Defense.m_pTitle, 8 + Index);
				if(Defense.m_Enabled)
				{
					const char *apTargets[] = {Localize("Only whoever is hooking you"), Localize(Defense.m_pAnyone)};
					Choice(Defense.m_Mode, "Targets", apTargets, 2, 28 + Index);
					Slider(Defense.m_Ticks, "Detect it from", 0, 60);
					LogSlider(Defense.m_Cost, "Penalty", 0, 20000);
					Check(Defense.m_Ring, "Show the range");
				}
			}
			if(Panel(Right, "Dodging shots", 2 + (g_Config.m_NullGodModeWeapons ? 4 + !!g_Config.m_NullGodModeAutoWeapon : 0)))
			{
				Check(g_Config.m_NullGodModeWeapons, "Enable");
				Bind(g_Config.m_NullBindDodging, "Dodging shots", 10);
				if(g_Config.m_NullGodModeWeapons)
				{
					Slider(g_Config.m_NullGodModeWeaponRadius, "Watch for shots within", 0, 6000);
					Check(g_Config.m_NullGodModeGrenade, "Fire your grenade to save yourself");
					Check(g_Config.m_NullGodModeHammer, "Hammer back at point-blank range");
					Check(g_Config.m_NullGodModeAutoWeapon, "Switch to a better weapon to survive");
					if(g_Config.m_NullGodModeAutoWeapon)
						Check(g_Config.m_NullGodModeRestoreWeapon, "Switch back to your weapon afterwards", true);
				}
			}
		}
		Scroll.End();
		return;
	}

	if(MenuTab == 0)
	{
		const float MainHeight = (g_Config.m_KrxAimbotTargetGlow ? 240.0f : 185.0f) + (g_Config.m_KrxAimbotAdvancedSettings ? 40.0f : 0.0f);
		if(Card(Left, MainHeight, "Main", "https://krxclient.gitbook.io/docs/features/aimbot"))
		{
			Check(g_Config.m_KrxAimbot, "Enable", false, "Enables aimbot globally");
			Check(g_Config.m_KrxAimbotDrawFov, "Draw FOV", false, "Draws field of view for aimbot");
			Check(g_Config.m_KrxAimbotTargetBox, "Target Box", false, "Draws a box around the target");
			Check(g_Config.m_KrxAimbotTargetGlow, "Target Glow", false, "Changes player color creating a glow effect");
			if(g_Config.m_KrxAimbotTargetGlow)
			{
				Color(g_Config.m_KrxAimbotTargetGlowWeaponColor, "Weapon", 6, 0x00ff80);
				Color(g_Config.m_KrxAimbotTargetGlowHookColor, "Hook", 7, 0x00ff80);
			}
			Check(g_Config.m_KrxAimbotAutoShootKey, "Auto Shoot", false, "Toggle auto shoot for weapons");
			Check(g_Config.m_KrxAimbotPerfectSilent, "Perfect Silent", false, "Important tooltip! Only works with AutoHook/Shoot!! Might delay hooking/shooting by 1 tick!! Only works on low bandwidth servers(25tps)!");
			Check(g_Config.m_KrxAimbotAdvancedSettings, "Advanced Settings", false, "Enables changing settings of aimbot for advanced users");
			if(g_Config.m_KrxAimbotAdvancedSettings)
			{
				Slider(g_Config.m_KrxAimbotMinShootLength, "Min Shoot Delay", 1, 10, true, "Minimal amount of ticks for fire button to be held for");
				Slider(g_Config.m_KrxAimbotMaxShootLength, "Max Shoot Delay", 1, 10, true, "Maximal amount of ticks for fire button to be held for");
			}
		}
		if(Card(Left, 110.0f, "Hotkeys"))
		{
			Key(13, "Aimbot", "toggle krx_aimbot 1 0");
			Key(11, "Aimbot Auto Hook", "+toggle krx_aimbot_autohook_key 1 0");
			Key(12, "Aimbot Auto Shoot", "+toggle krx_aimbot_autoshoot_key 1 0");
		}
		struct CWeaponSettings
		{
			const char *m_pName;
			const char *m_pEnableTip, *m_pFovTip, *m_pSilentTip, *m_pFriendsTip;
			int *m_pEnable, *m_pFov, *m_pPriority, *m_pSilent, *m_pIgnoreFriends;
		};
		const CWeaponSettings aWeapons[] = {
			{"Hook", "Enables aimbot for hook", "Field of View for hook", "Enables silent aim for hook", "Ignores tees in friend list for hook",
				&g_Config.m_KrxAimbotWeaponHook, &g_Config.m_KrxAimbotFovHook, &g_Config.m_KrxAimbotTargetPriorityHook, &g_Config.m_KrxAimbotSilentHook, &g_Config.m_KrxAimbotIgnoreFriendsHook},
			{"Hammer", "Enables aimbot for hammer", "Field of View for hammer", "Enables silent aim for hammer", "Ignores tees in friend list for hammer",
				&g_Config.m_KrxAimbotWeaponHammer, &g_Config.m_KrxAimbotFovHammer, &g_Config.m_KrxAimbotTargetPriorityHammer, &g_Config.m_KrxAimbotSilentHammer, &g_Config.m_KrxAimbotIgnoreFriendsHammer},
			{"Pistol", "Enables aimbot for gun", "Field of View for gun", "Enables silent aim for gun", "Ignores tees in friend list for gun",
				&g_Config.m_KrxAimbotWeaponGun, &g_Config.m_KrxAimbotFovGun, &g_Config.m_KrxAimbotTargetPriorityGun, &g_Config.m_KrxAimbotSilentGun, &g_Config.m_KrxAimbotIgnoreFriendsGun},
			{"Shotgun", "Enables aimbot for shotgun", "Field of View for shotgun", "Enables silent aim for shotgun", "Ignores tees in friend list for shotgun",
				&g_Config.m_KrxAimbotWeaponShotgun, &g_Config.m_KrxAimbotFovShotgun, &g_Config.m_KrxAimbotTargetPriorityShotgun, &g_Config.m_KrxAimbotSilentShotgun, &g_Config.m_KrxAimbotIgnoreFriendsShotgun},
			{"Grenade", "Enables aimbot for grenade", "Field of View for grenade", "Enables silent aim for grenade", "Ignores tees in friend list for grenade",
				&g_Config.m_KrxAimbotWeaponGrenade, &g_Config.m_KrxAimbotFovGrenade, &g_Config.m_KrxAimbotTargetPriorityGrenade, &g_Config.m_KrxAimbotSilentGrenade, &g_Config.m_KrxAimbotIgnoreFriendsGrenade},
			{"Laser", "Enables aimbot for laser", "Field of View for laser", "Enables silent aim for laser", "Ignores tees in friend list for laser",
				&g_Config.m_KrxAimbotWeaponLaser, &g_Config.m_KrxAimbotFovLaser, &g_Config.m_KrxAimbotTargetPriorityLaser, &g_Config.m_KrxAimbotSilentLaser, &g_Config.m_KrxAimbotIgnoreFriendsLaser},
		};
		for(int Index = 0; Index < 6; ++Index)
		{
			const auto &Weapon = aWeapons[Index];
			if(Card(Right, *Weapon.m_pEnable ? (Index == 0 || Index == 4 ? 165.0f : 145.0f) : 65.0f, Weapon.m_pName))
			{
				Check(*Weapon.m_pEnable, "Enable", false, Weapon.m_pEnableTip);
				if(*Weapon.m_pEnable)
				{
					Slider(*Weapon.m_pFov, "FOV", 1, 315, false, Weapon.m_pFovTip);
					Check(*Weapon.m_pPriority, *Weapon.m_pPriority ? "Target Priority: Closest to Player" : "Target Priority: Closest to Crosshair", false, "Changes priority of distance check");
					Check(*Weapon.m_pSilent, "Silent", false, Weapon.m_pSilentTip);
					Check(*Weapon.m_pIgnoreFriends, "Ignore Friends", false, Weapon.m_pFriendsTip);
					if(Index == 0)
						Slider(g_Config.m_KrxAimbotAccuracy, "Accuracy", 1, 200, false, "Accuracy for edge aimbot hook");
					if(Index == 4)
						Check(g_Config.m_KrxAimbotGrenadeMovePrediction, "Grenade move pred", false, "Special movement prediction for grenade aimbot");
				}
			}
		}
	}
	else if(MenuTab == 1)
	{
		const bool ShowPause = g_Config.m_NrxBoostPause != 0;
		if(Nrx && Card(Right, ShowPause ? 315.0f : 215.0f, "Auto weapon boost"))
		{
			const char *apModes[] = {Localize("Off"), Localize("Always")};
			int Mode = g_Config.m_NullGrenadeBoost != 0;
			Choice(Mode, "Mode", apModes, 2, 34);
			if(Mode != (g_Config.m_NullGrenadeBoost != 0))
				g_Config.m_NullGrenadeBoost = Mode ? 2 : 0;
			Body.HSplitTop(2.0f, nullptr, &Body);
			Bind(g_Config.m_NullBindGrenadeBoost, "Key", 11, 80.0f);
			Body.HSplitTop(4.0f, nullptr, &Body);
			Body.HSplitTop(20.0f, &Row, &Body);
			RenderBoostWeapons(Row, g_Config.m_NrxBoostShotgun);
			Body.HSplitTop(6.0f, nullptr, &Body);

			Body.HSplitTop(20.0f, &Row, &Body);
			RenderBoostSlider(Row, g_Config.m_NrxBoostSpeed, false);
			Body.HSplitTop(20.0f, &Row, &Body);
			RenderBoostSlider(Row, g_Config.m_NrxBoostLead, true);
			Body.HSplitTop(6.0f, nullptr, &Body);
			Check(g_Config.m_NrxBoostPause, "Disable in combat/crowds");
			if(ShowPause)
			{
				FlatSlider(g_Config.m_NrxBoostCrowd, "Crowd size", 0, 10, "Nearby tees needed for the crowd check. 0 disables it.");
				FlatSlider(g_Config.m_NrxBoostRadius, "Radius (tiles)", 1, 12, "Count nearby tees within this distance.");
				FlatSlider(g_Config.m_NrxBoostCrowdMs, "After crowd (ms)", 0, 5000, "Wait after leaving a group. 1000 ms = 1 second.");
				FlatSlider(g_Config.m_NrxBoostHookMs, "After hook (ms)", 0, 5000, "Starts when another tee lets go. While held, boosts stay paused.");
				FlatSlider(g_Config.m_NrxBoostHammerMs, "After hit (ms)", 0, 5000, "Wait after a hammer hit, not a swing. 0 disables the wait.");
			}
			Body.HSplitTop(2.0f, nullptr, &Body);
			Body.HSplitTop(20.0f, &Row, &Body);
			static CButtonContainer s_ResetBoost;
			if(DoButton_Menu(&s_ResetBoost, Localize("Reset this section"), 0, &Row))
			{
				g_Config.m_NrxBoostSpeed = 10;
				g_Config.m_NrxBoostShotgun = 1;
				g_Config.m_NrxBoostLead = 5;
				g_Config.m_NrxBoostPause = 1;
				g_Config.m_NrxBoostCrowd = 3;
				g_Config.m_NrxBoostRadius = 5;
				g_Config.m_NrxBoostCrowdMs = g_Config.m_NrxBoostHammerMs = 2000;
				g_Config.m_NrxBoostHookMs = 1000;
			}
		}
		const float PvpHeight = Nrx ? 40.0f + 20.0f * g_Config.m_NullHookFlicker + 40.0f * g_Config.m_NullJuke : 0.0f;
		if(Card(Left, 205.0f + PvpHeight + 20.0f * g_Config.m_KrxQuickStop, "Bots", "https://krxclient.gitbook.io/docs/features/misc"))
		{
			Check(g_Config.m_KrxMoonwalk, "Moonwalk");
			Check(g_Config.m_KrxAutoFire, "Auto Fire");
			Check(g_Config.m_KrxAutoRehook, "Auto Rehook");
			if(Nrx)
			{
				Check(g_Config.m_NullHookFlicker, "Hook Flicker");
				if(g_Config.m_NullHookFlicker)
				{
					const char *apDelays[] = {Localize("Slow"), Localize("Medium"), Localize("Fast")};
					Choice(g_Config.m_NullHookFlickerDelay, "Delay", apDelays, 3, 38, true);
				}
				Check(g_Config.m_NullJuke, "Juke");
				if(g_Config.m_NullJuke)
				{
					if(OpenKrx::KrxAvoidAgentsActive() && g_Config.m_AvoidFreeze && g_Config.m_AvoidAgentType == 2 &&
						g_Config.m_NullGodModeHookCounter && GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_SERIAL))
					{
						Body.HSplitTop(20.0f, &Row, &Body);
						Ui()->DoLabel(&Row, Localize("Trigger: only after a hook lets go"), 13.0f, TEXTALIGN_ML);
					}
					else
					{
						const char *apModes[] = {Localize("After release"), Localize("While hooked"), Localize("Both")};
						Choice(g_Config.m_NullJukeMode, "Mode", apModes, 3, 39, true);
					}
					Slider(g_Config.m_NullJukeTicks, "Juke duration (ticks)", 2, 100, true);
				}
			}
			Check(g_Config.m_KrxAutoJumpSave, "Auto jump save", false, "Automatically jumps when it can save you");
			if(OpenKrx::NullProfileActive())
			{
				Body.HSplitTop(20.0f, &Row, &Body);
				TextRender()->TextColor(ColorRGBA(0.55f, 0.55f, 0.55f, 1));
				Ui()->DoLabel(&Row, Localize("Auto grenade save: part of Null Avoid"), 13.0f, TEXTALIGN_ML);
				TextRender()->TextColor(TextRender()->DefaultTextColor());
				Ui()->DoToolTip(&g_Config.m_KrxGrenadeSaver, &Row, Localize("NullClient uses its own weapon rescue inside Avoid. Configure Grenade in the NullClient profile."), 340.0f);
			}
			else
				Check(g_Config.m_KrxGrenadeSaver, "Auto grenade save", false, "Automatically shoots a grenade to try and save you");
			Check(g_Config.m_KrxQuickStop, "Quick Stop");
			if(g_Config.m_KrxQuickStop)
				Check(g_Config.m_KrxQuickStopGrounded, "Ground Only", true);
			Check(g_Config.m_KrxJetRide, "Jet Ride", false, "Works like hook ride bot but with jetpack");
			Check(g_Config.m_KrxAutoAled, "Auto Aled", false, "Auto hammers when an aled is possible");
		}
		static int s_AdvancedOptions = 0;
		if(Card(Left, 105.0f + 20.0f * g_Config.m_KrxSpoofVersion + 40.0f * s_AdvancedOptions, "Protections"))
		{
			Check(g_Config.m_KrxRandomTimeoutSeed, "Random Timeout Seed");
			Check(g_Config.m_KrxSpoofVersion, "Version Spoofer");
			if(g_Config.m_KrxSpoofVersion)
				LogSlider(g_Config.m_KrxSpoofVersionNr, "Version", 10000, 20000, true);
			Check(s_AdvancedOptions, "Advanced options", false, "Only enable when you know what you are doing");
			if(s_AdvancedOptions)
			{
				Check(g_Config.m_KrxSendChecksum, "Send checksum", true);
				Check(g_Config.m_KrxChecksumLog, "Checksum log", true);
			}
		}
		if(Card(Left, g_Config.m_KrxModDetector ? 105.0f : 65.0f, "Mod Detector"))
		{
			Check(g_Config.m_KrxModDetector, "Enable");
			if(g_Config.m_KrxModDetector)
			{
				Pair(g_Config.m_KrxModDetectorNames, "Detect Names", g_Config.m_KrxModDetectorWarn, "Detect Suspicious", nullptr,
					"Warns you in F1 console and in HUD, if a suspicous player is detected");
				Pair(g_Config.m_KrxModDetectorLeave, "Leave on Mod", g_Config.m_KrxModDetectorWarnLeave, "Leave on Suspicious",
					"Will leave when a mod is detected",
					"Will leave when a suspicious player is detected(Suggestion: keep this off unless you want to be very stealthy)");
			}
		}
		if(Card(Left, g_Config.m_KrxAutoEdgeAdvancedSettings ? 245 : 145, "Auto Edge"))
		{
			Check(g_Config.m_KrxAutoEdge, "Enable");
			Pair(g_Config.m_KrxAutoEdgeDetectFreeze, "Detect Freeze", g_Config.m_KrxAutoEdgeDetectDeath, "Detect Death");
			Check(g_Config.m_KrxAutoEdgeDetectTele, "Detect Teleporters");
			Pair(g_Config.m_KrxAutoEdgeShowFoundEdges, "Show Found Edges", g_Config.m_KrxAutoEdgeShowLockedEdge, "Show Locked Edge");
			Check(g_Config.m_KrxAutoEdgeAdvancedSettings, "Advanced settings");
			if(g_Config.m_KrxAutoEdgeAdvancedSettings)
			{
				Slider(g_Config.m_KrxAutoEdgeDetectionRange, "Detection Range", 100, 800, false, nullptr, false, 0);
				LogSlider(g_Config.m_KrxAutoEdgePopulationSize, "Population Size", 128, 8192, false, nullptr, 0);
				Slider(g_Config.m_KrxAutoEdgeExplorationDepth, "Exploration Depth", 1, 50, false, nullptr, false, 0);
				Slider(g_Config.m_KrxAutoEdgeTopKCandidates, "Top-K Candidates", 1, 100, false, nullptr, false, 0);
				Slider(g_Config.m_KrxAutoEdgeSequenceLength, "Sequence Length", 1, 20, false, nullptr, false, 0);
			}
		}
		if(Card(Left, 65.0f + 20.0f * g_Config.m_KrxAutoShotgun + (g_Config.m_KrxAutoShotgun && g_Config.m_KrxAutoShotgunAdvanced ? 120.0f : 0.0f), "Auto Shotgun"))
		{
			Check(g_Config.m_KrxAutoShotgun, "Enable", false, "Shoots shotgun to hit u");
			if(g_Config.m_KrxAutoShotgun)
			{
				Check(g_Config.m_KrxAutoShotgunAdvanced, "Advanced settings");
				if(g_Config.m_KrxAutoShotgunAdvanced)
				{
					Check(g_Config.m_KrxAutoShotgunMostBounces, g_Config.m_KrxAutoShotgunMostBounces ? "Bounces: Most" : "Bounces: Least", false, "Chooses a direction with least/most bounces(most bounces is useful in TAS: longer bounce results -> faster reload time");
					Check(g_Config.m_KrxAutoShotgunHighestVel, g_Config.m_KrxAutoShotgunHighestVel ? "Speed: Most" : "Speed: Least", false, "Chooses a direction with least/most speed");
					Check(g_Config.m_KrxAutoShotgunSilent, "Silent");
					LogSlider(g_Config.m_KrxAutoShotgunPoints, "Points", 1, 100, false, "How many points are considered when checking for unfreeze");
					LogSlider(g_Config.m_KrxAutoShotgunTicks, "Ticks", 1, 100, false, "How many ticks of the laser are used when finding an unfreeze direction");
					LogSlider(g_Config.m_KrxAutoShotgunFov, "FOV", 1, 315);
				}
			}
		}
		if(Card(Left, 65.0f + 40.0f * g_Config.m_KrxUnfreezeBot + (g_Config.m_KrxUnfreezeBot && g_Config.m_KrxUnfreezeBotAdvanced ? 120.0f : 0.0f), "Auto Unfreeze"))
		{
			Check(g_Config.m_KrxUnfreezeBot, "Enable", false, "Shoots rifle to auto unfreeze you");
			if(g_Config.m_KrxUnfreezeBot)
			{
				Check(g_Config.m_KrxUnfreezeBotEsp, "ESP");
				Check(g_Config.m_KrxUnfreezeBotAdvanced, "Advanced settings");
				if(g_Config.m_KrxUnfreezeBotAdvanced)
				{
					Check(g_Config.m_KrxUnfreezeBotMostBounces, g_Config.m_KrxUnfreezeBotMostBounces ? "Bounces: Most" : "Bounces: Least", false, "Chooses a direction with least/most bounces(most bounces is useful in TAS: longer bounce results -> faster reload time");
					Check(g_Config.m_KrxUnfreezeBotSilent, "Silent");
					LogSlider(g_Config.m_KrxUnfreezeBotPoints, "Points", 1, 100, false, "How many points are considered when checking for unfreeze");
					LogSlider(g_Config.m_KrxUnfreezeBotCurDirTicks, "Current dir ticks", 1, 100, false, "How many ticks of the laser are used when checking current direction");
					LogSlider(g_Config.m_KrxUnfreezeBotTicks, "Ticks", 1, 100, false, "How many ticks of the laser are used when finding an unfreeze direction");
					LogSlider(g_Config.m_KrxUnfreezeBotFov, "FOV", 1, 315);
				}
			}
		}
		if(Card(Left, g_Config.m_KrxFakeAim ? (g_Config.m_KrxFakeAimMode == 2 ? 145.0f : 125.0f) : 65.0f, "Fake aim"))
		{
			Check(g_Config.m_KrxFakeAim, "Enable", false, "If avoid can change aim for \"min ticks\" then it uses this aim");
			if(g_Config.m_KrxFakeAim)
			{
				Check(g_Config.m_KrxFakeAimSendAlways, "Send always", false, "If enabled, the aim direction will be sent every tick to the server(looks smoother for others)");
				Check(g_Config.m_KrxFakeAimVisible, "Visible", false, "Will show the fake aim on your screen");
				const char *apModes[] = {"Mouse pos", "Robot aim", "Spinbot", "Random", "Fake angles", "Aimbot troll aim"};
				int &Mode = g_Config.m_KrxFakeAimMode;
				Body.HSplitTop(20.0f, &Row, &Body);
				CUIRect Label, Bar;
				Row.VSplitMid(&Label, &Bar, std::min(10.0f, Row.w * 0.05f));
				char aLabel[256];
				str_format(aLabel, sizeof(aLabel), "%s: %s", Localize("Mode"), apModes[std::clamp(Mode, 0, 5)]);
				Ui()->DoLabel(&Label, aLabel, 13.0f, TEXTALIGN_ML);
				const auto &Scale = CUi::ms_LogarithmicScrollbarScale;
				const float Current = Scale.ToRelative(std::clamp(Mode, 0, 5), 0, 5);
				const float Position = Ui()->DoScrollbarH(&Mode, &Bar, Current);
				if(Position != Current)
					Mode = Scale.ToAbsolute(Position, 0, 5);
				Ui()->DoToolTip(&Mode, &Row, Localize("Arbitrary aim mode(MOUSE POS mode is very useful for avoid, because it makes your aim more legit)"), 340.0f);
				if(Mode == 2)
				{
					int &Speed = g_Config.m_KrxFakeAimSpeed;
					Body.HSplitTop(20.0f, &Row, &Body);
					Row.VSplitMid(&Label, &Bar);
					str_format(aLabel, sizeof(aLabel), Localize("Speed: %d"), Speed);
					Ui()->DoLabel(&Label, aLabel, 13.0f, TEXTALIGN_ML);
					const float CurrentSpeed = (Speed + 50) / 100.0f;
					const float SpeedPosition = Ui()->DoScrollbarH(&Speed, &Bar, CurrentSpeed);
					if(SpeedPosition != CurrentSpeed)
						Speed = -50 - (int)(SpeedPosition * -100.0f);
				}
			}
		}
		if(Card(Left, 105.0f, "Prediction Benchmark"))
		{
			static CButtonContainer s_PredictionBenchmark;
			Body.HSplitTop(20, &Row, &Body);
			if(DoButton_Menu(&s_PredictionBenchmark, Localize(GameClient()->m_KrxMiscPreTas.PredictionBenchmarkRunning() ? "Stop benchmark" : "Start benchmark"), 0, &Row))
				g_Config.m_KrxPredBenchmark ^= 1;
			Ui()->DoToolTip(&s_PredictionBenchmark, &Row, Localize("Testing prediction speed(related to fentbot, aimbot, ... all bots). Tests by simulating as much as possible within 1 second. Computes single/multi threaded"), 340.0f);
			LogSlider(g_Config.m_KrxPredBenchmarkRuns, "Runs", 1, 20, false, "How many test runs are completed in total. Higher = Higher accuracy in results");
			LogSlider(g_Config.m_KrxPredBenchmarkThreads, "Threads", 1, 512, false, "How many threads to use for benchmarking. Could be automatic, but useful for testing for example 16 threads new cpu vs 24 threads old cpu.");
		}
		const int NameField = g_Config.m_KrxChangeNameOnFinish && !g_Config.m_KrxChangeNameOnFinishRandom;
		if(Card(Right, 165.0f + 20.0f * (g_Config.m_KrxChangeNameOnFinish + NameField + g_Config.m_KrxAutoTeam + g_Config.m_KrxAntiAfk + g_Config.m_ClFastInput), "Other"))
		{
			Check(g_Config.m_KrxChangeNameOnFinish, "Change name on finish", false, "Changes name on finish");
			if(g_Config.m_KrxChangeNameOnFinish)
			{
				if(!g_Config.m_KrxChangeNameOnFinishRandom)
					Text(g_Config.m_KrxChangeNameOnFinishName, sizeof(g_Config.m_KrxChangeNameOnFinishName), "", 0, "ILoveKRX!");
				Check(g_Config.m_KrxChangeNameOnFinishRandom, "Random name", true, "Creates a random name on finish");
			}
			Check(g_Config.m_KrxAutoTeam, "Auto team", false, "Automatically joins a team and locks it");
			if(g_Config.m_KrxAutoTeam)
				FlatSlider(g_Config.m_KrxAutoTeamPreferred, "Team", 0, 63, "Preferred team number (0 for random)");
			Check(g_Config.m_KrxAntiAfk, "Anti afk", false, "Makes you not be afk on a server by changing mouse pos");
			if(g_Config.m_KrxAntiAfk)
				LogSlider(g_Config.m_KrxAntiAfkSeconds, "Seconds", 1, 300, true, "Duration in seconds for getting afk on a server");
			Check(g_Config.m_KrxKillOnFreeze, "Kill on freeze", false, "Automatically kills when you get frozen");
			Check(g_Config.m_ClFastInput, "Fast input", false, "1 tick faster visual input delay");
			if(g_Config.m_ClFastInput)
				Check(g_Config.m_ClFastInputOthers, "Fast input others", true, "Makes dragging other tees easier(increases other tees visual latency");
			Check(g_Config.m_KrxHideBubble, "Hide Chat Bubble", false, "Keep the previous player state while chatting");
		}
		if(Card(Right, g_Config.m_KrxChatRepeater ? 165.0f : 145.0f, "Troll"))
		{
			Check(g_Config.m_KrxEmoteSpam, "Emote Spam");
			Check(g_Config.m_KrxKillsay, "Killsay/Deathsay");
			Check(g_Config.m_KrxFancyChatFont, "Fancy Chat Font");
			Check(g_Config.m_KrxMassMentionSpam, "Mass Mention Spam");
			Check(g_Config.m_KrxChatRepeater, "Chat Repeater");
			if(g_Config.m_KrxChatRepeater)
				FlatSlider(g_Config.m_KrxChatRepeaterLength, "Min Message Length", 1, 20);
		}
		if(Card(Right, g_Config.m_KrxIdStealer ? 205.0f : 65.0f, "ID Stealer"))
		{
			Check(g_Config.m_KrxIdStealer, "Enable");
			if(g_Config.m_KrxIdStealer)
			{
				Check(g_Config.m_KrxIdStealerClosest, g_Config.m_KrxIdStealerClosest ? "Target Mode: Closest Player" : "Target Mode: Random Player");
				Check(g_Config.m_KrxIdStealerName, "Steal Name");
				Check(g_Config.m_KrxIdStealerClan, "Steal Clan");
				Check(g_Config.m_KrxIdStealerSkin, "Steal Skin");
				Check(g_Config.m_KrxIdStealerFlag, "Steal Flag");
				Check(g_Config.m_KrxIdStealerEmote, "Steal Eye Emote");
				FlatSlider(g_Config.m_KrxIdStealerSpeed, "Stealer Speed", 5, 60);
			}
		}
		if(Card(Right, g_Config.m_KrxGhostMove ? 145.0f : 65.0f, "Ghost Move"))
		{
			Check(g_Config.m_KrxGhostMove, "Enable", false, "Makes it so others don't see your arrows for direction, jump, ...");
			if(g_Config.m_KrxGhostMove)
			{
				Check(g_Config.m_KrxGhostMoveDirection, "Direction", false, "Makes it so others don't see your arrows for direction");
				Check(g_Config.m_KrxGhostMoveJump, "Jump", false, "Makes it so others don't see your arrows for jump");
				Check(g_Config.m_KrxGhostMoveHook, "Hook", false, "Makes it so others don't see your hook");
				Check(g_Config.m_KrxGhostMoveHookClosest, "Hook closest", false, "Makes it so you hook the closest tee, others don't see you changing aim at all and the hook is invisible to them");
			}
		}
		if(!Nrx && Card(Right, g_Config.m_KrxDummyFly ? 105.0f : 65.0f, "Dummy Fly"))
		{
			Check(g_Config.m_KrxDummyFly, "Enable", false, "The dummy becomes ur ultimate hammer fly duo");
			if(g_Config.m_KrxDummyFly)
			{
				Check(g_Config.m_KrxDummyFlyHook, "Hook", false, "The dummy will hook you when you are beneath it");
				Check(g_Config.m_KrxDummyFlyKinta, "Kinta", false, "The dummy will copy ur direction moves if ur in a kinta setup(solid tiles above main tee)");
			}
		}
		if(Card(Right, g_Config.m_KrxAutoVote ? 85.0f : 65.0f, "Auto Vote"))
		{
			Check(g_Config.m_KrxAutoVote, "Enable");
			if(g_Config.m_KrxAutoVote)
				Check(g_Config.m_KrxAutoVoteF4, g_Config.m_KrxAutoVoteF4 ? "Mode: F4" : "Mode: F3");
		}
		if(Card(Right, g_Config.m_KrxAutoVoteKickMode == 1 ? 150.0f : 125.0f, "Auto Vote Kick"))
		{
			Check(g_Config.m_KrxAutoVoteKick, "Enable");
			Check(g_Config.m_KrxAutoVoteKickMode, g_Config.m_KrxAutoVoteKickMode ? "Mode: Specific Target" : "Mode: Random Target");
			if(g_Config.m_KrxAutoVoteKickMode == 1)
			{
				const int Target = g_Config.m_KrxAutoVoteKickTarget;
				char aTarget[128];
				if(GameClient()->m_Snap.m_pLocalInfo && Target >= 0 && Target < MAX_CLIENTS && GameClient()->m_aClients[Target].m_Active)
					str_format(aTarget, sizeof(aTarget), "%s: %s", Localize("Target Player"), GameClient()->m_aClients[Target].m_aName);
				else
					str_format(aTarget, sizeof(aTarget), "%s: %d", Localize("Target Player ID"), Target);
				Body.HSplitTop(20.0f, &Row, &Body);
				CUIRect Label;
				Row.VSplitMid(&Label, &Row);
				Ui()->DoLabel(&Label, aTarget, 13.0f, TEXTALIGN_ML);
				constexpr int MaxTarget = MAX_CLIENTS - 1;
				// An invalid legacy target must not silently become a valid vote.
				const float Current = std::clamp(Target, 0, MaxTarget) / (float)MaxTarget;
				const float Position = Ui()->DoScrollbarH(&g_Config.m_KrxAutoVoteKickTarget, &Row, Current);
				if(Position != Current || (Target > MaxTarget && Ui()->CheckActiveItem(&g_Config.m_KrxAutoVoteKickTarget)))
					g_Config.m_KrxAutoVoteKickTarget = round_to_int(Position * MaxTarget);
			}
			Body.HSplitTop(20.0f, &Row, &Body);
			Ui()->DoLabel(&Row, Localize("Kick Reason:"), 13.0f, TEXTALIGN_ML);
			Text(g_Config.m_KrxAutoVoteKickReason, sizeof(g_Config.m_KrxAutoVoteKickReason), "", 1, "Enter reason here...");
		}
	}
	else if(MenuTab == 2)
	{
		if(Card(Left, g_Config.m_KrxFeaturesHud ? 260.0f : 105.0f, "HUD", "https://krxclient.gitbook.io/docs/features/visuals-hud"))
		{
			Check(g_Config.m_KrxFeaturesHud, "Features HUD", false, "Hides the HUD with features (Aimbot, Avoid, ...)");
			if(g_Config.m_KrxFeaturesHud)
			{
				Check(g_Config.m_KrxFeaturesHudSegmented, "Segmented", false, "Text is rendered char by char allowing smoother gradient color");
				Slider(g_Config.m_KrxFeaturesHudOpacity, "Opacity", 1, 100, false, "How transparent the features hud bg is");
				Slider(g_Config.m_KrxFeaturesHudFontSize, "Font size", 1, 10, false, "Size of feature names");
				Slider(g_Config.m_KrxFeaturesHudGradientSpeed, "Speed", 1, 100, false, "How fast the gradient color will progress");
				Color(g_Config.m_KrxFeaturesHudGradientStartColor, "Start", 8, 0x55ff80);
				Color(g_Config.m_KrxFeaturesHudGradientEndColor, "End", 9, 0x55ff42);
				Check(g_Config.m_KrxFeaturesHudGradientRainbow, "Rainbow", false, "Enables rainbow color for the features HUD");
			}
			Check(g_Config.m_KrxNotifications, "Notifications", false, "Shows notifications in top right corner from bots");
			Check(g_Config.m_KrxTasHud, "TAS HUD", false, "Hides the TAS HUD");
		}
		if(Card(Left, g_Config.m_KrxWatermark ? 180.0f : 65.0f, "Watermark"))
		{
			Check(g_Config.m_KrxWatermark, "Enable", false, "Shows a KRX watermark");
			if(g_Config.m_KrxWatermark)
			{
				Check(g_Config.m_KrxWatermarkSegmented, "Segmented", false, "Text is rendered char by char allowing smoother gradient color");
				Slider(g_Config.m_KrxWatermarkGradientSpeed, "Speed", 1, 100, false, "How fast the gradient color will progress");
				Color(g_Config.m_KrxWatermarkGradientStartColor, "Start", 10, 0x55ff80);
				Color(g_Config.m_KrxWatermarkGradientEndColor, "End", 11, 0x55ff42);
				Check(g_Config.m_KrxWatermarkGradientRainbow, "Rainbow", false, "Enables rainbow color for the watermark");
			}
		}
		if(Card(Left, g_Config.m_KrxNowPlayingHud ? 180 : 65, "Now Playing HUD"))
		{
			Check(g_Config.m_KrxNowPlayingHud, "Enable", false, "Shows a now playing hud showing currently playing song");
			if(g_Config.m_KrxNowPlayingHud)
			{
				Check(g_Config.m_KrxNowPlayingSegmented, "Segmented", false, "Text is rendered char by char allowing smoother gradient color");
				Slider(g_Config.m_KrxNowPlayingGradientSpeed, "Speed", 1, 100, false, "How fast the gradient color will progress");
				Color(g_Config.m_KrxNowPlayingGradientStartColor, "Start", 26, 0x55ff80);
				Color(g_Config.m_KrxNowPlayingGradientEndColor, "End", 27, 0x55ff42);
				Check(g_Config.m_KrxNowPlayingGradientRainbow, "Rainbow", false, "Enables rainbow color for the now playing hud");
			}
		}
		if(Card(Left, g_Config.m_KrxCustomTheme ? 140.0f : 65.0f, "Custom Menu"))
		{
			Check(g_Config.m_KrxCustomTheme, "Enable");
			if(g_Config.m_KrxCustomTheme)
			{
				Color(g_Config.m_KrxCustomAccentColor, "Accent", 0, 0x9bffdc);
				Color(g_Config.m_KrxCustomBgColor, "Background", 1, 0xb3ff18);
				Check(g_Config.m_KrxRainbowMenu, "Rainbow");
			}
		}
		if(Card(Left, g_Config.m_ClOutline ? 415.0f : 65.0f, "Tile Outlines"))
		{
			Check(g_Config.m_ClOutline, "Enable");
			if(g_Config.m_ClOutline)
			{
				Check(g_Config.m_ClOutlineInEntities, "Only in entities");
				Check(g_Config.m_ClOutlineFreeze, "Freeze");
				Check(g_Config.m_ClOutlineSolid, "Walls");
				Check(g_Config.m_ClOutlineTele, "Teleports");
				Check(g_Config.m_ClOutlineUnfreeze, "Unfreeze");
				Check(g_Config.m_ClOutlineKill, "Death");
				Slider(g_Config.m_ClOutlineWidth, "Outline width", 1, 16);
				Slider(g_Config.m_ClOutlineAlpha, "Outline alpha", 1, 100);
				Slider(g_Config.m_ClOutlineAlphaSolid, "Outline alpha(walls)", 1, 100);
				Color(g_Config.m_ClOutlineColorFreeze, "Freeze outline color", 13, 0);
				Color(g_Config.m_ClOutlineColorSolid, "Walls outline color", 17, 0);
				Color(g_Config.m_ClOutlineColorTele, "Teleports outline color", 16, 0);
				Color(g_Config.m_ClOutlineColorUnfreeze, "Unfreeze outline color", 15, 0);
				Color(g_Config.m_ClOutlineColorKill, "Death outline color", 14, 0);
			}
		}
		if(Card(Left, g_Config.m_ClFrozenTeesHud ? 165.0f : 65.0f, "Frozen Tee HUD"))
		{
			Check(g_Config.m_ClFrozenTeesHud, "Show Frozen HUD");
			if(g_Config.m_ClFrozenTeesHud)
			{
				Check(g_Config.m_ClFrozenTeesHudSkins, "Use Skins Instead of Ninja Tees");
				Check(g_Config.m_ClFrozenTeesOnlyInteam, "Only Show After Joining a Team");
				FlatSlider(g_Config.m_ClFrozenTeesMaxRows, "Max Rows", 1, 6);
				FlatSlider(g_Config.m_ClFrozenTeesSize, "Tee Size", 8, 20);
				Body.HSplitTop(20.0f, &Row, &Body);
				CUIRect CountFrozen;
				Row.VSplitMid(&Row, &CountFrozen);
				if(DoButton_CheckBox(&g_Config.m_ClFrozenTeesText, Localize("Tees Right Alive Text"), g_Config.m_ClFrozenTeesText > 0, &Row))
					g_Config.m_ClFrozenTeesText = g_Config.m_ClFrozenTeesText < 1;
				static CButtonContainer s_CountFrozen;
				if(g_Config.m_ClFrozenTeesText && DoButton_CheckBox(&s_CountFrozen, Localize("Count Frozen Tees"), g_Config.m_ClFrozenTeesText == 2, &CountFrozen))
					g_Config.m_ClFrozenTeesText = (g_Config.m_ClFrozenTeesText != 2) + 1;
			}
		}
		const float WarHeight = !g_Config.m_TcWarListIndicator ? 20.0f : g_Config.m_TcWarListIndicatorAll ? 60.0f : 100.0f;
		if(Card(Left, g_Config.m_ClPlayerIndicator ? 225.0f + WarHeight + (g_Config.m_ClIndicatorVariableDistance ? 40.0f : 0.0f) : 65.0f, "Player Indicator"))
		{
			Check(g_Config.m_ClPlayerIndicator, "Enable");
			if(g_Config.m_ClPlayerIndicator)
			{
				Check(g_Config.m_TcWarListIndicator, "Use warlist groups for indicator");
				if(g_Config.m_TcWarListIndicator)
				{
					Check(g_Config.m_TcWarListIndicatorColors, "Use warlist colors");
					Check(g_Config.m_TcWarListIndicatorAll, "Show all warlist groups");
					if(!g_Config.m_TcWarListIndicatorAll)
					{
						Check(g_Config.m_TcWarListIndicatorEnemy, GameClient()->m_WarList.m_WarTypes[CWarList::ENEMY]->m_aWarName);
						Check(g_Config.m_TcWarListIndicatorTeam, GameClient()->m_WarList.m_WarTypes[CWarList::TEAM]->m_aWarName);
					}
				}
				Check(g_Config.m_ClIndicatorHideVisibleTees, "Hide visible tees");
				Check(g_Config.m_ClPlayerIndicatorFreeze, "Only show frozen tees");
				Check(g_Config.m_ClIndicatorInteam, "Only show in team");
				Check(g_Config.m_ClIndicatorTees, "Render tees instead of circles");
				LogSlider(g_Config.m_ClIndicatorRadius, "Indicator size", 1, 16);
				LogSlider(g_Config.m_ClIndicatorOpacity, "Indicator opacity", 0, 100);
				Check(g_Config.m_ClIndicatorVariableDistance, "Change indicator offset based on distance to other tees");
				if(g_Config.m_ClIndicatorVariableDistance)
				{
					LogSlider(g_Config.m_ClIndicatorOffset, "Indicator min offset", 16, 200);
					LogSlider(g_Config.m_ClIndicatorOffsetMax, "Indicator max offset", 16, 200);
					LogSlider(g_Config.m_ClIndicatorVariableMaxDistance, "Indicator max distance", 500, 7000);
				}
				else
					LogSlider(g_Config.m_ClIndicatorOffset, "Indicator offset", 16, 200);
			}
		}
		if(Card(Left, g_Config.m_ClLastNotify ? 130.0f : 85.0f, "KoG"))
		{
			Check(g_Config.m_ClLastNotify, "Show When You Are Last");
			if(g_Config.m_ClLastNotify)
			{
				Text(g_Config.m_ClLastNotifyText, sizeof(g_Config.m_ClLastNotifyText), "", 3, "Last!");
				Color(g_Config.m_ClLastNotifyColor, "Notification Color", 21, 0x100);
			}
			Check(g_Config.m_ClCursorInSpec, "Show Cursor in Free Spectate");
		}
		if(Card(Right, g_Config.m_KrxDrawAimLines ? 180.0f : 65.0f, "Aim Lines"))
		{
			Check(g_Config.m_KrxDrawAimLines, "Draw Aim Lines");
			if(g_Config.m_KrxDrawAimLines)
			{
				Check(g_Config.m_KrxDrawAimLinesSelfOnly, "Self Only");
				Check(g_Config.m_KrxDrawAimLinesGun, "Pistol");
				Check(g_Config.m_KrxDrawAimLinesShotgun, "Shotgun");
				Check(g_Config.m_KrxDrawAimLinesGrenade, "Grenade");
				Check(g_Config.m_KrxDrawAimLinesLaser, "Laser");
				FlatSlider(g_Config.m_KrxDrawAimLinesAlpha, "Alpha", 0, 100);
			}
		}
		if(Card(Right, g_Config.m_KrxDrawBulletLines ? 160.0f : 65.0f, "Bullet Lines"))
		{
			Check(g_Config.m_KrxDrawBulletLines, "Draw Bullet Lines");
			if(g_Config.m_KrxDrawBulletLines)
			{
				Check(g_Config.m_KrxDrawBulletLinesSelfOnly, "Self Only");
				Check(g_Config.m_KrxDrawBulletLinesGun, "Pistol");
				Check(g_Config.m_KrxDrawBulletLinesShotgun, "Shotgun");
				Check(g_Config.m_KrxDrawBulletLinesGrenade, "Grenade");
				FlatSlider(g_Config.m_KrxDrawBulletLinesAlpha, "Alpha", 0, 100);
			}
		}
		const auto Rainbow = [] {
			return (g_Config.m_KrxCustomColorTee && g_Config.m_KrxCustomColorTeeRainbow) ||
			       (g_Config.m_KrxCustomColorHook && g_Config.m_KrxCustomColorHookRainbow) ||
			       (g_Config.m_KrxCustomColorWeapon && g_Config.m_KrxCustomColorWeaponRainbow);
		};
		if(Card(Right, 105.0f + 50.0f * (g_Config.m_KrxCustomColorTee + g_Config.m_KrxCustomColorHook + g_Config.m_KrxCustomColorWeapon) + (Rainbow() ? 20.0f : 0.0f), "Custom Colors"))
		{
			Check(g_Config.m_KrxCustomColorTee, "Tee");
			if(g_Config.m_KrxCustomColorTee)
			{
				Color(g_Config.m_KrxCustomColorTeeCol, "Color", 2, 0x55ff80);
				Check(g_Config.m_KrxCustomColorTeeRainbow, "Rainbow", true);
			}
			Check(g_Config.m_KrxCustomColorHook, "Hook");
			if(g_Config.m_KrxCustomColorHook)
			{
				Color(g_Config.m_KrxCustomColorHookCol, "Color", 3, 0x55ff80);
				Check(g_Config.m_KrxCustomColorHookRainbow, "Rainbow", true);
			}
			Check(g_Config.m_KrxCustomColorWeapon, "Weapon");
			if(g_Config.m_KrxCustomColorWeapon)
			{
				Color(g_Config.m_KrxCustomColorWeaponCol, "Color", 4, 0x55ff80);
				Check(g_Config.m_KrxCustomColorWeaponRainbow, "Rainbow", true);
			}
			if(Rainbow())
				Slider(g_Config.m_KrxCustomColorRainbowSpeed, "Rainbow speed", 1, 200, false, "How fast the rainbow color will progress");
		}
		if(Card(Right, g_Config.m_KrxCustomFreezeColorTee ? 90.0f : 70.0f, "Custom Frozen Color"))
		{
			Check(g_Config.m_KrxCustomFreezeColorTee, "Enable");
			if(g_Config.m_KrxCustomFreezeColorTee)
				Color(g_Config.m_KrxCustomFreezeColorTeeCol, "Color", 5, 0x55ff80);
		}
		if(Card(Right, g_Config.m_KrxTrajectoryEsp ? 240.0f : 65.0f, "Trajectory"))
		{
			Check(g_Config.m_KrxTrajectoryEsp, "Enable");
			if(g_Config.m_KrxTrajectoryEsp)
			{
				Check(g_Config.m_KrxTrajectoryEspSelfOnly, "Self only");
				LogSlider(g_Config.m_KrxTrajectoryEspTicks, "Ticks", 1, 50, false, "Trajectory will predict this much ticks");
				LogSlider(g_Config.m_KrxTrajectoryEspPathThickness, "Path thickness", 1, 10, false, "Thickness of dots or line.");
				const char *apModes[] = {"Full line", "Dotted"};
				Choice(g_Config.m_KrxTrajectoryEspPathMode, "", apModes, 2, 5);
				Body.HSplitTop(5.0f, nullptr, &Body);
				Color(g_Config.m_KrxTrajectoryEspPathColor, "Local color", 18, 0x55ff80);
				Body.HSplitTop(5.0f, nullptr, &Body);
				Color(g_Config.m_KrxTrajectoryEspPathColorFrozen, "Frozen color", 19, 0x1ff80);
				Body.HSplitTop(5.0f, nullptr, &Body);
				Color(g_Config.m_KrxTrajectoryEspPathColorOthers, "Others color", 20, 0x80ff80);
			}
		}
		if(Card(Right, g_Config.m_KrxTrail ? (g_Config.m_KrxTrailType == 4 ? (g_Config.m_ClTeeTrailColorMode == 0 ? 255.0f : 230.0f) : 140.0f) : 65.0f, "Trail"))
		{
			Check(g_Config.m_KrxTrail, "Enable");
			if(g_Config.m_KrxTrail)
			{
				const char *apModes[] = {"Smoke trail", "Bullet trail", "Powerup trail", "Sparkle trail", "Tater trail"};
				Choice(g_Config.m_KrxTrailType, "", apModes, 5, 2);
				if(g_Config.m_KrxTrailType == 4)
				{
					Check(g_Config.m_ClTeeTrailTaper, "Trail low taper");
					Check(g_Config.m_ClTeeTrailFade, "Trail fade");
					const char *apColors[] = {"Solid", "Tee", "Rainbow", "Speed", "Random"};
					Choice(g_Config.m_ClTeeTrailColorMode, "Color", apColors, 5, 12);
					if(g_Config.m_ClTeeTrailColorMode == 0)
						Color(g_Config.m_ClTeeTrailColor, "Solid color", 25, 0x55ff80);
					LogSlider(g_Config.m_ClTeeTrailWidth, "Trail width", 0, 20);
					LogSlider(g_Config.m_ClTeeTrailLength, "Trail length", 5, 200);
					LogSlider(g_Config.m_ClTeeTrailAlpha, "Trail alpha", 1, 100);
				}
				else
				{
					Color(g_Config.m_KrxTrailColor, "Color", 12, 0x55ff80);
					Check(g_Config.m_KrxTrailColorRainbow, "Rainbow");
				}
			}
		}
		if(Card(Right, g_Config.m_KrxSmoothCam ? 105.0f : 85.0f, "Cam"))
		{
			Check(g_Config.m_KrxSmoothCam, "Smooth cam", false, "Smooth camera for in-game or demo. Mostly useful in demo");
			if(g_Config.m_KrxSmoothCam)
				LogSlider(g_Config.m_KrxSmoothCamSmoothness, "Smoothness", 1, 100, true, "Smoothness of smooth cam(lower = faster)");
			Check(g_Config.m_KrxSuperDyncam, "Super dyncam", false, "Enables super zoom when using dyncam");
		}
	}
	else if(MenuTab == 3)
	{
		const auto Action = [&](const char *pText, int Index, bool Active = false, const char *pTip = nullptr) {
			static CButtonContainer s_aActions[8];
			Body.HSplitTop(20, &Row, &Body);
			if(pTip)
				Ui()->DoToolTip(&s_aActions[Index], &Row, Localize(pTip), 340.0f);
			return DoButton_Menu(&s_aActions[Index], Localize(pText), 0, &Row, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5, 0,
				Active ? ColorRGBA(1, 0, 0, .5f) : ColorRGBA(1, 1, 1, .5f));
		};
		if(g_Config.m_AvoidAgentType == 1)
		{
			if(Card(Left, g_Config.m_AvoidAfkProtection ? 135 : 115, "Main", "https://krxclient.gitbook.io/docs/ultimate-features/avoid/legit"))
			{
				Body.HSplitTop(5, nullptr, &Body);
				if(Action(g_Config.m_AvoidFreeze ? "Stop" : "Enable", 5, g_Config.m_AvoidFreeze, "Enable legit gores bot"))
					g_Config.m_AvoidFreeze ^= 1;
				Body.HSplitTop(5, nullptr, &Body);
				Check(g_Config.m_AvoidPlayerPrediction, "Player Prediction", false, "Different from settings player prediction - this completely removes all characters");
				Check(g_Config.m_AvoidAfkProtection, "Afk protection", false, "Disables your bot in x seconds. Doesn't work if you are gonna freeze before x seconds passes.");
				if(g_Config.m_AvoidAfkProtection)
					LogSlider(g_Config.m_AvoidAfkTime, "Seconds", 1, 300, true);
			}
			if(Card(Left, 105, "Settings"))
			{
				LogSlider(g_Config.m_AvoidLegitCheckTicks, "Check ticks", 1, 50, false, "How many inputs to check");
				Check(g_Config.m_AvoidLegitHook, "Hook", false, "Enables hook assistance.");
				Check(g_Config.m_AvoidLegitDirection, "Direction", false, "Enables direction assistance.");
			}
			if(Card(Right, g_Config.m_AvoidLegitUnfreeze ? 125 : 105, "Tiles"))
			{
				Check(g_Config.m_AvoidLegitTeles, "Teles");
				Check(g_Config.m_AvoidLegitDeath, "Death");
				Check(g_Config.m_AvoidLegitUnfreeze, "Unfreeze", false, "Amount of ticks to simulate to find an unfreeze tile");
				if(g_Config.m_AvoidLegitUnfreeze)
					LogSlider(g_Config.m_AvoidLegitUnfreezeTicks, "Ticks", 1, 50, true, "How many ticks to simulate forward to check for unfreeze");
			}
			if(Card(Right, 145, "Priority"))
			{
				LogSlider(g_Config.m_ClAvoidNumIterations, "Quality", 1, 1000);
				LogSlider(g_Config.m_AvoidExplorationConstant, "Randomness", 1, 1000);
				LogSlider(g_Config.m_AvoidDirectionWeight, "Direction priority", 1, 1000);
				LogSlider(g_Config.m_AvoidHookWeight, "Hook priority", 1, 1000);
				LogSlider(g_Config.m_AvoidLifespanWeight, "Life priority", 1, 1000);
			}
			Scroll.End();
			return;
		}
		if(g_Config.m_AvoidAgentType == 4)
		{
			if(Card(Left, 125, "Main", "https://krxclient.gitbook.io/docs/ultimate-features/avoid/pilot-bot"))
			{
				Body.HSplitTop(5, nullptr, &Body);
				if(Action(g_Config.m_AvoidFreeze ? "Stop" : "Enable", 5, g_Config.m_AvoidFreeze, "Enable Pilot Bot"))
					g_Config.m_AvoidFreeze ^= 1;
				Body.HSplitTop(5, nullptr, &Body);
				Check(g_Config.m_AvoidPlayerPrediction, "Player Prediction", false, "Different from settings player prediction - this completely removes all characters");
				Body.HSplitTop(5, nullptr, &Body);
				const char *apModes[] = {"Autonomous", "Follow Cursor", "Follow Player"};
				Choice(g_Config.m_AvoidPilotBotMode, "", apModes, 3, 13);
			}
			if(Card(Left, 135, "Settings"))
			{
				LogSlider(g_Config.m_AvoidPilotBotPopulationSize, "Population Size", 128, 8192, false, "Number of sequences to generate in parallel (population size).");
				Slider(g_Config.m_AvoidPilotBotExplorationDepth, "Exploration Depth", 5, 50, false, "The number of ticks to simulate for each sequence.");
				Slider(g_Config.m_AvoidPilotBotTopKCandidates, "Top-K Candidates", 1, 100, false, "Number of top candidates to validate further.");
				Slider(g_Config.m_AvoidPilotBotSequenceLength, "Sequence Length", 1, 20, false, "How many ticks to use from the planned sequence.");
			}
		}
		const float FentHeight = (g_Config.m_KrxFentAdvancedSettings ? 210 : 155) + (g_Config.m_KrxFentLightTile ? 20 : 0);
		if(g_Config.m_AvoidAgentType == 3 && Card(Left, FentHeight, "Main", "https://krxclient.gitbook.io/docs/ultimate-features/avoid/fentbot"))
		{
			Check(g_Config.m_AvoidPlayerPrediction, "Player Prediction", false, "Different from settings player prediction - this completely removes all characters");
			Check(g_Config.m_KrxFentLightTile, "Unfreeze", false, "Supports going through light tiles");
			if(g_Config.m_KrxFentLightTile)
			{
				// The legacy radius builds an unused mask. Keep the saved setting
				// compatible without offering a slider that cannot change a route.
				Body.HSplitTop(20.0f, &Row, &Body);
				Row.VSplitLeft(20.0f, nullptr, &Row);
				Ui()->DoLabel(&Row, Localize("Radius has no effect on pathfinding."), 12, TEXTALIGN_ML);
			}
			Check(g_Config.m_KrxFentAdvancedSettings, "Advanced Settings", false, "Advanced search controls");
			if(g_Config.m_KrxFentAdvancedSettings)
			{
				Slider(g_Config.m_KrxFentTicks, "Fent ticks", 1000, 10000, false, "Fent bot will take fent for this many ticks");
				Slider(g_Config.m_KrxFentTweakerActions, "Tweaker inputs", 50, 5000, false, "Fent bot will be tweaking this many times");
				Slider(g_Config.m_KrxFentTweakerTicks, "Tweaker ticks", 1, 30, false, "Fent bot will be tweaking this many ways");
				Slider(g_Config.m_KrxFentTweakerDosage, "Tweaker dosage", 1, 500, false, "Fent bot will be dosing this much");
			}
			else
			{
				Body.HSplitTop(5, nullptr, &Body);
				const char *apQuality[] = {"Low", "Mid", "Max"};
				Choice(g_Config.m_KrxFentQualitySetting, "", apQuality, 3, 8);
			}
			Body.HSplitTop(5, nullptr, &Body);
			if(Action(g_Config.m_AvoidFreeze ? "Overdose" : "Inject fent", 0, g_Config.m_AvoidFreeze, "Fent bot will start/terminate the scan"))
				g_Config.m_AvoidFreeze ^= 1;
		}
		if(Card(Right, g_Config.m_AvoidAgentType == 3 ? 110 : 85, "Visuals"))
		{
			Check(g_Config.m_AvoidDrawPath, "Render path", false, "Shows visuals for path");
			Check(g_Config.m_KrxPathFindingRenderFlowField, "Render pathfinding", false, "Shows visuals for pathfinding");
			if(g_Config.m_AvoidAgentType == 3)
			{
				Body.HSplitTop(5, nullptr, &Body);
				Check(g_Config.m_KrxFentSpectateScan, "Spectate scan", false, "Spectates the latest position of the scan");
			}
		}
		if(Card(Right, 215, "Tile Editor"))
		{
			if(Action("Recalculate", 1))
				g_Config.m_KrxPathFinding ^= 1;
			Body.HSplitTop(5, nullptr, &Body);
			if(Action("Auto Finish", 2, false, "Automatically find and add finish tiles."))
				g_Config.m_KrxTileEditorAutoFinish = 1;
			Body.HSplitTop(10, nullptr, &Body);
			Check(g_Config.m_KrxTileEditorEnable, "Enable Editor", false, "Enable tile editor to draw tunnels and finish points. Also shows existing tiles.");
			Body.HSplitTop(5, nullptr, &Body);
			const char *apTypes[] = {"Tunnel", "Finish"};
			Choice(g_Config.m_KrxTileEditorType, "", apTypes, 2, 14);
			Body.HSplitTop(5, nullptr, &Body);
			if(Action("Auto Tunnels", 3, false, "Automatically creates a restricted tunnel from a saved TAS."))
				g_Config.m_KrxTileEditorAutoTunnel = 1;
			Slider(g_Config.m_KrxTileEditorAutoTunnelWidth, "Auto Tunnel Width", 0, 10);
			Body.HSplitTop(5, nullptr, &Body);
			if(Action("Clear All Tiles", 4, false, "Clears all editor tiles (tunnels and finish points)."))
				g_Config.m_KrxTileEditorClear = 1;
		}
	}
	else if(MenuTab == 4)
	{
		static CButtonContainer s_aActions[16];
		const auto Action = [&](const char *pText, int Index, ColorRGBA ButtonColor = ColorRGBA(1, 1, 1, .5f)) {
			Body.HSplitTop(20, &Row, &Body);
			return DoButton_Menu(&s_aActions[Index], Localize(pText), 0, &Row, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5, 0, ButtonColor);
		};
		const bool HasReplay = GameClient()->m_Tas.Replay().m_aFrames[0].size() > 50;
		if(Card(Left, HasReplay ? 115 : 90, "Main", "https://krxclient.gitbook.io/docs/ultimate-features/tas"))
		{
			Slider(g_Config.m_KrxTasTps, "TPS", 1, 50, false, "Sets the tick speed of TAS(default teeworlds TPS: 50)");
			static CButtonContainer s_aTransport[3];
			CUIRect Buttons[3], Rest;
			Body.HSplitTop(5, nullptr, &Body);
			Body.HSplitTop(20, &Rest, &Body);
			const float Width = Rest.w / 3;
			Rest.VSplitLeft(Width, &Buttons[0], &Rest);
			Rest.VSplitLeft(Width, &Buttons[1], &Buttons[2]);
			Buttons[0].VSplitRight(5, &Buttons[0], nullptr);
			Buttons[1].VSplitRight(5, &Buttons[1], nullptr);
			if(Ui()->DoButton_FontIcon(&s_aTransport[0], g_Config.m_KrxRecordReplay ? FontIcon::STOP : FontIcon::CIRCLE_PLAY, 0, &Buttons[0], BUTTONFLAG_LEFT))
				g_Config.m_KrxRecordReplay ^= 1;
			Ui()->DoToolTip(&s_aTransport[0], &Buttons[0], Localize(g_Config.m_KrxRecordReplay ? "Stop recording TAS" : "Start recording TAS"), 340.0f);
			if(DoButton_Menu(&s_aTransport[1], g_Config.m_KrxTasPause ? "Unpause" : "Pause", 0, &Buttons[1], BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5, 0, g_Config.m_KrxTasPause ? ColorRGBA(1, 0, 0, .5f) : ColorRGBA(1, 1, 1, .5f)))
				g_Config.m_KrxTasPause ^= 1;
			if(DoButton_Menu(&s_aTransport[2], g_Config.m_KrxLoadReplay ? "Stop replay" : "Playback replay", 0, &Buttons[2], BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5, 0, g_Config.m_KrxLoadReplay ? ColorRGBA(1, 0, 0, .5f) : ColorRGBA(1, 1, 1, .5f)))
				g_Config.m_KrxLoadReplay ^= 1;
			Ui()->DoToolTip(&s_aTransport[1], &Buttons[1], Localize(g_Config.m_KrxTasPause ? "Unpause TAS" : "Pause TAS"), 340.0f);
			Ui()->DoToolTip(&s_aTransport[2], &Buttons[2], Localize(g_Config.m_KrxLoadReplay ? "Stop replay" : "Playback replay"), 340.0f);
			if(HasReplay)
			{
				Body.HSplitTop(5, nullptr, &Body);
				static bool s_ConfirmClear = false;
				if(!s_ConfirmClear)
				{
					static CButtonContainer s_ClearReplay;
					Body.HSplitTop(20, &Row, &Body);
					if(Ui()->DoButton_FontIcon(&s_ClearReplay, FontIcon::TRASH, 0, &Row, BUTTONFLAG_LEFT))
						s_ConfirmClear = true;
					Ui()->DoToolTip(&s_ClearReplay, &Row, Localize("Clear current replay"), 340.0f);
				}
				else
				{
					CUIRect Confirm, Cancel;
					Body.HSplitTop(20, &Row, &Body);
					Row.VSplitMid(&Confirm, &Cancel, 5);
					static CButtonContainer s_Clear, s_Cancel;
					if(Ui()->DoButton_FontIcon(&s_Clear, "\uF00C", 0, &Confirm, BUTTONFLAG_LEFT))
					{
						g_Config.m_KrxTasRespawn ^= 1;
						s_ConfirmClear = false;
					}
					Ui()->DoToolTip(&s_Clear, &Confirm, Localize("Confirm"), 340.0f);
					if(Ui()->DoButton_FontIcon(&s_Cancel, FontIcon::XMARK, 0, &Cancel, BUTTONFLAG_LEFT))
						s_ConfirmClear = false;
					Ui()->DoToolTip(&s_Cancel, &Cancel, Localize("Cancel"), 340.0f);
				}
			}
		}
		if(Card(Left, 125 + (g_Config.m_KrxTasAutoReplay && g_Config.m_KrxAutoSaveReplayEnabled ? 20 : 0), "Settings"))
		{
			CUIRect SettingsLeft, SettingsRight;
			Body.VSplitMid(&SettingsLeft, &SettingsRight);
			Body = SettingsLeft;
			Check(g_Config.m_KrxTasUseSound, "Enable sound", false, "Enables using sounds in the TAS world");
			Check(g_Config.m_KrxTasShowEffects, "Enable effects", false, "Enables showing effects(like hammer hit, double jump, ...) in TAS world");
			Check(g_Config.m_KrxTasShowAim, "Show real aim", false, "Shows where you are aiming while replaying a TAS");
			Check(g_Config.m_KrxTasPlayerPrediction, "Predict players", false, "Include other players when starting or loading a replay.");
			Body = SettingsRight;
			Check(g_Config.m_KrxTasAutoReplay, "Auto Replay", false, "Auto replays TAS");
			if(g_Config.m_KrxTasAutoReplay)
			{
				Check(g_Config.m_KrxTasAutoReplayFreeze, "On freeze", true, "Restarts auto replay when frozen");
				Check(g_Config.m_KrxTasAutoReplayKill, "Kill", true, "Kills on end of replay");
			}
			Check(g_Config.m_KrxAutoSaveReplayEnabled, "Auto Save Replay", false, "Automatically saves a TAS replay to the replays-folder/auto/ directory");
			if(g_Config.m_KrxAutoSaveReplayEnabled)
				LogSlider(g_Config.m_KrxAutoSaveReplayInterval, "Seconds", 10, 120, true, "Sets the interval in seconds for autosave");
		}
		if(Card(Left, 180, "Hotkeys"))
		{
			Key(16, "Record", "toggle krx_recordreplay 1 0");
			Key(17, "Load", "toggle krx_loadreplay 1 0");
			Key(18, "Clear", "+toggle krx_tasrespawn 1 0");
			Key(19, "Pause", "toggle krx_taspause 0 1");
			Key(20, "Rewind", "+toggle krx_tasrewind 1 0");
			Key(21, "Forward", "+toggle krx_tasforward 1 0");
		}
		const auto &Replay = GameClient()->m_Tas.Replay();
		const bool HasLegacy = GameClient()->m_Tas.HasLegacyReplays();
		const auto HasReplayInfo = [&] {
			return !Replay.m_Author.empty() && Replay.m_LoadedTicks != 0 && GameClient()->m_Tas.FinishTicks() != 0;
		};
		const bool ShowReplayInfo = HasReplayInfo();
		if(Card(Right, (ShowReplayInfo ? 200 : 140) + (HasLegacy ? 25 : 0), "Replay"))
		{
			// Selecting a file only updates the path. Loading it is a separate action.
			struct CReplayBrowser
			{
				struct CEntry
				{
					std::string m_Name;
					bool m_Directory;
					int m_StorageType;
				};
				CMenus *m_pMenus = nullptr;
				std::string m_Directory;
				int m_DirectoryStorage = IStorage::TYPE_ALL;
				std::string m_SelectedPath;
				int m_SelectedStorage = IStorage::TYPE_ALL;
				std::vector<CEntry> m_vEntries;
				CListBox m_List;
				int m_Selected = -1;
				void Populate()
				{
					m_vEntries.clear();
					// TYPE_ALL suppresses identical names before the replay filter even runs.
					// Keep the root attached to both files and directories throughout navigation.
					const std::string Path = "replays/" + m_Directory;
					auto *pStorage = m_pMenus->Storage();
					for(int Root = IStorage::TYPE_SAVE; Root < pStorage->NumPaths(); ++Root)
					{
						if(m_DirectoryStorage != IStorage::TYPE_ALL && Root != m_DirectoryStorage)
							continue;
						pStorage->ListDirectory(Root, Path.c_str(), [](const char *pName, int IsDir, int Type, void *pUser) {
							if(str_comp(pName, ".") && str_comp(pName, "..") && (IsDir || str_endswith(pName, ".tas") || str_endswith(pName, ".json")))
								static_cast<CReplayBrowser *>(pUser)->m_vEntries.push_back({pName, IsDir != 0, Type});
							return 0;
						}, this);
					}
					std::sort(m_vEntries.begin(), m_vEntries.end(), [](const auto &A, const auto &B) {
						if(A.m_Directory != B.m_Directory)
							return A.m_Directory < B.m_Directory;
						const int Order = str_comp_filenames(A.m_Name.c_str(), B.m_Name.c_str());
						return Order ? Order < 0 : A.m_StorageType < B.m_StorageType;
					});
					if(!m_Directory.empty())
						m_vEntries.insert(m_vEntries.begin(), {"..", true, IStorage::TYPE_ALL});
					m_Selected = -1;
					m_List.ScrollToSelected();
				}
				static CUi::EPopupMenuFunctionResult Render(void *pContext, CUIRect View, bool Active)
				{
					auto &Browser = *static_cast<CReplayBrowser *>(pContext);
					auto *pMenus = Browser.m_pMenus;
					Browser.m_List.SetActive(Active);
					Browser.m_List.DoStart(20, Browser.m_vEntries.size(), 1, 3, Browser.m_Selected, &View, false);
					for(const auto &Entry : Browser.m_vEntries)
					{
						const auto Item = Browser.m_List.DoNextItem(&Entry);
						if(!Item.m_Visible)
							continue;
						CUIRect Icon, Label;
						Item.m_Rect.VSplitLeft(20, &Icon, &Label);
						pMenus->TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
						pMenus->Ui()->DoLabel(&Icon, Entry.m_Directory ? Entry.m_Name == ".." ? FontIcon::FOLDER_TREE : FontIcon::FOLDER : FontIcon::MAP, 12, TEXTALIGN_ML);
						pMenus->TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
						std::string LabelText = Entry.m_Directory ? Entry.m_Name + "/" : Entry.m_Name;
						if(Entry.m_StorageType != IStorage::TYPE_ALL && pMenus->Storage()->NumPaths() > 1)
						{
							LabelText = "[" + std::to_string(Entry.m_StorageType + 1) + "] " + LabelText;
							if(pMenus->Ui()->HotItem() == &Entry)
							{
								static char s_aFull[IO_MAX_PATH_LENGTH];
								pMenus->Storage()->GetCompletePath(Entry.m_StorageType, ("replays/" + Browser.m_Directory + Entry.m_Name).c_str(), s_aFull, sizeof(s_aFull));
								pMenus->Ui()->DoToolTip(&Entry, &Item.m_Rect, s_aFull, 340.0f);
							}
						}
						pMenus->Ui()->DoLabel(&Label, LabelText.c_str(), 10, TEXTALIGN_ML, {.m_MaxWidth = Label.w, .m_EllipsisAtEnd = true});
					}
					Browser.m_Selected = Browser.m_List.DoEnd();
					if((Browser.m_List.WasItemSelected() || Browser.m_List.WasItemActivated()) && Browser.m_Selected >= 0 && Browser.m_Selected < (int)Browser.m_vEntries.size())
					{
						const auto Entry = Browser.m_vEntries[Browser.m_Selected];
						if(!Entry.m_Directory)
						{
							const std::string Path = Browser.m_Directory + Entry.m_Name;
							if(Path.size() >= sizeof(g_Config.m_KrxReplayFile))
								return CUi::POPUP_KEEP_OPEN;
							Browser.m_SelectedPath = Path;
							Browser.m_SelectedStorage = Entry.m_StorageType;
							str_copy(g_Config.m_KrxReplayFile, Path.c_str());
							return CUi::POPUP_CLOSE_CURRENT;
						}
						if(Entry.m_Name == "..")
						{
							Browser.m_Directory.pop_back();
							const auto Slash = Browser.m_Directory.find_last_of('/');
							Browser.m_Directory.resize(Slash == std::string::npos ? 0 : Slash + 1);
							if(Browser.m_Directory.empty())
								Browser.m_DirectoryStorage = IStorage::TYPE_ALL;
						}
						else
						{
							Browser.m_DirectoryStorage = Entry.m_StorageType;
							Browser.m_Directory += Entry.m_Name + "/";
						}
						Browser.Populate();
					}
					return CUi::POPUP_KEEP_OPEN;
				}
			};
			static CReplayBrowser s_Browser;
			if(s_Browser.m_SelectedPath != g_Config.m_KrxReplayFile)
			{
				s_Browser.m_SelectedStorage = IStorage::TYPE_ALL;
				s_Browser.m_SelectedPath.clear();
			}
			static SPopupMenuId s_BrowserPopup;
			static CButtonContainer s_OpenBrowser;
			Body.HSplitTop(20, &Row, &Body);
			CUIRect Folder, Refresh, Load, Browse = Row;
			Browse.VSplitLeft(30, &Folder, &Browse);
			Folder.VSplitRight(5, &Folder, nullptr);
			Browse.VSplitRight(55, &Browse, &Refresh);
			Browse.VSplitRight(5, &Browse, nullptr);
			Refresh.VSplitRight(25, &Refresh, &Load);
			Refresh.VSplitRight(5, &Refresh, nullptr);
			static CButtonContainer s_OpenFolder, s_RefreshFiles, s_LoadFile;
			if(Ui()->DoButton_FontIcon(&s_OpenFolder, FontIcon::FOLDER, 0, &Folder, BUTTONFLAG_LEFT))
			{
				char aDirectory[IO_MAX_PATH_LENGTH];
				Storage()->CreateFolder("replays", IStorage::TYPE_SAVE);
				Storage()->GetCompletePath(IStorage::TYPE_SAVE, "replays", aDirectory, sizeof(aDirectory));
				Client()->ViewFile(aDirectory);
			}
			if(Ui()->DoButton_FontIcon(&s_RefreshFiles, FontIcon::ARROW_ROTATE_LEFT, 0, &Refresh, BUTTONFLAG_LEFT))
				GameClient()->m_Tas.RefreshFiles();
			if(Ui()->DoButton_FontIcon(&s_LoadFile, FontIcon::RIGHT_TO_BRACKET, 0, &Load, BUTTONFLAG_LEFT))
			{
				g_Config.m_KrxLoadReplayFromFile = 0;
				GameClient()->m_Tas.LoadReplay(g_Config.m_KrxReplayFile, s_Browser.m_SelectedStorage);
			}
			const char *pFilename = std::strrchr(g_Config.m_KrxReplayFile, '/');
			pFilename = pFilename ? pFilename + 1 : g_Config.m_KrxReplayFile;
			std::string Selection = pFilename;
			if(s_Browser.m_SelectedStorage != IStorage::TYPE_ALL && Storage()->NumPaths() > 1)
				Selection = "[" + std::to_string(s_Browser.m_SelectedStorage + 1) + "] " + Selection;
			if(DoButton_Menu(&s_OpenBrowser, Selection.c_str(), 0, &Browse))
			{
				GameClient()->m_Tas.RefreshFiles();
				s_Browser.m_pMenus = this;
				s_Browser.Populate();
				Ui()->DoPopupMenu(&s_BrowserPopup, Browse.x, Browse.y + Browse.h, Browse.w, 250, &s_Browser, CReplayBrowser::Render);
			}
			if(ShowReplayInfo && HasReplayInfo())
			{
				Body.HSplitTop(20, &Row, &Body);
				static char s_aLoaded[512];
				std::string Loaded = Localize("Loaded replay");
				const int LoadedRoot = GameClient()->m_Tas.LoadedReplayStorageType();
				if(LoadedRoot != IStorage::TYPE_ALL && Storage()->NumPaths() > 1)
					Loaded += " [" + std::to_string(LoadedRoot + 1) + "]";
				Loaded += " ";
				Loaded += GameClient()->m_Tas.LoadedReplayName();
				str_copy(s_aLoaded, Loaded.c_str());
				Ui()->DoLabel(&Row, s_aLoaded, 12, TEXTALIGN_ML, {.m_MaxWidth = Row.w, .m_EllipsisAtEnd = true, .m_pTooltipId = s_aLoaded});
				char aInfo[256];
				str_format(aInfo, sizeof(aInfo), "Author: %s", Replay.m_Author.c_str());
				Body.HSplitTop(20, &Row, &Body);
				CUIRect Total;
				Row.VSplitMid(&Row, &Total);
				Ui()->DoLabel(&Row, aInfo, 10, TEXTALIGN_ML);
				const int TotalTicks = Replay.m_LoadedTicks;
				str_format(aInfo, sizeof(aInfo), "Total Time: %dm %.2fs (%d t)", TotalTicks / 3000, std::fmod(TotalTicks / 50.0f, 60.0f), TotalTicks);
				Ui()->DoLabel(&Total, aInfo, 10, TEXTALIGN_ML);
				Body.HSplitTop(20, &Row, &Body);
				Row.VSplitMid(&Row, &Total);
				str_format(aInfo, sizeof(aInfo), "Map: %s", Replay.m_Map.c_str());
				Ui()->DoLabel(&Row, aInfo, 10, TEXTALIGN_ML);
				str_format(aInfo, sizeof(aInfo), "Finish Time: %dm %.2fs (%d t)", GameClient()->m_Tas.FinishTicks() / 3000, std::fmod(GameClient()->m_Tas.FinishTicks() / 50.0f, 60.0f), GameClient()->m_Tas.FinishTicks());
				Ui()->DoLabel(&Total, aInfo, 10, TEXTALIGN_ML);
			}
			Body.HSplitTop(5, nullptr, &Body);
			CUIRect Validate, GetTime;
			Body.HSplitTop(20, &Row, &Body);
			Row.VSplitMid(&Validate, &GetTime, 5);
			static CButtonContainer s_Validate, s_GetTime;
			if(DoButton_Menu(&s_Validate, Localize("Validate replay"), 0, &Validate))
				GameClient()->m_Tas.ValidateReplay();
			if(DoButton_Menu(&s_GetTime, Localize("Get replay time"), 0, &GetTime))
				GameClient()->m_Tas.GetReplayTime();
			Body.HSplitTop(5, nullptr, &Body);
			if(Action("Remove Useless", 15))
				GameClient()->m_Tas.RemoveUselessMoves();
			Body.HSplitTop(5, nullptr, &Body);
			if(Action("Save replay", 7, ColorRGBA(.5f, .5f, 0, .5f)))
				m_Popup = POPUP_SAVE_KRX_REPLAY;
			if(HasLegacy)
			{
				Body.HSplitTop(5, nullptr, &Body);
				if(Action("Convert replays to new format", 13))
					GameClient()->m_Tas.ConvertLegacyReplays();
			}
		}
		if(!g_Config.m_KrxTasReplayVaultAutoSync)
			GameClient()->m_Tas.CheckAutoSyncVault();
		if(Card(Right, 75, "Replay Vault"))
		{
			GameClient()->m_Tas.CheckAutoSyncVault();
			CUIRect Sync, Rest;
			Body.HSplitTop(20, &Row, &Rest);
			Row.VSplitMid(&Body, &Sync, 5);
			if(Action("Auto Sync", 14, g_Config.m_KrxTasReplayVaultAutoSync ? ColorRGBA(0, 1, 0, .5f) : ColorRGBA(1, 1, 1, .5f)))
				g_Config.m_KrxTasReplayVaultAutoSync ^= 1;
			Body = Sync;
			if(Action("Sync now", 10))
				GameClient()->m_Tas.SyncVault();
			Body = Rest;
			Body.HSplitTop(20, &Row, &Body);
			Ui()->DoLabel(&Row, Localize("Automatically sync with the replay vault from github.com/krxclient/krx-replays"), 10, TEXTALIGN_ML);
		}
		if(Card(Right, 85, "Tools"))
		{
			Slider(g_Config.m_KrxTickControlTicks, "Ticks", 1, 10, false, "Sets the tick speed rewinding/forwarding");
			CUIRect Toggles[4], Rest;
			Body.HSplitTop(20, &Rest, &Body);
			for(int I = 0; I < 4; ++I)
			{
				Rest.VSplitLeft(Rest.w / (4 - I), &Toggles[I], &Rest);
				if(I != 3)
					Toggles[I].VSplitRight(5, &Toggles[I], nullptr);
			}
			static CButtonContainer s_aTools[4];
			int *apValues[] = {&g_Config.m_KrxTasAutoRewind, &g_Config.m_KrxTasAutoForward, &g_Config.m_KrxTickControlPause, &g_Config.m_KrxTickControlStep};
			const char *apNames[] = {"Auto rewind", "Auto forward", "Auto pause", "Step"};
			const char *apTips[] = {"Automatically rewinds when frozen to a safe position", "Automatically forward when frozen to 1 tick before unfreezing", "When forwarding/rewinding automatically pauses TAS", "When pressing forward/rewind only does it by 1 tick(i.e. steps)"};
			for(int I = 0; I < 4; ++I)
			{
				if(DoButton_Menu(&s_aTools[I], Localize(apNames[I]), 0, &Toggles[I], BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5, 0, *apValues[I] ? ColorRGBA(0, 1, 0, .5f) : ColorRGBA(1, 1, 1, .5f)))
					*apValues[I] ^= 1;
				Ui()->DoToolTip(&s_aTools[I], &Toggles[I], Localize(apTips[I]), 340.0f);
			}
		}
		if(Card(Right, 90, "Fake Aim"))
		{
			const char *apModes[] = {"Robot aim", "Spinbot", "Random", "Smooth"};
			Choice(g_Config.m_KrxTasFakeAimMode, "", apModes, 4, 9);
			Body.HSplitTop(5, nullptr, &Body);
			if(Action("Add fake aim", 11))
				GameClient()->m_Tas.AddFakeAim();
			Ui()->DoToolTip(&s_aActions[11], &Row, Localize("When pressed adds selected fake aim mode to the replay"), 340.0f);
		}
		if(Card(Right, (g_Config.m_KrxTasDrawPath ? 175 : 105) + (g_Config.m_KrxTasDrawPredictionPath ? 120 : 0), "Visuals"))
		{
			Check(g_Config.m_KrxTasDrawStartEndPos, "Draw start/end pos", false, "Draws the start and the end position of the replay");
			Check(g_Config.m_KrxTasDrawPath, "Draw replay path", false, "Draw path during replay");
			if(g_Config.m_KrxTasDrawPath)
			{
				const float OriginalX = Body.x, OriginalWidth = Body.w;
				Body.VSplitLeft(20, nullptr, &Body);
				Check(g_Config.m_KrxTasDrawPathSegmented, "Segmented", false, "Draw segmented path during replay");
				const char *apModes[] = {"Full line", "Dotted"};
				Choice(g_Config.m_KrxTasDrawPathMode, "", apModes, 2, 10);
				Body.HSplitTop(5, nullptr, &Body);
				Color(g_Config.m_KrxTasDrawPathColor, "Color", 21, 0x55ff80);
				Body.x = OriginalX;
				Body.w = OriginalWidth;
			}
			Check(g_Config.m_KrxTasDrawPredictionPath, "Draw prediction path", false, "Draws the prediction path of your moves when recording a TAS");
			if(g_Config.m_KrxTasDrawPredictionPath)
			{
				Body.VSplitLeft(20, nullptr, &Body);
				const char *apModes[] = {"Full line", "Dotted"};
				Choice(g_Config.m_KrxTasDrawPredictionPathMode, "", apModes, 2, 11);
				Body.HSplitTop(5, nullptr, &Body);
				Color(g_Config.m_KrxTasDrawPredictionPathColor, "Local color", 22, 0x55ff80);
				Body.HSplitTop(5, nullptr, &Body);
				Color(g_Config.m_KrxTasDrawPredictionPathColorFrozen, "Frozen color", 23, 0x1ff80);
				Body.HSplitTop(5, nullptr, &Body);
				Color(g_Config.m_KrxTasDrawPredictionPathColorOthers, "Others color", 24, 0x80ff80);
			}
		}
	}
	else if(MenuTab == 5)
	{
		static bool s_ShowOpenKrxOptions = false;
		if(Card(Left, 290.0f + (Nrx ? 8 * 22.0f : 0.0f), "Hotkeys", nullptr, &s_ShowOpenKrxOptions))
		{
			Key(0, "Balance Bot", "+toggle krx_balancebot 1 0");
			Key(1, "Emote Spam", "+toggle krx_emotespam 1 0");
			Key(2, "Hook Spam", "+toggle krx_hookspam 1 0");
			Key(3, "Super DynCam", "+toggle krx_superdyncam 1 0");
			Key(4, "Pixel Walk", "toggle krx_pixelwalk 1 0");
			Key(5, "Hook Nearest Collision", "+toggle krx_hooknearestcollisionautohook 1 0");
			Key(6, "Quick Stop", "toggle krx_quickstop 1 0");
			Key(7, "Hook Ride (risky)", "toggle krx_hookride 1 0");
			Key(8, "Avoid Freeze", "toggle krx_avoidfreeze 1 0");
			Key(9, "Auto Edge", "+toggle krx_autoedge 1 0");
			Key(10, "Laser Unfreeze Bot", "toggle krx_unfreezebot 1 0");
			if(Nrx)
			{
				Bind(g_Config.m_NullBindKnockback, "Position Hold:", 12);
				Bind(g_Config.m_NullBindDodging, "Dodging Shots:", 13);
				Bind(g_Config.m_NullBindHammerDodge, "Avoid Hammers:", 14);
				Bind(g_Config.m_NullBindAvoidRocket, "Avoid Rockets:", 15);
				Bind(g_Config.m_NullBindHookCounter, "Hook Counter:", 16);
				Bind(g_Config.m_NullBindAnchorHook, "Anchor Hook:", 17);
				Bind(g_Config.m_NullBindHookFlicker, "Hook Flicker:", 18);
				Bind(g_Config.m_NullBindJuke, "Juke:", 19);
			}
		}
		if(s_ShowOpenKrxOptions)
		{
			if(Card(Left, 65.0f + 20.0f * (g_Config.m_KrxAutoJumpSave + g_Config.m_KrxChatRepeater), "OpenKRX options"))
			{
				if(g_Config.m_KrxAutoJumpSave)
				{
					const char *apModes[] = {Localize("Immediate danger"), Localize("Predictive"), Localize("Mostly vertical")};
					Choice(g_Config.m_KrxAutoJumpSaveMode, "Jump mode", apModes, std::size(apModes), 15);
				}
				if(g_Config.m_KrxChatRepeater)
					Slider(g_Config.m_KrxChatRepeaterCooldown, "Cooldown (seconds)", 5, 10);
				Body.HSplitTop(20.0f, &Row, &Body);
				CUIRect VerifyButton;
				Row.VSplitMid(&Row, &VerifyButton, 5.0f);
				if(DoButton_CheckBox(&g_Config.m_ClAutoVerify, Localize("Auto Verify"), g_Config.m_ClAutoVerify, &Row))
					g_Config.m_ClAutoVerify ^= 1;
				Ui()->DoToolTip(&g_Config.m_ClAutoVerify, &Row, Localize("Will verify you for DDOS protected servers (visits the site ger10.ddnet.tw)"), 340.0f);
				static CButtonContainer s_ManualVerify;
				if(DoButton_Menu(&s_ManualVerify, Localize("Manual Verify"), 0, &VerifyButton))
					Client()->ViewLink("https://ger10.ddnet.tw/");
			}
			if(Card(Left, 85, "Analyzer"))
			{
				Slider(g_Config.m_KrxTasAnalyzerSpeed, "Reference hook speed (x100)", 0, 8100);
				static CButtonContainer s_Analyze;
				Body.HSplitTop(20.0f, &Row, &Body);
				if(DoButton_Menu(&s_Analyze, Localize("Analyze replay"), 0, &Row))
					g_Config.m_KrxTasAnalyzerAnalyze = 1;
			}
		}
		if(Card(Right, g_Config.m_KrxPredictionAdvancedSettings ? 225.0f : 125.0f, "Settings", "https://krxclient.gitbook.io/docs/features/settings"))
		{
			Check(g_Config.m_KrxPredictionTeleports, "Teleport prediction", false, "Enables global teleport support, when disabled teles are treated like freeze");
			Check(g_Config.m_KrxPredictionAdvancedSettings, "Advanced settings", false, "Shows advanced prediction settings");
			if(g_Config.m_KrxPredictionAdvancedSettings)
			{
				Check(g_Config.m_KrxPredictionDeathTile, "Death tile prediction", true, "Enables global death tile support, when disabled death tile isn't predicted by client");
				Check(g_Config.m_KrxPredictionHeart, "Heart tile prediction", true, "Enables global heart tile support, disable when heart tile doesn't freeze");
				Check(g_Config.m_KrxPredictionMoveRestriction, "Move restrictions prediction", true, "Recommended for speed: OFF | When off removes predicting the stopper tiles");
				Check(g_Config.m_KrxPredictionPlayers, "Player loop", true, "Recommended for speed: OFF | When off removes checking player collisions");
				LogSlider(g_Config.m_ClPredictionMargin, "Prediction margin", 20, 300, true, "Minimum 20 margin is required for bots to work properly");
			}
			LogSlider(g_Config.m_KrxBalanceBotOffset, "Balance Bot Offset", 1, 10);
			LogSlider(g_Config.m_KrxHookNearestFov, "Hook Nearest Fov", 1, 360);
		}
		const bool RpcChanged = Kernel()->RequestInterface<IDiscord>()->NeedsRestart(g_Config.m_KrxDiscordRpcId, g_Config.m_KrxDiscordRpcCustom);
		const float RpcHeight = g_Config.m_KrxDiscordRpc ? (RpcChanged ? 110.0f : 90.0f) + (g_Config.m_KrxDiscordRpcId == 3 ? 25.0f : 0.0f) : 65.0f;
		if(Card(Right, RpcHeight, "Discord RPC"))
		{
			Check(g_Config.m_KrxDiscordRpc, "Enable", false, "Enables Discord RPC");
			if(g_Config.m_KrxDiscordRpc)
			{
				Body.HSplitTop(5.0f, nullptr, &Body);
				const char *apRpcIds[] = {"KRX", "DDNet", "TClient", "Custom"};
				Choice(g_Config.m_KrxDiscordRpcId, "", apRpcIds, 4, 6);
				if(g_Config.m_KrxDiscordRpcId == 3)
				{
					Body.HSplitTop(5.0f, nullptr, &Body);
					Text(g_Config.m_KrxDiscordRpcCustom, sizeof(g_Config.m_KrxDiscordRpcCustom), "", 2, "Enter Custom RPC ID");
				}
				if(RpcChanged)
				{
					Body.HSplitTop(5.0f, nullptr, &Body);
					Body.HSplitTop(20.0f, &Row, &Body);
					CUIRect Restart;
					Row.VSplitRight(100.0f, &Row, &Restart);
					Ui()->DoLabel(&Row, Localize("You must restart the game for all settings to take effect."), 14.0f, TEXTALIGN_ML);
					static CButtonContainer s_RestartRpc;
					if(DoButton_Menu(&s_RestartRpc, Localize("Restart"), 0, &Restart))
					{
						if(Client()->State() == IClient::STATE_ONLINE || GameClient()->Editor()->HasUnsavedData())
							m_Popup = POPUP_RESTART;
						else
							Client()->Restart();
					}
				}
			}
		}
	}
	Scroll.End();
}
