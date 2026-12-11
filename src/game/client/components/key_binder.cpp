/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#include "key_binder.h"

#include <base/color.h>

#include <engine/font_icons.h>

#include <game/client/components/binds.h>
#include <game/client/gameclient.h>
#include <game/client/ui.h>
#include <game/localization.h>

bool CKeyBinder::OnInput(const IInput::CEvent &Event)
{
	if(!m_TakeKey)
	{
		return false;
	}

	if(Event.m_Flags & IInput::FLAG_RELEASE)
	{
		int ModifierCombination = CBinds::GetModifierMask(Input());
		if(ModifierCombination == CBinds::GetModifierMaskOfKey(Event.m_Key))
		{
			ModifierCombination = KeyModifier::NONE;
		}
		m_Key = {Event.m_Key, ModifierCombination};
		m_TakeKey = false;
	}
	return true;
}

CKeyBinder::CKeyReaderResult CKeyBinder::DoKeyReader(CButtonContainer *pReaderButton, CButtonContainer *pClearButton, const CUIRect *pRect, const CBindSlot &CurrentBind, bool Activate, bool ShowClearButton)
{
	CKeyReaderResult Result = {CurrentBind, false};

	CUIRect KeyReaderButton, ClearButton;
	pRect->HMargin(2.0f, &KeyReaderButton);
	int ClearButtonResult = 0;
	if(ShowClearButton && CurrentBind.m_Key != KEY_UNKNOWN)
	{
		KeyReaderButton.VSplitRight(KeyReaderButton.h, &KeyReaderButton, &ClearButton);
		KeyReaderButton.VSplitRight(3.0f, &KeyReaderButton, nullptr);
		ClearButtonResult = Ui()->DoButton_FontIcon(pClearButton, FontIcon::TRASH, 0,
			&ClearButton, BUTTONFLAG_LEFT, IGraphics::CORNER_ALL, true,
			ColorRGBA(1.0f, 1.0f, 1.0f, 0.28f * Ui()->ButtonColorMul(pClearButton)));
	}

	const int ButtonResult = Ui()->DoButtonLogic(pReaderButton, 0, &KeyReaderButton, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT);
	if(ButtonResult == 1 || Activate)
	{
		m_pKeyReaderId = pReaderButton;
		m_TakeKey = true;
		m_Key = std::nullopt;
	}
	else if(ButtonResult == 2 || ClearButtonResult != 0)
	{
		Result.m_Bind = CBindSlot(KEY_UNKNOWN, KeyModifier::NONE);
	}

	if(m_pKeyReaderId == pReaderButton && m_Key.has_value())
	{
		if(m_Key.value().m_Key == KEY_ESCAPE)
		{
			Result.m_Aborted = true;
		}
		else
		{
			Result.m_Bind = m_Key.value();
		}
		m_pKeyReaderId = nullptr;
		m_Key = std::nullopt;
		Ui()->SetActiveItem(nullptr);
	}

	char aBuf[64];
	const bool TakingKey = m_pKeyReaderId == pReaderButton && m_TakeKey;
	const bool Unbound = Result.m_Bind.m_Key == KEY_UNKNOWN;
	if(TakingKey)
	{
		str_copy(aBuf, Localize("Press a key…"));
	}
	else if(Unbound)
	{
		str_copy(aBuf, Localize("Unbound"));
	}
	else
	{
		GameClient()->m_Binds.GetKeyBindName(Result.m_Bind.m_Key, Result.m_Bind.m_ModifierMask, aBuf, sizeof(aBuf));
	}

	const float Opacity = Unbound ? 0.16f : 0.28f;
	const ColorRGBA Color = TakingKey ? ColorRGBA(0.25f, 0.80f, 0.45f, 0.35f) :
					    ColorRGBA(1.0f, 1.0f, 1.0f, Opacity * Ui()->ButtonColorMul(pReaderButton));
	KeyReaderButton.Draw(Color, IGraphics::CORNER_ALL, 5.0f);
	CUIRect Label;
	KeyReaderButton.VMargin(5.0f, &Label);
	SLabelProperties Props;
	Props.m_MaxWidth = Label.w;
	if(Unbound && !TakingKey)
		Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.65f));
	Ui()->DoLabel(&Label, aBuf, Label.h * CUi::ms_FontmodHeight, TEXTALIGN_MC, Props);

	return Result;
}

bool CKeyBinder::IsActive() const
{
	return m_TakeKey;
}

bool CKeyBinder::AbortPendingKey()
{
	if(m_pKeyReaderId == nullptr)
		return false;
	m_Key = CBindSlot(KEY_ESCAPE, KeyModifier::NONE);
	m_TakeKey = false;
	return true;
}
