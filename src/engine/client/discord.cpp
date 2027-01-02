#include <base/dbg.h>
#include <base/mem.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/discord.h>

#include <charconv>
#include <string>
#if defined(CONF_DISCORD)
#include <discord_game_sdk.h>
#if defined(CONF_DISCORD_DYNAMIC)
#include <dlfcn.h>
#endif

// The application ID remains fixed for the process. Profile changes can
// disable or re-enable activity on the same core.
class CDiscord : public IDiscord
{
	IDiscordCore *m_pCore = nullptr;
	IDiscordActivityEvents m_ActivityEvents{};
	IDiscordActivityManager *m_pActivityManager = nullptr;
	bool m_Enabled = false;
	bool m_Initialized = false;
	int64_t m_ApplicationId = 0;
	bool m_Online = false;
	std::string m_Map;

	static int64_t ApplicationIdValue(int ApplicationId, const char *pCustomId)
	{
		static constexpr int64_t aIds[] = {0x1267790b24401065LL, 0x0a703aca7c800033LL, 0x1264a1386802001fLL};
		if(ApplicationId >= 0 && ApplicationId < 3)
			return aIds[ApplicationId];
		if(ApplicationId != 3 || !pCustomId)
			return 0;
		const char *pEnd = pCustomId + str_length(pCustomId);
		int64_t Id = 0;
		const auto Result = std::from_chars(pCustomId, pEnd, Id);
		return Result.ec == std::errc{} && Result.ptr == pEnd && Id > 0 ? Id : 0;
	}

public:
	bool NeedsRestart(int ApplicationId, const char *pCustomId) const override
	{
		return m_ApplicationId != ApplicationIdValue(ApplicationId, pCustomId);
	}
	~CDiscord() override
	{
		if(m_pCore)
			m_pCore->destroy(m_pCore);
	}
	void Initialize(bool Enabled, int ApplicationId, const char *pCustomId) override
	{
		if(m_Initialized)
			return;
		m_Initialized = true;
		m_Enabled = Enabled;
		m_ApplicationId = ApplicationIdValue(ApplicationId, pCustomId);
		if(m_ApplicationId == 0)
		{
			dbg_msg("discord", "Invalid application ID. Discord activity disabled.");
			return;
		}
		DiscordCreateParams Params;
		DiscordCreateParamsSetDefault(&Params);
		Params.client_id = m_ApplicationId;
		Params.flags = DiscordCreateFlags_NoRequireDiscord;
		Params.event_data = this;
		Params.activity_events = &m_ActivityEvents;
#if defined(CONF_DISCORD_DYNAMIC)
		auto *pLibrary = dlopen("discord_game_sdk.so", RTLD_NOW);
		if(!pLibrary)
			return;
		auto Create = reinterpret_cast<decltype(&DiscordCreate)>(dlsym(pLibrary, "DiscordCreate"));
		if(!Create)
			return;
		const int Error = Create(DISCORD_VERSION, &Params, &m_pCore);
#else
		const int Error = DiscordCreate(DISCORD_VERSION, &Params, &m_pCore);
#endif
		if(Error != DiscordResult_Ok)
		{
			dbg_msg("discord", "error initializing discord instance, error=%d", Error);
			m_pCore = nullptr;
			return;
		}
		m_pActivityManager = m_pCore->get_activity_manager(m_pCore);
		ClearGameInfo();
	}
	void SetEnabled(bool Enabled) override
	{
		if(m_Enabled == Enabled)
			return;
		m_Enabled = Enabled;
		if(Enabled)
			Activity(m_Online ? "Online" : "Offline", m_Map.c_str());
		else if(m_pActivityManager)
			m_pActivityManager->clear_activity(m_pActivityManager, nullptr, nullptr);
	}
	void Update() override
	{
		if(m_pCore)
			m_pCore->run_callbacks(m_pCore);
	}
	void Activity(const char *pDetails, const char *pMap)
	{
		if(!m_Enabled || !m_pActivityManager)
			return;
		DiscordActivity Activity{};
		str_copy(Activity.assets.large_image, "ddnet_logo");
		str_copy(Activity.assets.large_text, "DDNet logo");
		Activity.timestamps.start = time_timestamp();
		str_copy(Activity.details, pDetails);
		str_copy(Activity.state, pMap);
		m_pActivityManager->update_activity(m_pActivityManager, &Activity, nullptr, nullptr);
	}
	void ClearGameInfo() override
	{
		m_Online = false;
		m_Map.clear();
		Activity("Offline", "");
	}
	void SetGameInfo(const CServerInfo &ServerInfo, bool Registered) override
	{
		m_Online = true;
		m_Map = ServerInfo.m_aMap;
		Activity("Online", m_Map.c_str());
	}
	void UpdateServerInfo(const CServerInfo &) override {}
	void UpdatePlayerCount(int) override {}
};
#else
class CDiscord : public IDiscord
{
	void Update() override {}
	void ClearGameInfo() override {}
	void SetGameInfo(const CServerInfo &, bool) override {}
	void UpdateServerInfo(const CServerInfo &) override {}
	void UpdatePlayerCount(int) override {}
};
#endif
IDiscord *CreateDiscord() { return new CDiscord(); }
