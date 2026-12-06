#ifndef GAME_CLIENT_NULLCLIENT_REPORTS_H
#define GAME_CLIENT_NULLCLIENT_REPORTS_H
#include "controller.h"
#include "report_analysis.h"

#include <array>
#include <deque>
#include <optional>
#include <string>
#include <vector>
class CGameClient;
class IStorage;
namespace OpenKrx::NullClient
{
	struct CReportTiming
	{
		int m_TotalUs = 0, m_InitializeUs = 0, m_DecideUs = 0, m_PathUs = 0, m_JumpUs = 0;
		uint64_t m_Steps = 0, m_Copies = 0;
	};
	class CReports
	{
		struct CFrame
		{
			struct CTee
			{
				int m_Id;
				char m_aName[MAX_NAME_LENGTH];
				vec2 m_Pos, m_Vel, m_HookPos;
				int m_Freeze, m_Deep, m_Live, m_Weapon, m_Grounded, m_Reload, m_Jumped, m_HookState, m_Hooked;
			};
			struct CShot
			{
				int m_Id, m_Owner, m_Weapon, m_StartTick;
				vec2 m_Pos, m_Start, m_Direction;
			};

			int m_Tick, m_PredTick, m_Slot, m_Target, m_Moves, m_PredictionMs, m_Own;
			int m_Life, m_React, m_HasPlan, m_WeaponAction, m_TimingTick;
			const char *m_pStage;
			CReportTiming m_Timing;
			CNetObj_PlayerInput m_Input, m_Plan;
			std::optional<int> m_Ping;
			std::optional<CNetObj_PlayerInput> m_Sent;
			std::vector<CTee> m_vTees;
			std::vector<CShot> m_vShots;
			std::string Serialize() const;
		};
		class CFrameHistory
		{
			std::vector<CFrame> m_vFrames;
			size_t m_Oldest = 0;

		public:
			CFrame &Append(size_t Capacity);
			const CFrame &At(size_t Index) const { return m_vFrames[(m_Oldest + Index) % m_vFrames.size()]; }
			size_t Size() const { return m_vFrames.size(); }
			void Clear()
			{
				m_vFrames.clear();
				m_Oldest = 0;
			}
		};
		struct CSlot
		{
			int m_Id = -1, m_LastTick = -1, m_LastReport = -1000, m_LastTrace = -1000, m_LastSlow = -1000;
			bool m_Alive = false, m_Frozen = false;
			CFrameHistory m_TraceFrames;
			CFrameHistory m_AutopsyFrames;
			std::deque<CAutopsyFrame> m_vEvidence;
			CReportTiming m_Timing;
			int m_TimingTick = -1;
			int m_Target = -1;
			std::array<bool, MAX_CLIENTS> m_aActive{};
			std::array<bool, MAX_CLIENTS> m_aFrozen{};
		};
		std::array<CSlot, 2> m_aSlots;
		void CaptureFrame(CFrame &Frame, CGameClient *pClient, int Slot, const CController &Controller, const CNetObj_PlayerInput &Raw, CAutopsyFrame *pEvidence) const;

	public:
		void Reset() { m_aSlots = {}; }
		void Timing(int Slot, int Tick, CReportTiming Measurement)
		{
			m_aSlots[Slot].m_Timing = Measurement;
			m_aSlots[Slot].m_TimingTick = Tick;
		}
		void Update(CGameClient *pClient, const std::array<CController, 2> &Controllers, const std::array<CNetObj_PlayerInput, 2> &Raw, const std::array<int, 2> &Targets);
		bool Dump(CGameClient *pClient, int Slot, bool Autopsy, const char *pReason);
		void Kill(CGameClient *pClient, int Killer, int Victim);
		bool Clear(IStorage *pStorage, bool Autopsy);
	};
}
#endif
