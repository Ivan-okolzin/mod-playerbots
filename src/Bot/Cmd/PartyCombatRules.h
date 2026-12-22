/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PARTY_COMBAT_RULES_H
#define PLAYERBOTS_PARTY_COMBAT_RULES_H

#include <array>
#include <cstdint>

namespace PartyOrders::CombatRules
{
enum class Role
{
    Tank,
    Healer,
    Melee,
    Ranged,
    Other
};

inline constexpr std::array PullOrder{Role::Tank, Role::Melee, Role::Ranged};

constexpr Role CombatRole(bool tank, bool healer, bool damage, bool melee)
{
    if (tank)
        return Role::Tank;
    if (healer)
        return Role::Healer;
    if (!damage)
        return Role::Other;
    return melee ? Role::Melee : Role::Ranged;
}

constexpr bool Damage(Role role) { return role == Role::Melee || role == Role::Ranged; }

constexpr bool HealCandidate(Role role, bool fallback) { return fallback ? Damage(role) : role == Role::Healer; }

constexpr int ResurrectionPriority(bool sender, Role role)
{
    if (sender)
        return 0;
    if (role == Role::Healer)
        return 1;
    return role == Role::Tank ? 2 : 3;
}

constexpr bool SameCast(std::uint32_t expectedId, std::uint64_t expectedDeadline, std::uint32_t currentId,
                        std::uint64_t currentDeadline)
{
    return expectedId && expectedDeadline && expectedId == currentId && expectedDeadline == currentDeadline;
}

constexpr bool CanFocus(bool inCombat, bool engagedByGroup, Role role)
{
    return inCombat && engagedByGroup && Damage(role);
}
}  // namespace PartyOrders::CombatRules

#endif
