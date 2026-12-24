/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <string>
#include <string_view>

#include "Chat.h"
#include "CommandShared.h"
#include "StringFormat.h"
#include "Tokenize.h"

namespace
{
// A console handler that puts `#<id> ` before every line and passes it to the handler that asked
class TaggedCliHandler : public CliHandler
{
public:
    TaggedCliHandler(ChatHandler& outer, uint32 id) : CliHandler(nullptr, nullptr), _outer(outer), _id(id) {}

    void SendSysMessage(std::string_view str, bool escapeCharacters) override
    {
        for (std::string_view line : Acore::Tokenize(str, '\n', true))
        {
            if (!line.empty() && line.back() == '\r')
                line.remove_suffix(1);
            _outer.SendSysMessage(Acore::StringFormat("#{} {}", _id, line), escapeCharacters);
        }
    }

private:
    ChatHandler& _outer;
    uint32 const _id;
};
}  // namespace

bool HandleDoCommand(ChatHandler* handler, uint32 id, Acore::ChatCommands::Tail command)
{
    // The command runs with console rights, so nobody with a session may reach it
    if (handler->GetSession() || dynamic_cast<TaggedCliHandler*>(handler))
    {
        handler->SendErrorMessage("`playerbots do` runs from the console only, and not inside itself");
        return false;
    }

    TaggedCliHandler tagged(*handler, id);
    bool const ok = tagged.ParseCommands(std::string_view(command)) && !tagged.HasSentErrorMessage();
    // Twice: on Linux a log row of another thread can tear a console row, and a reader waits for this one
    std::string const end = Acore::StringFormat("#{} end {}", id, ok ? "ok" : "error");
    handler->SendSysMessage(end);
    handler->SendSysMessage(end);
    return true;
}
