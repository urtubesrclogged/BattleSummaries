ScriptName BattleSummaries_Native Native Hidden
{Native bridge to BattleSummaries.dll (SKSE). The DLL tracks each battle near the player; these read what it knows.}

; What akActor should know about the battle underway or the last one fought, as JSON:
; {"show":true,"ongoing":false,"participant":true,"name":"Lydia","age":"moments ago",
;  "general":["A battle was fought at ...", ...],"personal":["Lydia was struck down by ...", ...],"others":["Kaira: ...", ...]}
; show is false when there is nothing to tell (no battle, too long ago, or akActor neither fought in it nor saw it).
String Function GetSummaryJson(Actor akActor) Global Native

; Called back by BattleSummaries_SkyrimNet with what SkyrimNet answered, so the mod's own log shows whether its
; SkyrimNet side is working (0 = success).
Function ReportRegistered(Int aiResult) Global Native
Function ReportRemembered(Int aiResult) Global Native

; A setting read from SkyrimNet's settings page, by its path there; an empty value leaves the ini's value standing.
Bool Function SummaryIsDirect() Global Native   ; the DLL gave SkyrimNet the battle_summary decorator itself
String Function GetEventFormats() Global Native   ; how SkyrimNet writes a remembered battle; the deleted ones are left out
Function ReportEventType(Int aiResult) Global Native
Function ApplySetting(String asPath, String asValue) Global Native

; ---- the battle stats page (only with Magelight UI installed) ----
Bool Function StatsAvailable() Global Native                ; Magelight UI is there: the page can be shown
Bool Function HasBattleStats() Global Native                ; a battle was fought this session
Bool Function CanShowStats(Actor akActor) Global Native     ; akActor is one of the player's followers, and there is a battle to show
Function OpenBattleStats() Global Native
Function ToggleBattleStats() Global Native
Function ReportStatsAction(Int aiResult) Global Native     ; what SkyrimNet answered to the ShowBattleStats action

; ---- for testing and support ----
String Function GetSummaryText(Actor akActor) Global Native   ; the same summary as plain text
String Function GetStatus() Global Native                   ; the battle underway, with each participant's running totals
String Function GetPerformance() Global Native              ; what the mod has cost since the game started: calls, average, worst
Function ResetPerformance() Global Native                   ; starts that measurement afresh
String Function GetLastMemory() Global Native              ; the remembered paragraph for the last battle
String Function GetVersion() Global Native
Function EndBattleNow() Global Native                       ; closes the battle underway without waiting for the grace period
Function ReloadSettings() Global Native                     ; re-reads BattleSummaries.ini
Function SetVerboseLog(Bool abOn) Global Native             ; per-event lines in BattleSummaries.log
; Records an invented battle in which akVictim was struck down by a bandit chief and saved by the player, so the
; SkyrimNet side can be checked without a fight. Never written to SkyrimNet's memory.
String Function DebugFakeRescue(Actor akVictim) Global Native
