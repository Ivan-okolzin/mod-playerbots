/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PARTY_COMBAT_TESTS_H
#define PLAYERBOTS_PARTY_COMBAT_TESTS_H

#include <stdexcept>

#include "../src/Bot/Cmd/PartyCombatRules.h"

inline void CheckCombatRule(bool passed)
{
    if (!passed)
        throw std::runtime_error("party combat rule failed");
}

inline void TestPartyCombat()
{
    using namespace PartyOrders::CombatRules;
    CheckCombatRule(CombatRole(true, false, true, true) == Role::Tank);
    CheckCombatRule(CombatRole(false, true, true, false) == Role::Healer);
    CheckCombatRule(CombatRole(false, false, true, true) == Role::Melee);
    CheckCombatRule(CombatRole(false, false, true, false) == Role::Ranged);
    CheckCombatRule(CombatRole(false, false, false, true) == Role::Other);
    CheckCombatRule(PullOrder.size() == 3 && PullOrder[0] == Role::Tank && PullOrder[1] == Role::Melee &&
                    PullOrder[2] == Role::Ranged);
    CheckCombatRule(HealCandidate(Role::Healer, false));
    CheckCombatRule(!HealCandidate(Role::Melee, false));
    CheckCombatRule(HealCandidate(Role::Ranged, true));
    CheckCombatRule(!HealCandidate(Role::Tank, false) && !HealCandidate(Role::Tank, true));
    CheckCombatRule(!CanFocus(false, false, Role::Melee));
    CheckCombatRule(!CanFocus(true, false, Role::Ranged));
    CheckCombatRule(!CanFocus(true, true, Role::Healer));
    CheckCombatRule(!CanFocus(true, true, Role::Tank));
    CheckCombatRule(CanFocus(true, true, Role::Melee) && CanFocus(true, true, Role::Ranged));
    CheckCombatRule(ResurrectionPriority(true, Role::Ranged) < ResurrectionPriority(false, Role::Healer));
    CheckCombatRule(ResurrectionPriority(false, Role::Healer) < ResurrectionPriority(false, Role::Tank));
    CheckCombatRule(ResurrectionPriority(false, Role::Tank) < ResurrectionPriority(false, Role::Melee));
    CheckCombatRule(SameCast(123, 12345, 123, 12345));
    CheckCombatRule(!SameCast(123, 12345, 123, 12346));
    CheckCombatRule(!SameCast(123, 12345, 456, 12345));
    CheckCombatRule(!SameCast(0, 0, 0, 0));
}

#endif
