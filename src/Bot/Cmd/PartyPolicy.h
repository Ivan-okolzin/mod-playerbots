/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PARTY_POLICY_H
#define PLAYERBOTS_PARTY_POLICY_H

#include <cstddef>
#include <vector>

namespace PartyOrders
{
constexpr std::size_t MaxBots = 4;

// Resolve and classify only the recipients of the original event, before creating any bot-side work.
template <class MemberRange, class Recipient, class Subgroup, class Resolve, class Accept>
std::vector<Recipient> Recipients(MemberRange const& members, Recipient whisper, Subgroup subgroup, Resolve resolve,
                                  Accept accept)
{
    if (whisper)
        return accept(whisper) ? std::vector<Recipient>{whisper} : std::vector<Recipient>{};

    std::vector<Recipient> result;
    for (auto const& member : members)
    {
        if (member.group != subgroup)
            continue;
        Recipient candidate = resolve(member.guid);
        if (candidate && accept(candidate))
            result.push_back(candidate);
        if (result.size() == MaxBots)
            break;
    }
    return result;
}
}  // namespace PartyOrders
#endif
