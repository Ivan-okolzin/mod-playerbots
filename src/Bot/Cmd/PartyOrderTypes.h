/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PARTY_ORDER_TYPES_H
#define PLAYERBOTS_PARTY_ORDER_TYPES_H

#include <cstdint>
#include <string>

namespace PartyOrders
{
enum class Kind : std::uint8_t
{
    None,
    Pull,
    Focus,
    Heal,
    Follow,
    Stay,
    Come,
    Stop,
    Spread,
    Buff,
    Resurrect,
    Interrupt,
    Gather,
    Open,
    Loot,
    Train,
    Repair,
    Reagents,
    Give
};

struct Intent
{
    Kind Action = Kind::None;
    std::string Argument;
    std::uint32_t Count = 0;
};
}  // namespace PartyOrders
#endif
