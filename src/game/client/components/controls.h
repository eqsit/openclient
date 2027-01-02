/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#ifndef GAME_CLIENT_COMPONENTS_CONTROLS_H
#define GAME_CLIENT_COMPONENTS_CONTROLS_H

#include <base/vmath.h>

#include <engine/client.h>
#include <engine/console.h>
#include <engine/keys.h>

#include <generated/protocol.h>

#include <game/client/component.h>
#include <game/client/krx_input.h>

#include <bitset>

class CControls : public CComponent
{
public:
	float GetMinMouseDistance() const;
	float GetMaxMouseDistance() const;

	enum class EMouseInputType
	{
		ABSOLUTE,
		RELATIVE,
		AUTOMATED,
	};

	vec2 m_aMousePos[NUM_DUMMIES];
	vec2 m_aMousePosOnAction[NUM_DUMMIES];
	vec2 m_aTargetPos[NUM_DUMMIES];

	EMouseInputType m_aMouseInputType[NUM_DUMMIES];

	int m_aAmmoCount[NUM_WEAPONS];

	int m_aLastSendTick[NUM_DUMMIES] = {-1, -1};
	int64_t m_LastMenuSendTime = 0;
	CNetObj_PlayerInput m_aInputData[NUM_DUMMIES];
	CNetObj_PlayerInput m_aLastData[NUM_DUMMIES];
	// One outgoing packet can be lost. Keep the shot's aim for one
	// more prediction tick without repeating the press or delaying input.
	struct CShotBackup
	{
		int m_Tick = -1;
		int m_Slot = -1;
		int m_ClientId = -1;
		int m_Profile = -1;
	};
	CShotBackup m_ShotBackup;
	// Physical key state stays separate from Avoid's injected hook input.
	bool m_aPhysicalFire[NUM_DUMMIES] = {};
	int m_aPhysicalHook[NUM_DUMMIES] = {};
	int m_aNrxReleaseTick[NUM_DUMMIES] = {};
	bool m_aFastAutoHook[NUM_DUMMIES] = {};
	bool m_NrxFlyWasSelected = false;
	bool m_NrxFlyWasActive = false;
	int m_PhysicalJump = 0;
	struct CManualJump
	{
		std::bitset<KEY_LAST> m_Keys;
		bool m_Held = false;
		bool m_Suppressed = false;
		bool m_Consumed = false;
	} m_aManualJump[NUM_DUMMIES]{};
	void ReleaseJumpKey(int Key);
	bool m_SubTickAction = false;
	void FinishSubTick();
	int m_aInputDirectionLeft[NUM_DUMMIES];
	int m_aInputDirectionRight[NUM_DUMMIES];
	int m_aShowHookColl[NUM_DUMMIES];
	OpenKrx::CSimpleInputState m_aKrxInput[NUM_DUMMIES];

	CControls();
	int Sizeof() const override { return sizeof(*this); }

	void OnReset() override;
	void OnRender() override;
	void OnMessage(int MsgType, void *pRawMsg) override;
	bool OnCursorMove(float x, float y, IInput::ECursorType CursorType) override;
	void OnConsoleInit() override;
	virtual void OnPlayerDeath();

	int SnapInput(int *pData);
	void ClampMousePos();
	void ResetInput(int Dummy, bool PreserveKeys = false);
	void ResetProfileInput();
	void ReleaseDummyButtons(int Slot, bool Swapping);

private:
	std::bitset<KEY_LAST> m_aFireKeys[NUM_DUMMIES];
	std::bitset<KEY_LAST> m_aHookKeys[NUM_DUMMIES];
	enum class EDummySource
	{
		NONE,
		COPY,
		CONTROL,
		FLY,
	};
	struct CDummyButtons
	{
		int m_Fire = -1;
		EDummySource m_FireSource = EDummySource::NONE;
		EDummySource m_Hook = EDummySource::NONE;
		EDummySource m_Jump = EDummySource::NONE;
	};
	CDummyButtons m_DummyButtons;
	static void ConKeyInputState(IConsole::IResult *pResult, void *pUserData);
	static void ConKeyInputCounter(IConsole::IResult *pResult, void *pUserData);
	static void ConKeyInputSet(IConsole::IResult *pResult, void *pUserData);
	static void ConKeyInputNextPrevWeapon(IConsole::IResult *pResult, void *pUserData);
	static void ConTpToCursor(IConsole::IResult *pResult, void *pUserData);
	static void ConTpDummyToCursor(IConsole::IResult *pResult, void *pUserData);
	vec2 CursorWorldPos() const;
	void SendPracticeTeleportToCursor(int Conn);
};
#endif