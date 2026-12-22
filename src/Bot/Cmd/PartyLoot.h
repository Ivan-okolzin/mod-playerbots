/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PARTY_LOOT_H
#define PLAYERBOTS_PARTY_LOOT_H

#include "PartyOrders.h"

class Item;
class WorldPacket;

namespace PartyOrders
{
void CancelLoot(Player* bot);
void IndexSavedLoot();
void RestoreSavedLoot(Player* bot);
void RestoreLoot(Player* bot);
bool IsOrderedLoot(Player* bot, ObjectGuid source);
void KeepLoot(Player* bot, Item* item, uint32 count, ObjectGuid source);
bool IsKeptLoot(Player* bot, uint32 itemId);
void Delivered(Player* bot, uint32 itemId, uint32 count);

bool StartGive(Order const& order, Player* sender, std::vector<Player*> const& bots);
void UpdateGive();
bool IsGiving(Player* bot);
bool HandleGivePacket(Player* bot, WorldPacket const& packet);
}  // namespace PartyOrders
#endif
