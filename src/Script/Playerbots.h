/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PLAYERBOTS_H
#define PLAYERBOTS_PLAYERBOTS_H

#include "AiObjectContext.h"
#include "Group.h"
#include "Pet.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotMgr.h"
#include "RandomPlayerbotMgr.h"
#include "SharedValueContext.h"
#include "Spell.h"
#include "SpellMgr.h"
#include "TravelNode.h"

std::vector<std::string> split(std::string const s, char delim);
void split(std::vector<std::string>& dest, std::string const str, char const* delim);
#ifndef WIN32
int strcmpi(char const* s1, char const* s2);
#endif

#define CAST_ANGLE_IN_FRONT (2.f * static_cast<float>(M_PI) / 3.f)
#define EMOTE_ANGLE_IN_FRONT (2.f * static_cast<float>(M_PI) / 6.f)

#define GET_PLAYERBOT_AI(object) sPlayerbotsMgr.GetPlayerbotAI(object)
#define GET_PLAYERBOT_MGR(object) sPlayerbotsMgr.GetPlayerbotMgr(object)

// Logic cost LG15: a value read by a string literal looks the name up once per call site: the macro's lambda keeps
// the site's handle (a function-local static, made at the site's first read) and the context answers by the handle's
// slot (AiObjectContext::ById). Any other name (a string, a pointer, a char buffer) is read by name as before
template <class T, std::size_t N, class Site>
Value<T>* AiValueRead(AiObjectContext* context, char const (&name)[N], Site site)
{
    return context->ById<T>(site(name));
}

template <class T, std::size_t N, class Site>
Value<T>* AiValueRead(AiObjectContext* context, char (&name)[N], Site /*site*/)
{
    return context->GetValue<T>(name);
}

template <class T, class Name, class Site>
Value<T>* AiValueRead(AiObjectContext* context, Name const& name, Site /*site*/)
{
    return context->GetValue<T>(name);
}

#define AI_VALUE_SITE(type, name)                                   \
    AiValueRead<type>(context, name,                                \
                      [](char const* literal) -> ValueHandle const& \
                      {                                             \
                          static ValueHandle const handle(literal); \
                          return handle;                            \
                      })

#define AI_VALUE(type, name) AI_VALUE_SITE(type, name)->Get()
#define AI_VALUE2(type, name, param) context->GetValue<type>(name, param)->Get()

#define AI_VALUE_LAZY(type, name) AI_VALUE_SITE(type, name)->LazyGet()
#define AI_VALUE2_LAZY(type, name, param) context->GetValue<type>(name, param)->LazyGet()

#define AI_VALUE_REF(type, name) AI_VALUE_SITE(type, name)->RefGet()

#define SET_AI_VALUE(type, name, value) AI_VALUE_SITE(type, name)->Set(value)
#define SET_AI_VALUE2(type, name, param, value) context->GetValue<type>(name, param)->Set(value)
#define RESET_AI_VALUE(type, name) AI_VALUE_SITE(type, name)->Reset()
#define RESET_AI_VALUE2(type, name, param) context->GetValue<type>(name, param)->Reset()

#define PAI_VALUE(type, name) sPlayerbotsMgr.GetPlayerbotAI(player)->GetAiObjectContext()->GetValue<type>(name)->Get()
#define PAI_VALUE2(type, name, param) \
    sPlayerbotsMgr.GetPlayerbotAI(player)->GetAiObjectContext()->GetValue<type>(name, param)->Get()
#define GAI_VALUE(type, name) sSharedValueContext.getGlobalValue<type>(name)->Get()
#define GAI_VALUE2(type, name, param) sSharedValueContext.getGlobalValue<type>(name, param)->Get()

#endif
