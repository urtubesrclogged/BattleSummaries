#pragma once

// A remembered battle as SkyrimNet stores it: an event of our own type, carrying the battle's permanent number. SkyrimNet
// lets no other mod delete an event, but writes one into its prompts through its type's format; the format leaves out the
// battles the player deleted. No game types: shared by the plugin and the offline tests.

#include <cstdint>
#include <string>
#include <vector>

namespace BSM::Events
{
	inline constexpr auto kType = "battle_summary";

	// The event's data: {"line": text, "battle": number}.
	[[nodiscard]] std::string Data(std::int64_t a_number, const std::string& a_text);

	// The type's format for each of SkyrimNet's modes (JSON), telling every battle but the deleted ones.
	[[nodiscard]] std::string Formats(const std::vector<std::int64_t>& a_deleted);

	// The deleted battles' file: a JSON list of numbers, oldest first.
	[[nodiscard]] bool        Read(const std::string& a_json, std::vector<std::int64_t>& a_out);  // false: not such a list
	[[nodiscard]] std::string Write(const std::vector<std::int64_t>& a_deleted);

	// Adds one; the oldest go once there are more than the format can carry (a Papyrus string holds 64 KB).
	inline constexpr std::size_t kMost = 1000;
	void                         Add(std::vector<std::int64_t>& a_deleted, std::int64_t a_number);
}
