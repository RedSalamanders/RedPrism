#include "Localization.h"

#include "Win32FilePath.h"

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <utility>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/resource.h>
#pragma warning(pop)

namespace Localization
{
namespace
{
void AddCandidate(std::vector<std::wstring>& out, std::wstring path)
{
    if (std::find(out.begin(), out.end(), path) == out.end())
    {
        out.push_back(std::move(path));
    }
}

void AddTagPaths(std::vector<std::wstring>& out, std::wstring_view directory, std::wstring_view tag)
{
    std::wstring path{directory};
    path += L"\\Lang\\RedPrism-";
    path.append(tag);
    path += L".dll";
    AddCandidate(out, std::move(path));

    std::wstring previous{directory};
    previous += L"\\Languages\\";
    previous.append(tag);
    previous += L"\\RedPrism.resources.dll";
    AddCandidate(out, std::move(previous));
}

// "fr-FR" then "fr": a regional table when there is one, the language's otherwise.
[[nodiscard]] bool AddTagFamily(std::vector<std::wstring>& out, std::wstring_view directory, std::wstring_view tag)
{
    if (! IsLanguageTag(tag))
        return false;

    AddTagPaths(out, directory, tag);
    const std::size_t dash = tag.find(L'-');
    if (dash != std::wstring_view::npos)
    {
        AddTagPaths(out, directory, tag.substr(0, dash));
    }
    return true;
}

// Whether `tag` is the embedded table's language ("en", "EN-gb").
[[nodiscard]] bool IsEmbeddedLanguage(std::wstring_view tag) noexcept
{
    const std::wstring_view primary = tag.substr(0, tag.find(L'-'));
    return primary.size() == kEmbeddedLanguage.size() && std::equal(primary.begin(), primary.end(), kEmbeddedLanguage.begin(), [](wchar_t left, wchar_t right) {
        return std::towlower(left) == std::towlower(right);
    });
}
} // namespace

std::vector<std::wstring> SystemUiLanguages()
{
    std::vector<std::wstring> languages;
    ULONG count = 0;
    ULONG size  = 0;
    if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr, &size) && size > 1)
    {
        std::wstring buffer(size, L'\0');
        if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, buffer.data(), &size))
        {
            std::size_t start = 0;
            while (start < buffer.size() && buffer[start] != L'\0')
            {
                std::size_t end = buffer.find(L'\0', start);
                if (end == std::wstring::npos)
                {
                    end = buffer.size();
                }
                languages.emplace_back(buffer.substr(start, end - start));
                start = end + 1;
            }
        }
    }
    if (languages.empty())
    {
        wchar_t locale[LOCALE_NAME_MAX_LENGTH] = {};
        if (GetUserDefaultLocaleName(locale, LOCALE_NAME_MAX_LENGTH) > 0 && locale[0] != L'\0')
        {
            languages.emplace_back(locale);
        }
    }
    return languages;
}

std::vector<std::wstring> SatelliteCandidates(std::wstring_view executableDirectory,
                                              std::wstring_view preferredTag,
                                              const std::vector<std::wstring>& systemLanguages)
{
    std::vector<std::wstring> candidates;
    std::wstring_view directory = executableDirectory;
    while (! directory.empty() && (directory.back() == L'\\' || directory.back() == L'/'))
    {
        directory.remove_suffix(1);
    }
    if (directory.empty())
    {
        return candidates;
    }
    // The embedded table is English: an English tag ends the list (after a regional English table, if one ships),
    // so `language: "en"` or an English display language ahead of another one keeps the English strings.
    if (! preferredTag.empty())
    {
        if (AddTagFamily(candidates, directory, preferredTag) && IsEmbeddedLanguage(preferredTag))
        {
            return candidates;
        }
    }
    for (const std::wstring& language : systemLanguages)
    {
        if (AddTagFamily(candidates, directory, language) && IsEmbeddedLanguage(language))
        {
            break;
        }
    }
    return candidates;
}

HMODULE LoadSatelliteModule(std::wstring_view executableDirectory,
                            std::wstring_view preferredTag,
                            const std::vector<std::wstring>& systemLanguages) noexcept
{
    const std::filesystem::path installation(executableDirectory);
    if (! installation.is_absolute())
        return nullptr;
    const auto openOrdinary = [](const std::wstring& requested, bool directory) noexcept -> wil::unique_hfile
    {
        std::wstring path;
        if (FAILED(Win32FilePath::Prepare(requested.c_str(), directory ? Win32FilePath::Use::Directory : Win32FilePath::Use::File, path)))
            return {};
        wil::unique_hfile guard{CreateFileW(path.c_str(),
                                           FILE_READ_ATTRIBUTES,
                                           FILE_SHARE_READ,
                                           nullptr,
                                           OPEN_EXISTING,
                                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
                                           nullptr)};
        FILE_ATTRIBUTE_TAG_INFO attributes{};
        if (! guard || ! GetFileInformationByHandleEx(guard.get(), FileAttributeTagInfo, &attributes, sizeof(attributes)) ||
            (attributes.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != (directory ? static_cast<DWORD>(FILE_ATTRIBUTE_DIRECTORY) : DWORD{0}))
            return {};
        return guard;
    };
    const auto installGuard = openOrdinary(installation.native(), true);
    if (! installGuard)
        return nullptr;
    for (const auto& candidate : SatelliteCandidates(executableDirectory, preferredTag, systemLanguages))
    {
        const std::filesystem::path path(candidate);
        const auto parent = path.parent_path();
        const bool legacy = path.filename() == L"RedPrism.resources.dll";
        const auto legacyGuard = legacy ? openOrdinary(parent.parent_path().native(), true) : wil::unique_hfile{};
        if (legacy && ! legacyGuard)
            continue;
        const auto parentGuard = openOrdinary(parent.native(), true);
        const auto fileGuard = parentGuard ? openOrdinary(path.native(), false) : wil::unique_hfile{};
        std::wstring prepared;
        if (! fileGuard || FAILED(Win32FilePath::Prepare(candidate.c_str(), Win32FilePath::Use::File, prepared)))
            continue;
        wil::unique_hmodule module{LoadLibraryExW(prepared.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE | LOAD_LIBRARY_AS_IMAGE_RESOURCE)};
        if (module && (reinterpret_cast<ULONG_PTR>(module.get()) & 3u) != 0)
            return module.release(); // Windows tagged this handle as data or image resources.
    }
    return nullptr;
}

std::wstring ExecutableDirectory()
{
    std::wstring path(MAX_PATH, L'\0');
    for (;;)
    {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0)
        {
            return {};
        }
        if (length < path.size() - 1)
        {
            path.resize(length);
            break;
        }
        path.resize(path.size() * 2);
    }
    const std::size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring{} : path.substr(0, slash);
}
} // namespace Localization
