#include "SettingsStore.h"

#include "GuardedFileCommit.h"
#include "JsonRead.h"
#include "Localization.h"
#include "Utf8.h"
#include "Win32FilePath.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <iterator>
#include <memory>
#include <utility>

#include <objbase.h>
#include <shlobj.h>
#include <windows.h>
#include <yyjson.h>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

namespace SettingsStore
{
namespace
{
using unique_yyjson_doc     = JsonRead::unique_doc;
using unique_yyjson_mut_doc = JsonRead::unique_mut_doc;

struct FreeDeleter
{
    void operator()(char* text) const noexcept
    {
        std::free(text);
    }
};

constexpr std::size_t kMaxFileBytes   = 16u * 1024u * 1024u;
constexpr yyjson_read_flag kReadFlags = YYJSON_READ_JSON5 | YYJSON_READ_ALLOW_BOM;

[[nodiscard]] std::optional<int> SchemaOf(yyjson_val* root) noexcept
{
    int schema = 0;
    if (! JsonRead::ReadInt(root, "schema", schema, true) || schema < 1)
    {
        return std::nullopt;
    }
    return schema;
}

// One `shortcuts` entry: an object with a `commandId` starting with `cmd/`, optional boolean `ctrl`, `alt` and
// `shift`, and exactly one of `vk` (Common/KeyChord.h spellings, any case) or `keyPosition`. nullopt otherwise.
[[nodiscard]] std::optional<ShortcutBinding> ParseShortcut(yyjson_val* entry)
{
    if (entry == nullptr || ! yyjson_is_obj(entry))
    {
        return std::nullopt;
    }
    std::string commandId;
    if (! JsonRead::ReadString(entry, "commandId", commandId, true) || commandId.size() < 5 || ! commandId.starts_with("cmd/"))
    {
        return std::nullopt;
    }
    ShortcutBinding binding;
    // A flag missing from the entry keeps its default (false); present with the wrong type fails the whole entry.
    if (! JsonRead::ReadBool(entry, "ctrl", binding.chord.ctrl, false) || ! JsonRead::ReadBool(entry, "alt", binding.chord.alt, false) ||
        ! JsonRead::ReadBool(entry, "shift", binding.chord.shift, false))
    {
        return std::nullopt;
    }
    const bool hasVk       = yyjson_obj_get(entry, "vk") != nullptr;
    const bool hasPosition = yyjson_obj_get(entry, "keyPosition") != nullptr;
    if (hasVk == hasPosition)
    {
        return std::nullopt;
    }
    if (hasVk)
    {
        std::string vk;
        if (! JsonRead::ReadString(entry, "vk", vk, true) || ! ParseStableKeyName(vk, binding.chord.virtualKey))
        {
            return std::nullopt;
        }
    }
    else
    {
        std::string position;
        binding.chord.position = JsonRead::ReadString(entry, "keyPosition", position, true) ? ParseKeyPositionName(position) : KeyPosition::None;
        if (binding.chord.position == KeyPosition::None)
        {
            return std::nullopt;
        }
    }
    binding.commandId = Utf8ToWide(commandId);
    return binding;
}

// The entries of a `shortcuts` array that parse, in file order.
[[nodiscard]] std::vector<ShortcutBinding> ParseShortcuts(yyjson_val* array)
{
    std::vector<ShortcutBinding> bindings;
    if (array == nullptr || ! yyjson_is_arr(array))
    {
        return bindings;
    }
    const std::size_t count = yyjson_arr_size(array);
    bindings.reserve(count);
    for (std::size_t index = 0; index < count; ++index)
    {
        if (std::optional<ShortcutBinding> binding = ParseShortcut(yyjson_arr_get(array, index)); binding.has_value())
        {
            bindings.push_back(std::move(binding.value()));
        }
    }
    return bindings;
}

// A fresh `shortcuts` entry for `binding`; nullptr when the document cannot allocate it.
[[nodiscard]] yyjson_mut_val* ShortcutEntry(yyjson_mut_doc* doc, const ShortcutBinding& binding)
{
    yyjson_mut_val* entry = yyjson_mut_obj(doc);
    if (entry == nullptr)
    {
        return nullptr;
    }
    const std::string commandId = WideToUtf8(binding.commandId);
    bool ok                     = yyjson_mut_obj_add_strcpy(doc, entry, "commandId", commandId.c_str());
    if (binding.chord.ctrl)
    {
        ok = yyjson_mut_obj_add_bool(doc, entry, "ctrl", true) && ok;
    }
    if (binding.chord.alt)
    {
        ok = yyjson_mut_obj_add_bool(doc, entry, "alt", true) && ok;
    }
    if (binding.chord.shift)
    {
        ok = yyjson_mut_obj_add_bool(doc, entry, "shift", true) && ok;
    }
    if (binding.chord.position != KeyPosition::None)
    {
        const std::string position{KeyPositionName(binding.chord.position)};
        ok = yyjson_mut_obj_add_strcpy(doc, entry, "keyPosition", position.c_str()) && ok;
    }
    else
    {
        const std::string vk = StableKeyName(binding.chord.virtualKey);
        ok                   = yyjson_mut_obj_add_strcpy(doc, entry, "vk", vk.c_str()) && ok;
    }
    return ok ? entry : nullptr;
}

[[nodiscard]] const char* ThemeName(ThemePreference theme) noexcept
{
    switch (theme)
    {
        case ThemePreference::Light: return "light";
        case ThemePreference::Dark: return "dark";
        case ThemePreference::System: break;
    }
    return "system";
}

[[nodiscard]] ThemePreference ThemeFrom(std::string_view name) noexcept
{
    if (name == "light")
    {
        return ThemePreference::Light;
    }
    if (name == "dark")
    {
        return ThemePreference::Dark;
    }
    return ThemePreference::System;
}

[[nodiscard]] bool EnsureDirectoryFor(const std::wstring& path)
{
    const std::size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos || slash < 2)
    {
        return true; // a relative name in the working directory
    }
    const std::wstring directory = path.substr(0, slash);
    for (std::size_t index = 3; index < directory.size(); ++index)
    {
        if (directory[index] == L'\\' || directory[index] == L'/')
        {
            (void)CreateDirectoryW(directory.substr(0, index).c_str(), nullptr);
        }
    }
    (void)CreateDirectoryW(directory.c_str(), nullptr);
    const DWORD attributes = GetFileAttributesW(directory.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}
} // namespace

std::wstring LocalAppDataFolder()
{
    wchar_t path[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, path)) || path[0] == 0)
    {
        return {};
    }
    return std::wstring{path};
}

std::wstring DefaultDirectory()
{
    const std::wstring root = LocalAppDataFolder();
    return root.empty() ? std::wstring{} : root + L"\\RedPrism";
}

const wchar_t* FileName(bool debugBuild) noexcept
{
    return debugBuild ? L"RedPrism-debug.settings.json" : L"RedPrism.settings.json";
}

std::wstring DefaultPath(bool debugBuild)
{
    const std::wstring directory = DefaultDirectory();
    return directory.empty() ? std::wstring{} : directory + L"\\" + FileName(debugBuild);
}

std::wstring BackupPathFor(const std::wstring& path)
{
    SYSTEMTIME time{};
    GetLocalTime(&time);
    const auto suffix = std::format(L".invalid-{:04}{:02}{:02}-{:02}{:02}{:02}-{:03}",
                              time.wYear,
                              time.wMonth,
                              time.wDay,
                              time.wHour,
                              time.wMinute,
                              time.wSecond,
                              time.wMilliseconds);
    std::wstring backup;
    return SUCCEEDED(Win32FilePath::SiblingWithSuffix(path, suffix, backup)) ? backup : std::wstring{};
}

namespace
{
struct ParsedSettingsDocument
{
    std::optional<AppSettings> settings;
    SettingsLoadStatus status = SettingsLoadStatus::Invalid;
};

[[nodiscard]] ParsedSettingsDocument ParseDocument(std::string_view json)
{
    if (json.empty())
    {
        return {};
    }
    yyjson_read_err error{};
    // The read flags leave the caller's bytes unchanged.
    const unique_yyjson_doc doc{yyjson_read_opts(const_cast<char*>(json.data()), json.size(), kReadFlags, nullptr, &error)};
    if (! doc)
    {
        return {std::nullopt, error.code == YYJSON_READ_ERROR_MEMORY_ALLOCATION ? SettingsLoadStatus::Unreadable : SettingsLoadStatus::Invalid};
    }
    yyjson_val* root = yyjson_doc_get_root(doc.get());
    if (root == nullptr || ! yyjson_is_obj(root) || ! SchemaOf(root).has_value())
    {
        return {std::nullopt, SettingsLoadStatus::Incompatible};
    }
    AppSettings settings;
    if (std::string theme; JsonRead::ReadString(root, "theme", theme, true))
    {
        settings.theme = ThemeFrom(theme);
    }
    if (std::string language; JsonRead::ReadString(root, "language", language, true) && Localization::IsLanguageTag(std::string_view{language}))
    {
        settings.language = Utf8ToWide(language);
    }
    double number = 0;
    if (JsonRead::ReadNumber(root, "layersPanelWidth", number, true))
    {
        settings.layersPanelWidth = std::clamp(number, AppSettings::kLayersPanelMin, AppSettings::kLayersPanelMax);
    }
    bool flag = false;
    if (JsonRead::ReadBool(root, "sampleRing", flag, true))
    {
        settings.sampleRing = flag;
    }
    if (JsonRead::ReadNumber(root, "jpegQuality", number, true))
    {
        settings.jpegQuality = std::clamp(number, 0.0, 1.0);
    }
    if (yyjson_val* window = yyjson_obj_get(root, "window"); window != nullptr && yyjson_is_obj(window))
    {
        WindowPlacementSetting placement;
        // Every value fits ±32767 (compared directly: std::abs of INT_MIN has no int result).
        const auto fits = [](int value) noexcept { return value >= -32767 && value <= 32767; };
        placement.valid = JsonRead::ReadInt(window, "x", placement.x, true) && JsonRead::ReadInt(window, "y", placement.y, true) &&
                          JsonRead::ReadInt(window, "width", placement.width, true) && JsonRead::ReadInt(window, "height", placement.height, true) &&
                          placement.width >= AppSettings::kWindowMinWidth && placement.height >= AppSettings::kWindowMinHeight && fits(placement.x) &&
                          fits(placement.y) && fits(placement.width) && fits(placement.height);
        if (placement.valid)
        {
            (void)JsonRead::ReadBool(window, "maximized", placement.maximized, true);
            settings.window = placement;
        }
    }
    settings.shortcuts = ParseShortcuts(yyjson_obj_get(root, "shortcuts"));
    return {std::move(settings), SettingsLoadStatus::Loaded};
}
} // namespace

std::optional<AppSettings> Parse(std::string_view json)
{
    return ParseDocument(json).settings;
}

std::string Serialize(const AppSettings& settings, std::string_view existingJson)
{
    if (! std::isfinite(settings.layersPanelWidth) || ! std::isfinite(settings.jpegQuality))
    {
        return {};
    }

    unique_yyjson_mut_doc doc;
    unique_yyjson_doc existing;
    yyjson_val* existingShortcuts = nullptr;
    int schema                    = AppSettings::kSchema;
    if (! existingJson.empty())
    {
        existing.reset(yyjson_read(existingJson.data(), existingJson.size(), kReadFlags));
        yyjson_val* existingRoot = existing ? yyjson_doc_get_root(existing.get()) : nullptr;
        if (existingRoot != nullptr && yyjson_is_obj(existingRoot))
        {
            if (const std::optional<int> existingSchema = SchemaOf(existingRoot); existingSchema.has_value())
            {
                doc.reset(yyjson_doc_mut_copy(existing.get(), nullptr));
                schema            = std::max(schema, existingSchema.value());
                existingShortcuts = yyjson_obj_get(existingRoot, "shortcuts");
            }
        }
    }
    yyjson_mut_val* root = nullptr;
    if (doc)
    {
        root = yyjson_mut_doc_get_root(doc.get());
    }
    else
    {
        doc.reset(yyjson_mut_doc_new(nullptr));
        if (! doc)
        {
            return {};
        }
        root = yyjson_mut_obj(doc.get());
        yyjson_mut_doc_set_root(doc.get(), root);
    }
    if (root == nullptr || ! yyjson_mut_is_obj(root))
    {
        return {};
    }
    const auto put = [&](const char* key, yyjson_mut_val* value) noexcept
    {
        yyjson_mut_val* name = yyjson_mut_strcpy(doc.get(), key);
        return name != nullptr && value != nullptr && yyjson_mut_obj_put(root, name, value);
    };
    const std::string language = WideToUtf8(settings.language);
    bool ok                    = put("schema", yyjson_mut_int(doc.get(), schema));
    ok                         = put("theme", yyjson_mut_strcpy(doc.get(), ThemeName(settings.theme))) && ok;
    ok                         = put("language", yyjson_mut_strcpy(doc.get(), language.c_str())) && ok;
    ok                         = put("layersPanelWidth", yyjson_mut_real(doc.get(), settings.layersPanelWidth)) && ok;
    ok                         = put("sampleRing", yyjson_mut_bool(doc.get(), settings.sampleRing)) && ok;
    ok                         = put("jpegQuality", yyjson_mut_real(doc.get(), settings.jpegQuality)) && ok;
    if (settings.window.valid)
    {
        yyjson_mut_val* window = yyjson_mut_obj(doc.get());
        ok = window != nullptr && yyjson_mut_obj_add_int(doc.get(), window, "x", settings.window.x) &&
             yyjson_mut_obj_add_int(doc.get(), window, "y", settings.window.y) && yyjson_mut_obj_add_int(doc.get(), window, "width", settings.window.width) &&
             yyjson_mut_obj_add_int(doc.get(), window, "height", settings.window.height) &&
             yyjson_mut_obj_add_bool(doc.get(), window, "maximized", settings.window.maximized) && put("window", window) && ok;
    }
    else
    {
        (void)yyjson_mut_obj_remove_str(root, "window");
    }
    // `shortcuts`: left exactly as the file has it when its entries already say the settings' bindings. Otherwise
    // the entries this version cannot read stay (verbatim, first), then one entry per binding in order, reusing an
    // existing entry that reads the same so the fields inside it this version does not know survive.
    if (ParseShortcuts(existingShortcuts) != settings.shortcuts)
    {
        yyjson_mut_val* shortcuts = yyjson_mut_arr(doc.get());
        ok                        = shortcuts != nullptr && ok;
        std::vector<yyjson_val*> reusable;
        std::vector<ShortcutBinding> reusableBindings;
        if (shortcuts != nullptr && existingShortcuts != nullptr && yyjson_is_arr(existingShortcuts))
        {
            const std::size_t count = yyjson_arr_size(existingShortcuts);
            for (std::size_t index = 0; index < count; ++index)
            {
                yyjson_val* entry = yyjson_arr_get(existingShortcuts, index);
                if (std::optional<ShortcutBinding> binding = ParseShortcut(entry); binding.has_value())
                {
                    reusable.push_back(entry);
                    reusableBindings.push_back(std::move(binding.value()));
                }
                else
                {
                    ok = yyjson_mut_arr_add_val(shortcuts, yyjson_val_mut_copy(doc.get(), entry)) && ok;
                }
            }
        }
        for (const ShortcutBinding& binding : settings.shortcuts)
        {
            if (shortcuts == nullptr)
            {
                break;
            }
            yyjson_mut_val* entry = nullptr;
            for (std::size_t index = 0; index < reusable.size(); ++index)
            {
                if (reusable[index] != nullptr && reusableBindings[index] == binding)
                {
                    entry           = yyjson_val_mut_copy(doc.get(), reusable[index]);
                    reusable[index] = nullptr;
                    break;
                }
            }
            if (entry == nullptr)
            {
                entry = ShortcutEntry(doc.get(), binding);
            }
            ok = yyjson_mut_arr_add_val(shortcuts, entry) && ok;
        }
        if (shortcuts != nullptr && yyjson_mut_arr_size(shortcuts) == 0)
        {
            (void)yyjson_mut_obj_remove_str(root, "shortcuts");
        }
        else
        {
            ok = put("shortcuts", shortcuts) && ok;
        }
    }
    if (! ok)
    {
        return {};
    }
    std::size_t length = 0;
    // Retain non-finite JSON5 values in unknown members copied from the authored document.
    const std::unique_ptr<char, FreeDeleter> text{yyjson_mut_write(doc.get(), YYJSON_WRITE_PRETTY | YYJSON_WRITE_ALLOW_INF_AND_NAN, &length)};
    if (! text)
    {
        return {};
    }
    std::string result(text.get(), length);
    result += '\n';
    return result;
}

namespace
{
[[nodiscard]] bool ReadBytes(const std::wstring& path, std::string& bytes, unsigned long* lastError, FileOutputVersion* version)
{
    const DWORD share = version ? FILE_SHARE_READ : FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    const DWORD flags = version ? FILE_FLAG_OPEN_REPARSE_POINT : FILE_ATTRIBUTE_NORMAL;
    const wil::unique_hfile file{CreateFileW(path.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, flags, nullptr)};
    if (! file)
    {
        if (lastError)
            *lastError = GetLastError();
        return false;
    }
    if (version && FAILED(ReadFileOutputVersion(file.get(), *version)))
    {
        if (lastError)
            *lastError = ERROR_INVALID_DATA;
        return false;
    }
    LARGE_INTEGER size{};
    if (! GetFileSizeEx(file.get(), &size) || size.QuadPart < 0 || static_cast<std::uint64_t>(size.QuadPart) > kMaxFileBytes)
    {
        if (lastError)
            *lastError = ERROR_FILE_TOO_LARGE;
        return false;
    }
    bytes.resize(static_cast<std::size_t>(size.QuadPart));
    std::size_t offset = 0;
    while (offset < bytes.size())
    {
        DWORD read        = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - offset, 1u << 20));
        if (! ReadFile(file.get(), bytes.data() + offset, chunk, &read, nullptr))
        {
            if (lastError)
                *lastError = GetLastError();
            return false;
        }
        if (read == 0)
        {
            if (version)
                return false;
            bytes.resize(offset);
            break;
        }
        offset += read;
    }
    if (lastError)
        *lastError = ERROR_SUCCESS;
    return true;
}

[[nodiscard]] bool ReadAcceptedBytes(const FileOutputTarget& target, std::string& bytes)
{
    FileOutputVersion loaded{};
    return target.acceptedVersion && ReadBytes(target.path, bytes, nullptr, &loaded) && loaded == *target.acceptedVersion;
}

[[nodiscard]] HRESULT WriteAcceptedBytes(const FileOutputTarget& target,
                                         std::string_view bytes,
                                         std::optional<FileOutputTarget>* published = nullptr,
                                         FileOutputPublishPolicy policy = {})
{
    if (bytes.size() > kMaxFileBytes || target.path.empty() || ! EnsureDirectoryFor(target.path))
        return E_FAIL;
    GUID identifier{};
    wchar_t identifierText[39]{};
    if (FAILED(CoCreateGuid(&identifier)) || ! StringFromGUID2(identifier, identifierText, static_cast<int>(std::size(identifierText))))
        return E_FAIL;
    const auto suffix = std::wstring{L".~"} + identifierText;
    std::wstring sibling;
    std::wstring temporary;
    if (FAILED(Win32FilePath::SiblingWithSuffix(target.path, suffix, sibling)) ||
        FAILED(Win32FilePath::PrefixResolvedPath(sibling.c_str(), Win32FilePath::Use::File, temporary)))
        return E_INVALIDARG;
    const wil::unique_hfile file{
        CreateFileW(temporary.c_str(), GENERIC_WRITE | DELETE | FILE_READ_ATTRIBUTES, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (! file)
        return HRESULT_FROM_WIN32(GetLastError());
    auto discard  = wil::scope_exit([&]
    {
        FILE_DISPOSITION_INFO disposition{TRUE};
        (void)SetFileInformationByHandle(file.get(), FileDispositionInfo, &disposition, sizeof(disposition));
    });
    DWORD written = 0;
    if ((! bytes.empty() && (! WriteFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) || written != bytes.size())) ||
        ! FlushFileBuffers(file.get()))
        return E_FAIL;
    std::optional<FileOutputTarget> snapshot;
    if (published)
        snapshot = FileOutputTarget{target.path, std::nullopt};
    const HRESULT result = PublishFileOutput(file.get(), target, {}, policy);
    if (FAILED(result))
        return result;
    discard.release();
    if (published)
    {
        FileOutputVersion version{};
        if (SUCCEEDED(ReadFileOutputVersion(file.get(), version)))
            snapshot->acceptedVersion = version;
        else
            snapshot.reset();
        *published = std::move(snapshot);
    }
    return S_OK;
}

[[nodiscard]] HRESULT BackUpAcceptedBytes(const FileOutputTarget& target, std::string_view bytes, std::wstring* backupPath)
{
    FileOutputTarget backup{BackupPathFor(target.path), std::nullopt};
    if (backup.path.empty())
        return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    const HRESULT result = WriteAcceptedBytes(backup, bytes);
    if (SUCCEEDED(result) && backupPath)
        *backupPath = std::move(backup.path);
    return result;
}
[[nodiscard]] std::optional<SettingsLoadResult> MigrateLegacySettings(const FileOutputTarget& destination, FileOutputPublishPolicy policy)
{
    const auto separator         = destination.path.find_last_of(L"\\/");
    const auto leafStart         = separator == std::wstring::npos ? 0 : separator + 1;
    const std::wstring_view leaf = std::wstring_view{destination.path}.substr(leafStart);
    const wchar_t* legacyName    = nullptr;
    if (CompareStringOrdinal(leaf.data(), static_cast<int>(leaf.size()), FileName(false), -1, TRUE) == CSTR_EQUAL)
        legacyName = L"settings.json";
    else if (CompareStringOrdinal(leaf.data(), static_cast<int>(leaf.size()), FileName(true), -1, TRUE) == CSTR_EQUAL)
        legacyName = L"settings.debug.json";
    else
        return std::nullopt;

    const auto legacyPath = destination.path.substr(0, leafStart) + legacyName;
    FileOutputTarget legacy;
    SettingsLoadResult result;
    if (FAILED(ObserveFileOutputTarget(legacyPath.c_str(), legacy)))
    {
        result.status = SettingsLoadStatus::Unreadable;
        return result;
    }
    if (! legacy.acceptedVersion)
        return std::nullopt;

    std::string bytes;
    if (! ReadAcceptedBytes(legacy, bytes))
    {
        result.status = SettingsLoadStatus::Unreadable;
        return result;
    }
    auto settings = Parse(bytes);
    if (! settings)
        return std::nullopt;

    result.settings = std::move(*settings);
    if (FAILED(WriteAcceptedBytes(destination, bytes, &result.acceptedTarget, policy)))
    {
        // Creation is exclusive. If another process published a valid file, load its version and leave its bytes alone.
        if (auto current = LoadLive(destination.path, &result.acceptedTarget))
            result.settings = std::move(*current);
        else
        {
            result.status = SettingsLoadStatus::MigrationDeferred;
            result.deferredLegacyTarget = std::move(legacy);
        }
    }
    return result;
}
} // namespace

SettingsLoadResult LoadCold(const std::wstring& path, FileOutputPublishPolicy migrationPolicy)
{
    SettingsLoadResult result;
    FileOutputTarget target;
    if (FAILED(ObserveFileOutputTarget(path.c_str(), target)))
    {
        result.status = SettingsLoadStatus::Unreadable;
        return result;
    }
    if (! target.acceptedVersion)
    {
        if (auto migrated = MigrateLegacySettings(target, migrationPolicy))
            return std::move(*migrated);

        result.status          = SettingsLoadStatus::Missing;
        result.templateWritten = SUCCEEDED(WriteAcceptedBytes(target, Serialize(result.settings), &result.acceptedTarget));
        return result;
    }

    std::string bytes;
    if (! ReadAcceptedBytes(target, bytes))
    {
        result.status = SettingsLoadStatus::Unreadable;
        return result;
    }
    auto parsed   = ParseDocument(bytes);
    result.status = parsed.status;
    if (parsed.settings)
    {
        result.settings       = std::move(*parsed.settings);
        result.acceptedTarget = std::move(target);
        return result;
    }

    if (result.status == SettingsLoadStatus::Invalid && SUCCEEDED(BackUpAcceptedBytes(target, bytes, &result.backupPath)))
        result.templateWritten = SUCCEEDED(WriteAcceptedBytes(target, Serialize(result.settings), &result.acceptedTarget));
    return result;
}

std::optional<AppSettings> LoadLive(const std::wstring& path, std::optional<FileOutputTarget>* acceptedTarget)
{
    FileOutputTarget target;
    if (FAILED(ObserveFileOutputTarget(path.c_str(), target)))
        return std::nullopt;
    std::string bytes;
    if (! ReadAcceptedBytes(target, bytes))
        return std::nullopt;
    auto parsed = Parse(bytes);
    if (parsed && acceptedTarget)
        *acceptedTarget = std::move(target);
    return parsed;
}

HRESULT SaveAccepted(const FileOutputTarget& target, const AppSettings& settings, std::optional<FileOutputTarget>* published, std::wstring* backupPath)
{
    std::string existing;
    std::string_view merge;
    if (target.acceptedVersion)
    {
        if (! ReadAcceptedBytes(target, existing))
            return kOutputVersionConflict;
        const auto parsed = ParseDocument(existing);
        if (parsed.settings)
            merge = existing;
        else if (parsed.status == SettingsLoadStatus::Invalid)
        {
            const HRESULT backup = BackUpAcceptedBytes(target, existing, backupPath);
            if (FAILED(backup))
                return backup;
        }
        else
            return kOutputVersionConflict;
    }
    const std::string text = Serialize(settings, merge);
    return text.empty() ? E_FAIL : WriteAcceptedBytes(target, text, published);
}

HRESULT SaveDeferredMigration(const std::wstring& path,
                              const FileOutputTarget& legacy,
                              const AppSettings& settings,
                              std::optional<FileOutputTarget>* published)
{
    FileOutputTarget destination;
    const HRESULT observation = ObserveFileOutputTarget(path.c_str(), destination);
    if (FAILED(observation))
        return observation;
    if (destination.acceptedVersion)
        return kOutputVersionConflict;

    std::string existing;
    if (! legacy.acceptedVersion || ! ReadAcceptedBytes(legacy, existing) || ! Parse(existing))
        return kOutputVersionConflict;
    const std::string text = Serialize(settings, existing);
    return text.empty() ? E_FAIL : WriteAcceptedBytes(destination, text, published);
}

bool Save(const std::wstring& path, const AppSettings& settings, std::wstring* backupPath)
{
    FileOutputTarget target;
    return SUCCEEDED(ObserveFileOutputTarget(path.c_str(), target)) && SUCCEEDED(SaveAccepted(target, settings, nullptr, backupPath));
}

bool ReadFileBytes(const std::wstring& path, std::string& bytes, unsigned long* lastError)
{
    return ReadBytes(path, bytes, lastError, nullptr);
}

bool WriteFileAtomic(const std::wstring& path, std::string_view bytes)
{
    FileOutputTarget target;
    return SUCCEEDED(ObserveFileOutputTarget(path.c_str(), target)) && SUCCEEDED(WriteAcceptedBytes(target, bytes));
}

} // namespace SettingsStore
