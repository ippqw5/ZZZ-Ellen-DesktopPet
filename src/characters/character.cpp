#include "character.h"

#include <algorithm>

namespace zzz {
namespace {
std::string asciiFromWide(std::wstring_view text)
{
    std::string result;
    result.reserve(text.size());
    for (wchar_t ch : text) {
        if (ch < 0 || ch > 0x7F) return {};
        result.push_back(static_cast<char>(ch));
    }
    return result;
}
}

std::optional<std::size_t> CharacterSpec::findOutfitIndex(std::string_view outfitId) const
{
    for (std::size_t i = 0; i < outfits.size(); ++i)
        if (outfits[i].id == outfitId) return i;
    return std::nullopt;
}

std::optional<std::size_t> CharacterSpec::findOutfitIndexWide(std::wstring_view outfitId) const
{
    const auto ascii = asciiFromWide(outfitId);
    if (ascii.empty()) return std::nullopt;
    return findOutfitIndex(ascii);
}

const OutfitSpec& CharacterSpec::outfit(std::size_t index) const
{
    return outfits.at(index < outfits.size() ? index : defaultOutfitIndex);
}

const MaterialRule* CharacterSpec::findMaterialRule(std::size_t outfitIndex, std::string_view materialName) const
{
    const auto& rules = outfit(outfitIndex).materialRules;
    for (const auto& rule : rules)
        if (rule.name == materialName) return &rule;
    return nullptr;
}

std::string CharacterSpec::availableOutfitsList() const
{
    std::string list;
    for (std::size_t i = 0; i < outfits.size(); ++i) {
        if (i > 0) list += ", ";
        list += outfits[i].id;
    }
    return list;
}

bool CharacterSpec::isStaticPropNode(std::string_view nodeName) const
{
    return std::find(staticPropNodes.begin(), staticPropNodes.end(), nodeName) != staticPropNodes.end();
}

bool CharacterSpec::isSeatedOnlyNode(std::string_view nodeName) const
{
    return std::find(seatedOnlyNodes.begin(), seatedOnlyNodes.end(), nodeName) != seatedOnlyNodes.end();
}

bool CharacterSpec::isClassroomOnlyNode(std::string_view nodeName) const
{
    if (std::find(classroomOnlyExactNodes.begin(), classroomOnlyExactNodes.end(), nodeName) !=
        classroomOnlyExactNodes.end())
        return true;
    return !classroomOnlyPrefix.empty() && nodeName.starts_with(classroomOnlyPrefix);
}

const std::vector<const CharacterSpec*>& allCharacters()
{
    static const std::vector<const CharacterSpec*> registry{
        &ellenCharacter(),
    };
    return registry;
}

const CharacterSpec& defaultCharacter()
{
    return *allCharacters().front();
}

const CharacterSpec* findCharacter(std::string_view id)
{
    for (const auto* character : allCharacters())
        if (character->id == id) return character;
    return nullptr;
}

const CharacterSpec* findCharacterWide(std::wstring_view id)
{
    const auto ascii = asciiFromWide(id);
    if (ascii.empty()) return nullptr;
    return findCharacter(ascii);
}

std::string availableCharactersList()
{
    std::string list;
    const auto& chars = allCharacters();
    for (std::size_t i = 0; i < chars.size(); ++i) {
        if (i > 0) list += ", ";
        list += chars[i]->id;
    }
    return list;
}

} // namespace zzz
