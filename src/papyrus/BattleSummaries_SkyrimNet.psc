ScriptName BattleSummaries_SkyrimNet Hidden
{SkyrimNet side of Battle Summaries. Called by BattleSummaries.dll, and only when SkyrimNet is installed; not attached to any form.}

; {{ battle_summary(npc.UUID) }} -> see BattleSummaries_Native.GetSummaryJson
String Function GetSummary(Actor akActor) Global
	Return BattleSummaries_Native.GetSummaryJson(akActor)
EndFunction

; After every game load.
Function Register() Global
	If !BattleSummaries_Native.SummaryIsDirect()   ; a SkyrimNet too old to ask the DLL
		Int r = SkyrimNetApi.RegisterDecorator("battle_summary", "BattleSummaries_SkyrimNet", "GetSummary")
		BattleSummaries_Native.ReportRegistered(r)   ; into BattleSummaries.log: 0 = registered
	EndIf
	RegisterEventType()
	ReadSettings()
	; the battle stats page, only when Magelight UI is installed: a follower can open it when asked how the fight went
	If BattleSummaries_Native.StatsAvailable()
		Int a = SkyrimNetApi.RegisterAction("ShowBattleStats", "Show {{ player.name }} the battle stats for the recent fights: who dealt and took the damage, the kills and the close calls. Use only when {{ player.name }} asks to see how the last fight went, the battle stats or a report of the fight.", 			"BattleSummaries_SkyrimNet", "ShowStats_IsEligible", "BattleSummaries_SkyrimNet", "ShowStats_Execute", "", "PAPYRUS", 1, "")
		BattleSummaries_Native.ReportStatsAction(a)
	EndIf
EndFunction

; ShowBattleStats: offered to the player's followers, and only when a battle has been fought this session
Bool Function ShowStats_IsEligible(Actor akActor, String contextJson, String paramsJson) Global
	Return BattleSummaries_Native.CanShowStats(akActor)
EndFunction

Function ShowStats_Execute(Actor akActor, String contextJson, String paramsJson) Global
	BattleSummaries_Native.OpenBattleStats()
EndFunction

; What the player set on SkyrimNet's settings page (config/plugins/BattleSummaries/manifest.yaml lists the fields).
; Called after every game load and when a battle begins. A value that comes back empty was never set there, and
; the ini's value stands.
Function ReadSettings() Global
	String c = "Plugin_BattleSummaries"
	String[] paths = new String[13]
	paths[0] = "summary.ignore_friendly_fire"
	paths[1] = "summary.show_numbers"
	paths[2] = "summary.game_hours"
	paths[3] = "memory.remember_battles"
	paths[4] = "mods.injuries"
	paths[5] = "mods.dismemberment"
	paths[6] = "summary.mention_bystanders"
	paths[7] = "battle.wind_down"
	paths[8] = "summary.fight_as_team"
	paths[9] = "summary.shouts"
	paths[10] = "summary.most_used"
	paths[11] = "summary.game_time"
	paths[12] = "stats.hotkey"
	Int i = 0
	While i < paths.Length
		BattleSummaries_Native.ApplySetting(paths[i], SkyrimNetApi.GetConfigString(c, paths[i], ""))
		i += 1
	EndWhile
EndFunction

; The type our remembered battles are stored as. Registered after every load, and again when the player deletes a battle:
; its format leaves the deleted ones out of SkyrimNet's prompts.
Function RegisterEventType() Global
	Int r = SkyrimNetApi.RegisterEventSchema("battle_summary", "Battle", "A battle that was fought, told in a paragraph (Battle Summaries)", "[{\"name\":\"line\",\"type\":0,\"required\":true,\"description\":\"The battle in a paragraph\"},{\"name\":\"battle\",\"type\":1,\"required\":true,\"description\":\"The battle's number\"}]", BattleSummaries_Native.GetEventFormats(), false, 120000, true, false)   ; the rest as SkyrimNet has it for a plain persistent event
	BattleSummaries_Native.ReportEventType(r)   ; 0 = registered
EndFunction

; A remembered battle as an event of our own type; as a plain one should SkyrimNet refuse it.
Function RememberBattle(String asData, String asText) Global
	Int r = SkyrimNetApi.RegisterEvent("battle_summary", asData, None, Game.GetPlayer())
	If r == 0
		BattleSummaries_Native.ReportRemembered(r)
	Else
		Remember(asText)
	EndIf
EndFunction

; One remembered event per battle worth remembering: the whole battle in a paragraph, known to those who were there.
Function Remember(String asText) Global
	Int r = SkyrimNetApi.RegisterPersistentEvent(asText, None, Game.GetPlayer())
	BattleSummaries_Native.ReportRemembered(r)   ; into BattleSummaries.log: 0 = accepted
EndFunction
