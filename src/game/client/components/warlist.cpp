// Adapted for OpenClient from TaterClient-ddnet 087d4ae5, components/tclient/warlist. See license.txt.
#include "warlist.h"

#include <engine/graphics.h>
#include <engine/shared/config.h>

#include <base/io.h>
#include <engine/shared/linereader.h>
#include <engine/storage.h>
#include <algorithm>
#include <iomanip>
#include <sstream>
#include <string>
#include <game/client/gameclient.h>
#include <game/localization.h>

void CWarList::OnNewSnapshot()
{
	UpdateWarPlayers();
}

void CWarList::OnConsoleInit()
{
	IConfigManager *pConfigManager = Kernel()->RequestInterface<IConfigManager>();
	if(pConfigManager)
		pConfigManager->RegisterCallback(ConfigSaveCallback, this);

	Console()->Register("update_war_group", "i[group_index] s[name] i[color]", CFGFLAG_CLIENT, ConUpsertWarType, this, "Update or add a specific war group");
	Console()->Register("add_war_entry", "s[group] s[name] s[clan] r[reason]", CFGFLAG_CLIENT, ConAddWarEntry, this, "Adds a specific war entry");

	Console()->Register("war_name", "s[group] s[name] ?r[reason]", CFGFLAG_CLIENT, ConName, this, "Add a name war entry");
	Console()->Register("war_clan", "s[group] s[clan] ?r[reason]", CFGFLAG_CLIENT, ConClan, this, "Add a clan war entry");
	Console()->Register("remove_war_name", "s[group] s[name]", CFGFLAG_CLIENT, ConRemoveName, this, "Remove a name war entry");
	Console()->Register("remove_war_clan", "s[group] s[clan]", CFGFLAG_CLIENT, ConRemoveClan, this, "Remove a clan war entry");

	// In-game commands
	Console()->Register("war_name_index", "i[group_index] s[name] ?r[reason]", CFGFLAG_CLIENT, ConNameIndex, this, "Add a player to a war group");
	Console()->Register("war_clan_index", "i[group_index] s[name] ?r[reason]", CFGFLAG_CLIENT, ConClanIndex, this, "Add a player clan to a war group");
	Console()->Register("remove_war_name_index", "i[group_index] s[name]", CFGFLAG_CLIENT, ConRemoveNameIndex, this, "Remove a name from a war group");
	Console()->Register("remove_war_clan_index", "i[group_index] s[name]", CFGFLAG_CLIENT, ConRemoveClanIndex, this, "Remove a clan war entry");
}

// In-game war Commands
void CWarList::ConNameIndex(IConsole::IResult *pResult, void *pUserData)
{
	int Index = pResult->GetInteger(0);
	const char *pName = pResult->GetString(1);
	const char *pReason = pResult->GetString(2);
	CWarList *pThis = static_cast<CWarList *>(pUserData);
	pThis->AddWarEntryInGame(Index, pName, pReason, false);
}
void CWarList::ConClanIndex(IConsole::IResult *pResult, void *pUserData)
{
	int Index = pResult->GetInteger(0);
	const char *pName = pResult->GetString(1);
	const char *pReason = pResult->GetString(2);
	CWarList *pThis = static_cast<CWarList *>(pUserData);
	pThis->AddWarEntryInGame(Index, pName, pReason, true);
}
void CWarList::ConRemoveNameIndex(IConsole::IResult *pResult, void *pUserData)
{
	int Index = pResult->GetInteger(0);
	const char *pName = pResult->GetString(1);
	CWarList *pThis = static_cast<CWarList *>(pUserData);
	pThis->RemoveWarEntryInGame(Index, pName, false);
}
void CWarList::ConRemoveClanIndex(IConsole::IResult *pResult, void *pUserData)
{
	int Index = pResult->GetInteger(0);
	const char *pName = pResult->GetString(1);
	CWarList *pThis = static_cast<CWarList *>(pUserData);
	pThis->RemoveWarEntryInGame(Index, pName, true);
}

// Generic Commands
void CWarList::ConName(IConsole::IResult *pResult, void *pUserData)
{
	const char *pType = pResult->GetString(0);
	const char *pName = pResult->GetString(1);
	const char *pReason = pResult->GetString(2);
	CWarList *pThis = static_cast<CWarList *>(pUserData);
	pThis->AddWarEntry(pName, "", pReason, pType);
}
void CWarList::ConClan(IConsole::IResult *pResult, void *pUserData)
{
	const char *pType = pResult->GetString(0);
	const char *pClan = pResult->GetString(1);
	const char *pReason = pResult->GetString(2);
	CWarList *pThis = static_cast<CWarList *>(pUserData);
	pThis->AddWarEntry("", pClan, pReason, pType);
}
void CWarList::ConRemoveName(IConsole::IResult *pResult, void *pUserData)
{
	const char *pType = pResult->GetString(0);
	const char *pName = pResult->GetString(1);
	CWarList *pThis = static_cast<CWarList *>(pUserData);
	pThis->RemoveWarEntry(pName, "", pType);
}
void CWarList::ConRemoveClan(IConsole::IResult *pResult, void *pUserData)
{
	const char *pType = pResult->GetString(0);
	const char *pClan = pResult->GetString(1);
	CWarList *pThis = static_cast<CWarList *>(pUserData);
	pThis->RemoveWarEntry("", pClan, pType);
}

// Backend Commands for config file
void CWarList::ConAddWarEntry(IConsole::IResult *pResult, void *pUserData)
{
	const char *pType = pResult->GetString(0);
	const char *pName = pResult->GetString(1);
	const char *pClan = pResult->GetString(2);
	const char *pReason = pResult->GetString(3);
	CWarList *pThis = static_cast<CWarList *>(pUserData);
	pThis->AddWarEntry(pName, pClan, pReason, pType);
}
void CWarList::ConUpsertWarType(IConsole::IResult *pResult, void *pUserData)
{
	int Index = pResult->GetInteger(0);
	const char *pType = pResult->GetString(1);
	unsigned int ColorInt = pResult->GetInteger(2);
	ColorRGBA Color = color_cast<ColorRGBA>(ColorHSLA(ColorInt));
	CWarList *pThis = static_cast<CWarList *>(pUserData);
	pThis->UpsertWarType(Index, pType, Color);
}

void CWarList::AddWarEntryInGame(int WarType, const char *pName, const char *pReason, bool IsClan)
{
	if(str_comp(pName, "") == 0)
		return;
	if(WarType < 0 || WarType >= (int)m_WarTypes.size())
		return;

	CWarType *pWarType = m_WarTypes[WarType];
	CWarEntry Entry(pWarType);
	str_copy(Entry.m_aReason, pReason);

	if(IsClan)
	{
		for(auto &Client : GameClient()->m_aClients)
		{
			if(!Client.m_Active)
				continue;
			// Found user
			if(str_comp(Client.m_aName, pName) == 0)
			{
				if(str_comp(Client.m_aClan, "") != 0)
					str_copy(Entry.m_aClan, Client.m_aClan);
				else
				{
					char aBuf[128];
					str_format(aBuf, sizeof(aBuf), "No clan found for user \"%s\"", pName);
					GameClient()->Echo(aBuf);
					break;
				}
			}
		}
	}
	else
	{
		str_copy(Entry.m_aName, pName);
	}
	AddWarEntry(Entry.m_aName, Entry.m_aClan, Entry.m_aReason, Entry.m_pWarType->m_aWarName);
}

void CWarList::RemoveWarEntryInGame(int WarType, const char *pName, bool IsClan)
{
	if(str_comp(pName, "") == 0)
		return;
	if(WarType < 0 || WarType >= (int)m_WarTypes.size())
		return;

	CWarType *pWarType = m_WarTypes[WarType];
	CWarEntry Entry(pWarType);

	if(IsClan)
	{
		for(auto &Client : GameClient()->m_aClients)
		{
			if(!Client.m_Active)
				continue;
			// Found user
			if(str_comp(Client.m_aName, pName) == 0)
			{
				if(str_comp(Client.m_aClan, "") != 0)
				{
					str_copy(Entry.m_aClan, Client.m_aClan);
					break;
				}
				else
				{
					char aBuf[128];
					str_format(aBuf, sizeof(aBuf), "No clan found for user \"%s\"", pName);
					GameClient()->Echo(aBuf);
					break;
				}
			}
		}
	}
	else
	{
		str_copy(Entry.m_aName, pName);
	}
	RemoveWarEntry(Entry.m_aName, Entry.m_aClan, Entry.m_pWarType->m_aWarName);
}

void CWarList::UpdateWarEntry(int Index, const char *pName, const char *pClan, const char *pReason, CWarType *pType)
{
	if(Index >= 0 && Index < static_cast<int>(m_vWarEntries.size()))
	{
		str_copy(m_vWarEntries[Index].m_aName, pName);
		str_copy(m_vWarEntries[Index].m_aClan, pClan);
		str_copy(m_vWarEntries[Index].m_aReason, pReason);
		m_vWarEntries[Index].m_pWarType = pType;
	}
}

void CWarList::UpsertWarType(int Index, const char *pType, ColorRGBA Color)
{
	if(!*pType || str_comp(pType, "none") == 0 || str_length(pType) >= MAX_WARLIST_TYPE_LENGTH)
		return;

	if(Index <= 0)
		return;
	const auto *pExisting = FindWarType(pType);
	if(pExisting != m_pWarTypeNone && (Index >= (int)m_WarTypes.size() || m_WarTypes[Index] != pExisting))
		return;
	if(Index < static_cast<int>(m_WarTypes.size()))
	{
		str_copy(m_WarTypes[Index]->m_aWarName, pType);
		m_WarTypes[Index]->m_Color = Color;
	}
	else
	{
		AddWarType(pType, Color);
	}
}

void CWarList::AddWarEntry(const char *pName, const char *pClan, const char *pReason, const char *pType)
{
	if(str_comp(pName, "") == 0 && str_comp(pClan, "") == 0)
		return;

	CWarType *WarType = FindWarType(pType);
	if(WarType == m_pWarTypeNone)
	{
		AddWarType(pType, ColorRGBA(0.0f, 0.0f, 0.0f, 1.0f));
		WarType = FindWarType(pType);
	}

	CWarEntry Entry(WarType);
	str_copy(Entry.m_aReason, pReason);

	if(str_comp(pClan, "") != 0)
		str_copy(Entry.m_aClan, pClan);
	else if(str_comp(pName, "") != 0)
		str_copy(Entry.m_aName, pName);

	if(m_Loaded && !g_Config.m_TcWarListAllowDuplicates)
		RemoveWarEntryDuplicates(pName, pClan);
	m_vWarEntries.push_back(Entry);
}

void CWarList::RemoveWarEntryDuplicates(const char *pName, const char *pClan)
{
	if(str_comp(pName, "") == 0 && str_comp(pClan, "") == 0)
		return;

	for(auto It = m_vWarEntries.begin(); It != m_vWarEntries.end();)
	{
		bool IsDuplicate =
			(str_comp(It->m_aName, pName) == 0) &&
			(str_comp(It->m_aClan, pClan) == 0);

		if(IsDuplicate)
			It = m_vWarEntries.erase(It);
		else
			++It;
	}
}

void CWarList::AddWarType(const char *pType, ColorRGBA Color)
{
	if(!*pType || str_comp(pType, "none") == 0 || str_length(pType) >= MAX_WARLIST_TYPE_LENGTH)
		return;

	CWarType *Type = FindWarType(pType);
	if(Type == m_pWarTypeNone)
	{
		CWarType *NewType = new CWarType(pType, Color);
		m_WarTypes.push_back(NewType);
	}
	else
	{
		Type->m_Color = Color;
	}
}

void CWarList::RemoveWarEntry(const char *pName, const char *pClan, const char *pType)
{
	CWarType *pWarType = FindWarType(pType);
	CWarEntry Entry(pWarType, pName, pClan, "");
	auto It = std::find(m_vWarEntries.begin(), m_vWarEntries.end(), Entry);
	if(It != m_vWarEntries.end())
		m_vWarEntries.erase(It);
}

void CWarList::RemoveWarEntry(CWarEntry *Entry)
{
	auto It = std::find_if(m_vWarEntries.begin(), m_vWarEntries.end(),
		[Entry](const CWarEntry &WarEntry) { return &WarEntry == Entry; });
	if(It != m_vWarEntries.end())
		m_vWarEntries.erase(It);
}

void CWarList::RemoveWarType(const char *pType)
{
	CWarType Type(pType);

	auto It = std::find_if(m_WarTypes.begin(), m_WarTypes.end(),
		[&Type](CWarType *pWarTypePtr) { return *pWarTypePtr == Type; });
	if(It != m_WarTypes.end())
	{
		// Don't remove default war types
		if(!(*It)->m_Removable)
			return;

		// Find all war entries and set them to None if they are using this type
		for(CWarEntry &Entry : m_vWarEntries)
		{
			if(*Entry.m_pWarType == **It)
			{
				Entry.m_pWarType = m_pWarTypeNone;
			}
		}
		delete *It;
		m_WarTypes.erase(It);
	}
}

CWarType *CWarList::FindWarType(const char *pType)
{
	CWarType Type(pType);
	auto It = std::find_if(m_WarTypes.begin(), m_WarTypes.end(),
		[&Type](CWarType *pWarTypePtr) { return *pWarTypePtr == Type; });
	if(It != m_WarTypes.end())
		return *It;
	else
		return m_pWarTypeNone;
}

CWarEntry *CWarList::FindWarEntry(const char *pName, const char *pClan, const char *pType)
{
	CWarType *pWarType = FindWarType(pType);
	CWarEntry Entry(pWarType, pName, pClan, "");
	auto It = std::find(m_vWarEntries.begin(), m_vWarEntries.end(), Entry);

	if(It != m_vWarEntries.end())
		return &(*It);
	else
		return nullptr;
}

ColorRGBA CWarList::GetPriorityColor(int ClientId)
{
	if(m_WarPlayers[ClientId].m_WarClan && !m_WarPlayers[ClientId].m_WarName)
		return m_WarPlayers[ClientId].m_ClanColor;
	else
		return m_WarPlayers[ClientId].m_NameColor;
}

ColorRGBA CWarList::GetNameplateColor(int ClientId)
{
	return m_WarPlayers[ClientId].m_NameColor;
}

ColorRGBA CWarList::GetClanColor(int ClientId)
{
	return m_WarPlayers[ClientId].m_ClanColor;
}

bool CWarList::GetAnyWar(int ClientId)
{
	if(ClientId < 0 || ClientId >= MAX_CLIENTS)
		return false;
	return m_WarPlayers[ClientId].m_WarClan || m_WarPlayers[ClientId].m_WarName;
}

bool CWarList::GetNameWar(int ClientId)
{
	if(ClientId < 0 || ClientId >= MAX_CLIENTS)
		return false;
	return m_WarPlayers[ClientId].m_WarName;
}
bool CWarList::GetClanWar(int ClientId)
{
	if(ClientId < 0 || ClientId >= MAX_CLIENTS)
		return false;
	return m_WarPlayers[ClientId].m_WarClan;
}

void CWarList::GetReason(char *pReason, int ClientId)
{
	str_copy(pReason, m_WarPlayers[ClientId].m_aReason, sizeof(m_WarPlayers[ClientId].m_aReason));
}

CWarDataCache &CWarList::GetWarData(int ClientId)
{
	return m_WarPlayers[ClientId];
}

void CWarList::SortWarEntries()
{
	// TODO
}

void CWarList::UpdateWarPlayers()
{
	for(int i = 0; i < (int)m_WarTypes.size(); ++i)
		m_WarTypes[i]->m_Index = i;

	for(int i = 0; i < MAX_CLIENTS; ++i)
	{
		m_WarPlayers[i].m_WarName = false;
		m_WarPlayers[i].m_WarClan = false;
		memset(m_WarPlayers[i].m_aReason, 0, sizeof(m_WarPlayers[i].m_aReason));
		m_WarPlayers[i].m_NameColor = ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f);
		m_WarPlayers[i].m_ClanColor = ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f);
		m_WarPlayers[i].m_WarGroupMatches.clear();
		m_WarPlayers[i].m_WarGroupMatches.resize(m_WarTypes.size(), false);
		if(!GameClient()->m_aClients[i].m_Active)
			continue;

		for(CWarEntry &Entry : m_vWarEntries)
		{
			if(Entry.m_pWarType == m_pWarTypeNone)
				continue;
			if(str_comp(GameClient()->m_aClients[i].m_aName, Entry.m_aName) == 0 && str_comp(Entry.m_aName, "") != 0)
			{
				str_copy(m_WarPlayers[i].m_aReason, Entry.m_aReason);
				m_WarPlayers[i].m_WarName = true;
				m_WarPlayers[i].m_NameColor = Entry.m_pWarType->m_Color;
				m_WarPlayers[i].m_WarGroupMatches[Entry.m_pWarType->m_Index] = true;
			}
			else if(str_comp(GameClient()->m_aClients[i].m_aClan, Entry.m_aClan) == 0 && str_comp(Entry.m_aClan, "") != 0)
			{
				// Name war reason has priority over clan war reason
				if(!m_WarPlayers[i].m_WarName)
					str_copy(m_WarPlayers[i].m_aReason, Entry.m_aReason);

				m_WarPlayers[i].m_WarClan = true;
				m_WarPlayers[i].m_ClanColor = Entry.m_pWarType->m_Color;
				m_WarPlayers[i].m_WarGroupMatches[Entry.m_pWarType->m_Index] = true;
			}
		}
	}
}

CWarList::~CWarList()
{
	for(CWarType *WarType : m_WarTypes)
		delete WarType;
	m_WarTypes.clear();
}

CWarList::CWarList()
{
	str_copy(m_WarTypes[0]->m_aWarName, "none");
	m_WarTypes[0]->m_Color = ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f);
}


namespace
{
constexpr const char *WAR_FILE = "openclient_warlist.cfg";
}

bool CWarList::Matches(int Group, const char *pName, const char *pClan) const
{
	if(Group < 0 || Group >= (int)m_WarTypes.size())
		return false;
	for(const auto &Entry : m_vWarEntries)
	{
		if(Entry.m_pWarType == m_WarTypes[Group] &&
			((Entry.m_aName[0] && str_comp(pName, Entry.m_aName) == 0) ||
				(Entry.m_aClan[0] && str_comp(pClan, Entry.m_aClan) == 0)))
			return true;
	}
	return false;
}

// Parse only data records, never execute config or chat text as console input.
bool CWarList::LoadFile(const char *pFilename, bool ImportTClient)
{
	CLineReader Reader;
	IOHANDLE File = Storage()->OpenFile(pFilename, IOFLAG_READ, IStorage::TYPE_SAVE);
	if(!File || !Reader.OpenFile(File))
		return false;
	while(const char *pLine = Reader.Get())
	{
		std::istringstream Row(pLine);
		std::string Kind, Group, Name, Clan, Reason;
		if(!(Row >> Kind) || Kind[0] == '#')
			continue;
		if(Kind == "update_war_group")
		{
			int Index;
			unsigned Color;
			if(!(Row >> Index >> std::quoted(Group) >> Color) || Index < 0 || Group.empty() || Group.size() >= MAX_WARLIST_TYPE_LENGTH)
				return false;
			if(Index == NONE)
				continue;
			const auto Rgba = color_cast<ColorRGBA>(ColorHSLA(Color));
			if(ImportTClient && Index >= ATTACK)
				AddWarType(Group.c_str(), Rgba);
			else
				UpsertWarType(Index, Group.c_str(), Rgba);
		}
		else if(Kind == "add_war_entry")
		{
			if(!(Row >> std::quoted(Group) >> std::quoted(Name) >> std::quoted(Clan) >> std::quoted(Reason)))
				return false;
			AddWarEntry(Name.c_str(), Clan.c_str(), Reason.c_str(), Group.c_str());
		}
		else
			return false;
	}
	return true;
}

bool CWarList::ImportLegacy(const char *pFilename)
{
	if(!Storage()->FileExists(pFilename, IStorage::TYPE_SAVE))
		return true;
	CLineReader Reader;
	IOHANDLE File = Storage()->OpenFile(pFilename, IOFLAG_READ, IStorage::TYPE_SAVE);
	if(!File || !Reader.OpenFile(File))
		return false;
	CWarType *pGroup = nullptr;
	ColorRGBA Color(1, 1, 1, 1);
	bool LegacyRgb = false;
	while(const char *pLine = Reader.Get())
	{
		if(str_comp(pLine, "# Null warlist") == 0)
			LegacyRgb = true;
		else if(str_startswith(pLine, "c "))
		{
			unsigned Packed;
			if(!(std::istringstream(pLine + 2) >> Packed))
				return false;
			Color = LegacyRgb ? ColorRGBA(Packed) : color_cast<ColorRGBA>(ColorHSLA(Packed));
			Color.a = 1.0f;
			pGroup = nullptr;
		}
		else if(str_startswith(pLine, "n "))
		{
			const char *pType = pLine + 2;
			if(str_comp_nocase(pType, "war") == 0)
				pGroup = m_WarTypes[ENEMY];
			else if(str_comp_nocase(pType, "attack") == 0)
				pGroup = m_WarTypes[ATTACK];
			else
			{
				if(FindWarType(pType) == m_pWarTypeNone)
					AddWarType(pType, Color);
				pGroup = FindWarType(pType);
			}
		}
		else if(pGroup && str_startswith(pLine, "m ") && pLine[2] && !FindWarEntry(pLine + 2, "", pGroup->m_aWarName))
			AddWarEntry(pLine + 2, "", "", pGroup->m_aWarName);
	}
	return true;
}

void CWarList::OnInit()
{
	if(Storage()->FileExists(WAR_FILE, IStorage::TYPE_SAVE))
		m_Loaded = LoadFile(WAR_FILE, false);
	else
	{
		const char *pTClient = "tclient_warlist.cfg";
		m_Loaded = (!Storage()->FileExists(pTClient, IStorage::TYPE_SAVE) || LoadFile(pTClient, true)) &&
			ImportLegacy("null_warlist.cfg") && ImportLegacy("nlrx_warlist.cfg");
	}
	if(!m_Loaded)
		Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "warlist", "Failed to read war list; automatic saving disabled to protect existing data");
}

void CWarList::ConfigSaveCallback(IConfigManager *, void *pUserData)
{
	static_cast<CWarList *>(pUserData)->Save();
}

void CWarList::Save() const
{
	if(!m_Loaded)
		return;
	std::ostringstream Out;
	for(size_t i = 0; i < m_WarTypes.size(); ++i)
	{
		const auto &Group = *m_WarTypes[i];
		Out << "update_war_group " << i << ' ' << std::quoted(Group.m_aWarName) << ' ' << color_cast<ColorHSLA>(Group.m_Color).Pack(false) << '\n';
	}
	for(const auto &Entry : m_vWarEntries)
		Out << "add_war_entry " << std::quoted(Entry.m_pWarType->m_aWarName) << ' ' << std::quoted(Entry.m_aName) << ' ' << std::quoted(Entry.m_aClan) << ' ' << std::quoted(Entry.m_aReason) << '\n';
	const std::string Data = Out.str();
	const char *pTmp = "openclient_warlist.cfg.tmp";
	IOHANDLE File = Storage()->OpenFile(pTmp, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	const bool Ok = io_write(File, Data.data(), Data.size()) == Data.size() && !io_error(File);
	if(io_close(File) != 0 || !Ok || !Storage()->RenameFile(pTmp, WAR_FILE, IStorage::TYPE_SAVE))
		Storage()->RemoveFile(pTmp, IStorage::TYPE_SAVE);
}

bool CWarList::OnChatCommand(const char *pLine)
{
	if(!pLine || *pLine != '!')
		return false;
	std::istringstream Args(pLine + 1);
	std::string Cmd, Group, Target, Reason;
	Args >> Cmd;
	auto Help = [this]() {
		GameClient()->m_Chat.Echo("!war / !team / !attack <name> [reason], !warclan / !teamclan <clan> [reason]");
		GameClient()->m_Chat.Echo("!name / !clan <group> <target> [reason]. Remove: !delwar, !delteam, !delwarclan, !delteamclan, !delname, !delclan. Use quotes for spaces.");
	};
	if(Cmd == "warhelp")
	{
		Help();
		return true;
	}
	const bool Remove = Cmd.compare(0, 3, "del") == 0 || Cmd == "unwar" || Cmd == "unattack";
	if(Remove)
		Cmd.erase(0, Cmd[0] == 'd' ? 3 : 2);
	const bool Clan = Cmd == "clan" || Cmd == "warclan" || Cmd == "teamclan" || Cmd == "attackclan";
	if(Cmd == "name" || Cmd == "clan")
		Args >> std::quoted(Group);
	else if(Cmd == "war" || Cmd == "warclan")
		Group = m_WarTypes[ENEMY]->m_aWarName;
	else if(Cmd == "team" || Cmd == "teamclan")
		Group = m_WarTypes[TEAM]->m_aWarName;
	else if(Cmd == "attack" || Cmd == "attackclan")
		Group = m_WarTypes[ATTACK]->m_aWarName;
	else
		return false;
	if(!(Args >> std::quoted(Target)) || Target.empty() || Target.size() >= MAX_NAME_LENGTH || Group.empty() || Group.size() >= MAX_WARLIST_TYPE_LENGTH || Group == "none")
	{
		Help();
		return true;
	}
	// TClient preset clan commands take a player name. Generic !clan takes a literal clan.
	if(Clan && Cmd != "clan")
	{
		for(const auto &Client : GameClient()->m_aClients)
		{
			if(Client.m_Active && Target == Client.m_aName)
			{
				Target = Client.m_aClan;
				break;
			}
		}
	}
	if(Clan && (Target.empty() || Target.size() >= MAX_CLAN_LENGTH))
	{
		Help();
		return true;
	}
	std::getline(Args >> std::ws, Reason);
	const char *pName = Clan ? "" : Target.c_str();
	const char *pClan = Clan ? Target.c_str() : "";
	if(Remove)
	{
		if(!FindWarEntry(pName, pClan, Group.c_str()))
		{
			GameClient()->m_Chat.Echo("War List: entry not found");
			return true;
		}
		RemoveWarEntry(pName, pClan, Group.c_str());
	}
	else
		AddWarEntry(pName, pClan, Reason.c_str(), Group.c_str());
	UpdateWarPlayers();
	char aBuf[256];
	str_format(aBuf, sizeof(aBuf), "War List [%s] %s %s", Group.c_str(), Remove ? "-" : "+", Target.c_str());
	GameClient()->m_Chat.Echo(aBuf);
	return true;
}
