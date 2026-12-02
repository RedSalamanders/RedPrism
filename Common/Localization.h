#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <windows.h>

// Satellite string tables (Specs/UI/UI_ApplicationChrome.md, Strings): <exe dir>\Lang\RedPrism-<tag>.dll
// holds a translated STRINGTABLE with the executable's ids. A loaded satellite answers LoadStringResource(nullptr, id)
// first (Common/Resources.h); an id it lacks falls back to the embedded English.
namespace Localization
{
// The language of the table embedded in RedPrism.exe.
inline constexpr std::wstring_view kEmbeddedLanguage = L"en";
inline constexpr std::size_t kMaximumTagUnits        = LOCALE_NAME_MAX_LENGTH - 1;

template <class Character> [[nodiscard]] constexpr bool IsLanguageTag(std::basic_string_view<Character> tag) noexcept
{
    if (tag.size() < 2 || tag.size() > kMaximumTagUnits || tag.front() == '-' || tag.back() == '-')
        return false;
    bool separator = false;
    for (const auto character : tag)
    {
        const bool hyphen = character == '-';
        const bool letter = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
        const bool digit  = character >= '0' && character <= '9';
        if ((! hyphen && ! letter && ! digit) || (hyphen && separator))
            return false;
        separator = hyphen;
    }
    return true;
}

// The user's Windows display languages, most preferred first ("fr-FR", "en-US", …); the user locale when the
// list is unavailable.
[[nodiscard]] std::vector<std::wstring> SystemUiLanguages();

// The satellite paths to try in order: the preferred tag (the `language` setting) then its primary subtag, then
// each system language and its primary subtag. Each tag first checks Lang and then the previous install layout.
// Skip invalid tags and duplicate candidates. An English tag ends the list after its own family.
[[nodiscard]] std::vector<std::wstring> SatelliteCandidates(std::wstring_view executableDirectory,
                                                            std::wstring_view preferredTag,
                                                            const std::vector<std::wstring>& systemLanguages);

// The first candidate that exists and loads as a resource-only module (never executed); null when none does.
// The caller owns the module for the life of the process (FreeLibrary retires it).
[[nodiscard]] HMODULE LoadSatelliteModule(std::wstring_view executableDirectory,
                                          std::wstring_view preferredTag,
                                          const std::vector<std::wstring>& systemLanguages) noexcept;

// The running executable's directory without a trailing separator; empty when unknown.
[[nodiscard]] std::wstring ExecutableDirectory();
} // namespace Localization
