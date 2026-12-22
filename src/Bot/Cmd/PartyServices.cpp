/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <limits>
#include <set>

#include "Bag.h"
#include "Creature.h"
#include "Item.h"
#include "ObjectMgr.h"
#include "PartyOrders.h"
#include "Player.h"
#include "PlayerbotFactory.h"
#include "Playerbots.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "Trainer.h"
#include "WorldSession.h"

namespace PartyOrders
{
namespace
{
Creature* ServiceNpc(Player* bot, ObjectGuid guid, NPCFlags flag)
{
    Creature* npc = bot->GetNPCIfCanInteractWith(guid, flag);
    if (!npc || !npc->IsAlive() || npc->IsInCombat() || npc->IsDuringRemoveFromWorld() || !bot->IsWithinLOSInMap(npc))
        return nullptr;

    return npc;
}

GuidVector Candidates(Player* bot, ObjectGuid target, NPCFlags flag)
{
    if (ServiceNpc(bot, target, flag))
        return {target};

    PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
    if (!ai || !ai->GetAiObjectContext())
        return {};

    return ai->GetAiObjectContext()->GetValue<GuidVector>("nearest npcs")->Get();
}

std::string Train(Player* bot, ObjectGuid target)
{
    Creature* npc = ServiceNpc(bot, target, UNIT_NPC_FLAG_TRAINER);
    if (!npc)
        return {};

    Trainer::Trainer* trainer = sObjectMgr->GetTrainer(npc->GetEntry());
    if (!trainer || trainer->GetTrainerType() != Trainer::Type::Class || !trainer->IsTrainerValidForPlayer(bot))
        return {};

    // A lower rank may unlock a spell earlier in the list. Never charge for the same attempt twice.
    std::set<uint32> attempted;
    uint32 learned = 0;
    bool shortOfGold = false;
    bool progress;
    do
    {
        progress = false;
        for (Trainer::Spell const& spell : trainer->GetSpells())
        {
            if (attempted.contains(spell.SpellId) || !sSpellMgr->GetSpellInfo(spell.SpellId) ||
                !PlayerbotFactory::IsTrainerSpellAllowedForBot(bot, trainer, &spell) ||
                !trainer->CanTeachSpell(bot, &spell))
                continue;

            uint32 const price = static_cast<uint32>(spell.MoneyCost * bot->GetReputationPriceDiscount(npc));
            if (!bot->HasEnoughMoney(price))
            {
                shortOfGold = true;
                continue;
            }

            attempted.insert(spell.SpellId);
            trainer->TeachSpell(npc, bot, spell.SpellId);
            if (!trainer->CanTeachSpell(bot, &spell))
            {
                ++learned;
                progress = true;
            }
        }
    } while (progress);

    std::string result = Acore::StringFormat("изучено умений — {}", learned);
    if (shortOfGold)
        result += ", на часть умений не хватило золота";
    if (learned < attempted.size())
        result += ", не все умения удалось изучить";
    return result;
}

bool NeedsRepair(Item* item)
{
    return item && item->GetUInt32Value(ITEM_FIELD_DURABILITY) < item->GetUInt32Value(ITEM_FIELD_MAXDURABILITY);
}

bool NeedsRepair(Player* bot)
{
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        if (NeedsRepair(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot)))
            return true;

    for (uint8 slot = INVENTORY_SLOT_BAG_START; slot < INVENTORY_SLOT_BAG_END; ++slot)
    {
        Bag* bag = bot->GetBagByPos(slot);
        if (!bag)
            continue;

        uint32 const size = std::min<uint32>(bag->GetBagSize(), MAX_BAG_SIZE);
        for (uint8 pos = 0; pos < size; ++pos)
            if (NeedsRepair(bag->GetItemByPos(pos)))
                return true;
    }

    return false;
}

std::string Repair(Player* bot, ObjectGuid target)
{
    if (!NeedsRepair(bot))
        return "ремонт не требуется";

    for (ObjectGuid guid : Candidates(bot, target, UNIT_NPC_FLAG_REPAIR))
    {
        Creature* npc = ServiceNpc(bot, guid, UNIT_NPC_FLAG_REPAIR);
        if (!npc)
            continue;

        float discount = bot->GetReputationPriceDiscount(npc);
        sScriptMgr->OnPlayerBeforeDurabilityRepair(bot, guid, ObjectGuid::Empty, discount, false);
        bot->DurabilityRepairAll(true, discount, false);
        if (NeedsRepair(bot))
            return "не хватило золота на полный ремонт";

        return "снаряжение отремонтировано";
    }

    return {};
}

uint32 StackLimit(uint32 id)
{
    ItemTemplate const* item = sObjectMgr->GetItemTemplate(id);
    if (!item || !item->BuyCount || item->BuyPrice <= 0 || item->IsCurrencyToken() || item->Stackable <= 0 ||
        item->Stackable == std::numeric_limits<int32>::max())
        return 0;

    uint32 const stackSize = item->GetMaxStackSize();
    return item->MaxCount > 0 ? std::min(stackSize, static_cast<uint32>(item->MaxCount)) : stackSize;
}

std::set<uint32> ClassReagents(Player* bot)
{
    std::set<uint32> items;
    for (auto const& [id, spell] : bot->GetSpellMap())
    {
        if (!spell || !bot->HasActiveSpell(id))
            continue;

        SpellInfo const* info = sSpellMgr->GetSpellInfo(id);
        if (!info || info->SpellFamilyName == SPELLFAMILY_GENERIC || bot->CanNoReagentCast(info))
            continue;

        for (uint8 i = 0; i < MAX_SPELL_REAGENTS; ++i)
            if (info->Reagent[i] > 0 && info->ReagentCount[i])
                items.insert(static_cast<uint32>(info->Reagent[i]));
    }

    return items;
}

struct Purchase
{
    uint32 Bought = 0;
    bool Offered = false;
    bool ShortOfGold = false;
};

void BuyReagent(Player* bot, Creature* npc, uint32 slot, VendorItem const* offer, Purchase& result)
{
    ItemTemplate const* item = sObjectMgr->GetItemTemplate(offer->item);
    uint32 const limit = StackLimit(offer->item);
    if (!item || !limit)
        return;

    result.Offered = true;
    uint32 const before = bot->GetItemCount(offer->item);
    if (before >= limit)
        return;

    // A vendor count denotes lots, not individual items. Never round up past the stack cap.
    uint32 lots = (limit - before) / item->BuyCount;
    if (offer->maxcount)
        lots = std::min(lots, npc->GetVendorItemCurrentCount(offer) / item->BuyCount);
    lots = std::min<uint32>(lots, std::numeric_limits<uint8>::max());
    lots = std::min<uint32>(lots, MAX_MONEY_AMOUNT / item->BuyPrice);
    float const discount = bot->GetReputationPriceDiscount(npc);
    while (lots && !bot->HasEnoughMoney(static_cast<uint32>(item->BuyPrice * lots * discount)))
    {
        result.ShortOfGold = true;
        --lots;
    }
    if (!lots)
        return;

    // The core validates bag space, stock, price and reputation. Its return value denotes limited stock.
    bot->BuyItemFromVendorSlot(npc->GetGUID(), slot, offer->item, static_cast<uint8>(lots), NULL_BAG, NULL_SLOT);
    uint32 const after = bot->GetItemCount(offer->item);
    if (after > before)
        result.Bought += after - before;
}

std::string Reagents(Player* bot, ObjectGuid target)
{
    std::set<uint32> needed = ClassReagents(bot);
    if (needed.empty())
        return "классовые реагенты не требуются";

    std::erase_if(needed, [bot](uint32 id) { return bot->GetItemCount(id) >= StackLimit(id); });
    if (needed.empty())
        return "запас реагентов уже пополнен";

    Purchase result;
    for (ObjectGuid guid : Candidates(bot, target, UNIT_NPC_FLAG_VENDOR))
    {
        Creature* npc = ServiceNpc(bot, guid, UNIT_NPC_FLAG_VENDOR);
        if (!npc)
            continue;

        VendorItemData const* items = npc->GetVendorItems();
        if (!items)
            continue;

        // BuyItemFromVendorSlot otherwise uses the virtual vendor from a previous gossip menu.
        if (bot->GetSession()->GetCurrentVendor())
            bot->GetSession()->SendListInventory(guid);
        if (bot->GetSession()->GetCurrentVendor())
            continue;

        for (uint32 slot = 0; slot < items->GetItemCount(); ++slot)
        {
            VendorItem const* offer = items->GetItem(slot);
            if (offer && !offer->ExtendedCost && needed.contains(offer->item))
                BuyReagent(bot, npc, slot, offer, result);
        }
    }

    if (!result.Offered)
        return {};

    std::string report = Acore::StringFormat("куплено реагентов — {}", result.Bought);
    if (result.ShortOfGold)
        report += ", не хватило золота";
    else if (std::any_of(needed.begin(), needed.end(),
                         [bot](uint32 id) { return bot->GetItemCount(id) < StackLimit(id); }))
        report += ", не все стопки удалось пополнить";
    return report;
}
}  // namespace

bool ExecuteServices(Order const& order, Player* sender, std::vector<Player*> const& bots)
{
    if (order.Action != Kind::Train && order.Action != Kind::Repair && order.Action != Kind::Reagents)
        return false;

    if (!sender || sender->IsInCombat())
    {
        if (sender)
            Notify(sender, "Услуги доступны только вне боя.");
        return true;
    }

    bool reported = false;
    for (Player* bot : bots)
    {
        if (!bot || !bot->GetSession() || !bot->IsInWorld() || bot->IsDuringRemoveFromWorld() || !bot->IsAlive() ||
            bot->IsInCombat() || bot->IsInFlight() || bot->IsBeingTeleported() || bot->GetTrader() ||
            bot->HasUnitState(UNIT_STATE_DIED))
            continue;

        uint32 const before = bot->GetMoney();
        std::string report;
        if (order.Action == Kind::Train)
            report = Train(bot, order.Target);
        else if (order.Action == Kind::Repair)
            report = Repair(bot, order.Target);
        else
            report = Reagents(bot, order.Target);

        if (report.empty())
            continue;

        if (before > bot->GetMoney())
        {
            uint32 const spent = before - bot->GetMoney();
            report += Acore::StringFormat(", потрачено {} з. {} с. {} м.", spent / GOLD, spent % GOLD / SILVER,
                                          spent % SILVER);
        }

        Notify(sender, bot->GetName() + " — " + report);
        reported = true;
    }

    if (!reported)
    {
        if (order.Action == Kind::Train)
            Notify(sender, "Выбери классового наставника рядом с ботом вне боя.");
        else if (order.Action == Kind::Repair)
            Notify(sender, "Нужен ремонтник рядом с ботом вне боя.");
        else
            Notify(sender, "Нужен торговец подходящими реагентами рядом с ботом вне боя.");
    }

    return true;
}
}  // namespace PartyOrders
