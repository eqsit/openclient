#ifndef GAME_CLIENT_NULL_IDENTITY_H
#define GAME_CLIENT_NULL_IDENTITY_H

namespace NullIdentity
{
enum EProfile
{
	CURRENT = 0,
	DDNET,
	TCLIENT,
	BESTCLIENT,
	ROTATE,
};

struct SPreset
{
	int m_Version;
	const char *m_pVersionString;
	const char *m_pAnnouncement;
};

// Connection metadata from the version profiles published with NullClient 4.2.
inline constexpr SPreset Preset(int Profile)
{
	switch(Profile)
	{
	case DDNET: return {20020, "DDNet 20.2", nullptr};
	case TCLIENT: return {20010, "TClient 10.9.0 (6b4118bf0ec86822dea43cc3e97b0645)", "10.9.0 built on Sep 10 2026, 18:01:56"};
	case BESTCLIENT: return {20011, "BestClient 3.1.1 stable-beta (cf192e3fb8590dbe2e4f66a191aa6616)", "3.1.1 stable-beta built on Nov 10 2026, 10:12:24"};
	default: return {0, nullptr, nullptr};
	}
}

inline constexpr int Rotate(int Previous, unsigned Seed)
{
	if(Previous == CURRENT)
		return DDNET + Seed % 3;
	return DDNET + (Previous + Seed % 2) % 3;
}
}

#endif
