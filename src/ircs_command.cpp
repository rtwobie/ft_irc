#include "ircs_command.h"

#include <stdlib.h>
#include <unistd.h>

#include <sstream>
#include <vector>

#include "ircs_channel.h"
#include "ircs_client.h"
#include "ircs_client_io.h"
#include "ircs_event_loop.h"
#include "ircs_logger.h"

namespace ircs {
using log::Logger;

namespace {

void SendWelcome(Client *client, EventLoopContext *context)
{
    if (!client)
        return;

    const std::string full_client_id =
        client->nick_name + "!" + client->user_name + "@" + client->host_name;

    const std::string rpl_welcome = ":Welcome to the Internet Relay Network " + full_client_id;
    QueueNumericReply(client, kRplWelcome, rpl_welcome);

    const std::string rpl_yourhost =
        ":Your host is " + context->server_name + ", running version " + context->version;
    QueueNumericReply(client, kRplYourHost, rpl_yourhost);

    const std::string rpl_created = "This server was created " + context->creation_date;
    QueueNumericReply(client, kRplCreated, rpl_created);

    // '-' as don't support any user modes
    const std::string rpl_myinfo = context->server_name + " " + context->version + " - itkol";
    QueueNumericReply(client, kRplMyInfo, rpl_myinfo);
}

void SendJoinReplies(EventLoopContext *context, Channel *channel, Client *client)
{
    std::string reply;
    reply += UserPrefix(client) + " ";
    reply += kJoin;
    reply += " ";
    reply += "#" + channel->name;

    std::map<std::string, Client *>::const_iterator it = channel->members.begin();
    while (it != channel->members.end()) {
        QueueRawReply(it->second, reply);
        context->pending_writes.push_back(it->second->fd);
        ++it;
    }

    reply.clear();
    if (channel->topic.empty()) {
        reply += "#" + channel->name + " ";
        reply += ":No Topic is set";
        QueueNumericReply(client, kRplNoTopic, reply);
    } else {
        reply += "#" + channel->name + " ";
        reply += ":" + channel->topic;
        QueueNumericReply(client, kRplTopic, reply);
    }

    reply.clear();
    reply += "= #" + channel->name + " ";
    reply += ":" + GetNicknameList(*channel);
    QueueNumericReply(client, kRplNamReply, reply);

    reply.clear();
    reply += "#" + channel->name + " ";
    reply += ":End of NAMES list";
    QueueNumericReply(client, kRplEndOfNames, reply);
}

CommandStatus HandlePass(const CommandEntry *command, EventLoopContext *context, Client *client,
                         const msg::Message &message)
{
    if (client->state == kClientRegistered) {
        QueueNumericReply(client, kErrAlreadyRegistered, ":You may not reregister");
        return kContinue;
    }
    if (message.param_count < command->min_params) {
        QueueNumericReply(client, kErrNeedMoreParams, command->name + " :Not enough parameters");
        return kContinue;
    }
    if (!context->password) {
        return kContinue;
    }
    if (message.parameters[0] != context->password) {
        QueueNumericReply(client, kErrPasswdMismatch, ":Password incorrect");
        return kDisconnect;
    }

    client->pass_accepted = true;

    return kContinue;
}

CommandStatus HandleNick(const CommandEntry *command, EventLoopContext *context, Client *client,
                         const msg::Message &message)
{
    if (message.param_count < command->min_params) {
        QueueNumericReply(client, kErrNoNicknameGiven, ":No nickname given");
        return kContinue;
    }

    const std::string nick_name = message.parameters[0];
    char first = nick_name[0];

    if (first == '$' || first == ':' || first == '#' || first == '&' || first == '@' ||
        first == '+') {
        QueueNumericReply(client, kErrErroneousNickname, " :Erroneous nickname");
        return kContinue;
    }

    if (nick_name.empty() || nick_name.length() > 30 || nick_name.length() < 2) {
        QueueNumericReply(client, kErrErroneousNickname, " :Erroneous nickname");
        return kContinue;
    }

    for (size_t i = 0; i < nick_name.length(); ++i) {
        char c = nick_name[i];
        if (c == ' ' || c == ',' || c == '*' || c == '?' || c == '!' || c == '@') {
            QueueNumericReply(client, kErrErroneousNickname, " :Erroneous nickname");
            return kContinue;
        }
    }

    for (std::map<int, Client *>::iterator it = context->clients.begin();
         it != context->clients.end(); ++it) {
        if (it->second->fd != client->fd) {
            if (it->second->nick_name == nick_name) {
                QueueNumericReply(client, kErrNicknameInUse, " :Nickname is already in use");
                return kContinue;
            }
        }
    }

    if (context->password && !client->pass_accepted) {
        QueueNumericReply(client, kErrPasswdMismatch, ":Password incorrect");
        return kDisconnect;
    }

    if (client->state == kClientHasUser && client->state != kClientRegistered) {
        client->nick_name = nick_name;
        client->state = kClientRegistered;
        SendWelcome(client, context);
        return kContinue;
    } else if (client->state == kClientConnected) {
        client->state = kClientHasNick;
    }

    if (!client->nick_name.empty()) {
        std::string reply = ":" + client->nick_name + "!" + client->user_name + "@" +
                            client->host_name + " " + command->name + " " + nick_name;
        QueueCommonChannelsMessage(context, client, reply, true);
    }

    for (std::map<std::string, Channel *>::iterator cit = client->channels.begin();
         cit != client->channels.end(); ++cit) {
        Channel &channel = *cit->second;
        std::map<std::string, Client *>::iterator it = channel.members.find(client->nick_name);
        if (it != channel.members.end()) {
            Client *m = it->second;
            channel.members.erase(it);
            channel.members[nick_name] = m;
        }
        std::map<std::string, Client *>::iterator oit = channel.operators.find(client->nick_name);
        if (oit != channel.operators.end()) {
            Client *o = oit->second;
            channel.operators.erase(oit);
            channel.operators[nick_name] = o;
        }
    }
    client->nick_name = nick_name;

    return kContinue;
}

CommandStatus HandleUser(const CommandEntry *command, EventLoopContext *context, Client *client,
                         const msg::Message &message)
{
    if (client->state == kClientRegistered) {
        QueueNumericReply(client, kErrAlreadyRegistered, ":You may not reregister");
        return kContinue;
    }
    if (message.param_count < command->min_params) {
        QueueNumericReply(client, kErrNeedMoreParams, command->name + " :Not enough parameters");
        return kContinue;
    }

    std::string user_name = message.parameters[0];

    if (user_name.length() > 10) {
        user_name = user_name.substr(0, 10);
    }

    char hostbuf[256];
    if (gethostname(hostbuf, sizeof(hostbuf)) == 0) {
        hostbuf[sizeof(hostbuf) - 1] = '\0';
        client->host_name = hostbuf;
    } else {
        client->host_name = "localhost";
    }

    client->real_name = message.parameters[3];
    client->user_name = user_name;

    if (context->password && !client->pass_accepted) {
        QueueNumericReply(client, kErrPasswdMismatch, ":Password incorrect");
        return kDisconnect;
    }

    if (client->state == kClientHasNick && client->state != kClientRegistered) {
        client->state = kClientRegistered;
        SendWelcome(client, context);
        return kContinue;
    } else if (client->state == kClientConnected) {
        client->state = kClientHasUser;
    }

    return kContinue;
}

// NOTE: We don't implement it but are required to respond to the client
//       with ERR_SUMMONDISABLED (see RFC 2812 section 5.2)
CommandStatus HandleSummon(const CommandEntry *command, EventLoopContext *context, Client *client,
                           const msg::Message &message)
{
    (void)context;
    (void)message;
    (void)command;
    QueueNumericReply(client, kErrSummonDisabled, ":SUMMON has been disabled");
    return kContinue;
}

// NOTE: We don't implement it but are required to respond to the client
//       with ERR_USERSDISABLED(see RFC 2812 section 5.2)
CommandStatus HandleUsers(const CommandEntry *command, EventLoopContext *context, Client *client,
                          const msg::Message &message)
{
    (void)context;
    (void)message;
    (void)command;
    QueueNumericReply(client, kErrUsersDisabled, ":USERS has been disabled");
    return kContinue;
}

CommandStatus HandleQuit(const CommandEntry *command, EventLoopContext *context, Client *client,
                         const msg::Message &message)
{
    std::string reply;
    std::string reply_self;

    reply_self = "ERROR :Closing Link: " + client->user_name + "@" + client->host_name + " (" +
                 message.parameters[0] + ")";
    QueueRawReply(client, reply_self);

    reply = UserPrefix(client) + " " + command->name + " :" + message.parameters[0];
    QueueCommonChannelsMessage(context, client, reply, false);

    // Leave all channels
    for (std::map<std::string, Channel *>::iterator it = client->channels.begin();
         it != client->channels.end();) {
        Channel *channel = it->second;

        // Iterate first so it doesn't get invalidated
        ++it;

        RemoveMemberFromChannel(*channel, client);
        if (channel->members.empty()) {
            Logger(log::kDebug, "", "#%s is empty, closing channel...", channel->name.c_str());
            DeleteChannel(context->channels, channel);
        }
    }

    return kContinue;
}

// TODO: We need to implement this when we implement the Ping logic
// CommandStatus HandlePong(const CommandEntry *command, EventLoopContext *context, Client *client,
//                          const msg::Message &message)
// {
//     // Because our server doesnt support a server-to-server network we simply
//     // send ERR_NOSUCHSERVER
//     if (message.param_count > 1 && message.has_trailing == false) {
//         QueueNumericReply(client, kErrNoSuchServer, message.parameters[1] + " :No such server");
//         return kContinue;
//     }
//
// }

bool IsLocalHost(const std::string &name)
{
    return (name == "localhost" || name == "127.0.0.1") ? true : false;
}

CommandStatus HandlePing(const CommandEntry *command, EventLoopContext *context, Client *client,
                         const msg::Message &message)
{
    std::string reply;

    if (message.param_count < command->min_params) {
        QueueNumericReply(client, kErrNoOrigin, ":No origin specified");
        return kContinue;
    }

    for (int i = 0; i < message.param_count && i < command->max_params; i++) {
        if (IsLocalHost(message.parameters[i]) && IsLocalHost(context->server_name)) {
            continue;
        }
        if (message.parameters[i] != context->server_name) {
            reply = message.parameters[i] + " :No such server";
            QueueNumericReply(client, kErrNoSuchServer, reply);
            return kContinue;
        }
    }

    reply = ":" + context->server_name + " PONG " + context->server_name;
    QueueRawReply(client, reply);

    return kContinue;
}

int GetRecipientsFromString(const std::string &s, std::vector<std::string> &recipients)
{
    std::stringstream ss(s);
    std::string recipient;
    const char delim = ',';

    int i = 0;
    while (std::getline(ss, recipient, delim)) {
        recipients.push_back(recipient);
        i++;
    }
    return i;
}

Client *FindClient(std::map<int, Client *> &clients, const std::string &nickname)
{
    std::map<int, Client *>::const_iterator it = clients.begin();

    while (it != clients.end()) {
        if (it->second->nick_name == nickname) {
            return clients[it->first];
        }
        it++;
    }
    return NULL;
}

CommandStatus HandlePrivMsg(const CommandEntry *command, EventLoopContext *context, Client *client,
                            const msg::Message &message)
{
    if (client->state != kClientRegistered) {
        QueueNumericReply(client, kErrNotRegistered, ":You have not registered");
        return kContinue;
    }

    if (message.parameters[0].empty()) {
        QueueNumericReply(client, kErrNoRecipient, ":No recipient given (" + command->name + ")");
        return kContinue;
    }

    if (message.has_trailing == false) {
        QueueNumericReply(client, kErrNoTextToSend, ":No text to send");
        return kContinue;
    } else if (message.has_trailing == true &&
               message.parameters[command->min_params - 1].empty()) {
        QueueNumericReply(client, kErrNoTextToSend, ":No text to send");
        return kContinue;
    }

    std::string reply = UserPrefix(client) + " " + command->name + " " + message.parameters[0] +
                        " :" + message.parameters[1];

    std::vector<std::string> recipients;
    int number_of_recipients = GetRecipientsFromString(message.parameters[0], recipients);

    for (int i = 0; i < number_of_recipients; i++) {
        if (i >= kTargMax) {
            std::ostringstream oss;
            oss << ":Too many recipients. Only the first ";
            oss << kTargMax;
            oss << " have been processed.";
            QueueNumericReply(client, kErrTooManyTargets, oss.str());
            return kContinue;
        }

        if (recipients[i][0] == '#') {
            std::string channel_name = ParseChannelName(recipients[i]);
            if (channel_name.empty() ||
                context->channels.find(channel_name) == context->channels.end()) {
                QueueNumericReply(client, kErrNoSuchNick, recipients[i] + " :No such nick/channel");
            }

            // NOTE: that PRIVMSG allows clients to send messages to channels
            // even if they are not a member of the channel. We only need to
            // send the ERR_CANNOTSENDTOCHAN message when the channel mode has
            // been set to +n. But since this project will not have +n as a
            // feature we don't have to worry about it.
            QueueChannelMessage(context, context->channels[channel_name], reply, client);
            continue;
        }
        Client *recipient = FindClient(context->clients, recipients[i]);
        if (recipient == NULL) {
            QueueNumericReply(client, kErrNoSuchNick, recipients[i] + " :No such nick/channel");
            continue;
        }

        QueueRawReply(recipient, reply);
        context->pending_writes.push_back(recipient->fd);
    }
    return kContinue;
}

int JoinChannel(Channel *channel, Client *client, const std::vector<std::string> &keys,
                size_t *used_keys)
{
    if (channel->members.size() >= channel->max_members) {
        std::string chan_mode_limit = (channel->modes & kChanModeLimit) ? " (+l)" : "";
        std::string reply = "#" + channel->name + " :Cannot join channel" + chan_mode_limit;
        QueueNumericReply(client, kErrChannelIsFull, reply);
        return -1;
    }

    if (channel->modes & kChanModeInviteOnly) {
        if (!ClientHasInvite(*channel, client->nick_name)) {
            std::string reply = "#" + channel->name + " :Cannot join channel (+i)";
            QueueNumericReply(client, kErrInviteOnlyChan, reply);
            return -1;
        }
    }

    // NOTE: that joining a channel via invite bypasses the need for a key
    if (!(channel->modes & kChanModeInviteOnly) && channel->modes & kChanModeKey) {
        if (*used_keys >= keys.size()) {
            std::string reply = "#" + channel->name + " :Cannot join channel (+k)";
            QueueNumericReply(client, kErrBadChannelKey, reply);
            return -1;
        }
        if (keys[*used_keys] != channel->key) {
            std::string reply = "#" + channel->name + " :Cannot join channel (+k)";
            QueueNumericReply(client, kErrBadChannelKey, reply);
            ++*used_keys;
            return -1;
        }
        ++*used_keys;
    }

    AddMemberToChannel(*channel, client);
    return 0;
}

CommandStatus HandleJoin(const CommandEntry *command, EventLoopContext *context, Client *client,
                         const msg::Message &message)
{
    if (client->state != kClientRegistered) {
        QueueNumericReply(client, kErrNotRegistered, ":You have not registered");
        return kContinue;
    }

    if (message.param_count < command->min_params) {
        QueueNumericReply(client, kErrNeedMoreParams, command->name + ":Not enough parameters");
        return kContinue;
    }

    // "0" is Special Argument for the JOIN command. It will leave all joined
    // channels the client is currently active in
    if (message.parameters[0] == "0") {
        for (std::map<std::string, Channel *>::iterator it = client->channels.begin();
             it != client->channels.end();) {
            Channel *channel = it->second;

            // Iterate first so it doesn't get invalidated
            ++it;

            std::string reply = UserPrefix(client) + " " + kPart + " " + channel->name;
            QueueChannelMessage(context, channel, reply, NULL);

            RemoveMemberFromChannel(*channel, client);
            if (channel->members.empty()) {
                Logger(log::kDebug, "", "#%s is empty, closing channel...", channel->name.c_str());
                DeleteChannel(context->channels, channel);
            }
        }
        return kContinue;
    }

    std::vector<std::string> channel_names;
    int number_of_recipients = GetRecipientsFromString(message.parameters[0], channel_names);

    std::vector<std::string> keys;
    size_t used_keys = 0;
    GetRecipientsFromString(message.parameters[1], keys);

    for (int i = 0; i < number_of_recipients; i++) {
        if (i >= kTargMax) {
            std::ostringstream oss;
            oss << ":Too many recipients. Only the first ";
            oss << kTargMax;
            oss << " have been processed.";
            QueueNumericReply(client, kErrTooManyTargets, oss.str());
            return kContinue;
        }

        std::string channel_name = ParseChannelName(channel_names[i]);
        if (channel_name.empty()) {
            QueueNumericReply(client, kErrBadChanMask, "#" + channel_name + " :Bad Channel Name");
            continue;
        }

        if (client->channels.size() == kMaxJoinedChannels) {
            std::stringstream reply;
            reply << "#" << channel_name << " :You have joined too many channels";
            QueueNumericReply(client, kErrTooManyChannels, reply.str());
            continue;
        }

        Channel *channel = FindChannel(context->channels, channel_name);
        if (channel == NULL) {
            channel = CreateChannel(channel_name, client);
            context->channels[channel_name] = channel;
            Logger(log::kDebug, "", "Open channels: %d", context->channels.size());
        }

        if (JoinChannel(channel, client, keys, &used_keys) == -1) {
            continue;
        }

        SendJoinReplies(context, channel, client);
    }

    return kContinue;
}

CommandStatus HandlePart(const CommandEntry *command, EventLoopContext *context, Client *client,
                         const msg::Message &message)
{
    if (message.param_count < command->min_params) {
        QueueNumericReply(client, kErrNeedMoreParams, command->name + " :Not enough parameters");
        return kContinue;
    }

    std::vector<std::string> channel_names;
    int number_of_recipients = GetRecipientsFromString(message.parameters[0], channel_names);

    for (int i = 0; i < number_of_recipients; i++) {
        std::string channel_name = ParseChannelName(channel_names[i]);
        if (channel_name.empty()) {
            QueueNumericReply(client, kErrNoSuchChannel, "#" + channel_name + " :No such channel");
            continue;
        }

        Channel *channel = FindChannel(context->channels, channel_name);
        if (channel == NULL) {
            QueueNumericReply(client, kErrNoSuchChannel, "#" + channel_name + " :No such channel");
            continue;
        }

        if (!IsOnChannel(*channel, client->nick_name)) {
            QueueNumericReply(client, kErrNotOnChannel,
                              "#" + channel_name + " :You're not on that channel");
            continue;
        }

        std::string reply = UserPrefix(client) + " " + command->name + " #" + channel->name;
        if (message.param_count >= command->max_params && message.has_trailing) {
            reply += " :" + message.parameters[message.param_count - 1];
        }
        QueueChannelMessage(context, channel, reply, NULL);
        RemoveMemberFromChannel(*channel, client);
        if (channel->members.empty()) {
            Logger(log::kDebug, "", "#%s is empty, closing channel...", channel->name.c_str());
            DeleteChannel(context->channels, channel);
        }
    }

    return kContinue;
}

std::string ProcessChannelModes(Channel &channel, Client *client, const std::string &modes,
                                const std::string *message_parameters, int param_count)
{
    std::string modes_that_changed;
    std::string params_that_were_used;

    bool add_mode = true;
    int consumed_params = 0;

    for (size_t i = 0; i < modes.size(); i++) {
        if (modes[i] == '-') {
            add_mode = false;
            modes_that_changed += modes[i];
            continue;
        }
        if (modes[i] == '+') {
            add_mode = true;
            modes_that_changed += modes[i];
            continue;
        }

        if (!DoesChannelModeExist(modes[i]) && modes[i] != kChanModeOperatorIdentifier) {
            QueueNumericReply(
                client, kErrUnknownMode,
                std::string(1, modes[i]) + " :is unknown mode char to me for #" + channel.name);
            continue;
        }

        // If the client tries to add a channel mode or add/remove an operator
        // and doesnt add a corresponding parameter, ignore it
        if (add_mode || modes[i] == kChanModeOperatorIdentifier) {
            if (NeedsChannelModeParameter(modes[i]) &&
                (message_parameters[consumed_params].empty() || consumed_params >= param_count)) {
                Logger(log::kDebug, "Channel", "#%s: ignored mode %c", channel.name.c_str(),
                       modes[i]);
                continue;
            }
        }

        if (add_mode) {
            Logger(log::kDebug, "Channel", "#%s: adding mode %c", channel.name.c_str(), modes[i]);
            if (modes[i] == kChanModeKeyIdentifier) {
                channel.key = message_parameters[consumed_params];

                params_that_were_used += " " + channel.key;

                ++consumed_params;
                Logger(log::kDebug, "Channel", "#%s: with key: %s", channel.name.c_str(),
                       channel.key.c_str());
            } else if (modes[i] == kChanModeLimitIdentifier) {
                long n = std::strtol(message_parameters[consumed_params].c_str(), NULL, 10);
                if (n < 1 || n >= kDefaultMaxMembers) {
                    ++consumed_params;
                    continue;
                }
                channel.max_members = n;

                params_that_were_used += " " + message_parameters[consumed_params];

                ++consumed_params;
                Logger(log::kDebug, "Channel", "#%s: with limit: %d", channel.name.c_str(),
                       channel.max_members);
            } else if (modes[i] == kChanModeOperatorIdentifier) {
                const std::string &nick = message_parameters[consumed_params];
                ++consumed_params;

                if (!IsOnChannel(channel, nick)) {
                    QueueNumericReply(
                        client, kErrUserNotInChannel,
                        nick + " " + '#' + channel.name + " :They aren't on that channel");
                    continue;
                }

                modes_that_changed += modes[i];
                params_that_were_used += " " + nick;

                MakeChannelOperator(channel, channel.members[nick]);
                continue;
            }
            modes_that_changed += modes[i];
            AddChannelMode(channel, modes[i]);
        } else {
            if (modes[i] == kChanModeKeyIdentifier) {
                channel.key.clear();
            } else if (modes[i] == kChanModeLimitIdentifier) {
                channel.max_members = kDefaultMaxMembers;
            } else if (modes[i] == kChanModeOperatorIdentifier) {
                const std::string &nick = message_parameters[consumed_params];
                ++consumed_params;

                if (!IsOnChannel(channel, nick)) {
                    QueueNumericReply(
                        client, kErrUserNotInChannel,
                        nick + " " + '#' + channel.name + " :They aren't on that channel");
                    continue;
                }

                modes_that_changed += modes[i];
                params_that_were_used += " " + nick;

                RemoveChannelOperator(channel, channel.members[nick]);
                continue;
            }
            Logger(log::kDebug, "Channel", "#%s: removing mode %c", channel.name.c_str(), modes[i]);
            modes_that_changed += modes[i];
            RemoveChannelMode(channel, modes[i]);
        }
    }
    return modes_that_changed + params_that_were_used;
}

CommandStatus HandleMode(const CommandEntry *command, EventLoopContext *context, Client *client,
                         const msg::Message &message)
{
    if (message.param_count < command->min_params) {
        QueueNumericReply(client, kErrNeedMoreParams, command->name + " :Not enough parameters");
        return kContinue;
    }

    // NOTE: that we dont handle MODE in user mode so we ignore it by sending
    // ERR_NOSUCHNICK when the argument doesn't start with a '#'.
    if (message.parameters[0][0] != '#') {
        Logger(log::kWarning, "", "No support for MODE in user mode");
        QueueNumericReply(client, kErrNoSuchNick, message.parameters[0] + " :No such nick/channel");
        return kContinue;
    }

    std::string channel_name = ParseChannelName(message.parameters[0]);
    if (channel_name.empty()) {
        QueueNumericReply(client, kErrNoSuchChannel, '#' + channel_name + " :No such channel");
        return kContinue;
    }

    Channel *channel = FindChannel(context->channels, channel_name);
    if (channel == NULL) {
        QueueNumericReply(client, kErrNoSuchChannel, '#' + channel_name + " :No such channel");
        return kContinue;
    }

    if (!IsOnChannel(*channel, client->nick_name)) {
        QueueNumericReply(client, kErrNotOnChannel,
                          '#' + channel->name + " :You're not on that channel");
        return kContinue;
    }

    // NOTE: that if the client doesnt specify an argument with the MODE command
    // we just return what modes are available.
    // (e.g. `MODE #channel +`, `MODE #channel +itkl secretkey 5`)
    if (message.parameters[1].empty()) {
        std::string reply = "#" + channel->name + " " + GetChannelModesAndParams(*channel);
        QueueNumericReply(client, kRplChannelModeIs, reply);
        return kContinue;
    }

    if (!IsChannelOperator(*channel, client->nick_name)) {
        QueueNumericReply(client, kErrChanOpRivsNeeded,
                          '#' + channel->name + " :You're not channel operator");
        return kContinue;
    }

    std::string changes = ProcessChannelModes(*channel, client, message.parameters[1],
                                              message.parameters + 2, message.param_count - 2);

    std::string reply =
        UserPrefix(client) + " " + command->name + " #" + channel->name + " " + changes;
    QueueChannelMessage(context, channel, reply, NULL);

    return kContinue;
}

CommandStatus HandleInvite(const CommandEntry *command, EventLoopContext *context, Client *client,
                           const msg::Message &message)
{
    if (message.param_count < command->min_params) {
        QueueNumericReply(client, kErrNeedMoreParams, command->name + " :Not enough parameters");
        return kContinue;
    }

    std::string nick_name = message.parameters[0];
    std::string channel_name = ParseChannelName(message.parameters[1]);

    if (channel_name.empty()) {
        QueueNumericReply(client, kErrNoSuchChannel, "#" + channel_name + " :No such channel");
        return kContinue;
    }

    Channel *channel = FindChannel(context->channels, channel_name);
    if (channel == NULL) {
        QueueNumericReply(client, kErrNoSuchChannel, "#" + channel_name + " :No such channel");
        return kContinue;
    }

    Client *target = FindClient(context->clients, nick_name);
    if (target == NULL) {
        QueueNumericReply(client, kErrNoSuchNick, nick_name + " :No such nick/channel");
        return kContinue;
    }

    if (!IsOnChannel(*channel, client->nick_name)) {
        QueueNumericReply(client, kErrNotOnChannel,
                          "#" + channel_name + " :You're not on that channel");
        return kContinue;
    }

    if (IsOnChannel(*channel, target->nick_name)) {
        QueueNumericReply(client, kErrUserOnChannel,
                          target->nick_name + " #" + channel_name + " :is already on channel");
        return kContinue;
    }

    if (channel->modes & kChanModeInviteOnly) {
        if (!IsChannelOperator(*channel, client->nick_name)) {
            QueueNumericReply(client, kErrChanOpRivsNeeded,
                              '#' + channel->name + " :You're not channel operator");
            return kContinue;
        }
    }

    // prevent infinite invites by erasing the first element of the invited map
    // once a specific value has been reached
    if (!channel->invited.empty() && channel->invited.size() >= kDefaultMaxMembers) {
        channel->invited.erase(channel->invited.begin());
    }
    channel->invited[target->nick_name] = target;

    QueueNumericReply(client, kRplInviting, target->nick_name + " #" + channel->name);

    std::string reply =
        UserPrefix(client) + " " + command->name + " " + target->nick_name + " :#" + channel->name;
    QueueRawReply(target, reply);
    context->pending_writes.push_back(target->fd);

    return kContinue;
}

CommandStatus HandleKick(const CommandEntry *command, EventLoopContext *context, Client *client,
                         const msg::Message &message)
{
    if (message.param_count < command->min_params) {
        QueueNumericReply(client, kErrNeedMoreParams, command->name + " :Not enough parameters");
        return kContinue;
    }

    std::string channel_name = ParseChannelName(message.parameters[0]);
    std::string target_nick = message.parameters[1];

    std::string reason;
    if (message.param_count >= 3 && !message.parameters[2].empty()) {
        reason = message.parameters[2];
    } else {
        reason = client->nick_name;
    }

    if (channel_name.empty()) {
        QueueNumericReply(client, kErrNoSuchChannel, "#" + channel_name + " :No such channel");
        return kContinue;
    }

    Channel *channel = FindChannel(context->channels, channel_name);
    if (channel == NULL) {
        QueueNumericReply(client, kErrNoSuchChannel, "#" + channel_name + " :No such channel");
        return kContinue;
    }

    Client *target = FindClient(context->clients, target_nick);
    if (target == NULL) {
        QueueNumericReply(client, kErrNoSuchNick, target_nick + " :No such nick/channel");
        return kContinue;
    }

    if (FindMember(channel, client->fd) == NULL) {
        QueueNumericReply(client, kErrNotOnChannel,
                          "#" + channel_name + " :You're not on that channel");
        return kContinue;
    }

    if (FindMember(channel, target->fd) == NULL) {
        QueueNumericReply(client, kErrUserNotInChannel,
                          target_nick + " #" + channel_name + " :They aren't on that channel");
        return kContinue;
    }

    if (!IsChannelOperator(*channel, client->nick_name)) {
        QueueNumericReply(client, kErrChanOpRivsNeeded,
                          "#" + channel_name + " :You're not channel operator");
        return kContinue;
    }

    std::string kick_msg =
        UserPrefix(client) + " KICK #" + channel_name + " " + target->nick_name + " :" + reason;

    QueueChannelMessage(context, channel, kick_msg, NULL);

    RemoveMemberFromChannel(*channel, target);

    return kContinue;
}

CommandStatus HandleTopic(const CommandEntry *command, EventLoopContext *context, Client *client,
                          const msg::Message &message)
{
    if (message.param_count < command->min_params) {
        QueueNumericReply(client, kErrNeedMoreParams, command->name + " :Not enough parameters");
        return kContinue;
    }

    std::string channel_name = ParseChannelName(message.parameters[0]);

    if (channel_name.empty()) {
        QueueNumericReply(client, kErrNoSuchChannel, "#" + channel_name + " :No such channel");
        return kContinue;
    }

    Channel *channel = FindChannel(context->channels, channel_name);
    if (channel == NULL) {
        QueueNumericReply(client, kErrNoSuchChannel, "#" + channel_name + " :No such channel");
        return kContinue;
    }

    if (FindMember(channel, client->fd) == NULL) {
        QueueNumericReply(client, kErrNotOnChannel,
                          client->nick_name + " " + channel_name + " :You're not on that channel");
        return kContinue;
    }

    if (message.param_count == 1 || (message.param_count >= 2 && message.parameters[1].empty())) {
        if (channel->topic.empty()) {
            QueueNumericReply(client, kRplNoTopic, "#" + channel_name + " :No topic is set");
        } else {
            QueueNumericReply(client, kRplTopic, "#" + channel_name + " :" + channel->topic);
        }
        return kContinue;
    }

    if ((channel->modes & kChanModeTopic) != 0) {
        if (channel->operators.find(client->nick_name) == channel->operators.end()) {
            QueueNumericReply(client, kErrChanOpRivsNeeded,
                              channel_name + " :You're not channel operator");
            return kContinue;
        }
    }

    channel->topic = message.parameters[1];

    std::string topic_msg = UserPrefix(client) + " TOPIC #" + channel_name + " :" + channel->topic;
    QueueChannelMessage(context, channel, topic_msg, NULL);

    return kContinue;
}

// NOTE: Add Commands in this table!
std::vector<CommandEntry> InitializeCommandTable()
{
    std::vector<CommandEntry> table;

    table.push_back((CommandEntry){kPass, HandlePass, 1, 1});
    table.push_back((CommandEntry){kUser, HandleUser, 4, 4});
    table.push_back((CommandEntry){kNick, HandleNick, 1, 1});
    table.push_back((CommandEntry){kSummon, HandleSummon, 0, 0});
    table.push_back((CommandEntry){kUsers, HandleUsers, 0, 0});
    table.push_back((CommandEntry){kPrivMsg, HandlePrivMsg, 2, 2});
    table.push_back((CommandEntry){kPing, HandlePing, 1, 2});
    table.push_back((CommandEntry){kQuit, HandleQuit, 0, 1});
    table.push_back((CommandEntry){kJoin, HandleJoin, 1, 2});
    table.push_back((CommandEntry){kPart, HandlePart, 1, 2});
    table.push_back((CommandEntry){kInvite, HandleInvite, 1, 3});
    table.push_back((CommandEntry){kKick, HandleKick, 1, 3});
    table.push_back((CommandEntry){kTopic, HandleTopic, 1, 2});
    table.push_back((CommandEntry){kMode, HandleMode, 1, 15});

    return table;
}

const static std::vector<CommandEntry> kCommandTable = InitializeCommandTable();

void NormalizeCommandName(std::string &command)
{
    for (size_t i = 0; i < command.length(); i++) {
        command[i] = std::toupper(command[i]);
    }
}

const CommandEntry *LookupCommand(const std::string &command)
{
    for (size_t i = 0; i < kCommandTable.size(); i++) {
        if (command == kCommandTable[i].name) {
            return &kCommandTable[i];
        }
    }
    return NULL;
}

}  // namespace

msg::ProcessStatus DispatchCommand(EventLoopContext *context, Client *client, msg::Message &message)
{
    NormalizeCommandName(message.command);
    const CommandEntry *cmd = LookupCommand(message.command);
    if (cmd == NULL) {
        QueueNumericReply(client, kErrUnknownCommand, message.command + " :Unknown command");
        return msg::kOk;
    }
    Logger(log::kDebug, "", "executing command %s...", message.command.c_str());
    CommandStatus status = cmd->handler(cmd, context, client, message);

    if (status == kDisconnect) {
        return msg::kCloseConnection;
    }
    return msg::kOk;
}

}  // namespace ircs
