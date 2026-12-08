#include "Config.h"
#include "DeepFit.h"
#include "Menu.h"
#include <spdlog/sinks/basic_file_sink.h>

namespace
{
	void SetupLog()
	{
		auto dir = SKSE::log::log_directory();
		if (!dir)
			return;
		auto path = *dir / "DeepFit.log";
		auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path.string(), true);
		auto log = std::make_shared<spdlog::logger>("global", std::move(sink));
		log->set_level(spdlog::level::info);
		log->flush_on(spdlog::level::info);
		spdlog::set_default_logger(std::move(log));
		spdlog::set_pattern("[%H:%M:%S.%e] [%l] %v");
	}

	void MessageHandler(SKSE::MessagingInterface::Message* a_msg)
	{
		if (!a_msg)
			return;
		if (a_msg->type == SKSE::MessagingInterface::kPostPostLoad)
			DeepFit::Menu::Register();
		if (a_msg->type == SKSE::MessagingInterface::kInputLoaded)
			DeepFit::Install();
		if (a_msg->type == SKSE::MessagingInterface::kPreLoadGame)
			DeepFit::OnGameLoad(true);   // 0.6.9c
		if (a_msg->type == SKSE::MessagingInterface::kPostLoadGame || a_msg->type == SKSE::MessagingInterface::kNewGame)
			DeepFit::OnGameLoad(false);
		if (a_msg->type == SKSE::MessagingInterface::kDataLoaded) {
			Config::get().load();
			DeepFit::RefreshLipShapes(false);   // 1.2.16d: any a loose read could not reach (a head in an archive)
			DeepFit::LinkStaticBeards();   // 0.6.6
			DeepFit::Install();
			// (0.6.4: DeepFit's human mouth is no longer an extra part - it replaces the human mouth's own mesh)
		}
	}
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
	SKSE::Init(a_skse);
	SetupLog();
	logs::info("DeepFit 1.2.16 loading");
	Config::get().load();
	DeepFit::RefreshLipShapes(true);   // 1.2.16d: before MFEE reads them (its plugin loads after this one)
	if (auto* msg = SKSE::GetMessagingInterface())
		msg->RegisterListener(MessageHandler);
	if (auto* pap = SKSE::GetPapyrusInterface())   // 0.6.9k: DeepFitNative.MawText (SkyrimNet)
		pap->Register(DeepFit::RegisterPapyrus);
	return true;
}
