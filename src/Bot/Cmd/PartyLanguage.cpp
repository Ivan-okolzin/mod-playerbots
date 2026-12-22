/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PartyLanguage.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <iterator>
#include <vector>

namespace PartyOrders
{
std::string Normalize(std::string_view text)
{
    std::string result;
    result.reserve(text.size());
    bool space = false;
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        unsigned char c = text[i];
        if ((c == 0xd0 || c == 0xd1) && i + 1 < text.size())
        {
            unsigned char tail = text[++i];
            if (space)
                result += ' ';
            space = false;
            if ((c == 0xd0 && tail == 0x81) || (c == 0xd1 && tail == 0x91))
                result += "е";
            else if (c == 0xd0 && tail >= 0x90 && tail <= 0xaf)
            {
                result += static_cast<char>(tail < 0xa0 ? 0xd0 : 0xd1);
                result += static_cast<char>(tail < 0xa0 ? tail + 32 : tail - 32);
            }
            else
                result.append(text.substr(i - 1, 2));
        }
        else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
        {
            if (space)
                result += ' ';
            space = false;
            result += static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
        }
        else
            space = !result.empty();
    }
    return result;
}

namespace
{
using Words = std::vector<std::string_view>;

bool Has(Words const& words, std::initializer_list<std::string_view> variants)
{
    for (auto v : variants)
        if (std::find(words.begin(), words.end(), v) != words.end())
            return true;
    return false;
}

Words Split(std::string_view text)
{
    Words words;
    while (!text.empty())
    {
        auto end = text.find(' ');
        words.push_back(text.substr(0, end));
        if (end == text.npos)
            break;
        text.remove_prefix(end + 1);
    }
    return words;
}

struct Label
{
    Kind Action;
    std::string_view Phrase;
};

constexpr Label Shortcuts[] = {{Kind::Pull, "пул"},
                               {Kind::Pull, "пульни"},
                               {Kind::Pull, "пульте"},
                               {Kind::Pull, "запуль"},
                               {Kind::Pull, "запульте"},
                               {Kind::Pull, "пулл"},
                               {Kind::Pull, "пул цель"},
                               {Kind::Pull, "пуль"},
                               {Kind::Focus, "цель"},
                               {Kind::Focus, "моя цель"},
                               {Kind::Focus, "по моей цели"},
                               {Kind::Focus, "ассист"},
                               {Kind::Focus, "бейте мою цель"},
                               {Kind::Focus, "фокус"},
                               {Kind::Heal, "лечи"},
                               {Kind::Heal, "хил"},
                               {Kind::Heal, "хилите"},
                               {Kind::Heal, "лечение"},
                               {Kind::Heal, "лечите"},
                               {Kind::Heal, "хильни"},
                               {Kind::Heal, "подлечи"},
                               {Kind::Heal, "лечи меня"},
                               {Kind::Follow, "за мной"},
                               {Kind::Follow, "следуйте за мной"},
                               {Kind::Follow, "следуй за мной"},
                               {Kind::Stay, "стойте"},
                               {Kind::Stay, "стой"},
                               {Kind::Stay, "на месте"},
                               {Kind::Stay, "стоять"},
                               {Kind::Come, "ко мне"},
                               {Kind::Come, "все ко мне"},
                               {Kind::Come, "сюда"},
                               {Kind::Stop, "отбой"},
                               {Kind::Stop, "стоп дд"},
                               {Kind::Stop, "стоп дпс"},
                               {Kind::Stop, "стоп урон"},
                               {Kind::Stop, "прекратить огонь"},
                               {Kind::Stop, "не бейте"},
                               {Kind::Stop, "не атакуйте"},
                               {Kind::Spread, "разойдитесь"},
                               {Kind::Spread, "разбежались"},
                               {Kind::Spread, "рассредоточьтесь"},
                               {Kind::Buff, "бафните"},
                               {Kind::Buff, "бафни"},
                               {Kind::Buff, "баф"},
                               {Kind::Buff, "бафы"},
                               {Kind::Resurrect, "ресните"},
                               {Kind::Resurrect, "ресни"},
                               {Kind::Resurrect, "рес"},
                               {Kind::Resurrect, "воскреси"},
                               {Kind::Resurrect, "воскресите"},
                               {Kind::Resurrect, "ресните всех"},
                               {Kind::Interrupt, "сбей каст"},
                               {Kind::Interrupt, "сбейте каст"},
                               {Kind::Interrupt, "кик каст"},
                               {Kind::Gather, "собери"},
                               {Kind::Gather, "соберите"},
                               {Kind::Gather, "собери все"},
                               {Kind::Open, "открой"},
                               {Kind::Open, "откройте"},
                               {Kind::Open, "открой сундук"},
                               {Kind::Loot, "залутай"},
                               {Kind::Loot, "залутайте"},
                               {Kind::Loot, "лутай"},
                               {Kind::Loot, "лут"},
                               {Kind::Train, "обучись"},
                               {Kind::Train, "обучитесь"},
                               {Kind::Train, "учись"},
                               {Kind::Repair, "починись"},
                               {Kind::Repair, "починитесь"},
                               {Kind::Repair, "ремонт"},
                               {Kind::Reagents, "закупи реагенты"},
                               {Kind::Reagents, "закупите реагенты"},
                               {Kind::Reagents, "купи реагенты"}};

// Nearest examples on binary character n-grams. Unknown or competing intents abstain.
constexpr Label Samples[] = {{Kind::None, "как вам этот пул"},
                             {Kind::None, "какая у нас цель"},
                             {Kind::None, "после пула хил умер"},
                             {Kind::None, "танк был молодец"},
                             {Kind::None, "я сам сейчас подлечу"},
                             {Kind::None, "я собираю руду"},
                             {Kind::None, "у кого есть реагенты"},
                             {Kind::None, "у меня нет реагентов"},
                             {Kind::None, "там есть сундук"},
                             {Kind::None, "кто будет лечить"},
                             {Kind::None, "уже можно пулить"},
                             {Kind::None, "у меня поломалось все"},
                             {Kind::Come, "бежим ко мне"},
                             {Kind::Loot, "залутай труп"},
                             {Kind::Repair, "починись у кузнеца"},
                             {Kind::Interrupt, "кикни каст"},
                             {Kind::Heal, "быстро подлечите"},
                             {Kind::Stop, "хватит бить"},
                             {Kind::Pull, "танк давай тяни"},
                             {Kind::Pull, "давай тащи этого моба"},
                             {Kind::Pull, "пульни этого моба"},
                             {Kind::Pull, "запуль мою цель"},
                             {Kind::Pull, "начинай бой"},
                             {Kind::Pull, "затащи этого сюда"},
                             {Kind::Pull, "танк притяни его сюда"},
                             {Kind::Pull, "пуллите этого противника"},
                             {Kind::Focus, "дд все в мою цель"},
                             {Kind::Focus, "переключитесь на мою цель"},
                             {Kind::Focus, "бейте того кого я бью"},
                             {Kind::Focus, "бей мою цель"},
                             {Kind::Focus, "атакуйте мою цель"},
                             {Kind::Heal, "подлечите меня кто нибудь"},
                             {Kind::Heal, "подхиль меня"},
                             {Kind::Heal, "полечи меня"},
                             {Kind::Heal, "срочно хил мне"},
                             {Kind::Heal, "мне нужен хил"},
                             {Kind::Heal, "хильте меня"},
                             {Kind::Heal, "хил вылечи меня"},
                             {Kind::Heal, "восстанови мне здоровье"},
                             {Kind::Follow, "все за мной"},
                             {Kind::Follow, "идите за мной"},
                             {Kind::Follow, "следом за мной"},
                             {Kind::Follow, "двигайтесь за мной"},
                             {Kind::Stay, "оставайтесь на месте"},
                             {Kind::Stay, "ждите здесь"},
                             {Kind::Stay, "стойте на месте"},
                             {Kind::Stay, "остановитесь тут"},
                             {Kind::Come, "подойдите ко мне"},
                             {Kind::Come, "соберитесь возле меня"},
                             {Kind::Come, "все сюда"},
                             {Kind::Come, "идите ко мне"},
                             {Kind::Stop, "прекратите бить"},
                             {Kind::Stop, "остановите урон"},
                             {Kind::Stop, "остановите атаку"},
                             {Kind::Stop, "перестаньте атаковать"},
                             {Kind::Stop, "прекратите наносить урон"},
                             {Kind::Spread, "разбегитесь по сторонам"},
                             {Kind::Spread, "разойдитесь пошире"},
                             {Kind::Spread, "всем рассредоточиться"},
                             {Kind::Buff, "обновите бафы"},
                             {Kind::Buff, "бафните меня"},
                             {Kind::Buff, "обнови усиления на группе"},
                             {Kind::Resurrect, "поднимите всех погибших"},
                             {Kind::Resurrect, "ресни танка"},
                             {Kind::Resurrect, "воскресите меня"},
                             {Kind::Resurrect, "ресните хила"},
                             {Kind::Interrupt, "сбейте ему каст"},
                             {Kind::Interrupt, "прервите заклинание"},
                             {Kind::Interrupt, "сбей ему заклинание"},
                             {Kind::Interrupt, "прерви каст цели"},
                             {Kind::Gather, "соберите все вокруг"},
                             {Kind::Gather, "собери всю руду рядом"},
                             {Kind::Gather, "соберите траву"},
                             {Kind::Gather, "добудь руду поблизости"},
                             {Kind::Open, "откройте этот сундук"},
                             {Kind::Open, "открой дверь"},
                             {Kind::Open, "дерни рычаг"},
                             {Kind::Open, "нажми на кнопку"},
                             {Kind::Loot, "забери добычу с трупа"},
                             {Kind::Loot, "залутай этого моба"},
                             {Kind::Train, "выучи новые умения"},
                             {Kind::Train, "обучитесь у тренера"},
                             {Kind::Train, "изучи заклинания"},
                             {Kind::Repair, "почините снаряжение"},
                             {Kind::Repair, "отремонтируй броню"},
                             {Kind::Repair, "почини вещи"},
                             {Kind::Reagents, "закупите себе реагентов"},
                             {Kind::Reagents, "пополни запас реагентов"},
                             {Kind::Reagents, "докупи нужные реагенты"},
                             {Kind::Give, "передай мне ткань"},
                             {Kind::Give, "дай мне всю руду"},
                             {Kind::Give, "отдай мне траву"}};

using Features = std::vector<std::uint32_t>;

Features Encode(std::string_view text)
{
    Features result;
    for (auto word : Split(text))
    {
        // Normalized tokens contain only ASCII or two-byte Cyrillic. Include word boundaries.
        std::uint32_t window = 1;
        for (std::size_t i = 0; i <= word.size(); ++i)
        {
            unsigned char code = 2;
            if (i < word.size())
            {
                code = word[i];
                if (code >= 0xd0 && i + 1 < word.size())
                {
                    auto tail = static_cast<unsigned char>(word[++i]);
                    code = static_cast<unsigned char>(128 + (code - 0xd0) * 64 + (tail & 63));
                }
            }
            window = ((window << 8) | code) & 0x00ffffff;
            if (window > 0xffff)
                result.push_back(window);
        }
    }
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

Kind Classify(std::string const& text)
{
    static auto const examples = []
    {
        std::array<Features, std::size(Samples)> features;
        for (std::size_t i = 0; i < features.size(); ++i)
            features[i] = Encode(Samples[i].Phrase);
        return features;
    }();

    auto query = Encode(text);
    if (query.empty())
        return Kind::None;
    std::array<float, static_cast<std::size_t>(Kind::Give) + 1> scores{};
    for (std::size_t i = 0; i < examples.size(); ++i)
    {
        auto const& example = examples[i];
        auto left = query.begin();
        auto right = example.begin();
        std::size_t matches = 0;
        while (left != query.end() && right != example.end())
        {
            if (*left < *right)
                ++left;
            else if (*right < *left)
                ++right;
            else
            {
                ++matches;
                ++left;
                ++right;
            }
        }
        auto& score = scores[static_cast<std::size_t>(Samples[i].Action)];
        score =
            std::max(score, static_cast<float>(matches) / std::sqrt(static_cast<float>(query.size() * example.size())));
    }
    auto best = std::max_element(scores.begin(), scores.end());
    constexpr float MinimumScore = 0.53f;
    constexpr float MinimumMargin = 0.10f;
    if (*best < MinimumScore)
        return Kind::None;
    for (auto it = scores.begin(); it != scores.end(); ++it)
        if (it != best && *best - *it < MinimumMargin)
            return Kind::None;
    return static_cast<Kind>(std::distance(scores.begin(), best));
}

bool Blocked(Words const& words, std::string_view original)
{
    if (original.find('?') != original.npos && !Has(words, {"можешь", "можете", "прошу", "мог", "могли"}))
        return true;
    if (Has(words, {"подожди", "подождите", "подождем", "погоди", "повремени", "повремените", "постой", "постойте",
                    "завтра", "через", "отложи", "отложите", "позднее", "спасибо", "слышал", "слышала", "обсудим"}))
        return true;
    return Has(words,
               {"не",     "нет",  "нельзя",  "никаких", "ни",      "погоди", "погодите", "отмени", "потом", "отмена",
                "позже",  "рано", "зачем",   "почему",  "как",     "когда",  "если",     "вдруг",  "перед", "после",
                "сказал", "пишу", "написал", "команду", "команда", "слово",  "фраза",    "пример", "был",   "была",
                "будет",  "уже",  "пока",    "никогда", "ли",      "сам",    "сама"});
}

std::string Resource(Words const& words)
{
    if (Has(words, {"руду", "руда", "руды", "руде", "жилы", "жилу"}))
        return "ore";
    if (Has(words, {"трава", "траву", "травы", "травки", "травку", "растения", "цветы"}))
        return "herb";
    if (Has(words, {"ткань", "ткани", "тканей"}))
        return "cloth";
    return {};
}

// Only the words outside a link may specify a quantity. Item fields and display names can contain numbers.
bool ExtractItem(std::string_view text, std::string& clean, std::string& item)
{
    auto const link = text.find("|Hitem:");
    if (link == text.npos || text.find("|Hitem:", link + 1) != text.npos)
        return false;

    auto const id = text.substr(link + 7);
    auto const digits = id.find_first_not_of("0123456789");
    if (!digits || digits > 9 || id.front() == '0' || (id[digits] != ':' && id[digits] != '|'))
        return false;

    auto const label = text.find("|h[", link);
    if (label == text.npos)
        return false;
    auto end = text.find("]|h", label + 3);
    if (end == text.npos)
        return false;
    end += 3;
    if (text.substr(end, 2) == "|r")
        end += 2;
    auto const start = link >= 10 && text.substr(link - 10, 2) == "|c" ? link - 10 : link;
    auto const prefix = text.substr(0, start);
    auto const suffix = text.substr(end);
    if (prefix.find('|') != prefix.npos || suffix.find('|') != suffix.npos)
        return false;
    clean = Normalize(std::string(prefix) + " itemlink " + std::string(suffix));
    item = "item:" + std::string(id.substr(0, digits));
    return true;
}

bool ReadItem(Interpretation& result, Words const& words, std::string const& item)
{
    std::string name;
    bool started = false;
    for (auto word : words)
    {
        if (word == "дай" || word == "отдай" || word == "передай" || word == "отдайте" || word == "дайте" ||
            word == "передайте" || word == "скинь" || word == "отдавай")
        {
            started = true;
            continue;
        }
        if (!started || word == "мне" || word == "весь" || word == "все" || word == "всю" || word == "вся" ||
            word == "пожалуйста" || word == "свою" || word == "свои")
            continue;
        if (word.front() >= '0' && word.front() <= '9')
        {
            if (result.Count)
                return false;
            auto [end, error] = std::from_chars(word.data(), word.data() + word.size(), result.Count);
            if (error != std::errc{} || end != word.data() + word.size() || !result.Count)
                return false;
            continue;
        }
        if (!name.empty())
            name += ' ';
        name += word;
    }
    if (!started)
        return false;
    if (!item.empty())
    {
        if (name != "itemlink")
            return false;
        result.Argument = item;
        return true;
    }
    if (name == "медной руды" || name == "медную руду" || name == "медная руда")
        name = "item:2770";
    auto category = Resource(words);
    if (name.starts_with("item:"))
        category.clear();
    result.Argument = !category.empty() && name.find(' ') == name.npos ? category : name;
    return !result.Argument.empty();
}

bool GiveRequest(Words const& words)
{
    return Has(words, {"дай", "отдай", "передай", "дайте", "отдайте", "передайте", "скинь", "отдавай"});
}

bool PullRequest(Words const& words)
{
    // Unknown addressees, delayed requests and secondary orders must not start a fight.
    constexpr std::string_view allowed[] = {
        "танк",       "ребята", "прошу",  "быстро",  "сейчас",     "давай",    "давайте",  "пожалуйста", "можешь",
        "можете",     "пул",    "пулл",   "пульни",  "пуль",       "пульте",   "пуллите",  "запуль",     "запульте",
        "тяни",       "тащи",   "тяните", "начинай", "притяни",    "затащи",   "запульни", "бой",        "этого",
        "вот",        "того",   "его",    "мою",     "цель",       "сюда",     "ко",       "мне",        "выделенного",
        "выбранного", "моба",   "босса",  "врага",   "противника", "которого", "выделил"};
    for (auto word : words)
        if (std::find(std::begin(allowed), std::end(allowed), word) == std::end(allowed))
            return false;
    return true;
}

bool UnsafeNativePull(std::string_view text)
{
    constexpr std::string_view separator = "\\\\";
    while (!text.empty())
    {
        auto const end = text.find(separator);
        auto const segment = text.substr(0, end);
        auto const clean = Normalize(segment);
        if ((clean == "pull" || clean.starts_with("pull ")) &&
            ((clean != "pull" && clean != "pull back" && clean != "pull rti") ||
             segment.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ \t") != segment.npos))
            return true;
        if (end == text.npos)
            break;
        text.remove_prefix(end + separator.size());
    }
    return false;
}

bool ResurrectionRequest(Words const& words, bool battle)
{
    // A reference to a cooldown or a story about a previous resurrection is not an order.
    for (auto word : words)
    {
        constexpr std::string_view allowed[] = {
            "друид",       "друиды",   "хил",        "хилы",      "ребята",    "прошу",   "пожалуйста",  "можешь",
            "можете",      "быстро",   "давай",      "давайте",   "срочно",    "сейчас",  "дай",         "дайте",
            "сделай",      "сделайте", "используй",  "брез",      "брес",      "батлрес", "батлрез",     "боевой",
            "боевым",      "боевого",  "рес",        "рез",       "ресом",     "резом",   "воскрешение", "ресни",
            "ресните",     "воскреси", "воскресите", "воскрешай", "поднимите", "подними", "резни",       "ресай",
            "меня",        "мне",      "танка",      "танку",     "хила",      "лекаря",  "хилера",      "цель",
            "выделенного", "всех",     "погибших",   "мертвых"};
        if (std::find(std::begin(allowed), std::end(allowed), word) == std::end(allowed))
            return false;
    }

    bool const group = Has(words, {"всех", "погибших", "мертвых"});
    int const targets = int(Has(words, {"меня", "мне"})) + int(Has(words, {"танка", "танку"})) +
                        int(Has(words, {"хила", "лекаря", "хилера"})) + int(Has(words, {"цель", "выделенного"}));
    return targets + int(group) <= 1 && !(battle && group);
}
}  // namespace

Interpretation Interpret(std::string const& text)
{
    Interpretation out;
    if (text.empty() || text.size() > 255 || text.front() == '.' || text.front() == '!' || text.front() == '/' ||
        text.front() == '#' || text.front() == '|')
        return out;

    std::string clean = Normalize(text);
    std::string item;
    if (text.find("|Hitem:") != text.npos && GiveRequest(Split(clean)))
    {
        // Never send rejected requests with links into the legacy automatic trade handler.
        out.BlockLegacy = true;
        if (!ExtractItem(text, clean, item))
            return out;
    }
    for (std::string_view word : {"пожалуйста", "срочно", "немедленно", "плиз"})
    {
        if (clean.starts_with(std::string(word) + " "))
            clean.erase(0, word.size() + 1);
        if (clean.ends_with(" " + std::string(word)))
            clean.resize(clean.size() - word.size() - 1);
    }
    Words words = Split(clean);
    if (words.empty())
        return out;
    if (words.front() == "pull" || text.find("\\\\") != text.npos)
    {
        // The native handler progressively strips trailing words until it finds a registered trigger.
        out.BlockLegacy = out.BlockLegacy || UnsafeNativePull(text);
        return out;
    }

    if (text.find_first_of(";\"\n") != text.npos || text.find("«") != text.npos || text.find("»") != text.npos ||
        Has(words, {"и", "или", "либо", "затем", "вместо", "говорит", "сказала", "просил", "цитата", "думал", "он",
                    "она", "они", "вот", "хочет", "писал", "вчера", "обсуждаем", "нужно ли"}))
        return out;

    if (words.size() > 1 && (words.front() == "танк" || words.front() == "дд" || words.front() == "хил"))
    {
        std::string_view command(clean);
        command.remove_prefix(words.front().size() + 1);
        if (text.find('?') == text.npos)
            for (auto const& entry : Shortcuts)
                if (entry.Phrase == command && (entry.Action == Kind::Heal || entry.Action == Kind::Pull ||
                                                entry.Action == Kind::Focus || entry.Action == Kind::Stop))
                {
                    if (entry.Action != Kind::Pull || words.front() == "танк")
                        out.Action = entry.Action;
                    return out;
                }
    }

    if (text.find('?') == text.npos)
        for (auto const& entry : Shortcuts)
            if (clean == entry.Phrase)
            {
                out.Action = entry.Action;
                if (out.Action == Kind::Open)
                    out.Argument = "chest";
                return out;
            }

    if (Blocked(words, text) || (words.size() > 14 && text.find("|Hitem:") == text.npos))
        return out;

    auto has = [&](std::initializer_list<std::string_view> forms) { return Has(words, forms); };
    bool const give = GiveRequest(words);
    bool const battle = has({"брез", "брес", "батлрес", "батлрез"}) ||
                        (has({"боевой", "боевым", "боевого"}) && has({"рес", "рез", "ресом", "резом", "воскрешение"}));
    bool const rez = battle || has({"рес", "ресни", "ресните", "воскреси", "воскресите", "воскрешай", "поднимите",
                                    "подними", "резни", "ресай"});
    bool const pull = has({"пул", "пулл", "пульни", "пуль", "пульте", "пуллите", "запуль", "запульте", "тяни", "тащи",
                           "тяните", "начинай", "притяни", "затащи", "запульни"});
    bool const open = has({"открой", "откройте", "дерни", "дерните", "нажми", "нажмите", "используй"});
    bool const gather = has({"собери", "соберите", "добудь", "добудьте", "накопай", "собирай"});
    bool const buy = has({"закупи", "купите", "купи", "докупи", "пополни", "закупите", "закупись"});
    if (int(give) + int(rez) + int(pull) + int(open) + int(gather) + int(buy) > 1)
        return out;
    if ((pull || open || gather || buy || give || rez) &&
        has({"стоп", "отбой", "стой", "стойте", "стоять", "ждите", "жди", "прекратите", "остановитесь", "хватит"}))
        return out;
    if (give)
    {
        if (text.find(" -") == text.npos && ReadItem(out, words, item))
            out.Action = Kind::Give;
        return out;
    }
    if (text.find('|') != text.npos)
        return out;
    if (rez)
    {
        if (!ResurrectionRequest(words, battle))
            return out;
        out.Action = Kind::Resurrect;
        if (battle)
            out.Argument = "battle";
        std::string target;
        if (has({"меня", "мне"}))
            target = "self";
        else if (has({"танка", "танку"}))
            target = "tank";
        else if (has({"хила", "лекаря", "хилера"}))
            target = "healer";
        else if (has({"цель", "выделенного"}))
            target = "target";
        else if (has({"поднимите", "подними"}) && !has({"всех", "погибших", "мертвых"}))
            return {};
        if (!target.empty())
            out.Argument += (battle ? "_" : "") + target;
        return out;
    }
    if (gather)
    {
        out.Argument = Resource(words);
        if (out.Argument == "cloth" ||
            (out.Argument.empty() && !has({"все", "ресурсы", "рядом", "вокруг", "здесь", "поблизости"})))
            return {};
        out.Action = Kind::Gather;
        return out;
    }
    if (open)
    {
        if (has({"дверь", "двери", "ворота"}))
            out.Argument = "door";
        else if (has({"рычаг"}))
            out.Argument = "lever";
        else if (has({"кнопку"}))
            out.Argument = "button";
        else if (has({"сундук", "сундуки", "сундучок"}))
            out.Argument = "chest";
        else
            return {};
        out.Action = Kind::Open;
        return out;
    }

    if (clean.size() < 5 || std::none_of(clean.begin(), clean.end(), [](unsigned char ch) { return ch >= 128; }))
        return out;
    out.UsedModel = true;
    Kind prediction = Classify(clean);
    switch (prediction)
    {
        case Kind::Pull:
            if (!pull || !PullRequest(words) || (has({"начинай"}) && !has({"бой"})))
                return out;
            break;
        case Kind::Focus:
            if (!has({"бей", "бейте", "переключитесь", "атакуйте", "цель", "фокус"}))
                return out;
            break;
        case Kind::Train:
            if (!has({"обучись", "учись", "обучитесь", "изучи", "выучи", "выучите", "изучите"}))
                return out;
            break;
        case Kind::Repair:
            if (!has({"почини", "почините", "починись", "починитесь", "отремонтируй", "отремонтируйте"}))
                return out;
            break;
        case Kind::Reagents:
            if (!buy || !has({"реагенты", "реагентов", "реагентами"}))
                return out;
            break;
        case Kind::Give:
        case Kind::Open:
        case Kind::Gather:
        case Kind::Resurrect:
            return out;  // These require explicit item, object or resurrection semantics above.
        default:
            break;
    }
    out.Action = prediction;
    return out;
}
}  // namespace PartyOrders
