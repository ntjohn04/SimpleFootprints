#include "Creatures.h"
#include "Footprints.h"
#include "Particles.h"
#include "Settings.h"
#include "UI.h"

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
	SKSE::Init(a_skse);

	logger::info("Simple Footprints {} loading (runtime {})", SKSE::GetPluginVersion().string(), a_skse->RuntimeVersion().string());

	Settings::Load();
	Settings::ApplyLogLevel();

	SKSE::GetMessagingInterface()->RegisterListener([](SKSE::MessagingInterface::Message* a_msg) {
		switch (a_msg->type) {
		case SKSE::MessagingInterface::kPostLoad:
			UI::Register();
			break;
		case SKSE::MessagingInterface::kDataLoaded:
			Creatures::Install();  // before Footprints starts listening for footsteps
			Footprints::Install();
			Particles::Install();
			break;
		default:
			break;
		}
	});

	return true;
}
