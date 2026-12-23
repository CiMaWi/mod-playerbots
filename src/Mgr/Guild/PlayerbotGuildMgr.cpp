/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PlayerbotGuildMgr.h"

#include "CharacterCache.h"
#include "Guild.h"
#include "GuildMgr.h"
#include "PlayerbotAIConfig.h"

bool PlayerbotGuildMgr::IsRealGuild(uint32 guildId) const
{
    Guild const* guild = sGuildMgr->GetGuildById(guildId);
    return guild && !sPlayerbotAIConfig.IsInRandomAccountList(
                        sCharacterCache->GetCharacterAccountIdByGuid(guild->GetLeaderGUID()));
}
