/* Null client configuration variables. */

// This file is textually included from src/engine/shared/config_variables.h and,
// exactly like that file, is included several times with different definitions of
// the MACRO_CONFIG_* macros. It must therefore NOT have an include guard.

// PathLiner
MACRO_CONFIG_INT(NullPathLiner, null_pathliner, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Draw the path your held input leads to")
MACRO_CONFIG_INT(NullPathLinerTicks, null_pathliner_ticks, 60, 5, 250, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far ahead the path is simulated, in ticks (50 ticks = 1 second)")
MACRO_CONFIG_INT(NullPathLinerWidth, null_pathliner_width, 3, 1, 20, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Width of the path line")
MACRO_CONFIG_INT(NullPathLinerOpacity, null_pathliner_opacity, 85, 5, 100, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Opacity of the path line")
MACRO_CONFIG_INT(NullPathLinerTaper, null_pathliner_taper, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Make the path thinner and fainter further ahead")
MACRO_CONFIG_INT(NullPathLinerGlow, null_pathliner_glow, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Draw a soft glow around the path")
MACRO_CONFIG_INT(NullPathLinerFlow, null_pathliner_flow, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Animate light pulses moving along the path")
MACRO_CONFIG_INT(NullPathLinerFlowSpeed, null_pathliner_flow_speed, 100, 10, 400, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Speed of the light pulses along the path")
MACRO_CONFIG_INT(NullPathLinerStopOnFreeze, null_pathliner_stop_on_freeze, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Stop the path once the tee rests in freeze")
MACRO_CONFIG_INT(NullPathLinerDummy, null_pathliner_dummy, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Also draw the path of the dummy")

// PathLiner markers
MACRO_CONFIG_INT(NullPathLinerFreezeMarker, null_pathliner_freeze_marker, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Mark where the tee enters freeze")
MACRO_CONFIG_INT(NullPathLinerDeathMarker, null_pathliner_death_marker, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Mark where the tee would hit a kill tile")
MACRO_CONFIG_INT(NullPathLinerEndMarker, null_pathliner_end_marker, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Mark the end of the predicted path")
MACRO_CONFIG_INT(NullPathLinerLandingMarker, null_pathliner_landing_marker, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Mark where the tee touches ground")
MACRO_CONFIG_INT(NullPathLinerHookMarker, null_pathliner_hook_marker, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Mark where the hook attaches")

// God Mode
MACRO_CONFIG_INT(NullAvoidMode, null_avoid_mode, 3, 0, 3, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Avoid style: 0 Legit, 1 Boost, 2 Overdrive, 3 God")
MACRO_CONFIG_INT(NullAvoidAdvanced, null_avoid_advanced, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Show the selected Avoid style's advanced settings")
MACRO_CONFIG_INT(NullAvoidLegitHook, null_avoid_legit_hook, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Legit Mode: release your hook only when delaying the release is no longer safe")
MACRO_CONFIG_STR(NullAvoidGodSettings, null_avoid_god_settings, 1024, "", CFGFLAG_CLIENT | CFGFLAG_SAVE, "Saved God tuning bank")
MACRO_CONFIG_STR(NullAvoidBoostSettings, null_avoid_boost_settings, 1024, "", CFGFLAG_CLIENT | CFGFLAG_SAVE, "Saved Boost tuning bank")
MACRO_CONFIG_STR(NullAvoidOverdriveSettings, null_avoid_overdrive_settings, 1024, "", CFGFLAG_CLIENT | CFGFLAG_SAVE, "Saved Overdrive tuning bank")
MACRO_CONFIG_INT(NullGodMode, null_godmode, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Take over your input at the last tick that still avoids death")
MACRO_CONFIG_INT(NullGodModeDummy, null_godmode_dummy, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Run the same survival on the tee you are not controlling")
MACRO_CONFIG_INT(NullGodModeHorizon, null_godmode_horizon, 40, 5, 200, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far ahead your input is simulated to check if it kills you, in ticks")
MACRO_CONFIG_INT(NullGodModeReact, null_godmode_react, 15, 1, 200, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How close to death god mode waits before taking over, in ticks")
// Six was fly mode's number, taken for fly mode's reason: back then a hook was
// held for exactly as long as the plan it belonged to, so a short plan was the
// only way to get a short hook. That coupling is gone - a throw carries its own
// release schedule now - and what was left was a window too short for a hook to
// show any worth in. It flies at eighty units a tick with a reach of three
// hundred and eighty, so it spends about five ticks getting there; judged over
// six, a thrown hook has barely landed while doing nothing at all has survived
// the whole window for free. The search was right every time and the repertoire
// was unreachable anyway.
MACRO_CONFIG_INT(NullGodModePlanHorizon, null_godmode_plan_horizon, 10, 2, 60, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far ahead a rescue is simulated, in ticks")
MACRO_CONFIG_INT(NullGodModeDeep, null_godmode_deep, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Search deeper for an escape when surrounded (uses more CPU)")
MACRO_CONFIG_INT(NullGodModeDeepHorizon, null_godmode_deep_horizon, 20, 10, 60, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far a rescue is simulated during the deeper search, in ticks")
MACRO_CONFIG_INT(NullGodModeDeepChain, null_godmode_deep_chain, 6, 0, 12, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How many top moves are explored further during the deeper search")
MACRO_CONFIG_INT(NullGodModeDeviation, null_godmode_deviation, 200, 0, 5000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How much god mode favours the keys you are holding")
// Back down near where it started, and not a reversal.
//
// It went to 50 because the anchor was then the only thing keeping the tee from
// being saved somewhere else entirely. That is no longer true: the settle price
// is radial now, so it charges speed that carries the tee AWAY from the spot and
// nothing else, which is the same job done by a damper instead of by a target.
//
// The difference matters more than the number. A heavy anchor is a position
// controller - it always has somewhere to be, so it always has something to do,
// and a controller with something to do every tick is one that never stops
// moving you. A damper has nowhere to go and does nothing at all until something
// starts taking the tee off its ground. Holding position is the second kind of
// job, and every round of "it will not leave me alone" has come from asking the
// first kind to do it.
MACRO_CONFIG_INT(NullGodModeHold, null_godmode_hold, 15, 0, 200, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How hard god mode keeps your ground, as a percentage of fly mode's hold")
MACRO_CONFIG_INT(NullGodModeHysteresis, null_godmode_hysteresis, 15, 0, 200, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How much safer things must look before god mode hands control back, in ticks")
MACRO_CONFIG_INT(NullGodModeAnchorSpeed, null_godmode_anchor_speed, 500, 0, 4000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How fast your keys move the held spot, in units per second")
MACRO_CONFIG_INT(NullGodModeAnchorLeash, null_godmode_anchor_leash, 120, 16, 1000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far ahead of the tee the held spot may be dragged, in world units")
MACRO_CONFIG_INT(NullGodModeContinuity, null_godmode_continuity, 120, 0, 2000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Penalty for god mode changing its own plan, versus contradicting you")
MACRO_CONFIG_INT(NullGodModeHoldSlack, null_godmode_hold_slack, 24, 0, 400, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Free drift radius around the held spot, in world units")
MACRO_CONFIG_INT(NullGodModeSettle, null_godmode_settle, 40, 0, 2000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Penalty for leftover speed at the end of a rescue")
// Twenty thousand and a ceiling five times higher, both from measurement rather
// than from taste: two days of extreme maps with this at the old ceiling, and the
// tee stopped clipping freeze corners it did not have to clip. Which says the old
// ceiling was not a ceiling, it was a limit somebody guessed at - the price never
// got to be as decisive as it should be, so freeze kept losing ties to things that
// mattered far less than freeze does.
MACRO_CONFIG_INT(NullGodModeFreezeCost, null_godmode_freeze_cost, 20000, 0, 100000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How much a frozen tick is worth avoiding; 0 ignores freeze")
MACRO_CONFIG_INT(NullGodModeSimRadius, null_godmode_sim_radius, 1200, 0, 4000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Ignore entities beyond this range; 0 simulates only your tee, in world units")
MACRO_CONFIG_INT(NullGodModeAdversarial, null_godmode_adversarial, 1, 0, 2, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How much of what other players could do is assumed (0-2)")
MACRO_CONFIG_INT(NullGodModePlayerRadius, null_godmode_player_radius, 2000, 0, 8000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far away another tee is kept in the simulation, in world units")
MACRO_CONFIG_INT(NullGodModeReactHooked, null_godmode_react_hooked, 12, 0, 100, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How many ticks earlier it reacts while a hook is attached to you")
MACRO_CONFIG_INT(NullGodModeHookAngles, null_godmode_hook_angles, 12, 8, 128, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How finely surroundings are scanned for hookable surfaces")
MACRO_CONFIG_INT(NullGodModeIndicator, null_godmode_indicator, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Show a ring around the tee while god mode is steering")
MACRO_CONFIG_INT(NullGodModeTrace, null_godmode_trace, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Record the last 100 ticks of god mode's decisions and dump them on death")
MACRO_CONFIG_INT(NullGodModeDebug, null_godmode_debug, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Show what god mode is thinking above the tee")

MACRO_CONFIG_INT(NullGodModeLetGo, null_godmode_let_go, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Before planning, wait for the last tick where simply releasing the hook still saves you")
MACRO_CONFIG_INT(NullGodModeCutHold, null_godmode_cut_hold, 5, 0, 40, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How long a hook release keeps hold, in ticks")
MACRO_CONFIG_INT(NullGodModeCutTicks, null_godmode_cut_ticks, 0, 0, 200, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far ahead the hook release looks; 0 uses the full survival horizon. Lower it (e.g. 20) to let the hook carry you closer to freeze before it is cut - less early cutting and oscillation, at the risk of cutting too late if set too low")
MACRO_CONFIG_INT(NullGodModeCutWindow, null_godmode_cut_window, 0, 0, 200, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How long a release is evaluated over; 0 uses the rescue window, in ticks")
MACRO_CONFIG_INT(NullGodModeTravel, null_godmode_travel, 300, 0, 5000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Penalty per world unit between you and where a rescue leaves you")
MACRO_CONFIG_INT(NullGodModeHandBack, null_godmode_hand_back, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Score a rescue as if your keys resume when it ends")
MACRO_CONFIG_INT(NullGodModeLastMoment, null_godmode_last_moment, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Hand over only on the last tick that still has an escape")
MACRO_CONFIG_INT(NullGodModeVetoHook, null_godmode_veto_hook, 12, 0, 60, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far ahead a hook you are about to throw is checked, in ticks; 0 off")
// Three, measured. Five was chosen on the argument that a rescue is a sequence and
// needs room to absorb something going wrong - which is true, and turned out to be
// worth less than the two ticks it costs. Handing over later leaves the player in
// charge for longer and, on a map where nearly every key eventually ends badly,
// removes two ticks per intervention of god mode being in the way. Deaths did not
// go up over two days of it.
MACRO_CONFIG_INT(NullGodModeGrace, null_godmode_grace, 3, 1, 40, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How many ticks are played before re-checking whether a rescue is still possible")
MACRO_CONFIG_INT(NullGodModeVetoFire, null_godmode_veto_fire, 14, 0, 60, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far ahead a grenade you are about to fire is checked, in ticks; 0 off")
MACRO_CONFIG_INT(NullGodModeVetoTicks, null_godmode_veto_ticks, 3, 0, 20, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far ahead a step is checked so a tap cannot carry you over an edge, in ticks; 0 off")
MACRO_CONFIG_INT(NullGodModeVetoDoom, null_godmode_veto_doom, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Also refuse a step into a spot beside freeze that no move (stand/turn/jump/hook) can escape - only ever where standing still is safe; 0 off")

// God Mode - reacting to how fast things are happening
//
// These used to ship neutral, so that each could be turned on one at a time and
// judged on its own. That was the right way to introduce them and the wrong place
// to leave them: a threshold measured in ticks is a threshold measured in room
// only while the tee is walking, and the situations it exists for are the ones
// where it is not. Set to 0 they are off, and off is the old behaviour exactly.
MACRO_CONFIG_INT(NullGodModeReactSpeed, null_godmode_react_speed, 30, 0, 400, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How much your speed brings the reaction earlier, as a percentage of a tick per unit")
MACRO_CONFIG_INT(NullGodModeReactSpeedFast, null_godmode_react_speed_fast, 30, 0, 800, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Extra reaction brought forward at high speed, scaling with speed squared")
MACRO_CONFIG_INT(NullGodModeReactShock, null_godmode_react_shock, 100, 0, 400, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How much a sudden velocity change brings the reaction earlier")
MACRO_CONFIG_INT(NullGodModeHammerDodge, null_godmode_hammer_dodge, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Treat contact range (a hammer swing, a point-blank blast) as ground to avoid")
MACRO_CONFIG_INT(NullGodModeHammerDodgeMode, null_godmode_hammer_dodge_mode, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Who counts as a threat: 0 only whoever is hooking you, 1 anyone with a hammer or grenade")
MACRO_CONFIG_INT(NullGodModeHammerLookahead, null_godmode_hammer_lookahead, 14, 0, 60, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far ahead your input is checked for walking into a swing, in ticks")
// God Mode - getting above a grenade rather than away from one
//
// Its own feature and not a mode of the hammer dodge, and the split is the point.
// A swing and a blast are both instant and both answered by not being where they
// land, which makes them look like one problem - but the hammer setting's default
// is "only somebody whose rope is in me", and nobody needs a rope to throw a
// grenade, so on the default the whole of this case was uncovered. And the answers
// are not the same manoeuvre: leaving a swing means leaving a circle in any
// direction, while an explosion throws you along the line out from its centre, so
// escaping one as though it were a circle sends the tee sideways - the worst of
// the three hemispheres.
MACRO_CONFIG_INT(NullGodModeRocketDodge, null_godmode_rocket_dodge, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "While airborne, get above someone aiming a grenade at you")
MACRO_CONFIG_INT(NullGodModeRocketRange, null_godmode_rocket_range, 600, 0, 2000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How near someone with a grenade must be to be watched, in world units")
// Well under the freeze price, and the rule behind that is general enough to be
// worth stating once: A HAZARD THAT MIGHT HURT MAY NEVER BE PRICED AT OR ABOVE ONE
// THAT CERTAINLY DOES.
//
// Freeze is certain - the tee is in it, the run is over. Standing in somebody's
// blast is conditional on them choosing to fire, on the shell arriving, and on
// where it throws you. Priced level with freeze, as this was, a rescue weighing a
// route through a blast region against a route clipping a corner of freeze picks
// the freeze - and dies to avoid something that had not happened and might never.
// That is the mechanism behind "the new features suppress god mode": not that they
// steer, but that they put a maybe into the same scale as a certainty.
MACRO_CONFIG_INT(NullGodModeRocketCost, null_godmode_rocket_cost, 3000, 0, 100000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Penalty for a tick where their grenade would land")
// Which SIDE the freeze is on, and that is the whole correction.
//
// The previous model was "freeze within three tiles, and somebody armed nearby". It
// named both halves of the danger and was still wrong, because it left out the only
// thing that decides whether the pair is lethal. A blast pushes you away from where
// it lands, so what kills is freeze BEHIND you - on the far side of you from them.
// Freeze between you and them is not a threat, it is cover.
//
// Undirected, it fires on almost any DDRace map, since freeze is everywhere within
// three tiles. That is the interference, and it was never a matter of weight.
MACRO_CONFIG_INT(NullGodModeRocketThrow, null_godmode_rocket_throw, 170, 0, 600, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far a blast can move you, in world units")
MACRO_CONFIG_INT(NullGodModeRocketSpread, null_godmode_rocket_spread, 70, 0, 180, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How wide a fan of directions counts as behind you, in degrees")
MACRO_CONFIG_INT(NullGodModeRocketNear, null_godmode_rocket_near, 220, 0, 1000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How near someone with a grenade must be to count, in world units")
// Longer than the hammer's, and for a reason that follows from the bar above it.
// An opportunistic move is only allowed when, having made it, the player's own keys
// survive the whole watch window - so it can only ever act while there is slack.
// Seeing the trouble late means seeing it after the slack is gone, and then the
// answer is not to lower the bar, it is to look further.
MACRO_CONFIG_INT(NullGodModeRocketLookahead, null_godmode_rocket_lookahead, 25, 0, 60, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far ahead someone walking a grenade at you is tracked, in ticks")
MACRO_CONFIG_INT(NullGodModeRocketAnswer, null_godmode_rocket_answer, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Let it fire or hammer back at someone cornering you with a grenade")
MACRO_CONFIG_INT(NullGodModeHammerCost, null_godmode_hammer_cost, 1200, 0, 20000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Penalty for a tick spent inside enemy hammer reach")
MACRO_CONFIG_INT(NullGodModeHammerRing, null_godmode_hammer_ring, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Draw a thin ring at the avoided hammer reach")
MACRO_CONFIG_INT(NullGodModeAvoidRocket, null_godmode_avoid_rocket, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Treat contact range around anyone holding a rocket as ground to avoid")
MACRO_CONFIG_INT(NullGodModeAvoidRocketMode, null_godmode_avoid_rocket_mode, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Who counts as a threat: 0 only whoever is hooking you, 1 anyone holding a rocket")
MACRO_CONFIG_INT(NullGodModeAvoidRocketLookahead, null_godmode_avoid_rocket_lookahead, 14, 0, 60, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far ahead your input is checked for walking into that range, in ticks")
MACRO_CONFIG_INT(NullGodModeAvoidRocketCost, null_godmode_avoid_rocket_cost, 1200, 0, 20000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Penalty for a tick spent inside a rocket holder's reach")
MACRO_CONFIG_INT(NullGodModeAvoidRocketRing, null_godmode_avoid_rocket_ring, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Draw a thin ring at the avoided rocket reach")
MACRO_CONFIG_INT(NullGodModeKnockback, null_godmode_knockback, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Keep the ground you are on when something moves you, not only when you would die")
MACRO_CONFIG_INT(NullGodModeKnockbackMode, null_godmode_knockback_mode, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Resist being moved mid-fight too, not only when idle (0/1)")
MACRO_CONFIG_INT(NullGodModeKnockbackGrip, null_godmode_knockback_grip, 250, 0, 2000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How hard it pulls you back to where you were shoved off, as a percentage of fly mode's hold")
MACRO_CONFIG_INT(NullGodModeKnockbackHold, null_godmode_knockback_hold, 50, 1, 300, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How long it keeps trying to regain your ground after a shove, in ticks")
MACRO_CONFIG_INT(NullGodModeKnockbackClearance, null_godmode_knockback_clearance, 60, 0, 300, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How much room the way back keeps from freeze, in world units; 0 off")
MACRO_CONFIG_INT(NullGodModeAntiKnockback, null_godmode_antiknockback, 250, 100, 2000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How much harder it holds your ground while being pulled or pushed, as a percentage of normal; 100 off")
MACRO_CONFIG_INT(NullGodModeHookCounter, null_godmode_hook_counter, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "When hooked, steer to the far side of the puller (Elite)")
MACRO_CONFIG_INT(NullGodModeHookCounterGap, null_godmode_hook_counter_gap, 48, 16, 400, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far past the puller to aim, in world units")
MACRO_CONFIG_INT(NullGodModeHookCounterPull, null_godmode_hook_counter_pull, 300, 0, 1000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How hard it goes for the far side of the puller, as a percentage of fly mode's hold")
MACRO_CONFIG_INT(NullGodModeHookCounterArc, null_godmode_hook_counter_arc, 50, 0, 100, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How much to swing around the puller like a pendulum on the way in, instead of cutting straight (0 = straight, as before)")
MACRO_CONFIG_INT(NullAnchorHook, null_anchor_hook, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "When an enemy hooks you, throw your own hook at the nearest wall opposite them and hold, so they cannot reel you in (Survival)")
MACRO_CONFIG_INT(NullDummyLaserUnfreeze, null_dummy_laser_unfreeze, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Use the dummy's laser to unfreeze the controlled tee, including wall bounces")
MACRO_CONFIG_INT(NullAnchorHookTicks, null_anchor_hook_ticks, 10, 2, 50, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How many ticks to hold your anchor hook after being hooked before releasing it")
MACRO_CONFIG_INT(NullAnchorHookRehook, null_anchor_hook_rehook, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Instead of one anchor per grab, keep re-throwing the anchor in an endless brace/release cycle while they hold you")

// God Mode - weapons
MACRO_CONFIG_INT(NullGodModeWeapons, null_godmode_weapons, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "See incoming grenades, bullets and lasers and dodge them")
MACRO_CONFIG_INT(NullGodModeWeaponRadius, null_godmode_weapon_radius, 1600, 0, 6000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far away a shot is kept in the simulation, in world units")
MACRO_CONFIG_INT(NullGodModeShotPath, null_godmode_shot_path, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Draw where the shells in the air are going and where each goes off")
MACRO_CONFIG_INT(NullGodModeShotPathTicks, null_godmode_shot_path_ticks, 40, 5, 200, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far ahead a shell is drawn, in ticks (50 ticks = 1 second)")
MACRO_CONFIG_INT(NullGrenadeBoost, null_grenade_boost, 0, 0, 2, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Auto weapon boost: 0 off, 2 always (legacy 1 also enables boost)")
MACRO_CONFIG_INT(NullGodModeGrenade, null_godmode_grenade, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Let it fire your grenade to save you when moving cannot")
MACRO_CONFIG_INT(NullGodModeHammer, null_godmode_hammer, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Let it hammer back at someone on top of you")
MACRO_CONFIG_INT(NullGodModeAutoWeapon, null_godmode_auto_weapon, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Let it switch to a better weapon to save you")
MACRO_CONFIG_INT(NullGodModeRestoreWeapon, null_godmode_restore_weapon, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "After an auto-weapon switch, switch back to the weapon you were holding")
MACRO_CONFIG_INT(NullGodModeLaser, null_godmode_laser, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Last resort: bounce a laser off a wall to unfreeze yourself")

// God Mode - what it is willing to do and end up in
MACRO_CONFIG_INT(NullGodModeAirJump, null_godmode_air_jump, 5000, 0, 50000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Penalty for spending your air jump in a rescue; 0 uses the built-in price")
MACRO_CONFIG_INT(NullGodModeFollow, null_godmode_follow, 10, 0, 40, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How many ticks of a rescue are followed before re-planning; 0 sends only first ticks")
// Two thousand, near the old ceiling, and a new ceiling ten times up. The reasoning
// under it was always right - the plan is rebuilt every tick, so a long hold is the
// same answer with more of it taken on trust - and thirty was simply far too little
// of it. At two thousand the tee stops holding keys down and starts touching them,
// which is what a good player looks like and is also, measurably, what dies least.
MACRO_CONFIG_INT(NullGodModeCommitment, null_godmode_commitment, 2000, 0, 20000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Penalty per tick a rescue keeps a key held")
MACRO_CONFIG_INT(NullGodModeHookCost, null_godmode_hook_cost, 900, 0, 20000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Penalty for throwing a hook, so walking is preferred where it works")
MACRO_CONFIG_INT(NullGodModeHookAge, null_godmode_hook_age, 25, 0, 2000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Penalty per tick a rescue keeps holding its own hook")
MACRO_CONFIG_INT(NullGodModeWallCost, null_godmode_wall_cost, 40, 0, 2000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Penalty for a tick with your sideways motion stopped by a wall")
MACRO_CONFIG_INT(NullGodModeTeeHookCost, null_godmode_tee_hook_cost, 1500, 0, 20000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Penalty for ending a rescue with your hook stuck in another tee")
// Off by default, and this one is not timidity.
//
// It is the only setting here that makes god mode do LESS. Below the reference
// speed it makes pointing into freeze nearly free to score AND stops a plan
// pointed that way from counting as having no way out - so the last-moment test
// answers "still rescuable" far more often, and answering that is the same thing
// as standing aside for the tick. Turn it on to be allowed to ease into a tight
// spot; expect fewer interventions everywhere, which is the point and also the
// risk.
// Off by default, and the reason is a flaw in the idea rather than in the code.
//
// A chained answer picks a first leg BECAUSE something after it works - which
// means the first leg was rejected on its own and is being taken anyway. Only its
// first tick is ever sent, and the next tick plans from scratch against a world
// that has moved, so the continuation that justified it may never be played. When
// it is not, the tee has been handed a move that was known to be bad alone.
//
// Turning it on made deaths go up and the tee grab at surfaces that made no sense
// in isolation, which is exactly that. Making it work means committing to the
// pair the way a thrown hook commits to its debt, and until that exists this is
// off.
MACRO_CONFIG_INT(NullGodModeChain, null_godmode_chain, 0, 0, 12, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How many top moves get their follow-ups explored when none end safely; 0 off")
MACRO_CONFIG_INT(NullGodModeCoast, null_godmode_coast, 10, 0, 60, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How many ticks past a rescue you are coasted to see where its speed leads; 0 off")
MACRO_CONFIG_INT(NullGodModeHazardSpeed, null_godmode_hazard_speed, 0, 0, 2000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Speed at which pointing into freeze costs full price, in tenths of a unit per tick; 0 always full")

// Vision - aim lines
MACRO_CONFIG_INT(NullAimLines, null_aim_lines, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Draw where a shot would go if fired right now")
MACRO_CONFIG_INT(NullAimLineSelfOnly, null_aim_line_self_only, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Only your own tee")
MACRO_CONFIG_INT(NullAimLineGun, null_aim_line_gun, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Draw the pistol")
MACRO_CONFIG_INT(NullAimLineShotgun, null_aim_line_shotgun, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Draw the shotgun")
MACRO_CONFIG_INT(NullAimLineGrenade, null_aim_line_grenade, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Draw the grenade, arc and all")
MACRO_CONFIG_INT(NullAimLineLaser, null_aim_line_laser, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Draw the laser, bounces and all")
MACRO_CONFIG_INT(NullAimLineAlpha, null_aim_line_alpha, 55, 5, 100, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Opacity of the aim lines")
MACRO_CONFIG_INT(NullAimLineTicks, null_aim_line_ticks, 50, 5, 200, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far ahead a thrown shot is drawn, in ticks (50 ticks = 1 second)")

// Vision - bullet lines
MACRO_CONFIG_INT(NullBulletLineSelfOnly, null_bullet_line_self_only, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Only shells you fired")
MACRO_CONFIG_INT(NullBulletLineGun, null_bullet_line_gun, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Draw pistol bullets")
MACRO_CONFIG_INT(NullBulletLineShotgun, null_bullet_line_shotgun, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Draw shotgun bullets")
MACRO_CONFIG_INT(NullBulletLineGrenade, null_bullet_line_grenade, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Draw grenades")
MACRO_CONFIG_INT(NullBulletLineAlpha, null_bullet_line_alpha, 75, 5, 100, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Opacity of the bullet lines")

// Misc - the small helpers that edit the input on its way out
MACRO_CONFIG_INT(NullAutoFire, null_auto_fire, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Keep firing while the fire button is held, at the engine's reload rate")
MACRO_CONFIG_INT(NullAutoRehook, null_auto_rehook, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Re-grab the moment your hook comes off, while the button is held")
MACRO_CONFIG_INT(NullRandomTimeoutSeed, null_random_timeout_seed, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Make a new timeout code before each connection (you lose your tee on a drop)")
MACRO_CONFIG_INT(NullAutoRehookTicks, null_auto_rehook_ticks, 12, 1, 60, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How long the hook keeps aiming at a target it lost, in ticks")
MACRO_CONFIG_INT(NullKillOnFreeze, null_kill_on_freeze, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Kill yourself the moment you freeze")
MACRO_CONFIG_INT(NullKillOnDeepFreeze, null_kill_on_deep_freeze, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Kill yourself on deep freeze")
MACRO_CONFIG_INT(NullHideChatBubble, null_hide_chat_bubble, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Don't show the typing bubble, and keep moving while you type")

// Combat - helpers that swing your weapon and hold your footing for you
MACRO_CONFIG_INT(NullAutoHammer, null_auto_hammer, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "While a hammer is in hand, swing it at whoever comes into its reach")
MACRO_CONFIG_INT(NullAutoHammerRange, null_auto_hammer_range, 0, 0, 2, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How close a target must be to trigger the swing: 0 touch (true hit range), 1 near, 2 max")
MACRO_CONFIG_INT(NullAutoGrenade, null_auto_grenade, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "With a grenade in hand, answer whoever HAMMERS you - throw a shell dead on them for maximum knockback")
MACRO_CONFIG_INT(NullAutoGrenadeRange, null_auto_grenade_range, 6, 1, 40, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How near the hammerer must be (in tiles) to count and be answered")
MACRO_CONFIG_INT(NullAutoGrenadeDelay, null_auto_grenade_delay, 0, 0, 50, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How many ticks after the hammer hit to throw the grenade (0 = at once)")
MACRO_CONFIG_INT(NullAutoGrenadeShock, null_auto_grenade_shock, 6, 1, 40, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How hard a knock counts as a hammer hit (velocity jump); lower is more sensitive")
MACRO_CONFIG_INT(NullAutoGrenadeSafe, null_auto_grenade_safe, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Hold the shell when its own blast would knock you into freeze or death - never trade your own life for the shot")
MACRO_CONFIG_INT(NullCounterHammer, null_counter_hammer, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "With a hammer in hand, instantly swing back at whoever hammers you")
MACRO_CONFIG_INT(NullHookFlicker, null_hook_flicker, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "While hooking a person, briefly drop and instantly re-grab the hook at short random intervals to scramble an enemy bot's calculations (only when a re-grab is possible)")
MACRO_CONFIG_INT(NullHookFlickerDelay, null_hook_flicker_delay, 1, 0, 2, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Gap between flicks: 0 slow, 1 medium, 2 fast; each flick's gap is randomised within the mode")
MACRO_CONFIG_INT(NullJuke, null_juke, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "After a hook, twitch left and right in the air like a moonwalk to scramble an enemy bot's hook/rocket prediction")
MACRO_CONFIG_INT(NullJukeMode, null_juke_mode, 0, 0, 2, CFGFLAG_CLIENT | CFGFLAG_SAVE, "When to juke: 0 after a hook lets go, 1 while being hooked, 2 both (while hooked yields to Hook counter)")
MACRO_CONFIG_INT(NullJukeTicks, null_juke_ticks, 20, 2, 100, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How long the after-hook juke lasts, in ticks")
MACRO_CONFIG_INT(NullHookCling, null_hook_cling, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "While you hook a person, glue yourself to a chosen side of them - the offensive twin of Hook counter")
MACRO_CONFIG_INT(NullHookClingUp, null_hook_cling_up, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Allow clinging to the top of whoever you hook")
MACRO_CONFIG_INT(NullHookClingDown, null_hook_cling_down, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Allow clinging to the bottom of whoever you hook")
MACRO_CONFIG_INT(NullHookClingLeft, null_hook_cling_left, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Allow clinging to the left of whoever you hook")
MACRO_CONFIG_INT(NullHookClingRight, null_hook_cling_right, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Allow clinging to the right of whoever you hook")
MACRO_CONFIG_INT(NullQuickStop, null_quick_stop, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Kill your horizontal momentum the instant you let go of the movement keys")
MACRO_CONFIG_INT(NullQuickStopGround, null_quick_stop_ground, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Only stop while on the ground, never in the air")

// Feature binds. Each holds the key id (0 = unbound) that toggles a feature from the
// Binds settings page. One config per bindable feature; the page and the CNullBinds
// input handler share the table in null/binds.cpp. Max is generous so any key id fits.
MACRO_CONFIG_INT(NullBindGodMode, null_bind_godmode, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Never die (0 = unbound)")
MACRO_CONFIG_INT(NullBindGodModeDummy, null_bind_godmode_dummy, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Never die for the dummy (0 = unbound)")
MACRO_CONFIG_INT(NullBindDodging, null_bind_dodging, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Dodging shots (0 = unbound)")
MACRO_CONFIG_INT(NullBindHammerDodge, null_bind_hammer_dodge, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Hammer avoidance (0 = unbound)")
MACRO_CONFIG_INT(NullBindRocketDodge, null_bind_rocket_dodge, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Stepping off the edge (0 = unbound)")
MACRO_CONFIG_INT(NullBindSerial, null_bind_serial, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles the Serial killer (0 = unbound)")
MACRO_CONFIG_INT(NullBindSerialDummy, null_bind_serial_dummy, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles the Serial killer for the dummy (0 = unbound)")
MACRO_CONFIG_INT(NullBindAimbot, null_bind_aimbot, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles the Aimbot (0 = unbound)")
MACRO_CONFIG_INT(NullBindFakeAim, null_bind_fake_aim, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Fake aim (0 = unbound)")
MACRO_CONFIG_INT(NullBindFlyMode, null_bind_flymode, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Fly mode (0 = unbound)")
MACRO_CONFIG_INT(NullBindFlyHold, null_bind_flyhold, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that flies while held: hold it and move the mouse to fly, release to stop (0 = unbound)")
MACRO_CONFIG_INT(NullBindVersionSpoof, null_bind_version_spoof, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Version spoofing (0 = unbound)")
// Overlay-hold binds: held to act, and NOT consumed - the key keeps its own function.
MACRO_CONFIG_INT(NullBindAutoHammer, null_bind_auto_hammer, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key held to auto-hammer; the key keeps its own bind (0 = unbound, always on)")
MACRO_CONFIG_INT(NullBindAutoGrenade, null_bind_auto_grenade, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key held to auto-grenade; the key keeps its own bind (0 = unbound, always on)")
MACRO_CONFIG_INT(NullBindAimbotHook, null_bind_aimbot_hook, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key held to throw an aimbot-aimed hook; the key keeps its own bind (0 = unbound)")
MACRO_CONFIG_INT(NullBindBalanceBot, null_bind_balance_bot, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key held to balance-bot; drives a/d to line your X up with the nearest player (the key keeps its own bind)")
MACRO_CONFIG_INT(NullBindCounterHammer, null_bind_counter_hammer, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Counter hammer (0 = unbound)")
MACRO_CONFIG_INT(NullBindHookFlicker, null_bind_hook_flicker, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Hook flicker (0 = unbound)")
MACRO_CONFIG_INT(NullBindJuke, null_bind_juke, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Juke (0 = unbound)")
MACRO_CONFIG_INT(NullBindHookCling, null_bind_hook_cling, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Hook cling (0 = unbound)")
MACRO_CONFIG_INT(NullBindAnchorHook, null_bind_anchor_hook, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Anchor hook (0 = unbound)")
MACRO_CONFIG_INT(NullBindQuickStop, null_bind_quick_stop, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Quick stop (0 = unbound)")
MACRO_CONFIG_INT(NullBindAutoHammerToggle, null_bind_auto_hammer_toggle, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Auto hammer (0 = unbound)")
MACRO_CONFIG_INT(NullBindAutoGrenadeToggle, null_bind_auto_grenade_toggle, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Auto grenade (0 = unbound)")
MACRO_CONFIG_INT(NullBindKnockback, null_bind_knockback, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Position Hold (0 = unbound)")
MACRO_CONFIG_INT(NullBindGrenadeBoost, null_bind_grenade_boost, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles grenade boost (0 = unbound)")
MACRO_CONFIG_INT(NullGrenadeBoostResume, null_grenade_boost_resume, 2, 1, 2, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Last grenade boost mode to restore with the toggle key")
MACRO_CONFIG_INT(NullBoostSpeed, null_boost_speed, 10, 0, 30, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Minimum speed for regular boosts")
MACRO_CONFIG_INT(NullBoostLead, null_boost_lead, 5, 1, 8, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Maximum flight time in ticks for regular boosts")
MACRO_CONFIG_INT(NullBoostShotgun, null_boost_shotgun, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Allow shotgun ricochets for automatic boosts")
MACRO_CONFIG_INT(NullBoostPause, null_boost_pause, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Pause automatic weapon boosts in combat or crowds")
MACRO_CONFIG_INT(NullBoostLite, null_boost_lite, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Reduce ordinary boost search on simple paths; may miss boosts")
MACRO_CONFIG_INT(NullBoostCrowd, null_boost_crowd, 3, 0, 10, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Nearby tees that pause boosts (0 off)")
MACRO_CONFIG_INT(NullBoostRadius, null_boost_radius, 5, 1, 12, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Crowd radius in tiles")
MACRO_CONFIG_INT(NullBoostCrowdMs, null_boost_crowdms, 2000, 0, 5000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Wait after leaving a crowd in ms")
MACRO_CONFIG_INT(NullBoostHammerMs, null_boost_hammerms, 2000, 0, 5000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Wait after a hammer hit in ms")
MACRO_CONFIG_INT(NullBoostHookMs, null_boost_hookms, 1000, 0, 5000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Wait after another tee releases you in ms")
MACRO_CONFIG_INT(NullBoostContacts, null_boost_contacts, 2, 0, 2, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Use nearby tees for boosts: 0 surfaces only, 1 surfaces and slow tees, 2 any valid object")
MACRO_CONFIG_INT(NullBoostSave, null_boost_save, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Refine native rescue angles")
MACRO_CONFIG_INT(NullBoostAuto, null_boost_auto, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Allow weapon switching for regular boosts")
MACRO_CONFIG_INT(NullBindAvoidRocket, null_bind_avoid_rocket, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Avoid rockets (0 = unbound)")
MACRO_CONFIG_INT(NullBindDummyLaserUnfreeze, null_bind_dummy_laser_unfreeze, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Dummy laser auto unfreeze (0 = unbound)")
MACRO_CONFIG_INT(NullBindHookCounter, null_bind_hook_counter, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that toggles Hook counter (0 = unbound)")

MACRO_CONFIG_INT(NullHandsOff, null_hands_off, 0, 0, 1, CFGFLAG_CLIENT, "Hands-off: click a destination or a player to drive the tee autonomously")
MACRO_CONFIG_INT(NullHandsOffIdleLook, null_hands_off_idle_look, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Occasional idle glances while Hands-off is resting")
MACRO_CONFIG_INT(NullHandsOffPlanDraw, null_hands_off_plan_draw, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Draw the selected Hands-off physics trajectory in blue")
MACRO_CONFIG_INT(NullHandsOffRemoveDefeated, null_hands_off_remove_defeated, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Remove defeated enemies from the Hands-off threat list")
MACRO_CONFIG_INT(NullHandsOffRiskMap, null_hands_off_risk_map, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Show the estimated Hands-off danger field")
MACRO_CONFIG_INT(NullHandsOffContactRetreat, null_hands_off_contact_retreat, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Temporarily leave a risky destination after player contact")
MACRO_CONFIG_INT(NullHandsOffNetworkGuard, null_hands_off_network_guard, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Adapt Hands-off safety to latency spikes and stale server updates")
MACRO_CONFIG_INT(NullHandsOffSaveFriends, null_hands_off_save_friends, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Use the controlled tee's laser to rescue selected friends when movement allows it")
MACRO_CONFIG_INT(NullHandsOffRescueFriends, null_hands_off_rescue_friends, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Travel to selected frozen friends and extract them with hook, hammer or laser")
MACRO_CONFIG_INT(NullHandsOffRescuePriority, null_hands_off_rescue_priority, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Hands-off priority: 0 enemies first, 1 rescue friends first")
MACRO_CONFIG_INT(NullHandsOffManualTakeover, null_hands_off_manual_takeover, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Press WASD to take over from Hands-off immediately")
MACRO_CONFIG_INT(NullHandsOffTakeoverMode, null_hands_off_takeover_mode, 2, 0, 2, CFGFLAG_CLIENT | CFGFLAG_SAVE, "WASD takeover mode: 0 turn off Hands-off, 1 resume immediately on release, 2 resume after delay")
MACRO_CONFIG_INT(NullHandsOffTakeoverDelay, null_hands_off_takeover_delay, 2, 1, 10, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Seconds to wait after releasing manual keys before Hands-off resumes")
MACRO_CONFIG_INT(NullHandsOffTargetDummy, null_hands_off_target_dummy, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Allow selecting your own dummy as a Hands-off enemy or friend")
MACRO_CONFIG_INT(NullHandsOffSmartCombat, null_hands_off_smart_combat, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Hands-off advanced combat: ballistic grenade knockback, physics hook lead, DDRace shotgun pulls, and joint-physics kill rollouts")
MACRO_CONFIG_INT(NullHandsOffFastParkour, null_hands_off_fast_parkour, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Hands-off upgraded parkour: checkpoint beam search, corner/swing hooks, speed preservation, and pre-aim")
MACRO_CONFIG_INT(NullHandsOffSweptFreeze, null_hands_off_swept_freeze, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Fast exact swept-freeze contact checks in autonomous safety rollouts")
MACRO_CONFIG_INT(NullHandsOffUnfreezeJump, null_hands_off_unfreeze_jump, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Detect and execute momentum/hook unfreeze jumps across freeze barriers onto unfreeze tiles")
MACRO_CONFIG_INT(NullHandsOffAvoidTeleports, null_hands_off_avoid_teleports, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Avoid entering teleports in pathfinding and movement unless explicitly selected")

// Serial Killer
//
// It protects itself by not trying to. What it writes becomes the held input, and
// god mode then watches it exactly as it watches a player's keys - same window,
// same veto, same rescue. So it is free to be as reckless as it likes about where
// it walks, and there is no second survival rule here that could quietly disagree
// with the first one.
MACRO_CONFIG_INT(NullSerialKiller, null_serial_killer, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Pick a target and hunt them down: walk to them, hook in, hammer and grenade")
MACRO_CONFIG_INT(NullSerialKillerDummy, null_serial_killer_dummy, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Run the serial killer on the tee you are not controlling (enable Never die for it too)")
MACRO_CONFIG_INT(NullSerialOwn, null_serial_own, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Let the serial killer hunt your own other tee (for testing alone)")
MACRO_CONFIG_INT(NullSerialPick, null_serial_pick, 0, 0, 3, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How the victim is chosen: 0 nearest the crosshair, 1 nearest you, 2 nearest on the war list, 3 nearest on the attack list")
MACRO_CONFIG_INT(NullSerialPickDummy, null_serial_pick_dummy, 0, 0, 3, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How the dummy's victim is chosen: 0 nearest it, 1 nearest on the war list, 2 nearest on the attack list, 3 the same target as your main serial killer")
MACRO_CONFIG_INT(NullSerialAdvance, null_serial_advance, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Move on to the next victim once the current one is finished")
MACRO_CONFIG_INT(NullSerialRange, null_serial_range, 1400, 100, 4000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far away a victim may be and still be chased, in world units")
MACRO_CONFIG_INT(NullSerialLead, null_serial_lead, 8, 0, 40, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far ahead of the victim it aims, in ticks of their speed; 0 aims at them")
MACRO_CONFIG_INT(NullSerialHook, null_serial_hook, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Use the hook to close the distance, thrown along the clear route")
MACRO_CONFIG_INT(NullSerialHammer, null_serial_hammer, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Use the hammer at point-blank range")
MACRO_CONFIG_INT(NullSerialGrenade, null_serial_grenade, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Use the grenade, alternating with the hammer up close")
// Never hammer somebody who is already frozen, and the reason is in the engine
// rather than in an opinion: CCharacter::FireWeapon ends every hammer hit with
// pTarget->Unfreeze(). A swing at a frozen tee is not a hit, it is first aid.
MACRO_CONFIG_INT(NullSerialWakeGuard, null_serial_wake_guard, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Never hammer a frozen player (a hammer unfreezes them); use the grenade instead")
MACRO_CONFIG_INT(NullSerialGiveUp, null_serial_giveup, 75, 0, 500, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Give up a target once frozen and stuck in freeze for this many ticks (50 = 1s); 0 never")
MACRO_CONFIG_INT(NullSerialShove, null_serial_shove, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Stand on the side that throws them toward freeze")
MACRO_CONFIG_INT(NullSerialShoveRange, null_serial_shove_range, 260, 0, 1000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far from the victim to look for freeze to throw them into, in world units")
MACRO_CONFIG_INT(NullSerialCarry, null_serial_carry, 700, 0, 3000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far it will carry a frozen player to find lasting freeze, in world units")
MACRO_CONFIG_INT(NullSerialHaul, null_serial_haul, 220, 0, 1000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How much it prefers hauling them toward freeze over landing hits")
MACRO_CONFIG_INT(NullSerialSafeRange, null_serial_safe_range, 200, 0, 1000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far around a standing spot it looks for hazards to itself, in world units")
MACRO_CONFIG_INT(NullSerialSafety, null_serial_safety, 140, 0, 1000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How much a standing spot's safety counts against how well it throws them")
MACRO_CONFIG_INT(NullSerialPress, null_serial_press, 260, 0, 1000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How much it wants to be right on top of them")
MACRO_CONFIG_INT(NullSerialAbove, null_serial_above, 60, 0, 1000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How much it prefers to stand ABOVE the target in a fight (a mild nudge; the freeze-direction terms still outrank it, so it only decides on neutral ground); 0 off")
MACRO_CONFIG_INT(NullSerialForesight, null_serial_foresight, 220, 0, 2000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How much it weighs what the target could do to a spot before standing there")
MACRO_CONFIG_INT(NullSerialForesightRange, null_serial_foresight_range, 500, 0, 2000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far a target must be from a spot to be able to reach it, in world units")
MACRO_CONFIG_INT(NullSerialIgnoreFriends, null_serial_ignore_friends, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Never pick someone on your friends list")
MACRO_CONFIG_INT(NullSerialPathInterval, null_serial_path_interval, 25, 1, 200, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How many ticks between route recalculations")
MACRO_CONFIG_INT(NullSerialNavigation, null_serial_navigation, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Compare short safe movement rollouts while crossing obstacles; 0 disables the extra terrain simulation")
MACRO_CONFIG_INT(NullAutopsy, null_autopsy, 0, 0, 2, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Write a report of how a fight ended to null_autopsy.txt: 0 off, 1 deaths, 2 also kills")
MACRO_CONFIG_INT(NullSerialDraw, null_serial_draw, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Ring the victim: solid while locked, faint while taking whoever is nearest")

MACRO_CONFIG_INT(NullPlayInMenu, null_play_in_menu, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Keep playing while the menu is open")

// TAS - tool-assisted speedrun recorder (hidden until revealed)
//
// null_tas_enabled reveals the TAS tab in the settings menu; typed once in the console it
// turns the whole feature on. Off by default so the feature can be built and tested
// without shipping it to everyone.
MACRO_CONFIG_INT(NullTasEnabled, null_tas_enabled, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Show the TAS-Beta tab and enable the recorder")
MACRO_CONFIG_INT(NullTasDrawPath, null_tas_draw_path, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Draw the recorded route and its start on the map")
MACRO_CONFIG_INT(NullTasEndRing, null_tas_end_ring, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Editor: draw the orange ring where the run ends (off by default)")
MACRO_CONFIG_INT(NullTasAutoReplay, null_tas_auto_replay, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Loop a playback back to the start when it finishes")
MACRO_CONFIG_INT(NullTasOnFreeze, null_tas_on_freeze, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Restart the run if the tee freezes during playback")
MACRO_CONFIG_INT(NullTasKill, null_tas_kill, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Send /kill after a playback finishes")
MACRO_CONFIG_INT(NullTasTps, null_tas_tps, 20, 1, 50, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How many ticks a second the editor advances while a step key is held")
MACRO_CONFIG_INT(NullTasCoast, null_tas_coast, 8, 0, 200, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How many ticks the editor keeps time flowing after you stop steering, before it freezes")
MACRO_CONFIG_INT(NullTasFreezeRewind, null_tas_freeze_rewind, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Editor: when the tee slides into freeze, jump back so you can retry the move")
MACRO_CONFIG_INT(NullTasFreezeRewindTicks, null_tas_freeze_rewind_ticks, 12, 1, 200, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Editor: how many ticks to jump back when the auto-rewind on freeze fires")
MACRO_CONFIG_INT(NullTasFirePreview, null_tas_fire_preview, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Editor: draw the look-ahead line (where the current input carries the tee, plus each shot's flight)")
MACRO_CONFIG_INT(NullTasAllWeapons, null_tas_all_weapons, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Editor: give the sandbox tee every weapon with endless ammo (for building weapon runs)")
MACRO_CONFIG_INT(NullTasPredictFire, null_tas_predict_fire, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Editor: the look-ahead assumes you keep firing the held weapon, so its knockback shows in the path")
MACRO_CONFIG_INT(NullTasHookPreview, null_tas_hook_preview, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Editor: show where a hook thrown along your aim would grab, and the swing it pulls you into")
MACRO_CONFIG_INT(NullTasWeaponLaser, null_tas_weapon_laser, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Editor: always draw the held weapon's aim line (otherwise it shows only while you hold S)")
MACRO_CONFIG_INT(NullTasPreviewLen, null_tas_preview_len, 45, 10, 150, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Editor: how far ahead (in ticks) the drift/hook/fire look-ahead paths are drawn")
// The editor's own keys, rebindable like any other bind. Defaults are the original fixed keys
// (LCTRL, TAB, arrows, B, S) - assign whatever you like on the TAS settings page.
MACRO_CONFIG_INT(NullTasKeyMenu, null_tas_key_menu, 224, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Editor key: open/close the control menu (default LCTRL)")
MACRO_CONFIG_INT(NullTasKeyFlow, null_tas_key_flow, 43, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Editor key: hold to keep time flowing (default TAB)")
MACRO_CONFIG_INT(NullTasKeySeekBack, null_tas_key_seek_back, 80, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Editor key: seek one tick back (default LEFT)")
MACRO_CONFIG_INT(NullTasKeySeekFwd, null_tas_key_seek_fwd, 79, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Editor key: seek one tick forward (default RIGHT)")
MACRO_CONFIG_INT(NullTasKeySpeedUp, null_tas_key_speed_up, 82, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Editor key: editor speed up (default UP)")
MACRO_CONFIG_INT(NullTasKeySpeedDown, null_tas_key_speed_down, 81, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Editor key: editor speed down (default DOWN)")
MACRO_CONFIG_INT(NullTasKeyBoost, null_tas_key_boost, 5, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Editor key: hold for the boost aim assist (default B)")
MACRO_CONFIG_INT(NullTasKeyLaser, null_tas_key_laser, 22, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Editor key: hold to show the weapon laser (default S)")
MACRO_CONFIG_INT(NullBindTas, null_bind_tas, 0, 0, 2048, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Key that plays or stops the loaded TAS (0 = unbound)")

// Aimbot
MACRO_CONFIG_INT(NullAimbot, null_aimbot, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Point the aim at a target for you; stands down whenever god mode steers. Your crosshair never moves")
MACRO_CONFIG_INT(NullAimbotHook, null_aimbot_hook, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Aim the hook (separate from the weapons)")
MACRO_CONFIG_INT(NullAimbotHammer, null_aimbot_hammer, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Aim the hammer")
MACRO_CONFIG_INT(NullAimbotGun, null_aimbot_gun, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Aim the pistol")
MACRO_CONFIG_INT(NullAimbotShotgun, null_aimbot_shotgun, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Aim the shotgun")
MACRO_CONFIG_INT(NullAimbotGrenade, null_aimbot_grenade, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Aim the grenade")
MACRO_CONFIG_INT(NullAimbotLaser, null_aimbot_laser, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Aim the laser")
MACRO_CONFIG_INT(NullAimbotFov, null_aimbot_fov, 90, 5, 360, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How wide the field of view is around your aim, in degrees; 360 is a full circle")
MACRO_CONFIG_INT(NullAimbotRange, null_aimbot_range, 380, 50, 2000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How far the aim reaches along your facing, in world units")
// Per-weapon field of view and range. Each weapon is aimed and thrown differently - a
// hook wants a tight wedge at rope length, a grenade a wide one that outranges it - so
// each carries its own two numbers, chosen in the menu one weapon at a time. The globals
// above are the fallback and the defaults these were seeded from.
MACRO_CONFIG_INT(NullAimbotFovHook, null_aimbot_fov_hook, 90, 5, 360, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Field of view for the hook, in degrees")
MACRO_CONFIG_INT(NullAimbotFovHammer, null_aimbot_fov_hammer, 90, 5, 360, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Field of view for the hammer, in degrees")
MACRO_CONFIG_INT(NullAimbotFovGun, null_aimbot_fov_gun, 90, 5, 360, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Field of view for the pistol, in degrees")
MACRO_CONFIG_INT(NullAimbotFovShotgun, null_aimbot_fov_shotgun, 90, 5, 360, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Field of view for the shotgun, in degrees")
MACRO_CONFIG_INT(NullAimbotFovGrenade, null_aimbot_fov_grenade, 120, 5, 360, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Field of view for the grenade, in degrees")
MACRO_CONFIG_INT(NullAimbotFovLaser, null_aimbot_fov_laser, 90, 5, 360, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Field of view for the laser, in degrees")
MACRO_CONFIG_INT(NullAimbotRangeHook, null_aimbot_range_hook, 380, 50, 2000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Range for the hook, in world units")
MACRO_CONFIG_INT(NullAimbotRangeHammer, null_aimbot_range_hammer, 200, 50, 2000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Range for the hammer, in world units")
MACRO_CONFIG_INT(NullAimbotRangeGun, null_aimbot_range_gun, 700, 50, 2000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Range for the pistol, in world units")
MACRO_CONFIG_INT(NullAimbotRangeShotgun, null_aimbot_range_shotgun, 600, 50, 2000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Range for the shotgun, in world units")
MACRO_CONFIG_INT(NullAimbotRangeGrenade, null_aimbot_range_grenade, 900, 50, 2000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Range for the grenade, in world units")
MACRO_CONFIG_INT(NullAimbotRangeLaser, null_aimbot_range_laser, 900, 50, 2000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Range for the laser, in world units")
// Which weapon the per-weapon sliders in the menu are editing right now. Menu state, not
// a behaviour: the aimbot never reads it. 0 hook, then hammer, pistol, shotgun, grenade, laser.
MACRO_CONFIG_INT(NullAimbotWeaponSel, null_aimbot_weapon_sel, 0, 0, 5, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Which weapon the per-weapon aim settings edit")
// Hit for maximum knockback. Instead of aiming to merely land on the target, aim the shot
// so its blast flings them the hardest: a direct, un-led shot straight at them, which
// detonates on the near side and throws them away from you at full force, the way a rocket
// to the feet at point-blank does. Only kicks in inside the knock range below, where a flat
// shot is a sure thing; past it, the ordinary aim (which leads and can lob) takes over, so
// hit rate is never traded away. Per weapon, for the ones whose shot actually pushes.
MACRO_CONFIG_INT(NullAimbotKnockGun, null_aimbot_knock_gun, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Aim the pistol for maximum knockback up close")
MACRO_CONFIG_INT(NullAimbotKnockShotgun, null_aimbot_knock_shotgun, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Aim the shotgun for maximum knockback up close")
MACRO_CONFIG_INT(NullAimbotKnockGrenade, null_aimbot_knock_grenade, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Aim the grenade for maximum knockback up close")
MACRO_CONFIG_INT(NullAimbotKnockLaser, null_aimbot_knock_laser, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Aim the laser for maximum knockback up close")
MACRO_CONFIG_INT(NullAimbotKnockRange, null_aimbot_knock_range, 200, 40, 800, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How close a target must be for the max-knockback aim, in world units")
// Per-weapon target priority. 0 nearest to the crosshair, 1 nearest to you. Its own per
// weapon because a hook wants whoever you are looking at and a grenade whoever is closest.
MACRO_CONFIG_INT(NullAimbotPriorityHook, null_aimbot_priority_hook, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Who the hook picks: 0 nearest the crosshair, 1 nearest you")
MACRO_CONFIG_INT(NullAimbotPriorityHammer, null_aimbot_priority_hammer, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Who the hammer picks: 0 nearest the crosshair, 1 nearest you")
MACRO_CONFIG_INT(NullAimbotPriorityGun, null_aimbot_priority_gun, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Who the pistol picks: 0 nearest the crosshair, 1 nearest you")
MACRO_CONFIG_INT(NullAimbotPriorityShotgun, null_aimbot_priority_shotgun, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Who the shotgun picks: 0 nearest the crosshair, 1 nearest you")
MACRO_CONFIG_INT(NullAimbotPriorityGrenade, null_aimbot_priority_grenade, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Who the grenade picks: 0 nearest the crosshair, 1 nearest you")
MACRO_CONFIG_INT(NullAimbotPriorityLaser, null_aimbot_priority_laser, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Who the laser picks: 0 nearest the crosshair, 1 nearest you")
// Per-weapon FOV drawing. Each weapon's wedge is its own: 0 never drawn, 1 always drawn,
// 2 drawn only while that weapon is the one in your hand (the hook, only while its key is
// down). So the hook's cone can stay up at all times while everything else appears only
// when it is what you are actually holding. Hook always-on by default.
MACRO_CONFIG_INT(NullAimbotDrawHook, null_aimbot_draw_hook, 1, 0, 2, CFGFLAG_CLIENT | CFGFLAG_SAVE, "The hook's wedge: 0 off, 1 always, 2 only while hooking")
MACRO_CONFIG_INT(NullAimbotDrawHammer, null_aimbot_draw_hammer, 0, 0, 2, CFGFLAG_CLIENT | CFGFLAG_SAVE, "The hammer's wedge: 0 off, 1 always, 2 only in hand")
MACRO_CONFIG_INT(NullAimbotDrawGun, null_aimbot_draw_gun, 0, 0, 2, CFGFLAG_CLIENT | CFGFLAG_SAVE, "The pistol's wedge: 0 off, 1 always, 2 only in hand")
MACRO_CONFIG_INT(NullAimbotDrawShotgun, null_aimbot_draw_shotgun, 0, 0, 2, CFGFLAG_CLIENT | CFGFLAG_SAVE, "The shotgun's wedge: 0 off, 1 always, 2 only in hand")
MACRO_CONFIG_INT(NullAimbotDrawGrenade, null_aimbot_draw_grenade, 0, 0, 2, CFGFLAG_CLIENT | CFGFLAG_SAVE, "The grenade's wedge: 0 off, 1 always, 2 only in hand")
MACRO_CONFIG_INT(NullAimbotDrawLaser, null_aimbot_draw_laser, 0, 0, 2, CFGFLAG_CLIENT | CFGFLAG_SAVE, "The laser's wedge: 0 off, 1 always, 2 only in hand")
// Per-weapon wedge opacity, 5-100. Its own per weapon, so a cone you keep up all the time
// can sit faint while the one for the weapon in hand is bold.
MACRO_CONFIG_INT(NullAimbotAlphaHook, null_aimbot_alpha_hook, 28, 5, 100, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Opacity of the hook's wedge")
MACRO_CONFIG_INT(NullAimbotAlphaHammer, null_aimbot_alpha_hammer, 28, 5, 100, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Opacity of the hammer's wedge")
MACRO_CONFIG_INT(NullAimbotAlphaGun, null_aimbot_alpha_gun, 28, 5, 100, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Opacity of the pistol's wedge")
MACRO_CONFIG_INT(NullAimbotAlphaShotgun, null_aimbot_alpha_shotgun, 28, 5, 100, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Opacity of the shotgun's wedge")
MACRO_CONFIG_INT(NullAimbotAlphaGrenade, null_aimbot_alpha_grenade, 28, 5, 100, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Opacity of the grenade's wedge")
MACRO_CONFIG_INT(NullAimbotAlphaLaser, null_aimbot_alpha_laser, 28, 5, 100, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Opacity of the laser's wedge")
MACRO_CONFIG_INT(NullAimbotLineOfSight, null_aimbot_line_of_sight, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Ignore anyone behind a wall")
MACRO_CONFIG_INT(NullAimbotDrawFov, null_aimbot_draw_fov, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Draw the FOV wedge and mark whoever is picked")
MACRO_CONFIG_INT(NullAimbotPriority, null_aimbot_priority, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Who wins when several are in range: 0 nearest the crosshair, 1 simply nearest")
MACRO_CONFIG_INT(NullAimbotIgnoreFriends, null_aimbot_ignore_friends, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Never pick someone on your friends list")
MACRO_CONFIG_INT(NullAimbotReach, null_aimbot_reach, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Let each weapon reach as far as it really does, not one shared range")
MACRO_CONFIG_INT(NullAimbotArc, null_aimbot_arc, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Lob a grenade over a wall when the flat shot is blocked")
MACRO_CONFIG_INT(NullAimbotLead, null_aimbot_lead, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Aim where the target will be, not where they are, for weapons with flight time")
MACRO_CONFIG_INT(NullPingLead, null_ping_lead, 0, 0, 10, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Ping compensation (experimental): lead every target by up to this many ticks, scaled to your live ping, so aim and hooks connect through latency (0 = off)")
MACRO_CONFIG_INT(NullAimbotSticky, null_aimbot_sticky, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Stay on your current target instead of flicking to whoever is momentarily best")
MACRO_CONFIG_INT(NullAimbotStickyMargin, null_aimbot_sticky_margin, 33, 0, 90, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How much better a rival must be to steal the aim, as a percent")
MACRO_CONFIG_INT(NullAimbotWallbounce, null_aimbot_wallbounce, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Aim a laser off a wall to reach someone behind it")
MACRO_CONFIG_INT(NullAimbotWallbounceRays, null_aimbot_wallbounce_rays, 120, 24, 360, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How many aim angles to try when searching for a wall bounce")

// Vision - status HUD
//
// A small on-screen panel that lists the Null features which are switched on, so a
// glance says what is driving without opening the menu. Draws only your own state, in a
// corner, and is meant to sit out of the way - off by default for the OFF ones, sized and
// placed to taste.
MACRO_CONFIG_INT(NullHud, null_hud, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Show a small panel of which Null features are active while you play")
MACRO_CONFIG_INT(NullHudSize, null_hud_size, 75, 30, 250, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Size of the status panel, in percent")
MACRO_CONFIG_INT(NullHudPos, null_hud_pos, 5, 0, 5, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Where the status panel sits: 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right, 4 middle-left, 5 middle-right")
MACRO_CONFIG_INT(NullHudShowOff, null_hud_show_off, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Panel mode: 0 lists only the features that are on, adding and removing them as you toggle; 1 lists every feature with an on/off mark")

// Misc - version spoof
//
// Three things a server can read, and only two of them belong here. The protocol
// handshake (GAME_NETVERSION) is deliberately absent: it is the question "do we
// agree on what the bytes mean", so changing it does not disguise a client, it
// refuses a connection.
MACRO_CONFIG_INT(NullTClientIdentity, null_tclient_identity, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Send a TClient announcement with Current identity on the next 0.6 connection")
MACRO_CONFIG_INT(NullIdentityProfile, null_identity_profile, 0, 0, 4, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Advertised 0.6 client: 0 Current, 1 DDNet, 2 TClient, 3 BestClient, 4 rotate on reconnect")
MACRO_CONFIG_INT(NullVersionSpoof, null_version_spoof, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Send the configured DDNet version")
MACRO_CONFIG_STR(NullVersionStr, null_version_str, 96, "", CFGFLAG_CLIENT | CFGFLAG_SAVE, "The name sent with it; empty sends hashless DDNet")
MACRO_CONFIG_INT(NullVersionNum, null_version_num, 20020, 0, 100000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "The version number sent; a DDNet server gates features on it")

// Misc - fake aim
MACRO_CONFIG_INT(NullModDetector, null_mod_detector, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Detect players whose exact names match the supplied moderator list")
MACRO_CONFIG_INT(NullModDetectorWarning, null_mod_detector_warning, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Show MOD DETECTED in the upper left while a listed player is present")
MACRO_CONFIG_INT(NullModDetectorDisableAvoid, null_mod_detector_disable_avoid, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Temporarily suspend main and dummy Avoid while a listed player is present; keep saved settings")
MACRO_CONFIG_INT(NullFakeAim, null_fake_aim, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Send a different aim than the one you use; stands down on ticks a hook or shot goes out. Your crosshair never moves")
MACRO_CONFIG_INT(NullFakeAimMode, null_fake_aim_mode, 0, 0, 5, CFGFLAG_CLIENT | CFGFLAG_SAVE, "What the sent aim does: Mouse your real aim, Robot only when real, Spin, Random, Reverse, Nearest")
MACRO_CONFIG_INT(NullFakeAimSpin, null_fake_aim_spin, 720, 10, 3600, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How fast the turning modes turn, in degrees per second (per tick, not per frame)")
MACRO_CONFIG_INT(NullFakeAimSendAlways, null_fake_aim_send_always, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Send a packet whenever the fake aim moves (off by default)")
MACRO_CONFIG_INT(NullFakeAimVisible, null_fake_aim_visible, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Render your own tee from the aim you send, so it looks as others see it")

// Fly Mode
MACRO_CONFIG_INT(NullFlyMode, null_flymode, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Hold the tee on a marker you steer with WASD or by dragging with the left mouse")
MACRO_CONFIG_INT(NullFlyModeSpeed, null_flymode_speed, 600, 50, 4000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How fast WASD moves the marker, in world units per second")
MACRO_CONFIG_INT(NullFlyModeHorizon, null_flymode_horizon, 6, 2, 80, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How many ticks ahead each candidate move is simulated")
MACRO_CONFIG_INT(NullFlyModeHookAngles, null_flymode_hook_angles, 12, 8, 128, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How finely surroundings are scanned for surfaces to hold on to")
MACRO_CONFIG_INT(NullFlyModeProfile, null_flymode_profile, 0, 0, 1, CFGFLAG_CLIENT, "Report how long planning takes and how many ticks it simulates, to the console")
MACRO_CONFIG_INT(NullFlyModeSimRadius, null_flymode_sim_radius, 0, 0, 4000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Ignore entities beyond this range; 0 leaves only your tee and the map, in world units")
MACRO_CONFIG_COL(NullFlyModeColor, null_flymode_color, 8388502, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Colour of the fly mode marker")
MACRO_CONFIG_INT(NullFlyModePathfinder, null_flymode_pathfinder, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Route around walls when the marker cannot be reached in a straight line")
MACRO_CONFIG_INT(NullFlyModePathNodes, null_flymode_path_nodes, 150000, 500, 2000000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Cap on tiles the route search may examine before giving up")
MACRO_CONFIG_INT(NullFlyModePathInterval, null_flymode_path_interval, 25, 1, 200, CFGFLAG_CLIENT | CFGFLAG_SAVE, "How many ticks between route recalculations")
MACRO_CONFIG_INT(NullFlyModePathAvoidFreeze, null_flymode_path_avoid_freeze, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Keep the route out of freeze")
MACRO_CONFIG_INT(NullFlyModePathDraw, null_flymode_path_draw, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Draw the route on screen")
MACRO_CONFIG_INT(NullFlyModeSafetyTicks, null_flymode_safety_ticks, 0, 0, 60, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Ticks to keep simulating past a move, rejecting it if nothing survives (off by default)")

// PathLiner colors
MACRO_CONFIG_COL(NullPathLinerColorNear, null_pathliner_color_near, 8388502, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Path colour close to the tee")
MACRO_CONFIG_COL(NullPathLinerColorFar, null_pathliner_color_far, 13500320, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Path colour at the far end")
MACRO_CONFIG_COL(NullPathLinerColorFreeze, null_pathliner_color_freeze, 9568200, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Path colour while the tee is frozen")
MACRO_CONFIG_COL(NullPathLinerColorDeath, null_pathliner_color_death, 65420, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Colour of the kill marker")


MACRO_CONFIG_INT(NullGodModeVisuals, null_godmode_visuals, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Developer presentation: draw sampled rescue calculations")
MACRO_CONFIG_INT(NullGodModeVisualsSelected, null_godmode_visuals_selected, 0, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Developer presentation: show only the selected rescue path")

MACRO_CONFIG_INT(NullGodModeVisualCount, null_godmode_visual_count, 48, 1, 256, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Developer visuals: total displayed path budget")
MACRO_CONFIG_INT(NullGodModeVisualHistory, null_godmode_visual_history, 4, 1, 8, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Developer visuals: recent rescue snapshots")
MACRO_CONFIG_INT(NullGodModeVisualAnimation, null_godmode_visual_animation, 1, 0, 2, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Developer visuals: 0 instant, 1 progressive, 2 repeating")
MACRO_CONFIG_INT(NullGodModeVisualSpeed, null_godmode_visual_speed, 100, 25, 400, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Developer visuals: playback speed percent")
MACRO_CONFIG_INT(NullGodModeVisualDuration, null_godmode_visual_duration, 2000, 250, 5000, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Developer visuals: snapshot lifetime milliseconds")
MACRO_CONFIG_INT(NullGodModeVisualEnds, null_godmode_visual_ends, 1, 0, 1, CFGFLAG_CLIENT | CFGFLAG_SAVE, "Developer visuals: show actual freeze/death endpoints")
