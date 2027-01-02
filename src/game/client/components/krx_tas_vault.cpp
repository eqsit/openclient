#include "krx_tas.h"

#include <cstring>

#include <base/io.h>
#include <base/str.h>

#include <engine/http.h>
#include <engine/shared/config.h>
#include <engine/shared/json.h>
#include <engine/storage.h>

#include <game/client/gameclient.h>
#include <game/client/krx/replay_vault.h>

#include <chrono>
#include <cstdlib>

namespace OpenKrx
{
	void CKrxTas::SyncVault()
	{
		if(m_VaultStage != 0 || (m_pVaultRequest && !m_pVaultRequest->Done()))
			return;
		m_pVaultRequest = HttpGet("https://api.github.com/repos/krxclient/krx-replays/commits/main");
		m_pVaultRequest->HeaderString("Accept", "application/vnd.github+json");
		m_pVaultRequest->MaxResponseSize(4 * 1024 * 1024);
		m_pVaultRequest->Timeout({10000, 30000, 100, 10});
		Http()->Run(m_pVaultRequest);
		m_VaultStage = 1;
		m_VaultAutoChecked = true;
		Message("ReplayVault: Checking for updates...");
	}

	void CKrxTas::CheckAutoSyncVault()
	{
		// Original Auto Sync is triggered by the TAS page, once per client run.
		if(m_VaultAutoChecked)
			return;
		m_VaultAutoChecked = true;
		if(g_Config.m_KrxTasReplayVaultAutoSync)
			SyncVault();
	}

	void CKrxTas::UpdateVault()
	{
		if(m_VaultStage == 3)
		{
			if(m_VaultFuture.valid())
			{
				if(m_VaultFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
					return;
				auto Result = m_VaultFuture.get();
				if(!Result.m_Error.empty())
				{
					Message(Result.m_Error.c_str());
					m_VaultStage = 0;
					return;
				}
				m_vVaultPending = std::move(Result.m_vFiles);
				m_VaultNextFile = 0;
			}
			InstallVaultFiles();
			return;
		}
		if(!m_pVaultRequest || !m_pVaultRequest->Done())
			return;
		if(m_pVaultRequest->State() != EHttpState::DONE)
		{
			Message("ReplayVault: Failed to download replay vault.");
			m_pVaultRequest.reset();
			m_VaultStage = 0;
			return;
		}
		unsigned char *pData = nullptr;
		size_t Size = 0;
		m_pVaultRequest->Result(&pData, &Size);
		if(m_VaultStage == 1)
		{
			std::unique_ptr<json_value, decltype(&json_value_free)> pRoot(JsonParse((const char *)pData, Size), json_value_free);
			if(!pRoot || (*pRoot)["sha"].type != json_string ||
				(*pRoot)["sha"].u.string.length != 40 || !str_isallnum_hex((const char *)(*pRoot)["sha"]) ||
				str_length((const char *)(*pRoot)["sha"]) != 40)
			{
				Message("ReplayVault: Invalid commit response.");
				m_pVaultRequest.reset();
				m_VaultStage = 0;
				return;
			}
			m_VaultSha = (const char *)(*pRoot)["sha"];
			// The archive marker is opaque, not the commit ID used by this transport.
			bool Unchanged = false;
			IOHANDLE Previous = Storage()->OpenFile("replays/.vault-sha", IOFLAG_READ, IStorage::TYPE_SAVE);
			// Older installs stored the bare commit ID here. Avoid a migration download.
			if(!Previous)
				Previous = Storage()->OpenFile("replays/.replays_hash", IOFLAG_READ, IStorage::TYPE_SAVE);
			if(Previous)
			{
				char aSha[40];
				Unchanged = io_length(Previous) == sizeof(aSha) && io_read(Previous, aSha, sizeof(aSha)) == sizeof(aSha) &&
					std::memcmp(aSha, m_VaultSha.data(), sizeof(aSha)) == 0;
				io_close(Previous);
			}
			if(Unchanged)
			{
				Message("ReplayVault: Already synchronized.");
				m_pVaultRequest.reset();
				m_VaultStage = 0;
				return;
			}
			const std::string Url = "https://github.com/krxclient/krx-replays/archive/" + m_VaultSha + ".zip";
			m_pVaultRequest = HttpGet(Url.c_str());
			m_pVaultRequest->MaxResponseSize(256 * 1024 * 1024);
			m_pVaultRequest->Timeout({10000, 180000, 100, 20});
			Http()->Run(m_pVaultRequest);
			m_VaultStage = 2;
			Message("ReplayVault: Downloading replay vault...");
			return;
		}
		std::vector<unsigned char> vArchive(pData, pData + Size);
		m_pVaultRequest.reset();
		m_VaultStage = 3;
		m_VaultFuture = std::async(std::launch::async, [vArchive = std::move(vArchive)] {
			CVaultResult Result;
			DecodeReplayVault(vArchive.data(), vArchive.size(), Result.m_vFiles, Result.m_Error);
			return Result;
		});
	}

	void CKrxTas::StopVaultWorker()
	{
		if(m_VaultFuture.valid())
			m_VaultFuture.get();
		m_vVaultPending.clear();
	}

	void CKrxTas::InstallVaultFiles()
	{
		// Validation is off the render/input thread. Publish at most eight
		// files or two milliseconds per frame to avoid a burst of disk I/O.
		const auto Started = std::chrono::steady_clock::now();
		bool Success = true;
		Storage()->CreateFolder("replays", IStorage::TYPE_SAVE);
		for(int Published = 0; Published < 8 && m_VaultNextFile < m_vVaultPending.size(); ++Published)
		{
			const auto &Entry = m_vVaultPending[m_VaultNextFile];
			std::string Path = "replays/" + Entry.m_Name;
			const auto Identical = [&Entry](IOHANDLE File) {
				const auto &Data = Entry.m_vData;
				if(io_length(File) != static_cast<int64_t>(Data.size()))
					return false;
				unsigned char aChunk[4096];
				for(size_t Offset = 0; Offset < Data.size();)
				{
					const size_t Count = std::min(sizeof(aChunk), Data.size() - Offset);
					if(io_read(File, aChunk, Count) != Count || std::memcmp(aChunk, Data.data() + Offset, Count) != 0)
						return false;
					Offset += Count;
				}
				return true;
			};
			const bool IsMarker = Entry.m_Name == ".replays_hash";
			bool Installed = false;
			if(IOHANDLE Existing = Storage()->OpenFile(Path.c_str(), IOFLAG_READ, IStorage::TYPE_SAVE))
			{
				Installed = Identical(Existing);
				io_close(Existing);
				if(!Installed && !IsMarker)
				{
					Path = "replays/vault-" + m_VaultSha + "/" + Entry.m_Name;
					if(IOHANDLE Prior = Storage()->OpenFile(Path.c_str(), IOFLAG_READ, IStorage::TYPE_SAVE))
					{
						Installed = Identical(Prior);
						io_close(Prior);
					}
				}
			}
			// Only the reserved marker may replace an existing file, never a replay.
			if(!Installed && !SaveNewReplayFile(Storage(), Path, Entry.m_vData.data(), Entry.m_vData.size(), IsMarker))
			{
				Success = false;
				break;
			}
			++m_VaultNextFile;
			if(std::chrono::steady_clock::now() - Started >= std::chrono::milliseconds(2))
				break;
		}
		if(Success && m_VaultNextFile < m_vVaultPending.size())
			return;
		if(Success)
		{
			Success = SaveNewReplayFile(Storage(), "replays/.vault-sha", m_VaultSha.data(), m_VaultSha.size(), true);
		}
		RefreshFiles();
		Message(Success ? "ReplayVault: Replay vault downloaded successfully." : "ReplayVault: Failed to extract replay vault.");
		m_vVaultPending.clear();
		m_VaultStage = 0;
	}
}
