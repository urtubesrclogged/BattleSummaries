#pragma once

// The battle stats page: this session's battles in figures, on a Magelight UI page. All of it depends on Magelight UI:
// without it (or with one older than this needs) there is no page, no hotkey, no VRIK gesture and no SkyrimNet
// action, nothing extra is kept, and Battle Summaries does exactly what it did before. The log says which, once.
//
// Opened by: the hotkey (sStatsHotkey / SkyrimNet's settings page), the mod event "BattleSummaries_OpenStats" (offered
// as a VRIK gesture action when VRIK is installed; any mod may send it), and a follower's SkyrimNet action.

#include <nlohmann/json.hpp>

namespace BSM::StatsPage
{
	void Init();                  // kDataLoaded: is Magelight UI there? Registers with it, the hotkey and the mod event.
	[[nodiscard]] bool Available();  // the page can be shown this session

	// A battle just closed (main thread, the tracker's lock held): its stats, kept for the page. The same battle closing
	// again (a clash more) replaces what was kept.
	// a_number: its permanent number (Events.h). a_endedGameHours: the game hours passed when its fighting stopped.
	void Record(int a_battleId, std::int64_t a_number, float a_endedGameHours, nlohmann::json a_stats);
	[[nodiscard]] bool HasBattles();

	void Open();    // any thread
	void Toggle();  // any thread

	// After a game is loaded or begun: forget the battles that never happened in it, and offer the mod event as a VRIK gesture action (when VRIK is installed).
	void OnGameLoaded();
}
