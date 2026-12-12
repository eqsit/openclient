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

	// Hotkey rows remember modifiers at press time. Releasing Ctrl
	// before the letter must not turn a shortcut into a bare Ctrl bind.
	const int Modifier = CBinds::GetModifierMaskOfKey(Event.m_Key);
	if(m_CaptureChord && !m_Key && (Event.m_Flags & IInput::FLAG_PRESS) &&
		!(Event.m_Flags & IInput::FLAG_REPEAT) && Modifier == KeyModifier::NONE)
		m_Key = {Event.m_Key, Event.m_ModifierMask};

	if(Event.m_Flags & IInput::FLAG_RELEASE)
	{
		if(m_Key && Event.m_Key != m_Key->m_Key && Event.m_Key != KEY_ESCAPE)
			return true;
		if(!m_Key || Event.m_Key == KEY_ESCAPE)
			m_Key = {Event.m_Key, Event.m_ModifierMask & ~Modifier};
		m_TakeKey = false;
	}
	return true;
}

CKeyBinder::CKeyReaderResult CKeyBinder::DoKeyReader(CButtonContainer *pReaderButton, CButtonContainer *pClearButton, const CUIRect *pRect, const CBindSlot &CurrentBind, bool Activate, bool ShowClearButton)
{
	CKeyReaderResult Result = {CurrentBind, false};

	CUIRect KeyReaderButton, ClearButton;
	// Standalone hotkey rows use the full KRX button. Keep the inset
	// reader and separate clear icon for the existing controls editor.
	KeyReaderButton = *pRect;
	if(ShowClearButton)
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
		m_CaptureChord = !ShowClearButton;
		m_Key = std::nullopt;
	}
	else if(ButtonResult == 2 || ClearButtonResult != 0)
	{
		Result.m_Bind = CBindSlot(KEY_UNKNOWN, KeyModifier::NONE);
	}

	if(m_pKeyReaderId == pReaderButton && !m_TakeKey && m_Key.has_value())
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
		aBuf[0] = '\0';
	}
	else
	{
		GameClient()->m_Binds.GetKeyBindName(Result.m_Bind.m_Key, Result.m_Bind.m_ModifierMask, aBuf, sizeof(aBuf));
	}

	const float Opacity = !ShowClearButton ? 0.5f : (Unbound ? 0.16f : 0.28f);
	const ColorRGBA CaptureColor = ShowClearButton ? ColorRGBA(0.25f, 0.80f, 0.45f, 0.35f) : ColorRGBA(0.0f, 1.0f, 0.0f, 0.4f);
	const ColorRGBA Color = TakingKey ? CaptureColor :
					    ColorRGBA(1.0f, 1.0f, 1.0f, Opacity * Ui()->ButtonColorMul(pReaderButton));
	KeyReaderButton.Draw(Color, IGraphics::CORNER_ALL, 5.0f);
	CUIRect Label;
	if(ShowClearButton)
		KeyReaderButton.VMargin(5.0f, &Label);
	else
		KeyReaderButton.HMargin(1.0f, &Label);
	SLabelProperties Props;
	Props.m_MaxWidth = Label.w;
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
