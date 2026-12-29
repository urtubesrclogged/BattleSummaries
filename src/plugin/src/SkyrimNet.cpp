#include "SkyrimNet.h"

#include "Events.h"
#include "Tracker.h"

#include <Windows.h>
#include <fstream>

namespace BSM::SkyrimNet
{
	namespace
	{
		constexpr auto kScript = "BattleSummaries_SkyrimNet";

		std::atomic<bool> g_direct{ false };     // the decorator is this DLL's own, not the script's
		std::atomic<bool> g_eventType{ false };  // SkyrimNet took our event type

		std::mutex                g_deletedLock;
		std::vector<std::int64_t> g_deleted;
		bool                      g_deletedRead{ false };

		std::filesystem::path DeletedPath()
		{
			return std::filesystem::current_path() / "Data" / "SKSE" / "Plugins" / "BattleSummaries" / "deleted_battles.json";
		}

		// caller holds g_deletedLock
		void ReadDeleted()
		{
			if (std::exchange(g_deletedRead, true)) return;
			std::ifstream in(DeletedPath(), std::ios::binary);
			if (!in) return;  // none deleted yet
			const std::string text{ std::istreambuf_iterator<char>(in), {} };
			if (Events::Read(text, g_deleted)) SKSE::log::info("SkyrimNet: {} deleted battles are left out of its prompts", g_deleted.size());
			else SKSE::log::error("SkyrimNet: {} is not a list of numbers; the battles deleted before are told again", DeletedPath().string());
		}

		void Call(const char* a_fn, RE::BSScript::IFunctionArguments* a_args)
		{
			auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
			if (!vm) {
				delete a_args;
				return;
			}
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
			vm->DispatchStaticCall(kScript, a_fn, a_args, cb);  // the VM owns the arguments from here
		}
	}

	bool Available() { return ::GetModuleHandleW(L"SkyrimNet.dll") != nullptr; }

	bool Direct() { return g_direct; }

	void Install()
	{
		// from SkyrimNet's PublicAPI.h; a decorator's result with a '{' in it is parsed as JSON
		using GetVersion = int (*)();
		using RegisterDecorator = bool (*)(const char*, const char*, std::function<std::string(RE::Actor*)>);
		using SetVolatile = bool (*)(const char*);
		constexpr int  kNeeds = 17;
		constexpr auto kName = "battle_summary";

		const auto dll = ::GetModuleHandleW(L"SkyrimNet.dll");
		if (!dll) return;
		const auto version = reinterpret_cast<GetVersion>(::GetProcAddress(dll, "PublicGetVersion"));
		const auto add = reinterpret_cast<RegisterDecorator>(::GetProcAddress(dll, "PublicRegisterDecorator"));
		const auto live = reinterpret_cast<SetVolatile>(::GetProcAddress(dll, "PublicSetDecoratorVolatile"));
		const int  has = version ? version() : 0;
		if (has < kNeeds || !add || !live) {
			SKSE::log::info("SkyrimNet: its plugin API is version {} ({} needed to ask this DLL directly); the script gives the summaries", has, kNeeds);
			return;
		}
		if (!add(kName, "What this actor knows of the battle underway or just fought (Battle Summaries)", [](RE::Actor* a_actor) { return Tracker::SummaryJson(a_actor); })) {
			SKSE::log::error("SkyrimNet: REFUSED the battle_summary decorator from this DLL; the script gives the summaries");
			return;
		}
		g_direct = true;
		if (live(kName)) SKSE::log::info("SkyrimNet: the battle_summary decorator is registered, asked directly and never cached (plugin API {})", has);
		else SKSE::log::error("SkyrimNet: the battle_summary decorator is registered, but SkyrimNet would not leave it out of its cache");
	}

	void Register()
	{
		if (!Available()) {
			SKSE::log::info("SkyrimNet is not loaded: battles are tracked, but nothing is told to anyone");
			return;
		}
		Call("Register", RE::MakeFunctionArguments());
		// the answer comes back through BattleSummaries_Native.ReportRegistered; no answer at all means
		// BattleSummaries_SkyrimNet.pex did not load
		SKSE::log::info("SkyrimNet: registering with it through its script API");
	}

	void ReadSettings()
	{
		if (Available()) Call("ReadSettings", RE::MakeFunctionArguments());
	}

	void Remember(std::int64_t a_number, const std::string& a_text)
	{
		if (a_text.empty() || !Available()) return;
		SKSE::log::info("SkyrimNet: remembering \"{}\"", a_text);
		if (g_eventType) Call("RememberBattle", RE::MakeFunctionArguments(RE::BSFixedString(Events::Data(a_number, a_text)), RE::BSFixedString(a_text)));
		else Call("Remember", RE::MakeFunctionArguments(RE::BSFixedString(a_text)));
	}

	std::string EventFormats()
	{
		std::scoped_lock l{ g_deletedLock };
		ReadDeleted();
		return Events::Formats(g_deleted);
	}

	void ReportEventType(bool a_ok)
	{
		if (g_eventType.exchange(a_ok) != a_ok || !a_ok) {
			if (a_ok) SKSE::log::info("SkyrimNet: the {} event type is registered", Events::kType);
			else SKSE::log::error("SkyrimNet: REFUSED the {} event type: battles are remembered as plain events, and deleting one does not take it out of its prompts", Events::kType);
		}
	}

	void Delete(std::int64_t a_number)
	{
		{
			std::scoped_lock l{ g_deletedLock };
			ReadDeleted();
			Events::Add(g_deleted, a_number);
			std::ofstream out(DeletedPath(), std::ios::binary | std::ios::trunc);
			out << Events::Write(g_deleted);
			out.close();
			if (!out) SKSE::log::error("SkyrimNet: could not write {}; the battle is told again after a restart", DeletedPath().string());
		}
		if (Available()) Call("RegisterEventType", RE::MakeFunctionArguments());  // again: its format now leaves this one out
	}
}
