#pragma once

#include "CanvasSize.h"
#include "ChromeEvents.h"
#include "ContinuationQueue.h"
#include "ContinuationReceipt.h"
#include "EditorTool.h"
#include "ImageOutputTarget.h"
#include "OpacityInputOrder.h"
#include "WandLayerSelectionWork.h"

#include <cstddef>
#include <cstdint>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

enum class SizeCardKind : std::uint8_t;

// Complete event-time draft, shared by the card and its owned Apply input. No pointer back to a live control.
struct HostSizeDraft final
{
    SizeCardKind kind{};
    CanvasSizeDraft canvas;
    int anchor                 = 4;
    int extension              = 0;
    std::uint32_t customArgb   = 0xFFFFFFFFu;
    std::uint32_t customBefore = 0xFFFFFFFFu;
    ImageSizeDraft image;
    double newWidth  = 1920;
    double newHeight = 1080;
};

enum class HostImageOpenChoice : std::uint8_t
{
    AddLayer,
    NewProject,
    Cancel
};

enum class HostWriteFormat : std::uint8_t
{
    Project,
    Png,
    Jpeg
};

enum class HostPathAction : std::uint8_t
{
    OpenPaths,
    ImportImages,
    ImagesAsLayers,
    ImagesAsProject
};

struct HostCommandInput final
{
    int command;
    std::optional<std::uint64_t> selectionMoveOpening; // bound by the owner at admission, never geometry
};
struct HostWandLayerNewInput final
{
    Vec2 point;
    WandSettings settings;
    bool antialiased;
    SelectionMode mode = SelectionMode::New;
    std::optional<PanelWandOpening> panelOpening; // physical panel identity; source authority follows older FIFO work
};
// Same event fields and New coalescing family. The captured All Layers setting selects the distinct
// composite graph at execution; avoid a duplicate variant alternative and its wider STL dispatch tables.
using HostWandCompositeNewInput = HostWandLayerNewInput;
struct HostSelectionMoveCloseInput final
{
    std::uint64_t opening;
    bool cancel;
};
struct HostSelectionMoveClickInput final
{
    std::uint64_t opening;
    std::optional<HostWandLayerNewInput> wand; // absent means Deselect; retain the click's point/settings/AA
};
struct HostSelectionMoveHeaderInput final
{
    std::uint64_t opening;
    SelectionAction action;
    double value;
};
struct HostToolInput final
{
    EditorTool tool;
    std::optional<std::uint64_t> selectionMoveOpening;
};
struct HostShapeFinishInput final
{
    ShapeDraft draft;
    std::uint32_t foregroundArgb;
};
struct HostLayerSelectInput final
{
    Guid id;
};
struct HostLayerTargetInput final
{
    Guid id;
    bool mask;
    bool toggleMask;
};
struct HostLayerInvokeInput final
{
    Guid id;
};
struct HostLayerReorderInput final
{
    Guid source;
    Guid target;
    std::optional<Guid> parent;
    DxUi::TreeDropPlace place;
};
struct HostLayerRenameInput final
{
    Guid id;
    std::optional<std::wstring> name;
};
struct HostLayerOpacityInput final
{
    Guid id;
    double opacity;
    ChromeEditPhase phase;
    OpacityInputOrder::Stamp order{}; // producer field stream; separate from the acknowledged model opening
};
enum class HostCanvasInputKind
{
    Brush,
    Sampler,
    LassoOpening,
    LassoFinish,
    HueSample,
    SelectionPress,
    PolygonalPress,
    PolygonalKey
};
struct HostCanvasBrushInput final
{
    std::uint64_t opening; // owner-only fixed stream; no borrowed pointer or later view interpretation
    HostCanvasInputKind kind         = HostCanvasInputKind::Brush;
    std::uint64_t lassoClosingIntent = 0; // legacy close intent; PolygonalPress/Key use an opaque record identity
};
using HostSamplerInput = HostCanvasBrushInput;
struct HostWriteInput final
{
    HostWriteFormat format;
    bool saveAs = false;
    std::optional<std::wstring> path; // an already selected path, when supplied; otherwise the runner selects it
    bool requireVacantArchive = false;
};
struct HostPathsInput final
{
    std::vector<std::wstring> paths; // whole ordered batch occupies one queue entry
    HostPathAction action = HostPathAction::OpenPaths;
    std::optional<Vec2> dropPoint;
};
struct HostSizeApplyInput final
{
    HostSizeDraft draft;
    std::uint64_t invocation;                          // card lifetime, distinct from the session document serial
    std::optional<std::uint64_t> selectionMoveOpening; // eligible existing outline at event-time admission
    std::optional<std::uint32_t> extensionArgb;        // foreground/background owned through that outline close
};
struct HostPanelOkInput final
{
    std::uint64_t opening;
};
struct HostPanelCancelInput final
{
    std::uint64_t opening;
};
struct HostGradientApplyInput final
{
    std::uint64_t opening;
};
struct HostPixelMoveApplyInput final
{
    std::uint64_t opening;
};
struct HostPixelNudgeInput final
{
    Vec2 offset; // event-time Shift step; a queued press must not read newer keyboard state
};
struct HostSelectionOffsetInput final
{
    int amount; // Signed event-time header amount; positive expands, negative contracts.
};
struct HostSelectionNudgeInput final
{
    int dx;
    int dy;
};
struct HostLayerNudgeInput final
{
    Vec2 offset; // Own the layer nudge's event-time Shift step through preceding commits.
};
struct HostTransformFinishInput final
{
    Guid layer;
    std::uint64_t revision;
    bool cancel;
};
struct HostDuplicateBeginInput final
{
    Guid layer;
    std::uint64_t revision;
    std::uint64_t gesture;
};
struct HostDuplicateFinishInput final
{
    std::uint64_t gesture;
    bool cancel;
};
struct HostNewInput final
{
    std::optional<std::uint64_t> selectionMoveOpening;
};
struct HostCloseProjectInput final
{
    std::optional<std::uint64_t> selectionMoveOpening;
};
struct HostCloseWindowInput final
{
    std::optional<std::uint64_t> selectionMoveOpening;
};
struct HostEndSessionInput final
{
    std::uint64_t generation;
    std::int64_t reasons;
    std::optional<std::uint64_t> selectionMoveOpening;
};

using HostRequestInput = std::variant<HostCommandInput,
                                      HostToolInput,
                                      HostLayerSelectInput,
                                      HostLayerTargetInput,
                                      HostLayerInvokeInput,
                                      HostLayerReorderInput,
                                      HostLayerRenameInput,
                                      HostLayerOpacityInput,
                                      HostWriteInput,
                                      HostPathsInput,
                                      HostSizeApplyInput,
                                      HostPanelOkInput,
                                      HostNewInput,
                                      HostCloseProjectInput,
                                      HostCloseWindowInput,
                                      HostEndSessionInput,
                                      HostShapeFinishInput,
                                      HostGradientApplyInput,
                                      HostPixelMoveApplyInput,
                                      HostPixelNudgeInput,
                                      HostPanelCancelInput,
                                      HostTransformFinishInput,
                                      HostLayerNudgeInput,
                                      HostDuplicateBeginInput,
                                      HostDuplicateFinishInput,
                                      HostWandLayerNewInput,
                                      HostSelectionMoveCloseInput,
                                      HostSelectionMoveClickInput,
                                      HostSelectionMoveHeaderInput,
                                      HostSelectionNudgeInput,
                                      HostSelectionOffsetInput,
                                      HostCanvasBrushInput>;

static_assert(std::is_nothrow_move_constructible_v<HostRequestInput> && std::is_nothrow_move_assignable_v<HostRequestInput>);

// Owner-thread accounting, independent of pixel/job reservations. A ticket follows the request through queue,
// active work and moves. Declare the budget before its request owners so it outlives their tickets.
class HostInputBudget final
{
public:
    static constexpr std::size_t kStorageLimit = 1024 * 1024;
    static constexpr std::size_t kMaxPaths     = 256;
    static constexpr std::size_t kMaxPathUnits = 32767;

    class Reservation final
    {
    public:
        Reservation() noexcept                     = default;
        Reservation(const Reservation&)            = delete;
        Reservation& operator=(const Reservation&) = delete;
        Reservation(Reservation&& other) noexcept : _owner(std::exchange(other._owner, nullptr)), _bytes(std::exchange(other._bytes, 0))
        {
        }
        Reservation& operator=(Reservation&& other) noexcept
        {
            if (this != &other)
            {
                Reset();
                _owner = std::exchange(other._owner, nullptr);
                _bytes = std::exchange(other._bytes, 0);
            }
            return *this;
        }
        ~Reservation() noexcept
        {
            Reset();
        }

    private:
        friend class HostInputBudget;
        friend class HostRequest;
        friend class HostSelectedOutput;
        Reservation(HostInputBudget& owner, std::size_t bytes) noexcept : _owner(&owner), _bytes(bytes)
        {
        }
        [[nodiscard]] bool ReduceTo(std::size_t bytes) noexcept
        {
            if (! _owner || bytes > _bytes)
            {
                return false;
            }
            _owner->_used -= _bytes - bytes;
            _bytes = bytes;
            return true;
        }
        void Reset() noexcept
        {
            if (_owner)
            {
                _owner->_used -= _bytes;
                _owner = nullptr;
                _bytes = 0;
            }
        }
        HostInputBudget* _owner = nullptr;
        std::size_t _bytes      = 0;
    };

    HostInputBudget() noexcept                         = default;
    HostInputBudget(const HostInputBudget&)            = delete;
    HostInputBudget& operator=(const HostInputBudget&) = delete;

    [[nodiscard]] std::optional<Reservation> TryReserve(std::size_t bytes) noexcept
    {
        if (bytes > kStorageLimit - _used)
        {
            return std::nullopt;
        }
        _used += bytes;
        return Reservation(*this, bytes);
    }
    [[nodiscard]] std::size_t Used() const noexcept
    {
        return _used;
    }

private:
    std::size_t _used = 0;
};

struct HostPathsView final
{
    std::span<const std::wstring_view> paths;
    HostPathAction action;
    std::optional<Vec2> dropPoint;
};
struct HostWriteView final
{
    HostWriteFormat format;
    bool saveAs;
    std::optional<std::wstring_view> path;
};
struct HostLayerRenameView final
{
    Guid id;
    std::optional<std::wstring_view> name;
};
using HostBorrowedRequestInput = std::variant<HostPathsView, HostWriteView, HostLayerRenameView>;
static_assert(std::is_nothrow_copy_constructible_v<HostBorrowedRequestInput>);

// Shell/Win32 paths may provide only a terminated pointer. Bound the scan before constructing a length-bearing
// view; never call an unbounded string length routine as part of event admission. The caller retains the buffer.
[[nodiscard]] inline std::optional<std::wstring_view> HostBoundedPathView(const wchar_t* path) noexcept
{
    if (! path)
    {
        return std::nullopt;
    }
    for (std::size_t length = 0; length <= HostInputBudget::kMaxPathUnits; ++length)
    {
        if (path[length] == L'\0')
        {
            return std::wstring_view(path, length);
        }
    }
    return std::nullopt;
}

#if defined(ENABLE_TESTS)
enum class HostCopyFailureForTest : std::uint8_t
{
    None,
    Input,
    Receipt
};
#endif

enum class HostPathReadFailure : std::uint8_t
{
    None,
    Quota,
    Read
};

[[nodiscard]] inline bool HostAddStorageBytes(std::size_t& bytes, std::size_t count, std::size_t unit) noexcept
{
    if (unit == 0 || bytes > HostInputBudget::kStorageLimit || count > (HostInputBudget::kStorageLimit - bytes) / unit)
    {
        return false;
    }
    bytes += count * unit;
    return true;
}

// MSVC v145 reserves exact vector slots and rounds a directly constructed wchar string's capacity. Thirty-two
// extra code units cover that rounding and inline storage. Reconcile with actual capacities before publication;
// never retain an allocation exceeding the preflight charge. No owned text/container is constructed here.
[[nodiscard]] inline bool HostAddCopiedTextBytes(std::size_t& bytes, std::wstring_view value) noexcept
{
    return value.size() <= HostInputBudget::kStorageLimit / sizeof(wchar_t) && HostAddStorageBytes(bytes, value.size() + 32, sizeof(wchar_t)) &&
           HostAddStorageBytes(bytes, 64, 1);
}

[[nodiscard]] inline std::optional<std::size_t> HostBorrowedInputStorageBytes(const HostBorrowedRequestInput& input) noexcept
{
    std::size_t bytes = sizeof(HostRequestInput) + 256;
    const bool valid  = std::visit(
        [&](const auto& value) noexcept
    {
        using Input = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Input, HostPathsView>)
        {
            if (value.paths.size() > HostInputBudget::kMaxPaths || ! HostAddStorageBytes(bytes, value.paths.size(), sizeof(std::wstring)) ||
                ! HostAddStorageBytes(bytes, 64, 1))
            {
                return false;
            }
            for (const auto path : value.paths)
            {
                if (path.size() > HostInputBudget::kMaxPathUnits || ! HostAddCopiedTextBytes(bytes, path))
                {
                    return false;
                }
            }
            return true;
        }
        else if constexpr (std::is_same_v<Input, HostWriteView>)
        {
            return ! value.path || (value.path->size() <= HostInputBudget::kMaxPathUnits && HostAddCopiedTextBytes(bytes, value.path.value()));
        }
        else
        {
            // Name trimming/UTF-8 validity belongs to the document operation, not event retention.
            return ! value.name || HostAddCopiedTextBytes(bytes, value.name.value());
        }
    },
        input);
    return valid ? std::optional<std::size_t>(bytes) : std::nullopt;
}

// Charge retained capacities, not just live lengths: an almost-empty moved string/vector can retain a large
// allocation. Fixed state/receipt and 64 bytes per container conservatively cover ordinary allocation metadata;
// global allocator headroom still applies. At most 256 paths are inspected, with no allocation or pixel access.
[[nodiscard]] inline std::optional<std::size_t> HostInputStorageBytes(const HostRequestInput& input) noexcept
{
    static_assert(sizeof(HostRequestInput) + 256 <= HostInputBudget::kStorageLimit);
    if (input.valueless_by_exception())
    {
        return std::nullopt;
    }
    std::size_t bytes = sizeof(HostRequestInput) + 256;
    const auto add    = [&bytes](std::size_t count, std::size_t unit) noexcept
    {
        if (count > (HostInputBudget::kStorageLimit - bytes) / unit)
        {
            return false;
        }
        bytes += count * unit;
        return true;
    };
    const auto string = [&add](const std::wstring& value) noexcept
    { return value.capacity() < HostInputBudget::kStorageLimit / sizeof(wchar_t) && add(value.capacity() + 1, sizeof(wchar_t)) && add(64, 1); };
    const bool valid = std::visit(
        [&](const auto& value) noexcept
    {
        using Input = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Input, HostPathsInput>)
        {
            if (value.paths.size() > HostInputBudget::kMaxPaths || ! add(value.paths.capacity(), sizeof(std::wstring)) || ! add(64, 1))
            {
                return false;
            }
            for (const auto& path : value.paths)
            {
                if (path.size() > HostInputBudget::kMaxPathUnits || ! string(path))
                {
                    return false;
                }
            }
            return true;
        }
        else if constexpr (std::is_same_v<Input, HostWriteInput>)
        {
            if (value.requireVacantArchive && (value.format != HostWriteFormat::Project || ! value.path || value.path->empty()))
                return false;
            return ! value.path || (value.path->size() <= HostInputBudget::kMaxPathUnits && string(value.path.value()));
        }
        else if constexpr (std::is_same_v<Input, HostLayerRenameInput>)
        {
            return ! value.name || string(value.name.value());
        }
        else
        {
            return true;
        }
    },
        input);
    return valid ? std::optional<std::size_t>(bytes) : std::nullopt;
}

// A path selected after request admission is charged against the same host budget. Destroy its owned string
// before returning the ticket; moves release an old string before releasing its corresponding charge.
class HostSelectedOutput final
{
public:
    HostSelectedOutput(const HostSelectedOutput&)            = delete;
    HostSelectedOutput& operator=(const HostSelectedOutput&) = delete;
    HostSelectedOutput(HostSelectedOutput&&) noexcept        = default;
    HostSelectedOutput& operator=(HostSelectedOutput&& other) noexcept
    {
        if (this != &other)
        {
            _path        = std::move(other._path);
            _version     = other._version;
            _guardedFile = other._guardedFile;
            _reservation = std::move(other._reservation);
        }
        return *this;
    }
    [[nodiscard]] std::wstring_view Path() const noexcept
    {
        return _path;
    }
    [[nodiscard]] std::optional<ImageOutputVersion> Version() const noexcept
    {
        return _version;
    }
    [[nodiscard]] bool GuardedFile() const noexcept
    {
        return _guardedFile;
    }

private:
    friend class HostRequest;
#if defined(ENABLE_TESTS)
    [[nodiscard]] static std::optional<HostSelectedOutput> TryCreate(
        std::wstring_view value, HostInputBudget& budget, bool failCopyAllocationForTest, std::optional<ImageOutputVersion> version, bool guardedFile)
    {
        std::size_t bytes = sizeof(HostSelectedOutput) + 64;
        if (value.size() > HostInputBudget::kMaxPathUnits || ! HostAddCopiedTextBytes(bytes, value))
        {
            return std::nullopt;
        }
        auto reservation = budget.TryReserve(bytes);
        if (! reservation)
        {
            return std::nullopt;
        }
        std::wstring path(value);
        if (failCopyAllocationForTest)
        {
            throw std::bad_alloc{}; // new path exists, but the active request's old output remains untouched
        }
        std::size_t actualBytes = sizeof(HostSelectedOutput) + 64;
        if (path.capacity() >= HostInputBudget::kStorageLimit / sizeof(wchar_t) || ! HostAddStorageBytes(actualBytes, path.capacity() + 1, sizeof(wchar_t)) ||
            ! HostAddStorageBytes(actualBytes, 64, 1) || ! reservation.value().ReduceTo(actualBytes))
        {
            return std::nullopt;
        }
        return HostSelectedOutput(std::move(path), std::move(reservation.value()), version, guardedFile);
    }
#else
    [[nodiscard]] static std::optional<HostSelectedOutput> TryCreate(std::wstring_view value,
                                                                     HostInputBudget& budget,
                                                                     std::optional<ImageOutputVersion> version,
                                                                     bool guardedFile)
    {
        std::size_t bytes = sizeof(HostSelectedOutput) + 64;
        if (value.size() > HostInputBudget::kMaxPathUnits || ! HostAddCopiedTextBytes(bytes, value))
        {
            return std::nullopt;
        }
        auto reservation = budget.TryReserve(bytes);
        if (! reservation)
        {
            return std::nullopt;
        }
        std::wstring path(value);
        std::size_t actualBytes = sizeof(HostSelectedOutput) + 64;
        if (path.capacity() >= HostInputBudget::kStorageLimit / sizeof(wchar_t) || ! HostAddStorageBytes(actualBytes, path.capacity() + 1, sizeof(wchar_t)) ||
            ! HostAddStorageBytes(actualBytes, 64, 1) || ! reservation.value().ReduceTo(actualBytes))
        {
            return std::nullopt;
        }
        return HostSelectedOutput(std::move(path), std::move(reservation.value()), version, guardedFile);
    }
#endif
    HostSelectedOutput(std::wstring path, HostInputBudget::Reservation reservation, std::optional<ImageOutputVersion> version, bool guardedFile) noexcept
        : _reservation(std::move(reservation)),
          _path(std::move(path)),
          _version(version),
          _guardedFile(guardedFile)
    {
    }
    HostInputBudget::Reservation _reservation;
    std::wstring _path;
    std::optional<ImageOutputVersion> _version;
    bool _guardedFile = false;
};

// UI-owned input only: no pixel/session snapshot, worker state, HWND, host pointer or captured callable.
// Queue metadata supplies document serial and the shared input ordinal. The runner snapshots only when selected.
class HostRequest final
{
public:
    [[nodiscard]] static HostRequest Create(HostRequestInput input)
    {
        return HostRequest(std::move(input), ContinuationCompletion::Create());
    }
    // Host admission takes an already-owned, preflighted event payload. On refusal/allocation failure the caller
    // retains its input; no result remains Pending. Producers must bound borrowed values before copying them.
#if defined(ENABLE_TESTS)
    [[nodiscard]] static std::optional<HostRequest> TryCreate(HostRequestInput& input, HostInputBudget& budget, bool failReceiptAllocationForTest = false)
#else
    [[nodiscard]] static std::optional<HostRequest> TryCreate(HostRequestInput& input, HostInputBudget& budget)
#endif
    {
        const auto bytes = HostInputStorageBytes(input);
        if (! bytes)
        {
            return std::nullopt;
        }
        auto reservation = budget.TryReserve(bytes.value());
        if (! reservation)
        {
            return std::nullopt;
        }
#if defined(ENABLE_TESTS)
        if (failReceiptAllocationForTest)
        {
            throw std::bad_alloc{}; // receipt-allocation control after reservation, before input ownership moves
        }
#endif
        auto completion = ContinuationCompletion::Create(); // throwing here returns the ticket without moving input
        return HostRequest(std::move(input), std::move(completion), std::move(reservation.value()));
    }
#if defined(ENABLE_TESTS)
    [[nodiscard]] static std::optional<HostRequest> TryCopyPaths(std::span<const std::wstring_view> paths,
                                                                 HostPathAction action,
                                                                 std::optional<Vec2> dropPoint,
                                                                 HostInputBudget& budget,
                                                                 HostCopyFailureForTest failure = HostCopyFailureForTest::None)
    {
        return TryCopy(HostPathsView{paths, action, dropPoint}, budget, failure);
    }
#else
    [[nodiscard]] static std::optional<HostRequest> TryCopyPaths(std::span<const std::wstring_view> paths,
                                                                 HostPathAction action,
                                                                 std::optional<Vec2> dropPoint,
                                                                 HostInputBudget& budget)
    {
        return TryCopy(HostPathsView{paths, action, dropPoint}, budget);
    }
#endif
    // Query lengths before calling this factory. The immediate reader fills admitted storage while the source
    // remains alive; no reader, source pointer or temporary uncharged string batch survives admission.
    template <typename Reader>
#if defined(ENABLE_TESTS)
    [[nodiscard]] static std::optional<HostRequest> TryReadPaths(std::span<const std::size_t> lengths,
                                                                 HostPathAction action,
                                                                 std::optional<Vec2> dropPoint,
                                                                 HostInputBudget& budget,
                                                                 Reader&& reader,
                                                                 HostPathReadFailure& failure,
                                                                 HostCopyFailureForTest fault = HostCopyFailureForTest::None)
#else
    [[nodiscard]] static std::optional<HostRequest> TryReadPaths(std::span<const std::size_t> lengths,
                                                                 HostPathAction action,
                                                                 std::optional<Vec2> dropPoint,
                                                                 HostInputBudget& budget,
                                                                 Reader&& reader,
                                                                 HostPathReadFailure& failure)
#endif
    {
        static_assert(std::is_nothrow_invocable_r_v<bool, Reader&, std::size_t, std::span<wchar_t>>);
        failure           = HostPathReadFailure::Quota;
        std::size_t bytes = sizeof(HostRequestInput) + 256;
        if (lengths.size() > HostInputBudget::kMaxPaths || ! HostAddStorageBytes(bytes, lengths.size(), sizeof(std::wstring)) ||
            ! HostAddStorageBytes(bytes, 64, 1))
        {
            return std::nullopt;
        }
        for (const auto length : lengths)
        {
            if (length > HostInputBudget::kMaxPathUnits || ! HostAddStorageBytes(bytes, length + 32, sizeof(wchar_t)) || ! HostAddStorageBytes(bytes, 64, 1))
            {
                return std::nullopt;
            }
        }
        auto reservation = budget.TryReserve(bytes);
        if (! reservation)
        {
            return std::nullopt;
        }
        HostPathsInput paths{{}, action, dropPoint};
        paths.paths.reserve(lengths.size());
        for (std::size_t index = 0; index < lengths.size(); ++index)
        {
            paths.paths.emplace_back(lengths[index], L'\0');
            auto& path = paths.paths.back();
            if (! reader(index, std::span<wchar_t>(path.data(), path.size() + 1)))
            {
                failure = HostPathReadFailure::Read;
                return std::nullopt;
            }
#if defined(ENABLE_TESTS)
            if (fault == HostCopyFailureForTest::Input)
            {
                throw std::bad_alloc{};
            }
#endif
        }
        HostRequestInput input = std::move(paths);
        const auto actualBytes = HostInputStorageBytes(input);
        if (! actualBytes || ! reservation.value().ReduceTo(actualBytes.value()))
        {
            return std::nullopt;
        }
#if defined(ENABLE_TESTS)
        if (fault == HostCopyFailureForTest::Receipt)
        {
            throw std::bad_alloc{};
        }
#endif
        auto completion = ContinuationCompletion::Create();
        failure         = HostPathReadFailure::None;
        return HostRequest(std::move(input), std::move(completion), std::move(reservation.value()));
    }
#if defined(ENABLE_TESTS)
    [[nodiscard]] static std::optional<HostRequest> TryCopyWrite(HostWriteFormat format,
                                                                 bool saveAs,
                                                                 std::optional<std::wstring_view> path,
                                                                 HostInputBudget& budget,
                                                                 HostCopyFailureForTest failure = HostCopyFailureForTest::None)
    {
        return TryCopy(HostWriteView{format, saveAs, path}, budget, failure);
    }
    [[nodiscard]] static std::optional<HostRequest> TryCopyRename(Guid id,
                                                                  std::optional<std::wstring_view> name,
                                                                  HostInputBudget& budget,
                                                                  HostCopyFailureForTest failure = HostCopyFailureForTest::None)
    {
        return TryCopy(HostLayerRenameView{id, name}, budget, failure);
    }
#else
    [[nodiscard]] static std::optional<HostRequest> TryCopyWrite(HostWriteFormat format,
                                                                 bool saveAs,
                                                                 std::optional<std::wstring_view> path,
                                                                 HostInputBudget& budget)
    {
        return TryCopy(HostWriteView{format, saveAs, path}, budget);
    }
    [[nodiscard]] static std::optional<HostRequest> TryCopyRename(Guid id, std::optional<std::wstring_view> name, HostInputBudget& budget)
    {
        return TryCopy(HostLayerRenameView{id, name}, budget);
    }
#endif
    HostRequest(const HostRequest&)            = delete;
    HostRequest& operator=(const HostRequest&) = delete;
    HostRequest(HostRequest&& other) noexcept
        : _reservation(std::move(other._reservation)),
          _selectedOutput(std::move(other._selectedOutput)),
          _input(std::move(other._input)),
          _completion(std::move(other._completion)),
          _pathsDetached(std::exchange(other._pathsDetached, false))
    {
    }
    HostRequest& operator=(HostRequest&& other) noexcept
    {
        if (this != &other)
        {
            // Retire old publication before its input can release owned paths/name storage.
            (void)_completion.Publish(ContinuationOutcome::Cancelled);
            _input          = std::move(other._input);
            _selectedOutput = std::move(other._selectedOutput);
            _completion     = std::move(other._completion);
            _reservation    = std::move(other._reservation); // old input is gone before returning its charge
            _pathsDetached  = std::exchange(other._pathsDetached, false);
        }
        return *this;
    }

    [[nodiscard]] ContinuationReceipt Receipt() const noexcept
    {
        return _completion.Receipt();
    }
    [[nodiscard]] const HostRequestInput& Input() const noexcept
    {
        return _input;
    }
    [[nodiscard]] std::size_t ReservedInputBytes() const noexcept
    {
        return _reservation._bytes;
    }
    // Transfer the admitted path vector after the successful joined stage. The caller supplies an empty,
    // zero-capacity owner slot so this request never frees a previous large allocation on the transfer path.
    // The original receipt and reservation stay with this request; only the exact pending path payload can detach.
    [[nodiscard]] bool TryTakePaths(std::vector<std::wstring>& emptyDestination) noexcept
    {
        if (! emptyDestination.empty() || emptyDestination.capacity() != 0 || _pathsDetached || Receipt().Read().outcome != ContinuationOutcome::Pending)
        {
            return false;
        }
        auto* const paths = std::get_if<HostPathsInput>(&_input);
        if (! paths)
        {
            return false;
        }
        emptyDestination.swap(paths->paths);
        _pathsDetached = true;
        return true;
    }
    // Restore the detached owner only to this still-pending request and only into its empty zero-capacity slot.
    // Swapping preserves vector and string allocations; an empty batch remains distinguishable via the flag.
    [[nodiscard]] bool TryRestorePaths(std::vector<std::wstring>& source) noexcept
    {
        if (! _pathsDetached || Receipt().Read().outcome != ContinuationOutcome::Pending)
        {
            return false;
        }
        auto* const paths = std::get_if<HostPathsInput>(&_input);
        if (! paths || ! paths->paths.empty() || paths->paths.capacity() != 0)
        {
            return false;
        }
        paths->paths.swap(source);
        _pathsDetached = false;
        return true;
    }
    // Selection is an active-stage operation. On refusal or allocation failure preserve the old output; the
    // replacement's reservation must coexist with it. The returned view is borrowed only while this owner lives.
#if defined(ENABLE_TESTS)
    [[nodiscard]] bool TrySelectOutput(std::wstring_view path,
                                       HostInputBudget& budget,
                                       bool failCopyAllocationForTest            = false,
                                       std::optional<ImageOutputVersion> version = {},
                                       bool guardedFile                          = false)
    {
        if (_reservation._owner != &budget || Receipt().Read().outcome != ContinuationOutcome::Pending)
        {
            return false;
        }
        auto output = HostSelectedOutput::TryCreate(path, budget, failCopyAllocationForTest, version, guardedFile);
        if (! output)
        {
            return false;
        }
        _selectedOutput = std::move(output);
        return true;
    }
#else
    [[nodiscard]] bool TrySelectOutput(std::wstring_view path,
                                       HostInputBudget& budget,
                                       std::optional<ImageOutputVersion> version = {},
                                       bool guardedFile                          = false)
    {
        if (_reservation._owner != &budget || Receipt().Read().outcome != ContinuationOutcome::Pending)
        {
            return false;
        }
        auto output = HostSelectedOutput::TryCreate(path, budget, version, guardedFile);
        if (! output)
        {
            return false;
        }
        _selectedOutput = std::move(output);
        return true;
    }
#endif
    [[nodiscard]] std::optional<std::wstring_view> SelectedOutputPath() const noexcept
    {
        return _selectedOutput ? std::optional<std::wstring_view>(_selectedOutput.value().Path()) : std::nullopt;
    }
    [[nodiscard]] std::optional<ImageOutputVersion> SelectedOutputVersion() const noexcept
    {
        return _selectedOutput ? _selectedOutput->Version() : std::nullopt;
    }
    [[nodiscard]] bool SelectedOutputIsGuardedFile() const noexcept
    {
        return _selectedOutput && _selectedOutput->GuardedFile();
    }
    [[nodiscard]] bool Finish(ContinuationOutcome outcome, std::int32_t error = 0) noexcept
    {
        return _completion.Publish(outcome, error);
    }
    void Retire(ContinuationRetirement retirement) noexcept
    {
        (void)Finish(retirement == ContinuationRetirement::Stale ? ContinuationOutcome::Stale : ContinuationOutcome::Cancelled);
    }

private:
#if defined(ENABLE_TESTS)
    [[nodiscard]] static std::optional<HostRequest> TryCopy(const HostBorrowedRequestInput& borrowed, HostInputBudget& budget, HostCopyFailureForTest failure)
#else
    [[nodiscard]] static std::optional<HostRequest> TryCopy(const HostBorrowedRequestInput& borrowed, HostInputBudget& budget)
#endif
    {
        const auto bytes = HostBorrowedInputStorageBytes(borrowed);
        if (! bytes)
        {
            return std::nullopt;
        }
        auto reservation = budget.TryReserve(bytes.value());
        if (! reservation)
        {
            return std::nullopt;
        }
        HostRequestInput input = std::visit(
#if defined(ENABLE_TESTS)
            [failure](const auto& value) -> HostRequestInput
#else
            [](const auto& value) -> HostRequestInput
#endif
        {
            using Input = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<Input, HostPathsView>)
            {
                HostPathsInput owned{{}, value.action, value.dropPoint};
                owned.paths.reserve(value.paths.size());
                for (const auto path : value.paths)
                {
                    owned.paths.emplace_back(path);
#if defined(ENABLE_TESTS)
                    if (failure == HostCopyFailureForTest::Input)
                    {
                        throw std::bad_alloc{}; // exercise retirement with a partially copied ordered batch
                    }
#endif
                }
                return owned;
            }
            else if constexpr (std::is_same_v<Input, HostWriteView>)
            {
                return HostWriteInput{value.format, value.saveAs, value.path ? std::optional<std::wstring>(value.path.value()) : std::nullopt};
            }
            else
            {
                return HostLayerRenameInput{value.id, value.name ? std::optional<std::wstring>(value.name.value()) : std::nullopt};
            }
        },
            borrowed);
#if defined(ENABLE_TESTS)
        if (failure == HostCopyFailureForTest::Input)
        {
            throw std::bad_alloc{};
        }
#endif
        const auto actualBytes = HostInputStorageBytes(input);
        if (! actualBytes || ! reservation.value().ReduceTo(actualBytes.value()))
        {
            return std::nullopt;
        }
#if defined(ENABLE_TESTS)
        if (failure == HostCopyFailureForTest::Receipt)
        {
            throw std::bad_alloc{};
        }
#endif
        auto completion = ContinuationCompletion::Create();
        return HostRequest(std::move(input), std::move(completion), std::move(reservation.value()));
    }
    // Destruction publishes first, then releases the owned input, and only then returns its charge.
    HostInputBudget::Reservation _reservation;

    std::optional<HostSelectedOutput> _selectedOutput;
    HostRequestInput _input;
    HostRequest(HostRequestInput ownedInput, ContinuationCompletion completion, HostInputBudget::Reservation reservation = {}) noexcept
        : _reservation(std::move(reservation)),
          _input(std::move(ownedInput)),
          _completion(std::move(completion))
    {
    }
    ContinuationCompletion _completion;
    bool _pathsDetached = false;
};

static_assert(sizeof(HostRequest) <= sizeof(HostRequestInput) + 256);
