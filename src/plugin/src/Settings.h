#pragma once

#include <string>
#include <vector>

namespace BSM::Settings
{
	struct Data
	{
		bool  enabled{ true };
		float nearDeathPct{ 0.15f };    // below this share of health an actor counts as near death
		float endGraceSeconds{ 6.0f };  // the battle is over once nobody in it has been in combat for this long
		float mergeGapSeconds{ 20.0f }; // fighting that resumes within this long continues the same battle
		float summaryGameHours{ 6.0f };   // how long after a battle its summary is still given to dialogue
		float range{ 10000.0f };        // actors further than this from the player are not tracked
		float witnessRange{ 3500.0f };  // bystanders this close at the end know what happened
		bool  showNumbers{ false };
		bool  ignoreFriendlyFire{ false };  // false: harm from one's own side is told as an accident; true: left out
		bool  fightAsTeam{ true };  // the prompt tells the player's side to read the results as one party; off: rivalry is theirs to play
		int   maxOthers{ 6 };
		int   maxEffects{ 6 };
		bool  showShouts{ false };     // the shouts used in the battle, by whom
		bool  showMostUsed{ false };  // each of the party's most used weapon and spell
		bool  gameTime{ true };       // the battle's time on the game clock; off: its length in real time
		std::string statsHotkey;      // opens the battle stats page (Magelight UI only): "F7", "Shift+K"; empty = none

		bool  rememberEvent{ true };    // register one persistent SkyrimNet event per significant battle
		float minStrength{ 2.0f };
		float minSeconds{ 30.0f };

		// what other mods add
		bool                     injuries{ true };       // tell injuries from injury mods
		std::vector<std::string> injuryKeywords{ "MAG_MagicInjurySpell", "WCT_Injury_Keyword" };  // Blade and Blunt, Wildcat
		bool                     dismemberment{ true };  // tell beheadings and severed limbs
		// injuries an injury mod marks by what carries them (a spell, potion or enchantment) rather than a keyword:
		// "Plugin.esp|0xFormID", with "=minor" or "=lasting" (a serious injury otherwise). Follower Death and Injury Chance's:
		// its short-term injury potion, its bandages' enchantment, its permanent injury.
		std::vector<std::string> injurySources{ "FollowerDeathChance.esp|0x800=minor", "FollowerDeathChance.esp|0x80E", "FollowerDeathChance.esp|0x821=lasting" };
		bool                     mentionBystanders{ false };  // tell those killed without fighting; off: leave them out

		bool verbose{ false };
	};

	[[nodiscard]] const Data& Get();
	void                      Load();  // Data/SKSE/Plugins/BattleSummaries.ini; missing keys keep their defaults
	void                      SetVerbose(bool a_on);

	// The player's own wording: Data/SKSE/Plugins/BattleSummaries_Text.ini, read when it is new or has changed.
	// Lines it holds replace the built-in phrases (Text.h); the log says how many were taken and names any refused.
	void LoadText(bool a_force = false);

	// sInjurySources resolved in this load order: 0 = not an injury, 1 = minor, 2 = serious, 3 = lasting.
	// Main thread, after the game data has loaded.
	[[nodiscard]] int InjurySource(std::uint32_t a_formId);

	// A setting made on SkyrimNet's own settings page (its path there, its value as text). Empty = not set there:
	// the ini's value stands. Main thread.
	void Override(const std::string& a_path, const std::string& a_value);
}
