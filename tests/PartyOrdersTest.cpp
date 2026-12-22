/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifdef PARTY_ORDERS_STANDALONE
#include <chrono>
#include <iostream>
#else
#include <gtest/gtest.h>
#endif

#include <algorithm>
#include <array>
#include <stdexcept>

#include "../src/Bot/Cmd/PartyLanguage.h"
#include "../src/Bot/Cmd/PartyPolicy.h"
#include "PartyCombatTests.h"

namespace
{
using namespace PartyOrders;

void Check(bool valid, std::string const& description)
{
    if (!valid)
        throw std::runtime_error(description);
}

void TestLanguage()
{
    struct Example
    {
        Kind Action;
        char const* Text;
    };
    constexpr Example direct[] = {{Kind::Pull, "ПУЛ!"},
                                  {Kind::Focus, "Цель."},
                                  {Kind::Heal, "Лечи"},
                                  {Kind::Follow, "За мной"},
                                  {Kind::Stay, "Стойте"},
                                  {Kind::Come, "Ко мне!"},
                                  {Kind::Stop, "отбой"},
                                  {Kind::Spread, "разойдитесь"},
                                  {Kind::Buff, "бафните"},
                                  {Kind::Resurrect, "ресните"},
                                  {Kind::Interrupt, "сбей каст"},
                                  {Kind::Gather, "собери"},
                                  {Kind::Open, "открой"},
                                  {Kind::Loot, "залутай"},
                                  {Kind::Train, "обучись"},
                                  {Kind::Repair, "починись"},
                                  {Kind::Reagents, "закупи реагенты"},
                                  {Kind::Give, "отдай траву"}};
    constexpr Example freeForm[] = {{Kind::Pull, "Танк, давай тащи этого моба!"},
                                    {Kind::Pull, "Танк, давай тяни"},
                                    {Kind::Focus, "Дд, переключитесь на мою цель"},
                                    {Kind::Heal, "Подлечите меня кто-нибудь"},
                                    {Kind::Heal, "Подхиль меня, пожалуйста"},
                                    {Kind::Follow, "Ребята, идите за мной"},
                                    {Kind::Stay, "Все оставайтесь на месте"},
                                    {Kind::Come, "Подойдите все ко мне"},
                                    {Kind::Stop, "ДД, прекратите бить"},
                                    {Kind::Spread, "Все разойдитесь пошире"},
                                    {Kind::Buff, "Обновите бафы на группе"},
                                    {Kind::Resurrect, "Поднимите всех погибших"},
                                    {Kind::Interrupt, "Быстро сбейте ему каст"},
                                    {Kind::Gather, "Соберите все ресурсы вокруг"},
                                    {Kind::Open, "Дёрни рычаг"},
                                    {Kind::Loot, "Забери добычу с этого трупа"},
                                    {Kind::Train, "Выучи новые умения у тренера"},
                                    {Kind::Repair, "Почините своё снаряжение"},
                                    {Kind::Reagents, "Докупи нужные реагенты"},
                                    {Kind::Give, "Передай мне всю ткань"}};
    for (auto const& test : direct)
    {
        auto result = Interpret(test.Text);
        Check(result.Action == test.Action && !result.UsedModel, test.Text);
    }
    for (auto const& test : freeForm)
        Check(Interpret(test.Text).Action == test.Action, test.Text);

    for (auto text : {"",
                      "Пул?",
                      "Пока не пулите",
                      "как вам этот пул?",
                      "pull пока не надо",
                      "не лечи",
                      "у кого есть реагенты",
                      "танк был молодец",
                      "если сможешь запуль мою цель",
                      "пул потом",
                      "вы вчера собрали всю руду",
                      "починись и купи реагенты",
                      "Я сказал открой дверь",
                      "пул и лечи",
                      "хороший был бой",
                      "какая у нас цель",
                      "передай мне 0 руды",
                      "отдай",
                      "покажи команду пул",
                      "Ресни меня?",
                      "никогда не открывай дверь",
                      "передай мне все",
                      "как поменять цель",
                      "у меня нет реагентов",
                      ".server shutdown 5",
                      "login",
                      "follow"})
        Check(Interpret(text).Action == Kind::None, text);

    Check(Interpret("pull пока не надо").BlockLegacy, "legacy fallback");
    Check(!Interpret("pull").BlockLegacy, "ordinary native command");
    Check(Interpret("открой").Argument == "chest", "chest");
    Check(Interpret("открой дверь").Argument == "door", "door");
    Check(Interpret("нажми кнопку").Argument == "button", "button");
    Check(Interpret("дёрни рычаг").Argument == "lever", "lever");
    Check(Interpret("боевой рес танка").Argument == "battle_tank", "battle tank");
    Check(Interpret("брез меня").Argument == "battle_self", "battle self");
    Check(Interpret("ресни танка").Argument == "tank", "ordinary tank");
    Check(Interpret("собери траву").Argument == "herb", "herb");
    Check(Interpret("дай всю руду").Argument == "ore", "ore");
    Check(Interpret("дай руду").Count == 0, "all");
    auto give = Interpret("передай мне 10 |cffffffff|Hitem:2770:0:0:0|h[Медная руда]|h|r");
    Check(give.Argument == "item:2770" && give.Count == 10, "linked item");
}

void TestRecipients()
{
    struct Member
    {
        int guid;
        int group;
    };
    std::vector<Member> members{{1, 1}, {2, 1}, {3, 1}, {4, 1}, {5, 1}, {6, 2}, {7, 2}};
    auto select = [&](int whisper)
    { return Recipients(members, whisper, 1, [](int id) { return id; }, [](int id) { return id > 1 && id <= 5; }); };
    Check(select(0) == std::vector<int>({2, 3, 4, 5}), "party");
    Check(select(3) == std::vector<int>({3}) && select(6).empty(), "whisper");
    members[1].group = 2;
    Check(select(0) == std::vector<int>({3, 4, 5}), "subgroup change");
    int calls = 0;
    for (auto const& request : {"танк давай тяни", "лечи", "лечи"})
        if (!select(0).empty() && Interpret(request).UsedModel)
            ++calls;
    Check(calls == 1, "one inference");
}
}  // namespace
#ifdef PARTY_ORDERS_STANDALONE
int main()
{
    TestLanguage();
    TestRecipients();
    TestPartyCombat();
    auto start = std::chrono::steady_clock::now();
    int success = 0;
    for (int i = 0; i < 10000; ++i)
        if (Interpret("танк, давай тащи этого моба").Action == Kind::Pull)
            ++success;
    auto elapsed = std::chrono::steady_clock::now() - start;
    std::cout << success << " requests in " << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()
              << " ms\n";
    return success == 10000 ? 0 : 1;
}
#else
TEST(PartyOrdersTest, UnderstandsRussian) { TestLanguage(); }
TEST(PartyOrdersTest, RestrictsRecipients) { TestRecipients(); }
TEST(PartyOrdersTest, CombatPriorities) { TestPartyCombat(); }
#endif
