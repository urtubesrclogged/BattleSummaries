ScriptName BattleSummaries_Stats Hidden
{The battle stats page's VRIK gesture. Called by BattleSummaries.dll after a game is loaded, only when Magelight UI and VRIK are both installed; not attached to any form.}

; VRIK lists "Battle Summaries: battle stats" among the actions a gesture can do; the gesture sends the mod event
; BattleSummaries_OpenStats, which opens (or closes) the page. Any mod may send that event too.
Function RegisterGesture() Global
	VRIK.VrikAddGestureAction("BattleSummaries_OpenStats", "Battle Summaries: battle stats")
EndFunction
