/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ITEMANSWERCOMMANDS_H
#define _PLAYERBOT_ITEMANSWERCOMMANDS_H

class ChatHandler;

namespace ItemAnswer
{
// playerbots item answer <bot>: the new item answer beside what the old code answers for every item of the bot's bags
// and bank (consolidation 4, CN20b): one TSV row per difference with its cause, in item-answer-<start>.tsv under the
// logs folder. The old side refreshes its memos; the new reader writes nothing
bool HandleAnswerCommand(ChatHandler* handler, char const* args);
}  // namespace ItemAnswer

#endif
