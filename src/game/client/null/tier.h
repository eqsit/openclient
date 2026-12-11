#ifndef GAME_CLIENT_NULL_TIER_H
#define GAME_CLIENT_NULL_TIER_H

/**
 * The build tier, decided at COMPILE time.
 *
 * This is the compile-out half of the protection, and it is a different thing from
 * the runtime licence check. The licence server says, per session, which features an
 * account may USE (that drives the menu lock badges). This says which features'
 * gameplay code is even COMPILED IN. A free build is built with NULL_TIER=free, and
 * the code behind Plus/Elite features is `#if`-ed out of it entirely - so there is
 * nothing there to patch, unlock, or reverse, no matter what the runtime bits say.
 *
 * The menus are deliberately NOT gated by this: every build shows every feature, the
 * ones above its tier locked, so a Free user sees exactly what upgrading would give
 * them. Only the gameplay implementation is gated here.
 *
 * NULL_TIER is set by CMake (-DNULL_TIER=free|plus|elite -> 0|1|2). It defaults to
 * elite so an ordinary dev build has the whole thing and nothing is silently missing.
 */

#ifndef NULL_OPEN_SOURCE
#define NULL_OPEN_SOURCE 0
#endif

#define NULL_TIER_FREE 0
#define NULL_TIER_PLUS 1
#define NULL_TIER_ELITE 2

#ifndef NULL_TIER
#define NULL_TIER NULL_TIER_ELITE
#endif

// Gameplay code guards. Wrap a Plus/Elite feature's implementation in these so it is
// absent from lower builds:  #if NULL_HAS_PLUS ... #endif
#define NULL_HAS_PLUS (NULL_TIER >= NULL_TIER_PLUS)
#define NULL_HAS_ELITE (NULL_TIER >= NULL_TIER_ELITE)

// CMake's NULL_EDITION=free excludes the four paid 4.0 hook actions.
#ifndef NULL_BUILD_V4_HOOK_ACTIONS
#define NULL_BUILD_V4_HOOK_ACTIONS 1
#endif

/**
 * Per-feature compile-in switches - the ONE place that decides, per feature, which of the
 * three binaries ships its gameplay code.
 *
 * This is the single-project answer to "three separate exes without three separate
 * projects": add a feature, add one line here, wrap its implementation in the matching
 *   #if NULL_BUILD_<FEATURE> ... #endif
 * and it is compiled into exactly the tiers listed - absent (not just disabled) from the
 * rest, so a lower binary has nothing to reverse-engineer back to life. The feature's MENU
 * card is deliberately NOT wrapped, so every build still shows it, locked, as an upsell.
 *
 * Free-tier features (Never Die base, hammer range, base aimbot, vision, answering, misc
 * base, diagnostics) are always compiled and need no switch. Only the paid additions do.
 * The mapping mirrors the server's features.ts, the source of truth for who-gets-what.
 */
// The promo whispers. Compiled into EVERY tier now, but the behaviour differs by tier and is
// decided at runtime (see CNullAds::AdsEnabled): in a Free build they are mandatory and always
// on; in Plus/Elite they ship OFF and the owner may switch them on by hand if they want to
// help spread the client. So the code is present everywhere; only the default and the lock change.
#define NULL_BUILD_ADS            (!NULL_OPEN_SOURCE) // ad whispers (commercial builds only; omitted in open-source)
// Plus adds these over Free:
#define NULL_BUILD_NEVERDIE_TUNE  NULL_HAS_PLUS  // Never Die customisation
#define NULL_BUILD_DODGING        NULL_HAS_PLUS  // dodging shots
#define NULL_BUILD_EDGE           NULL_HAS_PLUS  // stepping off the edge
#define NULL_BUILD_HOLDING        NULL_HAS_PLUS  // holding your ground
#define NULL_BUILD_VERSIONSPOOF   NULL_HAS_PLUS  // version spoof
#define NULL_BUILD_FLY            NULL_HAS_PLUS  // fly mode
#define NULL_BUILD_AIM_WEAPONS    NULL_HAS_PLUS  // aimbot: laser / grenade / shotgun
#define NULL_BUILD_HAMMER_HOLDER  NULL_HAS_PLUS  // hammer range: "only who holds you"
#define NULL_BUILD_MENUPLAY       NULL_HAS_PLUS  // misc: keep playing while the menu is open
// Elite adds these over Plus (the crown jewels):
#define NULL_BUILD_SERIAL         NULL_HAS_ELITE // serial killer
#define NULL_BUILD_HOOKCOUNTER    NULL_HAS_ELITE // hook counter-positioning (its own feature)
#define NULL_BUILD_NEVERDIE_SPEND NULL_HAS_ELITE // Never Die "what it will spend"
#define NULL_BUILD_AUTOWEAPON     NULL_HAS_PLUS // never die: switching to a better weapon to survive
#define NULL_BUILD_LASER_RESCUE   NULL_HAS_ELITE // never die: last-resort laser bounced back to unfreeze self
#define NULL_BUILD_DUMMY          NULL_HAS_ELITE // running the survival stack on the dummy
#define NULL_BUILD_WALLBOUNCE     NULL_HAS_ELITE // aimbot: bouncing a shot off a wall
#define NULL_BUILD_AIM_KNOCK      NULL_HAS_ELITE // aimbot: hit for maximum knockback
#define NULL_BUILD_AUTOGRENADE    NULL_HAS_ELITE // combat: auto grenade - blast back whoever hooks you
#define NULL_BUILD_TAS            NULL_HAS_ELITE // the whole TAS recorder / editor / playback
// Anti-analysis. Elite only, and Windows only inside (a no-op elsewhere). Folds debugger
// tells into the licence seal so the check quietly fails under a debugger with no branch to
// cut - the deliberate "may trip antivirus, Elite only, users are told" tradeoff.
#define NULL_BUILD_GUARD          (NULL_HAS_ELITE && !NULL_OPEN_SOURCE)

/**
 * Two heavier guard tells, folded into null_guard::Taint() when on. Both are OFF by default and
 * gated on their own switch because each can false-positive on a legitimate machine, and Taint()
 * now feeds the delayed-drift poison (auth GateWord's seal term), so a false tell would silently
 * degrade a PAYING user - the one outcome worse than a crack. They ship implemented but dark, to
 * be turned on ONLY after the on-Windows validation ANTI_TAMPER.md describes for each.
 *
 *  - NULL_GUARD_SELFCHECK (Layer 2): hash the module's own .text at runtime and compare to a
 *    value stamped in by scripts/null_stamp.py after linking, so a login-bypass / "adc->adj" byte
 *    patch breaks the seal with no branch to cut. Needs the stamper in the build AND relocation
 *    handling verified on the real toolchain, or every legit Elite user trips it. Inert (returns
 *    0) until stamped, so a build without the stamp step is safe even with the flag on.
 *  - NULL_GUARD_TIMING (Layer 5): an rdtsc min-of-N timing tell that only trips under
 *    single-stepping. Needs a threshold validated across real hardware/VMs so scheduling jitter
 *    never trips it.
 */
#ifndef NULL_GUARD_SELFCHECK
#define NULL_GUARD_SELFCHECK 1
#endif
#ifndef NULL_GUARD_TIMING
#define NULL_GUARD_TIMING 0
#endif

#endif // GAME_CLIENT_NULL_TIER_H
