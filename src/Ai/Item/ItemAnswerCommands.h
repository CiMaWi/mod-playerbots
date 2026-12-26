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
// playerbots item answer <bot>: the item answer beside the item usage for every item of the bot's bags and bank
// (consolidation 4, CN20b): one TSV row per spare thing the usage sends to another outlet, with its cause, in
// item-answer-<start>.tsv under the logs folder. What full bags give up left it with CN20e2: both destroys ask the
// answer. The sale refreshes its memos; the reader writes nothing
bool HandleAnswerCommand(ChatHandler* handler, char const* args);
}  // namespace ItemAnswer

#endif
