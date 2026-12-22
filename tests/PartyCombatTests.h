/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PARTY_COMBAT_TESTS_H
#define PLAYERBOTS_PARTY_COMBAT_TESTS_H

#include <cassert>

#include "../src/Bot/Cmd/PartyCombatRules.h"

inline void TestPartyCombat()
{
    using namespace PartyOrders::CombatRules;
    assert(CombatRole(true, false, true, true) == Role::Tank);
    assert(CombatRole(false, true, true, false) == Role::Healer);
    assert(CombatRole(false, false, true, true) == Role::Melee);
    assert(CombatRole(false, false, true, false) == Role::Ranged);
    assert(CombatRole(false, false, false, true) == Role::Other);
    assert(PullOrder.size() == 3 && PullOrder[0] == Role::Tank && PullOrder[1] == Role::Melee &&
           PullOrder[2] == Role::Ranged);
    assert(HealCandidate(Role::Healer, false));
    assert(!HealCandidate(Role::Melee, false));
    assert(HealCandidate(Role::Ranged, true));
    assert(!HealCandidate(Role::Tank, false) && !HealCandidate(Role::Tank, true));
    assert(!CanFocus(false, false, Role::Melee));
    assert(!CanFocus(true, false, Role::Ranged));
    assert(!CanFocus(true, true, Role::Healer));
    assert(!CanFocus(true, true, Role::Tank));
    assert(CanFocus(true, true, Role::Melee) && CanFocus(true, true, Role::Ranged));
    assert(ResurrectionPriority(true, Role::Ranged) < ResurrectionPriority(false, Role::Healer));
    assert(ResurrectionPriority(false, Role::Healer) < ResurrectionPriority(false, Role::Tank));
    assert(ResurrectionPriority(false, Role::Tank) < ResurrectionPriority(false, Role::Melee));
    assert(SameCast(123, 12345, 123, 12345));
    assert(!SameCast(123, 12345, 123, 12346));
    assert(!SameCast(123, 12345, 456, 12345));
    assert(!SameCast(0, 0, 0, 0));
}

#endif
