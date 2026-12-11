#include "hud.h"
#include "modlist.h"

#include <engine/graphics.h>
#include <engine/shared/config.h>
#include <engine/textrender.h>

#include <game/client/gameclient.h>
#include <game/client/ui_rect.h>
#include <game/localization.h>

#include <algorithm>

void CNullHud::OnNewSnapshot()
{
	m_ModDetected = false;
	for(int Id = 0; Id < MAX_CLIENTS; ++Id)
	{
		if(Id == GameClient()->m_aLocalIds[0] || Id == GameClient()->m_aLocalIds[1])
			continue;
		const auto &Player = GameClient()->m_aClients[Id];
		if(Player.m_Active && NullListedModerator(Player.m_aName))
		{
			m_ModDetected = true;
			break;
		}
	}
}

bool CNullHud::ModDetected() const
{
	return g_Config.m_NullModDetector && m_ModDetected && Client()->State() == IClient::STATE_ONLINE;
}

bool CNullHud::SuspendAvoid() const
{
	return ModDetected() && g_Config.m_NullModDetectorDisableAvoid;
}

void CNullHud::OnRender()
{
	if(ModDetected() && g_Config.m_NullModDetectorWarning)
	{
		Graphics()->MapScreenToSize(300.0f * Graphics()->ScreenAspect(), 300.0f);
		TextRender()->TextColor(1.0f, 0.25f, 0.15f, 1.0f);
		TextRender()->Text(8.0f, 8.0f, 20.0f, "MOD DETECTED", -1.0f);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
	}
	if(!g_Config.m_NullHud)
		return;
	if(Client()->State() != IClient::STATE_ONLINE)
		return;
	// The TAS editor and Hands-off have their own minimal HUD; hide the corner feature list while active.
	if(GameClient()->m_NullTas.Editing() || GameClient()->m_FlyMode.HandsOffActive())
		return;

	struct SEntry
	{
		const char *m_pLabel;
		bool m_On;
	};
	const SEntry aAll[] = {
		{Localize("Never die"), g_Config.m_NullGodMode != 0},
		{Localize("Never die (dummy)"), g_Config.m_NullGodModeDummy != 0},
		{Localize("Serial killer"), g_Config.m_NullSerialKiller != 0},
		{Localize("Serial killer (dummy)"), g_Config.m_NullSerialKillerDummy != 0},
		{Localize("Aimbot"), g_Config.m_NullAimbot != 0},
		{Localize("Fly mode"), g_Config.m_NullFlyMode != 0},
		{Localize("Fake aim"), g_Config.m_NullFakeAim != 0},
	};
	constexpr int MAX_ENTRIES = (int)(sizeof(aAll) / sizeof(aAll[0]));
	const bool ShowOff = g_Config.m_NullHudShowOff != 0;

	// With "show off" cleared the panel carries only the active features, so it disappears
	// entirely when nothing is on - the quiet default. With it set every feature is listed
	// and the idle ones are dimmed.
	const SEntry *apShow[MAX_ENTRIES];
	int Num = 0;
	for(const SEntry &Entry : aAll)
	{
		if(Entry.m_On || ShowOff)
			apShow[Num++] = &Entry;
	}
	if(Num == 0)
		return;

	const float Scale = std::clamp(g_Config.m_NullHudSize, 30, 250) / 100.0f;

	// Our own screen, sized the way the game HUD sizes its own: 300 tall, width by aspect.
	const float ScreenW = 300.0f * Graphics()->ScreenAspect();
	const float ScreenH = 300.0f;
	Graphics()->MapScreenToSize(ScreenW, ScreenH);

	const float Font = 6.5f * Scale;
	const float Pad = 4.5f * Scale;
	const float RowH = Font + 3.5f * Scale;
	const float DotSide = 3.4f * Scale;
	const float DotGap = 3.5f * Scale;
	const float Margin = 6.0f * Scale;

	float MaxTextW = 0.0f;
	for(int i = 0; i < Num; i++)
		MaxTextW = std::max(MaxTextW, TextRender()->TextWidth(Font, apShow[i]->m_pLabel));

	const float PanelW = Pad + DotSide + DotGap + MaxTextW + Pad;
	const float PanelH = Pad + Num * RowH + (Pad - 1.5f * Scale);

	// Where the panel sits, from the menu: the four corners, and the two vertically-centred
	// sides. Bottom rows leave the game HUD's own bottom strip a little clearance.
	const int Pos = std::clamp(g_Config.m_NullHudPos, 0, 5);
	const bool Right = Pos == 1 || Pos == 3 || Pos == 5;
	const bool Bottom = Pos == 2 || Pos == 3;
	const bool Middle = Pos == 4 || Pos == 5;
	CUIRect Panel;
	Panel.x = Right ? ScreenW - Margin - PanelW : Margin;
	Panel.y = Middle ? (ScreenH - PanelH) * 0.5f : (Bottom ? ScreenH - Margin - PanelH : Margin);
	if(!Right && !Bottom && !Middle && ModDetected() && g_Config.m_NullModDetectorWarning)
		Panel.y = std::max(Panel.y, 34.0f);
	Panel.w = PanelW;
	Panel.h = PanelH;

	Panel.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.38f), IGraphics::CORNER_ALL, 3.0f * Scale);

	for(int i = 0; i < Num; i++)
	{
		const bool On = apShow[i]->m_On;
		const float RowY = Panel.y + Pad + i * RowH;

		CUIRect Dot;
		Dot.x = Panel.x + Pad;
		Dot.y = RowY + (Font - DotSide) * 0.5f;
		Dot.w = DotSide;
		Dot.h = DotSide;
		Dot.Draw(On ? ColorRGBA(0.30f, 0.95f, 0.55f, 0.95f) : ColorRGBA(0.65f, 0.65f, 0.65f, 0.45f),
			IGraphics::CORNER_ALL, DotSide * 0.5f);

		TextRender()->TextColor(On ? ColorRGBA(1.0f, 1.0f, 1.0f, 0.92f) : ColorRGBA(1.0f, 1.0f, 1.0f, 0.38f));
		TextRender()->Text(Panel.x + Pad + DotSide + DotGap, RowY, Font, apShow[i]->m_pLabel, -1.0f);
	}
	TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
}
