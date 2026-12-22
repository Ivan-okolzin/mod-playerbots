/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PARTY_ORDERS_H
#define PLAYERBOTS_PARTY_ORDERS_H

#include <vector>

#include "ObjectGuid.h"
#include "PartyOrderTypes.h"
#include "Position.h"

class Player;
class Group;

namespace PartyOrders
{
struct Order : Intent
{
    ObjectGuid Sender;
    ObjectGuid Target;
    Position Origin;
    uint32 MapId = 0;
    uint32 InstanceId = 0;
    uint32 CastId = 0;
    uint64 CastStart = 0;
    uint64 Serial = 0;
    bool Whisper = false;
};

bool Eligible(Player* sender, Player* bot);
bool Managed(Player* bot);
void Notify(Player* sender, std::string const& message);
void SnapshotCast(Order& order, Player* sender);
bool ExecuteCombat(Order const& order, Player* sender, std::vector<Player*> const& bots);
void UpdateCombat();
bool ExecuteLoot(Order const& order, Player* sender, std::vector<Player*> const& bots);
void UpdateLoot();
bool ExecuteServices(Order const& order, Player* sender, std::vector<Player*> const& bots);

bool Handle(Player* sender, uint32 type, std::string const& text, Group* group, Player* receiver);
bool SuppressReply(Player* bot, ObjectGuid sender, uint32 type, std::string const& text);
void Update(uint32 diff);
void Shutdown();
void Logout(Player* player);
}  // namespace PartyOrders
#endif
