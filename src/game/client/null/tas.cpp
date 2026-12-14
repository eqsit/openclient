#include "tas.h"
#include "authorized_input.h"

#include <base/bytes.h>
#include <base/io.h>
#include <base/math.h>
#include <base/mem.h>
#include <base/str.h>

#include <algorithm>
#include <cmath>

#include <engine/graphics.h>
#include <engine/shared/client_profile.h>
#include <engine/client/keyboard.h>
#include <engine/keys.h>
#include <engine/shared/config.h>
#include <engine/storage.h>
#include <engine/textrender.h>

#include <generated/client_data.h>

#include <game/client/animstate.h>
#include <game/client/laser_data.h>
#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>
#include <game/client/render.h>
#include <game/client/ui_scrollregion.h>
#include <game/localization.h>
#include <game/collision.h>
#include <game/gamecore.h>
#include <game/mapitems.h>

#include "auth.h"

// The on-disk format. A tiny fixed header, then one fixed record per tick. Written field
// by field as 32-bit values rather than as a raw struct, so the file does not depend on
// this compiler's padding and a future field can be appended behind a version bump.
static const unsigned char TAS_MAGIC[4] = {'N', 'T', 'A', 'S'};
// Version 2 added the map name and the weapon set after the start position; version 1 files
// (start + count + frames) still load, with those fields defaulted.
static const int32_t TAS_VERSION = 3;

void CNullTas::OnReset()
{
	// Deliberately does NOT drop the recording. A map change or a reconnect resets
	// components, and losing a run the player just recorded to that would be its own bug -
	// the buffer is the document, and a document survives a reconnect. Only the live state
	// is calmed: a recording or a playback in flight is stopped, the buffer stays.
	// A recording, replay or editor session in flight is stopped - the world it referred
	// to is gone - but the buffer itself, the document, is kept.
	m_State = STATE_IDLE;
	m_Dialog = DIALOG_NONE;
	m_EditorBaseValid = false;
	m_PanelOpen = false;
	m_TabHeld = false;
	m_CoastLeft = 0;
	m_EditAccum = 0.0f;
	m_LastTick = -1000;
}

bool CNullTas::MatchesMap(const char *pName) const
{
	const auto *pMap = GameClient()->Map();
	return !pName[0] || (pMap && pMap->IsLoaded() &&
		(str_comp(pName, pMap->FullName()) == 0 || str_comp(pName, pMap->BaseName()) == 0));
}

int CNullTas::LocalId() const
{
	const int Id = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
	return Id >= 0 && Id < MAX_CLIENTS ? Id : -1;
}

vec2 CNullTas::SelfPos() const
{
	const int Id = LocalId();
	if(Id < 0)
		return vec2(0.0f, 0.0f);
	const CCharacter *pChar = GameClient()->m_PredictedWorld.GetCharacterById(Id);
	if(pChar != nullptr)
		return pChar->m_Pos;
	return GameClient()->m_aClients[Id].m_RenderPos;
}

bool CNullTas::Active() const
{
	// Unlocked, online, and not merely spectating. The tab being hidden is the reveal
	// gate; this is the runtime gate that keeps it inert until it is switched on. TAS is
	// Elite, so the sealed FEATURE_TAS bit is what actually admits it.
	return OpenKrx::NullProfileActive() && g_Config.m_NullTasEnabled &&
	       GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_TAS) &&
	       Client()->State() == IClient::STATE_ONLINE;
}

void CNullTas::ToggleRecord()
{
	if(m_State == STATE_EDIT)
	{
		ToggleEdit();
		return;
	}
	if(m_State == STATE_RECORDING)
	{
		m_State = STATE_IDLE;
		return;
	}
	// Starting a fresh recording throws the old buffer away - a record is a new take, not
	// an append. Loading a file is how an existing run is brought back.
	m_vFrames.clear();
	++m_Revision;
	m_EditorBaseValid = false;
	m_Playhead = 0;
	m_StartPos = SelfPos();
	m_HasStart = true;
	m_aLoadedName[0] = '\0';
	m_aLoadedMap[0] = '\0';
	if(GameClient()->Map())
		str_copy(m_aLoadedMap, GameClient()->Map()->FullName());
	m_State = STATE_RECORDING;
	m_LastTick = -1000;
}

void CNullTas::TogglePlay()
{
	if(m_State == STATE_EDIT)
	{
		ToggleEdit();
		return;
	}
	// A press while anything is running stops it.
	if(m_State == STATE_PLAYING || m_State == STATE_ARMED || m_State == STATE_PAUSED)
	{
		m_State = STATE_IDLE;
		return;
	}
	if(m_vFrames.empty() || !MatchesMap(m_aLoadedMap))
		return;
	// Not "start now" but "arm": a recorded run only reproduces if the tee begins from the
	// exact state it began from, so the replay waits until the tee is standing on the
	// recorded start - the player walks it there, watching the green marker - and only then
	// does it take over. Starting anywhere else would play the same keys from a different
	// place and diverge on the first hook.
	m_Playhead = 0;
	m_State = STATE_ARMED;
	m_LastTick = -1000;
}

void CNullTas::Pause()
{
	if(m_State == STATE_PLAYING)
		m_State = STATE_PAUSED;
	else if(m_State == STATE_PAUSED)
		m_State = STATE_PLAYING;
}

void CNullTas::Clear()
{
	if(m_State == STATE_EDIT)
	{
		ToggleEdit();
		return;
	}
	m_vFrames.clear();
	++m_Revision;
	m_EditorBaseValid = false;
	m_Playhead = 0;
	m_HasStart = false;
	m_aLoadedName[0] = '\0';
	m_aLoadedMap[0] = '\0';
	m_State = STATE_IDLE;
	m_PanelOpen = false;
	m_TabHeld = false;
	m_CoastLeft = 0;
}

void CNullTas::ToggleEdit()
{
	if(m_Dialog != DIALOG_NONE)
		return;
	if(m_State == STATE_EDIT)
	{
		if(Unsaved())
		{
			m_Dialog = DIALOG_EXIT;
			m_EditSaveInput.Set(m_aLoadedName[0] && !IsAutosave(m_aLoadedName) ? m_aLoadedName : "run");
			m_DialogError = false;
			GameClient()->m_Menus.SetActive(true);
		}
		else
			CloseEdit();
		return;
	}
	if(!Active())
		return;
	m_Dialog = DIALOG_START;
	m_State = STATE_IDLE;
	m_DialogError = false;
	GameClient()->m_Menus.SetActive(true);
}

void CNullTas::CloseEdit()
{
	if(HasData() && m_AutosavedRevision != m_Revision)
		Save("autosave", true); // preserve the latest session without marking it a named save
	m_State = STATE_IDLE;
	m_PanelOpen = m_TabHeld = false;
	m_FireStage = 0;
	m_Dialog = DIALOG_NONE;
	GameClient()->m_Menus.SetActive(false);
}

void CNullTas::RenderDialog(CUIRect View)
{
	if(!DialogActive())
		return;
	CUIRect Box = View;
	Box.VMargin(std::max(0.0f, (Box.w - 480.0f) / 2.0f), &Box);
	Box.HMargin(std::max(0.0f, (Box.h - 420.0f) / 2.0f), &Box);
	Box.Draw(ColorRGBA(0.03f, 0.04f, 0.06f, 0.96f), IGraphics::CORNER_ALL, 10.0f);
	Box.Margin(18.0f, &Box);
	CUIRect Title;
	Box.HSplitTop(28.0f, &Title, &Box);
	Ui()->DoLabel(&Title, Localize(m_Dialog == DIALOG_START || m_Dialog == DIALOG_BROWSE ? "Start TAS editor" : "Save before closing?"), 18.0f, TEXTALIGN_MC);
	Box.HSplitTop(12.0f, nullptr, &Box);
	CUIRect Cancel;
	Box.HSplitBottom(26.0f, &Box, &Cancel);
	static CButtonContainer s_Cancel;
	if(GameClient()->m_Menus.DoButton_Menu(&s_Cancel, Localize("Cancel"), 0, &Cancel) || Ui()->ConsumeHotkey(CUi::HOTKEY_ESCAPE))
	{
		m_Dialog = DIALOG_NONE;
		GameClient()->m_Menus.SetActive(false);
		return;
	}
	if(m_DialogError)
	{
		CUIRect Error;
		Box.HSplitBottom(36.0f, &Box, &Error);
		Ui()->DoLabel(&Error, Localize("Could not open or save this TAS. Check its name and map."), 12.0f, TEXTALIGN_MC);
	}
	const auto Button = [&](CButtonContainer *pId, const char *pText) {
		CUIRect Row;
		Box.HSplitTop(28.0f, &Row, &Box);
		Box.HSplitTop(10.0f, nullptr, &Box);
		return GameClient()->m_Menus.DoButton_Menu(pId, pText, 0, &Row) != 0;
	};
	const auto OpenSaved = [&](const char *pName) {
		STasInfo Info;
		if(!ReadSaveInfo(pName, Info) || !MatchesMap(Info.m_aMap) || !Load(pName))
		{
			m_DialogError = true;
			return;
		}
		m_Playhead = Length();
		BeginEdit(false);
	};
	static CButtonContainer s_New, s_Current, s_Latest, s_Browse, s_Yes, s_No, s_Save;
	if(m_Dialog == DIALOG_START)
	{
		if(Button(&s_New, Localize("New TAS from current position")))
		{
			if(Unsaved() && !Save("autosave", true))
				m_DialogError = true;
			else
				BeginEdit(true);
		}
		if(HasData() && Button(&s_Current, Localize("Continue current TAS")))
		{
			if(!m_EditorBaseValid)
				m_Playhead = Length();
			BeginEdit(false);
		}
		if(Button(&s_Latest, Localize("Continue last autosave")))
			OpenSaved("autosave");
		if(Button(&s_Browse, Localize("Continue a saved TAS")))
		{
			CollectSaveInfos(m_vDialogSaves);
			m_Dialog = DIALOG_BROWSE;
		}
	}
	else if(m_Dialog == DIALOG_EXIT)
	{
		if(Button(&s_Yes, Localize("Yes, save")))
			m_Dialog = DIALOG_SAVE_EXIT;
		if(Button(&s_No, Localize("Close without saving")))
			CloseEdit();
	}
	else if(m_Dialog == DIALOG_SAVE_EXIT)
	{
		CUIRect Name;
		Box.HSplitTop(28.0f, &Name, &Box);
		Ui()->DoEditBox(&m_EditSaveInput, &Name, 14.0f);
		Box.HSplitTop(12.0f, nullptr, &Box);
		if(Button(&s_Save, Localize("Save and close")))
		{
			if(Save(m_aEditSaveName))
				CloseEdit();
			else
				m_DialogError = true;
		}
	}
	else if(m_Dialog == DIALOG_BROWSE)
	{
		CUIRect Search, Refresh;
		Box.HSplitTop(26.0f, &Search, &Box);
		Search.VSplitRight(80.0f, &Search, &Refresh);
		Ui()->DoEditBox(&m_DialogSearchInput, &Search, 12.0f);
		static CButtonContainer s_Refresh;
		if(GameClient()->m_Menus.DoButton_Menu(&s_Refresh, Localize("Refresh"), 0, &Refresh))
			CollectSaveInfos(m_vDialogSaves);
		Box.HSplitTop(10.0f, nullptr, &Box);
		static CScrollRegion s_Scroll;
		s_Scroll.Begin(&Box);
		static std::vector<CButtonContainer> s_vRows;
		s_vRows.resize(m_vDialogSaves.size());
		for(size_t i = 0; i < m_vDialogSaves.size(); ++i)
		{
			const auto &Info = m_vDialogSaves[i];
			if(m_aDialogSearch[0] && !str_utf8_find_nocase(Info.m_aName, m_aDialogSearch))
				continue;
			CUIRect Row;
			Box.HSplitTop(26.0f, &Row, &Box);
			Box.HSplitTop(5.0f, nullptr, &Box);
			if(s_Scroll.AddRect(Row) && GameClient()->m_Menus.DoButton_Menu(&s_vRows[i], Info.m_aName, 0, &Row))
			{
				OpenSaved(Info.m_aName);
				break;
			}
		}
		s_Scroll.End();
	}
}

void CNullTas::BeginEdit(bool Fresh)
{
	const int Id = LocalId();
	const int ResumeWeapon = !Fresh && m_EditorBaseValid ? m_CurWeapon :
		(!Fresh && m_Playhead > 0 && m_Playhead <= Length() ? m_vFrames[m_Playhead - 1].m_Input.m_WantedWeapon - 1 : -1);
	if(!Active() || Id < 0)
		return;
	if(!Fresh && !MatchesMap(m_aLoadedMap))
	{
		m_DialogError = true;
		return;
	}
	if(Fresh || !m_EditorBaseValid)
	{
		if(!m_Sim.Snapshot(GameClient(), Id))
		{
			m_DialogError = true;
			return;
		}
		m_vEditorTuning.assign(GameClient()->GetTuning(0), GameClient()->GetTuning(0) + TuneZone::NUM);
		m_Sim.UseSandboxTuning(m_vEditorTuning.data());
		m_Sim.EnableSandboxWeapons(g_Config.m_NullTasAllWeapons != 0);
		if(Fresh)
		{
			m_vFrames.clear();
			m_aLoadedName[0] = m_aLoadedMap[0] = '\0';
			if(GameClient()->Map())
				str_copy(m_aLoadedMap, GameClient()->Map()->FullName());
			++m_Revision;
			m_StartPos = m_Sim.Char()->m_Pos;
			m_Playhead = 0;
		}
		else if(m_HasStart)
			m_Sim.SetSandboxStart(m_StartPos);
		else
			m_StartPos = m_Sim.Char()->m_Pos;
		m_EditorBaseValid = true;
	}
	// Reopening the current document keeps its base, playhead and chosen weapon.
	m_HasStart = true;
	if(!Fresh)
		m_Playhead = std::clamp(m_Playhead, 0, (int)m_vFrames.size());
	m_EditAccum = 0.0f;
	m_PanelOpen = false;
	m_TabHeld = false;
	m_CoastLeft = 0;
	m_CurWeapon = ResumeWeapon >= 0 && ResumeWeapon < WEAPON_NINJA ? ResumeWeapon :
		(m_Sim.Char() != nullptr ? m_Sim.Char()->GetActiveWeapon() : WEAPON_GUN);
	m_FireSeq = 0;
	m_FireStage = 0;
	m_BoostHeld = false;
	// Ask the server to send the whole map's entities, so distant pickups and doors are there to
	// build against. It arrives a moment later, so it also helps the next open on a big map.
	GameClient()->m_Chat.SendChatQueued("/showall 1");
	m_State = STATE_EDIT;
	m_Dialog = DIALOG_NONE;
	GameClient()->m_Menus.SetActive(false);
	Reseek();
}

void CNullTas::Reseek()
{
	m_Sim.Rewind();
	const int To = std::min(m_Playhead, (int)m_vFrames.size());
	for(int i = 0; i < To; i++)
	{
		if(!m_Sim.Step(&m_vFrames[i].m_Input))
			break;
	}
	if(m_Sim.Char() != nullptr)
	{
		m_SimPos = m_Sim.Char()->m_Pos;
		m_Interp = 1.0f;
		m_RenderPos = m_SimPos;
		// Resync the fire state to the tick we landed on, or resuming drifts:
		//  - the fire counter must continue from the frame the sim last replayed, so the next
		//    fed input carries NO press delta (a mismatch here was the phantom auto-fire after
		//    rewinding to before a shot);
		//  - the fire stage resets, so no half-finished shot from before the seek fires here;
		//  - and the counter is rounded to an EVEN (released) value: landing on a tick that was
		//    recorded mid-press left it odd, i.e. fire HELD, and a full-auto weapon then fired on
		//    its own every tick once time resumed. Even = released, so it never fires by itself.
		m_FireSeq = To > 0 ? m_vFrames[To - 1].m_Input.m_Fire : 0;
		m_FireSeq += (m_FireSeq & 1);
		m_FireStage = 0;
		// The weapon in your hand does NOT change when you rewind: keep m_CurWeapon and put it back
		// on the sim tee (if it owns it), so seeking to inspect a moment never swaps your weapon.
		// Only if the run here genuinely lacks that weapon do we fall back to what it does hold.
		if(m_CurWeapon != WEAPON_NINJA && m_Sim.Char()->GetWeaponGot(m_CurWeapon))
			m_Sim.Char()->SelectSandboxWeapon(m_CurWeapon);
		else
			m_CurWeapon = m_Sim.Char()->GetActiveWeapon();
		// Now build the render snapshot, AFTER the weapon is settled, so the tee shows the weapon
		// you are holding. A seek is a jump, not motion, so both states are this tick (no interp).
		m_RenderCur = m_RenderPrev = BuildSnap();
	}
}

void CNullTas::AdvanceRecord(const CNetObj_PlayerInput &Input)
{
	if(m_State != STATE_EDIT || m_Sim.Char() == nullptr)
		return;
	// This tick's input becomes a new frame at the playhead. Recording into the middle of a
	// run drops whatever followed - a fresh take from here replaces the old continuation,
	// which is what "rewind and try again" means. The stored position is where the tee stood
	// as the tick began, so the drawn path lines the frames up with the ticks.
	SFrame Frame;
	Frame.m_Input = Input;
	Frame.m_Pos = m_Sim.Char()->m_Pos;
	if(m_Playhead < (int)m_vFrames.size())
		m_vFrames.resize(m_Playhead);
	m_vFrames.push_back(Frame);
	++m_Revision;
	m_RenderPrev = m_RenderCur; // the tick we are leaving becomes the interpolation start
	if(!m_Sim.Step(&Frame.m_Input))
		return;
	m_Playhead++;
	if(m_Sim.Char() != nullptr)
	{
		m_SimPos = m_Sim.Char()->m_Pos;
		if(!m_vFrames.empty())
			m_vFrames.back().m_Frozen = m_Sim.Frozen(); // for the path colour and the freeze warning
		m_RenderCur = BuildSnap(); // the tick we arrived at
	}
}

void CNullTas::ScrubTo(int Playhead)
{
	if(m_State != STATE_EDIT)
		return;
	// A pure seek through frames that already exist: no recording, so scrubbing back to
	// inspect a moment and then forward again leaves the run untouched until you drive.
	m_Playhead = std::clamp(Playhead, 0, (int)m_vFrames.size());
	Reseek();
	// A seek ends motion: after you rewind and let go, the editor sits FROZEN on that tick until
	// you drive again - it does not keep coasting from whatever it was doing before the jump.
	m_CoastLeft = 0;
	m_EditAccum = 0.0f;
}

void CNullTas::IdleServerInput(CNetObj_PlayerInput &Input, const CNetObj_PlayerInput &Last)
{
	Input.m_Direction = Input.m_Jump = Input.m_Hook = 0;
	Input.m_Fire = (Last.m_Fire + (Last.m_Fire & 1)) & INPUT_STATE_MASK;
	Input.m_NextWeapon = Last.m_NextWeapon;
	Input.m_PrevWeapon = Last.m_PrevWeapon;
	Input.m_WantedWeapon = 0;
}

void CNullTas::OverrideInput(CNetObj_PlayerInput *pInput, int Dummy)
{
	// The steered tee only, for now. Driving a recorded run onto the dummy at the same
	// time is the multi-tee work the reference tools defer, and so do we.
	if(Dummy != g_Config.m_ClDummy || !Active())
		return;
	CNullAuthorizedInput<CNullAuth::FEATURE_TAS> AuthorizedInput(GameClient()->m_NullAuth, pInput);

	// Layer 3+4: 0 past the TAS gate on a real armed session; non-zero and poison-feeding if
	// Active() was patched to override input unarmed, so the replayed aim below drifts once
	// Bias()'s delay elapses and a cracked playback quietly desyncs from the recorded run.
	GameClient()->m_NullAuth.Feed(GameClient()->m_NullAuth.GateWord(CNullAuth::FEATURE_TAS));
	// Redundant .text self-integrity into the poison from this crown jewel too (see aimbot/god mode).
#if !NULL_OPEN_SOURCE
	GameClient()->m_NullAuth.Feed(::null_guard::CodeIntegrityWord());
#endif
	// Decoy: a per-feature "unlock" bool nothing sets - flipping it unlocks nothing and primes the
	// poison on an unarmed session. Spreads the honeypot into this file too.
	static volatile bool s_TasUnlocked = false;
	GameClient()->m_NullAuth.DecoyTrip(s_TasUnlocked);

	const int Tick = Client()->PredGameTick(g_Config.m_ClDummy);
	const bool NewTick = Tick != m_LastTick;

	if(m_State == STATE_EDIT)
	{
		// The real tee stands completely idle on the server while the run is built in the
		// sandbox: movement, jump, hook AND the fire/weapon counters are held at rest, so
		// nothing the player does to drive or fire the sandbox leaks onto the tee the server
		// sees (that leak was firing the real tee and spraying muzzle effects at its position).
		IdleServerInput(*pInput, GameClient()->m_Controls.m_aLastData[Dummy]);
		if(NewTick)
			m_LastTick = Tick;
		return;
	}

	if(!NewTick && Replaying())
	{
		*pInput = m_LastReplayPacket;
		return;
	}

	if(m_State == STATE_RECORDING)
	{
		if(NewTick)
		{
			SFrame Frame;
			Frame.m_Input = *pInput;
			Frame.m_Pos = SelfPos();
			m_vFrames.push_back(Frame);
			++m_Revision;
		}
	}
	else if(m_State == STATE_ARMED)
	{
		// Auto-align to the recorded start, then begin. The player brings the tee near the green
		// marker (onto the right ledge, roughly the right spot); from there this walks it onto
		// the exact start X with a/d and starts the instant it is lined up and settled. Only the
		// left/right key is driven - jump and hook stay the player's, so they can still climb
		// into position - and it starts only when the tee is on the start's ledge, on the mark,
		// and nearly stopped, so a replay begins from exactly the recorded state and never
		// desyncs on the first tick.
		// Tighter than before, and it settles the tee ACTIVELY instead of waiting on friction. The old
		// tolerances (1.5u of X, 0.6 of speed) let a replay begin a fraction off the recorded start
		// with a little speed still in it, and on a long run that fraction compounds into a death that
		// was never in the recording ("milimlik fark, sonra ölüyor"). So the mark is tight, and once on
		// it the residual sideways speed is counter-strafed away rather than coasted off - which also
		// stops the tee drifting back off the mark the instant the key is released.
		constexpr float ALIGN_X = 0.5f; // how close in X counts as lined up (units)
		constexpr float ALIGN_SPEED = 0.15f; // how near a standstill the whole velocity must be to start
		constexpr float ALIGN_VERT = 40.0f; // must be on the start's ledge first, so it never aligns on the wrong floor
		const int Id = LocalId();
		const CCharacter *pChar = Id >= 0 ? GameClient()->m_PredictedWorld.GetCharacterById(Id) : nullptr;
		if(pChar != nullptr && m_HasStart)
		{
			const float Dx = m_StartPos.x - pChar->m_Pos.x;
			const float Dy = absolute(m_StartPos.y - pChar->m_Pos.y);
			const float Vx = pChar->Core()->m_Vel.x;
			if(Dy <= ALIGN_VERT)
			{
				if(absolute(Dx) > ALIGN_X)
				{
					pInput->m_Direction = Dx > 0.0f ? 1 : -1; // walk onto the start X
				}
				else if(absolute(Vx) > ALIGN_SPEED)
				{
					// On the mark but still sliding: press against the drift to kill it now, so it
					// comes to rest ON the mark rather than coasting past it and having to walk back.
					pInput->m_Direction = Vx > 0.0f ? -1 : 1;
				}
				else
				{
					pInput->m_Direction = 0;
					if(length(pChar->Core()->m_Vel) <= ALIGN_SPEED)
					{
						m_State = STATE_PLAYING;
						m_Playhead = 0;
					}
				}
			}
		}
		m_LastReplayPacket = *pInput;
		m_LastTick = Tick;
		return;
	}
	else if(m_State == STATE_PLAYING)
	{
		if(m_Playhead >= (int)m_vFrames.size())
		{
			// The run is done. Loop it, or stop and hand the keys back.
			if(g_Config.m_NullTasAutoReplay && !m_vFrames.empty())
				m_Playhead = 0;
			else
				m_State = STATE_IDLE;
		}

		if(m_State == STATE_PLAYING && m_Playhead < (int)m_vFrames.size())
		{
			const SFrame &Frame = m_vFrames[m_Playhead];
			// The steady fields are written whole - they ARE the state that tick.
			pInput->m_Direction = Frame.m_Input.m_Direction;
			pInput->m_Jump = Frame.m_Input.m_Jump;
			pInput->m_Hook = Frame.m_Input.m_Hook;
			// 0 on a paid session (frame-perfect replay); the delayed drift on a patched-unarmed
			// one, so the recorded aim wanders and the run desyncs without a line to blame near it.
			const float Tb = GameClient()->m_NullAuth.Bias();
			pInput->m_TargetX = Frame.m_Input.m_TargetX + (int)(Tb * 100.0f);
			pInput->m_TargetY = Frame.m_Input.m_TargetY - (int)(Tb * 100.0f);
			pInput->m_WantedWeapon = Frame.m_Input.m_WantedWeapon;

			// The counters are replayed as DIFFERENCES, not absolute values. The server
			// reads the step between one input and the next as presses, so writing the
			// recorded absolute counter would fire a burst on the first tick (the jump from
			// the live value to the recorded one) and nothing afterwards. Adding the same
			// per-tick step the recording made reproduces the presses on a counter that
			// stays continuous. Once per tick, or a step would be counted several times.
			if(NewTick && m_Playhead > 0)
			{
				const SFrame &Prev = m_vFrames[m_Playhead - 1];
				pInput->m_Fire += Frame.m_Input.m_Fire - Prev.m_Input.m_Fire;
				pInput->m_NextWeapon += Frame.m_Input.m_NextWeapon - Prev.m_Input.m_NextWeapon;
				pInput->m_PrevWeapon += Frame.m_Input.m_PrevWeapon - Prev.m_Input.m_PrevWeapon;
			}

			if(NewTick)
				m_Playhead++;
		}
	}
	else if(m_State == STATE_PAUSED)
		IdleServerInput(*pInput, GameClient()->m_Controls.m_aLastData[Dummy]);

	if(NewTick)
	{
		m_LastReplayPacket = *pInput;
		m_LastTick = Tick;
	}
}

void CNullTas::ComputeRace(int *pStartFrame, int *pFinishFrame) const
{
	int StartFrame = -1, FinishFrame = -1;
	const CCollision *pCol = GameClient() != nullptr ? GameClient()->Collision() : nullptr;
	if(pCol != nullptr)
	{
		for(int i = 0; i < (int)m_vFrames.size(); i++)
		{
			const int MapIndex = pCol->GetPureMapIndex(m_vFrames[i].m_Pos);
			if(MapIndex < 0)
				continue;
			const int Tile = pCol->GetTileIndex(MapIndex);
			const int Front = pCol->GetFrontTileIndex(MapIndex);
			if(StartFrame < 0 && (Tile == TILE_START || Front == TILE_START))
				StartFrame = i;
			if((Tile == TILE_FINISH || Front == TILE_FINISH) && i >= (StartFrame < 0 ? 0 : StartFrame))
			{
				FinishFrame = i;
				break;
			}
		}
	}
	if(pStartFrame != nullptr)
		*pStartFrame = StartFrame;
	if(pFinishFrame != nullptr)
		*pFinishFrame = FinishFrame;
}

bool CNullTas::Save(const char *pName, bool Automatic)
{
	if(m_vFrames.empty() || pName == nullptr || pName[0] == '\0')
		return false;
	if(str_find(pName, "/") || str_find(pName, "\\") || str_find(pName, ":") || (!Automatic && IsAutosave(pName)))
		return false;

	Storage()->CreateFolder("tas", IStorage::TYPE_SAVE);
	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "tas/%s.tas", pName);
	char aTemporary[IO_MAX_PATH_LENGTH];
	str_format(aTemporary, sizeof(aTemporary), "%s.tmp", aPath);

	IOHANDLE File = Storage()->OpenFile(aTemporary, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return false;

	bool Complete = true;
	const auto Write = [&](const void *pData, unsigned Size) {
		Complete = Complete && io_write(File, pData, Size) == Size;
	};
	const auto WriteI32 = [&](int32_t Value) {
		unsigned char aBuf[4];
		uint_to_bytes_be(aBuf, (unsigned)Value);
		Write(aBuf, sizeof(aBuf));
	};

	Write(TAS_MAGIC, sizeof(TAS_MAGIC));
	WriteI32(TAS_VERSION);
	WriteI32((int32_t)round_to_int(m_StartPos.x));
	WriteI32((int32_t)round_to_int(m_StartPos.y));
	// v2: the map this run was built on (so a playback can tell it is on the right one) and
	// whether the sandbox had every weapon (so the run's weapon context can be restored).
	const char *pMap = m_aLoadedMap[0] ? m_aLoadedMap : GameClient()->Map()->FullName();
	const int32_t MapLen = (int32_t)str_length(pMap);
	WriteI32(MapLen);
	if(MapLen > 0)
		Write(pMap, MapLen);
	WriteI32(g_Config.m_NullTasAllWeapons);
	// v3: where the run crosses the start and finish lines, so a completed run can show its race
	// time in the list without the reading side needing this map's collision.
	int StartFrame = -1, FinishFrame = -1;
	ComputeRace(&StartFrame, &FinishFrame);
	WriteI32(StartFrame);
	WriteI32(FinishFrame);
	WriteI32((int32_t)m_vFrames.size());
	for(const SFrame &Frame : m_vFrames)
	{
		// Keep the v3 field order and big-endian representation.
		const auto &Input = Frame.m_Input;
		const int32_t aValues[] = {
			Input.m_Direction, Input.m_TargetX, Input.m_TargetY, Input.m_Jump,
			Input.m_Fire, Input.m_Hook, Input.m_PlayerFlags, Input.m_WantedWeapon,
			Input.m_NextWeapon, Input.m_PrevWeapon, round_to_int(Frame.m_Pos.x), round_to_int(Frame.m_Pos.y)};
		unsigned char aFrame[sizeof(aValues)];
		for(size_t i = 0; i < std::size(aValues); ++i)
			uint_to_bytes_be(aFrame + 4 * i, (unsigned)aValues[i]);
		Write(aFrame, sizeof(aFrame));
		if(!Complete)
			break;
	}
	const bool Ok = Complete && io_error(File) == 0;
	const int CloseResult = io_close(File);
	if(!Ok || CloseResult != 0 || !Storage()->RenameFile(aTemporary, aPath, IStorage::TYPE_SAVE))
	{
		Storage()->RemoveFile(aTemporary, IStorage::TYPE_SAVE);
		return false;
	}
	if(Automatic)
		m_AutosavedRevision = m_Revision;
	else
	{
		str_copy(m_aLoadedName, pName, sizeof(m_aLoadedName));
		m_SavedRevision = m_Revision;
	}
	++m_FilesRevision;
	return true;
}

bool CNullTas::Load(const char *pName)
{
	if(pName == nullptr || !pName[0] || str_find(pName, "/") || str_find(pName, "\\") || str_find(pName, ":"))
		return false;

	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "tas/%s.tas", pName);
	IOHANDLE File = Storage()->OpenFile(aPath, IOFLAG_READ, IStorage::TYPE_ALL);
	if(!File)
		return false;

	const int64_t FileSize = io_length(File);
	bool Ok = true;
	const auto ReadI32 = [&](int32_t &Out) {
		unsigned char aBuf[4];
		if(io_read(File, aBuf, sizeof(aBuf)) != sizeof(aBuf))
		{
			Ok = false;
			return;
		}
		Out = (int32_t)bytes_be_to_uint(aBuf);
	};

	unsigned char aMagic[4];
	if(io_read(File, aMagic, sizeof(aMagic)) != sizeof(aMagic) || mem_comp(aMagic, TAS_MAGIC, sizeof(TAS_MAGIC)) != 0)
	{
		io_close(File);
		return false;
	}
	int32_t Version = 0, StartX = 0, StartY = 0, Count = 0, AllWeapons = 0;
	ReadI32(Version);
	if(!Ok || Version < 1 || Version > TAS_VERSION)
	{
		io_close(File);
		return false;
	}
	ReadI32(StartX);
	ReadI32(StartY);
	char aLoadedMap[sizeof(m_aLoadedMap)] = "";
	if(Version >= 2)
	{
		int32_t MapLen = 0;
		ReadI32(MapLen);
		if(!Ok || MapLen < 0 || MapLen > (int32_t)sizeof(aLoadedMap) - 1)
		{
			io_close(File);
			return false;
		}
		if(MapLen > 0 && io_read(File, aLoadedMap, MapLen) != (unsigned)MapLen)
		{
			io_close(File);
			return false;
		}
		aLoadedMap[MapLen] = '\0';
		ReadI32(AllWeapons);
	}
	if(Version >= 3)
	{
		// The baked-in race start/finish frames: read past them (the editor recomputes on save).
		int32_t StartFrame = 0, FinishFrame = 0;
		ReadI32(StartFrame);
		ReadI32(FinishFrame);
	}
	ReadI32(Count);
	const int64_t FrameOffset = io_tell(File);
	if(!Ok || Count < 0 || Count > 5000000 || FrameOffset < 0 ||
		FileSize - FrameOffset < static_cast<int64_t>(Count) * 12 * static_cast<int64_t>(sizeof(int32_t)))
	{
		io_close(File);
		return false;
	}

	std::vector<SFrame> vLoaded;
	vLoaded.reserve(Count);
	for(int i = 0; i < Count && Ok; i++)
	{
		SFrame Frame;
		mem_zero(&Frame.m_Input, sizeof(Frame.m_Input));
		int32_t px = 0, py = 0;
		ReadI32(Frame.m_Input.m_Direction);
		ReadI32(Frame.m_Input.m_TargetX);
		ReadI32(Frame.m_Input.m_TargetY);
		ReadI32(Frame.m_Input.m_Jump);
		ReadI32(Frame.m_Input.m_Fire);
		ReadI32(Frame.m_Input.m_Hook);
		ReadI32(Frame.m_Input.m_PlayerFlags);
		ReadI32(Frame.m_Input.m_WantedWeapon);
		ReadI32(Frame.m_Input.m_NextWeapon);
		ReadI32(Frame.m_Input.m_PrevWeapon);
		ReadI32(px);
		ReadI32(py);
		Frame.m_Pos = vec2((float)px, (float)py);
		vLoaded.push_back(Frame);
	}
	io_close(File);
	if(!Ok)
		return false;

	if(Unsaved() && m_AutosavedRevision != m_Revision)
	{
		std::string Recovery = "autosave";
		if(IsAutosave(pName))
		{
			Recovery = "autosave-before-load";
			std::string Path = "tas/" + Recovery + ".tas";
			for(int Index = 1; Storage()->FileExists(Path.c_str(), IStorage::TYPE_SAVE); ++Index)
			{
				Recovery = "autosave-before-load-" + std::to_string(Index);
				Path = "tas/" + Recovery + ".tas";
			}
		}
		if(!Save(Recovery.c_str(), true))
			return false;
	}
	m_vFrames = std::move(vLoaded);
	str_copy(m_aLoadedMap, aLoadedMap);
	++m_Revision;
	m_SavedRevision = IsAutosave(pName) ? m_Revision - 1 : m_Revision;
	m_EditorBaseValid = false;
	m_StartPos = vec2((float)StartX, (float)StartY);
	m_HasStart = true;
	m_Playhead = 0;
	m_State = STATE_IDLE;
	// Restore the run's weapon context so a run built with the full set edits and replays the
	// same way it was recorded.
	g_Config.m_NullTasAllWeapons = AllWeapons ? 1 : 0;
	str_copy(m_aLoadedName, pName, sizeof(m_aLoadedName));
	return true;
}

void CNullTas::CollectSaves(std::vector<std::string> &vNames)
{
	vNames.clear();
	// Walk the save folder and keep the base name of every .tas file, so the settings tab can list
	// the runs to load without the player having to remember what they called them.
	Storage()->ListDirectory(IStorage::TYPE_SAVE, "tas", [](const char *pName, int IsDir, int, void *pUser) -> int {
		if(!IsDir)
		{
			const char *pExt = str_endswith(pName, ".tas");
			if(pExt != nullptr && pExt != pName)
				static_cast<std::vector<std::string> *>(pUser)->emplace_back(pName, pExt - pName);
		}
		return 0;
	},
		&vNames);
	std::sort(vNames.begin(), vNames.end());
}

bool CNullTas::DeleteSave(const char *pName)
{
	if(pName == nullptr || !pName[0] || str_find(pName, "/") || str_find(pName, "\\") || str_find(pName, ":"))
		return false;
	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "tas/%s.tas", pName);
	const bool Removed = Storage()->RemoveFile(aPath, IStorage::TYPE_SAVE);
	if(Removed)
		++m_FilesRevision;
	return Removed;
}

void CNullTas::OpenFolder()
{
	Storage()->CreateFolder("tas", IStorage::TYPE_SAVE);
	char aPath[IO_MAX_PATH_LENGTH];
	Storage()->GetCompletePath(IStorage::TYPE_SAVE, "tas", aPath, sizeof(aPath));
	Client()->ViewFile(aPath);
}

bool CNullTas::ReadSaveInfo(const char *pName, STasInfo &Out)
{
	Out = STasInfo();
	str_copy(Out.m_aName, pName, sizeof(Out.m_aName));
	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "tas/%s.tas", pName);
	IOHANDLE File = Storage()->OpenFile(aPath, IOFLAG_READ, IStorage::TYPE_ALL);
	if(!File)
		return false;

	bool Ok = true;
	const auto ReadI32 = [&](int32_t &Value) {
		unsigned char aReadBuf[4];
		if(io_read(File, aReadBuf, sizeof(aReadBuf)) != sizeof(aReadBuf))
		{
			Ok = false;
			return;
		}
		Value = (int32_t)bytes_be_to_uint(aReadBuf);
	};

	unsigned char aMagic[4];
	if(io_read(File, aMagic, sizeof(aMagic)) != sizeof(aMagic) || mem_comp(aMagic, TAS_MAGIC, sizeof(TAS_MAGIC)) != 0)
	{
		io_close(File);
		return false;
	}
	int32_t Version = 0, StartX = 0, StartY = 0, Count = 0, AllWeapons = 0;
	ReadI32(Version);
	ReadI32(StartX);
	ReadI32(StartY);
	if(Ok && Version >= 2)
	{
		int32_t MapLen = 0;
		ReadI32(MapLen);
		if(Ok && MapLen > 0 && MapLen < (int32_t)sizeof(Out.m_aMap))
		{
			if(io_read(File, Out.m_aMap, MapLen) == (unsigned)MapLen)
				Out.m_aMap[MapLen] = '\0';
			else
				Ok = false;
		}
		ReadI32(AllWeapons);
	}
	int32_t StartFrame = -1, FinishFrame = -1;
	if(Ok && Version >= 3)
	{
		ReadI32(StartFrame);
		ReadI32(FinishFrame);
	}
	ReadI32(Count);
	if(!Ok || Count < 0 || Count > 5000000)
	{
		io_close(File);
		return false;
	}
	Out.m_Frames = Count;
	Out.m_Seconds = Count / 50.0f;
	// A completed run's race time: from the start line if it crosses one, otherwise from the first
	// recorded tick. Left at -1/0 when the run never reaches a finish, so the list can tell.
	Out.m_FinishFrame = FinishFrame;
	if(FinishFrame >= 0)
		Out.m_FinishSeconds = (FinishFrame - (StartFrame < 0 ? 0 : StartFrame)) / 50.0f;

	// Scan the frames only for which weapons the run touches - a small read, and it is what the
	// list shows so you know what a run is before loading it.
	for(int i = 0; i < Count && Ok; i++)
	{
		int32_t aField[12];
		for(int f = 0; f < 12 && Ok; f++)
			ReadI32(aField[f]);
		if(!Ok)
			break;
		const int Weapon = aField[7] - 1; // m_WantedWeapon is 1-based
		if(Weapon >= 0 && Weapon < NUM_WEAPONS)
			Out.m_WeaponMask |= 1 << Weapon;
	}
	io_close(File);
	return Ok;
}

void CNullTas::CollectSaveInfos(std::vector<STasInfo> &vOut)
{
	vOut.clear();
	std::vector<std::string> vNames;
	CollectSaves(vNames);
	for(const std::string &Name : vNames)
	{
		STasInfo Info;
		if(ReadSaveInfo(Name.c_str(), Info))
			vOut.push_back(Info);
	}
}

void CNullTas::DrawPath() const
{
	Graphics()->TextureClear();
	Graphics()->QuadsBegin();

	const auto Ring = [&](vec2 At, ColorRGBA Color, float Radius) {
		Graphics()->SetColor(Color);
		constexpr int Segments = 24;
		for(int s = 0; s < Segments; s++)
		{
			const float A = 2.0f * pi * s / Segments;
			const float B = 2.0f * pi * (s + 1) / Segments;
			const vec2 U(std::cos(A), std::sin(A));
			const vec2 V(std::cos(B), std::sin(B));
			const IGraphics::CFreeformItem Item(
				At + U * (Radius - 1.5f), At + V * (Radius - 1.5f),
				At + U * (Radius + 1.5f), At + V * (Radius + 1.5f));
			Graphics()->QuadsDrawFreeform(&Item, 1);
		}
	};

	// The route, a thin ribbon along the frame positions. Which part is dimmed differs by mode:
	// while EDITING the built route (up to the playhead) is the real one and is drawn bright,
	// and anything ahead of a rewound playhead is a faint ghost; during PLAYBACK it is the
	// opposite - the part already played dims like a trail behind the tee.
	const ColorRGBA Bright(0.40f, 0.75f, 1.00f, 0.28f);
	const ColorRGBA Dim(0.40f, 0.75f, 1.00f, 0.10f);
	const ColorRGBA FrozenBright(0.25f, 0.45f, 1.00f, 0.75f); // clearly blue where the tee is frozen
	const ColorRGBA FrozenDim(0.25f, 0.45f, 1.00f, 0.28f);
	constexpr float Width = 1.3f;
	for(size_t i = 1; i < m_vFrames.size(); i++)
	{
		const vec2 A = m_vFrames[i - 1].m_Pos;
		const vec2 B = m_vFrames[i].m_Pos;
		const vec2 Delta = B - A;
		if(length(Delta) < 0.001f)
			continue;
		const vec2 Normal = normalize(vec2(-Delta.y, Delta.x)) * Width;
		bool Faint;
		if(m_State == STATE_EDIT)
			Faint = (int)i > m_Playhead; // ahead of the playhead = ghost of a rewound tail
		else if(m_State == STATE_PLAYING)
			Faint = (int)i <= m_Playhead; // already played = trail behind
		else
			Faint = false; // idle/armed: the whole loaded route, solid
		// Freeze reads as a colour change on the route: whitish-blue where the tee is frozen.
		ColorRGBA Col = m_vFrames[i].m_Frozen ? (Faint ? FrozenDim : FrozenBright) : (Faint ? Dim : Bright);
		Graphics()->SetColor(Col);
		const IGraphics::CFreeformItem Item(A + Normal, B + Normal, A - Normal, B - Normal);
		Graphics()->QuadsDrawFreeform(&Item, 1);
	}

	// The start (where a replay must begin), the end (where a clean run leaves the tee),
	// and - while editing - the ghost you are steering at the playhead.
	if(m_HasStart)
		Ring(m_StartPos, ColorRGBA(0.40f, 1.00f, 0.55f, 0.9f), 20.0f);
	if(!m_vFrames.empty() && g_Config.m_NullTasEndRing)
		Ring(m_vFrames.back().m_Pos, ColorRGBA(1.00f, 0.55f, 0.35f, 0.9f), 16.0f);

	// Mark where the run first slides into freeze, so the danger point is easy to find on the map.
	for(size_t i = 0; i < m_vFrames.size(); i++)
	{
		if(m_vFrames[i].m_Frozen)
		{
			Ring(m_vFrames[i].m_Pos, ColorRGBA(0.55f, 0.80f, 1.00f, 0.9f), 14.0f);
			break;
		}
	}

	Graphics()->QuadsEnd();
}

void CNullTas::OnRender()
{
	if(!g_Config.m_NullTasEnabled)
		return;
	if(Client()->State() != IClient::STATE_ONLINE)
	{
		// The world the editor was built against is gone; drop the sandbox but keep the buffer.
		if(m_State == STATE_EDIT)
			m_State = STATE_IDLE;
		return;
	}

	if(m_State == STATE_EDIT)
	{
		// Autosave: no quick-save key to remember - the working run is written to the "autosave"
		// slot every few seconds on its own, so closing the editor or a crash never loses it. Named
		// saves are the deliberate ones, made from the settings tab.
		m_AutosaveAccum += Client()->RenderFrameTime();
		if(m_AutosaveAccum >= 5.0f)
		{
			m_AutosaveAccum = 0.0f;
			if(Unsaved() && m_AutosavedRevision != m_Revision)
				Save("autosave", true);
		}

		// EditorFrame() already ran from the client render, before the camera, so here we only
		// draw: the route, then the tee, then the readout.
		// The shots and tee are drawn earlier, from CPlayers, so they sit under the foreground
		// map layers like a live tee. Here, over the top of everything: the route, the
		// crosshair and the readout.
		if(g_Config.m_NullTasDrawPath)
			DrawPath();
		DrawFirePreview(); // the what-if-I-fire lines, over the route
		DrawBoost(); // the boost-assist arrow, if the boost key is held
		DrawCrosshair(); // at the mouse, over the tee
		DrawHud();
		return;
	}

	// Outside the editor: just the recorded route, so a playback can be lined up on the map.
	if(g_Config.m_NullTasDrawPath && HasData() && !GameClient()->m_Snap.m_SpecInfo.m_Active)
		DrawPath();
}

void CNullTas::EditorFrame()
{
	if(m_State != STATE_EDIT || DialogActive() || m_Sim.Char() == nullptr)
		return;

	// The live input this frame. Weapon selection is the editor's own (m_CurWeapon, set instantly
	// by the wheel and 1-5), fed as an absolute WantedWeapon (1-based) with the relative counters
	// cleared - deterministic, never tick-gated, and it never rides the fire input, so switching
	// does not fire.
	CNetObj_PlayerInput Live = NullHeldInput(GameClient(), g_Config.m_ClDummy);
	Live.m_WantedWeapon = m_CurWeapon + 1;
	Live.m_NextWeapon = 0;
	Live.m_PrevWeapon = 0;

	// The two aims. The mouse always drives the hook, the movement and the crosshair (m_AimTarget),
	// so the hook goes exactly where you point even under boost. Only the FIRE direction is snapped
	// to the assist while the boost key is held - so it helps the shot, never the hook.
	const vec2 LiveTarget((float)Live.m_TargetX, (float)Live.m_TargetY);
	m_AimTarget = LiveTarget;
	if(m_BoostHeld)
	{
		m_BoostDesired = LiveTarget; // point roughly where you want to go; the assist finds the shot
		m_BoostAccum += Client()->RenderFrameTime();
		// Re-solve only when the aim has actually moved (up to 20 Hz), plus a slow safety refresh -
		// the search is hundreds of rollouts, so re-running it on a still mouse is wasted work.
		const bool Moved = distance(m_BoostDesired, m_BoostLastDesired) > 12.0f;
		if((Moved && m_BoostAccum >= 0.05f) || m_BoostAccum >= 0.5f)
		{
			m_BoostAccum = 0.0f;
			m_BoostLastDesired = m_BoostDesired;
			ComputeBoostAim();
		}
	}
	if(m_BoostHeld && m_BoostValid)
	{
		const float Dist = std::clamp(length(LiveTarget), 80.0f, 400.0f);
		m_FireTarget = m_BoostAim * Dist;
	}
	else
	{
		m_FireTarget = LiveTarget;
	}
	// The input carries the mouse aim; the firing tick swaps in the fire target (see below).
	Live.m_TargetX = round_to_int(m_AimTarget.x);
	Live.m_TargetY = round_to_int(m_AimTarget.y);

	// Paused (the lctrl panel is up, or the in-game menu is open): time does not move, and the
	// tee sits settled on the current tick. (Aim is resolved above so the crosshair stays right.)
	if(m_PanelOpen || GameClient()->m_Menus.IsActive())
	{
		m_EditAccum = 0.0f;
		m_Interp = 1.0f;
		m_RenderPos = vec2(m_RenderCur.m_X, m_RenderCur.m_Y);
		return;
	}

	// "Driving" is the player asking the tee to do something: moving, jumping, hooking or firing.
	// While driving, or while tab forces it, time flows and records the live input; on release it
	// coasts a few empty ticks and then freezes, so the tee settles where you left it and waits.
	// Read the raw left/right keys, not the resolved direction: holding A+D together cancels to
	// direction 0 but is still active input, so time must keep flowing.
	const bool Left = GameClient()->m_Controls.m_aInputDirectionLeft[g_Config.m_ClDummy] != 0;
	const bool Right = GameClient()->m_Controls.m_aInputDirectionRight[g_Config.m_ClDummy] != 0;
	// Firing is a discrete one-shot action armed by the mouse-1 press event (see OnInput), so a
	// shot in flight (m_FireStage != 0) keeps time flowing until it has left - and nothing else
	// can start one. It never fires on its own and never misses a click.
	const bool Firing = m_FireStage != 0;
	const bool Driving = Left || Right || Live.m_Jump || Live.m_Hook || Firing;
	const bool Flow = Driving || m_TabHeld;
	if(Flow)
		m_CoastLeft = std::max(0, g_Config.m_NullTasCoast);

	// The movement look-ahead. Throttled (~25 Hz) so the rollout does not run every frame and
	// cost frame rate; the drawn line is offset to the tee (path[0] is the current position), so
	// it still follows smoothly between recomputes.
	if(g_Config.m_NullTasFirePreview || g_Config.m_NullTasHookPreview)
	{
		m_PreviewAccum += Client()->RenderFrameTime();
		if(m_PreviewAccum >= 0.04f || (m_vPreviewPath.empty() && m_vHookPath.empty()))
		{
			m_PreviewAccum = 0.0f;
			UpdateFirePreview();
		}
	}
	else
	{
		m_vPreviewPath.clear();
		m_vFireFlyPath.clear();
		m_vHookPath.clear();
		m_HookAnchorValid = false;
	}

	const bool Advancing = Flow || m_CoastLeft > 0;
	if(!Advancing)
	{
		m_EditAccum = 0.0f; // frozen: nothing to spend
		m_Interp = 1.0f;
		m_RenderPos = vec2(m_RenderCur.m_X, m_RenderCur.m_Y);
		return;
	}

	const float StepDur = 1.0f / (float)std::max(1, g_Config.m_NullTasTps);
	m_EditAccum += Client()->RenderFrameTime();
	int Guard = 0;
	while(m_EditAccum >= StepDur && Guard++ < 200)
	{
		if(Flow)
		{
			CNetObj_PlayerInput In = Live;
			// One shot per click, as a clean press-then-release of the fire counter - never left
			// held (a full-auto weapon fires while fire is HELD, so a stuck-odd counter was the
			// old runaway). Stage 2: release now, the shot is done. Stage 1: the moment the weapon
			// is ready, press for exactly this one tick; until then time just flows so the reload
			// finishes - the shot leaves as soon as it can and not a tick before.
			CCharacter *pChar = m_Sim.Char();
			if(m_FireStage == 2)
			{
				m_FireSeq += (m_FireSeq & 1); // a weapon switch may already have released it
				m_FireStage = 0;
			}
			else if(m_FireStage == 1 && pChar != nullptr && pChar->GetReloadTimer() == 0)
			{
				m_FireSeq++; // press for one tick - fires exactly one shot
				m_FireStage = 2;
				// The shot leaves along the fire target - which the boost snapped to its suggested
				// direction. Only this one tick uses it, so the hook (any other tick) stays on the mouse.
				In.m_TargetX = round_to_int(m_FireTarget.x);
				In.m_TargetY = round_to_int(m_FireTarget.y);
			}
			In.m_Fire = m_FireSeq;
			AdvanceRecord(In);
		}
		else
		{
			// Coasting: keep the aim and the fire counter steady (no new press), but press
			// nothing else, so momentum and gravity carry the tee a set number of ticks.
			CNetObj_PlayerInput Coast;
			mem_zero(&Coast, sizeof(Coast));
			Coast.m_TargetX = Live.m_TargetX;
			Coast.m_TargetY = Live.m_TargetY;
			Coast.m_WantedWeapon = Live.m_WantedWeapon;
			Coast.m_Fire = m_FireSeq;
			AdvanceRecord(Coast);
			if(--m_CoastLeft <= 0)
			{
				m_EditAccum = 0.0f;
				break;
			}
		}

		// Optional safety net: slid into freeze -> jump a few ticks back and stop, so a botched
		// move can be tried again instead of leaving a frozen tail on the run.
		if(g_Config.m_NullTasFreezeRewind && m_Sim.Frozen())
		{
			ScrubTo(std::max(0, m_Playhead - std::max(1, g_Config.m_NullTasFreezeRewindTicks)));
			m_CoastLeft = 0;
			m_EditAccum = 0.0f;
			return;
		}

		m_EditAccum -= StepDur;
	}

	if(Flow || m_CoastLeft > 0)
	{
		// Still moving: render a fraction of a tick behind the newest state, filling the gap
		// with the leftover time, so slow motion reads as continuous instead of snapping.
		m_Interp = std::clamp(m_EditAccum / StepDur, 0.0f, 1.0f);
		m_RenderPos = mix(vec2(m_RenderPrev.m_X, m_RenderPrev.m_Y), vec2(m_RenderCur.m_X, m_RenderCur.m_Y), m_Interp);
	}
	else
	{
		// Coasting just ended: settle exactly on the final tick. (Snapping the interpolation
		// back to the previous tick here is what made it look like a tiny teleport.)
		m_Interp = 1.0f;
		m_RenderPos = vec2(m_RenderCur.m_X, m_RenderCur.m_Y);
	}
}

CNetObj_Character CNullTas::BuildSnap() const
{
	CNetObj_Character Snap = {};
	const CCharacter *pChar = m_Sim.Char();
	if(pChar == nullptr)
		return Snap;
	pChar->Core()->Write(&Snap); // position, velocity, hook, jumped, direction, angle
	Snap.m_Tick = Client()->PredGameTick(g_Config.m_ClDummy);
	Snap.m_Weapon = pChar->GetActiveWeapon();
	// The real recoil/muzzle timing is filled in per frame by DrawTee (on the sim clock); this
	// is just a resting placeholder.
	Snap.m_AttackTick = Snap.m_Tick - Client()->GameTickSpeed();
	Snap.m_Emote = EMOTE_NORMAL;
	return Snap;
}

void CNullTas::DrawTee() const
{
	const int Id = LocalId();
	if(Id < 0)
		return;
	// The game's own player renderer, fed our two most recent sandbox states: it draws the tee
	// with its hook and weapon and interpolates between them, exactly like a live tee. ClientId
	// -1 tells it these are not a snapshot client, so it reads the states we pass rather than
	// looking one up.
	CTeeRenderInfo RenderInfo = GameClient()->m_aClients[Id].m_RenderInfo;
	RenderInfo.m_TeeRenderFlags = 0;
	// Show the frozen (ice) skin and drop the weapon while the tee is in freeze, exactly like a
	// live tee - read straight off the sim's current state so it is always right.
	if(m_Sim.Frozen())
		RenderInfo.m_TeeRenderFlags |= TEE_EFFECT_FROZEN | TEE_NO_WEAPON;

	// Aim follows the mouse in REAL time, not at the slowed tick rate: the body physics run in
	// slow motion, but the crosshair - and so the eyes, hand and weapon - track the cursor at
	// full speed. Overriding the angle on render-only copies leaves the recorded run untouched.
	CNetObj_Character Prev = m_RenderPrev;
	CNetObj_Character Cur = m_RenderCur;

	// Recoil and muzzle flash timed on the SIM clock, recomputed every frame: AttackTicksPassed
	// in the renderer is (client PrevGameTick - m_AttackTick), so setting m_AttackTick to
	// (PrevGameTick - sim ticks since the shot) makes that equal the sim age. It advances one
	// step per sim tick and holds between them, so a shot flashes ONCE and stays visible right
	// through slow motion - not a machine-gun re-flash, not a blink lost between slow ticks.
	if(const CCharacter *pChar = m_Sim.Char())
	{
		const int SimAge = m_Sim.GameTick() - pChar->GetAttackTick();
		const int AttackTick = Client()->PrevGameTick(g_Config.m_ClDummy) - SimAge;
		Prev.m_AttackTick = Cur.m_AttackTick = AttackTick;
	}

	if(!m_PanelOpen)
	{
		const CNetObj_PlayerInput Live = NullHeldInput(GameClient(), g_Config.m_ClDummy);
		const vec2 Aim = vec2((float)Live.m_TargetX, (float)Live.m_TargetY);
		if(length(Aim) > 0.001f)
		{
			const int A = round_to_int(angle(Aim) * 256.0f);
			Prev.m_Angle = Cur.m_Angle = A;
		}
	}

	CScreenRect ScreenRect = Graphics()->GetScreen();
	ScreenRect.Expand(100.0f);
	GameClient()->m_Players.RenderStandalone(ScreenRect, &Prev, &Cur, &RenderInfo, m_Interp);
}

void CNullTas::DrawCrosshair() const
{
	if(m_PanelOpen)
		return; // the panel uses the OS cursor, not a crosshair
	// The main crosshair follows the MOUSE (m_AimTarget), so it always shows where the hook and a
	// normal shot go. The game's own cursor sprite at the game's own size (64 * the sprite's aspect
	// scale), so it matches the crosshair every player already knows.
	const int Weapon = std::clamp((int)m_RenderCur.m_Weapon, 0, NUM_WEAPONS - 1);
	float ScaleX, ScaleY;
	Graphics()->GetSpriteScale(g_pData->m_Weapons.m_aId[Weapon].m_pSpriteCursor, ScaleX, ScaleY);
	Graphics()->TextureSet(GameClient()->m_GameSkin.m_aSpriteWeaponCursors[Weapon]);
	Graphics()->QuadsBegin();
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
	const vec2 Target = m_RenderPos + m_AimTarget;
	IGraphics::CQuadItem QuadItem(Target.x, Target.y, 64.0f * ScaleX, 64.0f * ScaleY);
	Graphics()->QuadsDraw(&QuadItem, 1);
	// While the boost points the shot somewhere else, a second, magenta-tinted crosshair marks that
	// fire direction, so you see where a shot will go without the hook being dragged off the mouse.
	if(m_BoostHeld && m_BoostValid && distance(m_FireTarget, m_AimTarget) > 4.0f)
	{
		const vec2 FireT = m_RenderPos + m_FireTarget;
		Graphics()->SetColor(1.0f, 0.4f, 0.9f, 0.9f);
		IGraphics::CQuadItem FireItem(FireT.x, FireT.y, 64.0f * ScaleX, 64.0f * ScaleY);
		Graphics()->QuadsDraw(&FireItem, 1);
	}
	Graphics()->QuadsEnd();
}

void CNullTas::RenderWorldTee()
{
	if(m_State != STATE_EDIT)
		return;
	DrawPickups(); // the map's weapons/hearts, so you can see what to pick up
	DrawShots(); // projectiles first, so the tee sits over them
	DrawLasers(); // laser beams too
	DrawTee();
}

void CNullTas::DrawShots()
{
	// The projectiles the sandbox is flying right now, drawn with the game's weapon sprites and
	// trails. Their positions come from the sim (correct for its own clock); the client's
	// tick-based projectile path cannot place them, hence the dedicated renderer.
	std::vector<CNullSim::CShot> vShots;
	m_Sim.Shots(&vShots, m_Interp); // same sub-tick as the tee, so the shots move as smoothly
	if(vShots.empty())
		return;
	CScreenRect ScreenRect = Graphics()->GetScreen();
	ScreenRect.Expand(100.0f);
	for(const CNullSim::CShot &Shot : vShots)
		GameClient()->m_Items.RenderStandaloneProjectile(Shot.m_Pos, Shot.m_Vel, Shot.m_Weapon, Shot.m_Id, ScreenRect);
}

void CNullTas::DrawLasers()
{
	std::vector<CLaserData> vLasers;
	m_Sim.Lasers(&vLasers);
	for(const CLaserData &Data : vLasers)
		GameClient()->m_Items.RenderStandaloneLaser(Data, m_Sim.GameTick());
}

void CNullTas::DrawPickups()
{
	std::vector<CNetObj_Pickup> vPickups;
	m_Sim.Pickups(&vPickups);
	for(const CNetObj_Pickup &Pickup : vPickups)
		GameClient()->m_Items.RenderStandalonePickup(Pickup);
}

void CNullTas::UpdateFirePreview()
{
	m_vPreviewPath.clear();
	m_vFireFlyPath.clear();
	m_vHookPath.clear();
	m_vPreviewFrozen.clear();
	m_HookAnchorValid = false;
	if(m_Sim.Char() == nullptr)
		return;

	const int PreviewTicks = std::clamp(g_Config.m_NullTasPreviewLen, 10, 150);

	// The weapon the editor holds, fed as an absolute (no relative counters).
	CNetObj_PlayerInput Base = NullHeldInput(GameClient(), g_Config.m_ClDummy);
	Base.m_WantedWeapon = m_CurWeapon + 1;
	Base.m_NextWeapon = 0;
	Base.m_PrevWeapon = 0;

	// The fire counter MUST continue from the value the sim already holds (m_FireSeq), never reset
	// to 0: the engine counts presses by walking prev->cur around a 6-bit ring, so feeding a
	// smaller number wraps all the way round and reads as dozens of phantom shots. Rest is the
	// current counter rounded to an even (released) value; +1 is one clean press, +2 releases it.
	const int Rest = m_FireSeq + (m_FireSeq & 1);

	Base.m_Fire = Rest; // no new press
	Base.m_TargetX = round_to_int(m_AimTarget.x);
	Base.m_TargetY = round_to_int(m_AimTarget.y);

	// 1) The DRIFT path: where the current input carries the tee with NO shot - pure momentum,
	// gravity and friction, along the MOUSE aim. A throwaway rollout (checkpoint, play, restore)
	// so nothing commits. Starts AT the current position so the drawn offset is only sub-tick
	// interpolation and the line scrolls smoothly with the tee.
	if(g_Config.m_NullTasFirePreview)
	{
		m_Sim.Checkpoint(0);
		m_vPreviewPath.push_back(m_Sim.Char()->m_Pos);
		for(int i = 0; i < PreviewTicks; i++)
		{
			if(!m_Sim.Step(&Base))
				break;
			if(m_Sim.Char() != nullptr)
				m_vPreviewPath.push_back(m_Sim.Char()->m_Pos);
			m_vPreviewFrozen.push_back(m_Sim.Frozen()); // colour this segment blue if frozen here
		}
		m_Sim.Restore(0);
	}

	// 1b) The HOOK look-ahead: throw the hook along the mouse aim and hold it, so you see where it
	// grabs and the swing it pulls you into - before you spend a single tick on it. Hook is the
	// heart of DDRace movement, so this is as important as the shot preview. A throwaway rollout;
	// the anchor is the first tick the hook is actually latched (state HOOK_GRABBED).
	if(g_Config.m_NullTasHookPreview)
	{
		CNetObj_PlayerInput Hook = Base; // Base already carries the mouse aim and no fire
		Hook.m_Hook = 1;
		m_Sim.Checkpoint(0);
		m_vHookPath.push_back(m_Sim.Char()->m_Pos);
		for(int i = 0; i < PreviewTicks; i++)
		{
			if(!m_Sim.Step(&Hook))
				break;
			CCharacter *pC = m_Sim.Char();
			if(pC == nullptr)
				break;
			m_vHookPath.push_back(pC->m_Pos);
			if(!m_HookAnchorValid && pC->Core()->m_HookState == HOOK_GRABBED)
			{
				m_HookAnchor = pC->Core()->m_HookPos; // where it latched
				m_HookAnchorValid = true;
			}
		}
		m_Sim.Restore(0);
	}

	// 2) The FIRE-FLY path: the same rollout but firing the held weapon at the FIRE aim (the boost
	// snaps that), so the self-knockback shows as where the shot throws YOU - drawn even standing
	// still. Only weapons that move you; the hammer and ninja never do, so there is nothing to show.
	if(!g_Config.m_NullTasFirePreview || m_CurWeapon == WEAPON_HAMMER || m_CurWeapon == WEAPON_NINJA)
		return;
	CNetObj_PlayerInput Fire = Base;
	Fire.m_TargetX = round_to_int(m_FireTarget.x);
	Fire.m_TargetY = round_to_int(m_FireTarget.y);
	m_Sim.Checkpoint(0);
	m_vFireFlyPath.push_back(m_Sim.Char()->m_Pos);
	for(int i = 0; i < PreviewTicks; i++)
	{
		// A single clean shot (press one tick, release the next) shows one shot's push, which is
		// what a stationary self-boost looks like. With "predict fire" on, hold it down so a
		// full-auto weapon keeps firing and the sustained drag develops.
		if(g_Config.m_NullTasPredictFire)
			Fire.m_Fire = Rest + 1; // held on (odd) for full-auto
		else
			Fire.m_Fire = i == 0 ? Rest + 1 : Rest + 2; // one press, then released - exactly one shot
		if(!m_Sim.Step(&Fire))
			break;
		if(m_Sim.Char() != nullptr)
			m_vFireFlyPath.push_back(m_Sim.Char()->m_Pos);
	}
	m_Sim.Restore(0);
}

void CNullTas::DrawPolyline(const std::vector<vec2> &vPoints, vec2 Offset, ColorRGBA Color, float Width) const
{
	Graphics()->SetColor(Color);
	for(size_t i = 1; i < vPoints.size(); i++)
	{
		const vec2 A = vPoints[i - 1] + Offset;
		const vec2 B = vPoints[i] + Offset;
		const vec2 D = B - A;
		if(length(D) < 0.001f)
			continue;
		const vec2 N = normalize(vec2(-D.y, D.x)) * Width;
		const IGraphics::CFreeformItem Item(A + N, B + N, A - N, B - N);
		Graphics()->QuadsDrawFreeform(&Item, 1);
	}
}

void CNullTas::DrawFirePreview()
{
	CCharacter *pChar = m_Sim.Char();
	if(pChar == nullptr)
		return;
	const int TuneZone = pChar->GetOverriddenTuneZone();
	const float Radius = pChar->GetProximityRadius();

	// All rollout paths start at the sim tee's position; offset them to the smoothly interpolated
	// render position so they scroll with the tee. Pick whichever path has data for the anchor.
	const vec2 Base0 = !m_vPreviewPath.empty() ? m_vPreviewPath[0] : (!m_vHookPath.empty() ? m_vHookPath[0] : m_RenderPos);
	const vec2 Offset = m_RenderPos - Base0;

	// Trims a rollout path to start at the tee's edge, not its centre, so it does not paint a
	// line across the body while the tee sits at the start of it.
	const auto Trim = [&](const std::vector<vec2> &vPath) {
		size_t Start = 0;
		while(Start + 1 < vPath.size() && distance(vPath[Start], vPath[0]) < Radius)
			Start++;
		return std::vector<vec2>(vPath.begin() + Start, vPath.end());
	};

	// Does firing actually move the tee off its drift path? If not (hammer, or a shot that flies
	// away without touching you), there is nothing worth a second line - drawing it would just be
	// the drift line painted twice. Compare the two rollouts tick for tick; the biggest gap decides.
	float MaxDiverge = 0.0f;
	{
		const size_t N = std::min(m_vPreviewPath.size(), m_vFireFlyPath.size());
		for(size_t i = 0; i < N; i++)
			MaxDiverge = std::max(MaxDiverge, distance(m_vPreviewPath[i], m_vFireFlyPath[i]));
	}
	const bool ShowFly = MaxDiverge > 10.0f; // ~a third of a tile: a real push, not float noise

	Graphics()->TextureClear();
	Graphics()->QuadsBegin();

	// A single thin segment, so the drift line can change colour tick by tick.
	const auto DrawSeg = [&](vec2 A, vec2 B, ColorRGBA Col, float Width) {
		Graphics()->SetColor(Col);
		const vec2 D = B - A;
		if(length(D) < 0.001f)
			return;
		const vec2 N = normalize(vec2(-D.y, D.x)) * Width;
		const IGraphics::CFreeformItem Item(A + N, B + N, A - N, B - N);
		Graphics()->QuadsDrawFreeform(&Item, 1);
	};

	// 1) The DRIFT path: where you go if you DON'T fire - current momentum. GREEN while moving,
	// BLUE on the ticks the tee is frozen, exactly like the recorded route, so the look-ahead
	// warns you a freeze is coming. Dimmer when a fire-fly line is also shown.
	if(m_vPreviewPath.size() >= 2)
	{
		const float Base = ShowFly ? 0.45f : 0.70f;
		const ColorRGBA Green(0.35f, 1.00f, 0.45f, Base);
		const ColorRGBA Blue(0.30f, 0.55f, 1.00f, Base + 0.15f);
		for(size_t i = 1; i < m_vPreviewPath.size(); i++)
		{
			if(distance(m_vPreviewPath[i], m_vPreviewPath[0]) < Radius)
				continue; // trim the stretch inside the tee's body
			const bool Frozen = i - 1 < m_vPreviewFrozen.size() && m_vPreviewFrozen[i - 1];
			DrawSeg(m_vPreviewPath[i - 1] + Offset, m_vPreviewPath[i] + Offset, Frozen ? Blue : Green, 1.1f);
		}
	}

	// 2) The FIRE-FLY path (amber): where firing right now throws you. THE useful line for a
	// self-boost - it curves out from the tee even while you stand still and shoot a side wall.
	if(ShowFly && m_vFireFlyPath.size() >= 2)
	{
		const std::vector<vec2> vTrim = Trim(m_vFireFlyPath);
		DrawPolyline(vTrim, Offset, ColorRGBA(1.00f, 0.62f, 0.15f, 0.95f), 1.6f);
	}
	Graphics()->QuadsEnd();

	// A dot where the fire-fly path ends, so the landing spot of the boost reads at a glance.
	if(ShowFly && m_vFireFlyPath.size() >= 2)
	{
		const vec2 End = m_vFireFlyPath.back() + Offset;
		Graphics()->TextureClear();
		Graphics()->QuadsBegin();
		Graphics()->SetColor(1.00f, 0.62f, 0.15f, 0.95f);
		IGraphics::CQuadItem Dot(End.x, End.y, 6.0f, 6.0f);
		Graphics()->QuadsDraw(&Dot, 1);
		Graphics()->QuadsEnd();
	}

	// 2b) The HOOK look-ahead (teal): if the aimed hook GRABS something, draw the rope to the
	// anchor, ring the anchor, and trace the swing it pulls you into. This is the one that unlocks
	// the impossible movement - you see the grab and the fling before spending a tick on it.
	if(m_HookAnchorValid)
	{
		const vec2 Anchor = m_HookAnchor + Offset;
		const ColorRGBA Teal(0.20f, 0.95f, 0.90f, 0.95f);
		Graphics()->TextureClear();
		Graphics()->QuadsBegin();
		// The swing path the hook pulls you along.
		if(m_vHookPath.size() >= 2)
		{
			const std::vector<vec2> vTrim = Trim(m_vHookPath);
			DrawPolyline(vTrim, Offset, ColorRGBA(0.20f, 0.95f, 0.90f, 0.85f), 1.6f);
		}
		// The rope: tee to where it latches, faint, so the grab direction is unmistakable.
		const std::vector<vec2> vRope = {m_RenderPos, Anchor};
		DrawPolyline(vRope, vec2(0.0f, 0.0f), ColorRGBA(0.20f, 0.95f, 0.90f, 0.35f), 0.8f);
		// The anchor ring.
		Graphics()->SetColor(Teal);
		constexpr int Seg = 20;
		const float Rr = 7.0f;
		for(int s = 0; s < Seg; s++)
		{
			const float A = 2.0f * pi * s / Seg, B = 2.0f * pi * (s + 1) / Seg;
			const vec2 P0 = Anchor + vec2(std::cos(A), std::sin(A)) * Rr;
			const vec2 P1 = Anchor + vec2(std::cos(B), std::sin(B)) * Rr;
			const vec2 D = P1 - P0;
			const vec2 N = normalize(vec2(-D.y, D.x)) * 0.8f;
			const IGraphics::CFreeformItem Item(P0 + N, P1 + N, P0 - N, P1 - N);
			Graphics()->QuadsDrawFreeform(&Item, 1);
		}
		Graphics()->QuadsEnd();
	}

	// 3) The held weapon's aim line - our laser, where the SHOT itself goes (bounces and all), just
	// like in-game. NOT drawn all the time (that was half the clutter): it shows while you HOLD S,
	// or always if you switch on "Weapon laser" in the ctrl menu. Bright, because it is on demand.
	const bool WantLaser = g_Config.m_NullTasWeaponLaser != 0 || Input()->KeyIsPressed(g_Config.m_NullTasKeyLaser);
	if(WantLaser && m_CurWeapon != WEAPON_HAMMER && m_CurWeapon != WEAPON_NINJA)
		GameClient()->m_NullWeaponLines.DrawTrajectory(m_RenderPos, m_FireTarget, m_CurWeapon, TuneZone, Radius, -1, 0.85f);

	// 4) Every shell in the air, each drawn along its OWN remaining parabola (from the sim, so a
	// grenade curves the way it really flies and stops at the wall) - separate arcs, not one line.
	std::vector<CNullSim::CShot> vShots;
	m_Sim.Shots(&vShots, 1.0f, true); // with each shell's future path
	if(!vShots.empty())
	{
		Graphics()->TextureClear();
		Graphics()->QuadsBegin();
		for(const CNullSim::CShot &Shot : vShots)
		{
			ColorRGBA Col = CNullWeaponLines::ColorOf(Shot.m_Weapon);
			Col.a = 0.8f;
			DrawPolyline(Shot.m_vPath, vec2(0.0f, 0.0f), Col, 1.2f);
		}
		Graphics()->QuadsEnd();
	}
}

void CNullTas::ComputeBoostAim()
{
	m_BoostValid = false;
	CCharacter *pChar = m_Sim.Char();
	if(pChar == nullptr)
		return;
	const vec2 Desired = length(m_BoostDesired) > 0.001f ? normalize(m_BoostDesired) : vec2(1.0f, 0.0f);
	// Score by DISPLACEMENT, not a velocity spike. The old peak-velocity score latched onto the
	// instant a shotgun laser slammed into a wall - a spike that flung nothing - and pointed the
	// arrow there. What actually matters is where the shot LEAVES you: how much farther toward the
	// desired way you are than if you had not fired. So we track position against a no-shot
	// baseline and keep the best gain over the window. Long enough for the shotgun's laser to fly
	// out, bounce and drag you back, which is the whole boost and takes a good many ticks.
	constexpr int Ticks = 42;
	constexpr int Angles = 32;
	// Continue the fire counter from where the sim is (see UpdateFirePreview): feeding 0 wraps the
	// engine's press ring and reads as dozens of phantom shots, which would poison the baseline.
	const int Rest = m_FireSeq + (m_FireSeq & 1);

	// The movement options the assist weighs alongside the aim: standing still or running either
	// way. This is the "do I press A or D" part of the question - the shot's push depends on how
	// you are moving into it, so the search has to try them.
	static const int s_aDirs[] = {0, -1, 1};

	float BestScore = 0.0f;
	vec2 BestAim = Desired;
	int BestDir = 0;

	for(const int Dir : s_aDirs)
	{
		// Baseline for THIS movement: the tee's PATH with the same movement but NO shot, so the
		// score isolates what the SHOT adds toward the desired way (not the running itself).
		vec2 aPosBase[Ticks];
		m_Sim.Checkpoint(0);
		CNetObj_PlayerInput NoFire;
		mem_zero(&NoFire, sizeof(NoFire));
		NoFire.m_WantedWeapon = m_CurWeapon + 1;
		NoFire.m_Direction = Dir;
		NoFire.m_Fire = Rest; // no new press
		for(int t = 0; t < Ticks; t++)
		{
			m_Sim.Step(&NoFire);
			aPosBase[t] = m_Sim.Char() != nullptr ? m_Sim.Char()->m_Pos : vec2(0.0f, 0.0f);
		}
		m_Sim.Restore(0);

		for(int a = 0; a < Angles; a++)
		{
			const float Ang = 2.0f * pi * (float)a / (float)Angles;
			const vec2 Aim(std::cos(Ang), std::sin(Ang));
			m_Sim.Checkpoint(0);
			CNetObj_PlayerInput In;
			mem_zero(&In, sizeof(In));
			In.m_WantedWeapon = m_CurWeapon + 1;
			In.m_Direction = Dir;
			In.m_TargetX = round_to_int(Aim.x * 100.0f);
			In.m_TargetY = round_to_int(Aim.y * 100.0f);
			float Gain = 0.0f;
			for(int t = 0; t < Ticks; t++)
			{
				In.m_Fire = (t == 0) ? Rest + 1 : Rest + 2; // one press, then released - a single shot
				if(!m_Sim.Step(&In))
					break;
				if(m_Sim.Char() != nullptr)
					Gain = std::max(Gain, dot(m_Sim.Char()->m_Pos - aPosBase[t], Desired));
			}
			m_Sim.Restore(0);
			if(Gain > BestScore)
			{
				BestScore = Gain;
				BestAim = Aim;
				BestDir = Dir;
			}
		}
	}
	m_BoostAim = BestAim;
	m_BoostDir = BestDir;
	m_BoostValid = BestScore > 6.0f; // a real push carries you several units past just standing/running
}

void CNullTas::DrawBoost()
{
	if(!m_BoostHeld)
		return;
	const vec2 Tee = m_RenderPos;
	Graphics()->TextureClear();
	Graphics()->QuadsBegin();
	// Where you want to go (faint white), so the assist reads as "you asked for this".
	if(length(m_BoostDesired) > 0.001f)
	{
		const std::vector<vec2> vD = {Tee, Tee + normalize(m_BoostDesired) * 80.0f};
		DrawPolyline(vD, vec2(0.0f, 0.0f), ColorRGBA(1.0f, 1.0f, 1.0f, 0.30f), 1.5f);
	}
	// The suggested aim (bright magenta) - aim there and fire to get flung that way.
	if(m_BoostValid)
	{
		const std::vector<vec2> vA = {Tee, Tee + m_BoostAim * 140.0f};
		DrawPolyline(vA, vec2(0.0f, 0.0f), ColorRGBA(1.0f, 0.30f, 0.90f, 0.95f), 2.6f);
	}
	Graphics()->QuadsEnd();
	// And the actual shot path for that aim, so you see what it hits.
	if(m_BoostValid && m_Sim.Char() != nullptr)
	{
		const int TuneZone = m_Sim.Char()->GetOverriddenTuneZone();
		const float Radius = m_Sim.Char()->GetProximityRadius();
		GameClient()->m_NullWeaponLines.DrawTrajectory(Tee, m_BoostAim, m_CurWeapon, TuneZone, Radius, -1, 0.9f);
	}
}

bool CNullTas::OnCursorMove(float x, float y, IInput::ECursorType CursorType)
{
	if(m_State != STATE_EDIT || DialogActive() || GameClient()->m_Menus.IsActive() || !m_PanelOpen)
		return false; // driving: the mouse aims the tee as usual
	// Panel up: move the interface-space cursor and keep it off the tee's aim.
	const float Scale = 300.0f / (float)std::max(1, Graphics()->WindowHeight());
	const float W = 300.0f * Graphics()->ScreenAspect();
	m_CursorPos.x = std::clamp(m_CursorPos.x + x * Scale, 0.0f, W);
	m_CursorPos.y = std::clamp(m_CursorPos.y + y * Scale, 0.0f, 300.0f);
	return true;
}

// The lctrl control panel: a proper, roomy menu down the right side, laid out ONCE here so the
// drawing and the click test can never disagree. Every row is a header, a toggle (a line you turn
// on/off), a stepper (a number), or a button - each with a one-line explanation shown on hover.
namespace {
enum
{
	ROW_HEADER,
	ROW_TOGGLE,
	ROW_STEPPER,
	ROW_BUTTON
};
struct SPanelRow
{
	int m_Type;
	const char *m_pLabel;
	const char *m_pDesc; // shown at the foot of the panel while the row is hovered
	int *m_pVal; // toggle/stepper config field
	int m_Min, m_Max, m_Step; // stepper range
	float m_Y, m_H; // filled by BuildPanel
};
constexpr float PANEL_W = 208.0f;
constexpr float PANEL_X_MARGIN = 6.0f;
constexpr float PANEL_TOP = 14.0f;
constexpr float PANEL_PAD = 9.0f; // inner left/right padding
constexpr float PANEL_HEAD_H = 24.0f; // title + tabs live here, above the rows
constexpr float ROW_GAP = 2.5f;
constexpr int NUM_PANEL_PAGES = 2;
const char *const g_apPanelTabs[NUM_PANEL_PAGES] = {"VIEW", "SETUP"};
// Two pages so nothing is cramped: page 0 is the lines you draw, page 1 is the numbers/behaviour.
int BuildPanel(SPanelRow *pRows, int Page)
{
	int n = 0;
	float y = PANEL_TOP + PANEL_HEAD_H + 4.0f;
	const auto Add = [&](int Type, const char *pLabel, const char *pDesc, int *pVal, int Min, int Max, int Step) {
		const float H = Type == ROW_HEADER ? 12.0f : (Type == ROW_STEPPER ? 17.0f : 15.0f);
		pRows[n] = SPanelRow{Type, pLabel, pDesc, pVal, Min, Max, Step, y, H};
		y += H + ROW_GAP;
		n++;
	};
	if(Page == 0)
	{
		Add(ROW_HEADER, "LINES  ·  what to draw", nullptr, nullptr, 0, 0, 0);
		Add(ROW_TOGGLE, "Route", "the recorded run drawn on the map", &g_Config.m_NullTasDrawPath, 0, 0, 0);
		Add(ROW_TOGGLE, "Look-ahead", "green drift + amber if-you-fire", &g_Config.m_NullTasFirePreview, 0, 0, 0);
		Add(ROW_TOGGLE, "Hook preview", "where a hook grabs and swings you (teal)", &g_Config.m_NullTasHookPreview, 0, 0, 0);
		Add(ROW_TOGGLE, "Weapon laser", "the held weapon's aim line, or hold the laser key", &g_Config.m_NullTasWeaponLaser, 0, 0, 0);
		Add(ROW_TOGGLE, "Predict fire", "the look-ahead assumes you keep firing", &g_Config.m_NullTasPredictFire, 0, 0, 0);
	}
	else
	{
		Add(ROW_HEADER, "TIMING  ·  how it moves", nullptr, nullptr, 0, 0, 0);
		Add(ROW_STEPPER, "Speed", "editor ticks per second while you steer", &g_Config.m_NullTasTps, 1, 50, 2);
		Add(ROW_STEPPER, "Coast", "drift ticks after you let go, then freeze", &g_Config.m_NullTasCoast, 0, 200, 2);
		Add(ROW_STEPPER, "Reach", "how far ahead the look-ahead lines draw", &g_Config.m_NullTasPreviewLen, 10, 150, 5);
		Add(ROW_STEPPER, "Rewind", "ticks jumped back when you hit freeze", &g_Config.m_NullTasFreezeRewindTicks, 1, 200, 2);
		Add(ROW_TOGGLE, "Auto-rewind", "jump back when you slide into freeze", &g_Config.m_NullTasFreezeRewind, 0, 0, 0);
		Add(ROW_TOGGLE, "All weapons", "give the sandbox every weapon", &g_Config.m_NullTasAllWeapons, 0, 0, 0);
	}
	return n;
}
// The slider track of a numeric row (label | track | value), so drawing and clicking agree.
void SliderTrack(const SPanelRow &Row, float PanelX, float &Tx, float &Ty, float &Tw, float &Th)
{
	Th = 3.5f;
	Ty = Row.m_Y + Row.m_H * 0.60f;
	Tx = PanelX + 78.0f;
	Tw = PANEL_W - 78.0f - 34.0f - PANEL_PAD; // room for the value at the right
}
// The pill switch of a toggle row (track + knob), placed at the right of the row.
void SwitchRect(const SPanelRow &Row, float PanelX, float &Sx, float &Sy, float &Sw, float &Sh)
{
	Sw = 20.0f;
	Sh = 9.0f;
	Sx = PanelX + PANEL_W - Sw - PANEL_PAD;
	Sy = Row.m_Y + (Row.m_H - Sh) * 0.5f;
}
} // namespace

void CNullTas::DrawHud() const
{
	// The path and ghost are drawn in world space; the readout is a fixed panel, so map the
	// screen to the interface size for it and put the world mapping back afterwards - this
	// component runs in the middle of the render, so what comes after it expects the world.
	const CScreenRect Saved = Graphics()->GetScreen();
	const float W = 300.0f * Graphics()->ScreenAspect();
	const float H = 300.0f;
	Graphics()->MapScreenToSize(W, H);

	const CCharacter *pChar = m_Sim.Char();
	const vec2 Vel = pChar != nullptr ? pChar->Core()->m_Vel : vec2(0.0f, 0.0f);
	const float Speed = length(Vel);

	const CNetObj_PlayerInput Live = NullHeldInput(GameClient(), g_Config.m_ClDummy);
	// Firing is our own discrete action (the click is swallowed before controls see it), so read
	// the stage, not the input's fire bit, to know time is moving for a shot.
	const bool Driving = Live.m_Direction != 0 || Live.m_Jump || Live.m_Hook || m_FireStage != 0;
	const char *pMotion = pChar == nullptr ? "DEAD - seek back" : (m_PanelOpen ? "PAUSED" : (m_FireStage != 0 ? "FIRING" : (Driving || m_TabHeld ? "DRIVING" : (m_CoastLeft > 0 ? "COASTING" : "STOPPED"))));
	const int Weapon = std::clamp((int)m_RenderCur.m_Weapon, 0, NUM_WEAPONS - 1);
	static const char *s_apWeapon[NUM_WEAPONS] = {"Hammer", "Gun", "Shotgun", "Grenade", "Laser", "Ninja"};

	// Is the tee frozen right now, and is a freeze coming up on the route ahead of the playhead?
	const bool NowFrozen = m_Sim.Frozen();
	const int FreezeLeft = m_Sim.FreezeTicksLeft();
	int FreezeIn = -1;
	for(int i = m_Playhead; i < (int)m_vFrames.size(); i++)
	{
		if(m_vFrames[i].m_Frozen)
		{
			FreezeIn = i - m_Playhead;
			break;
		}
	}

	const float X = 4.0f;
	float Y = 4.0f;
	const float Font = 6.5f;
	const float Line = 8.5f;
	const bool ShowFireLegend = g_Config.m_NullTasFirePreview != 0;
	const bool ShowHookLegend = g_Config.m_NullTasHookPreview != 0;
	float BoxH = 81.0f;
	if(ShowFireLegend)
		BoxH += 10.0f;
	if(ShowHookLegend)
		BoxH += 10.0f;
	if(m_BoostHeld)
		BoxH += 10.0f;
	Graphics()->DrawRect(X, Y, 122.0f, BoxH, ColorRGBA(0.0f, 0.0f, 0.0f, 0.45f), IGraphics::CORNER_ALL, 3.0f);

	TextRender()->TextColor(0.55f, 0.85f, 1.0f, 1.0f);
	TextRender()->Text(X + 3.0f, Y + 2.0f, Font, "TAS EDITOR", -1.0f);
	TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
	Y += Line + 1.0f;

	char aBuf[64];
	str_format(aBuf, sizeof(aBuf), "Tick %d   %.2fs", m_Playhead, m_Playhead / 50.0f);
	TextRender()->Text(X + 3.0f, Y, Font, aBuf, -1.0f);
	Y += Line;
	str_format(aBuf, sizeof(aBuf), "Pos %.0f, %.0f", m_SimPos.x / 32.0f, m_SimPos.y / 32.0f);
	TextRender()->Text(X + 3.0f, Y, Font, aBuf, -1.0f);
	Y += Line;
	str_format(aBuf, sizeof(aBuf), "Speed %.1f   TPS %d", Speed, g_Config.m_NullTasTps);
	TextRender()->Text(X + 3.0f, Y, Font, aBuf, -1.0f);
	Y += Line;
	str_format(aBuf, sizeof(aBuf), "Weapon %s", s_apWeapon[Weapon]);
	TextRender()->Text(X + 3.0f, Y, Font, aBuf, -1.0f);
	Y += Line;

	{
		const int TuneZone = pChar != nullptr ? pChar->GetOverriddenTuneZone() : 0;
		const float FireDelay = (pChar ? m_Sim.Char()->GetTuning(TuneZone) : GameClient()->GetTuning(TuneZone))->GetWeaponFireDelay(Weapon);
		const int MaxTicks = round_to_int(FireDelay * 50.0f);
		const int Now = pChar != nullptr ? pChar->GetReloadTimer() : 0;
		if(Now > 0)
		{
			str_format(aBuf, sizeof(aBuf), "Reload %d/%d t  %.0fms", Now, MaxTicks, FireDelay * 1000.0f);
			TextRender()->TextColor(1.0f, 0.7f, 0.5f, 1.0f);
		}
		else
		{
			str_format(aBuf, sizeof(aBuf), "Reload ready  (%d t / %.0fms)", MaxTicks, FireDelay * 1000.0f);
			TextRender()->TextColor(0.6f, 1.0f, 0.6f, 1.0f);
		}
		TextRender()->Text(X + 3.0f, Y, Font, aBuf, -1.0f);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
		Y += Line;
	}

	TextRender()->TextColor(0.7f, 1.0f, 0.7f, 1.0f);
	TextRender()->Text(X + 3.0f, Y, Font, pMotion, -1.0f);
	TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
	if(NowFrozen)
	{
		TextRender()->TextColor(0.55f, 0.75f, 1.0f, 1.0f);
		if(FreezeLeft > 0)
			str_format(aBuf, sizeof(aBuf), "FROZEN  %dt (%.1fs)", FreezeLeft, FreezeLeft / 50.0f);
		else
			str_copy(aBuf, "IN FREEZE");
		TextRender()->Text(X + 40.0f, Y, Font, aBuf, -1.0f);
	}
	else if(FreezeIn >= 0)
	{
		str_format(aBuf, sizeof(aBuf), "freeze in %dt", FreezeIn);
		TextRender()->TextColor(1.0f, 0.85f, 0.5f, 1.0f);
		TextRender()->Text(X + 40.0f, Y, Font, aBuf, -1.0f);
	}
	TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

	if(ShowFireLegend)
	{
		Y += Line;
		Graphics()->DrawRect(X + 3.0f, Y + 2.5f, 8.0f, 1.5f, ColorRGBA(0.35f, 1.00f, 0.45f, 0.9f), IGraphics::CORNER_NONE, 0.0f);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.8f);
		TextRender()->Text(X + 13.0f, Y, Font, "drift", -1.0f);
		Graphics()->DrawRect(X + 44.0f, Y + 2.5f, 8.0f, 1.5f, ColorRGBA(1.00f, 0.62f, 0.15f, 0.95f), IGraphics::CORNER_NONE, 0.0f);
		TextRender()->Text(X + 54.0f, Y, Font, "if you fire", -1.0f);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
	}
	if(ShowHookLegend)
	{
		Y += Line;
		Graphics()->DrawRect(X + 3.0f, Y + 2.5f, 8.0f, 1.5f, ColorRGBA(0.20f, 0.95f, 0.90f, 0.95f), IGraphics::CORNER_NONE, 0.0f);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.8f);
		TextRender()->Text(X + 13.0f, Y, Font, m_HookAnchorValid ? "hook grabs + swing" : "hook (aim at a wall)", -1.0f);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
	}

	if(m_BoostHeld)
	{
		Y += Line;
		TextRender()->TextColor(1.0f, 0.4f, 0.9f, 1.0f);
		if(!m_BoostValid)
			str_copy(aBuf, "BOOST: no useful shot here");
		else
		{
			const char *pDir = m_BoostDir < 0 ? "hold A" : (m_BoostDir > 0 ? "hold D" : "no move");
			str_format(aBuf, sizeof(aBuf), "BOOST: aim set  ·  %s", pDir);
		}
		TextRender()->Text(X + 3.0f, Y, Font, aBuf, -1.0f);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
	}

	// The timeline: a slim bar with the run so far filled in and the playhead marked.
	const int Len = (int)m_vFrames.size();
	const float BarX = 24.0f, BarW = W - 48.0f, BarY = H - 20.0f, BarH = 5.0f;
	Graphics()->DrawRect(BarX, BarY, BarW, BarH, ColorRGBA(1.0f, 1.0f, 1.0f, 0.10f), IGraphics::CORNER_ALL, 2.0f);
	if(Len > 0)
	{
		int WStart = 0;
		int WCur = std::clamp(m_vFrames[0].m_Input.m_WantedWeapon - 1, 0, NUM_WEAPONS - 1);
		for(int i = 1; i <= Len; i++)
		{
			const int Wp = i < Len ? std::clamp(m_vFrames[i].m_Input.m_WantedWeapon - 1, 0, NUM_WEAPONS - 1) : -1;
			if(Wp != WCur)
			{
				const float A = BarX + BarW * (float)WStart / (float)Len;
				const float B = BarX + BarW * (float)i / (float)Len;
				ColorRGBA Col = CNullWeaponLines::ColorOf(WCur);
				Col.a = 0.7f;
				Graphics()->DrawRect(A, BarY - 3.5f, std::max(1.0f, B - A), 2.0f, Col, IGraphics::CORNER_NONE, 0.0f);
				WStart = i;
				WCur = Wp;
			}
		}
		int RunStart = -1;
		for(int i = 0; i <= Len; i++)
		{
			const bool Frozen = i < Len && m_vFrames[i].m_Frozen;
			if(Frozen && RunStart < 0)
				RunStart = i;
			else if(!Frozen && RunStart >= 0)
			{
				const float A = BarX + BarW * (float)RunStart / (float)Len;
				const float B = BarX + BarW * (float)i / (float)Len;
				Graphics()->DrawRect(A, BarY, std::max(1.0f, B - A), BarH, ColorRGBA(0.55f, 0.80f, 1.0f, 0.55f), IGraphics::CORNER_NONE, 0.0f);
				RunStart = -1;
			}
		}
		const float Frac = std::clamp((float)m_Playhead / (float)Len, 0.0f, 1.0f);
		Graphics()->DrawRect(BarX, BarY + BarH - 1.5f, BarW * Frac, 1.5f, ColorRGBA(0.4f, 1.0f, 0.5f, 0.85f), IGraphics::CORNER_NONE, 0.0f);
		Graphics()->DrawRect(BarX + BarW * Frac - 1.0f, BarY - 2.0f, 2.0f, BarH + 4.0f, ColorRGBA(1.0f, 1.0f, 1.0f, 0.95f), IGraphics::CORNER_ALL, 1.0f);
	}
	str_format(aBuf, sizeof(aBuf), "%d / %d", m_Playhead, Len);
	TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.7f);
	TextRender()->Text(BarX, BarY - 8.5f, Font, aBuf, -1.0f);
	TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

	// The lctrl control panel: a plain, labelled menu down the right side, with binds at the foot.
	if(m_PanelOpen)
		DrawPanel(W, H, Font);

	// A one-line reminder of the controls at the very bottom, faint.
	char aHint[64];
	str_format(aHint, sizeof(aHint), "press %s for the menu, settings and controls", KeyName(g_Config.m_NullTasKeyMenu));
	const char *pHint = aHint;
	const float HintW = TextRender()->TextWidth(Font, pHint, -1, -1.0f);
	TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.5f);
	TextRender()->Text((W - HintW) / 2.0f, H - Line - 1.0f, Font, pHint, -1.0f);
	TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

	Graphics()->MapScreen(Saved);
}

void CNullTas::DrawPanel(float W, float H, float Font) const
{
	SPanelRow aRows[24];
	const int NumRows = BuildPanel(aRows, m_PanelPage);
	const float PanelX = W - PANEL_W - PANEL_X_MARGIN;
	const float PanelBottom = aRows[NumRows - 1].m_Y + aRows[NumRows - 1].m_H;

	const ColorRGBA Accent(0.36f, 0.73f, 1.00f, 1.0f);
	const float Lab = Font; // row label size
	const float Small = Font - 0.5f;

	// Live keys (rebindable) for the footer, so the reference is always correct.
	char aKeys1[96], aKeys2[96];
	str_format(aKeys1, sizeof(aKeys1), "%s menu   %s flow   %s / %s seek",
		KeyName(g_Config.m_NullTasKeyMenu), KeyName(g_Config.m_NullTasKeyFlow),
		KeyName(g_Config.m_NullTasKeySeekBack), KeyName(g_Config.m_NullTasKeySeekFwd));
	str_format(aKeys2, sizeof(aKeys2), "%s / %s speed   1-5 weapon   %s laser   %s boost",
		KeyName(g_Config.m_NullTasKeySpeedDown), KeyName(g_Config.m_NullTasKeySpeedUp),
		KeyName(g_Config.m_NullTasKeyLaser), KeyName(g_Config.m_NullTasKeyBoost));
	const char *apKeyLines[2] = {aKeys1, aKeys2};
	// The hovered-row explanation sits at PanelBottom + 4.5 in the Small font; the key reference has
	// to start below its full line height or the two print on top of each other. Reserve the line
	// plus a little breathing room, then place the keys under it.
	const float DescBlockH = Small + 6.0f;
	const float KeysTop = PanelBottom + 4.5f + DescBlockH;
	const float TotalH = KeysTop - PANEL_TOP + 2.0f * 7.0f + 5.0f;

	// The card: a dark fill, a hairline border and an accent cap, so it reads as a designed panel
	// rather than boxes on the map.
	Graphics()->DrawRect(PanelX - 1.0f, PANEL_TOP - 1.0f, PANEL_W + 2.0f, TotalH + 2.0f, ColorRGBA(0.30f, 0.45f, 0.65f, 0.25f), IGraphics::CORNER_ALL, 4.0f);
	Graphics()->DrawRect(PanelX, PANEL_TOP, PANEL_W, TotalH, ColorRGBA(0.04f, 0.05f, 0.08f, 0.92f), IGraphics::CORNER_ALL, 4.0f);

	// ---- header: accent tab, title, and the two-page segmented control ----
	Graphics()->DrawRect(PanelX + PANEL_PAD, PANEL_TOP + 6.0f, 2.5f, 10.0f, Accent, IGraphics::CORNER_ALL, 1.0f);
	TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.96f);
	TextRender()->Text(PanelX + PANEL_PAD + 6.0f, PANEL_TOP + 5.5f, Font + 1.5f, "TAS CONTROL", -1.0f);
	TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
	{
		const float SegW = 74.0f, SegH = 12.0f, SegX = PanelX + PANEL_W - SegW - PANEL_PAD, SegY = PANEL_TOP + 5.0f;
		Graphics()->DrawRect(SegX, SegY, SegW, SegH, ColorRGBA(0.10f, 0.12f, 0.16f, 0.95f), IGraphics::CORNER_ALL, 3.0f);
		const float TabW = SegW / (float)NUM_PANEL_PAGES;
		for(int p = 0; p < NUM_PANEL_PAGES; p++)
		{
			const float tx = SegX + p * TabW;
			const bool Cur = p == m_PanelPage;
			if(Cur)
				Graphics()->DrawRect(tx + 1.0f, SegY + 1.0f, TabW - 2.0f, SegH - 2.0f, Accent, IGraphics::CORNER_ALL, 2.5f);
			const float Tw = TextRender()->TextWidth(Small, g_apPanelTabs[p], -1, -1.0f);
			if(Cur)
				TextRender()->TextColor(0.04f, 0.06f, 0.1f, 1.0f);
			else
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.6f);
			TextRender()->Text(tx + (TabW - Tw) / 2.0f, SegY + 3.0f, Small, g_apPanelTabs[p], -1.0f);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
		}
	}
	// a hairline under the header
	Graphics()->DrawRect(PanelX + PANEL_PAD, PANEL_TOP + PANEL_HEAD_H - 2.0f, PANEL_W - 2.0f * PANEL_PAD, 0.5f, ColorRGBA(1.0f, 1.0f, 1.0f, 0.10f), IGraphics::CORNER_NONE, 0.0f);

	// ---- rows ----
	const char *pHoverDesc = nullptr;
	for(int i = 0; i < NumRows; i++)
	{
		const SPanelRow &R = aRows[i];
		const bool RowHover = m_CursorPos.x >= PanelX && m_CursorPos.x <= PanelX + PANEL_W && m_CursorPos.y >= R.m_Y && m_CursorPos.y <= R.m_Y + R.m_H;
		if(RowHover && R.m_pDesc != nullptr)
			pHoverDesc = R.m_pDesc;
		const float MidY = R.m_Y + R.m_H * 0.5f;

		if(R.m_Type == ROW_HEADER)
		{
			TextRender()->TextColor(Accent.r, Accent.g, Accent.b, 0.85f);
			TextRender()->Text(PanelX + PANEL_PAD, R.m_Y + 2.0f, Small, R.m_pLabel, -1.0f);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			continue;
		}
		if(RowHover)
			Graphics()->DrawRect(PanelX + 3.0f, R.m_Y, PANEL_W - 6.0f, R.m_H, ColorRGBA(1.0f, 1.0f, 1.0f, 0.05f), IGraphics::CORNER_ALL, 3.0f);

		if(R.m_Type == ROW_TOGGLE)
		{
			const bool On = R.m_pVal != nullptr && *R.m_pVal != 0;
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, On ? 0.95f : 0.62f);
			TextRender()->Text(PanelX + PANEL_PAD, MidY - Lab * 0.5f, Lab, R.m_pLabel, -1.0f);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			// A pill switch: track + a knob that sits right when on, left when off.
			float sx, sy, sw, sh;
			SwitchRect(R, PanelX, sx, sy, sw, sh);
			Graphics()->DrawRect(sx, sy, sw, sh, On ? ColorRGBA(Accent.r, Accent.g, Accent.b, 0.85f) : ColorRGBA(0.18f, 0.21f, 0.27f, 0.95f), IGraphics::CORNER_ALL, sh * 0.5f);
			const float Kd = sh - 2.0f;
			const float kx = On ? sx + sw - Kd - 1.0f : sx + 1.0f;
			Graphics()->DrawRect(kx, sy + 1.0f, Kd, Kd, On ? ColorRGBA(0.04f, 0.06f, 0.1f, 1.0f) : ColorRGBA(0.75f, 0.78f, 0.85f, 1.0f), IGraphics::CORNER_ALL, Kd * 0.5f);
		}
		else if(R.m_Type == ROW_STEPPER)
		{
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.8f);
			TextRender()->Text(PanelX + PANEL_PAD, MidY - Lab * 0.5f, Lab, R.m_pLabel, -1.0f);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			float tx, ty, tw, th;
			SliderTrack(R, PanelX, tx, ty, tw, th);
			const int Val = R.m_pVal != nullptr ? *R.m_pVal : 0;
			const float Frac = R.m_Max > R.m_Min ? std::clamp((float)(Val - R.m_Min) / (float)(R.m_Max - R.m_Min), 0.0f, 1.0f) : 0.0f;
			Graphics()->DrawRect(tx, ty, tw, th, ColorRGBA(0.16f, 0.19f, 0.25f, 0.95f), IGraphics::CORNER_ALL, th * 0.5f);
			Graphics()->DrawRect(tx, ty, std::max(th, tw * Frac), th, ColorRGBA(Accent.r, Accent.g, Accent.b, 0.85f), IGraphics::CORNER_ALL, th * 0.5f);
			Graphics()->DrawRect(tx + tw * Frac - 1.5f, ty - 2.5f, 3.0f, th + 5.0f, ColorRGBA(0.95f, 0.97f, 1.0f, 1.0f), IGraphics::CORNER_ALL, 1.5f);
			char aVal[16];
			str_format(aVal, sizeof(aVal), "%d", Val);
			const float Vw = TextRender()->TextWidth(Lab, aVal, -1, -1.0f);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.9f);
			TextRender()->Text(PanelX + PANEL_W - PANEL_PAD - Vw, MidY - Lab * 0.5f, Lab, aVal, -1.0f);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
		}
	}

	// ---- footer: the hovered row's explanation, then the live keys ----
	Graphics()->DrawRect(PanelX + PANEL_PAD, PanelBottom + 2.0f, PANEL_W - 2.0f * PANEL_PAD, 0.5f, ColorRGBA(1.0f, 1.0f, 1.0f, 0.10f), IGraphics::CORNER_NONE, 0.0f);
	TextRender()->TextColor(Accent.r, Accent.g, Accent.b, 0.85f);
	TextRender()->Text(PanelX + PANEL_PAD, PanelBottom + 4.5f, Small, pHoverDesc != nullptr ? pHoverDesc : "hover a row for what it does", -1.0f);
	TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
	float ky = KeysTop + 0.5f;
	for(int i = 0; i < 2; i++)
	{
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.5f);
		TextRender()->Text(PanelX + PANEL_PAD, ky, Small - 0.5f, apKeyLines[i], -1.0f);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
		ky += 7.0f;
	}

	// The cursor, a small accent arrow-like diamond at the panel mouse position.
	Graphics()->TextureClear();
	Graphics()->QuadsBegin();
	Graphics()->SetColor(Accent.r, Accent.g, Accent.b, 1.0f);
	const vec2 C = m_CursorPos;
	const float Rd = 3.0f;
	const IGraphics::CFreeformItem Cursor(C.x, C.y - Rd, C.x + Rd, C.y, C.x - Rd, C.y, C.x, C.y + Rd);
	Graphics()->QuadsDrawFreeform(&Cursor, 1);
	Graphics()->QuadsEnd();
}

void CNullTas::SelectWeapon(int Weapon)
{
	CCharacter *pChar = m_Sim.Char();
	if(pChar == nullptr || Weapon < 0 || Weapon >= NUM_WEAPONS)
		return;
	if(Weapon == WEAPON_NINJA || !pChar->GetWeaponGot(Weapon))
		return; // only weapons the tee actually holds - pick one up in the sandbox to get more
	m_CurWeapon = Weapon;
	pChar->SelectSandboxWeapon(Weapon); // instant: clear the old queued/input selection too
	// A HELD press (odd counter) is released so a switch never lands the tee mid-fire, but a shot
	// you have ARMED and not yet spent is KEPT: switching weapon and then wanting that click to go
	// off on the new weapon is exactly what a run needs, and dropping it was eating the shot.
	if((m_FireSeq & 1) != 0)
	{
		m_FireSeq++;
		if(m_FireStage == 2)
			m_FireStage = 0;
	}
	m_RenderCur = m_RenderPrev = BuildSnap(); // reflect it on screen at once
}

void CNullTas::PanelClick()
{
	const float W = 300.0f * Graphics()->ScreenAspect();
	const float PanelX = W - PANEL_W - PANEL_X_MARGIN;

	// The header segmented control: click a tab to switch page.
	{
		const float SegW = 74.0f, SegH = 12.0f, SegX = PanelX + PANEL_W - SegW - PANEL_PAD, SegY = PANEL_TOP + 5.0f;
		if(m_CursorPos.y >= SegY && m_CursorPos.y <= SegY + SegH && m_CursorPos.x >= SegX && m_CursorPos.x <= SegX + SegW)
		{
			const float TabW = SegW / (float)NUM_PANEL_PAGES;
			m_PanelPage = std::clamp((int)((m_CursorPos.x - SegX) / TabW), 0, NUM_PANEL_PAGES - 1);
			return;
		}
	}

	SPanelRow aRows[24];
	const int NumRows = BuildPanel(aRows, m_PanelPage);
	for(int i = 0; i < NumRows; i++)
	{
		const SPanelRow &R = aRows[i];
		const bool InRow = m_CursorPos.x >= PanelX && m_CursorPos.x <= PanelX + PANEL_W && m_CursorPos.y >= R.m_Y && m_CursorPos.y <= R.m_Y + R.m_H;
		if(R.m_Type == ROW_TOGGLE)
		{
			// The whole row is the hit area - click anywhere on it to flip the switch.
			if(InRow && R.m_pVal != nullptr)
			{
				*R.m_pVal ^= 1;
				// All-weapons is not just a flag: it re-arms the sandbox and re-sims the run.
				if(R.m_pVal == &g_Config.m_NullTasAllWeapons)
				{
					m_Sim.EnableSandboxWeapons(g_Config.m_NullTasAllWeapons != 0);
					Reseek();
				}
				return;
			}
		}
		else if(R.m_Type == ROW_STEPPER && R.m_pVal != nullptr && InRow)
		{
			// Click anywhere on the slider track to set the value at that position, snapped to step.
			float tx, ty, tw, th;
			SliderTrack(R, PanelX, tx, ty, tw, th);
			if(m_CursorPos.x >= tx - 3.0f && m_CursorPos.x <= tx + tw + 3.0f)
			{
				const float Frac = std::clamp((m_CursorPos.x - tx) / tw, 0.0f, 1.0f);
				const int Raw = R.m_Min + round_to_int(Frac * (float)(R.m_Max - R.m_Min));
				const int Snapped = R.m_Step > 0 ? R.m_Min + ((Raw - R.m_Min + R.m_Step / 2) / R.m_Step) * R.m_Step : Raw;
				*R.m_pVal = std::clamp(Snapped, R.m_Min, R.m_Max);
				return;
			}
		}
	}

	// The timeline: click anywhere along it to seek there instantly (coords match DrawHud).
	const float BarX = 24.0f, BarW = W - 48.0f, BarY = 300.0f - 20.0f;
	if(m_CursorPos.x >= BarX && m_CursorPos.x <= BarX + BarW && m_CursorPos.y >= BarY - 6.0f && m_CursorPos.y <= BarY + 11.0f)
	{
		const int Len = (int)m_vFrames.size();
		if(Len > 0)
		{
			const float Frac = std::clamp((m_CursorPos.x - BarX) / BarW, 0.0f, 1.0f);
			ScrubTo(round_to_int(Frac * Len));
		}
	}
}

bool CNullTas::OnInput(const IInput::CEvent &Event)
{
	if(m_State != STATE_EDIT || DialogActive() || GameClient()->m_Menus.IsActive())
		return false;

	// The console, chat and in-game menu sit earlier in the input stack, so if we are reached
	// they did not want the key. ESC is left alone so the menu still opens over the editor.
	if(Event.m_Key == KEY_ESCAPE)
		return false;

	const bool Press = (Event.m_Flags & IInput::FLAG_PRESS) != 0;
	const bool Release = (Event.m_Flags & IInput::FLAG_RELEASE) != 0;

	const int Key = Event.m_Key;

	// The tee's own controls stay fixed - the mouse fires/steers, the number row picks a weapon.
	if(Key == KEY_MOUSE_1)
	{
		if(m_PanelOpen)
		{
			if(Press)
				PanelClick();
			return true; // the panel owns the mouse while it is up
		}
		// Driving: a click arms exactly ONE shot, and only when nothing is already in flight, so
		// a shot can never start on its own and a click is never dropped or doubled.
		if(Press && m_FireStage == 0 && m_CurWeapon != WEAPON_NINJA)
			m_FireStage = 1;
		return true;
	}
	if(Key == KEY_MOUSE_WHEEL_UP)
	{
		if(Press)
			ScrubTo(m_Playhead + 1);
		return true;
	}
	if(Key == KEY_MOUSE_WHEEL_DOWN)
	{
		if(Press)
			ScrubTo(m_Playhead - 1);
		return true;
	}
	if(Key >= KEY_1 && Key <= KEY_5)
	{
		if(Press && !m_PanelOpen)
			SelectWeapon(Key - KEY_1);
		return true;
	}

	// The editor's own actions, now on REBINDABLE keys (defaults LCTRL/TAB/arrows/B; the laser
	// key is polled where it is drawn). Assign them on the TAS settings page.
	if(Key == g_Config.m_NullTasKeyMenu)
	{
		if(Press)
		{
			m_PanelOpen = !m_PanelOpen;
			// The mouse stays relative; OnCursorMove feeds the virtual panel cursor. Centre it here.
			if(m_PanelOpen)
				m_CursorPos = vec2(300.0f * Graphics()->ScreenAspect() * 0.5f, 150.0f);
		}
		return true;
	}
	if(Key == g_Config.m_NullTasKeyFlow)
	{
		if(Press)
			m_TabHeld = true;
		if(Release)
			m_TabHeld = false;
		return true;
	}
	if(Key == g_Config.m_NullTasKeySpeedUp)
	{
		if(Press)
			g_Config.m_NullTasTps = std::min(50, g_Config.m_NullTasTps + 2);
		return true;
	}
	if(Key == g_Config.m_NullTasKeySpeedDown)
	{
		if(Press)
			g_Config.m_NullTasTps = std::max(1, g_Config.m_NullTasTps - 2);
		return true;
	}
	if(Key == g_Config.m_NullTasKeySeekBack)
	{
		if(Press)
			ScrubTo(m_Playhead - 1);
		return true;
	}
	if(Key == g_Config.m_NullTasKeySeekFwd)
	{
		if(Press)
			ScrubTo(m_Playhead + 1);
		return true;
	}
	if(Key == g_Config.m_NullTasKeyBoost)
	{
		// Boost assist toggle: capture where you are looking and show the best fire aim to use.
		if(Press && !m_PanelOpen)
		{
			m_BoostHeld = !m_BoostHeld;
			if(m_BoostHeld)
			{
				const CNetObj_PlayerInput Live = NullHeldInput(GameClient(), g_Config.m_ClDummy);
				m_BoostDesired = vec2((float)Live.m_TargetX, (float)Live.m_TargetY);
				ComputeBoostAim();
			}
		}
		return true;
	}

	// While the panel is up the tee is paused and the mouse is a cursor, so swallow movement
	// too. Otherwise WASD, jump, hook and the mouse fall through to Controls and steer the
	// ghost (the real tee is frozen on its way out in OverrideInput).
	return m_PanelOpen;
}

void CNullTas::OnConsoleInit()
{
	Console()->Register("tas_editor", "", CFGFLAG_CLIENT, ConTasEditor, this,
		"Open or close the TAS editor while TAS is enabled");
	Console()->Register("null_tas_save", "s[name]", CFGFLAG_CLIENT, [](IConsole::IResult *pResult, void *pUser) {
		auto &Tas = *static_cast<CNullTas *>(pUser);
		if(OpenKrx::NullProfileActive())
			Tas.Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "null/tas",
				Tas.Save(pResult->GetString(0)) ? "Run saved." : "Could not save the run.");
	}, this, "Save the current Null TAS run");
	Console()->Register("null_tas_load", "s[name]", CFGFLAG_CLIENT, [](IConsole::IResult *pResult, void *pUser) {
		auto &Tas = *static_cast<CNullTas *>(pUser);
		if(!OpenKrx::NullProfileActive())
			return;
		const char *pName = pResult->GetString(0);
		const bool Loaded = !Tas.Editing() && Tas.Load(pName);
		Tas.Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "null/tas",
			Loaded ? "Run loaded." : "Could not load the run.");
	}, this, "Load a local NTAS run");
	Console()->Register("null_tas_play", "", CFGFLAG_CLIENT, [](IConsole::IResult *, void *pUser) {
		auto &Tas = *static_cast<CNullTas *>(pUser);
		if(Tas.Active())
			Tas.TogglePlay();
	}, this, "Start or stop playback of the loaded Null TAS run");
}

void CNullTas::ConTasEditor(IConsole::IResult *pResult, void *pUserData)
{
	CNullTas *pThis = static_cast<CNullTas *>(pUserData);
	if(pThis->Active())
		pThis->ToggleEdit();
}
