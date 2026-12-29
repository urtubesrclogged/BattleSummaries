#include "Events.h"

#include <nlohmann/json.hpp>

#include <algorithm>

namespace BSM::Events
{
	std::string Data(std::int64_t a_number, const std::string& a_text)
	{
		return nlohmann::json{ { "line", a_text }, { "battle", a_number } }.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
	}

	std::string Formats(const std::vector<std::int64_t>& a_deleted)
	{
		const auto but = [&](const std::string& a_format) {
			if (a_deleted.empty()) return a_format;
			return "{% if battle in " + Write(a_deleted) + " %}{% else %}" + a_format + "{% endif %}";
		};
		const auto told = but("*{{line}}*");
		return nlohmann::json{ { "recent_events", but("*{{line}}* ({{time_desc}})") }, { "raw", "{{line}}" }, { "compact", told }, { "verbose", told } }.dump();
	}

	bool Read(const std::string& a_json, std::vector<std::int64_t>& a_out)
	{
		const auto j = nlohmann::json::parse(a_json, nullptr, false);
		if (!j.is_array() || !std::ranges::all_of(j, [](const auto& n) { return n.is_number_integer(); })) return false;
		a_out.clear();
		for (const auto& n : j) Add(a_out, n.template get<std::int64_t>());
		return true;
	}

	std::string Write(const std::vector<std::int64_t>& a_deleted) { return nlohmann::json(a_deleted).dump(); }

	void Add(std::vector<std::int64_t>& a_deleted, std::int64_t a_number)
	{
		if (std::ranges::find(a_deleted, a_number) != a_deleted.end()) return;
		a_deleted.push_back(a_number);
		if (a_deleted.size() > kMost) a_deleted.erase(a_deleted.begin(), a_deleted.end() - kMost);
	}
}
