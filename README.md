# Battle Summaries for SkyrimNet

SkyrimNet can give the dialogue model the full event context for a fight: every attack, every spell and more. That
is extremely heavy on context, and many dialogue models behave badly with it, so a lot of players leave it turned off
(the default). Without that context, SkyrimNet NPCs improvise what happened after a fight: the follower you dragged
back from bleedout tells you that you were sloppy and that she never needed your help. There are hundreds of raw
events per fight, and with them left out the dialogue model has nothing to go on.

Battle Summaries records each battle near the player and gives every NPC a short, factual account of it in place of
those raw events, from that NPC's own point of view:

- who fought on which side, who died, who survived
- how badly each was hurt and how much of the fighting each did
- who was struck down (bleedout) or came close to death (below 15% health), and by whose blows
- who saved whom: who killed the attacker or did the healing after the victim was in danger
- harmful magic put on them and by whom (burned, frozen, shocked, poisoned, slowed, paralyzed, drained, ...)
- help given to them and by whom (healing, magical armor, wards, resistances, courage, ...)
- kills per fighter, the player's set apart from the NPC's own
- those killed without fighting (a citizen or guard who never raised a weapon) and allies killed by their own side
- injuries from injury mods, and beheadings and severed limbs (see "Other mods")
- one paragraph summing up the whole battle, remembered as a SkyrimNet event

NPCs are told they may feel anything about the battle that fits their character, but must not deny or reverse what
happened or claim deeds that are not theirs.

## Requirements

- [SkyrimNet](https://github.com/MinLL/SkyrimNet-GamePlugin) beta 25 (0.25.0) or later, configured and working
- SKSE64 or SKSE VR
- Address Library for SKSE Plugins (Skyrim VR: VR Address Library for SKSEVR)
- Optional: Magelight UI 1.8.0 or later, for the battle stats page (and VRIK, to open it with a gesture in VR)

One DLL for Skyrim SE, AE and VR. No plugin (.esp) and nothing stored in the save, so it can be added or removed at
any time.

Developed on Skyrim VR; also run on Skyrim SE 1.5.97 and AE 1.6.1170.

## Installing

Install the release zip with your mod manager and enable it. There is no plugin to place in the load order. Start the
game: SkyrimNet picks the content up by itself (it shows as "Battle Summaries" among its plugins).

## How it works

`BattleSummaries.dll` listens to the game's combat, death, bleedout and magic-effect events and hooks
`Actor::HandleHealthDamage`, the one place every loss of health passes through with its attacker and its amount.
A battle begins with the first combat state or blow involving the player's side and ends once nobody in it has been in
combat for a few seconds; fighting that flares up again shortly after continues the same battle. Bystanders and
wildlife that never traded a blow with either side are left out.

Two things reach SkyrimNet:

1. **The summary** - the decorator `battle_summary(npc.UUID)`, rendered by
   `prompts/submodules/user_final_instructions/0210_battle_summary.prompt` into the speaker's own prompt while the
   battle is underway and for six game hours after it. Bystanders who stood close enough get a shorter witness
   account. Edit that file to change the framing or the closing rule.
2. **The memory** - one persistent event per battle worth remembering (someone on the player's side fell, went down
   or nearly died; or the enemies' health together was at least twice yours; or half a minute of fighting), so the battle
   stays in event history and memories after the summary has expired.

No extra LLM calls are made: the summary is built from what the game recorded.

Amounts are told in words ("took solid wounds", "dealt most of their side's damage") because language models recite
any figure they are given. Long lists of names are cut short, and an easy fight is told in a few lines.

## Other mods

None of these is required; each is picked up when present.

- **Injuries** - [Blade and Blunt](https://www.nexusmods.com/skyrimspecialedition/mods/34549) and
  [Wildcat](https://www.nexusmods.com/skyrimspecialedition/mods/1368). An injury a fighter picks up during the battle
  is told by its name, with whose blows did it when one landed just before; one they already had is told as brought
  into the fight. Another injury mod works too if its injury effects carry a keyword: add that keyword's editor id to
  `sInjuryKeywords` in the ini. Follower Death and Injury Chance marks its injuries differently; those are recognised too
  (`sInjurySources`).
- **Dismemberment** - [Dismembering Framework](https://www.nexusmods.com/skyrimspecialedition/mods/126203) for severed
  limbs, Next-Gen Decapitations for heads, and the game's own beheadings. Told with the kill: who beheaded whom, who severed a limb.

**Not compatible: [NOFF No Offensive Friendly Fire](https://www.nexusmods.com/skyrimspecialedition/mods/54527).** It takes
the game function this mod reads blows from and does not pass them on, so nobody's damage is seen and the player is
credited with every kill.

## Battle stats page (with Magelight UI)

With Magelight UI installed, the battles of this session (the last 10) can be looked at in figures: who dealt and took
the damage, kills, sneak attacks and kills made unseen, summons, healing, close calls and rescues, the enemies and how
each one ended, and what each of your party was told. Open it with:

- a hotkey, set on SkyrimNet's settings page ("Battle stats hotkey") or as `[Stats] sHotkey` in the ini;
- in VR, a VRIK gesture: VRIK's gesture settings list "Battle Summaries: battle stats";
- a follower, when you ask them how the last fight went;
- Magelight UI's own list of mod pages (1.11.0 or later): its key, PageUp by default, with no page open.

**Delete battle** removes the chosen battle from the page and stops its summary and its remembered event from being given to
NPCs. It doesn't touch what SkyrimNet recorded by itself: deaths, what was said, and memories already formed from them.
Battles remembered before 1.8.0 can't be removed from SkyrimNet this way.

Loading a save drops the battles that had not happened yet at that point, and those of another character.

Without Magelight UI none of this is there, and Battle Summaries works exactly as before.

## Settings

The settings most players change are on SkyrimNet's own settings page, under Battle Summaries among its plugins:
the wind-down between clashes, friendly fire, bystanders, damage numbers, how long a summary lasts, remembered
battles, injuries and dismemberment. A change made there takes effect when the next battle begins or a save is loaded, and takes precedence over the ini.

Everything is also in `SKSE/Plugins/BattleSummaries.ini`, read at game start:

| Setting | Default | Meaning |
|---|---|---|
| `[General] bEnabled` | true | Master switch |
| `fNearDeathHealthShare` | 0.15 | Below this share of health an actor counts as having come close to death |
| `fEndGraceSeconds` | 6 | The battle is over once nobody in it has been in combat for this long |
| `fMergeGapSeconds` | 20 | The wind-down: fighting that starts again within this long, where it was fought, continues the same battle (told as several clashes); 0 to 60 |
| `fTrackingRange` | 10000 | Actors further than this from the player (game units) are not tracked |
| `fWitnessRange` | 3500 | Bystanders this close when a battle ends know what happened in it |
| `[Summary] fSummaryGameHours` | 6 | How long after a battle its summary is still given to dialogue |
| `bShowNumbers` | false | Add raw damage and healing points to the summary |
| `bIgnoreFriendlyFire` | false | Harm from one's own side, or to a bystander caught in the crossfire during a fight: false tells it as an accident, true leaves it out |
| `bFollowersFightAsTeam` | true | Those who fought on your side read the results as one party, without belittling each other or themselves; false leaves rivalry and shame to them |
| `bShowShouts` | false | The shouts used in the battle and who used each one |
| `bGameTime` | true | Tell the battle's time on the game clock and its length in game time; off: its length in real time |
| `bShowMostUsed` | false | Each of the party's most used weapon and spell |
| `bMentionBystanders` | false | Someone harmed or killed without being a fighter: false leaves them out, true tells the one killed as not engaged in combat |
| `iMaxCompanionLines` | 6 | Most companions listed one by one |
| `iMaxEffectsPerList` | 6 | Most magic effects listed per fighter |
| `[Memory] bRememberBattles` | true | Register a remembered SkyrimNet event per battle worth remembering |
| `fMinEnemyStrength` / `fMinSeconds` | 2.0 / 30 | What makes a battle worth remembering when nobody was in danger: the enemies' health together, in times your own, or its length in seconds |
| `[OtherMods] bInjuries` | true | Tell injuries from injury mods |
| `sInjuryKeywords` | Blade and Blunt's, Wildcat's | Effects carrying one of these keywords (editor ids) are injuries |
| `sInjurySources` | Follower Death and Injury Chance's | Injuries marked by what carries them (Plugin.esp\|0xFormID; `=minor` or `=lasting`) |
| `bDismemberment` | true | Tell beheadings and severed limbs |
| `[Stats] sHotkey` | (none) | Opens the battle stats page (Magelight UI only): F7, K, Numpad5, ', Shift+K... |
| `[Debug] bVerboseLog` | false | One log line per damage, death, bleedout, effect and heal |

## Your own wording

Every phrase the mod writes can be reworded: a darker tone, a stricter one, or just words you like better.

**Step by step**

1. Find the mod's folder in your mod manager and open `SKSE/Plugins`. You will see
   `BattleSummaries_Text.default.ini`. It lists every phrase, grouped under headings. Leave this file as it is:
   each update replaces it.
2. In that same folder, create a new text file named `BattleSummaries_Text.ini`.
3. Copy the lines you want to change from the default file into yours, and reword them. Only the lines you copy are
   affected; everything else keeps its built-in wording.
4. Start a battle. Your file is read whenever a battle begins, so there is no need to restart the game.

**Example.** To call someone who was killed without fighting an innocent, your file needs just this one line:

```
killed.not_fighting = {name}, an innocent, {killed}.
```

**Rules**

- Words in `{braces}` are filled in by the mod. You may leave one out, but you cannot add one the phrase does not
  have in the default file.
- Keep each phrase on one line, and keep the name before the `=` exactly as it is.
- The `[headings]` are only there to help you find things. You do not need them in your file.

**Did it work?** Open `BattleSummaries.log` (see Troubleshooting). It says how many of your phrases are in force, and
names any line it could not use and why. A line it cannot use is skipped and the built-in wording is told.

**Undo.** Delete a line to get that phrase's built-in wording back, or delete your file to get all of it back.

Updating the mod never touches `BattleSummaries_Text.ini`. If an update adds or renames a phrase, the new default
file shows it.

The framing around the summary, and the rule NPCs are given about it, is in the prompt file (see "How it works").

## Performance

The mod measures its own cost. Over an eight-minute dungeon run on Skyrim VR with four battles of up to eleven
fighters and the verbose log on, all of its work together came to 46 milliseconds, about 0.01% of one CPU core; the
slowest single step took 0.38 ms. Read the numbers from your own game with `BattleSummaries_Native.GetPerformance()`.

## Troubleshooting

`BattleSummaries.log` is written next to the other SKSE logs (`Documents/My Games/<Skyrim>/SKSE/`). It records each
battle as it begins and ends, with the paragraph that was remembered.

Papyrus functions for support and testing (`BattleSummaries_Native`):

- `GetStatus()` - the battle underway and the last three, with each participant's figures
- `GetSummaryText(actor)` - exactly what that actor would be told
- `GetLastMemory()` - the paragraph for the last battle
- `GetPerformance()` / `ResetPerformance()` - what the mod has cost since the game started
- `SetVerboseLog(true)` - per-event lines in the log for this session
- `DebugFakeRescue(actor)` - records an invented battle in which that actor was struck down and saved by the
  player, to try the dialogue side without a fight; never written to SkyrimNet's memory

## Building

Needs Visual Studio 2022 Build Tools, CMake, vcpkg, a [CommonLibVR](https://github.com/alandtse/CommonLibVR) (ng
branch) checkout and the [Caprica](https://github.com/Orvid/Caprica) Papyrus compiler.

```
copy local.env.example local.env      (set your paths)
powershell -File build.ps1            (Papyrus, offline tests, DLL)
bash deploy.sh                        (into the mod folders named in local.env; refuses while the game runs)
bash package.sh                       (release/Battle Summaries <version>.zip)
```

The battle model and its narrative (`src/plugin/src/Core.*`, `Narrative.*`) use no game types; `tests/tests.cpp`
replays fights against them and checks what each NPC is told. `build.ps1` runs those tests before it builds the DLL.

## License

Two parts: the code (the SKSE plugin, the Papyrus scripts, the ini, the build scripts) is MIT; the SkyrimNet content
(the manifest and the prompt in the mod's SkyrimNet layer) is under the SkyrimNet Plugin License 1.0, so that content
may be changed for your own game but shared only through the SkyrimNet plugin hub. See `LICENSE`,
`LICENSE-CONTENT.md` and `THIRD_PARTY_NOTICES.md`.

Battle Summaries is an independent add-on and not part of SkyrimNet.
