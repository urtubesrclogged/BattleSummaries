#pragma once

// The battle stats page's data: one fought battle as the player sees it, in figures (the page always shows numbers,
// whatever NPCs are told). No game types: shared by the plugin and the offline tests. The page itself, and whether
// there is one at all (Magelight UI), is StatsPage's.

#include "Core.h"
#include "Narrative.h"

#include <nlohmann/json.hpp>

#include <string>
#include <utility>
#include <vector>

namespace BSM::Stats
{
	struct Listener
	{
		ActorId     id;
		std::string name;
		bool        witness{ false };  // only watched it
		bool        ally{ false };     // fought beside the party without being in it
	};

	// Those who fought on the player's side, whose summaries the Summary tab offers: the party (the player first), then
	// the allies. Summons are not told.
	[[nodiscard]] std::vector<Listener> Listeners(const Battle& a_battle);

	// a_day: the weekday it was fought on ("Morndas"); empty when not known.
	// a_listeners: whose summary the Summary tab offers, in order (Listeners(), then one who only watched).
	[[nodiscard]] nlohmann::json Of(const Battle& a_battle, const std::string& a_day, const std::vector<Listener>& a_listeners, const NarrativeOptions& a_opt);

	// The page's own words (its headings, column names, buttons), from the text table.
	[[nodiscard]] nlohmann::json Labels();
}
