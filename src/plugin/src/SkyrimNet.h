#pragma once

// The way into SkyrimNet: its Papyrus API (SkyrimNetApi), reached through BattleSummaries_SkyrimNet.psc. Without
// SkyrimNet installed nothing here does anything.

namespace BSM::SkyrimNet
{
	// asks the script side to read the settings made on SkyrimNet's settings page (they come back through
	// BattleSummaries_Native.ApplySetting)
	void ReadSettings();

	[[nodiscard]] bool Available();                          // SkyrimNet.dll is loaded
	void               Register();                           // registers the battle_summary decorator; after every game load
	// one persistent event: a battle worth remembering, with its permanent number (Events.h)
	void Remember(std::int64_t a_number, const std::string& a_text);

	// The battles the player deleted: SkyrimNet no longer writes them into its prompts, in this session or a later one.
	void                      Delete(std::int64_t a_number);
	[[nodiscard]] std::string EventFormats();              // our event type's format, for the script that registers it
	void                      ReportEventType(bool a_ok);  // whether SkyrimNet took the type
}
