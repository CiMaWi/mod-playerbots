# AI engine

The Strategy-Trigger-Action engine under `src/Bot/Engine/`, used by everything in `src/Ai/`.
Read this before touching a strategy, action, trigger, value, multiplier, or `AiFactory.cpp`.

## How a bot ticks

- `Player::Update` calls the `OnPlayerAfterUpdate` hook, which drives `PlayerbotAI::UpdateAI` on
  the map thread. Bots on different maps run in parallel.
- Each bot owns three engines: `BOT_STATE_COMBAT`, `BOT_STATE_NON_COMBAT`, `BOT_STATE_DEAD`.
  State transitions happen only in `PlayerbotAI::DoNextAction()`.
- Several strategies are active at once. Each contributes triggers, actions, and multipliers into
  one relevance-ordered action queue; the highest-relevance possible and useful action runs.
- Values (`CalculatedValue`) cache with a `checkInterval`; triggers read cached values. Match the
  interval to how often the answer can change, not to how often it is read.

## Relevance bands

Declared in `src/Bot/Engine/Strategy/Strategy.h`:

| Band | Value | Use |
|---|---|---|
| `ACTION_BG` | 1 | battleground movement and objectives |
| `ACTION_DEFAULT` | 5 | default actions; must stay in this band |
| `ACTION_NORMAL` | 10 | rotation |
| `ACTION_HIGH` | 20 | rotation priorities |
| `ACTION_MOVE` | 30 | movement |
| `ACTION_INTERRUPT` | 40 | interrupts |
| `ACTION_DISPEL` | 50 | dispels |
| `ACTION_RAID` | 60 | boss mechanics |
| `ACTION_EMERGENCY` | 90 | survival |
| `ACTION_LIGHT_HEAL` / `MEDIUM` / `CRITICAL` | 10 / 20 / 30 | heals |
| pull sequence | 105–107 | reserved (`pull action`, `pull start`, `pull end`) |

Pick a named band plus a small offset (emergency offsets run up to 99). Never a bare float chosen
by racing existing actions, and nothing at or above the pull sequence.

## Multipliers and strategy groups

- Multipliers scale action relevance. Each strategy registers its multipliers in
  `InitMultipliers()`. Before an action is queued, the engine multiplies its relevance by every
  registered multiplier's `GetValue(action)`; the base class returns 1.0f. A result of 0 drops
  the action for that tick. Encounter multipliers match action types with `dynamic_cast` and
  return 0 for the actions a mechanic rules out.
- Sibling strategy groups (`NamedObjectContext<Strategy>(shared, true)`, e.g. follow / stay /
  guard / flee) are mutually exclusive. A strategy outside the group must not queue the group's
  actions.
- Shared code must not branch on strategy names. `botAI->HasStrategy("x")` belongs in the
  strategy's own files or in command handlers, not in base actions, shared values, or engine
  helpers.
- One action, one job. An `Execute()` that cascades through unrelated fallbacks re-implements the
  relevance queue; split it into separate actions.
- Boss AI objects are tied to the boss phase. A trigger, action or multiplier written for one
  phase checks that the phase is active, either through a shared helper or by bounding it on both sides in `IsActive()`. Objects that
  are not tied to a phase may overlap across phases: queueing conflicting
  actions.
- `getDefaultActions()` is pushed every tick at its own relevance, below anything a trigger
  queued. A combat strategy's list includes a lowest-relevance action that is almost always
  castable (`melee` for melee specs, `shoot` for casters). Without one, a tick in which no
  trigger fires and every rotation spell is on cooldown executes nothing, and a bot that has
  not yet started auto-attack or wanding contributes nothing until a trigger fires.

## Encounter tables of instance strategies

A bot plays with the rules of an encounter only when a person cleared it (`src/Bot/Engine/EncounterGate.h`,
`Playerbots.EncounterKnowledge`). A dungeon or raid strategy returns its table from `GetEncounterTable()`: one row for
each trigger, multiplier and target exclusion with its `DungeonEncounter` id, or `GENERAL` for ground danger, devices on
the way and creatures of no encounter. A rule of several encounters has a row for each. Without a table the bot gets the
strategy only when every encounter of its instance is open.

- A new rule of a strategy with a table needs its row. `tests/encounter-gate-selftest.cpp` reads the names from the
  source: write them as literals and add nodes with `triggers.push_back(new TriggerNode("...", ...))`.
- `AppendTargetExclusions` of such a strategy adds targets only through `Exclude(exclusions, "<row>", guid)`.
- A new instance strategy needs a line in `src/Bot/InstanceStrategies.h`.

## Words of the spec tables about an enemy player

A row of a spec table (`src/Bot/Engine/Table/SpecTable.h`) holds up to four terms. The terms below read what the bot has
seen of its enemies (`src/Ai/Awareness/EnemyPicture.h`): class, race, level, shown casts and auras. Talents, glyphs and
cooldowns that were not seen are never read. All of them are false for a creature, except `TargetIsCreature`.

| Term | Holds when |
|---|---|
| `TargetIsPlayer`, `TargetIsCreature` | the target is a player (a player's pet is a creature here), or not |
| `TargetStyle(styles)` | it fights as one of the `StyleBit`s; `Unknown` is a value of its own |
| `TargetReady(tools)`, `EnemyReady(tools)` | the target, or any enemy player near, may have such a tool ready |
| `TargetSpent(tools)` | the target was seen using it and it cannot be back yet; not the opposite of ready |
| `NoEnemyReady(tools)` | enemy players are near and none may have it ready |
| `TargetToSnare`, `TargetToCatch` | a slow helps against one who comes, or one who goes, and none stands on it |
| `TargetToDrain`, `TargetCasts` | a healer worth its mana, one who lives by its casts |
| `TargetSheds` | it can shed the control by a form |
| `FearableOnMe(styles)` | an enemy player of these styles is on the bot in reach, open to a fear as far as seen |

`Tool` and `Style` are in `src/Bot/Engine/Table/EnemyKinds.h`. Other code asks `EnemyPicture` itself; it answers from
kept values, so a trigger may ask on every tick.

## Wiring checklist

Unregistered names compile but never run. Before finishing any strategy, action, or trigger
change, confirm:

- New action names are registered in `src/Ai/Base/ActionContext.h` (`creators["name"]`) or the
  class's `src/Ai/Class/<Class>/<Class>AiObjectContext.cpp`.
- New trigger names are registered in `src/Ai/Base/TriggerContext.h` or the class context; new
  strategy names in `src/Ai/Base/StrategyContext.h` or the class context. `getName()` is unique.
- Chat-driven features are registered in `src/Ai/Base/ChatActionContext.h` and
  `ChatTriggerContext.h` and handled in `ChatCommandHandlerStrategy.cpp`.
- Something a conversation partner can ask a bot to do is an ability: one `Intent` value (append only) in
  `src/Bot/BridgeIntentEffect.h` and one row in `src/Bot/BridgeAbilities.cpp` (name, sentence, parameters, group
  rule, check, refusals, effect, lasting part, completion, state phrase). `Execute` does not change; the row's effect
  calls the playerbots action or planner goal; `IntentCount` (`src/Bot/BridgeAbilities.h`) counts the new value.
  mod-ollama-chat needs no edit: its stepped wire takes any act from the catalogue and a refusal reads in this table's
  word and sentence (`src/Bot/BridgeItemRule.h` words `use_item`'s, whose exact cause stays in the ItemUse row).
  A parameter's kind, the `Order` field that carries it (one parameter
  per field) and a unit's filter (whom its name may mean) are described in the header comment of
  `src/Bot/BridgeAbilities.h`; `RunRow` looks a name up (`src/Bot/BridgeNames.h`) after the common and group rules. A row with a new kind and no
  real row yet is proven on the selftest's test-only rows. Something a partner can ask a bot about is a topic: one
  `BotStateTopic` value (append only) in `src/Bot/BridgeBotState.h`, one row in `TopicTable`
  (`src/Bot/BridgeAbilities.h`: name, sentence, argument (at most one name of any kind), limit, `Lines` for a topic
  answering in-world sentences, as every new one does), its reader in `Readers` (`src/Bot/BridgeBotState.cpp`), the
  last value `TopicTableInOrder()` checks and the selftest's `wireTopics` list. mod-ollama-chat needs no edit: a topic
  from `Needs` on is answered in lines:
  `needs` (WU23, the fifteenth) words the upkeep rules' `NeedList`, which `Planner::BotNeedsNow` computes on the world
  thread for it and for `playerbots planner needs`; its formatter `src/Bot/BridgeNeedsTopic.h` is included only by
  `BridgeBotState.cpp` and the selftest, never by a central header. `Catalogue()` returns both tables as plain values
  and `CatalogueHash` their FNV-1a 64; a new row changes the hash, which is how the bridge sees the change.
  `professions` (WR18) words the bot's skill lines, what its kept path (`Planner::KeptPath`) works
  towards and what it lacks, in rank words only (`src/Bot/BridgeProfessionsTopic.h`); what it can make is `recipes`.
  `auction` (WA9, the last row; `src/Bot/BridgeAuctionTopic.h`, words only) tells what the bot has listed (a scan of
  the core's auctions by owner: complete after a restart, on demand only), what it looks for with its ceilings
  (`Planner::BuyListOf`) and its open bids; its own prices only, never a house's current offer.
- The traits wire (`input.traits`): `ReadBotPersonality` (`src/Bot/BridgeBotTraits.cpp`) gives `words`, `areas` (one
  per word, same order) and `interests`. A trait's area (talk, others, work, wants) is `TRAIT_AREAS` in
  `src/Ai/World/Rpg/TraitRules.h`, in the `Trait` enum's order; a new trait needs its entry (the build checks the
  count) and its group in `tests/trait-selftest.cpp`. mod-ollama-chat sends `areas` beside `words` only when it is as
  long as `words`. `playerbots bridge traits <bot>` prints what the bridge gets.
- Every `NextAction("...")`, `TriggerNode("...")`, and `engine->addStrategy("...")` matches a
  registered creator exactly. Default strategy sets live in `src/Bot/Factory/AiFactory.cpp`;
  instance strategies are added and removed in balance by `ApplyInstanceStrategies()`.
- A strategy that overrides `InitTriggers()` chains the parent's, or intentionally replaces it and
  says so.
- Removed features leave no orphaned `creators[]` entries behind, and a new primitive is not added
  next to an existing one (registered but unused) that already covers the same ground.
- A change that needs core edits belongs in a companion PR to
  `mod-playerbots/azerothcore-wotlk` and the module PR says so.

Check without a build: grep the creator tables for each new name, and grep `NextAction("`,
`TriggerNode("`, and `addStrategy("` for each consumer.
