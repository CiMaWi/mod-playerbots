/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RandomPlayerbotFactory.h"
#include "ArenaTeamConfig.h"
#include "LadderConfig.h"
#include "LoneKeys.h"
#include "PlayerbotsDatabase.h"
#include "AccountMgr.h"
#include "ArenaSeasonMgr.h"
#include "ArenaTeamFormation.h"
#include "ArenaTeamMgr.h"
#include "BotKind.h"
#include "BotProfileMgr.h"
#include "BotStores.h"
#include "ContentLocks.h"
#include "CharacterCache.h"
#include "DBCStores.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "DatabaseEnv.h"
#include "LadderMgr.h"
#include "LocaleColumns.h"
#include "Log.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotOperations.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "Population.h"
#include "PopulationPolicy.h"
#include "PopulationStream.h"
#include "RaceMgr.h"
#include "Random.h"
#include "RandomPlayerbotMgr.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "SocialMgr.h"
#include "StringFormat.h"
#include "Timer.h"
#include "World.h"

#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace
{
constexpr uint32 FactoryCharactersPerAccount = 10;  // CreateRandomBots fills an account up to this

// The classes the startup refill makes on the account, at most `limit`: those that may be made and that none of its
// characters has. By class, not by the count of characters: an account filled while no Death Knight may be made gets
// one once they may, and no second warrior meanwhile (startup, world thread)
std::vector<uint8> MissingClasses(uint32 accountId, uint32 limit)
{
    uint32 heldMask = 0;
    if (QueryResult result =
            CharacterDatabase.Query("SELECT DISTINCT class FROM characters WHERE account = {}", accountId))
    {
        do
        {
            heldMask |= 1 << (result->Fetch()[0].Get<uint8>() - 1);
        } while (result->NextRow());
    }

    std::vector<uint8> classes;
    for (uint8 cls = CLASS_WARRIOR; cls < MAX_CLASSES && classes.size() < limit; ++cls)
    {
        uint32 const classMask = 1 << (cls - 1);
        if ((heldMask & classMask) || !(classMask & CLASSMASK_ALL_PLAYABLE) || !sChrClassesStore.LookupEntry(cls))
            continue;

        if (classMask & sWorld->getIntConfig(CONFIG_CHARACTER_CREATING_DISABLED_CLASSMASK))
            continue;

        // GP20: no Death Knight while they may not be made
        if (cls == CLASS_DEATH_KNIGHT && !RandomPlayerbotFactory::DeathKnightMayBeMade())
            continue;

        classes.push_back(cls);
    }
    return classes;
}

// The characters the startup refill may make on each of `accounts` (account id, characters held; in account order):
// no limit unless the population follows the targets, then the roster accounts together only up to the roster's count
// while they hold no character, else none; an account's role is the type AssignAccountTypes stored for it
// (PopulationPolicy::RefillTarget, RefillPlan; startup, world thread)
std::vector<uint32> RefillLimits(std::vector<std::pair<uint32, uint32>> const& accounts)
{
    if (!BotKind::FollowsTargets())
        return std::vector<uint32>(accounts.size(), PopulationPolicy::RefillNoLimit);

    std::unordered_map<uint32, uint8> stored;
    if (PreparedQueryResult result =
            PlayerbotsDatabase.Query(PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_ACCOUNT_TYPE)))
    {
        do
        {
            Field* fields = result->Fetch();
            stored[fields[0].Get<uint32>()] = fields[1].Get<uint8>();
        } while (result->NextRow());
    }

    std::vector<PopulationPolicy::RefillRole> roles;
    for (auto const& account : accounts)
    {
        auto const it = stored.find(account.first);
        switch (it == stored.end() ? 0 : it->second)
        {
            case 1:
                roles.push_back(PopulationPolicy::RefillRole::Roster);
                break;
            case 2:
                roles.push_back(PopulationPolicy::RefillRole::AddClass);
                break;
            default:
                roles.push_back(PopulationPolicy::RefillRole::Spare);
                break;
        }
    }

    std::vector<PopulationPolicy::RefillAccount> list;
    uint32 held = 0;
    uint32 rosterAccounts = 0;
    for (size_t i = 0; i < accounts.size(); ++i)
    {
        list.push_back({accounts[i].second, roles[i]});
        if (roles[i] == PopulationPolicy::RefillRole::Roster)
        {
            held += accounts[i].second;
            ++rosterAccounts;
        }
    }

    // The roster's count while the roster accounts hold no character, else none; plus main's ladder pool as
    // CalculateTotalAccountCount has it
    uint32 const ladderPool =
        sPlayerbotAIConfig.Ladder.Role == LADDER_ROLE_MAIN ? 2 * sPlayerbotAIConfig.Ladder.PoolTeams : 0;
    // While the level-1 stream is on it fills the roster: a start makes none of it (GP13)
    uint32 const target = PopulationPolicy::RefillTarget(Population::RosterBotCount(sPlayerbotAIConfig.MaxRandomBots),
                                                         held, ladderPool, Population::StreamOn());

    std::vector<uint32> const plan = PopulationPolicy::RefillPlan(list, true, target, FactoryCharactersPerAccount);
    uint32 making = 0;
    for (size_t i = 0; i < plan.size(); ++i)
        if (roles[i] == PopulationPolicy::RefillRole::Roster)
            making += plan[i];

    uint32 const slots = rosterAccounts * FactoryCharactersPerAccount;
    LOG_INFO("playerbots",
             "[Population] startup refill capped at the roster (Rotation on): {} characters on {} "
             "roster accounts, target {}, making {}, {} slots spare for a resize{}",
             held, rosterAccounts, target, making, slots > held + making ? slots - held - making : 0,
             Population::StreamOn() ? "; the level-1 stream fills the roster" : "");
    return plan;
}
}  // namespace

void RandomPlayerbotFactory::LoadLocalizedNameColumns()
{
    LocaleConstant const locale = sWorld->GetDefaultDbcLocale();
    auto hasDefaultLocaleColumn = [locale](std::string const& table)
    {
        for (LocaleColumn const& localeColumn : GetLocaleColumns(CharacterDatabase, table,
                 [](LocaleConstant columnLocale) { return std::string("name_") + localeNames[columnLocale]; }))
        {
            if (localeColumn.Locale == locale)
                return true;
        }

        return false;
    };

    _guildNamesLocalized = hasDefaultLocaleColumn("playerbots_guild_names");
    _arenaTeamNamesLocalized = hasDefaultLocaleColumn("playerbots_arena_team_names");
}

std::string RandomPlayerbotFactory::GetGuildNameSelector(std::string const& column)
{
    return GetLocalizedNameSelector(_guildNamesLocalized, column);
}

std::string RandomPlayerbotFactory::GetArenaTeamNameSelector(std::string const& column)
{
    return GetLocalizedNameSelector(_arenaTeamNamesLocalized, column);
}

std::string RandomPlayerbotFactory::GetLocalizedNameSelector(bool localized, std::string const& column)
{
    if (!localized)
        return column;

    LocaleConstant const locale = sWorld->GetDefaultDbcLocale();

    // Fall back to the enUS column when the localized one is NULL or empty
    return Acore::StringFormat("COALESCE(NULLIF({}_{}, ''), {})", column, localeNames[locale], column);
}

constexpr RandomPlayerbotFactory::NameRaceAndGender RandomPlayerbotFactory::CombineRaceAndGender(uint8 race,
                                                                                                uint8 gender)
{
    NameRaceAndGender baseIndex;
    switch (race)
    {
        case RACE_ORC:        baseIndex = NameRaceAndGender::OrcMale; break;
        case RACE_DWARF:      baseIndex = NameRaceAndGender::DwarfMale; break;
        case RACE_NIGHTELF:   baseIndex = NameRaceAndGender::NightelfMale; break;
        case RACE_TAUREN:     baseIndex = NameRaceAndGender::TaurenMale; break;
        case RACE_GNOME:      baseIndex = NameRaceAndGender::GnomeMale; break;
        case RACE_TROLL:      baseIndex = NameRaceAndGender::TrollMale; break;
        case RACE_BLOODELF:   baseIndex = NameRaceAndGender::BloodelfMale; break;
        case RACE_DRAENEI:    baseIndex = NameRaceAndGender::DraeneiMale; break;
        case RACE_HUMAN:
        case RACE_UNDEAD_PLAYER:
        default:
            baseIndex = NameRaceAndGender::GenericMale;
            break;
    }

    return static_cast<NameRaceAndGender>(static_cast<uint8>(baseIndex) +
                                          ((gender >= GENDER_NONE) ? static_cast<uint8>(GENDER_MALE) : gender));
}

bool RandomPlayerbotFactory::IsValidRaceClassCombination(uint8 race, uint8 cls, uint32 expansion)
{
    // skip expansion races if not playing with expansion
    if (expansion < EXPANSION_THE_BURNING_CRUSADE && (race == RACE_BLOODELF || race == RACE_DRAENEI))
        return false;

    // skip expansion classes if not playing with expansion
    if (expansion < EXPANSION_WRATH_OF_THE_LICH_KING && cls == CLASS_DEATH_KNIGHT)
        return false;

    PlayerInfo const* info = sObjectMgr->GetPlayerInfo(race, cls);
    return info != nullptr;
}

Player* RandomPlayerbotFactory::CreateRandomBot(
    WorldSession* session, uint8 cls, std::unordered_map<NameRaceAndGender, std::vector<std::string>>& nameCache,
    uint8 wantedRace)
{
    LOG_DEBUG("playerbots", "Creating a new random bot for class: {}", cls);
    // GP20: no creation path makes a Death Knight while they may not be made
    if (cls == CLASS_DEATH_KNIGHT && !DeathKnightMayBeMade())
    {
        LOG_ERROR("playerbots",
                  "No Death Knight is made: Playerbots.DisableDeathKnightLogin, the expansion or the "
                  "level cap forbids them");
        return nullptr;
    }

    std::vector<uint8> raceOptions;
    if (wantedRace)
    {
        // The level-1 stream's pick (GP13): the race is given, its faction and name list follow
        if (!((1 << (wantedRace - 1)) & sWorld->getIntConfig(CONFIG_CHARACTER_CREATING_DISABLED_RACEMASK)) &&
            IsValidRaceClassCombination(wantedRace, cls, sWorld->getIntConfig(CONFIG_EXPANSION)))
            raceOptions.push_back(wantedRace);
    }
    else
    {
        const bool alliance = static_cast<bool>(urand(0, 1));

        for (uint8 race = RACE_HUMAN; race < sRaceMgr->GetMaxRaces(); ++race)
        {
            // skip disabled with config races
            if ((1 << (race - 1)) & sWorld->getIntConfig(CONFIG_CHARACTER_CREATING_DISABLED_RACEMASK))
                continue;

            // Try to get 50/50 faction distribution for random bot population balance.
            // Without this check, races from the faction with more class options would dominate.
            if (alliance == IsAlliance(race))
            {
                if (IsValidRaceClassCombination(race, cls, sWorld->getIntConfig(CONFIG_EXPANSION)))
                    raceOptions.push_back(race);
            }
        }
    }

    if (raceOptions.empty())
    {
        if (wantedRace)
            LOG_ERROR("playerbots", "Race {} is disabled or not available for class: {}", wantedRace, cls);
        else
            LOG_ERROR("playerbots", "No races are available for class: {}", cls);
        return nullptr;
    }

    const uint8 race = raceOptions[urand(0, raceOptions.size() - 1)];
    const uint8 gender = urand(0, 1) ? GENDER_MALE : GENDER_FEMALE;
    const auto raceAndGender = CombineRaceAndGender(race, gender);

    std::string name;
    if (!sPlayerbotAIConfig.Lone.TestNamePrefix.empty())
        name = CreateTestBotName();
    else if (!nameCache.empty())
    {
        if (nameCache[raceAndGender].empty())
        {
            LOG_ERROR("playerbots", "No names found for the specified race: {} and gender: {}",
                    race, gender);
            return nullptr;
        }

        uint32 i = urand(0, nameCache[raceAndGender].size() - 1);
        name = nameCache[raceAndGender][i];
        swap(nameCache[raceAndGender][i], nameCache[raceAndGender].back());
        nameCache[raceAndGender].pop_back();
    }
    else
    {
        name = CreateRandomBotName(raceAndGender);
    }

    if (name.empty())
    {
        LOG_ERROR("playerbots", "Failed to get a valid random bot name");
        return nullptr;
    }

    std::vector<uint8> skinColors, facialHairTypes;
    std::vector<std::pair<uint8, uint8>> faces, hairs;
    for (CharSectionsEntry const* charSection : sCharSectionsStore)
    {
        if (charSection->RaceID != race || charSection->SexID != gender)
            continue;

        if (!(charSection->Flags & SECTION_FLAG_PLAYER))  // e.g. NPC-only hair styles
            continue;

        if ((charSection->Flags & SECTION_FLAG_DEATH_KNIGHT) && cls != CLASS_DEATH_KNIGHT)
            continue;

        switch (charSection->BaseSection)
        {
            case SECTION_TYPE_SKIN:
                skinColors.push_back(charSection->ColorIndex);
                break;
            case SECTION_TYPE_FACE:
                faces.push_back(std::pair<uint8, uint8>(charSection->VariationIndex, charSection->ColorIndex));
                break;
            case SECTION_TYPE_FACIAL_HAIR:
                facialHairTypes.push_back(charSection->VariationIndex);
                break;
            case SECTION_TYPE_HAIR:
                hairs.push_back(std::pair<uint8, uint8>(charSection->VariationIndex, charSection->ColorIndex));
                break;
        }
    }

    if (faces.empty() || hairs.empty())
    {
        LOG_ERROR("playerbots", "No player-selectable face or hair in CharSections for race {}, gender {}", race,
                  gender);
        return nullptr;
    }

    //uint8 skinColor = skinColors[urand(0, skinColors.size() - 1)]; //not used, line marked for removal.
    std::pair<uint8, uint8> face = faces[urand(0, faces.size() - 1)];
    std::pair<uint8, uint8> hair = hairs[urand(0, hairs.size() - 1)];

    bool excludeCheck = (race == RACE_TAUREN) || (race == RACE_DRAENEI) ||
                        (gender == GENDER_FEMALE && race != RACE_NIGHTELF && race != RACE_UNDEAD_PLAYER);
    uint8 facialHair =
        (excludeCheck || facialHairTypes.empty()) ? 0 : facialHairTypes[urand(0, facialHairTypes.size() - 1)];

    std::unique_ptr<CharacterCreateInfo> characterInfo = std::make_unique<CharacterCreateInfo>(
        name, race, cls, gender, face.second, face.first, hair.first, hair.second, facialHair);

    Player* player = new Player(session);
    player->GetMotionMaster()->Initialize();
    if (!player->Create(sObjectMgr->GetGenerator<HighGuid::Player>().Generate(), characterInfo.get()))
    {
        player->CleanupsBeforeDelete();
        delete player;

        LOG_ERROR("playerbots", "Unable to create random bot - name: \"{}\", race: {}, class: {}",
                name.c_str(), race, cls);
        return nullptr;
    }

    player->setCinematic(2);
    player->SetAtLoginFlag(AT_LOGIN_NONE);

    if (cls == CLASS_DEATH_KNIGHT)
    {
        player->learnSpell(50977, false);
    }

    LOG_DEBUG("playerbots", "Random bot created - name: \"{}\", race: {}, class: {}",
            name.c_str(), race, cls);

    return player;
}

std::string const RandomPlayerbotFactory::CreateRandomBotName(NameRaceAndGender raceAndGender)
{
    std::string botName = "";
    int tries = 3;
    while (--tries)
    {
        QueryResult result = CharacterDatabase.Query(
            "SELECT n.name "
            "FROM playerbots_names n "
            "LEFT OUTER JOIN characters c ON c.name = n.name "
            "WHERE c.guid IS NULL and n.gender = '{}' "
            "ORDER BY RAND() LIMIT 1",
            static_cast<uint8>(raceAndGender));
        if (!result)
        {
            break;
        }

        Field* fields = result->Fetch();
        botName = fields[0].Get<std::string>();
        if (ObjectMgr::CheckPlayerName(botName) == CHAR_NAME_SUCCESS)  // Checks for reservation & profanity, too
        {
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHECK_NAME);
            stmt->SetData(0, botName);

            if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
                continue;

            return botName;
        }
    }

    // CONLANG NAME GENERATION
    LOG_ERROR("playerbots", "No more names left for random bots. Attempting conlang name generation.");
    const std::string groupCategory = "SCVKRU";
    const std::string groupFormStart[2][4] = {{"SV", "SV", "VK", "RV"}, {"V", "SU", "VS", "RV"}};
    const std::string groupFormMid[2][6] = {{"CV", "CVC", "CVC", "CVK", "VC", "VK"},
                                            {"CV", "CVC", "CVK", "KVC", "VC", "KV"}};
    const std::string groupFormEnd[2][4] = {{"CV", "VC", "VK", "CV"}, {"RU", "UR", "VR", "V"}};
    const std::string groupLetter[2][6] = {
        // S           C                            V               K           R         U
        {"dtspkThfS", "bcCdfghjkmnNqqrrlsStTvwxyz", "aaeeiouA", "ppttkkbdg", "lmmnrr", "AEO"},
        {"dtskThfS", "bcCdfghjkmmnNqrrlssStTvwyz", "aaaeeiiuAAEIO", "ppttkbbdg", "lmmnrrr", "AEOy"}};
    const std::string replaceRule[2][17] = {
        {"ST", "ka", "ko", "ku", "kr", "S", "T", "C", "N", "jj", "AA", "AI", "A", "E", "O", "I", "aa"},
        {"sth", "ca", "co", "cu", "cr", "sh", "th", "ch", "ng", "dg", "A", "ayu", "ai", "ei", "ou", "iu", "ae"}};

    const auto gender = static_cast<uint8>(raceAndGender) % 2;

    tries = 10;
    while (--tries)
    {
        botName.clear();
        // Build name from groupForms
        // Pick random start group
        botName = groupFormStart[gender][rand() % 4];
        // Pick up to 2 and then up to 1 additional middle group
        for (int i = 0; i < rand() % 3 + rand() % 2; i++)
        {
            botName += groupFormMid[gender][rand() % 6];
        }
        // Pick up to 1 end group
        botName += rand() % 2 ? groupFormEnd[gender][rand() % 4] : "";
        // If name is single letter add random end group
        botName += (botName.size() < 2) ? groupFormEnd[gender][rand() % 4] : "";

        // Replace Catagory value with random Letter from that Catagory's Letter string for a given bot gender
        for (size_t i = 0; i < botName.size(); i++)
        {
            botName[i] = groupLetter[gender][groupCategory.find(botName[i])]
                                    [rand() % groupLetter[gender][groupCategory.find(botName[i])].size()];
        }

        // Itterate over replace rules
        for (int i = 0; i < 17; i++)
        {
            int j = botName.find(replaceRule[0][i]);
            while (j > -1)
            {
                botName.replace(j, replaceRule[0][i].size(), replaceRule[1][i]);
                j = botName.find(replaceRule[0][i]);
            }
        }

        // Capitalize first letter
        botName[0] -= 32;

        if (ObjectMgr::CheckPlayerName(botName) != CHAR_NAME_SUCCESS) // Checks for reservation & profanity, too
        {
            botName.clear();
            continue;
        }
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHECK_NAME);
        stmt->SetData(0, botName);

        if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
        {
            botName.clear();
            continue;
        }
        return botName;
    }

    // TRUE RANDOM NAME GENERATION
    LOG_ERROR("playerbots", "Con​lang name generation failed. True random name fallback.");
    tries = 10;
    while (--tries)
    {
        for (uint8 i = 0; i < 10; i++)
        {
            botName += (i == 0 ? 'A' : 'a') + rand() % 26;
        }
        if (ObjectMgr::CheckPlayerName(botName) != CHAR_NAME_SUCCESS)  // Checks for reservation & profanity, too
        {
            botName.clear();
            continue;
        }
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHECK_NAME);
        stmt->SetData(0, botName);

        if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
        {
            botName.clear();
            continue;
        }
        return botName;
    }
    LOG_ERROR("playerbots", "Random name generation failed.");
    botName.clear();
    return botName;
}

// Calculates the total number of required accounts, either using the specified randomBotAccountCount
// or determining it dynamically based on MaxRandomBots and AddClassAccountPoolSize.
// The system also factors in the types of existing account, as assigned by AssignAccountTypes().
uint32 RandomPlayerbotFactory::CalculateTotalAccountCount()
{
    // Reset account types if features are disabled
    // Reset is done here to precede needed accounts calculations
    if (sPlayerbotAIConfig.MaxRandomBots == 0 || sPlayerbotAIConfig.AddClassAccountPoolSize == 0)
    {
        if (sPlayerbotAIConfig.MaxRandomBots == 0)
        {
            PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_UPD_ACCOUNT_TYPE_UNASSIGN);
            stmt->SetData(0, uint8(1));
            PlayerbotsDatabase.DirectExecute(stmt);
            LOG_INFO("playerbots", "MaxRandomBots set to 0, any RNDbot accounts (type 1) will be unassigned (type 0)");
        }
        if (sPlayerbotAIConfig.AddClassAccountPoolSize == 0)
        {
            PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_UPD_ACCOUNT_TYPE_UNASSIGN);
            stmt->SetData(0, uint8(2));
            PlayerbotsDatabase.DirectExecute(stmt);
            LOG_INFO("playerbots", "AddClassAccountPoolSize set to 0, any AddClass accounts (type 2) will be unassigned (type 0)");
        }

        // Wait for DB to reflect the change, up to 1 second max. This is needed to make sure other logs don't show wrong info
        for (int waited = 0; waited < 1000; waited += 50)
        {
            PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_ACCOUNT_TYPE_COUNT_BY_TYPES);
            stmt->SetData(0, int32(sPlayerbotAIConfig.MaxRandomBots == 0 ? 1 : -1));
            stmt->SetData(1, int32(sPlayerbotAIConfig.AddClassAccountPoolSize == 0 ? 2 : -1));
            PreparedQueryResult res = PlayerbotsDatabase.Query(stmt);

            if (!res || res->Fetch()[0].Get<uint64>() == 0)
                break;

            std::this_thread::sleep_for(std::chrono::milliseconds(50));     // Extra 50ms fixed delay for safety.
        }
    }

    // Check existing account types
    uint32 existingRndBotAccounts = 0;
    uint32 existingAddClassAccounts = 0;
    uint32 existingUnassignedAccounts = 0;
    std::vector<uint32> unassignedAccounts;

    PlayerbotsDatabasePreparedStatement* typeStmt =
        PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_ACCOUNT_TYPE);
    PreparedQueryResult typeCheck = PlayerbotsDatabase.Query(typeStmt);
    if (typeCheck)
    {
        do
        {
            Field* fields = typeCheck->Fetch();
            uint32 accountId = fields[0].Get<uint32>();
            uint8 accountType = fields[1].Get<uint8>();

            if (accountType == 0)
                unassignedAccounts.push_back(accountId);
            else if (accountType == 1)
                ++existingRndBotAccounts;
            else if (accountType == 2)
                ++existingAddClassAccounts;
        } while (typeCheck->NextRow());
    }

    // AssignAccountTypes() adds an unassigned row for every bot account in the login database, which other realms
    // may share, so only unassigned accounts with characters in this realm count
    if (!unassignedAccounts.empty())
    {
        std::unordered_set<uint32> realmAccounts;
        if (QueryResult characterAccounts = CharacterDatabase.Query("SELECT DISTINCT account FROM characters"))
        {
            do
            {
                realmAccounts.insert(characterAccounts->Fetch()[0].Get<uint32>());
            } while (characterAccounts->NextRow());
        }

        for (uint32 accountId : unassignedAccounts)
            if (realmAccounts.count(accountId))
                ++existingUnassignedAccounts;

        if (existingUnassignedAccounts < unassignedAccounts.size())
            LOG_INFO("playerbots", "Ignoring {} unassigned random bot accounts without characters in this realm",
                     unassignedAccounts.size() - existingUnassignedAccounts);
    }

    // Determine divisor based on Death Knight availability and requested A&H faction ratio
    int divisor = CalculateAvailableCharsPerAccount();

    // Calculate max bots
    int maxBots = sPlayerbotAIConfig.MaxRandomBots;

    // Playerbots.Population.Rotation: accounts for the whole roster, above the online cap (with spare slots for a
    // resize when the refill is capped)
    maxBots = static_cast<int>(Population::RosterAccountBotCount(static_cast<uint32>(maxBots)));

    // Main's ladder pool may be away on arena servers, outside the online count
    if (sPlayerbotAIConfig.Ladder.Role == LADDER_ROLE_MAIN)
        maxBots += 2 * sPlayerbotAIConfig.Ladder.PoolTeams;

    // Calculate number of accounts needed for RNDbots
    // Result is rounded up for maxBots not cleanly divisible by the divisor
    uint32 neededRndBotAccounts = (maxBots + divisor - 1) / divisor;
    uint32 neededAddClassAccounts = sPlayerbotAIConfig.AddClassAccountPoolSize;

    // Start with existing total
    uint32 existingTotal = existingRndBotAccounts + existingAddClassAccounts + existingUnassignedAccounts;

    // Calculate shortfalls after using unassigned accounts
    uint32 availableUnassigned = existingUnassignedAccounts;
    uint32 additionalAccountsNeeded = 0;

    // Check RNDbot needs
    if (neededRndBotAccounts > existingRndBotAccounts)
    {
        uint32 rndBotShortfall = neededRndBotAccounts - existingRndBotAccounts;
        if (rndBotShortfall <= availableUnassigned)
            availableUnassigned -= rndBotShortfall;
        else
        {
            additionalAccountsNeeded += (rndBotShortfall - availableUnassigned);
            availableUnassigned = 0;
        }
    }

    // Check AddClass needs
    if (neededAddClassAccounts > existingAddClassAccounts)
    {
        uint32 addClassShortfall = neededAddClassAccounts - existingAddClassAccounts;
        if (addClassShortfall <= availableUnassigned)
            availableUnassigned -= addClassShortfall;
        else
        {
            additionalAccountsNeeded += (addClassShortfall - availableUnassigned);
            availableUnassigned = 0;
        }
    }

    // Return existing total plus any additional accounts needed
    uint32 calculatedTotal = existingTotal + additionalAccountsNeeded;

    // Manually set randomBotAccountCount meets the requirements
    if (sPlayerbotAIConfig.RandomBotAccountCount >= calculatedTotal)
        return sPlayerbotAIConfig.RandomBotAccountCount;
    // Manually set randomBotAccountCount doesn't meet the requirements. Using calculated value
    if (sPlayerbotAIConfig.RandomBotAccountCount > 0)
        LOG_WARN("playerbots", "RandomBotAccountCount ({}) is lower than the required calculated value ({}). Using the calculated value instead.",
            sPlayerbotAIConfig.RandomBotAccountCount, calculatedTotal);

    return calculatedTotal;
}

bool RandomPlayerbotFactory::DeathKnightMayBeMade()
{
    return PopulationPolicy::DeathKnightMayBeMade(
        sPlayerbotAIConfig.DisableDeathKnightLogin, sWorld->getIntConfig(CONFIG_EXPANSION),
        sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL), sWorld->getIntConfig(CONFIG_START_HEROIC_PLAYER_LEVEL));
}

uint32 RandomPlayerbotFactory::CalculateAvailableCharsPerAccount()
{
    // Death Knight availability (GP20: the one rule of every creation path)
    bool noDK = !DeathKnightMayBeMade();

    uint32 availableChars = noDK ? 9 : 10;

    uint32 hordeRatio = sPlayerbotAIConfig.RandomBotHordeRatio;
    uint32 allianceRatio = sPlayerbotAIConfig.RandomBotAllianceRatio;

    // horde : alliance = 50 : 50 -> 0%
    // horde : alliance = 0 : 50 -> 50%
    // horde : alliance = 10 : 50 -> 40%
    float unavailableRatio = static_cast<float>((std::max(hordeRatio, allianceRatio) - std::min(hordeRatio, allianceRatio))) /
        (std::max(hordeRatio, allianceRatio) * 2);

    // Conservative floor to ensure enough characters (may result in more accounts than needed).
    if (unavailableRatio != 0)
        availableChars = availableChars - availableChars * unavailableRatio;

    return availableChars;
}

void RandomPlayerbotFactory::CreateRandomBots()
{
    /* multi-thread here is meaningless? since the async db operations */

    if (sPlayerbotAIConfig.DeleteRandomBotAccounts)
    {
        // Collect bot account ids from the login database so the cleanup below
        // never needs a cross-database subquery (the login database may live on
        // a different server than the character database)
        std::vector<uint32> botAccounts;
        QueryResult accountResult = LoginDatabase.Query("SELECT id FROM account WHERE username LIKE '{}%%' ORDER BY id",
            sPlayerbotAIConfig.RandomBotAccountPrefix.c_str());
        if (accountResult)
        {
            do
            {
                botAccounts.push_back(accountResult->Fetch()->Get<uint32>());
            } while (accountResult->NextRow());
        }

        std::string botAccountIds;
        for (uint32 accountId : botAccounts)
        {
            if (!botAccountIds.empty())
                botAccountIds += ", ";
            botAccountIds += std::to_string(accountId);
        }
        if (botAccountIds.empty())
            botAccountIds = "0";    // account ids start at 1, so this matches nothing

        LOG_INFO("playerbots", "Deleting all random bot characters and accounts ({} bot accounts found)...", botAccounts.size());

        // First execute all the cleanup SQL commands
        // Clear playerbots_random_bots and playerbots_account_type
        PlayerbotsDatabase.DirectExecute(PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_RANDOM_BOTS));
        PlayerbotsDatabase.DirectExecute(PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_ACCOUNT_TYPE));

        // Get the character database name dynamically (used in same-server subqueries below)
        std::string characterDBName = CharacterDatabase.GetConnectionInfo()->database;

        // Delete all characters from bot accounts (by explicit id list, no cross-database subquery)
        CharacterDatabase.Execute("DELETE FROM characters WHERE account IN (" + botAccountIds + ")");

        // Wait for the characters to be deleted before proceeding to dependent deletes
        while (CharacterDatabase.QueueSize())
        {
            std::this_thread::sleep_for(1s);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));    // Extra 100ms fixed delay for safety.

        // Orphaned rows of every per-bot playerbots table (BotStores.h's list; guild tasks and the db store among them)
        BotStores::SweepPlayerbotsRows(characterDBName, botAccountIds);

        // Clean up orphaned records in character-related tables
        CharacterDatabase.Execute("DELETE FROM arena_team_member WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM arena_team WHERE arenaTeamId NOT IN (SELECT arenaTeamId FROM arena_team_member)");
        CharacterDatabase.Execute("DELETE FROM character_account_data WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM character_achievement WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM character_achievement_progress WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM character_action WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM character_arena_stats WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM character_aura WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM character_entry_point WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM character_glyphs WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM character_homebind WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM character_inventory WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM item_instance WHERE owner_guid NOT IN (SELECT guid FROM characters) AND owner_guid > 0");

        // Clean up pet data
        CharacterDatabase.Execute("DELETE FROM character_pet WHERE owner NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM pet_aura WHERE guid NOT IN (SELECT id FROM character_pet)");
        CharacterDatabase.Execute("DELETE FROM pet_spell WHERE guid NOT IN (SELECT id FROM character_pet)");
        CharacterDatabase.Execute("DELETE FROM pet_spell_cooldown WHERE guid NOT IN (SELECT id FROM character_pet)");

        // Clean up character data
        CharacterDatabase.Execute("DELETE FROM character_queststatus WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM character_queststatus_rewarded WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM character_reputation WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM character_skills WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM character_social WHERE friend NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM character_spell WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM character_spell_cooldown WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM character_talent WHERE guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM corpse WHERE guid NOT IN (SELECT guid FROM characters)");

        // Clean up group data
        CharacterDatabase.Execute("DELETE FROM `groups` WHERE leaderGuid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM group_member WHERE memberGuid NOT IN (SELECT guid FROM characters)");

        // Clean up mail
        CharacterDatabase.Execute("DELETE FROM mail WHERE receiver NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM mail_items WHERE receiver NOT IN (SELECT guid FROM characters)");

        // Clean up guild data
        CharacterDatabase.Execute("DELETE FROM guild WHERE leaderguid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM guild_bank_eventlog WHERE guildid NOT IN (SELECT guildid FROM guild)");
        CharacterDatabase.Execute("DELETE FROM guild_member WHERE guildid NOT IN (SELECT guildid FROM guild) OR guid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM guild_rank WHERE guildid NOT IN (SELECT guildid FROM guild)");

        // Clean up petition data
        CharacterDatabase.Execute("DELETE FROM petition WHERE ownerguid NOT IN (SELECT guid FROM characters)");
        CharacterDatabase.Execute("DELETE FROM petition_sign WHERE ownerguid NOT IN (SELECT guid FROM characters) OR playerguid NOT IN (SELECT guid FROM characters)");

        // Finally, delete the bot accounts themselves
        LOG_INFO("playerbots", "Deleting random bot accounts...");
        QueryResult results = LoginDatabase.Query("SELECT id FROM account WHERE username LIKE '{}%%'",
                                             sPlayerbotAIConfig.RandomBotAccountPrefix.c_str());
        int32 deletion_count = 0;
        if (results)
        {
            do
            {
                Field* fields = results->Fetch();
                uint32 accId = fields[0].Get<uint32>();
                LOG_DEBUG("playerbots", "Deleting account accID: {}({})...", accId, ++deletion_count);
                AccountMgr::DeleteAccount(accId);
            } while (results->NextRow());
        }

        uint32 timer = getMSTime();

        // After ALL deletions, make sure data is commited to DB
        LoginDatabase.Execute("COMMIT");
        CharacterDatabase.Execute("COMMIT");

        // Wait for all pending database operations to complete
        while (LoginDatabase.QueueSize() || CharacterDatabase.QueueSize() || PlayerbotsDatabase.QueueSize())
        {
            std::this_thread::sleep_for(1s);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));    // Extra 100ms fixed delay for safety.

        // Flush tables to ensure all data in memory are written to disk
        LoginDatabase.Execute("FLUSH TABLES");
        CharacterDatabase.Execute("FLUSH TABLES");
        PlayerbotsDatabase.DirectExecute("FLUSH TABLES");

        LOG_INFO("playerbots", ">> Random bot accounts and data deleted in {} ms", GetMSTimeDiffToNow(timer));
        LOG_INFO("playerbots", "Please reset the Playerbots.DeleteRandomBotAccounts to 0 and restart the server...");
        World::StopNow(SHUTDOWN_EXIT_CODE);
        return;
    }

    LOG_INFO("playerbots", "Creating random bot accounts...");
    std::unordered_map<NameRaceAndGender, std::vector<std::string>> nameCache;
    std::vector<std::future<void>> account_creations;
    int account_creation = 0;

    // Calculates the total number of required accounts.
    uint32 totalAccountCount = CalculateTotalAccountCount();
    uint32 timer = getMSTime();

    for (uint32 accountNumber = 0; accountNumber < totalAccountCount; ++accountNumber)
    {
        std::ostringstream out;
        out << sPlayerbotAIConfig.RandomBotAccountPrefix << accountNumber;
        std::string const accountName = out.str();

        LoginDatabasePreparedStatement* stmt = LoginDatabase.GetPreparedStatement(LOGIN_GET_ACCOUNT_ID_BY_USERNAME);
        stmt->SetData(0, accountName);
        PreparedQueryResult result = LoginDatabase.Query(stmt);
        if (result)
        {
            continue;
        }
        account_creation++;
        std::string password = "";
        if (sPlayerbotAIConfig.RandomBotRandomPassword)
        {
            for (int i = 0; i < 10; i++)
            {
                password += (char)urand('!', 'z');
            }
        }
        else
            password = accountName;

        sAccountMgr->CreateAccount(accountName, password);

        LOG_DEBUG("playerbots", "Account {} created for random bots", accountName.c_str());
    }
    if (account_creation)
    {
        LOG_INFO("playerbots", "Waiting for {} accounts loading into database ({} queries)...", account_creation, LoginDatabase.QueueSize());
        /* wait for async accounts create to make character create correctly */

        while (LoginDatabase.QueueSize())
        {
            std::this_thread::sleep_for(1s);
        }
        LOG_INFO("playerbots", ">> {} Accounts loaded into database in {} ms", account_creation, GetMSTimeDiffToNow(timer));
    }

    LOG_INFO("playerbots", "Creating random bot characters...");
    uint32 totalRandomBotChars = 0;
    std::vector<std::pair<Player*, uint32>> playerBots;
    std::vector<WorldSession*> sessionBots;
    int bot_creation = 0;
    timer = getMSTime();
    bool nameCached = false;

    // The accounts and their characters first: a capped refill plans over all of them
    std::vector<std::pair<uint32, uint32>> accounts;  // account id, characters held
    for (uint32 accountNumber = 0; accountNumber < totalAccountCount; ++accountNumber)
    {
        std::ostringstream out;
        out << sPlayerbotAIConfig.RandomBotAccountPrefix << accountNumber;
        std::string const accountName = out.str();

        LoginDatabasePreparedStatement* stmt = LoginDatabase.GetPreparedStatement(LOGIN_GET_ACCOUNT_ID_BY_USERNAME);
        stmt->SetData(0, accountName);
        PreparedQueryResult result = LoginDatabase.Query(stmt);
        if (!result)
            continue;

        Field* fields = result->Fetch();
        uint32 accountId = fields[0].Get<uint32>();

        sPlayerbotAIConfig.RandomBotAccounts.push_back(accountId);
        accounts.emplace_back(accountId, AccountMgr::GetCharactersCount(accountId));
    }

    // The assignment alone decides the account types; the refill reads what it stored
    sRandomPlayerbotMgr.AssignAccountTypes();

    std::vector<uint32> const limits = RefillLimits(accounts);
    for (size_t accountIndex = 0; accountIndex < accounts.size(); ++accountIndex)
    {
        uint32 const accountId = accounts[accountIndex].first;
        uint32 const count = accounts[accountIndex].second;
        if (count >= FactoryCharactersPerAccount || !limits[accountIndex])
        {
            continue;
        }

        std::vector<uint8> const classes =
            MissingClasses(accountId, std::min(FactoryCharactersPerAccount - count, limits[accountIndex]));
        if (classes.empty())
            continue;

        // Test names (Playerbots.RandomBotTestNamePrefix) need no name pool
        if (!nameCached && sPlayerbotAIConfig.Lone.TestNamePrefix.empty())
        {
            nameCached = true;
            LOG_INFO("playerbots", "Creating cache for names per gender and race...");
            QueryResult result = CharacterDatabase.Query("SELECT name, gender FROM playerbots_names");
            if (!result)
            {
                LOG_ERROR("playerbots", "No more unused names left");
                return;
            }
            do
            {
                Field* fields = result->Fetch();
                std::string name = fields[0].Get<std::string>();
                NameRaceAndGender raceAndGender = static_cast<NameRaceAndGender>(fields[1].Get<uint8>());
                if (sObjectMgr->CheckPlayerName(name) == CHAR_NAME_SUCCESS)
                {
                    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHECK_NAME);
                    stmt->SetData(0, name);

                    if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
                        continue;

                    nameCache[raceAndGender].push_back(name);
                }

            } while (result->NextRow());
        }

        LOG_DEBUG("playerbots", "Creating random bot characters for account: [{}/{}]", accountIndex + 1,
                  accounts.size());
        RandomPlayerbotFactory factory;

        WorldSession* session = new WorldSession(accountId, "", 0x0, nullptr, SEC_PLAYER, EXPANSION_WRATH_OF_THE_LICH_KING,
                                                time_t(0), LOCALE_enUS, 0, false, false, 0);
        sessionBots.push_back(session);

        for (uint8 const cls : classes)
        {
            Player* playerBot = factory.CreateRandomBot(session, cls, nameCache);
            if (!playerBot)
            {
                LOG_ERROR("playerbots", "Fail to create character for account {}", accountId);
                continue;
            }

            playerBot->SaveToDB(true, false);
            sCharacterCache->AddCharacterCacheEntry(playerBot->GetGUID(), accountId, playerBot->GetName(),
                                                    playerBot->getGender(), playerBot->getRace(),
                                                    playerBot->getClass(), playerBot->GetLevel());
            playerBot->CleanupsBeforeDelete();
            delete playerBot;
            bot_creation++;
        }
    }

    if (bot_creation)
    {
        LOG_INFO("playerbots", "Waiting for {} characters loading into database ({} queries)...", bot_creation, CharacterDatabase.QueueSize());
        /* wait for characters load into database, or characters will fail to loggin */
        while (CharacterDatabase.QueueSize())
        {
            std::this_thread::sleep_for(1s);
        }
        LOG_INFO("playerbots", ">> {} Characters loaded into database in {} ms", bot_creation, GetMSTimeDiffToNow(timer));
        Population::ReloadRoster();  // the roster may be loaded already
    }

    for (WorldSession* session : sessionBots)
        delete session;

    for (uint32 accountId : sPlayerbotAIConfig.RandomBotAccounts)
    {
        totalRandomBotChars += AccountMgr::GetCharactersCount(accountId);
    }

    LOG_INFO("server.loading", ">> {} random bot accounts with {} characters available",
            sPlayerbotAIConfig.RandomBotAccounts.size(), totalRandomBotChars);
}

std::string const RandomPlayerbotFactory::CreateRandomGuildName()
{
    std::string guildName = "";

    QueryResult result = CharacterDatabase.Query("SELECT MAX(name_id) FROM playerbots_guild_names");
    if (!result)
    {
        LOG_ERROR("playerbots", "No more names left for random guilds");
        return guildName;
    }

    Field* fields = result->Fetch();
    uint32 maxId = fields[0].Get<uint32>();

    uint32 id = urand(0, maxId);
    std::string nameExpr = GetGuildNameSelector("n.name");
    result = CharacterDatabase.Query(
        "SELECT {} FROM playerbots_guild_names n "
        "LEFT OUTER JOIN guild e ON e.name = {} "
        "WHERE e.guildid IS NULL AND n.name_id >= {} LIMIT 1",
        nameExpr, nameExpr, id);
    if (!result)
    {
        LOG_ERROR("playerbots", "No more names left for random guilds");
        return guildName;
    }

    fields = result->Fetch();
    guildName = fields[0].Get<std::string>();

    return guildName;
}

bool RandomPlayerbotFactory::IsBotArenaTeam(ArenaTeam const* team)
{
    if (!team)
        return false;

    ObjectGuid captainGuid = team->GetCaptain();
    if (!captainGuid || !captainGuid.IsPlayer())
        return false;

    uint32 accountId = sCharacterCache->GetCharacterAccountIdByGuid(captainGuid);
    return accountId && sPlayerbotAIConfig.IsInRandomAccountList(accountId);
}

void RandomPlayerbotFactory::LoadArenaTeamData()
{
    _configTargets = {
        {ARENA_TYPE_2v2, sPlayerbotAIConfig.RandomBotArenaTeam2v2Count},
        {ARENA_TYPE_3v3, sPlayerbotAIConfig.RandomBotArenaTeam3v3Count},
        {ARENA_TYPE_5v5, sPlayerbotAIConfig.RandomBotArenaTeam5v5Count},
    };

    _botArenaTeamRegistry.clear();

    LadderMgr& ladder = LadderMgr::Instance();
    bool const pool = ladder.PoolOn();
    for (auto const& [id, team] : sArenaTeamMgr->GetArenaTeams())
    {
        if (!IsBotArenaTeam(team))
            continue;

        // Main's ladder pool (Playerbots.Ladder.PoolTeams): its pairs stay out of the joins and the formation
        if (pool && LadderMgr::IsPoolTeam(team))
            continue;

        CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(team->GetCaptain());
        if (!entry)
            continue;

        ArenaType type = static_cast<ArenaType>(team->GetType());
        _botArenaTeamRegistry[type].push_back(id);
    }

    // Teams away on an arena server still count against the targets, so creation does not replace them
    for (auto const& [type, target] : _configTargets)
    {
        std::vector<uint32> away;
        ladder.CollectAwayTeams(type, away);
        if (!away.empty())
            _botArenaTeamRegistry[type].insert(_botArenaTeamRegistry[type].end(), away.begin(), away.end());
    }

    _availableArenaTeamNames.clear();

    // Join on the localized name so already-taken localized names are filtered out
    std::string nameExpr = GetArenaTeamNameSelector("n.name");
    QueryResult result = CharacterDatabase.Query(
        "SELECT {} FROM playerbots_arena_team_names n "
        "LEFT OUTER JOIN arena_team e ON e.name = {} "
        "WHERE e.arenateamid IS NULL",
        nameExpr, nameExpr);

    if (!result)
    {
        LOG_WARN("playerbots", "No arena team names left in playerbots_arena_team_names");
        return;
    }

    do
    {
        Field* fields = result->Fetch();
        _availableArenaTeamNames.push_back(fields[0].Get<std::string>());
    } while (result->NextRow());

    for (size_t i = _availableArenaTeamNames.size() - 1; i > 0; --i)
    {
        size_t j = urand(0, i);
        std::swap(_availableArenaTeamNames[i], _availableArenaTeamNames[j]);
    }

    LOG_INFO("playerbots", "Loaded {} available arena team names", _availableArenaTeamNames.size());
}

bool RandomPlayerbotFactory::IsEligibleForBotArenaTeam(Player* bot)
{
    if (!bot || !bot->GetSession())
        return false;

    uint32 const accountId = bot->GetSession()->GetAccountId();
    if (!sPlayerbotAIConfig.IsInRandomAccountList(accountId))
        return false;

    if (sRandomPlayerbotMgr.IsAddClassAccount(accountId))
        return false;

    if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot))
    {
        if (botAI->HasGameClientMaster())
            return false;
    }

    return ContentLocks::ArenaTeamAllowed(ContentLocks::Current(), bot->GetLevel(), bot->getClass(),
                                          sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL));
}

bool RandomPlayerbotFactory::SameArenaBracket(uint8 level, uint8 otherLevel)
{
    PvPDifficultyEntry const* a = GetBattlegroundBracketByLevel(559, level);  // arena brackets (Nagrand Arena)
    PvPDifficultyEntry const* b = GetBattlegroundBracketByLevel(559, otherLevel);
    return a && b && a->GetBracketId() == b->GetBracketId();
}

void RandomPlayerbotFactory::AssignBotToArenaTeam(Player* bot)
{
    if (!IsEligibleForBotArenaTeam(bot))
        return;

    if (sPlayerbotAIConfig.DeleteRandomBotArenaTeams)
        return;

    for (uint8 arenaSlot = ARENA_SLOT_2v2; arenaSlot <= ARENA_SLOT_5v5; ++arenaSlot)
    {
        if (bot->GetArenaTeamId(arenaSlot))
            return;
    }

    PlayerbotWorldThreadProcessor::instance().QueueOperation(
        std::make_unique<ArenaTeamAssignOperation>(bot->GetGUID()));
}

void RandomPlayerbotFactory::AssignBotToArenaTeamInternal(Player* bot, uint32 excludedTeamId)
{
    // Check if bot has team, only one per bot to avoid queue conflicts
    for (uint8 arenaSlot = ARENA_SLOT_2v2; arenaSlot <= ARENA_SLOT_5v5; ++arenaSlot)
    {
        if (bot->GetArenaTeamId(arenaSlot) ||
            sCharacterCache->GetCharacterArenaTeamIdByGuid(bot->GetGUID(), arenaSlot))
            return;
    }

    // Main's ladder pool takes the free bots at the maximum level while it is short
    if (LadderMgr::Instance().PoolWants(bot))
        return;

    TeamId const botTeam = bot->GetTeamId();

    // Randomize type order so no single type starves the others
    std::array<ArenaType, 3> order{ARENA_TYPE_2v2, ARENA_TYPE_3v3, ARENA_TYPE_5v5};
    for (size_t i = order.size() - 1; i > 0; --i)
        std::swap(order[i], order[urand(0, i)]);

    std::vector<ArenaTeam*> candidates;
    for (ArenaType type : order)
        CollectJoinableBotArenaTeams(type, botTeam, bot->GetLevel(), candidates);

    // Playerbots.ArenaTeam.Formation.Enable: the best-fitting team instead of a random one
    if (ArenaTeamFormation::IsActive())
    {
        if (ArenaTeamFormation::Instance().JoinBestTeam(bot, candidates, excludedTeamId))
            return;

        candidates.clear();
    }

    for (size_t i = candidates.size(); i > 0; --i)
    {
        size_t const index = urand(0, i - 1);
        ArenaTeam* team = candidates[index];
        candidates[index] = candidates[i - 1];

        if (!team->AddMember(bot->GetGUID()))
        {
            LOG_DEBUG("playerbots", "Failed to add bot {} to arena team '{}', trying next candidate",
                      bot->GetName(), team->GetName());
            continue;
        }

        SeedTeamRating(team);
        return;
    }

    // No joinable team available, create one if under target count
    for (ArenaType type : order)
    {
        if (GetBotArenaTeamCount(type) < _configTargets[type])
        {
            CreateBotArenaTeam(bot, type);
            if (ArenaTeamFormation::IsActive())
            {
                if (ArenaTeam const* team = sArenaTeamMgr->GetArenaTeamByCaptain(bot->GetGUID(), type))
                    ArenaTeamFormation::Instance().OnFounded(bot, team);
            }
            return;
        }
    }
}

void RandomPlayerbotFactory::CreateBotArenaTeam(Player* bot, ArenaType type)
{
    std::string teamName = CreateRandomArenaTeamName();
    if (teamName.empty())
        return;

    ArenaTeam* arenateam = new ArenaTeam();
    if (!arenateam->Create(bot->GetGUID(), type, teamName, 0, 0, 0, 0, 0))
    {
        LOG_ERROR("playerbots", "Error creating arena team {}", teamName);
        delete arenateam;
        _availableArenaTeamNames.push_back(std::move(teamName));
        return;
    }

    SetRandomRatingAndEmblem(arenateam);
    arenateam->SaveToDB();
    sArenaTeamMgr->AddArenaTeam(arenateam);
    _botArenaTeamRegistry[type].push_back(arenateam->GetId());

    LOG_DEBUG("playerbots", "Created {}v{} arena team '{}' with captain {}", type, type, teamName, bot->GetName());
}

void RandomPlayerbotFactory::SetRandomRatingAndEmblem(ArenaTeam* team)
{
    // The rating stays the core's start value: a bot team earns its rating (or ArenaTeam.Seed sets it)
    uint32 const backgroundColor = urand(0xFF000000, 0xFFFFFFFF);
    uint8 const emblemStyle = urand(0, 101);
    uint32 const emblemColor = urand(0xFF000000, 0xFFFFFFFF);
    uint8 const borderStyle = urand(0, 5);
    uint32 const borderColor = urand(0xFF000000, 0xFFFFFFFF);
    team->SetEmblem(backgroundColor, emblemStyle, emblemColor, borderStyle, borderColor);
}

uint32 RandomPlayerbotFactory::CreatePairArenaTeam(Player* founder, ObjectGuid captain, ObjectGuid partner)
{
    // A founder that is no member joins and leaves at once, so it needs a free 2v2 slot
    bool const founderIsCaptain = founder->GetGUID() == captain;
    if (!founderIsCaptain && (founder->GetArenaTeamId(ARENA_SLOT_2v2) ||
                              sCharacterCache->GetCharacterArenaTeamIdByGuid(founder->GetGUID(), ARENA_SLOT_2v2)))
        return 0;

    std::string teamName = CreateRandomArenaTeamName();
    if (teamName.empty())
        return 0;

    ArenaTeam* team = new ArenaTeam();
    if (!team->Create(founder->GetGUID(), ARENA_TYPE_2v2, teamName, 0, 0, 0, 0, 0))
    {
        LOG_ERROR("playerbots", "Error creating arena team {}", teamName);
        delete team;
        _availableArenaTeamNames.push_back(std::move(teamName));
        return 0;
    }

    sArenaTeamMgr->AddArenaTeam(team);
    bool const added = (founderIsCaptain || team->AddMember(captain)) && team->AddMember(partner);
    if (!founderIsCaptain)
    {
        if (added)
            team->SetCaptain(captain);

        team->DelMember(founder->GetGUID(), true);
    }

    if (!added)
    {
        LOG_ERROR("playerbots", "Ladder pool: arena team {} could not take its members; disbanded", teamName);
        team->Disband(nullptr);
        delete team;
        return 0;
    }

    SetRandomRatingAndEmblem(team);
    SeedTeamRating(team);

    team->SaveToDB(true);
    std::string captainName;
    std::string partnerName;
    sCharacterCache->GetCharacterNameByGuid(captain, captainName);
    sCharacterCache->GetCharacterNameByGuid(partner, partnerName);
    LOG_INFO("playerbots", "Ladder pool: arena team {} <{}> for {} and {}", team->GetId(), teamName, captainName,
             partnerName);
    return team->GetId();
}

uint32 RandomPlayerbotFactory::SeedRating(double meanPercentile, double spread, double noise)
{
    double const rating = 1500.0 + spread * (meanPercentile - 0.5) + noise;
    return static_cast<uint32>(std::clamp<long>(std::lround(rating), 0, 4000));
}

bool RandomPlayerbotFactory::SeedTeamRating(ArenaTeam* team)
{
    // Only at the team's start: complete and never played, so the earned ratings stay the core's afterwards
    if (!sPlayerbotAIConfig.ArenaTeamOptions.SeedEnable || !team || team->GetMembersSize() < team->GetType() ||
        team->GetStats().SeasonGames)
        return false;

    double sum = 0.0;
    for (ArenaTeamMember const& member : team->GetMembers())
        sum += BotProfileMgr::instance().Percentile(member.Guid.GetCounter());

    double const mean = sum / team->GetMembersSize();
    // Box-Muller on the core's random source: every team and run draws its own noise
    double const u1 = 1.0 - rand_norm();
    double const z = std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * 3.14159265358979323846 * rand_norm());
    uint32 const rating = SeedRating(mean, sPlayerbotAIConfig.ArenaTeamOptions.SeedSpread,
                                     z * sPlayerbotAIConfig.ArenaTeamOptions.SeedNoiseSd);
    team->SetRatingForAll(rating);
    for (ArenaTeamMember& member : team->GetMembers())
    {
        member.MatchMakerRating = static_cast<uint16>(rating);
        member.MaxMMR = std::max(member.MaxMMR, static_cast<uint16>(rating));
    }

    team->SaveToDB(true);
    LOG_DEBUG("playerbots", "Arena team {} <{}>: seeded rating {} (mean percentile {:.3f})", team->GetId(),
              team->GetName(), rating, mean);
    return true;
}

std::string RandomPlayerbotFactory::CreateTestBotName()
{
    // One counter per process; the in-memory character cache skips the names already taken (earlier runs), so a
    // rerun goes on after the last test name without a query
    static uint32 counter = 0;
    std::string const& prefix = sPlayerbotAIConfig.Lone.TestNamePrefix;
    size_t const room = MAX_PLAYER_NAME > prefix.size() ? MAX_PLAYER_NAME - prefix.size() : 0;
    while (true)
    {
        // Bijective base 26: a..z, aa..zz, aaa..; letters only, the core's name check rejects digits
        std::string letters;
        for (uint32 n = counter + 1; n; n = (n - 1) / 26)
            letters.insert(letters.begin(), static_cast<char>('a' + (n - 1) % 26));

        if (letters.size() > room)
        {
            LOG_ERROR("playerbots", "No test bot names left for the prefix {}", prefix);
            return "";
        }

        ++counter;
        std::string name = prefix + letters;
        // Three equal letters in a row, reserved and profane names fail here
        if (ObjectMgr::CheckPlayerName(name, true) != CHAR_NAME_SUCCESS)
            continue;

        if (!sCharacterCache->GetCharacterGuidByName(name).IsEmpty())
            continue;

        return name;
    }
}

bool RandomPlayerbotFactory::IsRegisteredBotArenaTeam(uint8 type, uint32 teamId)
{
    auto const it = _botArenaTeamRegistry.find(static_cast<ArenaType>(type));
    return it != _botArenaTeamRegistry.end() &&
           std::find(it->second.begin(), it->second.end(), teamId) != it->second.end();
}

uint32 RandomPlayerbotFactory::GetBotArenaTeamCount(ArenaType type)
{
    auto it = _botArenaTeamRegistry.find(type);
    return it != _botArenaTeamRegistry.end() ? static_cast<uint32>(it->second.size()) : 0;
}

void RandomPlayerbotFactory::CollectJoinableBotArenaTeams(ArenaType type, TeamId faction, uint8 level,
                                                          std::vector<ArenaTeam*>& out)
{
    auto it = _botArenaTeamRegistry.find(type);
    if (it == _botArenaTeamRegistry.end())
        return;

    // A formation roster may hold more members than the team size
    uint32 const capacity =
        ArenaTeamFormation::IsActive() ? ArenaTeamFormation::MaxRoster(type) : static_cast<uint32>(type);
    for (uint32 teamId : it->second)
    {
        ArenaTeam* team = sArenaTeamMgr->GetArenaTeamById(teamId);
        if (!team || team->GetMembersSize() >= capacity)
            continue;

        CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(team->GetCaptain());
        if (entry && Player::TeamIdForRace(entry->Race) == faction && SameArenaBracket(entry->Level, level))
            out.push_back(team);
    }
}

void RandomPlayerbotFactory::DeleteBotArenaTeams()
{
    LOG_INFO("playerbots", "Deleting random bot arena teams...");

    std::vector<uint32> teamsToDisband;
    for (auto const& [id, arenateam] : sArenaTeamMgr->GetArenaTeams())
    {
        if (IsBotArenaTeam(arenateam))
            teamsToDisband.push_back(id);
    }

    for (uint32 teamId : teamsToDisband)
    {
        ArenaTeam* team = sArenaTeamMgr->GetArenaTeamById(teamId);
        if (team)
            team->Disband(nullptr);
    }

    _botArenaTeamRegistry.clear();
    LOG_INFO("playerbots", "Deleted {} random bot arena teams", teamsToDisband.size());
}

// Mirrors the thresholds in ArenaTeam::AddMember.
static constexpr uint8 FIRST_MODERN_ARENA_SEASON = 6;
static constexpr uint32 LEGACY_ARENA_PERSONAL_START_RATING = 1500;
static constexpr uint32 ARENA_PERSONAL_RATING_THRESHOLD = 1000;

uint32 RandomPlayerbotFactory::ResetBotArenaTeamRatings(uint32& resetMembers)
{
    resetMembers = 0;

    // A fresh team carries the core's start rating for the current season (same rule as the ArenaTeam constructor).
    ArenaTeam const startTeam;
    uint32 const startRating = startTeam.GetRating();
    uint32 const startMmr = sWorld->getIntConfig(CONFIG_ARENA_START_MATCHMAKER_RATING);

    // Same rule as ArenaTeam::AddMember.
    uint32 startPersonal = 0;
    if (sWorld->getIntConfig(CONFIG_ARENA_START_PERSONAL_RATING) > 0)
        startPersonal = sWorld->getIntConfig(CONFIG_ARENA_START_PERSONAL_RATING);
    else if (sArenaSeasonMgr->GetCurrentSeason() < FIRST_MODERN_ARENA_SEASON)
        startPersonal = LEGACY_ARENA_PERSONAL_START_RATING;
    else if (startRating >= ARENA_PERSONAL_RATING_THRESHOLD)
        startPersonal = ARENA_PERSONAL_RATING_THRESHOLD;

    uint32 resetTeams = 0;
    for (auto const& [id, arenateam] : sArenaTeamMgr->GetArenaTeams())
    {
        if (!IsBotArenaTeam(arenateam))
            continue;

        ArenaTeamStats stats = arenateam->GetStats();
        stats.Rating = startRating;
        arenateam->SetArenaTeamStats(stats);

        for (ArenaTeamMember& member : arenateam->GetMembers())
        {
            member.PersonalRating = startPersonal;
            member.MatchMakerRating = startMmr;
            member.MaxMMR = startMmr;
            ++resetMembers;
        }

        arenateam->SaveToDB(true);
        ++resetTeams;
    }

    LOG_INFO("playerbots", "Reset {} random bot arena teams ({} members) to rating {}, personal rating {}, MMR {}",
             resetTeams, resetMembers, startRating, startPersonal, startMmr);
    return resetTeams;
}

std::string RandomPlayerbotFactory::CreateRandomArenaTeamName()
{
    if (_availableArenaTeamNames.empty())
    {
        LOG_ERROR("playerbots", "No more names left for random arena teams");
        return "";
    }

    std::string name = std::move(_availableArenaTeamNames.back());
    _availableArenaTeamNames.pop_back();
    return name;
}
