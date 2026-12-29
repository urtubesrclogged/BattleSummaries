#include "Stats.h"

#include "Text.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace BSM::Stats
{
	namespace
	{
		std::string T(std::string_view a_key) { return Text::Get(a_key); }
		std::string F(std::string_view a_key, std::initializer_list<std::pair<std::string_view, std::string>> a_values) { return Text::Fill(a_key, a_values); }
		int         Round(float a_v) { return static_cast<int>(std::lround(a_v)); }

		nlohmann::json MostOf(const std::vector<ItemUse>& a_uses)
		{
			const ItemUse* best = nullptr;
			for (const auto& u : a_uses) {
				if (!best || u.count > best->count) best = &u;
			}
			if (!best) return nullptr;
			return nlohmann::json::array({ best->name, best->count });
		}

		// game seconds per second of the battle's own clock, when the game clock was read at both ends; else 1 (the
		// battle told in real time)
		double GameRate(const Battle& a_b, const NarrativeOptions& a_opt)
		{
			const double real = a_b.endedAt - a_b.startedAt;
			if (!a_opt.gameTime || a_b.startedClock < 0.0f || a_b.endedClock < 0.0f || real <= 1.0) return 1.0;
			const double game = static_cast<double>(a_b.endedGameHours - a_b.startedGameHours) * 3600.0;
			return game > 0.0 ? game / real : 1.0;
		}

		bool InParty(const Battle& a_b, const Participant& a_p) { return a_b.Involved(a_p) && a_b.EffectiveSide(a_p) == Side::kPlayer; }
		bool IsAlly(const Battle& a_b, const Participant& a_p) { return a_b.Involved(a_p) && a_b.EffectiveSide(a_p) == Side::kAlly; }

		int CloseCalls(const Participant& a_p) { return std::max(a_p.downs, a_p.nearDeath || a_p.WasCritical() ? 1 : 0); }

		// one row of the party table: a fighter, or all the summons of one name one summoner called up
		nlohmann::json Row(const Battle& a_b, const std::vector<const Participant*>& a_group, double a_rate)
		{
			const auto& first = *a_group.front();
			nlohmann::json r;
			r["name"] = a_group.size() == 1 ? FighterName(a_b, first.info.id) : first.info.name;
			r["tag"] = first.info.isPlayer        ? T("stats.tag_you") :
			           first.info.summon          ? T("stats.tag_summoned") :
			           IsAlly(a_b, first)         ? T("stats.tag_ally") :
			                                        T("stats.tag_follower");
			r["summon"] = first.info.summon;
			float dealt = 0, taken = 0, healed = 0, sneakDamage = 0;
			int   kills = 0, unseen = 0, sneaks = 0, close = 0;
			std::vector<ItemUse> weapons, spells, shouts;
			const auto merge = [](std::vector<ItemUse>& a_into, const std::vector<ItemUse>& a_from) {
				for (const auto& u : a_from) {
					auto it = std::ranges::find_if(a_into, [&](const ItemUse& x) { return x.name == u.name; });
					if (it == a_into.end()) a_into.push_back(u);
					else it->count += u.count;
				}
			};
			nlohmann::json rescued = nlohmann::json::array(), savedBy = nlohmann::json::array(), killed = nlohmann::json::array();
			double         fought = 0.0;
			for (const auto* p : a_group) {
				dealt += p->damageDealt;
				taken += p->damageTaken;
				healed += p->healingDone;
				kills += static_cast<int>(p->kills.size());
				unseen += a_b.UnseenKills(*p);
				sneaks += static_cast<int>(p->sneakHits.size());
				sneakDamage += a_b.SneakDamage(*p);
				close += CloseCalls(*p);
				merge(weapons, p->weapons);
				merge(spells, p->spells);
				merge(shouts, p->shouts);
				for (const auto k : p->kills) killed.push_back(FighterName(a_b, k));
				const double from = p->joinedAt >= 0.0 ? p->joinedAt : a_b.startedAt;
				const double to = p->dead && p->diedAt >= 0.0 ? p->diedAt : a_b.endedAt;
				fought += std::max(0.0, to - from);
				// saved from death's door: healing that came once they were near death or down
				for (const auto& [healer, heal] : p->healFrom) {
					if (heal.whileCritical <= 0.0f || healer == p->info.id) continue;
					savedBy.push_back(heal.source.empty() ? FighterName(a_b, healer) : F("stats.with", { { "name", FighterName(a_b, healer) }, { "what", heal.source } }));
				}
				for (const auto& q : a_b.participants) {
					if (&q == p || (!InParty(a_b, q) && !IsAlly(a_b, q))) continue;
					if (const auto it = q.healFrom.find(p->info.id); it != q.healFrom.end() && it->second.whileCritical > 0.0f) {
						rescued.push_back(it->second.source.empty() ? FighterName(a_b, q.info.id) : F("stats.with", { { "name", FighterName(a_b, q.info.id) }, { "what", it->second.source } }));
					}
				}
			}
			r["dealt"] = Round(dealt);
			r["taken"] = Round(taken);
			r["healed"] = Round(healed);
			r["kills"] = kills;
			r["unseen"] = unseen;
			r["sneak"] = sneaks;
			r["sneakDamage"] = Round(sneakDamage);
			r["close"] = close;
			r["weapon"] = MostOf(weapons);
			r["spell"] = MostOf(spells);
			nlohmann::json sh = nlohmann::json::array();
			for (const auto& s : shouts) sh.push_back(nlohmann::json::array({ s.name, s.count }));
			r["shouts"] = sh;
			r["rescued"] = rescued;
			r["savedBy"] = savedBy;
			r["killed"] = killed;
			if (first.info.summon) {
				const auto& last = *a_group.back();
				nlohmann::json s;
				s["by"] = first.info.master ? FighterName(a_b, first.info.master) : std::string();
				s["times"] = a_group.size();
				s["fought"] = DurationText(fought * a_rate);
				if (!last.dead) s["ended"] = T("stats.summon_stayed");
				else if (last.killer == 0) s["ended"] = T("stats.summon_vanished");
				else s["ended"] = F("stats.summon_killed", { { "name", FighterName(a_b, last.killer) } });
				r["summoned"] = s;
			}
			return r;
		}

		// one side's table: each fighter followed by their summons, one row per kind of summon; the player first
		nlohmann::json SideRows(const Battle& a_b, Side a_side, double a_rate)
		{
			std::vector<const Participant*>                                                          members;
			std::map<ActorId, std::vector<std::pair<std::string, std::vector<const Participant*>>>> summons;  // master -> name -> those called up
			for (const auto& p : a_b.participants) {
				if (!a_b.Involved(p) || a_b.EffectiveSide(p) != a_side) continue;
				if (p.info.summon) {
					auto& kinds = summons[p.info.master];
					auto  it = std::ranges::find_if(kinds, [&](const auto& k) { return k.first == p.info.name; });
					if (it == kinds.end()) kinds.push_back({ p.info.name, { &p } });
					else it->second.push_back(&p);
				} else {
					members.push_back(&p);
				}
			}
			std::ranges::stable_partition(members, [](const Participant* p) { return p->info.isPlayer; });
			nlohmann::json rows = nlohmann::json::array();
			const auto     addSummons = [&](ActorId a_master) {
				const auto it = summons.find(a_master);
				if (it == summons.end()) return;
				for (const auto& [name, group] : it->second) rows.push_back(Row(a_b, group, a_rate));
				summons.erase(it);
			};
			for (const auto* m : members) {
				rows.push_back(Row(a_b, { m }, a_rate));
				rows.back()["master"] = true;
				addSummons(m->info.id);
			}
			while (!summons.empty()) addSummons(summons.begin()->first);  // summoned by someone not on this side (or not known)
			return rows;
		}
	}

	std::vector<Listener> Listeners(const Battle& a_b)
	{
		std::vector<Listener> list;
		for (const auto side : { Side::kPlayer, Side::kAlly }) {
			const auto from = list.size();
			for (const auto& p : a_b.participants) {
				if (!p.info.summon && a_b.Involved(p) && a_b.EffectiveSide(p) == side && !p.info.name.empty()) list.push_back({ p.info.id, p.info.name, false, side == Side::kAlly });
			}
			std::stable_partition(list.begin() + from, list.end(), [&](const Listener& l) { const auto* p = a_b.Find(l.id); return p && p->info.isPlayer; });
		}
		return list;
	}

	nlohmann::json Of(const Battle& a_b, const std::string& a_day, const std::vector<Listener>& a_listeners, const NarrativeOptions& a_opt)
	{
		nlohmann::json j;
		j["id"] = a_b.id;
		j["place"] = a_b.location.empty() ? T("stats.no_place") : a_b.location;
		const double rate = GameRate(a_b, a_opt);
		const bool   clock = a_opt.gameTime && a_b.startedClock >= 0.0f && a_b.endedClock >= 0.0f;
		j["length"] = DurationText((a_b.endedAt - a_b.startedAt) * rate);
		if (clock) {
			const auto from = ClockText(a_b.startedClock), to = ClockText(a_b.endedClock);
			j["start"] = a_day.empty() ? from : F("stats.day_time", { { "day", a_day }, { "time", from } });
			j["when"] = a_day.empty() ? F("stats.when", { { "from", from }, { "to", to } }) : F("stats.when_day", { { "day", a_day }, { "from", from }, { "to", to } });
		} else {
			j["start"] = a_day;
			j["when"] = a_day;
		}
		j["clashes"] = a_b.clashes;

		// the party (the player first) and those who fought beside it, each followed by their summons
		j["party"] = SideRows(a_b, Side::kPlayer, rate);
		j["allies"] = SideRows(a_b, Side::kAlly, rate);

		// the enemies, in the order they joined
		nlohmann::json enemies = nlohmann::json::array();
		int            count = 0, killed = 0, vanished = 0;  // vanished: a summon dismissed, out of time or gone with its summoner
		for (const auto& p : a_b.participants) {
			if (!a_b.Involved(p) || a_b.EffectiveSide(p) != Side::kEnemy) continue;
			++count;
			nlohmann::json e;
			e["name"] = FighterName(a_b, p.info.id);
			if (p.dead && p.info.summon && p.killer == 0) {
				++vanished;
				e["fate"] = T("stats.fate_vanished");
			}
			else if (p.dead) {
				++killed;
				e["fate"] = p.killer ? F("stats.fate_killed", { { "name", FighterName(a_b, p.killer) } }) : T("stats.fate_died");
			} else e["fate"] = T("stats.fate_alive");
			e["state"] = p.dead ? "dead" : "alive";
			e["taken"] = Round(p.damageTaken);
			e["dealt"] = Round(p.damageDealt);
			ActorId top = 0;
			float   most = 0.0f;
			for (const auto& [by, amount] : p.damageFrom) {
				if (by != 0 && amount > most) most = amount, top = by;
			}
			e["top"] = top ? FighterName(a_b, top) : std::string();
			enemies.push_back(e);
		}
		j["enemies"] = enemies;
		j["enemyCount"] = F("stats.enemy_count", { { "count", std::to_string(count) }, { "killed", std::to_string(killed) } });

		// how it went
		const auto* player = std::ranges::find_if(a_b.participants, [](const Participant& p) { return p.info.isPlayer; }) != a_b.participants.end()
		                         ? &*std::ranges::find_if(a_b.participants, [](const Participant& p) { return p.info.isPlayer; })
		                         : nullptr;
		if (player && player->dead) {
			j["outcome"] = "lost";
			j["result"] = F("stats.result_fell", { { "name", player->info.name } });
		} else if (killed > 0 && killed + vanished == count) {
			j["outcome"] = "won";
			j["result"] = T("stats.result_all");
		} else {
			j["outcome"] = "off";
			j["result"] = killed == 0 ? T("stats.result_none") : F("stats.result_some", { { "killed", std::to_string(killed) }, { "count", std::to_string(count) } });
		}
		j["outcomeWord"] = T(j["outcome"] == "won" ? "stats.outcome_won" : j["outcome"] == "lost" ? "stats.outcome_lost" : "stats.outcome_off");

		// what each was told
		nlohmann::json told = nlohmann::json::array();
		for (const auto& l : a_listeners) {
			const auto s = BuildSummary(a_b, l.id, l.name, a_opt);
			if (!s.show) continue;
			nlohmann::json t;
			t["name"] = l.witness ? F("stats.told_witness", { { "name", l.name } }) : l.ally ? F("stats.told_ally", { { "name", l.name } }) : l.name;
			t["plain"] = l.name;
			t["kind"] = l.witness ? "witness" : l.ally ? "ally" : "party";
			nlohmann::json parts = nlohmann::json::array();
			if (!s.general.empty()) parts.push_back({ { "head", T("stats.told_battle") }, { "lines", s.general } });
			if (!s.personal.empty()) parts.push_back({ { "head", F("stats.told_self", { { "name", l.name } }) }, { "lines", s.personal } });
			if (!s.others.empty()) parts.push_back({ { "head", T("stats.told_others") }, { "lines", s.others } });
			t["parts"] = parts;
			told.push_back(t);
		}
		j["told"] = told;
		return j;
	}

	bool Undone(const Moment& a_battle, const Moment& a_loaded)
	{
		constexpr float kRounding = 0.002f;  // game hours are a float: about 7 game seconds, finer than it can tell late in a long game
		return a_battle.character != a_loaded.character || a_battle.gameHours > a_loaded.gameHours + kRounding;
	}

	nlohmann::json Labels()
	{
		nlohmann::json j;
		for (const auto& e : Text::Defaults()) {
			if (e.group != "Stats" || !e.key.starts_with("stats.")) continue;
			j[std::string(e.key.substr(6))] = Text::Get(e.key);
		}
		return j;
	}
}
