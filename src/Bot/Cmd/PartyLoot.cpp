/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PartyLoot.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <list>
#include <map>
#include <mutex>
#include <unordered_set>

#include "CellImpl.h"
#include "CharacterDatabase.h"
#include "Event.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "LootAction.h"
#include "LootObjectStack.h"
#include "MotionMaster.h"
#include "NearestGameObjects.h"
#include "ObjectAccessor.h"
#include "Playerbots.h"
#include "UseItemAction.h"
#include "Util.h"

namespace PartyOrders
{
namespace
{
using Clock = std::chrono::steady_clock;
constexpr float GatherRadius = 15.0f;
constexpr float MaxSeparation = 40.0f;
constexpr uint32 WalkDelay = 350;
constexpr auto ApproachLimit = std::chrono::seconds(12);
constexpr auto LootLimit = std::chrono::seconds(20);

struct Route
{
    Order Request;
    std::deque<ObjectGuid> Stops;
    Clock::time_point Deadline{};
    Clock::time_point NextMove{};
    bool Started = false;
    bool Walking = false;
    bool Returning = false;
};

// Only the world update advances routes. Loot and inventory hooks also run on map threads.
std::map<ObjectGuid, Route> routes;
std::map<ObjectGuid, ObjectGuid> closingWindows;
std::mutex inventoryLock;
std::map<ObjectGuid, ObjectGuid> sources;
using Counts = std::map<uint32, uint32>;
std::map<ObjectGuid, Counts> held;
// Populated once at startup and consumed on the world thread, before bot AI can clean its bags.
std::unordered_set<uint32> savedOwners;

// One character setting, serialized by the core at the usual character save.
// Index 0 holds the number of (entry, count) pairs. Never use an item ID as an array index.
std::string const StorageKey = "pb_party_loot_v1";
constexpr uint32 MaxEntries = 256;

void SaveCounts(Player* bot, Counts const& counts)
{
    uint32 size = 0;
    for (auto const& [entry, count] : counts)
    {
        if (size == MaxEntries)
            break;
        bot->UpdatePlayerSetting(StorageKey, 1 + 2 * size, entry);
        bot->UpdatePlayerSetting(StorageKey, 2 + 2 * size, count);
        ++size;
    }
    bot->UpdatePlayerSetting(StorageKey, 0, size);
}

void SetSource(ObjectGuid bot, ObjectGuid source)
{
    std::lock_guard guard(inventoryLock);
    if (source)
        sources[bot] = source;
    else
        sources.erase(bot);
}

// Autostore and loot release packets can still be queued when combat cancels a route.
// Retain the exact source only until that loot window closes.
void EndSource(Player* bot, ObjectGuid guid)
{
    if (bot && IsOrderedLoot(bot, bot->GetLootGUID()))
        closingWindows[guid] = bot->GetLootGUID();
    else
    {
        closingWindows.erase(guid);
        SetSource(guid, ObjectGuid::Empty);
    }
}

bool Available(Player* bot, Player* sender)
{
    return bot && sender && bot->IsInWorld() && sender->IsInWorld() && bot->IsAlive() && sender->IsAlive() &&
           !bot->IsInCombat() && !sender->IsInCombat() && !bot->IsBeingTeleported() && !bot->IsInFlight() &&
           !bot->GetVehicle() && !bot->GetTrader() && bot->IsWithinDistInMap(sender, MaxSeparation) &&
           bot->GetSession() && Eligible(sender, bot);
}

uint32 Profession(GameObject* object)
{
    LockEntry const* lock = sLockStore.LookupEntry(object->GetGOInfo()->GetLockId());
    if (!lock)
        return SKILL_NONE;

    for (uint8 index = 0; index < MAX_LOCK_CASE; ++index)
    {
        if (lock->Type[index] != LOCK_KEY_SKILL)
            continue;

        uint32 const skill = SkillByLockType(LockType(lock->Index[index]));
        if (skill == SKILL_MINING || skill == SKILL_HERBALISM || skill == SKILL_FISHING)
            return skill;
    }
    return SKILL_NONE;
}

bool Matches(GameObject* object, Order const& order)
{
    if (!object || !object->IsInWorld() || !object->isSpawned() || object->GetGoState() != GO_STATE_READY ||
        object->getLootState() != GO_READY || object->HasFlag(GAMEOBJECT_FLAGS, GO_FLAG_NOT_SELECTABLE) ||
        order.Origin.GetExactDist(object) > GatherRadius)
        return false;

    GameobjectTypes const type = object->GetGoType();
    if (type == GAMEOBJECT_TYPE_CHEST)
    {
        uint32 const skill = Profession(object);
        if (order.Action == Kind::Gather)
            return (skill == SKILL_MINING && (order.Argument.empty() || order.Argument == "ore")) ||
                   (skill == SKILL_HERBALISM && (order.Argument.empty() || order.Argument == "herb"));

        return skill == SKILL_NONE && (order.Argument.empty() || order.Argument == "chest");
    }
    if (order.Action != Kind::Open)
        return false;
    if (order.Argument == "door")
        return type == GAMEOBJECT_TYPE_DOOR;

    // Buttons and levers share a GO type. Never infer a lever from an arbitrary scripted goober.
    if (type != GAMEOBJECT_TYPE_BUTTON && type != GAMEOBJECT_TYPE_GOOBER)
        return false;

    std::wstring name;
    if (!Utf8toWStr(object->GetNameForLocaleIdx(LOCALE_ruRU) + " " + object->GetName(), name))
        return false;
    wstrToLower(name);
    if (order.Argument == "lever")
        return name.find(L"рычаг") != std::wstring::npos || name.find(L"lever") != std::wstring::npos;

    return order.Argument == "button" &&
           (name.find(L"кнопк") != std::wstring::npos || name.find(L"button") != std::wstring::npos);
}

bool CanOperate(Player* bot, GameObject* object, uint32& key)
{
    uint32 const lockId = object->GetGOInfo()->GetLockId();
    bool const locked = object->HasFlag(GAMEOBJECT_FLAGS, GO_FLAG_LOCKED);
    if (!lockId)
        return !locked;

    LockEntry const* lock = sLockStore.LookupEntry(lockId);
    if (!lock)
        return false;

    for (uint8 index = 0; index < MAX_LOCK_CASE; ++index)
    {
        if (lock->Type[index] == LOCK_KEY_ITEM && lock->Index[index] && bot->HasItemCount(lock->Index[index], 1))
        {
            key = lock->Index[index];
            return true;
        }

        if (lock->Type[index] == LOCK_KEY_SKILL && !locked &&
            (lock->Index[index] == LOCKTYPE_OPEN || lock->Index[index] == LOCKTYPE_QUICK_OPEN ||
             lock->Index[index] == LOCKTYPE_OPEN_KNEELING || lock->Index[index] == LOCKTYPE_SLOW_OPEN))
            return true;
    }
    return false;
}

bool CanTake(Player* bot, GameObject* object)
{
    if (!bot->InSamePhase(object) || object->IsHostileTo(bot) ||
        (object->HasFlag(GAMEOBJECT_FLAGS, GO_FLAG_INTERACT_COND) && !object->ActivateToQuest(bot)))
        return false;
    if (object->GetGoType() == GAMEOBJECT_TYPE_CHEST)
        return LootObject(bot, object->GetGUID()).IsLootPossible(bot);

    uint32 key = 0;
    return CanOperate(bot, object, key);
}

bool CanLootBody(Player* bot, Creature* body)
{
    return body && body->IsInWorld() && body->getDeathState() == DeathState::Corpse &&
           body->HasFlag(UNIT_DYNAMIC_FLAGS, UNIT_DYNFLAG_LOOTABLE) && bot->InSamePhase(body) &&
           bot->isAllowedToLoot(body);
}

void StopWalking(Player* bot, Route& route)
{
    if (route.Walking && bot && bot->IsInWorld() && !bot->IsInCombat() &&
        bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == POINT_MOTION_TYPE)
    {
        bot->GetMotionMaster()->MovementExpired();
        bot->StopMoving();
    }
    route.Walking = false;
}

void Approach(Player* bot, WorldObject* target, Route& route)
{
    if (bot->IsNonMeleeSpellCast(false))
        return;

    GET_PLAYERBOT_AI(bot)->SetNextCheckDelay(WalkDelay);
    auto const now = Clock::now();
    if (route.NextMove > now || (route.Walking && bot->isMoving() &&
                                 bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == POINT_MOTION_TYPE))
        return;

    bot->GetMotionMaster()->MovePoint(0, target->GetPosition(), FORCED_MOVEMENT_NONE, 0.0f, true, false);
    route.NextMove = now + std::chrono::seconds(1);
    route.Walking = true;
}

void ReleaseStop(Player* bot, Route& route)
{
    StopWalking(bot, route);
    if (bot && !route.Stops.empty())
    {
        if (PlayerbotAI* ai = GET_PLAYERBOT_AI(bot))
        {
            AiObjectContext* context = ai->GetAiObjectContext();
            if (AI_VALUE(LootObject, "loot target").guid == route.Stops.front())
                context->GetValue<LootObject>("loot target")->Set(LootObject());
        }
    }
}

bool Visit(Player* bot, Route& route)
{
    ObjectGuid const guid = route.Stops.front();
    PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
    AiObjectContext* context = ai->GetAiObjectContext();
    LootObjectStack* stack = AI_VALUE(LootObjectStack*, "available loot");
    if (Clock::now() >= route.Deadline)
        return true;
    if (route.Started)
        return !bot->IsNonMeleeSpellCast(false) && bot->GetLootGUID() != guid && !stack->IsLootPending();
    if (bot->IsNonMeleeSpellCast(false) || bot->GetLootGUID() || stack->IsLootPending())
        return false;

    bool const corpse = route.Request.Action == Kind::Loot;
    GameObject* object = corpse ? nullptr : ai->GetGameObject(guid);
    Creature* body = corpse ? ai->GetCreature(guid) : nullptr;
    if (corpse ? !CanLootBody(bot, body) : !Matches(object, route.Request))
        return true;

    WorldObject* target = corpse ? static_cast<WorldObject*>(body) : static_cast<WorldObject*>(object);
    bool const inRange =
        corpse ? bot->IsWithinDistInMap(body, INTERACTION_DISTANCE) : object->IsAtInteractDistance(bot);
    if (!inRange || !bot->IsWithinLOSInMap(target))
    {
        Approach(bot, target, route);
        return false;
    }

    StopWalking(bot, route);
    if (bot->isMoving())
    {
        bot->StopMoving();
        return false;
    }
    if (bot->IsMounted())
    {
        bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
        return false;
    }

    if (object && !CanTake(bot, object))
        return true;
    if (object && object->GetGoType() != GAMEOBJECT_TYPE_CHEST)
    {
        uint32 key = 0;
        if (!CanOperate(bot, object, key))
            return true;

        if (key)
        {
            if (Item* item = bot->GetItemByEntry(key))
                UseItemAction(ai).UseItemOnGameObject(item, guid);
        }
        else
        {
            WorldPacket packet(CMSG_GAMEOBJ_USE, sizeof(uint64));
            packet << guid;
            bot->GetSession()->HandleGameObjectUseOpcode(packet);
        }
        return true;
    }

    LootObject loot(bot, guid);
    if (!loot.IsLootPossible(bot))
        return true;

    context->GetValue<LootObject>("loot target")->Set(loot);
    SetSource(bot->GetGUID(), guid);
    route.Started = OpenLootAction(ai).Execute(Event());
    if (route.Started)
        route.Deadline = Clock::now() + LootLimit;
    return !route.Started;
}

bool Advance(Player* bot, Route& route)
{
    Player* sender = ObjectAccessor::FindPlayer(route.Request.Sender);
    if (!Available(bot, sender) || bot->GetMapId() != route.Request.MapId ||
        bot->GetInstanceId() != route.Request.InstanceId)
        return false;
    if (route.Returning)
    {
        if (Clock::now() >= route.Deadline || bot->IsWithinDistInMap(sender, INTERACTION_DISTANCE))
            return false;
        Approach(bot, sender, route);
        return true;
    }
    if (!Visit(bot, route))
        return true;

    ReleaseStop(bot, route);
    EndSource(bot, bot->GetGUID());
    route.Stops.pop_front();
    route.Started = false;
    route.Deadline = Clock::now() + ApproachLimit;
    route.NextMove = {};
    route.Returning = route.Stops.empty() && route.Request.Action == Kind::Gather;
    return route.Returning || !route.Stops.empty();
}

bool Claimed(ObjectGuid guid)
{
    return std::any_of(routes.begin(), routes.end(),
                       [guid](auto const& pair)
                       {
                           auto const& stops = pair.second.Stops;
                           return std::find(stops.begin(), stops.end(), guid) != stops.end();
                       });
}

void Assign(Player* bot, Order const& order, ObjectGuid object)
{
    auto& route = routes[bot->GetGUID()];
    if (route.Stops.empty())
    {
        route.Request = order;
        route.Deadline = Clock::now() + ApproachLimit;
    }
    route.Stops.push_back(object);
}
}  // namespace

bool IsOrderedLoot(Player* bot, ObjectGuid source)
{
    if (!bot || !source)
        return false;
    std::lock_guard guard(inventoryLock);
    auto const it = sources.find(bot->GetGUID());
    return it != sources.end() && it->second == source;
}

void IndexSavedLoot()
{
    // GetPlayerSetting creates missing keys. Avoid empty settings and per-login queries for unrelated bots.
    if (QueryResult rows = CharacterDatabase.Query("SELECT guid FROM character_settings WHERE source = '{}' "
                                                   "AND data NOT LIKE '0 %'",
                                                   StorageKey))
        do
        {
            savedOwners.insert(rows->Fetch()[0].Get<uint32>());
        } while (rows->NextRow());
}

void RestoreSavedLoot(Player* bot)
{
    if (savedOwners.erase(bot->GetGUID().GetCounter()))
        RestoreLoot(bot);
}

void RestoreLoot(Player* bot)
{
    std::lock_guard guard(inventoryLock);
    auto [it, inserted] = held.try_emplace(bot->GetGUID());
    if (!inserted)
        return;

    uint32 const size = std::min(MaxEntries, bot->GetPlayerSetting(StorageKey, 0).value);
    for (uint32 i = 0; i < size; ++i)
    {
        uint32 const entry = bot->GetPlayerSetting(StorageKey, 1 + 2 * i).value;
        uint32 const saved = bot->GetPlayerSetting(StorageKey, 2 + 2 * i).value;
        if (entry && saved)
            if (uint32 const count = std::min(saved, bot->GetItemCount(entry)))
                it->second.emplace(entry, count);
    }
}

void KeepLoot(Player* bot, Item* item, uint32 count, ObjectGuid source)
{
    if (!item || !count || !IsOrderedLoot(bot, source) || !item->CanBeTraded(false, true))
        return;

    std::lock_guard guard(inventoryLock);
    Counts& counts = held[bot->GetGUID()];
    counts[item->GetEntry()] += count;
    SaveCounts(bot, counts);
}

bool IsKeptLoot(Player* bot, uint32 itemId)
{
    std::lock_guard guard(inventoryLock);
    auto const it = held.find(bot->GetGUID());
    return it != held.end() && it->second.contains(itemId);
}

void Delivered(Player* bot, uint32 itemId, uint32 count)
{
    std::lock_guard guard(inventoryLock);
    auto it = held.find(bot->GetGUID());
    if (it == held.end())
        return;

    auto item = it->second.find(itemId);
    if (item != it->second.end())
    {
        if (item->second <= count)
            it->second.erase(item);
        else
            item->second -= count;
        SaveCounts(bot, it->second);
    }
}

void CancelLoot(Player* bot)
{
    auto const it = routes.find(bot->GetGUID());
    if (it == routes.end())
        return;

    ReleaseStop(bot, it->second);
    EndSource(bot, it->first);
    routes.erase(it);
}

bool ExecuteLoot(Order const& order, Player* sender, std::vector<Player*> const& bots)
{
    if (order.Action == Kind::Give)
        return StartGive(order, sender, bots);
    if (order.Action != Kind::Gather && order.Action != Kind::Open && order.Action != Kind::Loot)
        return false;

    std::vector<Player*> available;
    for (Player* bot : bots)
    {
        if (!Available(bot, sender))
            continue;

        CancelLoot(bot);
        available.push_back(bot);
    }
    if (available.empty() || sender->GetMapId() != order.MapId || sender->GetInstanceId() != order.InstanceId)
        return false;

    if (order.Action == Kind::Loot)
    {
        Creature* body = order.Target.IsCreature() ? sender->GetMap()->GetCreature(order.Target) : nullptr;
        if (!body || Claimed(order.Target) || order.Origin.GetExactDist(body) > MaxSeparation)
            return false;

        for (Player* bot : available)
        {
            if (CanLootBody(bot, body))
            {
                Assign(bot, order, order.Target);
                return true;
            }
        }
        return false;
    }

    float const distance = order.Origin.GetExactDist(sender);
    if (distance > MaxSeparation)
        return false;
    float const radius = GatherRadius + distance;
    std::list<GameObject*> objects;
    AnyGameObjectInObjectRangeCheck check(sender, radius);
    Acore::GameObjectListSearcher<AnyGameObjectInObjectRangeCheck> searcher(sender, objects, check);
    Cell::VisitObjects(sender, searcher, radius);
    objects.remove_if([&](GameObject* object) { return !Matches(object, order) || Claimed(object->GetGUID()); });
    objects.sort([&](GameObject* left, GameObject* right)
                 { return order.Origin.GetExactDist(left) < order.Origin.GetExactDist(right); });

    bool assigned = false;
    for (GameObject* object : objects)
    {
        for (Player* bot : available)
        {
            if (!CanTake(bot, object))
                continue;
            Assign(bot, order, object->GetGUID());
            if (order.Action == Kind::Open)
                return true;
            assigned = true;
            break;
        }
    }
    return assigned;
}

void UpdateLoot()
{
    for (auto it = closingWindows.begin(); it != closingWindows.end();)
    {
        Player* bot = ObjectAccessor::FindPlayer(it->first);
        if (bot && bot->GetLootGUID() == it->second)
        {
            ++it;
            continue;
        }
        SetSource(it->first, ObjectGuid::Empty);
        it = closingWindows.erase(it);
    }
    for (auto it = routes.begin(); it != routes.end();)
    {
        Player* bot = ObjectAccessor::FindPlayer(it->first);
        if (Advance(bot, it->second))
        {
            ++it;
            continue;
        }
        ReleaseStop(bot, it->second);
        EndSource(bot, it->first);
        it = routes.erase(it);
    }
    UpdateGive();
}
}  // namespace PartyOrders

bool PlayerbotKeepOrderedLoot(Player* player, ObjectGuid lootguid)
{
    return PartyOrders::IsOrderedLoot(player, lootguid);
}
