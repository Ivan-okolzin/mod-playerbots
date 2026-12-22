/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PARTY_LANGUAGE_H
#define PLAYERBOTS_PARTY_LANGUAGE_H

#include <string_view>

#include "PartyOrderTypes.h"

namespace PartyOrders
{
struct Interpretation : Intent
{
    bool UsedModel = false;
    bool BlockLegacy = false;
};

std::string Normalize(std::string_view text);
Interpretation Interpret(std::string const& text);
}  // namespace PartyOrders
#endif
