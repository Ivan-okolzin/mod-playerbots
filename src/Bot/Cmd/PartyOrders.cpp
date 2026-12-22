/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PartyOrders.h"

#include <algorithm>
#include <array>
#include <functional>
#include <string_view>

#include "Chat.h"
#include "Group.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "PartyLanguage.h"
#include "PartyLoot.h"
#include "PartyPolicy.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotSecurity.h"
#include "Playerbots.h"
#include "World.h"
#include "WorldSession.h"

namespace PartyOrders
{
namespace
{
// CMSG_MESSAGECHAT runs on the world thread. The outgoing chat copies follow the hook synchronously.
struct Delivery
{
    ObjectGuid Sender;
    uint32 Channel = 0;
    std::size_t Fingerprint = 0;
    std::array<ObjectGuid, MaxBots> Pending{};
};

thread_local Delivery delivery;
uint64 serial = 0;
struct Counters
{
    uint64 Messages = 0;
    uint64 Inferences = 0;
    uint64 Orders = 0;
    uint64 Recipients = 0;
};
Counters counts;

bool Active() { return sPlayerbotAIConfig.Enabled && sPlayerbotAIConfig.PartyOrdersEnabled; }

void Report()
{
    if (sPlayerbotAIConfig.PartyOrdersMetrics && counts.Messages)
        LOG_INFO("playerbots", "Party orders: messages={} inferences={} orders={} recipients={} external=0",
                 counts.Messages, counts.Inferences, counts.Orders, counts.Recipients);
    counts = {};
}

void Dispatch(Order const& order, Player* sender, std::vector<Player*> const& bots)
{
    for (Player* bot : bots)
        RestoreLoot(bot);

    switch (order.Action)
    {
        case Kind::Open:
        case Kind::Gather:
        case Kind::Loot:
        case Kind::Give:
            if (!ExecuteLoot(order, sender, bots))
                Notify(sender, "Нет доступного объекта, предмета или подходящего бота.");
            return;
        case Kind::Train:
        case Kind::Repair:
        case Kind::Reagents:
            ExecuteServices(order, sender, bots);
            return;
        case Kind::Stay:
        case Kind::Follow:
        case Kind::Spread:
        case Kind::Come:
        case Kind::Pull:
            for (Player* bot : bots)
                CancelLoot(bot);
            break;
        default:
            break;
    }
    ExecuteCombat(order, sender, bots);
}
}  // namespace

bool Eligible(Player* sender, Player* bot)
{
    if (!Active() || !sender || !bot || sender == bot || !sender->IsInWorld() || !bot->IsInWorld() ||
        !sender->GetSession() || sender->GetSession()->IsHeadless() || !bot->GetSession() ||
        !bot->GetSession()->IsHeadless() || sender->GetMap() != bot->GetMap() || !IsRealPlayer(sender))
        return false;
    Group* group = sender->GetGroup();
    if (!group || group->isBGGroup() || group != bot->GetGroup() || !group->SameSubGroup(sender, bot))
        return false;
    PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
    return ai && ai->GetMaster() == sender &&
           ai->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, true, sender);
}

bool Managed(Player* bot)
{
    if (!Active() || !bot || !bot->GetGroup())
        return false;
    PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
    return ai && Eligible(ai->GetMaster(), bot);
}

void Notify(Player* sender, std::string const& message)
{
    if (sender && sender->GetSession() && !sender->GetSession()->IsHeadless())
        ChatHandler(sender->GetSession()).SendSysMessage(message, true);
}

bool Handle(Player* sender, uint32 type, std::string const& text, Group* group, Player* receiver)
{
    if (!Active() || !sender || !sender->GetSession() || sender->GetSession()->IsHeadless() || !IsRealPlayer(sender) ||
        text.empty() || text.size() > 255)
        return false;

    bool const whisper = type == CHAT_MSG_WHISPER;
    if (whisper)
    {
        if (!receiver)
            return false;
        group = sender->GetGroup();
        if (sWorld->getBoolConfig(CONFIG_CHAT_FILTER_WHISPER) && Player::IsChatFiltered(text))
            return true;
    }
    else if (type != CHAT_MSG_PARTY && type != CHAT_MSG_PARTY_LEADER)
        return false;

    delivery = {};
    if (!group || group != sender->GetGroup() || group->isBGGroup())
        return false;
    auto bots = Recipients(
        group->GetMemberSlots(), receiver, sender->GetSubGroup(), [](ObjectGuid guid)
        { return ObjectAccessor::FindPlayer(guid); }, [sender](Player* bot) { return Eligible(sender, bot); });
    if (bots.empty())
        return false;

    Order order;
    order.Sender = sender->GetGUID();
    order.Target = sender->GetTarget();
    order.Origin = sender->GetPosition();
    order.MapId = sender->GetMapId();
    order.InstanceId = sender->GetInstanceId();
    order.Whisper = whisper;
    order.Serial = ++serial;

    std::string_view request = text;
    auto separator = request.find_first_of(" ,:");
    if (separator != request.npos)
    {
        std::string const first = Normalize(request.substr(0, separator));
        auto named =
            std::find_if(bots.begin(), bots.end(), [&](Player* bot) { return Normalize(bot->GetName()) == first; });
        if (named != bots.end())
        {
            auto start = request.find_first_not_of(" ,:", separator);
            if (start == request.npos)
                return false;
            request.remove_prefix(start);
            Player* addressed = *named;
            bots.assign(1, addressed);
        }
    }

    auto parsed = Interpret(std::string(request));
    ++counts.Messages;
    counts.Inferences += parsed.UsedModel ? 1 : 0;
    if (parsed.Action == Kind::None)
        return parsed.BlockLegacy;

    static_cast<Intent&>(order) = parsed;
    if (order.Action == Kind::Interrupt)
        SnapshotCast(order, sender);
    ++counts.Orders;
    counts.Recipients += bots.size();
    Dispatch(order, sender, bots);

    // Keep the message visible to real clients without scheduling a second reply in RandomBotTalk.
    delivery.Sender = order.Sender;
    delivery.Channel = type;
    delivery.Fingerprint = std::hash<std::string>{}(text);
    std::size_t next = 0;
    for (auto const& slot : group->GetMemberSlots())
        if (slot.group == sender->GetSubGroup() && slot.guid != order.Sender &&
            (!whisper || slot.guid == receiver->GetGUID()) && next < MaxBots)
            delivery.Pending[next++] = slot.guid;
    return true;
}

bool SuppressReply(Player* bot, ObjectGuid sender, uint32 type, std::string const& text)
{
    if (!bot || !sender || sender != delivery.Sender || type != delivery.Channel ||
        delivery.Fingerprint != std::hash<std::string>{}(text))
        return false;
    for (auto& pending : delivery.Pending)
        if (pending == bot->GetGUID())
        {
            pending.Clear();
            return true;
        }
    return false;
}

void Update(uint32 diff)
{
    delivery = {};
    static uint32 elapsed = 0;
    static uint32 reportTime = 0;
    static bool wasActive = false;
    if (!Active())
    {
        if (wasActive)
        {
            UpdateCombat();
            UpdateLoot();
            wasActive = false;
        }
        return;
    }
    wasActive = true;
    elapsed += diff;
    reportTime += diff;
    if (elapsed < 100)
        return;
    elapsed = 0;
    UpdateCombat();
    UpdateLoot();
    if (reportTime >= 60 * IN_MILLISECONDS)
    {
        Report();
        reportTime = 0;
    }
}

void Logout(Player* player)
{
    if (player && Active())
        CancelLoot(player);
}

void Shutdown()
{
    Report();
    sPlayerbotAIConfig.PartyOrdersEnabled = false;
    UpdateCombat();
    UpdateLoot();
}
}  // namespace PartyOrders
