#pragma once

#include "GuardedFileCommit.h"

#include "KeyChord.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The user settings document (Specs/Core/Core_Settings.md): a JSON object under %LocalAppData%\RedPrism whose
// `schema` field carries compatibility (the file name tells Debug from Release). Fields the store does not know
// survive a save; a field it knows but cannot use falls back to its default.

enum class ThemePreference : std::uint8_t
{
    System, // follow Windows' light or dark apps setting
    Light,
    Dark,
};

struct WindowPlacementSetting
{
    bool valid                                                                  = false; // false: Windows places the window
    int x                                                                       = 0;     // the restored (normal) rectangle in screen pixels
    int y                                                                       = 0;
    int width                                                                   = 0;
    int height                                                                  = 0;
    bool maximized                                                              = false;
    [[nodiscard]] bool operator==(const WindowPlacementSetting&) const noexcept = default;
};

// One replacement chord, in RedSalamander's shape: a textual commandId (`cmd/...`) plus ctrl, alt and shift, and
// exactly one of a virtual key (`vk`) or a physical key position (`keyPosition`). The store keeps what the file
// says; which entries the application can use is the binding table's rule (RedPrism/CommandBindings.h).
struct ShortcutBinding
{
    std::wstring commandId;
    KeyChord chord;
    [[nodiscard]] bool operator==(const ShortcutBinding&) const noexcept = default;
};

struct AppSettings
{
    static constexpr int kSchema            = 1;
    static constexpr double kLayersPanelMin = 100; // DIP; the chrome clamps again to its own range
    static constexpr double kLayersPanelMax = 2000;
    static constexpr int kWindowMinWidth    = 200; // pixels; smaller placements are ignored
    static constexpr int kWindowMinHeight   = 150;

    ThemePreference theme = ThemePreference::System;
    std::wstring language;          // BCP-47 tag of a satellite string table; empty follows Windows
    double layersPanelWidth = 240;  // DIP (the legacy layersPanelWidth)
    bool sampleRing         = true; // View > Sample Ring
    double jpegQuality      = 0.8;  // 0..1 (the legacy JPEG export quality)
    WindowPlacementSetting window;
    // Replacement chords. Empty means every command keeps the catalog default. A later entry for the same
    // commandId replaces an earlier one.
    std::vector<ShortcutBinding> shortcuts;
    [[nodiscard]] bool operator==(const AppSettings&) const noexcept = default;
};

enum class SettingsLoadStatus : std::uint8_t
{
    Loaded,            // the file's settings
    Missing,           // no file: the defaults, and the template was written
    Invalid,           // malformed JSON: attempt a backup and template replacement
    Unreadable,        // an I/O failure: the defaults, nothing written
    Incompatible,      // readable JSON outside the settings contract: use defaults and preserve the file
    MigrationDeferred, // valid legacy settings loaded, with no accepted canonical write target
};

struct SettingsLoadResult
{
    AppSettings settings;
    SettingsLoadStatus status = SettingsLoadStatus::Loaded;
    std::wstring backupPath; // Invalid: where the bytes went (empty when the backup itself failed)
    bool templateWritten = false;
    std::optional<FileOutputTarget> acceptedTarget;
    std::optional<FileOutputTarget> deferredLegacyTarget;
};

namespace SettingsStore
{
// <LocalAppData>; empty when the known folder is unavailable.
[[nodiscard]] std::wstring LocalAppDataFolder();
// <LocalAppData>\RedPrism
[[nodiscard]] std::wstring DefaultDirectory();
// RedPrism.settings.json (Release) or RedPrism-debug.settings.json (Debug and ASan Debug).
[[nodiscard]] const wchar_t* FileName(bool debugBuild) noexcept;
[[nodiscard]] std::wstring DefaultPath(bool debugBuild);
// <path>.invalid-<yyyyMMdd-HHmmss>
[[nodiscard]] std::wstring BackupPathFor(const std::wstring& path);

// A settings document: an object with an integral `schema` of at least 1 (a UTF-8 byte order mark is allowed).
// Known fields are validated one by one (an unusable value takes its default); unknown ones are ignored. nullopt
// for anything else.
[[nodiscard]] std::optional<AppSettings> Parse(std::string_view json);
// The document for `settings`, pretty-printed UTF-8. When `existingJson` is a settings document its other fields
// and a newer schema are kept, and so are the `shortcuts` entries this version cannot read and the fields it does
// not know inside the entries it keeps.
[[nodiscard]] std::string Serialize(const AppSettings& settings, std::string_view existingJson = {});

// Startup migrates a valid same-profile legacy file when the canonical name is missing. Other missing
// names use the template. Malformed JSON is backed up before recovery. Readable incompatible files stay in place.
[[nodiscard]] SettingsLoadResult LoadCold(const std::wstring& path, FileOutputPublishPolicy migrationPolicy = {});
// A running app: the document, or nullopt when the file is missing or invalid (the caller keeps its last-good
// settings). Never writes.
[[nodiscard]] std::optional<AppSettings> LoadLive(const std::wstring& path, std::optional<FileOutputTarget>* acceptedTarget = nullptr);
// Publishes only against the accepted version. A new version or competing creation reports kOutputVersionConflict.
[[nodiscard]] HRESULT SaveAccepted(const FileOutputTarget& target,
                                   const AppSettings& settings,
                                   std::optional<FileOutputTarget>* published = nullptr,
                                   std::wstring* backupPath                   = nullptr);
// Re-observes the vacant canonical name and merges only the still accepted legacy document.
[[nodiscard]] HRESULT SaveDeferredMigration(const std::wstring& path,
                                            const FileOutputTarget& legacy,
                                            const AppSettings& settings,
                                            std::optional<FileOutputTarget>* published);
// Observes the current destination immediately before saving. An invalid file is backed up before replacement.
[[nodiscard]] bool Save(const std::wstring& path, const AppSettings& settings, std::wstring* backupPath = nullptr);

// Whole-file helpers shared with the crash marker. ReadFileBytes is false for a missing or unreadable file;
// `lastError` receives the read result. WriteFileAtomic publishes a uniquely owned and flushed sibling.
[[nodiscard]] bool ReadFileBytes(const std::wstring& path, std::string& bytes, unsigned long* lastError = nullptr);
[[nodiscard]] bool WriteFileAtomic(const std::wstring& path, std::string_view bytes);
} // namespace SettingsStore
