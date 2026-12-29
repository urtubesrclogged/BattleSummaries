#include "StatsPage.h"

#include "MagelightUI_API.h"
#include "Settings.h"
#include "SkyrimNet.h"
#include "Stats.h"
#include "Text.h"
#include "Tracker.h"

#include <Windows.h>
#include <charconv>
#include <deque>

namespace BSM::StatsPage
{
	namespace
	{
		namespace ML = MAGELIGHT_API;

		constexpr std::uint32_t kMinHost = ML::PackVersion(1, 8, 0);  // the API this is written against
		constexpr std::size_t   kKept = 10;                           // battles listed on the page
		constexpr auto          kModEvent = "BattleSummaries_OpenStats";

		const ML::MagelightApi4* g_ml{ nullptr };
		ML::ModId                g_mod{ 0 };
		std::atomic<bool>        g_available{ false };
		std::atomic<ML::ViewId>  g_view{ 0 };
		std::atomic<bool>        g_ready{ false };     // the page's scripts have run
		std::atomic<bool>        g_wantOpen{ false };  // asked for before the page was ready
		std::atomic<bool>        g_open{ false };

		std::mutex                                g_lock;  // the battles kept
		struct Kept
		{
			int            id;
			std::int64_t   number;
			Stats::Moment  fought;
			nlohmann::json stats;
		};
		std::deque<Kept> g_battles;  // newest first

		std::uint32_t Character()
		{
			const auto* saves = RE::BGSSaveLoadManager::GetSingleton();
			return saves ? saves->currentCharacterID : 0;
		}

		// The game just loaded may be from before some of the battles kept, or another character's.
		void ForgetUndone()
		{
			auto* cal = RE::Calendar::GetSingleton();
			if (!cal) return;
			const Stats::Moment now{ cal->GetHoursPassed(), Character() };
			std::size_t gone = 0, left = 0;
			{
				std::scoped_lock l{ g_lock };
				gone = std::erase_if(g_battles, [&](const Kept& b) { return Stats::Undone(b.fought, now); });
				left = g_battles.size();
			}
			if (gone) SKSE::log::info("Stats page: {} battles never happened in the game loaded; forgotten ({} left)", gone, left);
		}

		std::filesystem::path PagePath()
		{
			return std::filesystem::current_path() / "Data" / "SKSE" / "Plugins" / "BattleSummaries" / "stats.html";
		}

		// ---- the page ----
		void Hide()
		{
			const auto view = g_view.load();
			if (!g_ml || !view) return;
			g_ml->ReleaseUIMode(g_mod);  // a no-op when Magelight UI already ended it
			g_ml->ShowView(view, false);
			g_open = false;
		}

		void Send()
		{
			nlohmann::json data;
			data["labels"] = Stats::Labels();
			{
				std::scoped_lock l{ g_lock };
				auto& list = data["battles"] = nlohmann::json::array();
				for (const auto& b : g_battles) list.push_back(b.stats);
			}
			const auto script = "bsData(" + data.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) + ")";
			g_ml->InvokeJS(g_view.load(), script.c_str());
		}

		void Show()
		{
			const auto view = g_view.load();
			if (!view) return;
			g_wantOpen = false;
			Send();
			g_ml->ShowView(view, true);
			if (const auto r = g_ml->RequestUIMode(view, ML::kUIModeFlagPause | ML::kUIModeFlagNoTextEntry); r != ML::Result::Ok) {
				SKSE::log::warn("Stats page: Magelight UI did not give it input ({}{}); closed again", static_cast<int>(r), r == ML::Result::Busy ? ": another mod's page has it" : "");
				g_ml->ShowView(view, false);
				return;
			}
			g_open = true;
		}

		// the page's Close button (Magelight UI calls this inside its frame: only its own API from here)
		void OnClose(ML::ViewId, const char*, void*) { Hide(); }

		// The page's Delete, confirmed: the battle leaves the page, the summaries and SkyrimNet's prompts.
		void Delete(int a_battleId)
		{
			std::int64_t number = 0;
			{
				std::scoped_lock l{ g_lock };
				const auto it = std::ranges::find(g_battles, a_battleId, &Kept::id);
				if (it == g_battles.end()) return;
				number = it->number;
				g_battles.erase(it);
			}
			Tracker::Forget(a_battleId);  // outside the lock: the tracker calls Record with its own held
			SkyrimNet::Delete(number);
			SKSE::log::info("Battle {} deleted by the player (number {})", a_battleId, number);
			if (g_open && g_ready) Send();
		}

		void OnDelete(ML::ViewId, const char* a_id, void*)  // inside Magelight UI's frame, as OnClose
		{
			int id = 0;
			const std::string_view s = a_id ? a_id : "";
			if (std::from_chars(s.data(), s.data() + s.size(), id).ec != std::errc{}) return;
			SKSE::GetTaskInterface()->AddTask([id] { Delete(id); });
		}

		void OnEvent(const ML::EventData* a_ev, void*)  // game thread
		{
			if (!a_ev) return;
			const auto view = g_view.load();
			switch (a_ev->type) {
			case ML::Event::ViewDomReady:
			case ML::Event::ViewReloaded:
				if (a_ev->view != view) return;
				g_ready = true;
				if (g_wantOpen) Show();
				else if (g_open) Send();
				break;
			case ML::Event::ViewLoadFailed:
				if (a_ev->view == view) SKSE::log::error("Stats page: Magelight UI could not load it: {}", a_ev->detail ? a_ev->detail : "");
				break;
			case ML::Event::UIModeExited:
				if (a_ev->view != view) return;
				if (g_ml) g_ml->ShowView(view, false);  // Escape, B/Y, a load: the page goes with its input
				g_open = false;
				break;
			case ML::Event::UIModeRefused:
				if (a_ev->view != view) return;
				SKSE::log::warn("Stats page: Magelight UI refused it input ({})", a_ev->detail ? a_ev->detail : "");
				if (g_ml) g_ml->ShowView(view, false);
				g_open = false;
				break;
			case ML::Event::RenderDead:
				SKSE::log::error("Stats page: Magelight UI turned itself off for this session; the page is gone until the game restarts");
				g_available = false;
				g_open = false;
				break;
			default:
				break;
			}
		}

		bool MakeView()
		{
			if (g_view.load()) return true;
			const auto path = PagePath();
			if (!std::filesystem::exists(path)) {
				SKSE::log::error("Stats page: {} is missing", path.string());
				return false;
			}
			const auto      utf8 = path.u8string();
			const std::string file(utf8.begin(), utf8.end());
			ML::ViewDesc    vd{};
			vd.size = sizeof(vd);
			vd.name = "stats";
			vd.htmlPath = file.c_str();
			vd.anchor = ML::Anchor::TopLeft;
			vd.fullscreen = true;  // the page scales itself to the screen
			vd.clickThrough = false;
			vd.startVisible = false;
			vd.layer = ML::Layer::Panel;
			ML::ViewId view = 0;
			if (const auto r = g_ml->CreateViewEx(g_mod, &vd, &view); r != ML::Result::Ok) {
				SKSE::log::error("Stats page: Magelight UI could not make it ({}: {})", static_cast<int>(r), g_ml->GetLastErrorMessage(g_mod));
				return false;
			}
			if (const auto r = g_ml->RegisterJSListenerEx(view, "bsClose", &OnClose, nullptr); r != ML::Result::Ok) {
				SKSE::log::error("Stats page: Magelight UI refused its Close ({})", static_cast<int>(r));
			}
			if (const auto r = g_ml->RegisterJSListenerEx(view, "bsDelete", &OnDelete, nullptr); r != ML::Result::Ok) {
				SKSE::log::error("Stats page: Magelight UI refused its Delete ({})", static_cast<int>(r));
			}
			g_view = view;
			SKSE::log::info("Stats page: made on Magelight UI (view {}, {})", view, file);
			return true;
		}

		// Magelight UI 1.11.0+: the page in Magelight's own list of mod pages (its toggle key, PageUp by default, with no
		// page open), so it can be reached without a hotkey of ours. Picking it opens the page as the hotkey does.
		constexpr std::uint32_t kLauncherHost = 11100;

		void OnLauncherPick(ML::ViewId, void*) { Open(); }

		void ListInLauncher()
		{
			if (g_ml->hostVersionNumber < kLauncherHost) {
				SKSE::log::info("Stats page: Magelight UI {} has no list of mod pages (1.11.0+); open it with the hotkey", g_ml->hostVersion ? g_ml->hostVersion : "?");
				return;
			}
			if (!MakeView()) return;
			const auto           title = Text::Get("stats.title");
			ML::LauncherEntryDesc e{};
			e.size = sizeof(e);
			e.title = title.c_str();
			// the card's icon, beside the page (Magelight reads a page's own folder); missing = Magelight's drawn letter
			const auto           iconFile = PagePath().parent_path() / "battle_stats_icon.png";
			const auto           iconU8 = iconFile.u8string();
			const std::string    icon(iconU8.begin(), iconU8.end());
			if (std::filesystem::exists(iconFile)) e.iconPath = icon.c_str();
			else SKSE::log::warn("Stats page: {} is missing; Magelight UI's list shows a letter instead", icon);
			e.open = &OnLauncherPick;
			if (const auto r = g_ml->SetViewLauncherEntry(g_view.load(), &e); r != ML::Result::Ok) {
				SKSE::log::warn("Stats page: not listed in Magelight UI's list of mod pages ({}: {})", static_cast<int>(r), g_ml->GetLastErrorMessage(g_mod));
				return;
			}
			SKSE::log::info("Stats page: listed in Magelight UI's list of mod pages as '{}'", title);
		}

		bool Register()
		{
			if (g_mod) return true;
			ML::ModDesc d{};
			d.size = sizeof(d);
			d.modId = "BattleSummaries";
			d.displayName = "Battle Summaries";
			d.modVersion = ML::PackVersion(BSM_VERSION_MAJOR, BSM_VERSION_MINOR, BSM_VERSION_PATCH);
			d.minHostVersion = kMinHost;
			d.callbackThread = ML::CallbackThread::GameThread;
			d.onEvent = &OnEvent;
			if (const auto r = g_ml->RegisterMod(&d, &g_mod); r != ML::Result::Ok) {
				SKSE::log::error("Stats page: Magelight UI refused Battle Summaries ({}); no stats page this session", static_cast<int>(r));
				g_mod = 0;
				return false;
			}
			return true;
		}

		// ---- the hotkey: a key name from the settings ("F7", "Shift+K", "Numpad5"), or a DirectInput scan code ----
		struct Hotkey
		{
			std::uint32_t code{ 0 };  // 0 = none
			bool          shift{ false }, ctrl{ false }, alt{ false };
		};

		Hotkey Parse(const std::string& a_text)
		{
			static const std::map<std::string, std::uint32_t> kNames = [] {
				std::map<std::string, std::uint32_t> m;
				const std::uint32_t fkeys[] = { 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58 };
				for (int i = 0; i < 12; ++i) m["F" + std::to_string(i + 1)] = fkeys[i];
				const char*         rows[] = { "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM" };
				const std::uint32_t starts[] = { 0x10, 0x1E, 0x2C };
				for (int r = 0; r < 3; ++r) {
					for (int i = 0; rows[r][i]; ++i) m[std::string(1, rows[r][i])] = starts[r] + i;
				}
				for (int i = 1; i <= 9; ++i) m[std::to_string(i)] = 0x01 + i;
				m["0"] = 0x0B;
				const std::uint32_t pad[] = { 0x52, 0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49 };
				for (int i = 0; i < 10; ++i) m["NUMPAD" + std::to_string(i)] = pad[i];
				m["INSERT"] = 0xD2, m["DELETE"] = 0xD3, m["HOME"] = 0xC7, m["END"] = 0xCF, m["PAGEUP"] = 0xC9, m["PAGEDOWN"] = 0xD1;
				m["TAB"] = 0x0F, m["BACKSPACE"] = 0x0E, m["MINUS"] = 0x0C, m["EQUALS"] = 0x0D, m["PAUSE"] = 0xC5;
				m["SPACE"] = 0x39, m["ENTER"] = 0x1C, m["RETURN"] = 0x1C, m["UP"] = 0xC8, m["DOWN"] = 0xD0, m["LEFT"] = 0xCB, m["RIGHT"] = 0xCD;
				m["CAPSLOCK"] = 0x3A, m["SCROLLLOCK"] = 0x46, m["NUMLOCK"] = 0x45;
				// the punctuation keys, by the character on them (US layout) and by name
				const std::pair<const char*, std::uint32_t> punct[] = { { "'", 0x28 }, { "APOSTROPHE", 0x28 }, { ";", 0x27 }, { "SEMICOLON", 0x27 },
					{ ",", 0x33 }, { "COMMA", 0x33 }, { ".", 0x34 }, { "PERIOD", 0x34 }, { "/", 0x35 }, { "SLASH", 0x35 }, { "\\", 0x2B },
					{ "BACKSLASH", 0x2B }, { "[", 0x1A }, { "LEFTBRACKET", 0x1A }, { "]", 0x1B }, { "RIGHTBRACKET", 0x1B }, { "`", 0x29 },
					{ "GRAVE", 0x29 }, { "-", 0x0C }, { "=", 0x0D } };
				for (const auto& [name, code] : punct) m[name] = code;
				m["NUMPADENTER"] = 0x9C, m["NUMPAD*"] = 0x37, m["NUMPAD-"] = 0x4A, m["NUMPAD+"] = 0x4E, m["NUMPAD."] = 0x53, m["NUMPAD/"] = 0xB5;
				return m;
			}();
			Hotkey      k;
			std::string rest;
			for (char c : a_text) {
				if (c != ' ') rest += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
			}
			for (;;) {
				const auto plus = rest.find('+');
				if (plus == std::string::npos || plus + 1 == rest.size()) break;  // "Numpad+": the last '+' is the key's
				const auto mod = rest.substr(0, plus);
				if (mod == "SHIFT") k.shift = true;
				else if (mod == "CTRL" || mod == "CONTROL") k.ctrl = true;
				else if (mod == "ALT") k.alt = true;
				else return {};
				rest = rest.substr(plus + 1);
			}
			if (rest.empty()) return {};
			if (const auto it = kNames.find(rest); it != kNames.end()) k.code = it->second;
			else if (std::ranges::all_of(rest, [](char c) { return std::isdigit(static_cast<unsigned char>(c)); }) && rest.size() <= 3) k.code = static_cast<std::uint32_t>(std::stoul(rest));
			else return {};
			return k;
		}

		// SkyrimNet's settings page has no change notice: its values are read at load and when a battle begins, and for
		// the hotkey also when a menu closes or a key is pressed (at most once in 3 seconds), so a key set there works
		// within moments instead of after a reload.
		void RefreshSettings()
		{
			static std::chrono::steady_clock::time_point last{};
			const auto now = std::chrono::steady_clock::now();
			if (now - last < std::chrono::seconds(3)) return;
			last = now;
			SkyrimNet::ReadSettings();
		}

		struct Menus final : RE::BSTEventSink<RE::MenuOpenCloseEvent>
		{
			RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_e, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
			{
				if (a_e && !a_e->opening) RefreshSettings();
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		// Shift, Ctrl and Alt as Windows has them at the press: a count kept from the game's own key events sticks
		// when a key goes up while the game is not in front (Alt+Tab leaves Alt "held" for good)
		bool Held(int a_vk) { return (::GetAsyncKeyState(a_vk) & 0x8000) != 0; }

		struct Input final : RE::BSTEventSink<RE::InputEvent*>
		{
			std::string text;  // the setting last parsed
			Hotkey      key;

			RE::BSEventNotifyControl ProcessEvent(RE::InputEvent* const* a_events, RE::BSTEventSource<RE::InputEvent*>*) override
			{
				if (!a_events || !g_available) return RE::BSEventNotifyControl::kContinue;
				for (auto* e = *a_events; e; e = e->next) {
					if (e->GetEventType() != RE::INPUT_EVENT_TYPE::kButton || e->GetDevice() != RE::INPUT_DEVICE::kKeyboard) continue;
					const auto* b = e->AsButtonEvent();
					if (!b || !b->IsDown()) continue;
					const auto code = b->GetIDCode();
					RefreshSettings();
					if (const auto& want = Settings::Get().statsHotkey; want != text) {
						text = want;
						key = Parse(want);
						if (!want.empty()) SKSE::log::info("Stats page: hotkey '{}'{}", want, key.code ? std::format(" (scan code {:#x})", key.code) : ": not a key name this knows");
					}
					if (!key.code || code != key.code) continue;
					if (Held(VK_SHIFT) != key.shift || Held(VK_CONTROL) != key.ctrl || Held(VK_MENU) != key.alt) continue;
					SKSE::GetTaskInterface()->AddTask([] {
						// not while typing in the console or a menu has the game paused (unless it is the page itself)
						auto* ui = RE::UI::GetSingleton();
						if (!g_open && ui && (ui->IsMenuOpen(RE::Console::MENU_NAME) || ui->GameIsPaused())) {
							SKSE::log::info("Stats page: hotkey pressed while {}; not opened", ui->IsMenuOpen(RE::Console::MENU_NAME) ? "the console is open" : "a menu has the game paused");
							return;
						}
						Toggle();
					});
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		struct ModEvents final : RE::BSTEventSink<SKSE::ModCallbackEvent>
		{
			RE::BSEventNotifyControl ProcessEvent(const SKSE::ModCallbackEvent* a_e, RE::BSTEventSource<SKSE::ModCallbackEvent>*) override
			{
				if (a_e && a_e->eventName == kModEvent) SKSE::GetTaskInterface()->AddTask([] { Toggle(); });
				return RE::BSEventNotifyControl::kContinue;
			}
		};
	}

	void Init()
	{
		g_ml = ML::RequestApi4();
		if (!g_ml) {
			SKSE::log::info("Stats page: Magelight UI is not installed; no battle stats page (everything else works as before)");
			return;
		}
		if (g_ml->hostVersionNumber < kMinHost) {
			SKSE::log::info("Stats page: Magelight UI {} is older than the 1.8.0 it needs; no battle stats page", g_ml->hostVersion ? g_ml->hostVersion : "?");
			g_ml = nullptr;
			return;
		}
		if (!Register()) {
			g_ml = nullptr;
			return;
		}
		g_available = true;
		static Input input;
		if (auto* dm = RE::BSInputDeviceManager::GetSingleton()) dm->AddEventSink(&input);
		static Menus menus;
		if (auto* ui = RE::UI::GetSingleton()) ui->AddEventSink<RE::MenuOpenCloseEvent>(&menus);
		ListInLauncher();
		static ModEvents mods;
		if (auto* src = SKSE::GetModCallbackEventSource()) src->AddEventSink(&mods);
		SKSE::log::info("Stats page: Magelight UI {} found; the battle stats page is on (hotkey '{}', mod event {})", g_ml->hostVersion ? g_ml->hostVersion : "?",
			Settings::Get().statsHotkey, kModEvent);
	}

	bool Available() { return g_available.load(); }

	void Record(int a_battleId, std::int64_t a_number, float a_endedGameHours, nlohmann::json a_stats)
	{
		if (!Available()) return;
		{
			std::scoped_lock l{ g_lock };
			std::erase_if(g_battles, [&](const auto& b) { return b.id == a_battleId; });
			g_battles.push_front({ a_battleId, a_number, { a_endedGameHours, Character() }, std::move(a_stats) });
			while (g_battles.size() > kKept) g_battles.pop_back();
		}
		if (g_open && g_ready) Send();  // open while a battle closed: show it
	}

	bool HasBattles()
	{
		std::scoped_lock l{ g_lock };
		return !g_battles.empty();
	}

	void Open()
	{
		if (!Available() || g_open) return;
		if (!MakeView()) return;
		if (g_ready) Show();
		else g_wantOpen = true;  // shown once its scripts have run (ViewDomReady)
	}

	void Toggle()
	{
		if (g_open) Hide();
		else Open();
	}

	void OnGameLoaded()
	{
		if (!Available()) return;
		ForgetUndone();
		if (g_open && g_ready) Send();
		auto* dh = RE::TESDataHandler::GetSingleton();
		if (!dh || !dh->LookupModByName("vrik.esp")) return;
		auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
		if (!vm) return;
		RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> none;
		vm->DispatchStaticCall("BattleSummaries_Stats", "RegisterGesture", RE::MakeFunctionArguments(), none);
		SKSE::log::info("Stats page: offered to VRIK as a gesture action (mod event {})", kModEvent);
	}
}
