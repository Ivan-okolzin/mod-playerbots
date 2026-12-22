/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

#include "AttackersValue.h"
#include "ChooseTargetActions.h"
#include "Engine.h"
#include "FollowActions.h"
#include "GenericSpellActions.h"
#include "Group.h"
#include "LastMovementValue.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "PartyCombatRules.h"
#include "PartyMemberToResurrect.h"
#include "PartyOrders.h"
#include "Playerbots.h"
#include "PullActions.h"
#include "PullStrategy.h"
#include "ReadyCheckAction.h"
#include "Spell.h"
#include "SpellMgr.h"
#include "TargetValue.h"
#include "Timer.h"

namespace PartyOrders
{
namespace
{
constexpr float SpreadRadius = 11.0f;
constexpr float FollowDistance = 3.0f;
constexpr uint32 FollowInterval = 500;
constexpr uint32 ResurrectInterval = 500;
constexpr uint32 ResurrectTimeout = 60 * IN_MILLISECONDS;

struct Control
{
    ObjectGuid Sender;
    ObjectGuid Pull;
    ObjectGuid Focus;
    bool Paused = false;
    std::map<ObjectGuid, ReactStates> Pets;
    Kind Movement = Kind::None;
    Position Anchor;
    uint32 LastMove = 0;
};

struct Resurrection
{
    ObjectGuid Sender;
    std::vector<ObjectGuid> Casters;
    std::vector<ObjectGuid> Targets;
    uint32 Started;
    uint32 LastTry;
};

// Only the world update touches these collections. The map AI reads its own context.
std::map<ObjectGuid, Control> controls;
std::vector<Resurrection> resurrections;

CombatRules::Role RoleOf(Player* bot)
{
    return CombatRules::CombatRole(PlayerbotAI::IsTank(bot), PlayerbotAI::IsHeal(bot), PlayerbotAI::IsDps(bot),
                                   PlayerbotAI::IsMelee(bot));
}

bool IsDamage(Player* bot) { return CombatRules::Damage(RoleOf(bot)); }

bool Available(Player* bot)
{
    return bot && bot->IsInWorld() && bot->IsAlive() && !bot->IsBeingTeleported() && !bot->IsInFlight() &&
           !bot->IsCharmed() && !bot->HasUnitState(UNIT_STATE_LOST_CONTROL) && !bot->GetVehicle() &&
           GET_PLAYERBOT_AI(bot);
}

bool SameParty(Player* sender, Player* member)
{
    Group* group = sender->GetGroup();
    return member && group && member->GetGroup() == group && group->SameSubGroup(sender, member) &&
           sender->IsInMap(member) && sender->InSamePhase(member);
}

bool InBattle(Player* sender, Unit* enemy = nullptr)
{
    Group* group = sender->GetGroup();
    if (!group || (enemy && !enemy->IsInCombat()))
        return false;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* player = ref->GetSource();
        if (!player || !player->IsInWorld() || !sender->IsInMap(player))
            continue;

        if (enemy)
        {
            if (enemy->IsInCombatWith(player) || (player->GetPet() && enemy->IsInCombatWith(player->GetPet())))
                return true;
        }
        else if (group->SameSubGroup(sender, player) && player->IsInCombat())
            return true;
    }
    return false;
}

bool Allowed(PlayerbotAI* ai, Action& action)
{
    Engine* engine = ai->GetCurrentEngine();
    if (!engine)
        return false;

    for (Multiplier* multiplier : engine->GetMultipliers())
        if (multiplier->GetValue(&action) <= 0.0f)
            return false;

    return true;
}

bool ValidEnemy(Player* bot, Unit* target)
{
    if (!target || !bot->IsInMap(target) || !bot->InSamePhase(target) || !bot->IsValidAttackTarget(target) ||
        !AttackersValue::IsValidTarget(target, bot))
        return false;

    auto const type =
        PlayerbotAI::IsTank(bot) ? TargetValueExclusionType::TankTarget : TargetValueExclusionType::DpsTarget;
    return !GatherStrategyTargetExclusions(GET_PLAYERBOT_AI(bot), type).contains(target->GetGUID());
}

// Encounter multipliers identify DPS assistance by its concrete action type.
class OrderedAttack final : public DpsAssistAction
{
public:
    OrderedAttack(PlayerbotAI* ai, Unit* target) : DpsAssistAction(ai), _target(target) {}
    Unit* GetTarget() override { return _target; }

private:
    Unit* _target;
};

class OrderedSpell final : public CastSpellAction
{
public:
    OrderedSpell(PlayerbotAI* ai, std::string const& name, Unit* target) : CastSpellAction(ai, name), _target(target) {}
    Unit* GetTarget() override { return _target; }

private:
    Unit* _target;
};

class OrderedMovement final : public FollowAction
{
public:
    explicit OrderedMovement(PlayerbotAI* ai) : FollowAction(ai) {}

    bool Go(Position const& where)
    {
        return MoveTo(bot->GetMapId(), where.GetPositionX(), where.GetPositionY(), where.GetPositionZ(), false, true,
                      false, false, MovementPriority::MOVEMENT_COMBAT, true);
    }
};

bool CanMove(PlayerbotAI* ai, OrderedMovement& move)
{
    if (!ai->CanMove())
        return false;

    LastMovement& last = ai->GetAiObjectContext()->GetValue<LastMovement&>("last movement")->Get();
    if (last.priority == MovementPriority::MOVEMENT_FORCED && GetMSTimeDiffToNow(last.msTime) < last.lastdelayTime)
        return false;

    return Allowed(ai, move);
}

void Halt(PlayerbotAI* ai)
{
    if (!ai->CanMove())
        return;

    Player* bot = ai->GetBot();
    ai->GetAiObjectContext()->GetValue<LastMovement&>("last movement")->Get().clear();
    bot->GetMotionMaster()->Clear(false);
    bot->StopMoving();
    bot->GetMotionMaster()->MoveIdle();
}

void InterruptDamage(Unit* unit)
{
    unit->AttackStop();
    for (auto slot : {CURRENT_MELEE_SPELL, CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL, CURRENT_AUTOREPEAT_SPELL})
    {
        Spell* spell = unit->GetCurrentSpell(slot);
        if (spell && !spell->GetSpellInfo()->IsPositive())
            unit->InterruptSpell(slot);
    }
}

void Recall(PlayerbotAI* ai, Control& state)
{
    Player* bot = ai->GetBot();
    for (Unit* unit : bot->m_Controlled)
    {
        Creature* pet = unit ? unit->ToCreature() : nullptr;
        if (!pet || pet->IsTotem() || !pet->IsAlive() || !pet->IsInWorld())
            continue;

        auto const inserted = state.Pets.try_emplace(pet->GetGUID(), pet->GetReactState()).second;
        if (!inserted && !pet->GetVictim() && pet->GetReactState() == REACT_PASSIVE)
            continue;

        pet->SetReactState(REACT_PASSIVE);
        InterruptDamage(pet);
        if (pet == bot->GetPet())
            ai->PetFollow();
        else
        {
            if (CharmInfo* charm = pet->GetCharmInfo())
            {
                charm->SetIsCommandAttack(false);
                charm->SetCommandState(COMMAND_FOLLOW);
                charm->SetIsCommandFollow(true);
            }
            pet->GetMotionMaster()->MoveFollow(bot, PET_FOLLOW_DIST, pet->GetFollowAngle());
        }
    }
}

void Resume(PlayerbotAI* ai, Control& state)
{
    ai->GetAiObjectContext()->PartyHoldFire = false;
    for (Unit* unit : ai->GetBot()->m_Controlled)
    {
        Creature* pet = unit ? unit->ToCreature() : nullptr;
        if (!pet)
            continue;

        auto const it = state.Pets.find(pet->GetGUID());
        if (it != state.Pets.end() && pet->GetReactState() == REACT_PASSIVE)
            pet->SetReactState(it->second);
    }
    state.Pets.clear();
    state.Paused = false;
}

void ClearMovement(PlayerbotAI* ai, Control& state)
{
    state.Movement = Kind::None;
    ai->GetAiObjectContext()->PartyManualMovement = false;
    ai->GetAiObjectContext()->PartyHoldPosition = false;
}

void CancelPull(PlayerbotAI* ai, Control& state)
{
    Player* bot = ai->GetBot();
    if (!state.Pull)
        return;

    ObjectGuid const requested = state.Pull;
    Unit* enemy = ai->GetUnit(requested);
    state.Pull.Clear();
    if (enemy && enemy->IsInCombat())
        return;

    PullStrategy* strategy = PullStrategy::Get(ai);
    if (strategy && ai->GetAiObjectContext()->GetValue<ObjectGuid>("pull strategy target")->Get() == requested &&
        (strategy->HasPullStarted() || strategy->IsPullPendingToStart()))
    {
        PullEndAction(ai).Execute(Event());
        Halt(ai);
        if (!bot->IsInCombat())
            ai->ChangeEngine(BOT_STATE_NON_COMBAT);
    }
    if (!bot->IsInCombat())
    {
        for (auto slot : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL, CURRENT_AUTOREPEAT_SPELL})
            if (Spell* spell = bot->GetCurrentSpell(slot))
                if (spell->m_targets.GetUnitTargetGUID() == requested && !spell->GetSpellInfo()->IsPositive())
                    bot->InterruptSpell(slot);
        if (enemy && bot->GetVictim() == enemy)
            bot->AttackStop();
        if (enemy && ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Get() == enemy)
            ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(nullptr);
    }
}

void Reset(PlayerbotAI* ai, Control& state)
{
    CancelPull(ai, state);
    Resume(ai, state);
    ClearMovement(ai, state);
    ai->GetAiObjectContext()->PartyFocus = 0;
    state = {};
}

Control& State(Player* bot, Player* sender)
{
    Control& state = controls[bot->GetGUID()];
    if (state.Sender && state.Sender != sender->GetGUID())
        Reset(GET_PLAYERBOT_AI(bot), state);
    state.Sender = sender->GetGUID();
    return state;
}

bool TryCast(Player* bot, Unit* target, std::string const& name, uint32 id = 0)
{
    PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
    if (!ai || !target || !bot->IsInMap(target) || !bot->InSamePhase(target) || !bot->IsWithinLOSInMap(target) ||
        bot->IsNonMeleeSpellCast(false, false, true))
        return false;

    bool const weapon = id != 0;
    if (!id)
        id = ai->GetAiObjectContext()->GetValue<uint32>("spell id", name)->Get();
    SpellInfo const* info = sSpellMgr->GetSpellInfo(id);
    if (!info || (!weapon && !bot->HasSpell(id)) || bot->HasSpellCooldown(id) ||
        (ai->GetAiObjectContext()->PartyHoldFire && !info->IsPositive()))
        return false;

    OrderedSpell spell(ai, name, target);
    if (!Allowed(ai, spell))
        return false;

    // Let a hybrid cast one friendly spell in caster form without changing its strategies.
    if (info->IsPositive() && info->CheckShapeshift(bot->GetShapeshiftForm()) == SPELL_FAILED_NOT_SHAPESHIFT)
    {
        if (bot->IsFlying() || (bot->IsInCombat() && PlayerbotAI::IsTank(bot)) ||
            bot->GetDistance(target) > bot->GetSpellMaxRangeForTarget(target, info))
            return false;
        if (bot->getClass() == CLASS_PRIEST)
            ai->RemoveAura("shadowform");
        else
            ai->RemoveShapeshift();
    }

    if (!ai->CanCastSpell(id, target, !weapon))
        return false;
    if (!bot->IsStandState())
        bot->SetStandState(UNIT_STAND_STATE_STAND);
    ObjectGuid const previous = bot->GetTarget();
    bool const cast = ai->CastSpell(id, target);
    bot->SetSelection(previous);
    return cast;
}

bool DamagePull(Player* bot, Unit* enemy)
{
    PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
    if (ai->GetAiObjectContext()->PartyHoldFire)
        return false;

    if (bot->IsWithinMeleeRange(enemy))
    {
        OrderedAttack action(ai, enemy);
        if (Allowed(ai, action) && action.Execute(Event()))
            return true;
    }

    if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_RANGED))
    {
        switch (item->GetTemplate()->SubClass)
        {
            case ITEM_SUBCLASS_WEAPON_THROWN:
                if (TryCast(bot, enemy, "throw", 2764))
                    return true;
                break;
            case ITEM_SUBCLASS_WEAPON_BOW:
            case ITEM_SUBCLASS_WEAPON_GUN:
            case ITEM_SUBCLASS_WEAPON_CROSSBOW:
                if (TryCast(bot, enemy, "shoot", 3018))
                    return true;
                break;
        }
    }

    for (char const* name : {"icy touch", "heroic throw", "judgement of light", "earth shock", "lightning bolt",
                             "moonfire", "wrath", "frostbolt", "fireball", "shadow bolt", "smite", "arcane shot"})
        if (TryCast(bot, enemy, name))
            return true;
    return false;
}

bool Pull(Player* sender, Unit* enemy, std::vector<Player*> const& bots)
{
    if (!enemy || !enemy->IsAlive() || enemy->IsInCombat() || !sender->IsAlive() || InBattle(sender))
        return false;

    for (auto role : CombatRules::PullOrder)
    {
        for (Player* bot : bots)
        {
            if (!Available(bot) || RoleOf(bot) != role || !ValidEnemy(bot, enemy))
                continue;

            PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
            if (role == CombatRules::Role::Tank)
            {
                PullStrategy* strategy = PullStrategy::Get(ai);
                PullMyTargetAction pull(ai);
                if ((strategy && strategy->HasTarget()) ||
                    bot->GetDistance(enemy) > sPlayerbotAIConfig.ReactDistance * 3.0f || !Allowed(ai, pull))
                    continue;
                if (strategy && strategy->CanDoPullAction(enemy))
                {
                    if (!pull.Execute(Event("party pull", enemy->GetGUID(), sender)))
                        continue;
                    if (Pet* pet = bot->GetPet())
                        strategy->SetPetReactState(pet->GetReactState());
                }
                else if (!DamagePull(bot, enemy))
                    continue;
            }
            else if (!DamagePull(bot, enemy))
                continue;

            Control& state = State(bot, sender);
            ClearMovement(ai, state);
            state.Pull = enemy->GetGUID();
            return true;
        }
    }
    return false;
}

bool Focus(Player* sender, Unit* enemy, std::vector<Player*> const& bots)
{
    if (!enemy || !enemy->IsAlive())
        return false;

    bool const inCombat = InBattle(sender);
    bool const engaged = InBattle(sender, enemy);
    bool changed = false;
    for (Player* bot : bots)
    {
        if (!Available(bot) || !CombatRules::CanFocus(inCombat, engaged, RoleOf(bot)) || !ValidEnemy(bot, enemy))
            continue;
        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        OrderedAttack attack(ai, enemy);
        if (!Allowed(ai, attack))
            continue;

        Control& state = State(bot, sender);
        Resume(ai, state);
        state.Focus = enemy->GetGUID();
        ai->GetAiObjectContext()->PartyFocus = state.Focus.GetRawValue();
        if (bot->GetVictim() != enemy)
        {
            InterruptDamage(bot);
            attack.Execute(Event());
        }
        changed = true;
    }
    return changed;
}

void Stop(Player* sender, std::vector<Player*> const& bots)
{
    bool const combat = InBattle(sender);
    for (Player* bot : bots)
    {
        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        if (!ai)
            continue;
        Control& state = State(bot, sender);
        CancelPull(ai, state);
        ai->GetAiObjectContext()->PartyFocus = 0;
        state.Focus.Clear();
        if (!combat || !IsDamage(bot))
            continue;

        state.Paused = true;
        ai->GetAiObjectContext()->PartyHoldFire = true;
        InterruptDamage(bot);
        ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(nullptr);
        Recall(ai, state);
    }
}

bool MoveParty(Kind kind, Player* sender, std::vector<Player*> const& bots)
{
    bool moved = false;
    for (size_t i = 0; i < bots.size(); ++i)
    {
        Player* bot = bots[i];
        if (!Available(bot) || !SameParty(sender, bot))
            continue;

        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        OrderedMovement move(ai);
        if (!CanMove(ai, move))
            continue;

        Position where = sender->GetPosition();
        if (kind == Kind::Spread)
        {
            float const angle = static_cast<float>(2.0 * M_PI * i / bots.size());
            sender->MovePositionToFirstCollision(where, SpreadRadius, angle);
        }
        else if (kind == Kind::Follow)
            where = sender->GetNearPosition(FollowDistance, static_cast<float>(M_PI));

        Control& state = State(bot, sender);
        Halt(ai);
        if (kind != Kind::Stay && bot->GetDistance(where) > 1.0f && !move.Go(where))
            continue;

        state.Movement = kind;
        state.Anchor = sender->GetPosition();
        state.LastMove = getMSTime();
        ai->GetAiObjectContext()->PartyManualMovement = true;
        ai->GetAiObjectContext()->PartyHoldPosition = kind == Kind::Stay;
        moved = true;
    }
    return moved;
}

void UpdateMove(PlayerbotAI* ai, Player* sender, Control& state)
{
    if (state.Movement == Kind::None || GetMSTimeDiffToNow(state.LastMove) < FollowInterval)
        return;

    if (ai->GetAiObjectContext()->PartyResurrecting)
        return;

    state.LastMove = getMSTime();
    OrderedMovement move(ai);
    if (!CanMove(ai, move))
    {
        ClearMovement(ai, state);
        return;
    }

    Player* bot = ai->GetBot();
    if (state.Movement == Kind::Follow)
    {
        if (bot->GetDistance(sender) > FollowDistance + 2.0f && !bot->IsNonMeleeSpellCast(false, false, true))
            move.Go(sender->GetNearPosition(FollowDistance, static_cast<float>(M_PI)));
    }
    else if (state.Movement != Kind::Stay && (sender->GetDistance(state.Anchor) > FollowDistance || bot->IsInCombat()))
        ClearMovement(ai, state);
}

bool Heal(Player* sender, std::vector<Player*> const& bots)
{
    if (!sender->IsAlive() || sender->IsFullHealth())
        return false;

    for (bool fallback : {false, true})
        for (Player* bot : bots)
        {
            if (!Available(bot) || !CombatRules::HealCandidate(RoleOf(bot), fallback))
                continue;

            for (char const* spell : {"flash heal", "lesser heal", "heal", "greater heal", "flash of light",
                                      "holy light", "lesser healing wave", "healing wave", "nourish", "regrowth",
                                      "healing touch", "rejuvenation", "renew"})
                if (TryCast(bot, sender, spell))
                    return true;
        }
    return false;
}

Spell* Interruptible(Unit* enemy)
{
    if (!enemy || !enemy->IsInWorld() || !enemy->IsAlive())
        return nullptr;

    for (auto slot : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL})
    {
        Spell* spell = enemy->GetCurrentSpell(slot);
        if (!spell || spell->GetCastTimeRemaining() <= 0 ||
            (spell->getState() != SPELL_STATE_CASTING && spell->getState() != SPELL_STATE_PREPARING))
            continue;
        SpellInfo const* info = spell->GetSpellInfo();
        if (info->PreventionType == SPELL_PREVENTION_TYPE_SILENCE &&
            ((slot == CURRENT_GENERIC_SPELL && (info->InterruptFlags & SPELL_INTERRUPT_FLAG_INTERRUPT)) ||
             (slot == CURRENT_CHANNELED_SPELL && (info->ChannelInterruptFlags & CHANNEL_INTERRUPT_FLAG_INTERRUPT))))
            return spell;
    }
    return nullptr;
}

bool Interrupt(Order const& order, Player* sender, Unit* enemy, std::vector<Player*> const& bots)
{
    Spell* cast = Interruptible(enemy);
    if (!cast ||
        !CombatRules::SameCast(order.CastId, order.CastStart, cast->GetSpellInfo()->Id,
                               enemy->m_Events.CalculateTime(cast->GetCastTimeRemaining())) ||
        !InBattle(sender, enemy))
        return false;

    for (Player* bot : bots)
    {
        if (!Available(bot) || !ValidEnemy(bot, enemy))
            continue;
        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        for (char const* spell : {"kick", "pummel", "shield bash", "mind freeze", "wind shear", "counterspell",
                                  "silencing shot", "silence", "strangulate"})
            if (ai->IsInterruptableSpellCasting(enemy, spell) && TryCast(bot, enemy, spell))
                return true;
    }
    return false;
}

class ResurrectionSpell final : public SpellEntryPredicate
{
public:
    bool Check(SpellInfo const* info) override
    {
        return info->HasEffect(SPELL_EFFECT_RESURRECT) || info->HasEffect(SPELL_EFFECT_RESURRECT_NEW);
    }
};

bool Dead(Player* player)
{
    return player && player->getDeathState() == DeathState::Corpse && !player->isResurrectRequested();
}

bool AlreadyRaising(PlayerbotAI* ai, Player* target)
{
    ResurrectionSpell predicate;
    return PartyMemberToResurrect(ai).IsTargetOfSpellCast(target, predicate);
}

std::string ReviveSpell(Player* bot, bool battle)
{
    if (battle)
        return bot->getClass() == CLASS_DRUID ? "rebirth" : "";

    switch (bot->getClass())
    {
        case CLASS_PALADIN:
            return "redemption";
        case CLASS_PRIEST:
            return "resurrection";
        case CLASS_SHAMAN:
            return "ancestral spirit";
        case CLASS_DRUID:
            return "revive";
        default:
            return "";
    }
}

bool Matches(Player* player, Order const& order, std::string const& who)
{
    if (who == "self")
        return player->GetGUID() == order.Sender;
    if (who == "target")
        return player->GetGUID() == order.Target;
    if (who == "tank")
        return PlayerbotAI::IsTank(player);
    if (who == "healer")
        return PlayerbotAI::IsHeal(player);
    return who.empty();
}

int Priority(Player* player, Player* sender)
{
    return CombatRules::ResurrectionPriority(player == sender, RoleOf(player));
}

bool Resurrect(Order const& order, Player* sender, std::vector<Player*> const& bots)
{
    bool const battle = order.Argument == "battle" || order.Argument.starts_with("battle_");
    if (!sender->GetGroup() || battle != InBattle(sender))
        return false;

    std::string const who = order.Argument == "battle" ? "self" : battle ? order.Argument.substr(7) : order.Argument;
    std::vector<Player*> dead;
    for (GroupReference* ref = sender->GetGroup()->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (SameParty(sender, member) && Dead(member) && Matches(member, order, who))
            dead.push_back(member);
    }
    if (dead.empty())
        return false;

    std::stable_sort(dead.begin(), dead.end(),
                     [sender](Player* a, Player* b) { return Priority(a, sender) < Priority(b, sender); });
    if (!who.empty())
        dead.resize(1);

    Resurrection request{sender->GetGUID(), {}, {}, getMSTime(), 0};
    for (Player* bot : bots)
    {
        if (!Available(bot))
            continue;

        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        std::string const spell = ReviveSpell(bot, battle);
        if (spell.empty() || !ai->GetAiObjectContext()->GetValue<uint32>("spell id", spell)->Get())
            continue;

        if (battle)
        {
            if (AlreadyRaising(ai, dead.front()))
                return false;
            if (TryCast(bot, dead.front(), spell))
                return true;
        }
        else if (!ai->GetAiObjectContext()->PartyResurrecting)
            request.Casters.push_back(bot->GetGUID());
    }

    if (request.Casters.empty())
        return false;

    for (Player* member : dead)
    {
        auto alreadyAssigned = [member](Resurrection const& other)
        { return std::find(other.Targets.begin(), other.Targets.end(), member->GetGUID()) != other.Targets.end(); };
        if (std::none_of(resurrections.begin(), resurrections.end(), alreadyAssigned))
            request.Targets.push_back(member->GetGUID());
    }

    if (request.Targets.empty())
        return false;

    for (ObjectGuid guid : request.Casters)
        if (Player* bot = ObjectAccessor::FindPlayer(guid))
            if (PlayerbotAI* ai = GET_PLAYERBOT_AI(bot))
                ai->GetAiObjectContext()->PartyResurrecting = true;
    resurrections.push_back(std::move(request));
    return true;
}

void FreeCaster(ObjectGuid guid)
{
    if (Player* bot = ObjectAccessor::FindConnectedPlayer(guid))
        if (PlayerbotAI* ai = GET_PLAYERBOT_AI(bot))
            ai->GetAiObjectContext()->PartyResurrecting = false;
}

bool UpdateResurrection(Resurrection& request)
{
    Player* sender = ObjectAccessor::FindPlayer(request.Sender);
    if (!sender || InBattle(sender) || GetMSTimeDiffToNow(request.Started) > ResurrectTimeout)
        return false;

    std::erase_if(request.Casters,
                  [sender](ObjectGuid guid)
                  {
                      Player* bot = ObjectAccessor::FindPlayer(guid);
                      if (bot && bot->IsAlive() && Eligible(sender, bot) && !bot->IsInCombat())
                          return false;
                      FreeCaster(guid);
                      return true;
                  });
    if (request.Casters.empty())
        return false;
    if (GetMSTimeDiffToNow(request.LastTry) < ResurrectInterval)
        return true;
    request.LastTry = getMSTime();

    std::erase_if(request.Targets,
                  [sender](ObjectGuid guid)
                  {
                      Player* target = ObjectAccessor::FindPlayer(guid);
                      return !SameParty(sender, target) || !Dead(target);
                  });
    if (request.Targets.empty())
        return false;

    GuidSet assigned;
    for (ObjectGuid guid : request.Casters)
    {
        Player* bot = ObjectAccessor::FindPlayer(guid);
        if (!Available(bot) || bot->IsNonMeleeSpellCast(false, false, true))
            continue;
        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        std::string const name = ReviveSpell(bot, false);
        uint32 const id = ai->GetAiObjectContext()->GetValue<uint32>("spell id", name)->Get();
        SpellInfo const* info = sSpellMgr->GetSpellInfo(id);
        if (!info)
            continue;

        for (ObjectGuid targetGuid : request.Targets)
        {
            Player* target = ObjectAccessor::FindPlayer(targetGuid);
            if (!Dead(target) || assigned.contains(targetGuid) || AlreadyRaising(ai, target))
                continue;
            float const distance = bot->GetDistance(target);
            if (distance > sPlayerbotAIConfig.SpellDistance * 2.0f || !bot->IsWithinLOSInMap(target))
                continue;

            if (distance > bot->GetSpellMaxRangeForTarget(target, info))
            {
                OrderedMovement move(ai);
                if (ai->GetAiObjectContext()->PartyHoldPosition || !CanMove(ai, move))
                    continue;
                if (!bot->isMoving() && !move.Go(target->GetPosition()))
                    continue;
                assigned.insert(targetGuid);
                break;
            }

            if (bot->isMoving() && ai->CanMove())
                Halt(ai);
            if (TryCast(bot, target, name))
            {
                assigned.insert(targetGuid);
                break;
            }
        }
    }
    return true;
}
}  // namespace

void SnapshotCast(Order& order, Player* sender)
{
    if (!sender || !order.Target)
        return;
    Unit* enemy = ObjectAccessor::GetUnit(*sender, order.Target);
    if (Spell* cast = Interruptible(enemy))
    {
        order.CastId = cast->GetSpellInfo()->Id;
        // A new cast of the same spell has a different deadline on the caster's event clock.
        order.CastStart = enemy->m_Events.CalculateTime(cast->GetCastTimeRemaining());
    }
}

bool ExecuteCombat(Order const& order, Player* sender, std::vector<Player*> const& bots)
{
    Unit* enemy = order.Target ? ObjectAccessor::GetUnit(*sender, order.Target) : nullptr;
    switch (order.Action)
    {
        case Kind::Pull:
            if (!Pull(sender, enemy, bots))
                Notify(sender, "Не могу начать бой с этой целью.");
            break;
        case Kind::Focus:
            if (!Focus(sender, enemy, bots))
                Notify(sender, "Выберите противника, с которым уже сражается группа.");
            break;
        case Kind::Stop:
            Stop(sender, bots);
            break;
        case Kind::Follow:
        case Kind::Come:
        case Kind::Spread:
        case Kind::Stay:
            if (!MoveParty(order.Action, sender, bots))
                Notify(sender, "Сейчас нельзя изменить позицию.");
            break;
        case Kind::Heal:
            if (!Heal(sender, bots))
                Notify(sender, "Сейчас некому вас подлечить или здоровье уже полное.");
            break;
        case Kind::Interrupt:
            if (!Interrupt(order, sender, enemy, bots))
                Notify(sender, "Не удалось прервать это заклинание.");
            break;
        case Kind::Resurrect:
            if (!Resurrect(order, sender, bots))
                Notify(sender, "Нет доступной цели или возможности для воскрешения.");
            break;
        case Kind::Buff:
        {
            bool started = false;
            if (!InBattle(sender))
                for (Player* bot : bots)
                    if (Available(bot) && ForceRebuffAction(GET_PLAYERBOT_AI(bot)).Execute(Event()))
                        started = true;
            if (!started)
                Notify(sender, "Сейчас нельзя обновить усиления.");
            break;
        }
        default:
            return false;
    }
    return true;
}

void UpdateCombat()
{
    std::erase_if(resurrections,
                  [](Resurrection& request)
                  {
                      if (UpdateResurrection(request))
                          return false;
                      for (ObjectGuid guid : request.Casters)
                          FreeCaster(guid);
                      return true;
                  });

    for (auto it = controls.begin(); it != controls.end();)
    {
        Control& state = it->second;
        Player* sender = ObjectAccessor::FindPlayer(state.Sender);
        Player* bot = ObjectAccessor::FindConnectedPlayer(it->first);
        PlayerbotAI* ai = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
        if (!sender || !ai || !bot->IsInWorld() || !bot->IsAlive() || !Eligible(sender, bot) || !SameParty(sender, bot))
        {
            if (ai && bot->IsInWorld())
                Reset(ai, state);
            else if (ai)
            {
                ClearMovement(ai, state);
                ai->GetAiObjectContext()->PartyHoldFire = false;
                ai->GetAiObjectContext()->PartyFocus = 0;
            }
            it = controls.erase(it);
            continue;
        }

        if (state.Pull)
        {
            Unit* enemy = ai->GetUnit(state.Pull);
            PullStrategy* pull = PullStrategy::Get(ai);
            if (!enemy || !enemy->IsAlive())
                CancelPull(ai, state);
            else if (enemy->IsInCombat() ||
                     ((!pull || !pull->HasTarget()) && !bot->IsNonMeleeSpellCast(false) && bot->GetVictim() != enemy))
                state.Pull.Clear();
        }
        if (state.Paused)
        {
            if (!IsDamage(bot) || !InBattle(sender))
                Resume(ai, state);
            else
            {
                InterruptDamage(bot);
                Recall(ai, state);
            }
        }
        if (state.Focus)
        {
            Unit* enemy = ai->GetUnit(state.Focus);
            OrderedAttack attack(ai, enemy);
            if (!IsDamage(bot) || !ValidEnemy(bot, enemy) || !InBattle(sender, enemy) || !Allowed(ai, attack))
            {
                state.Focus.Clear();
                ai->GetAiObjectContext()->PartyFocus = 0;
            }
        }
        UpdateMove(ai, sender, state);

        if (!state.Paused && !state.Pull && !state.Focus && state.Movement == Kind::None)
            it = controls.erase(it);
        else
            ++it;
    }
}
}  // namespace PartyOrders
