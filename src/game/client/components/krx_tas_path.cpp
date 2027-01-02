#include "krx_tas.h"

#include <game/client/avoid/avoid.h>
#include <game/client/krx/tile_editor.h>

#include <base/str.h>

#include <engine/client.h>
#include <engine/graphics.h>
#include <engine/shared/client_profile.h>
#include <engine/shared/config.h>

#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>
#include <game/collision.h>
#include <game/mapitems.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <queue>
#include <numeric>
#include <random>

namespace OpenKrx
{
	void CKrxTas::CancelPathFinding()
	{
		if(m_pPathCancel)
			m_pPathCancel->store(true);
		if(m_PathFuture.valid())
			m_PathFuture.get();
		m_pPathCancel.reset();
		m_FieldBuildPending = false;
		m_PathDirty = false;
		ResetFollowPath();
	}
	namespace
	{
		vec2 TileCenter(vec2 Position)
		{
			return vec2((int)(Position.x / 32.0f) * 32.0f + 16, (int)(Position.y / 32.0f) * 32.0f + 16);
		}
	}

	void CKrxTas::ResetFollowPath()
	{
		m_FollowGoal.reset();
	}

	const CFlowField *CKrxTas::FollowPlayerField(vec2 Goal)
	{
		UpdatePathFinding();
		if(m_FollowGoal == Goal)
			return &m_FollowField;
		const int Width = m_FlowField.Width(), Height = m_FlowField.Height();
		if(Width <= 0 || Height <= 0)
			return nullptr;
		std::vector<unsigned char> vBlocked, vFinishes;
		PathTiles(vBlocked, vFinishes, Goal);
		m_FollowGoal.reset();
		if(m_FollowField.Width() != Width || m_FollowField.Height() != Height)
			m_FollowField.Resize(Width, Height);
		if(!m_FollowField.BuildGoals({Goal}, vBlocked, vFinishes, nullptr))
			return nullptr;
		m_FollowGoal = Goal;
		return &m_FollowField;
	}

	bool CKrxTas::PathTileBlocked(int Index, unsigned char EditorTile, bool TeleportGoal) const
	{
		const int Tile = Collision()->GetTileIndex(Index), Front = Collision()->GetFrontTileIndex(Index);
		const bool Tele = Collision()->IsTeleport(Index) || Collision()->IsEvilTeleport(Index) ||
			Collision()->IsCheckTeleport(Index) || Collision()->IsCheckEvilTeleport(Index);
		// 3410e0: a tele-in explicitly selected as a finish is traversable.
		if(Tele && TeleportGoal)
			return false;
		// New KRX's light-tile branch calls both getters but does not consume
		// their results before returning blocked. Preserve the observed result.
		const bool Freeze = Tile == TILE_FREEZE || Front == TILE_FREEZE;
		const auto Blocked = [](int T) { return T == TILE_SOLID || T == TILE_NOHOOK || T == TILE_DEATH || T == TILE_DFREEZE; };
		return Freeze || Blocked(Tile) || Blocked(Front) || Tele || (EditorTile & TileEditor::TUNNEL);
	}

	void CKrxTas::PathTiles(std::vector<unsigned char> &vBlocked, std::vector<unsigned char> &vFinishes, std::optional<vec2> FollowGoal) const
	{
		const int Width = m_FlowField.Width(), Height = m_FlowField.Height();
		vBlocked.resize((size_t)Width * Height);
		vFinishes.resize(vBlocked.size());
		for(int Y = 0; Y < Height; ++Y)
			for(int X = 0; X < Width; ++X)
			{
				const size_t Cell = (size_t)Y * Width + X;
				const vec2 Corner(X * 32.0f, Y * 32.0f);
				const int Index = Collision()->GetPureMapIndex(Corner);
				const unsigned char EditorTile = m_vTunnels[Cell];
				const bool TeleportGoal = FollowGoal ? *FollowGoal == Corner : (EditorTile & TileEditor::FINISH) != 0;
				vBlocked[Cell] = PathTileBlocked(Index, EditorTile, TeleportGoal);
				// The Gaussian pass skips raw game-layer finish tiles.
				vFinishes[Cell] = Collision()->GetTileIndex(Index) == TILE_FINISH;
			}
	}

	std::vector<vec2> CKrxTas::EditorGoals()
	{
		const int Width = m_FlowField.Width(), Height = m_FlowField.Height();
		// Keep off-map strokes in the editor, but only seed the field with
		// traversable cells. Otherwise an empty build is retried every frame.
		const auto CollectGoals = [&] {
			auto vGoals = TileEditor::Goals(m_vTunnels, Width, Height);
			std::erase_if(vGoals, [&](vec2 Goal) {
				return PathTileBlocked(Collision()->GetPureMapIndex(Goal), TileEditor::FINISH, true);
			});
			return vGoals;
		};
		auto vGoals = CollectGoals();
		if(vGoals.empty())
		{
			AutoFinish();
			vGoals = CollectGoals();
		}
		return vGoals;
	}

	const CFlowField *CKrxTas::PilotField()
	{
		UpdatePathFinding();
		// The worker owns a separate field. Do not start a duplicate synchronous build.
		if(m_FlowField.Ready())
			return &m_FlowField;
		if(m_FieldBuildPending)
			return nullptr;
		if(Client()->State() != IClient::STATE_ONLINE || m_FlowField.Width() <= 0 || m_FlowField.Height() <= 0)
			return nullptr;
		const auto vGoals = EditorGoals();
		if(vGoals.empty())
			return nullptr;
		std::vector<unsigned char> vBlocked, vFinishes;
		PathTiles(vBlocked, vFinishes);
		m_Goal = vGoals.front();
		return m_FlowField.BuildGoals(vGoals, vBlocked, vFinishes) ? &m_FlowField : nullptr;
	}

	void CKrxTas::UpdatePathFinding()
	{
		const bool Playing = (GameClient()->m_Controls.m_aInputData[g_Config.m_ClDummy].m_PlayerFlags & PLAYERFLAG_PLAYING) != 0;
		const bool Editing = Playing && (g_Config.m_KrxTileEditorEnable || g_Config.m_KrxPathFindingTunnelMode);
		// A one-shot request clears its flag on dispatch. Keep polling until
		// the result is published, even with the field overlay disabled.
		if(!m_PathFuture.valid() && g_Config.m_AvoidAgentType != 3 && g_Config.m_AvoidAgentType != 4 && !g_Config.m_KrxPathFindingRenderFlowField &&
			!g_Config.m_KrxTileEditorEnable && !g_Config.m_KrxPathFinding && !g_Config.m_KrxPathFindingClear &&
			!g_Config.m_KrxTileEditorClear && !g_Config.m_KrxTileEditorAutoTunnel && !g_Config.m_KrxTileEditorAutoFinish &&
			!g_Config.m_KrxFlowFieldBenchmark && !g_Config.m_KrxPathFindingTunnelMode && !g_Config.m_KrxPathFindingRenderTunnels &&
			!g_Config.m_KrxPathFindingTunnelClear && !g_Config.m_KrxPathFindingAutoTunnel)
			return;
		if(Client()->State() != IClient::STATE_ONLINE || !Collision()->GetWidth() || !Collision()->GetHeight())
			return;
		const int Width = Collision()->GetWidth(), Height = Collision()->GetHeight();

		if(Width != m_FlowField.Width() || Height != m_FlowField.Height())
			OnMapLoad();
		const auto Tile = [&](int X, int Y, int Kind) {
			const int Index = Collision()->GetPureMapIndex(vec2(X * 32.0f, Y * 32.0f));
			return Collision()->GetTileIndex(Index) == Kind || Collision()->GetFrontTileIndex(Index) == Kind;
		};
		// 345bc0 handles one-shot editor requests independently of editor enable.
		if(g_Config.m_KrxTileEditorClear || g_Config.m_KrxPathFindingTunnelClear)
		{
			ResetFollowPath();
			std::fill(m_vTunnels.begin(), m_vTunnels.end(), 0);
			m_OutsideTiles.clear();
			g_Config.m_KrxTileEditorClear = g_Config.m_KrxPathFindingTunnelClear = 0;
		}
		if(g_Config.m_KrxTileEditorAutoFinish)
		{
			TileEditor::ClearKind(m_vTunnels, TileEditor::FINISH, &m_OutsideTiles);
			AutoFinish();
			g_Config.m_KrxTileEditorAutoFinish = 0;
		}
		if(g_Config.m_KrxTileEditorAutoTunnel || g_Config.m_KrxPathFindingAutoTunnel)
		{
			AutoTunnel();
			g_Config.m_KrxTileEditorAutoTunnel = g_Config.m_KrxPathFindingAutoTunnel = 0;
		}
		if(Playing && (g_Config.m_KrxPathFinding || g_Config.m_KrxPathFindingClear))
		{
			const int Id = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
			CGameWorld &Source = Active() && m_pWorld ? *m_pWorld : GameClient()->m_GameWorld;
			if(IsAvoidSpectator(GameClient(), Id) || (Id >= 0 && Id < MAX_CLIENTS && Source.GetCharacterById(Id)))
			{
				m_FlowField.Invalidate();
				m_PathDirty = true;
				g_Config.m_KrxPathFinding = g_Config.m_KrxPathFindingClear = 0;
			}
		}
		if(Editing)
		{
			const int Slot = g_Config.m_ClDummy;
			const vec2 Cursor = GameClient()->m_Snap.m_SpecInfo.m_Active ? GameClient()->m_Snap.m_SpecInfo.m_Position : GameClient()->m_Controls.m_aTargetPos[Slot];
			const vec2 Brush = TileCenter(Cursor);
			if(!m_EditorBrushValid || m_LastBrush.x < 0)
			{
				m_LastBrush = Brush;
				m_EditorBrushValid = true;
			}
			const vec2 From = (m_LastBrush - vec2(16, 16)) / 32.0f;
			const vec2 To = (Brush - vec2(16, 16)) / 32.0f;
			if(Input()->KeyIsPressed(KEY_MOUSE_1) || Input()->KeyIsPressed(KEY_MOUSE_2))
			{
				const int Steps = std::max(1, (int)distance(From, To));
				for(int I = 0; I <= Steps; ++I)
				{
					const vec2 P = mix(From, To, (float)I / Steps);
					const unsigned char Kind = Input()->KeyIsPressed(KEY_MOUSE_1) ?
						(g_Config.m_KrxTileEditorType == 1 ? TileEditor::FINISH : TileEditor::TUNNEL) : 0;
					if(TileEditor::Paint(m_vTunnels, Width, Height, (int)P.x, (int)P.y, Kind, &m_OutsideTiles))
						ResetFollowPath();
				}
			}
			m_LastBrush = Brush;
		}
		if(m_PathFuture.valid())
		{
			if(m_PathFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
			{
				if(m_PathDirty)
					m_pPathCancel->store(true);
				return;
			}
			auto Completed = m_PathFuture.get();
			m_FieldBuildPending = false;
			if(!m_PathDirty && Completed.m_Field)
			{
				m_FlowField = std::move(*Completed.m_Field);
				ResetFollowPath(); // The tunnel mask may have changed.
			}
			if(!Completed.m_vBenchmarkUs.empty())
			{
				const auto &vTimes = Completed.m_vBenchmarkUs;
				const double Mean = std::accumulate(vTimes.begin(), vTimes.end(), 0.0) / vTimes.size();
				double Variance = 0;
				for(double Value : vTimes)
					Variance += (Value - Mean) * (Value - Mean);
				const double Deviation = vTimes.size() > 1 ? std::sqrt(Variance / (vTimes.size() - 1)) : 0;
				char aMessage[256];
				str_format(aMessage, sizeof(aMessage), "FlowField: %d full map builds; average %.3f ms, standard deviation %.3f ms, min %.3f ms, max %.3f ms.", (int)vTimes.size(), Mean / 1000, Deviation / 1000, *std::min_element(vTimes.begin(), vTimes.end()) / 1000, *std::max_element(vTimes.begin(), vTimes.end()) / 1000);
				Message(aMessage);
			}
		}
		// Inject on a fresh map needs an initial field even without a manual Recalculate.
		const bool FentNeedsField = Playing && KrxAvoidAgentsActive() && g_Config.m_AvoidFreeze && g_Config.m_AvoidAgentType == 3 && !m_FlowField.Ready();
		if(FentNeedsField)
			m_PathDirty = true;
		if(!m_PathDirty && !g_Config.m_KrxFlowFieldBenchmark)
			return;
		const auto vGoals = m_PathDirty ? EditorGoals() : std::vector<vec2>{};
		m_PathDirty = false;
		std::vector<unsigned char> vBlocked, vFinishes, vBenchmarkMask;
		if(!vGoals.empty())
		{
			m_Goal = vGoals.front();
			PathTiles(vBlocked, vFinishes);
		}
		else
		{
			if(FentNeedsField)
			{
				g_Config.m_AvoidFreeze = 0;
				Message("FentBot: No finish found. Set a goal in Tile Editor.", 2);
			}
			if(!g_Config.m_KrxFlowFieldBenchmark)
				return;
		}
		// Only immutable snapshots cross the worker boundary. Benchmark probes
		// use tile indices, not the world coordinates used by Recalculate.
		std::vector<vec2> vMapFinishes;
		if(g_Config.m_KrxFlowFieldBenchmark)
		{
			PathTiles(vBenchmarkMask, vFinishes, vec2(-1, -1));
			for(int Y = 0; Y < Height; ++Y)
				for(int X = 0; X < Width; ++X)
					if(Tile(X, Y, TILE_FINISH))
						vMapFinishes.emplace_back(X, Y);
		}

		m_FieldBuildPending = !vGoals.empty();
		m_pPathCancel = std::make_shared<std::atomic<bool>>(false);
		const int BenchmarkRuns = g_Config.m_KrxFlowFieldBenchmark ? std::clamp(g_Config.m_KrxFlowFieldBenchmarkRuns, 1, 100) : 0;
		g_Config.m_KrxFlowFieldBenchmark = 0;
		m_PathFuture = std::async(std::launch::async, [vBenchmarkMask = std::move(vBenchmarkMask), BenchmarkRuns, Width, Height, vGoals, vMapFinishes = std::move(vMapFinishes), vBlocked = std::move(vBlocked), vFinishes = std::move(vFinishes), Cancel = m_pPathCancel]() mutable {
			CPathResult Result;
			std::mt19937 Random;
			if(BenchmarkRuns > 0 && !vMapFinishes.empty())
				Random.seed(std::random_device{}());
			for(int Run = 0; Run < BenchmarkRuns && !Cancel->load(); ++Run)
			{
				if(vMapFinishes.empty())
				{
					Result.m_vBenchmarkUs.push_back(-9999);
					continue;
				}
				CFlowField Probe;
				Probe.Resize(Width, Height);

				const vec2 Goal = vMapFinishes[CFent::Uniform(Random, (uint32_t)vMapFinishes.size())];
				const auto Start = std::chrono::steady_clock::now();
				if(!Probe.BuildGoals({Goal}, vBenchmarkMask, vFinishes, Cancel.get()))
					break;
				const auto End = std::chrono::steady_clock::now();
				Result.m_vBenchmarkUs.push_back((double)std::chrono::duration_cast<std::chrono::microseconds>(End - Start).count());
			}
			if(!vGoals.empty() && !Cancel->load())
			{
				auto &Field = Result.m_Field.emplace();
				Field.Resize(Width, Height);
				Field.BuildGoals(vGoals, vBlocked, vFinishes, Cancel.get());
			}
			return Result;
		});
	}

	void CKrxTas::AutoFinish()
	{
		ResetFollowPath();
		const int Width = m_FlowField.Width(), Height = m_FlowField.Height();
		for(int Y = 0; Y < Height; ++Y)
			for(int X = 0; X < Width; ++X)
			{
				const int Index = Collision()->GetPureMapIndex(vec2(X * 32.0f, Y * 32.0f));
				if(Collision()->GetTileIndex(Index) == TILE_FINISH || Collision()->GetFrontTileIndex(Index) == TILE_FINISH)
					TileEditor::Paint(m_vTunnels, Width, Height, X, Y, TileEditor::FINISH);
			}

	}

	void CKrxTas::AutoTunnel()
	{
		const int Width = m_FlowField.Width(), Height = m_FlowField.Height();
		if(!Width || !Height)
			return;
		if(m_Replay.m_aFrames[0].empty())
		{
			Message("Empty replay for automatic Tunnel.", 2, "Tile Editor");
			return;
		}
		ResetFollowPath();
		TileEditor::ClearKind(m_vTunnels, TileEditor::TUNNEL, &m_OutsideTiles);
		const auto OpenTile = [&](int X, int Y) {
			const int Index = Collision()->GetPureMapIndex(vec2(X * 32.0f, Y * 32.0f));
			return !Collision()->IsSolid(X * 32, Y * 32) && Collision()->GetTileIndex(Index) != TILE_FREEZE && Collision()->GetFrontTileIndex(Index) != TILE_FREEZE &&
			       Collision()->GetTileIndex(Index) != TILE_FINISH && Collision()->GetFrontTileIndex(Index) != TILE_FINISH;
		};
		// 2e1860 first masks the connected open area, then carves both runs.
		std::queue<int> Queue;
		std::vector<bool> vVisited((size_t)Width * Height);
		CGameWorld &Source = KrxEditorActive() ? *m_pWorld : GameClient()->m_GameWorld;
		const auto *pCharacter = Source.GetCharacterById(GameClient()->m_aLocalIds[g_Config.m_ClDummy]);
		const vec2 Position = pCharacter ? pCharacter->Core()->m_Pos : vec2(-32, -32);
		const int X = (int)(Position.x / 32.0f), Y = (int)(Position.y / 32.0f);
		if(X >= 0 && Y >= 0 && X < Width && Y < Height)
			Queue.push(Y * Width + X);
		while(!Queue.empty())
		{
			const int Index = Queue.front();
			Queue.pop();
			if(vVisited[Index])
				continue;
			vVisited[Index] = true;
			const int Cx = Index % Width, Cy = Index / Width;
			if(!OpenTile(Cx, Cy))
			{
				m_vTunnels[Index] &= ~TileEditor::TUNNEL;
				continue;
			}
			m_vTunnels[Index] = TileEditor::TUNNEL;
			for(int Dx = -1; Dx <= 1; ++Dx)
				for(int Dy = -1; Dy <= 1; ++Dy)
					if((Dx || Dy) && Cx + Dx >= 0 && Cy + Dy >= 0 && Cx + Dx < Width && Cy + Dy < Height && !vVisited[(size_t)(Cy + Dy) * Width + Cx + Dx])
						Queue.push((Cy + Dy) * Width + Cx + Dx);
		}
		for(size_t I = 1; I < m_Replay.m_aFrames[0].size(); ++I)
			for(int Slot = 0; Slot < 2; ++Slot)
			{
				const auto &vFrames = m_Replay.m_aFrames[Slot];
				if(m_aIds[Slot] < 0 || m_aIds[Slot] >= MAX_CLIENTS || I >= vFrames.size())
					continue;
				const vec2 From = vFrames[I - 1].m_Position, To = vFrames[I].m_Position;
				const float Length = distance(From, To);
				if(Length == 0)
					continue;
				const vec2 Direction = (To - From) / Length;
				const vec2 Normal(-Direction.y, Direction.x);
				const int HalfWidth = (g_Config.m_KrxTileEditorAutoTunnel ? g_Config.m_KrxTileEditorAutoTunnelWidth : g_Config.m_KrxPathFindingAutoTunnelWidth) * 16;
				for(float Along = 0; Along <= Length; Along += 8.0f)
					for(int Across = -HalfWidth; Across <= HalfWidth; Across += 8)
					{
						const vec2 P = From + Direction * Along + Normal * (float)Across;
						const int Tx = (int)(P.x / 32.0f), Ty = (int)(P.y / 32.0f);
						if(Tx >= 0 && Ty >= 0 && Tx < Width && Ty < Height)
							m_vTunnels[(size_t)Ty * Width + Tx] &= ~TileEditor::TUNNEL;
					}
			}
	}

	void CKrxTas::RenderFlowField()
	{
		const CScreenRect Screen = Graphics()->GetScreen();
		const float X0 = Screen.m_TopLeft.x, Y0 = Screen.m_TopLeft.y, X1 = Screen.m_BottomRight.x, Y1 = Screen.m_BottomRight.y;
		const int MinX = std::max(0, (int)(X0 / 32.0f)), MinY = std::max(0, (int)(Y0 / 32.0f));
		const int MaxX = std::min(m_FlowField.Width() - 1, (int)(X1 / 32.0f)), MaxY = std::min(m_FlowField.Height() - 1, (int)(Y1 / 32.0f));
		const bool Playing = (GameClient()->m_Controls.m_aInputData[g_Config.m_ClDummy].m_PlayerFlags & PLAYERFLAG_PLAYING) != 0;
		if(g_Config.m_KrxPathFindingRenderTunnels || (Playing && (g_Config.m_KrxTileEditorEnable || g_Config.m_KrxPathFindingTunnelMode)))
		{
			Graphics()->TextureClear();
			Graphics()->QuadsBegin();
			const auto DrawTile = [&](int X, int Y, unsigned char Kind) {
				const bool Finish = (Kind & TileEditor::FINISH) != 0;
				Graphics()->SetColor(1, Finish ? 1.0f : .41f, Finish ? 0.0f : .7f, 1);
				IGraphics::CQuadItem Quad(X * 32.0f, Y * 32.0f, 32, 32);
				Graphics()->QuadsDrawTL(&Quad, 1);
			};
			for(int Y = MinY; Y <= MaxY; ++Y)
				for(int X = MinX; X <= MaxX; ++X)
					if(const unsigned char Kind = m_vTunnels[(size_t)Y * m_FlowField.Width() + X])
						DrawTile(X, Y, Kind);
			for(const auto &[Cell, Kind] : m_OutsideTiles)
			{
				const float X = Cell.first * 32.0f + 16, Y = Cell.second * 32.0f + 16;
				if(X0 <= X && X <= X1 && Y0 <= Y && Y <= Y1)
					DrawTile(Cell.first, Cell.second, Kind);
			}
			Graphics()->QuadsEnd();
		}
		if(Playing && g_Config.m_KrxTileEditorEnable && m_EditorBrushValid && m_FlowField.Width() > 0 && m_FlowField.Height() > 0)
		{
			const vec2 TopLeft = m_LastBrush - vec2(16, 16);
			const vec2 TopRight = TopLeft + vec2(32, 0);
			const vec2 BottomLeft = TopLeft + vec2(0, 32);
			const vec2 BottomRight = TopLeft + vec2(32, 32);
			const ColorRGBA White(1, 1, 1, 1);
			Line(TopLeft, TopRight, White, 1);
			Line(TopRight, BottomRight, White, 1);
			Line(BottomRight, BottomLeft, White, 1);
			Line(BottomLeft, TopLeft, White, 1);
			const auto &Spec = GameClient()->m_Snap.m_SpecInfo;
			const vec2 Brush = Spec.m_Active ? Spec.m_Position : GameClient()->m_Controls.m_aTargetPos[g_Config.m_ClDummy];
			Circle(Brush, 16, White);
		}
		if(!Playing)
			return;
		const bool Following = m_FollowGoal && g_Config.m_AvoidFreeze && g_Config.m_AvoidAgentType == 4 && g_Config.m_AvoidPilotBotMode == 2;
		const auto &Field = Following ? m_FollowField : m_FlowField;
		if(!Field.Ready())
			return;
		if(g_Config.m_KrxPathFindingRenderFlowField)
			for(int Y = MinY; Y <= MaxY; ++Y)
				for(int X = MinX; X <= MaxX; ++X)
				{
					const auto *pCell = Field.At(X, Y);
					if(!pCell || !pCell->Reachable())
						continue;
					const vec2 Center(X * 32.0f + 16, Y * 32.0f + 16);
					const vec2 Vector = pCell->m_Flow * 16.0f;
					const ColorRGBA White(1, 1, 1, 1);
					Line(Center, Center + Vector, White, 1);
					// 2dffd0 draws its two 20% side bars at +/- pi/4.
					for(const float Angle : {0.7853981852531433f, -0.7853981852531433f})
					{
						const float Sine = std::sin(Angle), Cosine = std::cos(Angle);
						Line(Center, Center + vec2(Cosine * Vector.x - Sine * Vector.y, Cosine * Vector.y + Sine * Vector.x) * .2f, White, 1);
					}
				}
		for(const vec2 Goal : Field.Goals())
		{
			const vec2 Center = TileCenter(Goal);
			vec2 Prev = Center + direction(-.1f) * 16.0f;
			for(float Angle = 0; Angle < 2 * pi; Angle += .1f)
			{
				const vec2 Next = Center + direction(Angle) * 16.0f;
				Line(Prev, Next, ColorRGBA(1, 1, 0, 1), 2.5f);
				Prev = Next;
			}
		}
		if(g_Config.m_KrxPathFindingTunnelMode)
			Circle(m_LastBrush, 5, ColorRGBA(1, 1, 1, 1));
	}
}
