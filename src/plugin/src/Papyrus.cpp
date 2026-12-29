#include "Papyrus.h"

#include "Perf.h"
#include "Settings.h"
#include "SkyrimNet.h"
#include "StatsPage.h"
#include "Tracker.h"

namespace BSM
{
	namespace
	{
		constexpr auto kClass = "BattleSummaries_Native";
		using Tag = RE::StaticFunctionTag;

		std::string GetSummaryJson(Tag*, RE::Actor* a_actor) { return Tracker::SummaryJson(a_actor); }
		std::string GetSummaryText(Tag*, RE::Actor* a_actor) { return Tracker::SummaryPlain(a_actor); }
		std::string GetStatus(Tag*) { return Tracker::Status(); }
		std::string GetPerformance(Tag*) { return Perf::Report(); }
		void        ResetPerformance(Tag*) { Perf::Reset(); }
		std::string GetLastMemory(Tag*) { return Tracker::LastMemory(); }
		void        EndBattleNow(Tag*) { Tracker::EndNow(); }
		void        ReloadSettings(Tag*) { SKSE::GetTaskInterface()->AddTask([] { Settings::Load(); }); }  // on the main thread, which reads them
		void        SetVerboseLog(Tag*, bool a_on) { Settings::SetVerbose(a_on); }
		std::string DebugFakeRescue(Tag*, RE::Actor* a_victim) { return Tracker::FakeRescue(a_victim); }
		void ReportRegistered(Tag*, std::int32_t a_result)
		{
			if (a_result == 0) SKSE::log::info("SkyrimNet: the battle_summary decorator is registered");
			else SKSE::log::error("SkyrimNet: REFUSED to register the battle_summary decorator (result {}): NPCs will not be given summaries", a_result);
		}
		void ReportRemembered(Tag*, std::int32_t a_result)
		{
			if (a_result == 0) SKSE::log::info("SkyrimNet: the battle was accepted as a remembered event");
			else SKSE::log::error("SkyrimNet: REFUSED the remembered event (result {})", a_result);
		}
		bool        SummaryIsDirect(Tag*) { return SkyrimNet::Direct(); }
		std::string GetEventFormats(Tag*) { return SkyrimNet::EventFormats(); }
		void        ReportEventType(Tag*, std::int32_t a_result) { SkyrimNet::ReportEventType(a_result == 0); }
		void ApplySetting(Tag*, std::string a_path, std::string a_value)
		{
			// on the main thread, which reads the settings
			SKSE::GetTaskInterface()->AddTask([path = std::move(a_path), value = std::move(a_value)] { Settings::Override(path, value); });
		}
		bool        StatsAvailable(Tag*) { return StatsPage::Available(); }
		bool        HasBattleStats(Tag*) { return StatsPage::HasBattles(); }
		bool        CanShowStats(Tag*, RE::Actor* a_actor) { return a_actor && a_actor->IsPlayerTeammate() && StatsPage::HasBattles(); }
		void        OpenBattleStats(Tag*) { StatsPage::Open(); }
		void        ToggleBattleStats(Tag*) { StatsPage::Toggle(); }
		void ReportStatsAction(Tag*, std::int32_t a_result)
		{
			if (a_result == 0) SKSE::log::info("SkyrimNet: the ShowBattleStats action is registered (followers can open the stats page)");
			else SKSE::log::error("SkyrimNet: REFUSED to register the ShowBattleStats action (result {})", a_result);
		}
		std::string GetVersion(Tag*) { return std::format("{}.{}.{}{}", BSM_VERSION_MAJOR, BSM_VERSION_MINOR, BSM_VERSION_PATCH, *BSM_VERSION_LABEL ? "-" BSM_VERSION_LABEL : ""); }
	}

	bool RegisterPapyrus(RE::BSScript::IVirtualMachine* a_vm)
	{
#define REG(fn) a_vm->RegisterFunction(#fn, kClass, fn)
		REG(GetSummaryJson);
		REG(GetSummaryText);
		REG(GetStatus);
		REG(GetPerformance);
		REG(ResetPerformance);
		REG(GetLastMemory);
		REG(EndBattleNow);
		REG(ReloadSettings);
		REG(SetVerboseLog);
		REG(DebugFakeRescue);
		REG(ReportRegistered);
		REG(ReportRemembered);
		REG(ApplySetting);
		REG(GetEventFormats);
		REG(SummaryIsDirect);
		REG(ReportEventType);
		REG(GetVersion);
		REG(StatsAvailable);
		REG(HasBattleStats);
		REG(CanShowStats);
		REG(OpenBattleStats);
		REG(ToggleBattleStats);
		REG(ReportStatsAction);
#undef REG
		return true;
	}
}
