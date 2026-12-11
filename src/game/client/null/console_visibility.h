#ifndef GAME_CLIENT_NULL_CONSOLE_VISIBILITY_H
#define GAME_CLIENT_NULL_CONSOLE_VISIBILITY_H
#include <base/str.h>

// Presentation filter for the local in-game console only. File logging is unchanged.
inline bool NullConsoleMessageHidden(const char *pSystem, const char *pLine)
{
	return str_comp_nocase(pSystem, "null") == 0 || str_comp_nocase_num(pSystem, "null/", 5) == 0 ||
		str_find_nocase(pLine, "nullclient") != nullptr || str_find_nocase(pLine, "null_") != nullptr;
}
#endif
