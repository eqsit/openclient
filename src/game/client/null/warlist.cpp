#include "warlist.h"

#include <base/color.h>
#include <base/io.h>
#include <base/str.h>

#include <engine/shared/client_profile.h>
#include <engine/shared/linereader.h>
#include <engine/storage.h>

#include <game/client/gameclient.h>
#include <game/localization.h>

#include <cstdio>

// The one file the whole book lives in, in the save directory (TYPE_SAVE), so it sits
// next to the config and survives an update rather than dying with the exe folder.
void CNullWarlist::FilePath(char *pBuf, int Size) const
{
	str_copy(pBuf, m_pFilename, Size);
}

void CNullWarlist::OnInit()
{
	Load();
}

void CNullWarlist::OnConsoleInit()
{
	if(this != &GameClient()->m_NullWarlist)
		return;
	Console()->Register("null_warlist_add", "s[group] r[name]", CFGFLAG_CLIENT, [](IConsole::IResult *pResult, void *pUser) {
		if(!OpenKrx::NullProfileActive() && !OpenKrx::NrxProfileActive())
			return;
		auto &List = static_cast<CNullWarlist *>(pUser)->GameClient()->NullWarlist();
		int Index = List.FindCategory(pResult->GetString(0));
		if(Index < 0)
			Index = List.CreateCategory(pResult->GetString(0));
		List.AddMember(Index, pResult->GetString(1));
	}, this, "Add a player to the active Warlist");
	Console()->Register("null_warlist_remove", "s[group] r[name]", CFGFLAG_CLIENT, [](IConsole::IResult *pResult, void *pUser) {
		if(!OpenKrx::NullProfileActive() && !OpenKrx::NrxProfileActive())
			return;
		auto &List = static_cast<CNullWarlist *>(pUser)->GameClient()->NullWarlist();
		List.RemoveMember(List.FindCategory(pResult->GetString(0)), pResult->GetString(1));
	}, this, "Remove a player from the active Warlist");
}

const CNullWarlist::SCategory *CNullWarlist::Category(int Index) const
{
	if(Index < 0 || Index >= (int)m_vCategories.size())
		return nullptr;
	return &m_vCategories[Index];
}

int CNullWarlist::WarIndex() const
{
	const int i = FindCategory("war");
	return i < 0 ? 0 : i; // EnsureBuiltins guarantees it exists; 0 is the safe fallback
}

int CNullWarlist::AttackIndex() const
{
	const int i = FindCategory("attack");
	return i < 0 ? WarIndex() : i; // fall back to war rather than an invalid index
}

int CNullWarlist::FindCategory(const char *pName) const
{
	for(int i = 0; i < (int)m_vCategories.size(); i++)
		if(str_comp_nocase(m_vCategories[i].m_Name.c_str(), pName) == 0)
			return i;
	return -1;
}

int CNullWarlist::CreateCategory(const char *pName)
{
	if(pName == nullptr)
		return -1;
	// Trim to something a name can be: non-empty, not a duplicate, book not full.
	char aName[MAX_NAME_LEN];
	str_copy(aName, pName, sizeof(aName));
	str_clean_whitespaces(aName);
	if(aName[0] == '\0')
		return -1;
	if((int)m_vCategories.size() >= MAX_CATEGORIES)
		return -1;
	if(FindCategory(aName) >= 0)
		return -1;

	SCategory Cat;
	Cat.m_Name = aName;
	// A distinct-ish default colour spread around the wheel, so a fresh category is not
	// born the same white as the last one. Just a starting point; the menu recolours it.
	const float Hue = (float)(m_vCategories.size() * 0.147f);
	Cat.m_Color = color_cast<ColorRGBA>(ColorHSLA(Hue - (int)Hue, 0.75f, 0.6f));
	m_vCategories.push_back(Cat);
	Save();
	return (int)m_vCategories.size() - 1;
}

bool CNullWarlist::DeleteCategory(int Index)
{
	if(Index < 0 || Index >= (int)m_vCategories.size())
		return false;
	if(m_vCategories[Index].m_Builtin)
		return false; // "war" is permanent
	m_vCategories.erase(m_vCategories.begin() + Index);
	Save();
	return true;
}

bool CNullWarlist::RenameCategory(int Index, const char *pName)
{
	if(Index < 0 || Index >= (int)m_vCategories.size() || pName == nullptr)
		return false;
	if(m_vCategories[Index].m_Builtin)
		return false; // the permanent one keeps its name
	char aName[MAX_NAME_LEN];
	str_copy(aName, pName, sizeof(aName));
	str_clean_whitespaces(aName);
	if(aName[0] == '\0')
		return false;
	const int Existing = FindCategory(aName);
	if(Existing >= 0 && Existing != Index)
		return false;
	m_vCategories[Index].m_Name = aName;
	Save();
	return true;
}

bool CNullWarlist::SetColor(int Index, ColorRGBA Color)
{
	if(Index < 0 || Index >= (int)m_vCategories.size())
		return false;
	Color.a = 1.0f;
	m_vCategories[Index].m_Color = Color;
	Save();
	return true;
}

bool CNullWarlist::IsMember(int Index, const char *pName) const
{
	const SCategory *pCat = Category(Index);
	if(pCat == nullptr || pName == nullptr)
		return false;
	for(const std::string &Member : pCat->m_vMembers)
		if(str_comp(Member.c_str(), pName) == 0)
			return true;
	return false;
}

bool CNullWarlist::AddMember(int Index, const char *pName)
{
	if(Index < 0 || Index >= (int)m_vCategories.size() || pName == nullptr || pName[0] == '\0' || str_find(pName, "\n") || str_find(pName, "\r"))
		return false;
	if(IsMember(Index, pName))
		return false;
	m_vCategories[Index].m_vMembers.emplace_back(pName);
	Save();
	return true;
}

bool CNullWarlist::RemoveMember(int Index, const char *pName)
{
	if(Index < 0 || Index >= (int)m_vCategories.size() || pName == nullptr)
		return false;
	std::vector<std::string> &vMembers = m_vCategories[Index].m_vMembers;
	for(auto it = vMembers.begin(); it != vMembers.end(); ++it)
	{
		if(str_comp(it->c_str(), pName) == 0)
		{
			vMembers.erase(it);
			Save();
			return true;
		}
	}
	return false;
}

bool CNullWarlist::ColorForName(const char *pName, ColorRGBA *pOut) const
{
	if(pName == nullptr || pName[0] == '\0')
		return false;
	// First category in the book wins, and "war" is always at the front, so a warred
	// player reads as warred even when they are also filed somewhere else.
	for(const SCategory &Cat : m_vCategories)
	{
		for(const std::string &Member : Cat.m_vMembers)
		{
			if(str_comp(Member.c_str(), pName) == 0)
			{
				if(pOut != nullptr)
					*pOut = Cat.m_Color;
				return true;
			}
		}
	}
	return false;
}

void CNullWarlist::Feedback(const char *pMsg) const
{
	// A local, client-only line - it never leaves this machine, which is the whole point
	// of catching !war before it becomes a Say.
	GameClient()->m_Chat.AddLine(-2, 0, pMsg);
}

bool CNullWarlist::OnChatCommand(const char *pLine)
{
	if(pLine == nullptr)
		return false;
	const char *pAt = pLine;
	while(*pAt == ' ')
		pAt++;

	// Four words, two lists. Longest-first so "!unwar" is not eaten by "!war" and
	// "!unattack" not by "!attack".
	const char *pRest;
	bool Add;
	bool Attack;
	if((pRest = str_startswith(pAt, "!unattack")) != nullptr)
	{
		Add = false;
		Attack = true;
	}
	else if((pRest = str_startswith(pAt, "!attack")) != nullptr)
	{
		Add = true;
		Attack = true;
	}
	else if((pRest = str_startswith(pAt, "!unwar")) != nullptr)
	{
		Add = false;
		Attack = false;
	}
	else if((pRest = str_startswith(pAt, "!war")) != nullptr)
	{
		Add = true;
		Attack = false;
	}
	else
		return false;

	// The command word has to end here, so a normal message like "!warriors incoming" is
	// left alone and sent as chat.
	if(*pRest != '\0' && *pRest != ' ')
		return false;

	while(*pRest == ' ')
		pRest++;

	// From here on the line is ours: it is a warlist command and must not be sent.
	char aName[MAX_NAME_LEN];
	str_copy(aName, pRest, sizeof(aName));
	str_clean_whitespaces(aName);

	char aBuf[128];
	if(aName[0] == '\0')
	{
		Feedback(Attack ? Localize("Warlist: type a name, e.g. !attack SomePlayer")
				: Localize("Warlist: type a name, e.g. !war SomePlayer"));
		return true;
	}

	const int Index = Attack ? AttackIndex() : WarIndex();
	if(Add)
	{
		if(AddMember(Index, aName))
			str_format(aBuf, sizeof(aBuf),
				Attack ? Localize("Warlist: '%s' added to attack") : Localize("Warlist: '%s' added to war"), aName);
		else
			str_format(aBuf, sizeof(aBuf),
				Attack ? Localize("Warlist: '%s' is already on attack") : Localize("Warlist: '%s' is already at war"), aName);
	}
	else
	{
		if(RemoveMember(Index, aName))
			str_format(aBuf, sizeof(aBuf),
				Attack ? Localize("Warlist: '%s' removed from attack") : Localize("Warlist: '%s' removed from war"), aName);
		else
			str_format(aBuf, sizeof(aBuf),
				Attack ? Localize("Warlist: '%s' was not on attack") : Localize("Warlist: '%s' was not at war"), aName);
	}
	Feedback(aBuf);
	return true;
}

void CNullWarlist::EnsureBuiltins()
{
	// "war" first so it wins colour ties (see ColorForName), "attack" right behind it.
	// Both are permanent: they cannot be deleted or renamed, and one is remade if a
	// hand-edited file dropped it.
	EnsureBuiltin("war", ColorRGBA(0.90f, 0.22f, 0.22f, 1.0f), 0);
	EnsureBuiltin("attack", ColorRGBA(0.95f, 0.55f, 0.15f, 1.0f), 1);
}

void CNullWarlist::EnsureBuiltin(const char *pName, ColorRGBA DefColor, int Pos)
{
	int Idx = -1;
	for(int i = 0; i < (int)m_vCategories.size(); i++)
	{
		if(m_vCategories[i].m_Builtin && str_comp_nocase(m_vCategories[i].m_Name.c_str(), pName) == 0)
		{
			Idx = i;
			break;
		}
	}
	// Adopt a plain category the file happened to name this rather than making a second one.
	if(Idx < 0)
	{
		const int Named = FindCategory(pName);
		if(Named >= 0)
		{
			m_vCategories[Named].m_Builtin = true;
			Idx = Named;
		}
	}
	if(Idx < 0)
	{
		SCategory Cat;
		Cat.m_Name = pName;
		Cat.m_Color = DefColor;
		Cat.m_Builtin = true;
		int At = Pos;
		if(At > (int)m_vCategories.size())
			At = (int)m_vCategories.size();
		m_vCategories.insert(m_vCategories.begin() + At, Cat);
		Idx = At;
	}
	// Pin it to its slot: a stable home, and the order is what decides colour ties.
	int Target = Pos;
	if(Target > (int)m_vCategories.size() - 1)
		Target = (int)m_vCategories.size() - 1;
	if(Idx != Target)
	{
		SCategory Tmp = m_vCategories[Idx];
		m_vCategories.erase(m_vCategories.begin() + Idx);
		m_vCategories.insert(m_vCategories.begin() + Target, Tmp);
		Idx = Target;
	}
	m_vCategories[Idx].m_Name = pName; // the permanent category's name is fixed
}

void CNullWarlist::Load()
{
	m_vCategories.clear();

	char aPath[64];
	FilePath(aPath, sizeof(aPath));
	IOHANDLE File = Storage()->OpenFile(aPath, IOFLAG_READ, IStorage::TYPE_SAVE);
	if(File)
	{
		CLineReader Reader;
		if(Reader.OpenFile(File)) // the reader owns and closes the handle
		{
			bool LegacyRgb = false;
			const char *pLine;
			while((pLine = Reader.Get()) != nullptr)
			{
				if(str_comp(pLine, "# Null warlist") == 0)
					LegacyRgb = true;
				if(pLine[0] == '\0' || pLine[0] == '#')
					continue;
				if(pLine[0] == 'c' && pLine[1] == ' ')
				{
					unsigned Packed = 0;
					int Builtin = 0;
					sscanf(pLine + 2, "%u %d", &Packed, &Builtin);
					SCategory Cat;
					Cat.m_Color = LegacyRgb ? ColorRGBA(Packed) : color_cast<ColorRGBA>(ColorHSLA(Packed));
					Cat.m_Color.a = 1.0f;
					Cat.m_Builtin = Builtin != 0;
					m_vCategories.push_back(Cat);
				}
				else if(pLine[0] == 'n' && pLine[1] == ' ' && !m_vCategories.empty())
				{
					m_vCategories.back().m_Name = pLine + 2;
				}
				else if(pLine[0] == 'm' && pLine[1] == ' ' && !m_vCategories.empty())
				{
					const char *pName = pLine + 2;
					if(pName[0] == '\0')
						continue;
					// De-dup on load, so a hand-edited file cannot double an entry.
					bool Dup = false;
					for(const std::string &Member : m_vCategories.back().m_vMembers)
					{
						if(str_comp(Member.c_str(), pName) == 0)
						{
							Dup = true;
							break;
						}
					}
					if(!Dup)
						m_vCategories.back().m_vMembers.emplace_back(pName);
				}
			}
		}
	}

	EnsureBuiltins();
}

void CNullWarlist::Save() const
{
	char aPath[64];
	FilePath(aPath, sizeof(aPath));
	char aTemporary[sizeof(aPath) + 4];
	str_format(aTemporary, sizeof(aTemporary), "%s.tmp", aPath);
	IOHANDLE File = Storage()->OpenFile(aTemporary, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;

	static const char *pHeader = "# Null warlist - who you are fighting, kept by name. Edited in game.\n";
	io_write(File, pHeader, str_length(pHeader));

	char aLine[512];
	for(const SCategory &Cat : m_vCategories)
	{
		const unsigned Packed = color_cast<ColorHSLA>(Cat.m_Color).Pack(false);
		str_format(aLine, sizeof(aLine), "c %u %d\n", Packed, Cat.m_Builtin ? 1 : 0);
		io_write(File, aLine, str_length(aLine));
		str_format(aLine, sizeof(aLine), "n %s\n", Cat.m_Name.c_str());
		io_write(File, aLine, str_length(aLine));
		for(const std::string &Member : Cat.m_vMembers)
		{
			str_format(aLine, sizeof(aLine), "m %s\n", Member.c_str());
			io_write(File, aLine, str_length(aLine));
		}
	}

	const bool Ok = io_error(File) == 0;
	const int CloseResult = io_close(File);
	if(!Ok || CloseResult != 0 || !Storage()->RenameFile(aTemporary, aPath, IStorage::TYPE_SAVE))
		Storage()->RemoveFile(aTemporary, IStorage::TYPE_SAVE);
}
