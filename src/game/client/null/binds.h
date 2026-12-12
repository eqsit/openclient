#ifndef GAME_CLIENT_NULL_BINDS_H
#define GAME_CLIENT_NULL_BINDS_H

#include <game/client/component.h>
#include <game/client/components/binds.h>

/**
 * Key binds for the null features - a curated, tier-gated version of the game's own
 * key-assign page.
 *
 * Each toggleable feature can be given a key that flips it on and off; Fly Mode also
 * gets a HOLD key that flies only while it is pressed. This is kept apart from the
 * engine's own bind system on purpose: it is a short, fixed list the settings page
 * and this input handler share, so a feature the account's tier does not include can
 * simply not be bound, and there is no reverse-lookup over every key in the game.
 *
 * The list is the single source of truth (Table below): adding a bindable feature is
 * one row here plus one config var in null_variables.h.
 */
class CNullBinds : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }
	bool OnInput(const IInput::CEvent &Event) override;

	/**
	 * What a bound key does.
	 *
	 * The first three consume the key - it is dedicated to the feature. The overlay
	 * kinds do NOT: they read the key's state and let the press fall through to the
	 * game's own bind system, so a key can carry a feature AND keep its normal job
	 * (mouse1 still fires, space still jumps). That is the "laid over the top, not in
	 * place of" rule the Auto hammer note asks for, and it holds for every overlay key.
	 */
	enum EKind
	{
		KIND_TOGGLE = 0, // a tap flips m_pToggle (consumed)
		KIND_FLY_HOLD, // Fly mode while held; stop on release (consumed)
		KIND_HAMMER_HOLD, // Auto hammer while held (overlay - key keeps its function)
		KIND_GRENADE_HOLD, // Auto grenade while held (overlay - key keeps its function)
		KIND_AIMHOOK_HOLD, // an aimbot-aimed hook while held (overlay)
		KIND_BALANCE_HOLD, // balance bot while held: a/d line up with the nearest player (overlay)
	};

	/** Which section of the Binds page a row sits under, so the page reads like the
	 * game's own Controls tab - grouped, not one long undivided list. */
	enum ECategory
	{
		CAT_SURVIVAL = 0,
		CAT_COMBAT,
		CAT_AIMBOT,
		CAT_FLY,
		CAT_MISC,
		NUM_CATEGORIES,
	};

	struct SBindable
	{
		const char *m_pName; // shown on the binds page
		int *m_pToggle; // the on/off config a tap flips (null for a hold-only row)
		int *m_pKey; // config holding the assigned key id (0 = unbound)
		int m_Feature; // CNullAuth::FEATURE_* that unlocks it, or 0 for everyone
		int m_Kind; // one of EKind
		int m_Category; // one of ECategory
		int *m_pNrxOverride = nullptr;

		CBindSlot NrxSlot() const;
		void SetNrxSlot(CBindSlot Slot) const;
	};

	/** The shared table and its length. */
	static const SBindable *Table(int &Count);
	static const SBindable *FindNrxBinding(const int &Key);

	/** Whether the account's tier includes this feature (so it may be bound/fired). */
	bool Entitled(const SBindable &Bind) const;
};

#endif
