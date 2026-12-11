#ifndef GAME_CLIENT_NULL_PROFILES_H
#define GAME_CLIENT_NULL_PROFILES_H

#include <engine/console.h>

#include <game/client/component.h>

#include <string>
#include <vector>

/**
 * Named snapshots of every null_ setting, and the safe way to move one between people.
 *
 * The settings themselves already survive an update: every null_ variable is
 * CFGFLAG_SAVE, so it lives in settings_ddnet.cfg in the user's save directory - next
 * to the config, not next to the exe - and a new build reads the old file. This adds
 * the other two things the config file cannot: more than one of them at a time, and a
 * file you can hand to somebody else.
 *
 * Two properties are load-bearing and both fall out of the format rather than being
 * bolted on:
 *
 * - It is tier-safe by construction. A profile is a list of null_ config values, and
 *   every null_ variable is compiled into every tier - only the feature BEHIND it is
 *   compiled out. So an Elite profile that sets null_wallbounce loads cleanly on Free:
 *   the value is stored, the stubbed feature ignores it, nothing errors, and nothing
 *   the recipient already had is disturbed beyond the null_ options the profile names.
 *
 * - It is safe to load a profile a stranger made. The file is NOT exec'd - exec runs
 *   arbitrary console lines, and a shared file is untrusted input. Instead every line
 *   is read, its first token checked against actual configuration definitions (auth excluded, so a
 *   profile cannot repoint the login server), and only then applied - with semicolon
 *   interpretation off, so a value cannot smuggle a second command after it. The worst
 *   a hand-crafted profile can do is set a Null option to a value it was already
 *   allowed to hold.
 */
class CNullProfiles : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }
	void OnConsoleInit() override;

	/** Writes every shareable null_ setting to a named profile. False on a bad name. */
	bool Save(const char *pName);

	/** Applies a named profile, one whitelisted line at a time. False if it is not there. */
	bool Load(const char *pName);

	/** Removes a named profile. False if it was not there to remove. */
	bool Delete(const char *pName);

	/** Opens the profile folder in the system file manager, for hand-sharing the files. */
	void OpenFolder();

	/** Fills pvNames with the profiles on disk, without the .cfg, for the menu to list. */
	void List(std::vector<std::string> *pvNames) const;

private:
	friend struct CNullProfilesTestAccess;
	static void ConSave(IConsole::IResult *pResult, void *pUserData);
	static void ConLoad(IConsole::IResult *pResult, void *pUserData);
	static void ConDelete(IConsole::IResult *pResult, void *pUserData);
	static void ConFolder(IConsole::IResult *pResult, void *pUserData);
	static void ConList(IConsole::IResult *pResult, void *pUserData);

	/**
	 * Turns whatever the user typed into a filename stem that cannot escape the folder.
	 *
	 * Keeps letters, digits, space, underscore and hyphen and drops everything else, so
	 * there is no slash, no dot-dot and no drive letter left to walk out on. Empty out
	 * means "nothing usable was typed", which every caller treats as a refusal.
	 */
	static void SafeName(const char *pIn, char *pOut, size_t Size);

	/** Whether a config variable belongs in a profile: a null_ one that is not auth. */
	static bool AllowedVar(const char *pScriptName);

	static void WriteVar(const struct SConfigVariable *pVariable, void *pUser);
	static int ListCallback(const char *pName, int IsDir, int DirType, void *pUser);
};

#endif
