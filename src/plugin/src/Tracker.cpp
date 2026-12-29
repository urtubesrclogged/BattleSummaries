#include "Tracker.h"

#include "Core.h"
#include "Effects.h"
#include "Narrative.h"
#include "Perf.h"
#include "Settings.h"
#include "SkyrimNet.h"
#include "Stats.h"
#include "StatsPage.h"
#include "Text.h"

#include <nlohmann/json.hpp>

#include <Windows.h>

namespace BSM::Tracker
{
	namespace
	{
		using Clock = std::chrono::steady_clock;

		double RawNow()
		{
			static const auto start = Clock::now();
			return std::chrono::duration<double>(Clock::now() - start).count();
		}

		// The battle's clock stands still while the game does (a menu, the console, a loading screen): a battle's length
		// is told as a figure, and a minute spent in the inventory is not a minute of fighting.
		std::atomic<double> g_stoodStill{ 0.0 };
		double              g_lastRaw{ -1.0 };  // main thread

		double Now()
		{
			return RawNow() - g_stoodStill.load(std::memory_order_relaxed);
		}

		// ---- what the game reports, queued where it happens (any thread) ----
		struct Report
		{
			enum class Type
			{
				kCombat,    // a entered combat with b
				kDamage,    // a took amount from b; pct = a's health share afterwards
				kDeath,     // a died, killed by b
				kBleedout,  // a went down
				kEffect,    // magic effect `effect` from b took hold on a
				kLimb,      // a's body lost a limb (amount 2: the head), as another mod's script answered
				kSight,     // a was struck by b, one of the player's side, and could see them to the degree amount (0: not at all);
				            // effect: what b struck with (a weapon, a spell...)
				kCast       // a cast the spell `effect` (each word of a shout is a spell too)
			};
			Type       type;
			ActorId    a{ 0 };
			ActorId    b{ 0 };
			float      amount{ 0.0f };
			float      pct{ -1.0f };
			RE::FormID effect{ 0 };
			std::uint32_t flags{ 0 };  // kSight: the hit's own flags (a sneak attack among them)
			std::uintptr_t source{ 0 };  // kDamage: the hook's second argument as it came, never dereferenced there
			double     at{ 0.0 };
		};

		std::mutex          g_queueLock;  // held only to push or swap; never across a game call
		std::vector<Report> g_queue;
		std::atomic<bool>   g_installed{ false };
		std::atomic<bool>   g_battleOn{ false };  // magic-effect events are only worth queueing while one is

		void Push(Report a_r)
		{
			a_r.at = Now();
			std::scoped_lock l{ g_queueLock };
			if (g_queue.size() < 4096) g_queue.push_back(a_r);
			else Perf::queueDropped.fetch_add(1, std::memory_order_relaxed);
		}

		// ---- the model (main thread writes; the Papyrus thread reads a summary) ----
		std::mutex            g_lock;
		std::optional<Battle> g_current;
		std::deque<Battle>    g_history;  // newest first
		std::vector<Report>   g_heldSight;  // sight and cast records that came before their battle (Drain); main thread
		constexpr double      kHoldSight = 1.5;

		struct Extra  // what the tracker knows about a battle beyond the model
		{
			std::set<ActorId> witnesses;
			std::int64_t      number{ 0 };  // its permanent number: battle ids start again with each session
			bool              remembered{ false };
			bool              cutShort{ false };  // ended by a move: a fight where the player is now is another battle
			const void*       space{ nullptr };   // the world or interior it was fought in
			double            closedAt{ 0.0 };  // when the tracker let go of it; the battle's own end is its last blow, which is earlier
		};
		std::map<int, Extra> g_extra;

		struct Live
		{
			RE::ActorHandle handle;
			float           lastHealth{ -1.0f };
			float           damageSince{ 0.0f };
			float           pendingLoss{ 0.0f };  // health lost last tick that no damage report explained (yet)
			std::set<RE::FormID> injuriesSeen;    // injury effects found on them so far, the ones they came with included
			int             fightSamples{ 0 };       // times seen in combat and not fleeing while nobody had struck them yet
			double          fightSeenAt{ -1.0 };     // the first of those
			bool            fleeLogged{ false };
			bool            enteredUnstruck{ false };  // the game reported them entering combat before anyone had struck them
		};
		std::unordered_map<ActorId, Live> g_live;

		struct RecentHeal
		{
			ActorId     target, healer;
			std::string source;
			double      at;
		};
		std::vector<RecentHeal> g_recentHeals;

		// bodies to look at a moment after the death: severing a limb takes the game (or the mod doing it) a frame or two
		struct LimbCheck
		{
			ActorId id;
			double  at;
			int     tries;
		};
		std::vector<LimbCheck> g_limbChecks;
		double                 g_injuryScanAt{ 0.0 };

		// Where the battle is being fought, so the player being moved away from it (a teleport, a door, a death-alternative
		// mod carrying them to an inn) ends it there, and nobody at the new place is taken for a witness or a fighter.
		// Moved: into another world or interior, or farther in one tick than anyone runs or rides (the tick is 250 ms).
		constexpr float   kMoved = 4000.0f;
		const void*       g_siteSpace{ nullptr };
		RE::NiPoint3      g_sitePos{};
		// those who stood near the player at the battle site while it was fought
		std::set<ActorId> g_siteWitnesses;
		double            g_witnessScanAt{ 0.0 };

		// the world (or the interior) the player is in
		const void* SpaceOf(RE::PlayerCharacter* a_pc)
		{
			if (const auto* ws = a_pc->GetWorldspace()) return ws;
			return a_pc->GetParentCell();
		}

		double g_quiet{ 0.0 };
		// The party is still "in combat" after its battle closed (a follower chasing a deer): no new battle is begun from
		// that state alone, only from a blow, a death or someone newly entering combat with them.
		bool   g_stale{ false };
		bool   g_readSettings{ false };  // a battle began: have the SkyrimNet settings page read again, once out of the lock

		NarrativeOptions Opts()
		{
			const auto& cfg = Settings::Get();
			NarrativeOptions o;
			o.showNumbers = cfg.showNumbers;
			o.maxOthers = cfg.maxOthers;
			o.maxEffects = cfg.maxEffects;
			o.ignoreFriendlyFire = cfg.ignoreFriendlyFire;
			o.showShouts = cfg.showShouts;
			o.showMostUsed = cfg.showMostUsed;
			o.gameTime = cfg.gameTime;
			return o;
		}
		double g_lastBlow{ 0.0 };  // the last damage or death in the battle, or the last moment an enemy was still at it
		double g_lastTick{ 0.0 };
		int    g_nextId{ 1 };
		std::string g_lastMemory;

		constexpr std::size_t kHistory = 3;

		// ---- reading the game (main thread) ----
		float HealthOf(RE::Actor* a_actor) { return a_actor->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth); }

		float MaxHealthOf(RE::Actor* a_actor)
		{
			const float max = a_actor->AsActorValueOwner()->GetPermanentActorValue(RE::ActorValue::kHealth) +
							  a_actor->GetActorValueModifier(RE::ACTOR_VALUE_MODIFIER::kTemporary, RE::ActorValue::kHealth);
			return max > 1.0f ? max : 1.0f;
		}

		float HealthPct(RE::Actor* a_actor) { return std::clamp(HealthOf(a_actor) / MaxHealthOf(a_actor), 0.0f, 1.0f); }

		bool OnPlayerSide(RE::Actor* a_actor, RE::Actor* a_pc, ActorId* a_master = nullptr)
		{
			if (a_actor == a_pc || a_actor->IsPlayerTeammate()) return true;
			if (a_actor->IsCommandedActor()) {
				if (const auto boss = a_actor->GetCommandingActor()) {
					if (a_master) *a_master = boss->GetFormID();
					return boss.get() == a_pc || boss->IsPlayerTeammate();
				}
			}
			return false;
		}

		ActorInfo InfoOf(RE::Actor* a_actor, ActorId a_key = 0)
		{
			auto*     pc = RE::PlayerCharacter::GetSingleton();
			ActorInfo i;
			i.id = a_key ? a_key : a_actor->GetFormID();
			const char* n = a_actor->GetDisplayFullName();
			i.name = n ? n : "";
			while (!i.name.empty() && std::isspace(static_cast<unsigned char>(i.name.back()))) i.name.pop_back();  // name mods leave a trailing space
			if (i.name.empty()) {
				i.name = Text::Get("name.someone");
				i.unnamed = true;
			}
			i.isPlayer = a_actor == pc;
			i.maxHealth = MaxHealthOf(a_actor);
			i.healthPct = HealthPct(a_actor);
			if (OnPlayerSide(a_actor, pc, &i.master)) i.side = Side::kPlayer;
			else if (a_actor->IsHostileToActor(pc)) i.side = Side::kEnemy;
			else i.side = Side::kOther;
			// under a hold's law: citizens and guards have a crime faction, bandits and beasts have none
			i.lawful = i.side != Side::kPlayer && a_actor->GetCrimeFaction() != nullptr;
			// Would fight the player on sight, whether or not they had noticed them: read from their factions and nature,
			// which a blow does not change (the combat state it starts does, so it is no guide here).
			if (i.side != Side::kPlayer && pc) {
				const bool  enemy = a_actor->GetFactionReaction(pc) == RE::FIGHT_REACTION::kEnemy;
				const float aggression = a_actor->AsActorValueOwner()->GetActorValue(RE::ActorValue::kAggression);
				// a wolf's factions do not count the player an enemy, yet it attacks on sight (seen in play): one of no hold,
				// hostile to the player and set to attack counts too. A townsman struck in a brawl turns hostile as well, but
				// has a crime faction; a farmer or a deer has aggression 0.
				const bool  beast = !i.lawful && aggression >= 1.0f && a_actor->IsHostileToActor(pc);
				i.wouldFight = enemy || aggression >= 2.0f || beast;
			}
			// summoned or raised: commanded by someone, marked summoned by the game, or a creature made to be summoned
			i.summon = a_actor->IsCommandedActor() || a_actor->IsSummoned();
			if (!i.summon) {
				if (const auto* base = a_actor->GetActorBase(); base && base->IsSummonable()) i.summon = true;
			}
			return i;
		}

		RE::Actor* Lookup(ActorId a_id) { return a_id ? RE::TESForm::LookupByID<RE::Actor>(a_id) : nullptr; }

		// The game reuses the IDs of references it creates and frees: a dismissed summon's ID goes to the next summon (seen
		// in play: a flame atronach took the ID of the player's dead spectral wolf, and its death was lost as the wolf's).
		// When an ID whose fighter is dead in this battle turns up on a living actor, that actor is a new fighter, kept
		// under a key of its own; a raised corpse likewise. Key() maps a game ID to the fighter it means now.
		std::unordered_map<RE::FormID, ActorId> g_alias;
		ActorId                                 g_nextKey{ 0xFFFFFE00 };  // counting down; FakeRescue uses 0xFFFFFF01-02

		ActorId Key(RE::FormID a_id)
		{
			const auto it = g_alias.find(a_id);
			return it != g_alias.end() ? it->second : a_id;
		}

		bool Near(RE::Actor* a_actor)
		{
			auto* pc = RE::PlayerCharacter::GetSingleton();
			if (!a_actor || !pc) return false;
			if (a_actor == pc) return true;
			return a_actor->Is3DLoaded() && a_actor->GetPosition().GetDistance(pc->GetPosition()) <= Settings::Get().range;
		}

		std::string WhereNow()
		{
			auto* pc = RE::PlayerCharacter::GetSingleton();
			if (!pc) return {};
			if (auto* loc = pc->GetCurrentLocation()) {
				if (const char* n = loc->GetFullName(); n && *n) return n;
			}
			if (auto* cell = pc->GetParentCell()) {
				if (const char* n = cell->GetFullName(); n && *n) return n;
			}
			// open country has no named place, and the worldspace's own name ("Skyrim") says nothing; a smaller one
			// (Solstheim, a walled city) does
			if (auto* ws = pc->GetWorldspace()) {
				// (the mainland is recognised by its form, 0000003C: its name is translated in other languages)
				if (const char* n = ws->GetFullName(); n && *n) return ws->GetFormID() == 0x3C ? Text::Fill("battle.wilds", { { "place", n } }) : std::string(n);
			}
			return {};
		}

		float GameHours()
		{
			auto* cal = RE::Calendar::GetSingleton();
			return cal ? cal->GetHoursPassed() : 0.0f;
		}

		// The game clock at a moment of the battle's clock (Now()), a_at no later than now: game hours passed, and the hour of
		// the day. Both clocks stand still in a menu, so the seconds between are game seconds times the timescale.
		bool GameClockAt(double a_at, float& a_hoursPassed, float& a_clock)
		{
			auto* cal = RE::Calendar::GetSingleton();
			if (!cal) return false;
			const double back = std::max(0.0, Now() - a_at) * std::max(0.0f, cal->GetTimescale()) / 3600.0;
			a_hoursPassed = static_cast<float>(cal->GetHoursPassed() - back);
			a_clock = static_cast<float>(std::fmod(std::fmod(cal->GetHour() - back, 24.0) + 24.0, 24.0));
			return true;
		}

		// the caster and carrier of an effect currently on a_target, newest match first
		struct OnTarget
		{
			ActorId     caster{ 0 };
			std::string source;
			const RE::MagicItem* item{ nullptr };
			bool        found{ false };
			// what the effect is doing: a magnitude, its conditions met, not switched off; and for how long
			float       magnitude{ 0.0f };
			bool        inForce{ false };
			float       duration{ 0.0f };
		};

		class EffectFinder final : public RE::MagicTarget::ForEachActiveEffectVisitor
		{
		public:
			explicit EffectFinder(std::function<void(RE::ActiveEffect*)> a_fn) :
				fn(std::move(a_fn)) {}
			RE::BSContainer::ForEachResult Accept(RE::ActiveEffect* a_effect) override
			{
				if (a_effect) fn(a_effect);
				return RE::BSContainer::ForEachResult::kContinue;
			}
			std::function<void(RE::ActiveEffect*)> fn;
		};

		void ForEachEffect(RE::Actor* a_actor, std::function<void(RE::ActiveEffect*)> a_fn)
		{
			auto* mt = a_actor->AsMagicTarget();
			if (!mt) return;
			EffectFinder v{ std::move(a_fn) };
			mt->VisitEffects(v);
		}

		ActorId CasterOf(RE::ActiveEffect* a_ae)
		{
			const auto c = a_ae->caster.get();
			return c ? c->GetFormID() : 0;
		}

		// What carried an effect, by name, when it is something a fighter knowingly used: a spell they know, a power, a
		// shout, a potion, a poison, a scroll, an enchanted weapon or staff. Anything else is left unnamed: effects that a
		// perk or a script puts on a target behind the scenes carry names never meant to be read ("AnimalBleedAttack
		// Wolf Version" for a wolf's bite, seen in play), and when in doubt the summary says less.
		std::string SourceName(const RE::MagicItem* a_item, ActorId a_caster)
		{
			if (!a_item) return {};
			const char* n = a_item->GetFullName();
			if (!n || !*n) return {};
			using Type = RE::MagicSystem::SpellType;
			switch (a_item->GetSpellType()) {
			case Type::kSpell: {
				auto* caster = Lookup(a_caster);
				auto* spell = a_item->Is(RE::FormType::Spell) ? const_cast<RE::SpellItem*>(static_cast<const RE::SpellItem*>(a_item)) : nullptr;
				return caster && spell && caster->HasSpell(spell) ? std::string(n) : std::string();
			}
			case Type::kPower:
			case Type::kLesserPower:
			case Type::kVoicePower:
			case Type::kPoison:
			case Type::kPotion:
			case Type::kScroll:
			case Type::kStaffEnchantment:
			case Type::kEnchantment:
				return n;
			default:
				return {};
			}
		}

		// The effect event's caster is not always the one the effect itself names: a script or a perk can apply an effect
		// with the player as its source. The effect on the target is the engine's own record, so it is read first: the
		// one from a_caster when there is one, else the newest of that kind.
		OnTarget FindOnTarget(RE::Actor* a_target, const RE::EffectSetting* a_effect, ActorId a_caster)
		{
			OnTarget out;
			float    youngest = 1e9f;
			bool     named = false;  // out is a_caster's own
			ForEachEffect(a_target, [&](RE::ActiveEffect* ae) {
				if (ae->GetBaseObject() != a_effect) return;
				const auto caster = CasterOf(ae);
				const bool theirs = a_caster != 0 && caster == a_caster;
				if (named && !theirs) return;
				if (named == theirs && ae->elapsedSeconds >= youngest) return;
				named = theirs;
				youngest = ae->elapsedSeconds;
				out.caster = caster;
				out.item = ae->spell;
				out.found = true;
				out.magnitude = ae->magnitude;
				out.duration = ae->duration;
				out.inForce = ae->magnitude != 0.0f && ae->flags.none(RE::ActiveEffect::Flag::kInactive, RE::ActiveEffect::Flag::kDispelled) &&
							  ae->conditionStatus.get() != RE::ActiveEffect::ConditionStatus::kFalse;
			});
			out.source = SourceName(out.item, out.caster != 0 ? out.caster : a_caster);
			return out;
		}

		// ---- who came to fight (caller holds g_lock, main thread) ----
		// A lawful person killed without ever raising a weapon is told as "not actively engaged in combat". That must not
		// catch someone who had turned on the party and was cut down before the sword was out (a player's report: a
		// Dawnguard). The game's combat state alone does not tell them from a townsman running away, who is "in combat"
		// too; its combat controller does: it knows who is fleeing.
		// 1: in combat and standing their ground; -1: in combat but fleeing; 0: not in combat (or not known)
		int CombatIntent(RE::Actor* a_actor)
		{
			if (!a_actor || a_actor->IsDead() || !a_actor->IsInCombat()) return 0;
			const auto* cc = a_actor->GetActorRuntimeData().combatController;
			if (!cc || !cc->state) return 0;
			return cc->state->isFleeing ? -1 : 1;
		}

		void MarkCameToFight(Participant& a_p, const char* a_why)
		{
			if (a_p.cameToFight) return;
			a_p.cameToFight = true;
			SKSE::log::debug("Battle {}: {} ({:08X}) came to fight ({})", g_current->id, a_p.info.name, a_p.info.id, a_why);
		}

		// Counts only while nobody has struck them: what someone does after the first blow (flee, or fight back with a
		// weapon drawn) is read from that. Twice, a tick apart: a townsman's first instant in combat can come before the
		// game has decided he will run.
		void SampleIntent(RE::Actor* a_actor, Participant& a_p)
		{
			if (a_p.cameToFight || a_p.damageTaken > 0.0f || a_p.info.side == Side::kPlayer) return;
			auto&      live = g_live[a_p.info.id];
			const int  intent = CombatIntent(a_actor);
			const auto now = Now();
			if (intent < 0 && !live.fleeLogged) {
				live.fleeLogged = true;
				SKSE::log::debug("Battle {}: {} ({:08X}) is in combat but fleeing: not counted as coming to fight", g_current->id, a_p.info.name, a_p.info.id);
			}
			if (intent <= 0) return;
			++live.fightSamples;
			if (live.fightSeenAt < 0.0) live.fightSeenAt = now;
			// (two looks in the same tick, on joining and in the tick's own round, are one look)
			else if (now - live.fightSeenAt >= 0.2) MarkCameToFight(a_p, "in combat and not fleeing");
		}

		// ---- injuries from injury mods (caller holds g_lock, main thread) ----
		// Found by looking at the fighter's effects, not from the magic-effect event: Blade and Blunt's injuries are
		// abilities, which are added without one. a_joining: what they have now, they came with (unless it is seconds old:
		// a battle can begin with the very blow that injured them).
		void ScanInjuries(RE::Actor* a_actor, bool a_joining, double a_now)
		{
			const auto& cfg = Settings::Get();
			if (!g_current || !a_actor || !cfg.injuries) return;
			const auto id = Key(a_actor->GetFormID());
			auto&      live = g_live[id];
			ForEachEffect(a_actor, [&](RE::ActiveEffect* ae) {
				if (ae->flags.any(RE::ActiveEffect::Flag::kInactive, RE::ActiveEffect::Flag::kDispelled)) return;
				const auto* base = ae->GetBaseObject();
				if (!base) return;
				// an injury listed by what carries it (Follower Death Chance: a potion, its bandages' enchantment, an
				// ability; no keyword), or an effect carrying an injury keyword
				const int  listed = ae->spell ? Settings::InjurySource(ae->spell->GetFormID()) : 0;
				if (listed == 0 && !Effects::IsInjury(base)) return;
				if (!live.injuriesSeen.insert(listed ? ae->spell->GetFormID() : base->GetFormID()).second) return;
				const bool carried = a_joining && ae->elapsedSeconds > 2.0f;
				const auto name = listed ? Text::Get(listed == 1 ? "injury.minor" : listed == 3 ? "injury.lasting" : "injury.serious") : Effects::InjuryName(base, ae->spell);
				g_current->Injury(id, name, carried, a_now);
				SKSE::log::info("Battle {}: {:08X} {} {}", g_current->id, id, carried ? "came into it with" : "was injured:", name);
			});
		}

		// ---- beheadings and severed limbs (main thread) ----
		void Push(Report a_r);

		// the answer of DismemberingFramework.IsDismembered or NGDecapitations.IsDecapitated, given on the script thread
		class LimbAnswer final : public RE::BSScript::IStackCallbackFunctor
		{
		public:
			LimbAnswer(ActorId a_id, bool a_head) :
				id(a_id), head(a_head) {}
			void operator()(RE::BSScript::Variable a_result) override
			{
				if (a_result.IsBool() && a_result.GetBool()) Push({ Report::Type::kLimb, id, 0, head ? 2.0f : 1.0f });
			}
			bool CanSave() const override { return false; }
			void SetObject(const RE::BSTSmartPointer<RE::BSScript::Object>&) override {}

		private:
			ActorId id;
			bool    head;
		};

		bool DismemberingFrameworkLoaded()
		{
			static const bool loaded = [] {
				const bool on = ::GetModuleHandleW(L"DismemberingFramework.dll") != nullptr;
				SKSE::log::info("Dismembering Framework is {}", on ? "loaded: bodies are checked for severed limbs through its script" : "not loaded");
				return on;
			}();
			return loaded;
		}

		// Heads are not Dismembering Framework's business: its packs sever calves and forearms, and it leaves the head to
		// Next-Gen Decapitations (asked on two bodies in play: the framework answered "no head" for one this mod had beheaded).
		bool NextGenDecapitationsLoaded()
		{
			static const bool loaded = [] {
				const bool on = ::GetModuleHandleW(L"NextGenDecapitations.dll") != nullptr;
				SKSE::log::info("Next-Gen Decapitations is {}", on ? "loaded: bodies are checked for beheading through its script" : "not loaded: only the game's own beheadings are told");
				return on;
			}();
			return loaded;
		}

		// caller holds g_lock
		void RecordLimb(ActorId a_id, bool a_head)
		{
			const auto apply = [&](Battle& a_b) {
				auto* p = a_b.Find(Key(a_id));
				if (!p || !p->dead) return false;
				if (!p->dismembered || (a_head && !p->beheaded)) SKSE::log::info("Battle {}: {} ({:08X}) {}", a_b.id, p->info.name, a_id, a_head ? "was beheaded" : "lost a limb");
				a_b.Dismember(a_id, a_head);
				return true;
			};
			if (g_current && apply(*g_current)) return;
			for (auto& b : g_history) {
				if (apply(b)) return;
			}
		}

		// caller holds g_lock
		void CheckLimbs(double a_now)
		{
			if (g_limbChecks.empty()) return;
			std::vector<LimbCheck> later;
			for (auto& c : g_limbChecks) {
				if (a_now < c.at) {
					later.push_back(c);
					continue;
				}
				auto* actor = Lookup(c.id);
				if (!actor || !actor->IsDead()) continue;
				// the game's own record of severed body parts; part 1 is the head
				if (const auto* limbs = actor->extraList.GetByType<RE::ExtraDismemberedLimbs>(); limbs && limbs->limbs != 0) {
					RecordLimb(c.id, (limbs->limbs & (1u << 1)) != 0);
				}
				if (auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton()) {
					if (DismemberingFrameworkLoaded()) {
						RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> any{ new LimbAnswer(c.id, false) };
						vm->DispatchStaticCall("DismemberingFramework", "IsDismembered", RE::MakeFunctionArguments(static_cast<RE::Actor*>(actor)), any);
					}
					if (NextGenDecapitationsLoaded()) {
						RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> head{ new LimbAnswer(c.id, true) };
						vm->DispatchStaticCall("NGDecapitations", "IsDecapitated", RE::MakeFunctionArguments(static_cast<RE::Actor*>(actor)), head);
					}
				}
				if (++c.tries < 2) {
					c.at = a_now + 3.0;  // once more: a limb can come off a moment after the death
					later.push_back(c);
				}
			}
			g_limbChecks.swap(later);
		}

		void WatchBody(ActorId a_id, double a_now)
		{
			if (!Settings::Get().dismemberment) return;
			if (std::ranges::any_of(g_limbChecks, [&](const LimbCheck& c) { return c.id == a_id; })) return;
			if (g_limbChecks.size() < 256) g_limbChecks.push_back({ a_id, a_now + 1.0, 0 });
		}

		// ---- the battle's lifecycle (caller holds g_lock, main thread) ----
		void Begin(double a_now)
		{
			const auto& cfg = Settings::Get();
			auto* pc = RE::PlayerCharacter::GetSingleton();
			if (pc) {
				g_siteSpace = SpaceOf(pc);
				g_sitePos = pc->GetPosition();
			}
			g_witnessScanAt = 0.0;
			// The fight flared up again within the wind-down, where it was: the same battle, one more clash. Never across a move,
			// nor once the player has gone into another world or interior.
			const auto* last = g_history.empty() ? nullptr : &g_extra[g_history.front().id];
			if (last && !last->cutShort && !last->remembered && last->space == g_siteSpace && a_now - last->closedAt <= cfg.mergeGapSeconds) {
				g_current = std::move(g_history.front());  // the fight flared up again: same battle
				g_history.pop_front();
				++g_current->clashes;
				g_current->endedAt = -1.0;
				SKSE::log::info("Battle {} resumed: clash {}", g_current->id, g_current->clashes);
			} else {
				g_current.emplace();
				g_current->id = g_nextId++;
				g_current->startedAt = a_now;
				GameClockAt(a_now, g_current->startedGameHours, g_current->startedClock);
				g_current->location = WhereNow();
				g_current->nearDeathPct = cfg.nearDeathPct;
				g_current->omitBystanders = !cfg.mentionBystanders;
				g_current->trackSight = true;
				g_live.clear();
				g_recentHeals.clear();
				g_alias.clear();
				g_siteWitnesses.clear();
				SKSE::log::info("Battle {} began at '{}'", g_current->id, g_current->location);
				g_readSettings = true;
			}
			g_quiet = 0.0;
			g_lastBlow = a_now;
			g_battleOn = true;
		}

		Participant* Join(RE::Actor* a_actor)
		{
			if (!g_current || !a_actor) return nullptr;
			const auto fid = a_actor->GetFormID();
			ActorId    key = Key(fid);
			if (const auto* was = g_current->Find(key); was && was->dead && !a_actor->IsDead()) {
				// a resurrection (Shades of Mortality), or the ID reused for someone new: logged, to tell which a mod does
				const auto old = g_live[key].handle.get();
				SKSE::log::info("Battle {}: {} ({:08X}) is alive again after dying in this battle ({}, {})", g_current->id, was->info.name, fid,
					old && old.get() == a_actor ? "the same actor" : "another actor", a_actor->IsCommandedActor() ? "commanded" : "not commanded");
				key = g_nextKey--;  // a living actor under a dead fighter's ID: someone new
				g_alias[fid] = key;
				SKSE::log::debug("Battle {}: {:08X} is a new fighter under the ID of {} (dead): kept as {:08X}", g_current->id, fid, was->info.name, key);
			}
			const bool known = g_current->Find(key) != nullptr;
			auto&      p = g_current->Join(InfoOf(a_actor, key));
			auto&      live = g_live[p.info.id];
			if (!known) {
				live.handle = a_actor->CreateRefHandle();
				live.lastHealth = HealthOf(a_actor);
				live.damageSince = 0.0f;
				live.pendingLoss = 0.0f;
				SKSE::log::debug("Battle {}: {} ({:08X}) joined, side {}{}{}{}", g_current->id, p.info.name, p.info.id, static_cast<int>(p.info.side),
					p.info.wouldFight ? ", would fight the player" : "", p.info.lawful ? ", lawful" : "",
					p.info.summon ? std::format(", summoned (master {:08X})", p.info.master) : std::string());
				ScanInjuries(a_actor, true, Now());
				auto* joined = g_current->Find(key);
				if (joined) {
					joined->joinedAt = Now();
					SampleIntent(a_actor, *joined);
				}
				return joined;
			}
			return &p;
		}

		// everyone alive near the player now, as a witness of the battle being fought here
		void ScanWitnesses()
		{
			auto* pl = RE::ProcessLists::GetSingleton();
			auto* pc = RE::PlayerCharacter::GetSingleton();
			if (!pl || !pc) return;
			// the player's side as it stands, to ask each one about: who has seen them is told their names (Battle::Saw)
			std::vector<std::pair<ActorId, RE::Actor*>> party;
			if (g_current) {
				for (const auto& p : g_current->participants) {
					if (p.info.side != Side::kPlayer || p.info.summon || p.dead) continue;
					const auto lk = g_live.find(p.info.id);
					if (auto* a = p.info.isPlayer ? pc : lk != g_live.end() ? lk->second.handle.get().get() : Lookup(p.info.id)) party.emplace_back(p.info.id, a);
				}
			}
			for (auto& h : pl->highActorHandles) {
				const auto a = h.get();
				if (!a || a->IsDead() || a->GetPosition().GetDistance(pc->GetPosition()) > Settings::Get().witnessRange) continue;
				// a follower near is in the party's battle, whether or not they struck a blow: the party always knows (a stealth
				// archer's kills ended it before Ghrulek drew a weapon, and he was told as an onlooker who didn't see by whom)
				if (g_current && a->IsPlayerTeammate() && !g_current->Find(Key(a->GetFormID()))) {
					if (const auto* p = Join(a.get())) SKSE::log::info("Battle {}: {} is with the party, near though not fighting", g_current->id, p->info.name);
				}
				g_siteWitnesses.insert(a->GetFormID());
				const ActorId viewer = Key(a->GetFormID());
				for (const auto& [id, member] : party) {
					if (member == a.get() || g_current->SawThem(viewer, id)) continue;
					if (const auto level = a->RequestDetectionLevel(member); level > 0) {
						g_current->Saw(viewer, id, Now());
						SKSE::log::debug("sight: {} ({:08X}) detected {:08X} at {:.1f}s (level {})", a->GetName(), a->GetFormID(), id, Now() - g_current->startedAt, level);
					}
				}
			}
		}

		// A number no battle has had before, in any session: the seconds since 1970, and always one up from the last.
		std::int64_t NewNumber()
		{
			static std::int64_t last = 0;
			last = std::max(last + 1, std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
			return last;
		}

		// The battle as the stats page shows it (Magelight UI only): figures, and what each of the party, each ally (and one who only
		// watched) was told.
		void RecordStats(const Battle& a_b, const Extra& a_extra)
		{
			if (!StatsPage::Available()) return;
			auto listeners = Stats::Listeners(a_b);
			// and every one who only watched: near, fought on no side and alive at its end (by name)
			std::vector<Stats::Listener> watched;
			for (const auto id : a_extra.witnesses) {
				const auto key = Key(id);
				if (const auto* p = a_b.Find(key); p && a_b.Involved(*p)) continue;
				auto* a = Lookup(id);
				const char* n = a ? a->GetDisplayFullName() : nullptr;
				if (!n || !*n || a->IsPlayerRef() || a->IsDead()) continue;
				if (const auto* base = a->GetActorBase(); a->IsCommandedActor() || a->IsSummoned() || (base && base->IsSummonable())) continue;  // a summon tells nobody
				watched.push_back({ key, std::string(n), true });
			}
			std::ranges::stable_sort(watched, {}, &Stats::Listener::name);
			listeners.insert(listeners.end(), watched.begin(), watched.end());
			std::string day;
			if (auto* cal = RE::Calendar::GetSingleton(); cal && a_b.startedClock >= 0.0f) day = cal->GetDayName();
			// not endedGameHours: that is after the wind-down, and a save made in between has the fight behind it
			float hours = a_b.endedGameHours, clock = 0.0f;
			GameClockAt(a_b.endedAt, hours, clock);
			StatsPage::Record(a_b.id, a_extra.number, hours, Stats::Of(a_b, day, listeners, Opts()));
		}

		void End(double a_foughtUntil)
		{
			if (!g_current) return;
			auto& b = *g_current;
			// an alarm where nothing happened (combat state with no blow struck and nobody dead) is not a battle
			const bool blows = std::ranges::any_of(b.participants, [](const Participant& p) { return p.damageTaken > 0.0f || p.dead; });
			// (with no enemies it is still a battle when an innocent was cut down)
			const bool murder = !b.omitBystanders && std::ranges::any_of(b.participants, [&](const Participant& p) { return p.dead && b.Innocent(p); });
			if (b.participants.size() < 2 || !blows || (b.Count(Side::kEnemy) == 0 && !murder)) {
				SKSE::log::info("Battle {} came to nothing ({} participants); forgotten", b.id, b.participants.size());
				g_stale = true;
				g_current.reset();
			g_battleOn = false;
				g_quiet = 0.0;
				return;
			}
			// one last look for injuries, before the account is written
			for (std::size_t i = 0; i < b.participants.size(); ++i) {
				if (b.participants[i].dead) continue;
				if (const auto ref = g_live[b.participants[i].info.id].handle.get()) ScanInjuries(ref.get(), false, Now());
			}
			b.endedAt = std::max(a_foughtUntil, b.startedAt);
			b.endedGameHours = GameHours();
			if (float hours = 0.0f, clock = 0.0f; b.startedClock >= 0.0f && GameClockAt(b.endedAt, hours, clock)) b.endedClock = clock;
			for (auto& p : b.participants) p.isDown = false;

			auto& extra = g_extra[b.id];
			if (!extra.number) extra.number = NewNumber();  // a battle that flares up again keeps the one it has
			extra.closedAt = Now();
			extra.cutShort = b.cutShort;
			extra.space = g_siteSpace;
			g_stale = true;
			// those who stood near while it was fought; after a move, nobody where the player is now
			if (!b.cutShort) ScanWitnesses();
			extra.witnesses = std::move(g_siteWitnesses);
			g_siteWitnesses.clear();
			const NarrativeOptions opt = Opts();
			g_lastMemory = BuildMemory(b, opt);
			SKSE::log::info("Battle {} ended after {:.0f}s, {} participants, {} witnesses: {}", b.id, b.endedAt - b.startedAt, b.participants.size(),
				extra.witnesses.size(), g_lastMemory);

			RecordStats(b, extra);
			g_history.push_front(std::move(b));
			g_current.reset();
			g_battleOn = false;
			while (g_history.size() > kHistory) {
				g_extra.erase(g_history.back().id);
				g_history.pop_back();
			}
			g_quiet = 0.0;
		}

		// ---- working through the reports (caller holds g_lock, main thread) ----
		bool InBattle(RE::Actor* a_actor) { return g_current && a_actor && g_current->Find(Key(a_actor->GetFormID())) != nullptr; }

		// The shout whose word a_spell is: every shout's words, looked up once (main thread, after the game data loaded).
		const RE::TESShout* ShoutOf(const RE::SpellItem* a_spell)
		{
			static std::unordered_map<RE::FormID, const RE::TESShout*> words;
			static bool                                               built = false;
			if (!built) {
				built = true;
				std::size_t shouts = 0;
				if (auto* dh = RE::TESDataHandler::GetSingleton()) {
					for (const auto* shout : dh->GetFormArray<RE::TESShout>()) {
						if (!shout) continue;
						++shouts;
						for (const auto& v : shout->variations) {
							if (v.spell) words.emplace(v.spell->GetFormID(), shout);
						}
					}
				}
				SKSE::log::info("Shouts: {} words of {} shouts known", words.size(), shouts);
			}
			const auto it = words.find(a_spell->GetFormID());
			return it != words.end() ? it->second : nullptr;
		}

		// A newcomer belongs to the battle when they are on the player's side, or the one they are fighting is on the
		// player's side or has fought the player's side in this battle. Bystanders' quarrels with each other (a hunter and
		// his deer, a wolf and a mudcrab) stay out of it.
		bool Belongs(RE::Actor* a_new, RE::Actor* a_other, RE::Actor* a_pc)
		{
			if (!a_new || !Near(a_new)) return false;
			if (OnPlayerSide(a_new, a_pc)) return true;
			if (!a_other || a_other == a_new) return false;
			if (OnPlayerSide(a_other, a_pc)) return true;
			if (!g_current) return false;
			// ...and only when that one has itself fought the player's side: otherwise every predator near a fight drags
			// in its prey, and their prey's attackers, until the whole valley is "the battle" (seen on a creature-heavy list)
			const auto* p = g_current->Find(Key(a_other->GetFormID()));
			return p && p->engaged;
		}

		// refreshes those already in, admits those who belong
		void JoinPair(RE::Actor* a_a, RE::Actor* a_b, RE::Actor* a_pc)
		{
			const bool a = a_a && (InBattle(a_a) || Belongs(a_a, a_b, a_pc));
			const bool b = a_b && (InBattle(a_b) || Belongs(a_b, a_a, a_pc));
			if (a) Join(a_a);
			if (b) Join(a_b);
		}

		bool PlayerSideInvolved(RE::Actor* a_a, RE::Actor* a_b, RE::Actor* a_pc)
		{
			return (a_a && Near(a_a) && OnPlayerSide(a_a, a_pc)) || (a_b && Near(a_b) && OnPlayerSide(a_b, a_pc));
		}

		// Could an effect that names the player be the player's doing? Yes once they have fought in this battle (struck
		// or been struck, killed, cast something harmful), while a weapon or a spell is readied, or when it came from a
		// shout or a power, which need neither. A player who only stood watching casts nothing: what names them then is
		// a script's or a perk's (reported by a player: "drained of life by" them while they did nothing).
		bool PlayerCouldHaveDoneIt(RE::PlayerCharacter* a_pc, const RE::MagicItem* a_item)
		{
			if (const auto* p = g_current->Find(Key(a_pc->GetFormID())); p && (p->engaged || p->damageDealt > 0.0f)) return true;
			if (a_pc->AsActorState()->IsWeaponDrawn()) return true;
			if (!a_item) return false;
			using Type = RE::MagicSystem::SpellType;
			const auto type = a_item->GetSpellType();
			return type == Type::kPower || type == Type::kLesserPower || type == Type::kVoicePower;
		}

		// The actor a damage report's raw source value points at, found by comparing it with the actors that exist: the
		// value itself is never read through. nullptr when it is no actor we know (a furniture reference, a number).
		// The actors are listed once per batch of reports (Drain clears the list), not once per report.
		std::unordered_map<std::uintptr_t, RE::Actor*> g_known;
		bool                                           g_knownListed{ false };

		RE::Actor* ResolveSource(std::uintptr_t a_source, RE::Actor* a_pc)
		{
			if (a_source == 0) return nullptr;
			if (!g_knownListed) {
				g_knownListed = true;
				g_known.clear();
				g_known.emplace(reinterpret_cast<std::uintptr_t>(a_pc), a_pc);
				if (auto* pl = RE::ProcessLists::GetSingleton()) {
					for (auto& h : pl->highActorHandles) {
						if (const auto ref = h.get()) g_known.emplace(reinterpret_cast<std::uintptr_t>(ref.get()), ref.get());
					}
				}
				for (auto& [id, live] : g_live) {
					if (const auto ref = live.handle.get()) g_known.emplace(reinterpret_cast<std::uintptr_t>(ref.get()), ref.get());
				}
			}
			const auto it = g_known.find(a_source);
			return it != g_known.end() ? it->second : nullptr;
		}

		void Handle(const Report& a_r)
		{
			if (a_r.type == Report::Type::kLimb) {
				RecordLimb(Key(a_r.a), a_r.amount > 1.5f);
				return;
			}
			if (a_r.type == Report::Type::kSight) {
				if (!g_current) return;
				if (a_r.amount > 0.0f) {
					if (g_current->Saw(Key(a_r.a), Key(a_r.b), a_r.at))
						SKSE::log::debug("sight: {:08X} saw {:08X} strike them at {:.1f}s (level {:.0f})", a_r.a, a_r.b, a_r.at - g_current->startedAt, a_r.amount);
				} else if (!g_current->SawThem(Key(a_r.a), Key(a_r.b))) {
					SKSE::log::debug("sight: {:08X} was struck by {:08X} without seeing them, at {:.1f}s", a_r.a, a_r.b, a_r.at - g_current->startedAt);
				}
				// a sneak attack, for the stats page (kept only with Magelight UI)
				if ((a_r.flags & static_cast<std::uint32_t>(RE::TESHitEvent::Flag::kSneakAttack)) && StatsPage::Available()) {
					g_current->SneakAttack(Key(a_r.b), Key(a_r.a), a_r.at);
					SKSE::log::debug("sneak: {:08X} landed a sneak attack on {:08X}", a_r.b, a_r.a);
				}
				// the blow's weapon, for the party's most used (a spell's hit is counted as its cast instead)
				if (auto* weapon = RE::TESForm::LookupByID<RE::TESObjectWEAP>(a_r.effect); weapon && g_current->Find(Key(a_r.b))) {
					if (const char* n = weapon->GetName(); n && *n) {
						g_current->Used(Key(a_r.b), n, false, a_r.at);
						SKSE::log::debug("use: {:08X} struck {:08X} with {}", a_r.b, a_r.a, n);
					}
				}
				return;
			}
			if (a_r.type == Report::Type::kCast) {
				if (!g_current) return;
				auto*       spell = RE::TESForm::LookupByID<RE::SpellItem>(a_r.effect);
				const auto* p = g_current->Find(Key(a_r.a));
				if (!spell || !p) return;
				const auto type = spell->GetSpellType();
				if (type == RE::MagicSystem::SpellType::kVoicePower) {
					// told by the shout's own name ("Unrelenting Force"); a voice power no shout holds, by its own
					const auto* shout = ShoutOf(spell);
					const char* n = shout ? shout->GetFullName() : nullptr;
					if (!n || !*n) n = spell->GetFullName();
					SKSE::log::debug("shout: {} ({:08X}) shouted '{}' [spell {:08X}, shout {:08X}] at {:.1f}s", p->info.name, a_r.a, n ? n : "", a_r.effect,
						shout ? shout->GetFormID() : 0, a_r.at - g_current->startedAt);
					if (n && *n) g_current->Shouted(p->info.id, n, a_r.at);
				} else if (type == RE::MagicSystem::SpellType::kSpell && p->info.side == Side::kPlayer) {
					if (const char* n = spell->GetFullName(); n && *n) {
						g_current->Used(p->info.id, n, true, a_r.at);
						SKSE::log::debug("use: {} ({:08X}) cast {} [{:08X}]", p->info.name, a_r.a, n, a_r.effect);
					}
				}
				return;
			}
			auto* pc = RE::PlayerCharacter::GetSingleton();
			auto* a = Lookup(a_r.a);
			auto* b = Lookup(a_r.b);
			if (!pc || !a) return;
			ActorId attacker = a_r.b;
			if (a_r.type == Report::Type::kDamage) {
				b = ResolveSource(a_r.source, pc);
				// a source that is no actor: for the player this is the furniture check, not a blow at all; for anyone else
				// it is damage from something that is not an actor, so nobody's blow
				if (!b && a_r.source != 0 && a == pc) return;
				attacker = b ? b->GetFormID() : 0;
			}

			switch (a_r.type) {
			case Report::Type::kCombat:
				if (!g_current) {
					if (!PlayerSideInvolved(a, b, pc)) return;  // a battle is something the player's side is in
					Begin(a_r.at);
				}
				JoinPair(a, b, pc);
				if (auto* p = g_current->Find(Key(a_r.a)); p && p->damageTaken <= 0.0f && !p->dead) g_live[p->info.id].enteredUnstruck = true;
				break;

			case Report::Type::kDamage: {
				if (!g_current) {
					// one begins when a fighter strikes or is struck, not for a fall or a trap
					if (!b || b == a || !PlayerSideInvolved(a, b, pc)) return;
					Begin(a_r.at);
				}
				JoinPair(a, b, pc);
				if (!InBattle(a)) return;
				g_current->Damage(Key(a_r.a), Key(attacker), a_r.amount, a_r.pct, a_r.at);
				g_live[Key(a_r.a)].damageSince += a_r.amount;
				g_quiet = 0.0;
				g_lastBlow = a_r.at;
				SKSE::log::debug("damage: {:08X} took {:.1f} from {:08X}, health now {:.0f}%", a_r.a, a_r.amount, attacker, a_r.pct * 100.0f);
				break;
			}

			case Report::Type::kDeath:
				if (!g_current) {
					if (!PlayerSideInvolved(a, b, pc)) return;
					Begin(a_r.at);  // a kill out of nowhere (a sneak attack) is still a fight
				}
				JoinPair(a, b, pc);
				if (!InBattle(a)) return;
				// Cut down within moments of turning on the party, before two looks could confirm it: go by their nature. One
				// the game has set to attack on sight came to fight; a townsman who had only just been startled did not.
				if (auto* v = g_current->Find(Key(a_r.a)); v && !v->dead && !v->cameToFight && v->info.side != Side::kPlayer) {
					const auto& live = g_live[v->info.id];
					if ((live.enteredUnstruck || live.fightSamples > 0) && a->AsActorValueOwner()->GetActorValue(RE::ActorValue::kAggression) >= 1.0f) {
						MarkCameToFight(*v, "entered combat unstruck, aggressive by nature");
					}
				}
				// who saw it done: asked at the kill, not up to a second later (a witness who looked only afterwards, at the one
				// standing over the body, did not see who made it)
				if (const auto* k = g_current->Find(Key(a_r.b)); k && k->info.side == Side::kPlayer) ScanWitnesses();
				g_current->Death(Key(a_r.a), Key(a_r.b), a_r.at);
				// with what: the spell the killer's harmful magic came from just before, else the weapon in the killer's hand
				if (auto* v = g_current->Find(Key(a_r.a)); v && v->dead && v->killer != 0 && v->killedWith.empty()) {
					v->killedWith = g_current->RecentSpell(v->info.id, v->killer, a_r.at, 1.5);
					if (v->killedWith.empty()) {
						const auto lk = g_live.find(v->killer);
						if (auto* k = lk != g_live.end() ? lk->second.handle.get().get() : Lookup(v->killer)) {
							if (auto* held = k->GetEquippedObject(false); held && held->Is(RE::FormType::Weapon)) {
								if (const char* n = held->GetName(); n && *n) v->killedWith = n;
							}
						}
					}
					SKSE::log::debug("death: {:08X} was killed with '{}'", a_r.a, v->killedWith);
				}
				WatchBody(a_r.a, a_r.at);
				g_quiet = 0.0;
				g_lastBlow = a_r.at;
				SKSE::log::debug("death: {:08X} killed by {:08X}", a_r.a, a_r.b);
				break;

			case Report::Type::kBleedout:
				if (!g_current || !(InBattle(a) || Belongs(a, nullptr, pc))) return;
				Join(a);
				g_current->Down(Key(a_r.a), a_r.at);
				SKSE::log::debug("bleedout: {:08X} went down", a_r.a);
				break;

			case Report::Type::kEffect: {
				if (!g_current) return;
				if (!InBattle(a) && !Belongs(a, b, pc)) return;
				// what a corpse gives off (other mods' shock, frost and fire effects on the dead) is not its caster's doing
				if (b && b != a && b->IsDead()) return;
				auto* effect = RE::TESForm::LookupByID<RE::EffectSetting>(a_r.effect);
				if (!effect) return;
				if (Effects::IsInjury(effect)) return;  // told as an injury (ScanInjuries), not as magic someone cast
				auto on = FindOnTarget(a, effect, a_r.b);
				// whose it is: the caster the effect on the target names, else the event's; the player only when it can be
				// the player's doing, else nobody's (and then what carried it is nobody's to name either)
				ActorId by = on.caster != 0 ? on.caster : a_r.b;
				if (by == pc->GetFormID() && a != pc && !PlayerCouldHaveDoneIt(pc, on.item)) {
					by = 0;
					on.source.clear();
				}
				if (by != a_r.b) {
					b = Lookup(by);
					if (b && b != a && b->IsDead()) return;
				}
				// a potion drunk or a poison landed: counted whatever its effects are (many are told as nothing else)
				if (on.item && (on.item->GetSpellType() == RE::MagicSystem::SpellType::kPotion || on.item->GetSpellType() == RE::MagicSystem::SpellType::kPoison)) {
					const auto* alch = on.item->As<RE::AlchemyItem>();
					const bool  poison = on.item->GetSpellType() == RE::MagicSystem::SpellType::kPoison || (alch && alch->IsPoison());
					const char* name = on.item->GetFullName();
					if (name && *name && !(alch && alch->IsFood())) {
						// a potion is its drinker's; a poison is its user's, the one who struck with it
						RE::Actor* user = poison ? b : a;
						if (user && user != (poison ? a : nullptr) && InBattle(user)) {
							g_current->UsedItem(Key(user->GetFormID()), name, poison, a_r.at);
							SKSE::log::debug("item: {:08X} {} {}", user->GetFormID(), poison ? "used poison" : "drank", name);
						}
					}
				}
				const auto kind = Effects::Classify(effect, on.item, b == a);
				if (!kind) return;
				// harm someone does to themself is their own spell's price or another mod's bookkeeping, not the battle's
				if (kind->hostile && b == a) return;
				JoinPair(a, b, pc);
				if (!InBattle(a)) return;
				// A damage effect counts only for the health it took (Battle::Landed): read here whether it is doing anything at
				// all. One no longer on the target (an instant effect, done) is left to the damage reports alone.
				EffectFacts facts;
				facts.spell = on.item ? on.item->GetFormID() : 0;
				facts.damage = kind->damage;
				facts.inForce = !on.found || on.inForce;
				facts.lasts = on.found ? on.duration : 0.0f;
				SKSE::log::debug("effect: {:08X} {} by {:08X} ({}){} [effect {:08X}, event's caster {:08X}{}]", a_r.a, kind->label, by, on.source,
					kind->heal ? " [heal]" : "", a_r.effect, a_r.b,
					!kind->damage ? std::string() :
					!on.found     ? std::string(", damage effect no longer on the target") :
									std::format(", damage effect, magnitude {:.1f}, {:.1f}s, {}", on.magnitude, on.duration, on.inForce ? "in force" : "doing nothing"));
				// no caster: a potion heals its drinker; a hostile effect from nobody is a trap or a hazard
				if (kind->heal) g_recentHeals.push_back({ Key(a_r.a), b ? by : a_r.a, on.source, a_r.at });  // target by key, healer by game ID
				else g_current->Effect(Key(a_r.a), Key(by), kind->label, on.source, kind->hostile, a_r.at, facts);
				break;
			}
			}
		}

		void Drain()
		{
			std::vector<Report> reports;
			{
				std::scoped_lock l{ g_queueLock };
				reports.swap(g_queue);
			}
			if (reports.size() > Perf::queueHigh.load(std::memory_order_relaxed)) Perf::queueHigh = reports.size();
			g_knownListed = false;
			// what the one struck could see is filed last: it can come in ahead of the blow that begins or resumes the battle,
			// and was lost (a bandit killed a moment after the fight before had ended). Each carries its own time.
			// With no battle yet it is held a moment for the next pass: a sneak kill's blow can come in a pass before the
			// death that begins the battle (Ra'Desi).
			std::vector<Report> sight;
			sight.swap(g_heldSight);
			for (const auto& r : reports) {
				if (r.type == Report::Type::kSight || r.type == Report::Type::kCast) sight.push_back(r);
				else Handle(r);
			}
			const double now = Now();
			for (const auto& r : sight) {
				if (g_current) Handle(r);
				else if (now - r.at <= kHoldSight) g_heldSight.push_back(r);
			}
			g_known.clear();
			g_knownListed = false;
		}

		// who is healing a_actor right now: restore-health effects on them, and ones that landed in the last moments
		std::vector<std::pair<ActorId, std::string>> HealersOf(RE::Actor* a_actor, double a_now)
		{
			std::vector<std::pair<ActorId, std::string>> out;
			const auto id = a_actor->GetFormID();  // game IDs here; the caller credits by Key()
			const auto key = Key(id);
			const auto add = [&](ActorId a_healer, const std::string& a_source) {
				if (a_healer == 0) a_healer = id;
				if (std::ranges::find_if(out, [&](const auto& h) { return h.first == a_healer; }) == out.end()) out.emplace_back(a_healer, a_source);
			};
			ForEachEffect(a_actor, [&](RE::ActiveEffect* ae) {
				if (ae->flags.any(RE::ActiveEffect::Flag::kInactive, RE::ActiveEffect::Flag::kDispelled)) return;
				const auto* base = ae->GetBaseObject();
				if (Effects::RestoresHealth(base)) add(CasterOf(ae), SourceName(ae->spell, CasterOf(ae) != 0 ? CasterOf(ae) : id));
			});
			for (const auto& h : g_recentHeals) {
				if (h.target == key && a_now - h.at <= 1.5) add(h.healer, h.source);
			}
			return out;
		}

		// The remembered event, posted once a battle is final: the wind-down (fMergeGapSeconds) has run out with no more
		// fighting, so all its clashes are in one event. SkyrimNet files an event where the player is when it is posted, and
		// everyone near them then has it in their history as if they had been there; so it is posted only while the player
		// is still in the world or interior it was fought in. Gone through a door, or moved away mid-fight (cut short): not
		// posted. Its fighters still get the summary.
		std::vector<std::pair<std::int64_t, std::string>> DueMemories(double a_now)
		{
			std::vector<std::pair<std::int64_t, std::string>> out;
			const auto&              cfg = Settings::Get();
			auto*                    pc = RE::PlayerCharacter::GetSingleton();
			for (auto& b : g_history) {
				auto& extra = g_extra[b.id];
				if (extra.remembered) continue;
				const bool away = b.cutShort || !pc || SpaceOf(pc) != extra.space;
				if (!away && a_now - extra.closedAt <= cfg.mergeGapSeconds) continue;  // still winding down: it may go on
				extra.remembered = true;
				if (!cfg.rememberEvent) continue;
				if (away) {
					SKSE::log::info("Battle {}: not remembered as an event (the player {}: it would be filed where they are now)", b.id,
						b.cutShort ? "was moved away mid-fight" : "left the place before it was final");
					continue;
				}
				if (Significant(b, cfg.minStrength, cfg.minSeconds)) out.emplace_back(extra.number, BuildMemory(b, Opts()));
			}
			return out;
		}

		// true when a battle was underway for this tick
		bool Tick()
		{
			auto* pc = RE::PlayerCharacter::GetSingleton();
			auto* ui = RE::UI::GetSingleton();
			const auto& cfg = Settings::Get();
			if (!pc || !ui || !cfg.enabled) return false;
			{
				const double raw = RawNow();
				const double step = g_lastRaw >= 0.0 ? raw - g_lastRaw : 0.0;
				g_lastRaw = raw;
				if (step > 0.0 && (!pc->Is3DLoaded() || ui->GameIsPaused())) g_stoodStill.store(g_stoodStill.load(std::memory_order_relaxed) + step, std::memory_order_relaxed);
			}
			if (!pc->Is3DLoaded()) {
				// loading: the game re-applies every actor's effects and reports each one; none of it is a battle
				std::scoped_lock l{ g_queueLock };
				g_queue.clear();
				return false;
			}
			bool battle = false;

			const double now = Now();
			std::vector<std::pair<std::int64_t, std::string>> memories;
			{
				std::scoped_lock l{ g_lock };
				const double dt = std::clamp(now - g_lastTick, 0.0, 1.0);
				g_lastTick = now;
				if (ui->GameIsPaused()) return false;

				Drain();
				CheckLimbs(now);
				const bool scanInjuries = g_current && now >= g_injuryScanAt;
				if (scanInjuries) g_injuryScanAt = now + 2.0;
				if (!pc->IsInCombat()) g_stale = false;
				if (!g_current && pc->IsInCombat() && !g_stale) {
					Begin(now);
					Join(pc);
				}
				if (g_current) {
					// the player was moved away from the battle: it ended where it was fought
					const void* space = SpaceOf(pc);
					const auto  here = pc->GetPosition();
					if (space != g_siteSpace || here.GetDistance(g_sitePos) > kMoved) {
						SKSE::log::info("Battle {}: the player was moved away from it ({}); it ends here", g_current->id,
							space != g_siteSpace ? "another world or interior" : std::format("{:.0f} units in one tick", here.GetDistance(g_sitePos)));
						g_current->cutShort = true;
						End(g_lastBlow);
					} else {
						g_sitePos = here;
						if (now >= g_witnessScanAt) {
							g_witnessScanAt = now + 1.0;
							ScanWitnesses();
						}
					}
				}
				if (g_current) {
					battle = true;
					if (g_current->participants.size() > Perf::mostParticipants.load(std::memory_order_relaxed)) Perf::mostParticipants = g_current->participants.size();
					// Still being fought while an enemy who took part is alive and in combat. Anyone else's combat state (the
					// player's own included) only counts for a while after the last blow: the game can hold the party "in combat"
					// with an elk that never fought for minutes after the last enemy fell (seen on a creature-heavy list), and
					// the battle would be told as that long.
					bool fighting = false;
					bool lingering = pc->IsInCombat();
					// by index: Join() below may grow the list
					for (std::size_t i = 0; i < g_current->participants.size(); ++i) {
						const auto id = g_current->participants[i].info.id;
						auto&      live = g_live[id];
						const auto ref = live.handle.get();
						auto*      actor = ref.get();
						if (!actor) continue;
						if (g_current->participants[i].dead) continue;
						if (actor->IsDead()) {
							g_current->Death(id, 0, now);  // a death the game did not report
							WatchBody(id, now);
							continue;
						}
						if (scanInjuries) ScanInjuries(actor, false, now);
						if (!g_current->participants[i].armed && actor->AsActorState()->IsWeaponDrawn()) g_current->Armed(id);
						SampleIntent(actor, g_current->participants[i]);

						const float hp = HealthOf(actor), max = MaxHealthOf(actor);
						g_current->participants[i].info.maxHealth = max;
						g_current->Sample(id, hp / max, now);

						if (actor->AsActorState()->IsBleedingOut()) {
							if (!g_current->participants[i].isDown) SKSE::log::debug("bleedout: {:08X} is down (seen at the tick), health {:.0f}/{:.0f}", id, hp, max);
							g_current->Down(id, now);
						} else {
							g_current->Up(id);
						}

						// What the damage reports do not explain. Health lost beyond them is damage that never came through
						// the hook (reports can also arrive a tick late, so a loss waits one tick before it is counted);
						// health gained beyond them is healing, when someone or something is doing it.
						if (live.lastHealth >= 0.0f) {
							const float unexplained = (live.lastHealth - hp) - live.damageSince;  // + lost, - regained
							float       gained = 0.0f;
							if (unexplained < 0.0f) {
								const float late = std::min(live.pendingLoss, -unexplained);  // last tick's loss, reported now
								live.pendingLoss -= late;
								gained = -unexplained - late;
							}
							if (live.pendingLoss > 0.02f * max) {
								SKSE::log::debug("damage: {:08X} lost {:.1f} health that no report explained; counted as nobody's blow", id, live.pendingLoss);
								g_current->Damage(id, 0, live.pendingLoss, hp / max, now);
							}
							live.pendingLoss = unexplained > 0.0f ? unexplained : 0.0f;
							if (gained > 0.5f) {
								const auto healers = HealersOf(actor, now);
								if (!healers.empty()) {
									SKSE::log::debug("heal: {:08X} regained {:.1f} from {} healer(s), first {:08X} ({})", id, gained, healers.size(), healers.front().first, healers.front().second);
								}
								for (const auto& [healer, source] : healers) {
									if (auto* h = Lookup(healer); h && h != actor && Near(h)) Join(h);
									g_current->Heal(id, Key(healer), gained / static_cast<float>(healers.size()), source, now);
								}
							}
						}
						live.lastHealth = hp;
						live.damageSince = 0.0f;

						if (actor->IsInCombat()) {
							const auto& part = g_current->participants[i];
							if (g_current->Involved(part) && g_current->EffectiveSide(part) == Side::kEnemy) fighting = true;
							else lingering = true;
							// whoever they are fighting is in this battle too, even before a blow lands
							if (const auto target = actor->GetActorRuntimeData().currentCombatTarget.get(); target && !InBattle(target.get()) && Belongs(target.get(), actor, pc)) {
								Join(target.get());
							}
						}
					}
					std::erase_if(g_recentHeals, [&](const RecentHeal& h) { return now - h.at > 3.0; });

					if (fighting) g_lastBlow = now;  // an enemy still at it counts like a blow
					if (!fighting && lingering && now - g_lastBlow <= 20.0) fighting = true;
					g_quiet = fighting ? 0.0 : g_quiet + dt;
					// it was fought until the last blow or the last moment an enemy was at it, not until the game let go
					if (g_quiet >= cfg.endGraceSeconds) End(std::min(now - g_quiet, g_lastBlow));
					else if (now - g_current->startedAt > 3600.0) End(now);  // something kept it open: close it
				}
				memories = DueMemories(now);
			}
			if (std::exchange(g_readSettings, false)) {
				SkyrimNet::ReadSettings();
				Settings::LoadText();  // the player's own wording, when their file has changed
			}
			for (const auto& [number, text] : memories) SkyrimNet::Remember(number, text);  // outside the lock: this goes through Papyrus
			return battle;
		}

		// ---- the game's events ----
		struct Sink final :
			RE::BSTEventSink<RE::TESCombatEvent>,
			RE::BSTEventSink<RE::TESDeathEvent>,
			RE::BSTEventSink<RE::TESEnterBleedoutEvent>,
			RE::BSTEventSink<RE::TESMagicEffectApplyEvent>,
			RE::BSTEventSink<RE::TESHitEvent>,
			RE::BSTEventSink<RE::TESSpellCastEvent>
		{
			static Sink* Get()
			{
				static Sink s;
				return &s;
			}

			static ActorId Id(const RE::NiPointer<RE::TESObjectREFR>& a_ref)
			{
				return a_ref && a_ref->Is(RE::FormType::ActorCharacter) ? a_ref->GetFormID() : 0;
			}

			RE::BSEventNotifyControl ProcessEvent(const RE::TESCombatEvent* a_e, RE::BSTEventSource<RE::TESCombatEvent>*) override
			{
				Perf::Scope timed{ Perf::eventSink };
				if (a_e && a_e->newState == RE::ACTOR_COMBAT_STATE::kCombat && Id(a_e->actor)) {
					Push({ Report::Type::kCombat, Id(a_e->actor), Id(a_e->targetActor) });
				}
				return RE::BSEventNotifyControl::kContinue;
			}

			RE::BSEventNotifyControl ProcessEvent(const RE::TESDeathEvent* a_e, RE::BSTEventSource<RE::TESDeathEvent>*) override
			{
				Perf::Scope timed{ Perf::eventSink };
				if (a_e && Id(a_e->actorDying)) Push({ Report::Type::kDeath, Id(a_e->actorDying), Id(a_e->actorKiller) });
				return RE::BSEventNotifyControl::kContinue;
			}

			// A blow from one of the player's side: could the one struck see who struck them? Asked at the blow, while they
			// live: one killed outright died before the witness scan ever asked them (Hjoromir, looking right at the player,
			// was told as killed unseen).
			RE::BSEventNotifyControl ProcessEvent(const RE::TESHitEvent* a_e, RE::BSTEventSource<RE::TESHitEvent>*) override
			{
				Perf::Scope timed{ Perf::eventSink };
				if (!a_e || !Id(a_e->target) || !Id(a_e->cause) || a_e->target == a_e->cause) return RE::BSEventNotifyControl::kContinue;
				auto* by = a_e->cause->As<RE::Actor>();
				auto* struck = a_e->target->As<RE::Actor>();
				if (!by || !struck || !(by->IsPlayerRef() || by->IsPlayerTeammate())) return RE::BSEventNotifyControl::kContinue;
				Report r{ Report::Type::kSight, struck->GetFormID(), by->GetFormID() };
				r.amount = static_cast<float>(std::max(0, struck->RequestDetectionLevel(by)));
				r.effect = a_e->source;
				r.flags = a_e->flags.underlying();
				Push(r);
				return RE::BSEventNotifyControl::kContinue;
			}

			// A spell cast, a shout among them: each of a shout's words is a spell its shouter casts.
			RE::BSEventNotifyControl ProcessEvent(const RE::TESSpellCastEvent* a_e, RE::BSTEventSource<RE::TESSpellCastEvent>*) override
			{
				Perf::Scope timed{ Perf::eventSink };
				if (a_e && a_e->spell && Id(a_e->object)) {
					Report r{ Report::Type::kCast, Id(a_e->object) };
					r.effect = a_e->spell;
					Push(r);
				}
				return RE::BSEventNotifyControl::kContinue;
			}

			RE::BSEventNotifyControl ProcessEvent(const RE::TESEnterBleedoutEvent* a_e, RE::BSTEventSource<RE::TESEnterBleedoutEvent>*) override
			{
				Perf::Scope timed{ Perf::eventSink };
				if (a_e && Id(a_e->actor)) Push({ Report::Type::kBleedout, Id(a_e->actor) });
				return RE::BSEventNotifyControl::kContinue;
			}

			RE::BSEventNotifyControl ProcessEvent(const RE::TESMagicEffectApplyEvent* a_e, RE::BSTEventSource<RE::TESMagicEffectApplyEvent>*) override
			{
				Perf::Scope timed{ Perf::eventSink };
				if (a_e && a_e->magicEffect && g_battleOn.load(std::memory_order_relaxed) && Id(a_e->target)) {
					Report r{ Report::Type::kEffect, Id(a_e->target), Id(a_e->caster) };
					r.effect = a_e->magicEffect;
					Push(r);
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		// Actor::HandleHealthDamage: the one place every loss of health passes through with its attacker and its
		// amount (a hit event carries neither). Called after the health has changed.
		//
		// The engine also calls this slot for something that is not damage at all: when the player activates a crafting
		// station, TESFurniture's activation calls it on the player with the furniture reference where the attacker
		// would be, and treats what comes back in AL as "in combat, refuse" (SkyrimVR.exe+22BE0A, read from
		// the running game). A second call in the same function (+22BF3A, reached when the player tries to use furniture
		// someone already occupies) passes a small integer there instead. So the second argument is not always an actor,
		// not even always a pointer: it must never be dereferenced in the hook (doing so crashed the game), and the
		// original's return value must reach the caller untouched: see the thunks below.
		void OnHealthDamage(RE::Actor* a_target, void* a_source, float a_damage)
		{
			Perf::Scope timed{ Perf::damageHook };
			if (!a_target || !Settings::Get().enabled) return;
			const float amount = std::fabs(a_damage);
			if (!(amount > 0.01f) || amount > 1.0e6f) return;
			// a_source is only carried as a number here: it is resolved against the actors that exist when the report is
			// worked through (ResolveSource), because it is not always a pointer at all
			Report r{ Report::Type::kDamage, a_target->GetFormID(), 0, amount };
			r.source = reinterpret_cast<std::uintptr_t>(a_source);
			r.pct = HealthPct(a_target);
			Push(r);
		}

		// The thunks hand back whatever the original left in RAX. CommonLib declares this function void, but at least one
		// caller reads its result; a thunk that returned nothing left that caller with whatever our own code had last put
		// in AL, and the player could no longer use any crafting station ("You cannot use this while in combat").
		struct CharacterDamage
		{
			static std::uintptr_t thunk(RE::Actor* a_this, void* a_source, float a_damage)
			{
				const std::uintptr_t result = func(a_this, a_source, a_damage);
				OnHealthDamage(a_this, a_source, a_damage);
				return result;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct PlayerDamage
		{
			static std::uintptr_t thunk(RE::Actor* a_this, void* a_source, float a_damage)
			{
				const std::uintptr_t result = func(a_this, a_source, a_damage);
				OnHealthDamage(a_this, a_source, a_damage);
				return result;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		const Battle* BattleFor(ActorId a_viewer, bool& a_witness)
		{
			a_witness = false;
			// a fighter in it: someone who fought, not merely someone the game put in its combat state
			const auto fought = [&](const Battle& a_b) {
				const auto* p = a_b.Find(a_viewer);
				return p && a_b.Involved(*p);
			};
			// one just begun, with no blow struck yet, has nothing to tell: the last one fought still stands
			const bool telling = g_current && g_current->participants.size() >= 2 &&
								 std::ranges::any_of(g_current->participants, [](const Participant& p) { return p.damageTaken > 0.0f || p.dead; });
			if (telling && fought(*g_current)) return &*g_current;
			const float hours = GameHours();
			for (const auto& b : g_history) {
				if (hours - b.endedGameHours > Settings::Get().summaryGameHours) continue;
				if (fought(b)) return &b;
			}
			// not in any of them: the latest one they stood near
			if (telling) {
				auto* a = Lookup(a_viewer);
				auto* pc = RE::PlayerCharacter::GetSingleton();
				if (a && pc && a->GetPosition().GetDistance(pc->GetPosition()) <= Settings::Get().witnessRange) {
					a_witness = true;
					return &*g_current;
				}
			}
			for (const auto& b : g_history) {
				if (hours - b.endedGameHours > Settings::Get().summaryGameHours) continue;
				const auto it = g_extra.find(b.id);
				if (it != g_extra.end() && it->second.witnesses.contains(a_viewer)) {
					a_witness = true;
					return &b;
				}
			}
			return nullptr;
		}

		std::string AgeText(const Battle& a_b)
		{
			if (a_b.Ongoing()) return Text::Get("age.now");
			const float h = GameHours() - a_b.endedGameHours;
			if (h < 0.25f) return Text::Get("age.moments");
			if (h < 1.0f) return Text::Get("age.short");
			if (h < 3.0f) return Text::Get("age.hour_or_two");
			return Text::Get("age.hours");
		}

		Summary SummaryFor(RE::Actor* a_viewer, std::string& a_age)
		{
			Perf::Scope timed{ Perf::summary };
			Summary r;
			if (!a_viewer) return r;
			const auto        id = Key(a_viewer->GetFormID());
			const char*       n = a_viewer->GetDisplayFullName();
			const std::string name = n && *n ? n : Text::Get("name.someone");
			const auto&       cfg = Settings::Get();

			std::scoped_lock l{ g_lock };
			bool             witness = false;
			const auto*      b = BattleFor(id, witness);
			if (!b) return r;
			if (b->participants.size() < 2) return r;  // just begun: nothing to tell yet
			r = BuildSummary(*b, id, name, Opts());
			a_age = AgeText(*b);
			return r;
		}
	}

	void Install()
	{
		if (g_installed.exchange(true)) return;

		auto* src = RE::ScriptEventSourceHolder::GetSingleton();
		src->AddEventSink<RE::TESCombatEvent>(Sink::Get());
		src->AddEventSink<RE::TESDeathEvent>(Sink::Get());
		src->AddEventSink<RE::TESEnterBleedoutEvent>(Sink::Get());
		src->AddEventSink<RE::TESMagicEffectApplyEvent>(Sink::Get());
		src->AddEventSink<RE::TESHitEvent>(Sink::Get());
		src->AddEventSink<RE::TESSpellCastEvent>(Sink::Get());

		// HandleHealthDamage is vfunc 0x104 on SE/AE and 0x106 on VR (CommonLibVR's Actor.h: VR's table gains two slots
		// before it).
		const auto slot = REL::Relocate(0x104, 0x104, 0x106);
		REL::Relocation<std::uintptr_t> character{ RE::VTABLE_Character[0] };
		REL::Relocation<std::uintptr_t> player{ RE::VTABLE_PlayerCharacter[0] };
		CharacterDamage::func = character.write_vfunc(slot, CharacterDamage::thunk);
		PlayerDamage::func = player.write_vfunc(slot, PlayerDamage::thunk);
		SKSE::log::info("Tracker: sinks registered, health-damage hook on vtable slot {:#x}", slot);

		// The tick: a plain timer thread that asks SKSE to run Tick() on the main thread. It holds no lock while it
		// waits, and it is not a render hook (on VR, queueing SKSE tasks from a render hook can deadlock the task queue).
		std::thread([] {
			for (;;) {
				std::this_thread::sleep_for(std::chrono::milliseconds(250));
				SKSE::GetTaskInterface()->AddTask([] {
					Perf::Scope timed{ Perf::tickIdle };
					if (Tick()) timed.Into(Perf::tickBattle);
				});
			}
		}).detach();
	}

	void Reset()
	{
		{
			std::scoped_lock l{ g_queueLock };
			g_queue.clear();
		}
		std::scoped_lock l{ g_lock };
		g_current.reset();
			g_battleOn = false;
		g_history.clear();
		g_heldSight.clear();
		g_extra.clear();
		g_live.clear();
		g_recentHeals.clear();
		g_alias.clear();
		g_limbChecks.clear();
		g_stale = false;
		g_quiet = 0.0;
		g_lastMemory.clear();
	}

	std::string SummaryJson(RE::Actor* a_viewer)
	{
		std::string age;
		const auto  r = SummaryFor(a_viewer, age);
		{
			// Support: the log says that SkyrimNet is asking, and for whom there was something to tell.
			static std::mutex            lock;
			static bool                  asked = false;
			static std::set<std::string> told;
			std::scoped_lock             l{ lock };
			if (!asked) {
				asked = true;
				SKSE::log::info("SkyrimNet asked for a summary for the first time this session: the decorator is in use");
			}
			if (r.show && told.size() < 400) {
				const auto key = std::format("{}|{}|{}", r.name, r.general.empty() ? std::string() : r.general.front(), r.ongoing);
				if (told.insert(key).second) {
					SKSE::log::info("Summary given to {} ({}, battle {})", r.name, r.participant ? "fought in it" : "witness", r.ongoing ? "underway" : age);
				}
			}
		}
		nlohmann::json j;
		j["show"] = r.show;
		j["ongoing"] = r.ongoing;
		j["participant"] = r.participant;
		j["team"] = r.ally && Settings::Get().fightAsTeam;
		j["name"] = r.name;
		j["age"] = age;
		j["general"] = r.general;
		j["personal"] = r.personal;
		j["others"] = r.others;
		return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
	}

	std::string SummaryPlain(RE::Actor* a_viewer)
	{
		std::string age;
		const auto  r = SummaryFor(a_viewer, age);
		return SummaryText(r);
	}

	std::string Status()
	{
		std::scoped_lock l{ g_lock };
		std::string      s = std::format("enabled {}, installed {}, history {}", Settings::Get().enabled, g_installed.load(), g_history.size());
		if (g_current) {
			s += std::format("; battle {} underway at '{}', {} participants, quiet {:.1f}s:", g_current->id, g_current->location, g_current->participants.size(), g_quiet);
			for (const auto& p : g_current->participants) {
				s += std::format(" [{} {:08X} side {} taken {:.0f} dealt {:.0f} healed {:.0f} min {:.0f}% downs {}{}]", p.info.name, p.info.id,
					static_cast<int>(g_current->EffectiveSide(p)), p.damageTaken, p.damageDealt, p.healingReceived, p.minHealthPct * 100.0f, p.downs, p.dead ? " dead" : "");
			}
		} else {
			s += "; no battle underway";
		}
		for (const auto& b : g_history) {
			s += std::format("\nbattle {} at '{}', {:.0f}s:", b.id, b.location, b.endedAt - b.startedAt);
			for (const auto& p : b.participants) {
				s += std::format(" [{} {:08X} side {}{} taken {:.0f}/{:.0f} dealt {:.0f} healed {:.0f} min {:.0f}% downs {}{}{}]", p.info.name, p.info.id,
					static_cast<int>(b.EffectiveSide(p)), b.Involved(p) ? (p.engaged ? "" : " (at one remove)") : " uninvolved", p.damageTaken, p.info.maxHealth, p.damageDealt, p.healingReceived,
					p.minHealthPct * 100.0f, p.downs, p.nearDeath ? " neardeath" : "", p.dead ? " dead" : "");
				if (b.Innocent(p)) s.insert(s.size() - 1, " notfighting");
				if (p.cameToFight) s.insert(s.size() - 1, " cametofight");
				if (p.beheaded) s.insert(s.size() - 1, " beheaded");
				else if (p.dismembered) s.insert(s.size() - 1, " dismembered");
				for (const auto& i : p.injuries) s.insert(s.size() - 1, std::format(" injury:{}{}", i.name, i.carried ? "(carried)" : ""));
			}
		}
		for (auto& ch : s) {
			if (static_cast<unsigned char>(ch) >= 0x80) ch = '?';  // a name in another code page made the HTTP layer refuse the whole string
		}
		return s;
	}

	std::string LastMemory()
	{
		std::scoped_lock l{ g_lock };
		return g_lastMemory;
	}

	void EndNow()
	{
		std::scoped_lock l{ g_lock };
		if (g_current) End(Now());
	}

	void Forget(int a_battleId)
	{
		std::scoped_lock l{ g_lock };
		if (g_current && g_current->id == a_battleId) {  // it had flared up again: what is still to come is another battle
			g_stale = true;
			g_current.reset();
			g_battleOn = false;
			g_quiet = 0.0;
		}
		std::erase_if(g_history, [&](const Battle& b) { return b.id == a_battleId; });
		g_extra.erase(a_battleId);
		g_lastMemory.clear();
	}

	std::string FakeRescue(RE::Actor* a_victim)
	{
		auto* pc = RE::PlayerCharacter::GetSingleton();
		if (!a_victim || !pc || a_victim == pc) return "needs an NPC";
		const double now = Now();
		std::scoped_lock l{ g_lock };
		if (g_current) End(now);

		constexpr ActorId kChief = 0xFFFFFF01, kBandit = 0xFFFFFF02;  // not real references: they only exist in this record
		Battle            b;
		b.id = g_nextId++;
		b.startedAt = now - 45.0;
		b.location = WhereNow();
		b.nearDeathPct = Settings::Get().nearDeathPct;
		auto me = InfoOf(pc);
		auto them = InfoOf(a_victim);
		them.side = Side::kPlayer;
		b.Join(me);
		b.Join(them);
		b.Join({ kChief, "Bandit Chief", Side::kEnemy, false, 0, 400.0f });
		b.Join({ kBandit, "Bandit", Side::kEnemy, false, 0, 120.0f });
		b.Damage(kBandit, them.id, 120.0f, 0.0f, now - 40.0);
		b.Death(kBandit, them.id, now - 40.0);
		b.Effect(them.id, kChief, "poisoned", "Lingering Damage Health", true);
		b.Damage(them.id, kChief, them.maxHealth * 0.5f, 0.5f, now - 30.0);
		b.Damage(them.id, kChief, them.maxHealth * 0.45f, 0.05f, now - 26.0);
		b.Down(them.id, now - 26.0);
		b.Damage(me.id, kChief, me.maxHealth * 0.15f, 0.85f, now - 22.0);
		b.Damage(kChief, me.id, 400.0f, 0.0f, now - 15.0);
		b.Death(kChief, me.id, now - 15.0);
		b.Heal(them.id, me.id, them.maxHealth * 0.8f, "Healing Hands", now - 10.0);
		b.Up(them.id);
		b.endedAt = now - 8.0;
		b.endedGameHours = GameHours();
		GameClockAt(b.startedAt, b.startedGameHours, b.startedClock);
		if (float hours = 0.0f; !GameClockAt(b.endedAt, hours, b.endedClock)) b.startedClock = -1.0f;

		auto& extra = g_extra[b.id];
		extra.number = NewNumber();
		extra.remembered = true;  // a test record is never written into SkyrimNet's memory
		g_lastMemory = BuildMemory(b, {});
		RecordStats(b, extra);
		g_history.push_front(std::move(b));
		while (g_history.size() > kHistory) {
			g_extra.erase(g_history.back().id);
			g_history.pop_back();
		}
		return g_lastMemory;
	}
}
