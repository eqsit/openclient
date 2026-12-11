#include "profiles.h"

#include <base/io.h>
#include <base/log.h>
#include <base/str.h>

#include <engine/client.h>
#include <engine/config.h>
#include <engine/console.h>
#include <engine/shared/config.h>
#include <engine/shared/linereader.h>
#include <engine/storage.h>

#include <game/client/gameclient.h>

#include <algorithm>

// Under the save directory, beside settings_ddnet.cfg, so a profile outlives an update
// for the same reason the live config does: it is a user file, not a program file.
static const char *const PROFILE_DIR = "null_profiles";

void CNullProfiles::OnConsoleInit()
{
	Console()->Register("null_profile_save", "s[name]", CFGFLAG_CLIENT, ConSave, this, "Save every Null setting as a named profile");
	Console()->Register("null_profile_load", "s[name]", CFGFLAG_CLIENT, ConLoad, this, "Apply a named Null settings profile");
	Console()->Register("null_profile_delete", "s[name]", CFGFLAG_CLIENT, ConDelete, this, "Delete a named Null settings profile");
	Console()->Register("null_profile_folder", "", CFGFLAG_CLIENT, ConFolder, this, "Open the folder that holds the Null settings profiles");
	Console()->Register("null_profile_list", "", CFGFLAG_CLIENT, ConList, this, "List the saved Null settings profiles");
}

void CNullProfiles::SafeName(const char *pIn, char *pOut, size_t Size)
{
	size_t Out = 0;
	for(const char *pCur = pIn; *pCur != '\0' && Out + 1 < Size; ++pCur)
	{
		const char c = *pCur;
		const bool Keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
				  (c >= '0' && c <= '9') || c == '_' || c == '-' || c == ' ';
		if(!Keep)
			continue;
		if(c == ' ' && Out == 0) // no leading space, so a stem is never just blanks
			continue;
		pOut[Out++] = c;
	}
	pOut[Out] = '\0';
	while(Out > 0 && pOut[Out - 1] == ' ') // and no trailing ones
		pOut[--Out] = '\0';
}

bool CNullProfiles::AllowedVar(const char *pScriptName)
{
	// A null_ option, but never null_auth*: a shared profile that could repoint the
	// login endpoint is a shared profile that could hand a login to somebody else's
	// server. Commands with the same prefix are not configuration variables.
	if(!pScriptName || str_startswith(pScriptName, "null_auth") != nullptr)
		return false;
	// Accept actual configuration variables, never arbitrary null_ commands.
	// Keep the whitelist generated from the same definitions as the client.
	static const char *const s_apVariables[] = {
#define MACRO_CONFIG_INT(Name, ScriptName, ...) #ScriptName,
#define MACRO_CONFIG_COL(Name, ScriptName, ...) #ScriptName,
#define MACRO_CONFIG_STR(Name, ScriptName, ...) #ScriptName,
#include "null_variables.h"
#undef MACRO_CONFIG_INT
#undef MACRO_CONFIG_COL
#undef MACRO_CONFIG_STR
	};
	return std::any_of(std::begin(s_apVariables), std::end(s_apVariables), [pScriptName](const char *pVariable) {
		return str_comp(pScriptName, pVariable) == 0;
	});
}

void CNullProfiles::WriteVar(const SConfigVariable *pVariable, void *pUser)
{
	if(!AllowedVar(pVariable->m_pScriptName))
		return;
	const IOHANDLE File = (IOHANDLE)pUser;
	char aLine[2048];
	pVariable->Serialize(aLine, sizeof(aLine));
	io_write(File, aLine, str_length(aLine));
	io_write_newline(File);
}

bool CNullProfiles::Save(const char *pName)
{
	// Profiles are a paid feature. The menu card is locked without it; this is the
	// runtime half, so the console commands cannot save, load or delete either.
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_PROFILES))
		return false;
	char aStem[64];
	SafeName(pName, aStem, sizeof(aStem));
	if(aStem[0] == '\0')
		return false;

	Storage()->CreateFolder(PROFILE_DIR, IStorage::TYPE_SAVE);

	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "%s/%s.cfg", PROFILE_DIR, aStem);
	char aTemporary[sizeof(aPath) + 4];
	str_format(aTemporary, sizeof(aTemporary), "%s.tmp", aPath);
	const IOHANDLE File = Storage()->OpenFile(aTemporary, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return false;

	static const char *const pHeader =
		"# Null settings profile.\n"
		"# Loading applies only null_ options; every other line is ignored, so a\n"
		"# shared profile cannot run commands or change your login server.\n";
	io_write(File, pHeader, str_length(pHeader));
	ConfigManager()->PossibleConfigVariables("null_", CFGFLAG_CLIENT, WriteVar, (void *)File);
	const bool Written = io_error(File) == 0;
	const bool Closed = io_close(File) == 0;
	if(Written && Closed && Storage()->RenameFile(aTemporary, aPath, IStorage::TYPE_SAVE))
		return true;
	Storage()->RemoveFile(aTemporary, IStorage::TYPE_SAVE);
	return false;
}

bool CNullProfiles::Load(const char *pName)
{
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_PROFILES))
		return false;
	char aStem[64];
	SafeName(pName, aStem, sizeof(aStem));
	if(aStem[0] == '\0')
		return false;

	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "%s/%s.cfg", PROFILE_DIR, aStem);
	const IOHANDLE File = Storage()->OpenFile(aPath, IOFLAG_READ, IStorage::TYPE_ALL);
	if(!File)
		return false;

	CLineReader Reader;
	if(!Reader.OpenFile(File)) // reads the file whole and closes the handle itself
		return false;

	const char *pLine;
	while((pLine = Reader.Get()) != nullptr)
	{
		char aName[128];
		str_next_token(pLine, " \t", aName, sizeof(aName));
		if(!AllowedVar(aName))
			continue;
		// Semicolons OFF, so the value is the rest of the line and cannot end the
		// command early to start a second one. Together with the whitelist above,
		// applying an untrusted profile can do nothing but set a Null option.
		Console()->ExecuteLine(pLine, IConsole::CLIENT_ID_UNSPECIFIED, false);
	}
	return true;
}

bool CNullProfiles::Delete(const char *pName)
{
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_PROFILES))
		return false;
	char aStem[64];
	SafeName(pName, aStem, sizeof(aStem));
	if(aStem[0] == '\0')
		return false;

	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "%s/%s.cfg", PROFILE_DIR, aStem);
	return Storage()->RemoveFile(aPath, IStorage::TYPE_SAVE);
}

void CNullProfiles::OpenFolder()
{
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_PROFILES))
		return;
	Storage()->CreateFolder(PROFILE_DIR, IStorage::TYPE_SAVE);
	char aPath[IO_MAX_PATH_LENGTH];
	Storage()->GetCompletePath(IStorage::TYPE_SAVE, PROFILE_DIR, aPath, sizeof(aPath));
	Client()->ViewFile(aPath);
}

int CNullProfiles::ListCallback(const char *pName, int IsDir, int DirType, void *pUser)
{
	if(IsDir)
		return 0;
	const char *pExt = str_endswith(pName, ".cfg");
	if(pExt == nullptr)
		return 0;
	auto *pvNames = static_cast<std::vector<std::string> *>(pUser);
	pvNames->emplace_back(pName, pExt - pName); // the stem, without .cfg
	return 0;
}

void CNullProfiles::List(std::vector<std::string> *pvNames) const
{
	pvNames->clear();
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_PROFILES))
		return;
	Storage()->ListDirectory(IStorage::TYPE_SAVE, PROFILE_DIR, ListCallback, pvNames);
	std::sort(pvNames->begin(), pvNames->end());
}

void CNullProfiles::ConSave(IConsole::IResult *pResult, void *pUserData)
{
	CNullProfiles *pThis = static_cast<CNullProfiles *>(pUserData);
	const char *pName = pResult->GetString(0);
	if(pThis->Save(pName))
		log_info("null/profiles", "saved profile '%s'", pName);
	else
		log_error("null/profiles", "could not save profile '%s'", pName);
}

void CNullProfiles::ConLoad(IConsole::IResult *pResult, void *pUserData)
{
	CNullProfiles *pThis = static_cast<CNullProfiles *>(pUserData);
	const char *pName = pResult->GetString(0);
	if(pThis->Load(pName))
		log_info("null/profiles", "loaded profile '%s'", pName);
	else
		log_error("null/profiles", "no profile '%s'", pName);
}

void CNullProfiles::ConDelete(IConsole::IResult *pResult, void *pUserData)
{
	CNullProfiles *pThis = static_cast<CNullProfiles *>(pUserData);
	const char *pName = pResult->GetString(0);
	if(pThis->Delete(pName))
		log_info("null/profiles", "deleted profile '%s'", pName);
	else
		log_error("null/profiles", "no profile '%s'", pName);
}

void CNullProfiles::ConFolder(IConsole::IResult *pResult, void *pUserData)
{
	static_cast<CNullProfiles *>(pUserData)->OpenFolder();
}

void CNullProfiles::ConList(IConsole::IResult *pResult, void *pUserData)
{
	std::vector<std::string> vNames;
	static_cast<CNullProfiles *>(pUserData)->List(&vNames);
	if(vNames.empty())
	{
		log_info("null/profiles", "no profiles saved");
		return;
	}
	for(const std::string &Name : vNames)
		log_info("null/profiles", "%s", Name.c_str());
}
