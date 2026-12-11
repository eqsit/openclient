#ifndef GAME_CLIENT_NULL_TAS_H
#define GAME_CLIENT_NULL_TAS_H

#include <base/color.h>
#include <base/str.h>
#include <base/vmath.h>

#include <engine/console.h>

#include <generated/protocol.h>

#include <game/client/component.h>
#include <game/client/lineinput.h>

#include "sim.h"

#include <string>
#include <cstdint>
#include <vector>

/**
 * TAS - tool-assisted speedrun recording and playback.
 *
 * The first slice of a much larger feature. What it does today is the spine everything
 * else hangs off: it records the exact input that leaves the client every tick, together
 * with where the tee was, into a buffer; it plays that buffer back by writing those inputs
 * straight onto the outgoing input; it saves and loads the buffer as a .tas file; and it
 * draws the recorded route and its start on the map. The timeline editor, the offline
 * simulation world with frame-stepping, snippet editing and the auto-tools come on top of
 * this - none of them change what a recording IS, which is this list of frames.
 *
 * Deliberately hidden: the tab only appears when null_tas_enabled is set, so it can be
 * built and tested without shipping a half-finished feature to everyone. There is no
 * gameplay behaviour at all while it is idle.
 *
 * Recording captures the FINAL input - after god mode, the aimbot and fake aim have had
 * their say - so a playback reproduces exactly what was sent, not what the player's raw
 * keys were. Playback runs LAST in the pipeline and overwrites everything, so a replay is
 * the replay and nothing quietly edits it on the way out.
 */
class CNullTas : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }
	void OnReset() override;
	void OnRender() override;
	void OnConsoleInit() override;

	/**
	 * While the editor is open this swallows the keyboard and drives the sandbox tee: WASD
	 * and the mouse steer a CNullSim ghost, and the editor keys (lctrl panel, tab time-flow,
	 * the arrows) do their work. It returns false for everything when the editor is closed,
	 * so during normal play the component is completely inert.
	 */
	bool OnInput(const IInput::CEvent &Event) override;

	/**
	 * While the lctrl panel is up the mouse is a cursor: this moves it and keeps it out of the
	 * tee's aim. While the panel is closed it does nothing, so the mouse aims the tee as normal.
	 */
	bool OnCursorMove(float x, float y, IInput::ECursorType CursorType) override;

	/**
	 * Records the final input, or writes the recorded one back, once per tick.
	 *
	 * Called at the very end of CControls::SnapInput, after every other Null override, so
	 * recording sees the finished input and playback gets the last word on it.
	 */
	void OverrideInput(CNetObj_PlayerInput *pInput, int Dummy);

	enum EState
	{
		STATE_IDLE = 0,
		STATE_RECORDING,
		STATE_ARMED, // a run is loaded and waiting: it starts the instant the tee reaches the recorded start
		STATE_PLAYING,
		STATE_PAUSED, // a playback held in place; the playhead stays put
		STATE_EDIT, // the offline frame-perfect editor: a private sim world you build tick by tick
	};
	int State() const { return m_State; }
	/** Whether a run is being lined up or played back on the server - so the survival stack and the
	 *  combat helpers can stand down while the recorded input drives the tee, instead of fighting it. */
	bool Active() const;
	bool Replaying() const { return m_State == STATE_ARMED || m_State == STATE_PLAYING || m_State == STATE_PAUSED; }

	// The verbs the settings page and the bind drive.
	void ToggleRecord();
	void TogglePlay(); // the bound key: start the loaded run, or stop the one running
	void Pause();
	void Clear();
	bool Save(const char *pName, bool Automatic = false);
	bool Load(const char *pName);
	/** Fills vNames with the base names of every saved .tas run, for the settings-tab list. */
	void CollectSaves(std::vector<std::string> &vNames);
	/** Deletes a saved run by base name. */
	bool DeleteSave(const char *pName);
	/** Opens the tas save folder in the OS file browser, so runs can be dropped in or taken out by
	 * hand - which is how a run from another PC gets into the list (it has to sit in THIS folder to be
	 * seen; Load finds one anywhere, but the list only scans here). */
	void OpenFolder();

	/** A saved run at a glance, for the settings list: its length, duration and which weapons it uses. */
	struct STasInfo
	{
		char m_aName[64] = "";
		char m_aMap[128] = "";
		int m_Frames = 0;
		float m_Seconds = 0.0f;
		int m_WeaponMask = 0; // one bit per weapon that appears anywhere in the run
		// If the run crosses the map's finish line, the race time it would post - measured from the
		// start line if the run crosses one too, otherwise from the first recorded tick. -1/0 when
		// the run never reaches a finish (built on an older file, or simply doesn't complete the map).
		int m_FinishFrame = -1;
		float m_FinishSeconds = 0.0f;
	};
	/** Reads one saved run's header + frames into Out (no editor state touched). */
	bool ReadSaveInfo(const char *pName, STasInfo &Out);
	/** Every saved run as an STasInfo, newest usable list for the settings tab. */
	void CollectSaveInfos(std::vector<STasInfo> &vOut);

	// ---- the in-game editor ----
	//
	// A private CNullSim world, seeded from the live one, that runs DDNet's own physics. The
	// editor plays it in slow motion that you STEER live: while you hold a movement key the
	// sim advances one tick a frame at the editor TPS, recording exactly what you hold; let
	// go and it coasts a few ticks and freezes so you can think; hold tab and time keeps
	// flowing so the tee falls while you line the next move up. The arrows scrub and change
	// speed. Nothing here touches the server - the real tee stands frozen - so a move can be
	// built and rebuilt tick by tick until it is perfect, then saved and replayed.
	void ToggleEdit();
	bool DialogActive() const { return m_Dialog != DIALOG_NONE; }
	void RenderDialog(CUIRect View);
	bool Unsaved() const { return HasData() && m_Revision != m_SavedRevision; }
	static bool IsAutosave(const char *pName) { return str_comp(pName, "autosave") == 0; }
	bool Editing() const { return m_State == STATE_EDIT; }
	vec2 SimPos() const { return m_SimPos; }

	/** The interpolated position the camera looks at while editing - smooth, not per-tick. */
	vec2 RenderPos() const { return m_RenderPos; }

	/**
	 * Advances the sandbox one frame and refreshes the interpolated render state. Driven from
	 * the client render just before the camera updates, so the camera and the tee move as one
	 * (running it inside the component render loop would leave the camera a frame behind).
	 */
	void EditorFrame();

	/**
	 * Draws the sandbox shots and tee at the players' place in the render order, so the tee
	 * sits under the foreground map layers exactly like a live one. Called by CPlayers while
	 * the editor is open (its own tees are hidden then); the crosshair, route and HUD stay in
	 * this component's OnRender, on top of everything.
	 */
	void RenderWorldTee();

	/** Whether the lctrl panel/cursor is up, so the client shows an absolute mouse for it. */
	bool PanelOpen() const { return m_State == STATE_EDIT && m_PanelOpen; }

	// Read by the settings page for its readout.
	int Length() const { return (int)m_vFrames.size(); }
	int Playhead() const { return m_Playhead; }
	bool HasData() const { return !m_vFrames.empty(); }
	const char *LoadedName() const { return m_aLoadedName; }
	uint64_t FilesRevision() const { return m_FilesRevision; }

private:
	friend struct CNullTasTestAccess;
	enum { DIALOG_NONE, DIALOG_START, DIALOG_BROWSE, DIALOG_EXIT, DIALOG_SAVE_EXIT };
	int m_Dialog = DIALOG_NONE;
	bool m_EditorBaseValid = false;
	uint64_t m_Revision = 0, m_SavedRevision = 0, m_AutosavedRevision = 0;
	uint64_t m_FilesRevision = 0;
	char m_aEditSaveName[64] = "run";
	CLineInput m_EditSaveInput{m_aEditSaveName, sizeof(m_aEditSaveName)};
	char m_aDialogSearch[64] = "";
	CLineInput m_DialogSearchInput{m_aDialogSearch, sizeof(m_aDialogSearch)};
	std::vector<STasInfo> m_vDialogSaves;
	bool m_DialogError = false;
	void BeginEdit(bool Fresh);
	void CloseEdit();
	static void IdleServerInput(CNetObj_PlayerInput &Input, const CNetObj_PlayerInput &Last);
	// One recorded tick: the input that went out, and where the tee stood as it did.
	struct SFrame
	{
		CNetObj_PlayerInput m_Input;
		vec2 m_Pos;
		bool m_Frozen = false; // whether the tee was frozen on this tick, for the path colour
	};

	std::vector<SFrame> m_vFrames;
	int m_State = STATE_IDLE;
	int m_Playhead = 0;
	CNetObj_PlayerInput m_LastReplayPacket{};
	vec2 m_StartPos = vec2(0.0f, 0.0f);
	bool m_HasStart = false;

	// So a tick is recorded or advanced exactly once, however many times the pipeline runs.
	int m_LastTick = -1000;

	char m_aLoadedName[64] = "";
	char m_aLoadedMap[128] = ""; // the map a loaded run was built on (v2 files), for reference

	// ---- editor state ----
	std::vector<CTuningParams> m_vEditorTuning; // Outlives m_Sim; independent of /login tuning packets.
	CNullSim m_Sim; // the private physics world the editor builds a run inside
	bool m_PanelOpen = false; // lctrl: the timeline + top panel are up and time is paused
	int m_PanelPage = 0; // which page of the control panel (VIEW / SETUP) is shown
	float m_AutosaveAccum = 0.0f; // real time since the last automatic autosave of the working run
	bool m_TabHeld = false; // tab: keep time flowing even with no movement held
	int m_CoastLeft = 0; // ticks of empty-input coasting still owed before time freezes on release
	int m_CurWeapon = 0; // the weapon the editor holds; set instantly by scroll/1-5, fed as WantedWeapon
	int m_FireSeq = 0; // the fire counter the editor feeds the sim; toggled press/release, never left held
	// Firing is one discrete shot per physical click, driven off the mouse-1 press EVENT (not a
	// polled key, which dropped and doubled edges): a click arms stage 1, the first ready tick
	// presses (stage 2), the next tick releases (stage 0). Exactly one shot, never on its own,
	// never a missed click. Further clicks are ignored until the shot in flight completes.
	int m_FireStage = 0; // 0 idle · 1 armed (waiting for reload) · 2 pressed (release next tick)
	float m_EditAccum = 0.0f; // real-time carried between frames, spent one tick at a time at the TPS
	vec2 m_SimPos = vec2(0.0f, 0.0f); // where the sim tee stands at the playhead (the latest stepped tick)
	float m_Interp = 1.0f; // 0..1 fraction between the last two ticks, for smooth rendering
	vec2 m_RenderPos = vec2(0.0f, 0.0f); // the interpolated tee position, what the camera follows
	vec2 m_CursorPos = vec2(0.0f, 0.0f); // the lctrl panel cursor, in interface coords
	// Two aims are kept apart on purpose. The AIM target is the live mouse and drives the hook,
	// the movement and the main crosshair, so you always throw the hook exactly where you point -
	// the boost never steals it. The FIRE target is where a shot goes: normally the mouse too, but
	// while the boost key is held it snaps to the assist's suggested direction, so only the SHOT is
	// helped. They differ only during a boost.
	vec2 m_AimTarget = vec2(0.0f, 0.0f);
	vec2 m_FireTarget = vec2(0.0f, 0.0f);

	// The movement look-ahead: where the current input carries the tee, run in a throwaway
	// rollout so nothing is committed. The weapon aim line and each shot's flight are drawn
	// separately, reusing the aim-line trajectory builder (stable geometry, not a rollout).
	std::vector<vec2> m_vPreviewPath;
	// The "if you fire now" path: the SAME rollout but with the held weapon fired at the live
	// aim, so a shotgun/grenade/laser's self-knockback shows as where it throws YOU - the thing a
	// TAS actually cares about, drawn even standing still. Kept separate from the drift path so
	// the two never read as one line, and only drawn when firing changes the outcome.
	std::vector<vec2> m_vFireFlyPath;
	std::vector<bool> m_vPreviewFrozen; // per drift-path segment: was the tee frozen there (draw it blue)
	// The hook look-ahead: where throwing the hook along the aim RIGHT NOW would grab, and the
	// swing it pulls you into. Hook is the whole game in DDRace, so seeing the anchor and the arc
	// it flings you along - before committing a tick to it - is the core of building a run.
	std::vector<vec2> m_vHookPath; // the tee's path while the hook is held
	vec2 m_HookAnchor = vec2(0.0f, 0.0f); // where the hook grabs (first grab in the rollout)
	bool m_HookAnchorValid = false; // whether the aimed hook grabs anything at all
	float m_PreviewAccum = 0.0f; // throttles the look-ahead rollout so it does not run every frame

	// Boost assist: while the boost key is held, search fire angle AND movement (none/left/right)
	// for the combination whose shot accelerates the tee most toward where you are looking. It
	// snaps the crosshair to that fire direction and names the movement, so the whole "which way
	// do I aim, do I press A or D" question is answered for you.
	bool m_BoostHeld = false;
	bool m_BoostValid = false;
	float m_BoostAccum = 0.0f; // throttles the search while the key is held (it is many rollouts)
	vec2 m_BoostDesired = vec2(1.0f, 0.0f); // the direction you want to be flung (your live aim)
	vec2 m_BoostLastDesired = vec2(0.0f, 0.0f); // desired at the last search, to re-solve only on a real change
	vec2 m_BoostAim = vec2(1.0f, 0.0f); // the aim that flings you that way hardest
	int m_BoostDir = 0; // the movement that helps most: -1 left, 0 none, +1 right

	// The last two sandbox states as network characters, so the game's own player renderer can
	// draw the tee - hook, weapon, animation and all - and interpolate between them like a live
	// tee. Built by BuildSnap after each step.
	CNetObj_Character m_RenderPrev = {};
	CNetObj_Character m_RenderCur = {};

	/** Records one tick with the given input at the playhead, dropping anything after it. */
	void AdvanceRecord(const CNetObj_PlayerInput &Input);
	/** Moves the playhead to an existing frame without recording, and re-sims to it. */
	void ScrubTo(int Playhead);
	/** Re-runs the sim from its snapshot through the buffer up to the playhead. */
	void Reseek();
	/** A network character for the sandbox tee as it stands now, for the player renderer. */
	CNetObj_Character BuildSnap() const;

	/** Renders the sandbox tee with the game's own renderer (hook, weapon, animation). */
	void DrawTee() const;
	/** Renders the sandbox's shots (the projectiles the sim is flying) with the game sprites.
	 *  Not const: scanning the sim world for its projectiles is a non-const walk. */
	void DrawShots();
	/** Renders the sandbox's laser beams with the game's laser drawing. */
	void DrawLasers();
	/** Renders the map pickups (weapons, hearts, armour) present in the sandbox. */
	void DrawPickups();
	/** Runs a throwaway rollout to work out where the current input carries the tee. */
	void UpdateFirePreview();
	/** Draws the look-ahead: the tee's future path, the held weapon's aim line, each shot's flight. */
	void DrawFirePreview();
	/** Draws a thin ribbon along a list of points, shifted by Offset (helper for the preview). */
	void DrawPolyline(const std::vector<vec2> &vPoints, vec2 Offset, ColorRGBA Color, float Width) const;
	/** Searches fire angles for the shot that flings the tee hardest toward m_BoostDesired. */
	void ComputeBoostAim();
	/** Draws the boost assist: your desired direction and the suggested aim to shoot for. */
	void DrawBoost();
	/** Draws the weapon crosshair at the live mouse position (the game HUD is hidden here). */
	void DrawCrosshair() const;
	/** The always-on editor readout: speed, position, tick, time, state. */
	void DrawHud() const;
	/** The lctrl control panel down the right side: the line toggles, the numbers, the file
	 *  buttons and a key reference. Split out of DrawHud to keep each readable. */
	void DrawPanel(float W, float H, float Font) const;
	/** Acts on a left click in the lctrl panel: the buttons and the timeline seek. */
	void PanelClick();
	/** Selects an owned weapon instantly (no tick, no fire); ignored if the tee lacks it. */
	void SelectWeapon(int Weapon);

	static void ConTasEditor(IConsole::IResult *pResult, void *pUserData);

	/** The client id of the tee this drives (the steered one). -1 when there is none. */
	bool MatchesMap(const char *pName) const;
	int LocalId() const;
	/** The predicted position of that tee, or a fallback. */
	vec2 SelfPos() const;
	/** Whether the feature is unlocked and we are online and playing - the gate for any work. */

	/** Draws the recorded route, and the start and end markers, on the map. */
	void DrawPath() const;

	/**
	 * Scans the recorded route against the current map's collision for the race start and finish
	 * lines, so a completed run can post its finish time. Writes the frame index the tee first
	 * touches a start tile (or -1) and the first finish tile after it (or -1). Uses the live
	 * collision, so it is meaningful only for the map the run was built on - which is why the
	 * result is baked into the file at save time rather than recomputed on a foreign map.
	 */
	void ComputeRace(int *pStartFrame, int *pFinishFrame) const;
};

#endif
