// RandomSpawnFramework - INI driven random spawns on placed markers (SKSE, CommonLibSSE-NG, SE 1.5.97 + AE).
#include "ConfigLoader.h"
#include "DeferredDeleter.h"
#include "EventHandlers.h"
#include "PapyrusBridge.h"
#include "Serialization.h"
#include "Settings.h"
#include "SpawnManager.h"

namespace
{
	void OnMessage(SKSE::MessagingInterface::Message* a_msg)
	{
		switch (a_msg->type) {
		case SKSE::MessagingInterface::kDataLoaded:
			RSF::ConfigLoader::Get().LoadAll();
			RSF::Events::Install();
			RSF::DeferredDeleter::Start();
			break;
		case SKSE::MessagingInterface::kPostLoadGame:
			logger::info("=== game loaded - re-associating saved spawns ===");
			RSF::SpawnManager::OnGameLoaded();
			RSF::Events::OnGameLoaded();
			break;
		case SKSE::MessagingInterface::kNewGame:
			logger::info("=== new game ===");
			RSF::Events::OnGameLoaded();
			break;
		default:
			break;
		}
	}
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
	SKSE::Init(a_skse);
	RSF::SetupLog();
	auto ver = a_skse->RuntimeVersion();
	logger::info("RandomSpawnFramework {} loading (runtime {})", "0.1.0", ver.string());
	RSF::Settings::Get().Load();
	SKSE::GetMessagingInterface()->RegisterListener(OnMessage);
	SKSE::GetPapyrusInterface()->Register(RSF::PapyrusBridge::Register);
	RSF::Serialization::Install();
	logger::info("RandomSpawnFramework ready");
	return true;
}
