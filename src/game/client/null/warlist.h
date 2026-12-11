#ifndef GAME_CLIENT_NULL_WARLIST_H
#define GAME_CLIENT_NULL_WARLIST_H

#include <base/color.h>

#include <game/client/component.h>

#include <string>
#include <vector>

/**
 * Warlist: your own colour-coded book of who you are fighting.
 *
 * People want to keep track of the players they are at war with, the ones they are
 * friendly with, a rival, a whole clan - so the warlist is not one list but as many
 * named categories as they like, each with its own colour. A player's name, wherever
 * it is drawn (the scoreboard and the nameplate), is painted in the colour of the
 * category they are in, so a glance at the board says who is who.
 *
 * Two categories are permanent and always exist: "war" and "attack". They are the ones
 * the chat shortcuts talk to. Typing `!war <name>` adds that player to war and `!unwar
 * <name>` takes them out; `!attack <name>` / `!unattack <name>` do the same for the
 * attack list. Neither line is ever sent to the server - they are caught on the way out
 * (see CChat::SendChat) and turned into a local action with a local reply. That is the
 * fast path in the middle of a fight; the menu page is the considered one, where
 * categories are made, coloured, renamed and their members moved around by hand.
 *
 * The two permanent lists also feed the serial killer: it can be told to hunt whoever is
 * on the war list, or whoever is on the attack list, so a name added here with one chat
 * word becomes a target with no further ceremony.
 *
 * The book is kept by NAME, not by client id, because an id is only good for one
 * connection: the person you warred yesterday reconnects as a different number today,
 * but their name is the same, and the name is what the scoreboard shows. It is stored in
 * the save directory (null_warlist.cfg), next to the config rather than the exe, so it
 * survives an update, and it is written every time it changes so a crash never loses it.
 */
class CNullWarlist : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }
	void OnInit() override;
	void OnConsoleInit() override;
	void SetFilename(const char *pFilename) { m_pFilename = pFilename; }

	// A sane ceiling so a hand-edited file or a stuck key cannot grow the book without
	// bound. Far more than anybody categorises by hand.
	static constexpr int MAX_CATEGORIES = 24;
	static constexpr int MAX_NAME_LEN = 32; // a category name; player names are shorter still

	struct SCategory
	{
		std::string m_Name;
		ColorRGBA m_Color = ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f);
		bool m_Builtin = false; // true for the one permanent "war" category
		std::vector<std::string> m_vMembers; // player names, exact
	};

	// ---- read, for the menu and the renderers ----
	const std::vector<SCategory> &Categories() const { return m_vCategories; }
	int NumCategories() const { return (int)m_vCategories.size(); }
	const SCategory *Category(int Index) const;
	/** The permanent "war" category's index. Always valid once OnInit has run. */
	int WarIndex() const;
	/** The permanent "attack" category's index. Always valid once OnInit has run. */
	int AttackIndex() const;

	// ---- mutate; each one saves the book straight away ----
	/** Makes a new category. Returns its index, or -1 when the name is empty, a
	 * duplicate, or the book is full. */
	int CreateCategory(const char *pName);
	/** Removes a category and everyone in it. Refused for the permanent "war" one. */
	bool DeleteCategory(int Index);
	bool RenameCategory(int Index, const char *pName);
	bool SetColor(int Index, ColorRGBA Color);
	/** Adds a player name to a category, de-duplicated. False if it was already there. */
	bool AddMember(int Index, const char *pName);
	bool RemoveMember(int Index, const char *pName);
	bool IsMember(int Index, const char *pName) const;

	// ---- chat ----
	/**
	 * Handles `!war <name>` / `!unwar <name>`. Returns true when the line WAS one of
	 * those, which is the caller's signal to swallow it and not send it to the server.
	 */
	bool OnChatCommand(const char *pLine);

	// ---- rendering ----
	/**
	 * The colour a player's name should be drawn in. Returns false, leaving pOut
	 * untouched, when the name is in no category. When a name is in more than one, the
	 * first category in the book wins - and "war" is always first, so a warred player
	 * reads as warred whatever else they are also filed under.
	 */
	bool ColorForName(const char *pName, ColorRGBA *pOut) const;

	void Save() const;
	void Load();

private:
	std::vector<SCategory> m_vCategories;

	int FindCategory(const char *pName) const; // by name, case-insensitive; -1 if none
	void EnsureBuiltins(); // guarantees the permanent "war" and "attack" categories, in order
	// Guarantees one permanent category with this name, moved to Pos and kept there.
	void EnsureBuiltin(const char *pName, ColorRGBA DefColor, int Pos);
	void FilePath(char *pBuf, int Size) const;
	const char *m_pFilename = "null_warlist.cfg";
	void Feedback(const char *pMsg) const; // a local, client-only chat line
};

#endif // GAME_CLIENT_NULL_WARLIST_H
