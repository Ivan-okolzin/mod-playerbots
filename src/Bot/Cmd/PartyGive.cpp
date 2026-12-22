/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <deque>
#include <map>
#include <mutex>

#include "Bag.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PartyLoot.h"
#include "Playerbots.h"
#include "TradeData.h"
#include "Util.h"

namespace PartyOrders
{
namespace
{
using Clock = std::chrono::steady_clock;
constexpr auto TradeTimeout = std::chrono::seconds(60);

struct Stack
{
    ObjectGuid Guid;
    uint32 Entry;
    uint32 Count;
};

struct Batch
{
    ObjectGuid Bot;
    std::vector<Stack> Stacks;
};

struct Delivery
{
    std::deque<Batch> Batches;
    bool Started = false;
    bool Offered = false;
    Clock::time_point Deadline{};
};

enum class Window
{
    Invited,
    Open,
    Complete,
    Closed
};

// Trade status is sent synchronously by the core. Never hold this lock across a session call.
std::mutex windowLock;
std::map<ObjectGuid, Window> windows;
std::map<ObjectGuid, Delivery> deliveries;

Window GetWindow(ObjectGuid bot)
{
    std::lock_guard guard(windowLock);
    auto const window = windows.find(bot);
    return window != windows.end() ? window->second : Window::Closed;
}

void ForgetWindow(ObjectGuid bot)
{
    std::lock_guard guard(windowLock);
    windows.erase(bot);
}

std::wstring Lower(std::string_view text)
{
    std::wstring name;
    if (!Utf8toWStr(text, name))
        return {};
    wstrToLower(name);
    std::replace(name.begin(), name.end(), L'ё', L'е');
    return name;
}

bool MatchesItem(ItemTemplate const* item, std::string const& argument)
{
    if (argument == "ore")
    {
        // ITEM_SUBCLASS_METAL_STONE also includes bars, stones and parts.
        static constexpr uint32 ores[] = {2770,  2771,  2772,  2775,  2776,  3858,  7911,  10620,
                                          11370, 23424, 23425, 23426, 23427, 36909, 36910, 36912};
        return std::find(std::begin(ores), std::end(ores), item->ItemId) != std::end(ores);
    }
    if (argument == "herb" || argument == "cloth")
        return item->Class == ITEM_CLASS_TRADE_GOODS &&
               item->SubClass == (argument == "herb" ? ITEM_SUBCLASS_HERB : ITEM_SUBCLASS_CLOTH);
    if (argument.starts_with("item:"))
    {
        uint32 id = 0;
        char const* end = argument.data() + argument.size();
        auto const result = std::from_chars(argument.data() + 5, end, id);
        return result.ec == std::errc() && result.ptr == end && id == item->ItemId;
    }
    std::wstring const name = Lower(argument);
    if (name.empty())
        return false;
    if (ItemLocale const* locale = sObjectMgr->GetItemLocale(item->ItemId))
        if (name == Lower(ObjectMgr::GetLocaleString(locale->Name, LOCALE_ruRU)))
            return true;
    return name == Lower(item->Name1);
}

template <class Visitor>
void VisitBagSlots(Player* bot, Visitor visit)
{
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        if (!visit(INVENTORY_SLOT_BAG_0, slot))
            return;

    for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
    {
        Bag* container = bot->GetBagByPos(bag);
        if (!container)
            continue;
        for (uint8 slot = 0; slot < container->GetBagSize(); ++slot)
            if (!visit(bag, slot))
                return;
    }
}

bool Tradable(Item* item, Player* bot, Player* sender)
{
    return item && item->GetOwnerGUID() == bot->GetGUID() && Player::IsInventoryPos(item->GetPos()) &&
           item->CanBeTraded(false, true) && !item->IsBindedNotWith(sender);
}

bool CanGive(Player* sender, Player* bot)
{
    if (!bot || !sender || !sender->IsAlive() || !bot->IsAlive() || !bot->GetSession() || !sender->GetSession() ||
        bot->IsInCombat() || sender->IsInCombat() || bot->IsBeingTeleported() || sender->IsBeingTeleported() ||
        !bot->IsWithinDistInMap(sender, TRADE_DISTANCE, false) || !Eligible(sender, bot))
        return false;
    if (sRandomPlayerbotMgr.IsRandomBot(bot) || sRandomPlayerbotMgr.IsAddclassBot(bot))
        return sPlayerbotAIConfig.EnableRandomBotTrading == 1 || sPlayerbotAIConfig.EnableRandomBotTrading == 3;
    return true;
}

Item* Split(Player* bot, Item* item, uint32 count)
{
    Item* piece = nullptr;
    VisitBagSlots(bot,
                  [&](uint8 bag, uint8 slot)
                  {
                      if (bot->GetItemByPos(bag, slot))
                          return true;
                      ItemPosCountVec dest;
                      if (bot->CanStoreNewItem(bag, slot, dest, item->GetEntry(), count) != EQUIP_ERR_OK)
                          return true;
                      bot->SplitItem(item->GetPos(), uint16(bag) << 8 | slot, count);
                      piece = bot->GetItemByPos(bag, slot);
                      return false;
                  });
    return piece;
}

bool EmptySide(TradeData* data)
{
    if (!data || data->GetMoney() || data->GetSpell())
        return false;
    for (uint8 slot = 0; slot < TRADE_SLOT_COUNT; ++slot)
        if (data->GetItem(TradeSlots(slot)))
            return false;
    return true;
}

bool Offer(Batch& batch, Player* bot, Player* sender)
{
    if (!EmptySide(sender->GetTradeData()) || !EmptySide(bot->GetTradeData()))
        return false;

    std::array<Item*, TRADE_SLOT_TRADED_COUNT> items{};
    uint8 index = 0;
    for (Stack& entry : batch.Stacks)
    {
        Item* item = bot->GetItemByGuid(entry.Guid);
        if (!Tradable(item, bot, sender) || item->GetEntry() != entry.Entry || item->GetCount() < entry.Count)
            return false;
        if (item->GetCount() > entry.Count)
        {
            item = Split(bot, item, entry.Count);
            if (!Tradable(item, bot, sender) || item->GetEntry() != entry.Entry || item->GetCount() != entry.Count)
                return false;
            entry.Guid = item->GetGUID();
        }
        items[index++] = item;
    }

    uint32 category = 0;
    if (sender->CanStoreItems(items.data(), TRADE_SLOT_TRADED_COUNT, &category) != EQUIP_ERR_OK)
        return false;

    for (uint8 slot = 0; slot < index; ++slot)
    {
        Item* item = items[slot];
        WorldPacket set(CMSG_SET_TRADE_ITEM, 3);
        set << slot << item->GetBagSlot() << item->GetSlot();
        bot->GetSession()->HandleSetTradeItemOpcode(set);
        if (!bot->GetTradeData() || bot->GetTradeData()->GetItem(TradeSlots(slot)) != item)
            return false;
    }
    return true;
}

bool Unchanged(Batch const& batch, Player* bot, Player* sender)
{
    TradeData* offer = bot->GetTradeData();
    if (!offer || offer->GetMoney() || offer->GetSpell() || !EmptySide(sender->GetTradeData()))
        return false;

    for (uint8 slot = 0; slot < TRADE_SLOT_COUNT; ++slot)
    {
        Item* item = offer->GetItem(TradeSlots(slot));
        if (slot >= batch.Stacks.size())
        {
            if (item)
                return false;
            continue;
        }
        Stack const& requested = batch.Stacks[slot];
        if (!Tradable(item, bot, sender) || item->GetGUID() != requested.Guid || item->GetCount() != requested.Count ||
            item->GetEntry() != requested.Entry)
            return false;
    }
    return true;
}

bool AdvanceDelivery(Delivery& delivery, Player* bot, Player* sender)
{
    if (!CanGive(sender, bot))
        return false;
    Batch& batch = delivery.Batches.front();
    if (!delivery.Started)
    {
        if (sender->GetTrader() || bot->GetTrader() || IsGiving(bot))
            return false;

        CancelLoot(bot);
        {
            std::lock_guard guard(windowLock);
            windows.emplace(batch.Bot, Window::Invited);
        }
        delivery.Started = true;
        delivery.Deadline = Clock::now() + TradeTimeout;
        WorldPacket invite(CMSG_INITIATE_TRADE, sizeof(uint64));
        invite << sender->GetGUID();
        bot->GetSession()->HandleInitiateTradeOpcode(invite);
    }
    if (Clock::now() >= delivery.Deadline || bot->GetTrader() != sender || sender->GetTrader() != bot)
        return false;

    Window const window = GetWindow(batch.Bot);
    if (window == Window::Closed)
        return false;
    if (window != Window::Open)
        return true;
    if (!delivery.Offered)
    {
        delivery.Offered = Offer(batch, bot, sender);
        return delivery.Offered;
    }
    if (!sender->GetTradeData()->IsAccepted())
        return true;

    // This is the only free transfer. The player must have accepted the exact, one-way offer.
    if (!Unchanged(batch, bot, sender))
        return false;

    // A trade can complete even if the core returns one slot to its original owner.
    // Compare totals by entry because incoming stacks can merge in the player's bags.
    struct Balance
    {
        uint32 Requested = 0;
        uint32 Bot = 0;
        uint32 Recipient = 0;
    };
    std::map<uint32, Balance> balances;
    for (Stack const& entry : batch.Stacks)
        balances[entry.Entry].Requested += entry.Count;
    for (auto& [id, balance] : balances)
    {
        balance.Bot = bot->GetItemCount(id);
        balance.Recipient = sender->GetItemCount(id);
    }

    WorldPacket accept(CMSG_ACCEPT_TRADE, sizeof(uint32));
    accept << uint32(0);
    bot->GetSession()->HandleAcceptTradeOpcode(accept);
    if (GetWindow(batch.Bot) != Window::Complete || bot->GetTradeData() || sender->GetTradeData())
        return false;

    bool complete = true;
    for (auto const& [id, balance] : balances)
    {
        uint32 const left = bot->GetItemCount(id);
        uint32 const received = sender->GetItemCount(id);
        uint32 const sent = balance.Bot > left ? balance.Bot - left : 0;
        uint32 const gained = received > balance.Recipient ? received - balance.Recipient : 0;
        uint32 const confirmed = std::min({sent, gained, balance.Requested});
        if (confirmed)
            Delivered(bot, id, confirmed);
        if (confirmed != balance.Requested)
            complete = false;
    }
    if (!complete)
        return false;

    ForgetWindow(batch.Bot);
    delivery.Batches.pop_front();
    delivery.Started = false;
    delivery.Offered = false;
    return true;
}
}  // namespace

bool IsGiving(Player* bot)
{
    std::lock_guard guard(windowLock);
    return windows.contains(bot->GetGUID());
}

bool HandleGivePacket(Player* bot, WorldPacket const& packet)
{
    if (packet.GetOpcode() != SMSG_TRADE_STATUS && packet.GetOpcode() != SMSG_TRADE_STATUS_EXTENDED)
        return false;

    std::lock_guard guard(windowLock);
    auto it = windows.find(bot->GetGUID());
    if (it == windows.end())
        return false;
    if (packet.GetOpcode() == SMSG_TRADE_STATUS && packet.size() >= sizeof(uint32))
    {
        uint32 const status = packet.read<uint32>(0);
        if (status == TRADE_STATUS_OPEN_WINDOW && it->second == Window::Invited)
            it->second = Window::Open;
        else if (status == TRADE_STATUS_TRADE_COMPLETE && it->second == Window::Open)
            it->second = Window::Complete;
        else if (status != TRADE_STATUS_TRADE_ACCEPT && status != TRADE_STATUS_BACK_TO_TRADE &&
                 status != TRADE_STATUS_OPEN_WINDOW)
            it->second = Window::Closed;
    }
    return true;
}

bool StartGive(Order const& order, Player* sender, std::vector<Player*> const& bots)
{
    if (sender->GetTrader() || deliveries.contains(sender->GetGUID()) || order.Argument.empty())
        return false;

    Delivery delivery;
    uint32 remaining = order.Count;
    uint32 nameMatch = 0;
    bool ambiguous = false;
    for (Player* bot : bots)
    {
        if (!CanGive(sender, bot) || bot->GetTrader() || IsGiving(bot))
            continue;

        VisitBagSlots(bot,
                      [&](uint8 bag, uint8 slot)
                      {
                          Item* item = bot->GetItemByPos(bag, slot);
                          if (!Tradable(item, bot, sender) || !MatchesItem(item->GetTemplate(), order.Argument))
                              return true;

                          if (order.Argument != "ore" && order.Argument != "herb" && order.Argument != "cloth")
                          {
                              if (nameMatch && nameMatch != item->GetEntry())
                                  ambiguous = true;
                              nameMatch = item->GetEntry();
                          }
                          if (order.Count && remaining == 0)
                              return true;

                          if (delivery.Batches.empty() || delivery.Batches.back().Bot != bot->GetGUID() ||
                              delivery.Batches.back().Stacks.size() == TRADE_SLOT_TRADED_COUNT)
                              delivery.Batches.push_back({bot->GetGUID(), {}});

                          uint32 const count = order.Count ? std::min(item->GetCount(), remaining) : item->GetCount();
                          delivery.Batches.back().Stacks.push_back({item->GetGUID(), item->GetEntry(), count});
                          if (order.Count)
                              remaining -= count;
                          return true;
                      });
    }

    if (delivery.Batches.empty() || ambiguous || remaining)
        return false;
    deliveries.emplace(sender->GetGUID(), std::move(delivery));
    return true;
}

void UpdateGive()
{
    for (auto it = deliveries.begin(); it != deliveries.end();)
    {
        Player* sender = ObjectAccessor::FindPlayer(it->first);
        Delivery& delivery = it->second;
        ObjectGuid const guid = delivery.Batches.front().Bot;
        Player* bot = ObjectAccessor::FindPlayer(guid);
        if (!AdvanceDelivery(delivery, bot, sender))
        {
            if (delivery.Started)
            {
                if (bot && sender && bot->GetTrader() == sender)
                    bot->TradeCancel(true);
                ForgetWindow(guid);
            }
            if (sender)
                Notify(sender, "Передача остановлена. Проверьте обмен, расстояние и место в сумках.");
            it = deliveries.erase(it);
        }
        else if (delivery.Batches.empty())
            it = deliveries.erase(it);
        else
            ++it;
    }
}
}  // namespace PartyOrders
