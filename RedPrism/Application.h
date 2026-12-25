#pragma once

#include "HostHueInput.h"
#include "HostLassoInput.h"
#include "PolygonalDrawingJob.h"
#include "SelectionCursorRequests.h"
#include "SelectionHitWork.h"
#include "SelectionOutlineGestureMemory.h"
#include "SelectionOutlineGestureState.h"

#include "BrushCompute.h"
#include "CanvasRenderer.h"
#include "CanvasSize.h"
#include "CanvasViewport.h"
#include "ChromeEvents.h"
#include "ClipboardFingerprint.h"
#include "ClipboardTransfer.h"
#include "CloneReadbackState.h"
#include "ColorEditWork.h"
#include "CommandBindings.h"
#include "CommittedDisplayController.h"
#include "ContinuationRequests.h"
#include "Crop.h"
#include "Document.h"
#include "EditorTool.h"
#include "GpuWork.h"
#include "HistoryWork.h"
#include "ImageImportHistory.h"
#include "ImageImportWork.h"
#include "JobActivity.h"
#include "Jobs.h"
#include "LayerCopyWork.h"
#include "LayerMetadataWork.h"
#include "LayerRowsWork.h"
#include "MaskEditWork.h"
#include "OwnerWorkMultiplexer.h"
#include "PathClassificationRead.h"
#include "PathClassificationWork.h"
#include "PathReadWait.h"
#include "PointerInputStream.h"
#include "PreviewMailbox.h"
#include "ProjectStore.h"
#include "Prompts.h"
#include "RasterEditWork.h"
#include "Renderer.h"
#include "RetryWaitQueue.h"
#include "SamplerState.h"
#include "SelectionOutlineDisplayController.h"
#include "SelectionOutlineWork.h"
#include "SettingsStore.h"
#include "ShapeEditWork.h"
#include "StrokeOpeningWork.h"
#include "TransformEdit.h"
#include "TransformOverlay.h"
#include "UtilityReadbackAdmission.h"
#include "UtilityReadbackOwnerService.h"

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>
#include <windows.h>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/resource.h>
#pragma warning(pop)

class ChromeHost;
class PreparedLayerRows;
struct UiBenchmarkState;
struct HostFrameState;
class UiCancellationObservation;
#if defined(ENABLE_TESTS)
struct ApplicationShutdownTestProbe;
struct ApplicationProcessingTestProbe;
struct ColorWorkTestGate;
struct UtilityWorkTestGate;
struct CloneReadbackTestGate;
struct SizingWorkTestGate;
#endif
struct FinalPublicationCallbacks;
struct SizeFinalPublicationWork;
#if defined(ENABLE_TESTS)
struct HistoryRestoreTestGate;
struct HistoryResidencyTestGate;
struct LayerRowsTestGate;
struct SelectionCommandTestGate;
struct SelectionOffsetTestGate;
struct LayerMetadataTestGate;
struct SelectionNudgeTestGate;
struct SelectionMoveCloseTestGate;
struct WandLayerHostTestGate;
struct FileWorkTestGate;
struct ProjectSaveTestGate;
struct ProjectOpenTestGate;
struct ImageImportTestGate;
struct RasterEditTestGate;
struct ShapeWorkTestGate;
struct MaskWorkTestGate;
struct LayerCopyWorkTestGate;
struct TransformWorkTestGate;
struct GradientWorkTestGate;
struct PixelMoveWorkTestGate;
struct ExportWorkTestGate;
struct EndSessionWriteTestGate;
#endif
class WorkerWriteCompletion;
struct TransformInspectorState;
enum class SizeCardKind : std::uint8_t;
namespace DxUi
{
struct PointerEvent;
}

// Application*.cpp self-test diagnostics (Application.cpp): prints to the debugger and, when the parent redirected
// it, to stderr.
void SelfTestFailure(const wchar_t* message) noexcept;
inline void SelfTestFailure(const std::wstring& message) noexcept
{
    SelfTestFailure(message.c_str());
}

// A solid premultiplied BGRA raster, and a painted layer added on top as one Import Image history entry then made
// active (Application.cpp): shared by the self-tests that need a real pixel layer to act on.
[[nodiscard]] Raster SolidRaster(int width, int height, std::uint32_t argb);
Guid InsertPaintedLayer(DocumentSession& session, const wchar_t* name, int width, int height, Vec2 origin, double rotation, std::uint32_t argb);

// The chrome's events (ChromeEvents) land on the handlers below, marked `override`.
class Application final : public ChromeEvents,
                          private CommittedDisplayClient,
                          private SelectionOutlineDisplayClient,
                          private LassoDraftDisplayClient,
                          private Renderer::SelectionOutlineFrameSource
{
public:
    Application(HINSTANCE instance,
                bool forceWarp,
                const wchar_t* screenshotPath,
                uint32_t screenshotDpi,
                const wchar_t* demo  = nullptr,
                const wchar_t* bench = nullptr) noexcept;
    ~Application();

    Application(const Application&)            = delete;
    Application& operator=(const Application&) = delete;
    Application(Application&&)                 = delete;
    Application& operator=(Application&&)      = delete;

    int Run(int showCommand) noexcept;
    int RunSelfTest() noexcept;
    static int RunStandaloneSelectionOutlineGpuHostSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneSelectionOutlineParitySelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneSelectionOutlineOwnerCapacitySelfTest(HINSTANCE instance) noexcept;
    static int RunSelectionOutlineTimingSelfTest(HINSTANCE instance) noexcept;
    static int RunOpacityClosureGuardSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneShutdownSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneHistoryResidencyShutdownSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneHistoryResidencyStartupSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneResponsiveStartupSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneResponsiveSelectionStartupSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneSamplerShutdownSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneSamplerMemorySelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneColorDisplayShutdownSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneColorDisplayAdmissionSelfTest(HINSTANCE instance) noexcept;
    static int RunStandalonePanelWandFollowthroughSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneScalarSelectionClosureSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneCanvasLifetimeShutdownSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneCloneReadbackShutdownSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneMergeReadbackSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneClipboardMergedShutdownSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneCloneLayerSourceShutdownSelfTest(HINSTANCE instance) noexcept;
    static int RunStandalonePreparedLayerRowsGroupSelectionSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneProcessingSelfTest(HINSTANCE instance) noexcept;
    static int RunStandalonePathReadContinuationSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneLiveShutdownSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneCommittedDisplaySelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneLassoDraftDisplaySelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneLassoHostInputSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneSelectionPressGestureSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneCtrlPixelPressSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneSizeFinalPublicationSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneDisplayOpeningRetirementSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneSelectionPressShutdownSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneRectanglePressSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneEllipsePressSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneMarqueeModesSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneSelectionCursorSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneFreehandPressSelfTest(HINSTANCE instance) noexcept;
    static int RunStandalonePolygonalPressSelfTest(HINSTANCE instance) noexcept;
    static int RunStandalonePolygonalDispatcherSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneClipboardContentionSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneMarqueePressSelfTest(HINSTANCE instance, LassoKind kind) noexcept;
    static int RunStandaloneUiCancellationCanvasSelfTest(HINSTANCE instance) noexcept;
    static int RunStandalonePendingDisplaySelfTest(HINSTANCE instance) noexcept;
    static int RunStandalonePendingRasterDisplaySelfTest(HINSTANCE instance) noexcept;
    static int RunStandalonePendingDisplayTransportSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneStrokeFinishSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneWarpFinishSelfTest(HINSTANCE instance) noexcept;
    static int RunWarpLiveHostSelfTest(HINSTANCE instance) noexcept;
    static int RunWarpLiveFaultSelfTest(HINSTANCE instance) noexcept;
    static int RunWarpLiveInputSelfTest(HINSTANCE instance) noexcept;
    static int RunWarpLiveTargetsSelfTest(HINSTANCE instance) noexcept;
    static int RunWarpLiveAdmissionSelfTest(HINSTANCE instance) noexcept;
    static int RunWarpLiveStaleSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneStrokeSampleSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneStrokeSampleFaultSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneStrokeSampleInputSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneStrokeSampleAdmissionSelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneStrokeSampleParitySelfTest(HINSTANCE instance) noexcept;
    static int RunStandaloneLeaseShutdownSelfTest(HINSTANCE instance) noexcept;
    static int RunStandalonePreparedLayerRowsBoundarySelfTest(HINSTANCE instance) noexcept;
    static int RunStandalonePreparedLayerRowsInteractionSelfTest(HINSTANCE instance) noexcept;
    static int RunStandalonePreparedLayerRowsRetrySelfTest(HINSTANCE instance) noexcept;
    static int RunStandalonePreparedLayerRowsEditSelfTest(HINSTANCE instance) noexcept;
    static int RunStandalonePreparedLayerRowsAccessibilitySelfTest(HINSTANCE instance) noexcept;
    static int RunStandalonePreparedLayerRowsCapacitySelfTest(HINSTANCE instance) noexcept;
    static int RunStandalonePreparedLayerRowsNotificationSelfTest(HINSTANCE instance) noexcept;
    static int RunStandalonePreparedLayerRowsIdentitySelfTest(HINSTANCE instance) noexcept;
    // `--bench brush`: the legacy 4K stroke benchmark on this device; prints BRUSH BENCH lines to stdout.
    int RunBenchmark() noexcept;
    [[nodiscard]] HRESULT InitializeProcessing() noexcept;
    [[nodiscard]] HRESULT InitializeRecordedCommandsOwner() noexcept;
    [[nodiscard]] bool OpenCommandLinePaths(std::span<const std::wstring_view> paths) noexcept;
    void Shutdown() noexcept;
    // Settings (Specs/Core/Core_Settings.md): the file to read, watch and write; empty for a run without one.
    void UseSettings(std::wstring path,
                     const AppSettings& settings,
                     std::optional<FileOutputTarget> acceptedTarget,
                     std::optional<FileOutputTarget> deferredLegacy = {}) noexcept;

private:
#if defined(ENABLE_TESTS)
    [[nodiscard]] bool EnableSelectionOutlineForTest(bool allowHidden = true) noexcept;
#endif
    [[nodiscard]] bool DescribeSelectionOutlineOwner(SelectionOutlineDisplayDescriptor&) noexcept override;
    void SelectionOutlineChangedOwner() noexcept override;
    void SelectionOutlineFailedOwner(SelectionOutlineDisplayKey, HRESULT) noexcept override;
    [[nodiscard]] Renderer::SelectionOutlineFrame BorrowSelectionOutlineFrameOwner(float, float, float, float) noexcept override;
    void SyncPreparedSelectionOutlineOwner(const SelectionDisplayValue*) noexcept;
    void SyncLassoOverlay() noexcept;
    class LassoOpeningJob;
    class LassoFinishJob;
    [[nodiscard]] bool LassoInputCurrentOwner(std::uint64_t opening) const noexcept;
    void CancelLassoInputOwner(std::uint64_t opening, ContinuationOutcome outcome) noexcept;
    [[nodiscard]] bool ReplayLassoInputOwner() noexcept;
    [[nodiscard]] bool QueueLassoOpeningOwner(Vec2 pixel, SelectionMode mode, bool marquee) noexcept;
    [[nodiscard]] bool QueueLassoFinishOwner(bool antialiased) noexcept;
    [[nodiscard]] std::uint64_t NextLassoSampleOrdinalOwner() noexcept;
    void RecordLassoInputOwner(HostLassoInput::Admission admission) noexcept;
    void RecordLassoPolygonPressOwner(Vec2 point, bool nearFirst, bool doubleClick, bool antialiased) noexcept;

    [[nodiscard]] HRESULT StartLassoOpening(std::uint64_t opening) noexcept;
    [[nodiscard]] HRESULT StartLassoFinish(std::uint64_t opening) noexcept;

    class LassoDisplayTestOpeningJob;
#if defined(ENABLE_TESTS)
    [[nodiscard]] bool EnableLassoDraftDisplayForTest() noexcept;
#endif
    void SyncPreparedLassoDraftOwner() noexcept;
    [[nodiscard]] bool DescribeLassoDraftOwner(LassoDraftDisplayDescriptor&) noexcept override;
    void LassoDraftChangedOwner() noexcept override;
    void LassoDraftFailedOwner(LassoDraftDisplayKey, HRESULT) noexcept override;
    [[nodiscard]] Renderer::LassoDraftFrame BorrowLassoDraftFrameOwner(float, float, float, float) noexcept override;

#if defined(ENABLE_TESTS)
    [[nodiscard]] bool EnableCommittedDisplayForTest(bool allowHidden = true) noexcept;
#endif
    [[nodiscard]] bool DescribeCommittedDisplayOwner(CommittedDisplayDescriptor& descriptor) noexcept override;
    void CommittedDisplayPublishedOwner(RecordedDisplayGraph* graph) noexcept override;
    void CommittedDisplayFailedOwner(CommittedDisplayKey key, HRESULT failure) noexcept override;
    [[nodiscard]] HRESULT CurrentCommittedDisplayFailureOwner() const noexcept;
// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4626 5027)
    struct PendingDisplayClient final : CommittedDisplayClient
    {
        explicit PendingDisplayClient(Application& owner) noexcept : _owner(owner)
        {
        }
        Application& _owner;
        bool DescribeCommittedDisplayOwner(CommittedDisplayDescriptor& descriptor) noexcept override;
        void CommittedDisplayPublishedOwner(RecordedDisplayGraph* graph) noexcept override;
        void CommittedDisplayFailedOwner(CommittedDisplayKey key, HRESULT failure) noexcept override;
    };
#pragma warning(pop)

    static constexpr wchar_t kWindowClassName[]    = L"RedPrism.Window";
    static constexpr UINT_PTR kScreenshotTimerId   = 1;
    static constexpr UINT_PTR kJobIndicatorTimerId = 8;
    static LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept;
    static void RequestFrameThunk(void* context) noexcept;
    static void DispatchMessageThunk(void* context, void* message) noexcept;
    int RunJobShutdownSelfTest() noexcept;
    static void JobNoticeThunk(void* context, JobNotice notice) noexcept;
    void SyncJobActivity(std::uint64_t nowQpc) noexcept;
    void OnJobIndicatorTimer() noexcept;
    int RunJobActivitySelfTest() noexcept;
    int RunUiBenchmark() noexcept;
    int RunLayerRowsBenchmark() noexcept;
    HRESULT InitializeUiBenchmark() noexcept;
    bool ValidateUiBenchmarkDisplayAuthority() noexcept;
    void AdvanceUiBenchmark() noexcept;
    void ExecuteUiBenchmarkStep() noexcept;
    void PrepareUiBenchmarkStep() noexcept;
    void FailUiBenchmark(const char* reason) noexcept;
    int RunUiCancellationDispatchSelfTest() noexcept;
    const char* UiCancellationOperationName() const noexcept;
    [[nodiscard]] HRESULT PrepareUiCancellationObservation() noexcept;
    JobExecutionObserver UiCancellationObserver() noexcept;
    HANDLE UiCancellationWakeHandle() const noexcept;
    void DisarmUiCancellationTimer() noexcept;
    bool UiCancellationOwnersSettled() const noexcept;
    void PrepareUiCancellationStep() noexcept;
    void ExecuteUiCancellationStep() noexcept;
    void AdvanceUiCancellationBenchmark() noexcept;
    void FinishUiCancellationTrial(const char* outcome, bool measured) noexcept;
    [[nodiscard]] bool UiCancellationRefusalReady() const noexcept;
    void FinishUiCancellationRefusal() noexcept;
    void AdvanceUiCancellationTrial() noexcept;
    void NoteUiCancellationApplyReceipt(std::uint64_t opening, ContinuationReceipt receipt) noexcept;
    void NoteUiCancellationCommitAdmitted(JobTicket original, std::uint64_t opening) noexcept;
    std::int64_t BeginUiCancellationStop(JobTicket original) noexcept;
    void NoteUiCancellationToken(JobTicket original, bool accepted, std::int64_t begin) noexcept;
    void NoteUiCancellationReceipt(std::uint64_t opening, ContinuationReceipt receipt) noexcept;
    void BeginUiCancellationKey(UINT message, WPARAM key, LPARAM flags) noexcept;
    void EndUiCancellationKey() noexcept;
    void NoteUiCancellationKeyUp(UINT message, WPARAM key) noexcept;
    bool OnUiCancellationTimer(std::uintptr_t timer) noexcept;
    bool UiCancellationSourceSelected(RecordedDisplayGraph* graph, const CanvasDocument* direct) const noexcept;
    bool UiCancellationOriginalStateCurrent() const noexcept;
    void NoteUiCancellationPresentation(bool sourceSelected) noexcept;
    static constexpr UINT kUiBenchmarkMessage     = WM_APP + 10;
    static constexpr UINT_PTR kUiBenchmarkTimerId = 9;

    HRESULT RegisterWindowClass() noexcept;
    HRESULT CreateMainWindow(bool visible) noexcept;
    HRESULT RegisterDisplayPowerNotification(HWND window) noexcept;
    HRESULT InitializeRenderer() noexcept;
    HRESULT InitializeChrome() noexcept;
    HRESULT InitializeDocument() noexcept;
    // ApplicationSettings.cpp: the settings file, its event-driven reload on the UI thread, the theme and the C14
    // gates.
    void ApplySettings(const AppSettings& settings) noexcept;
    void RefreshTheme() noexcept;
    bool StartSettingsWatch() noexcept;
    void StopSettingsWatch() noexcept;
    void ReloadSettingsIfChanged() noexcept;
    void SaveSettings() noexcept;
    int RunProductHardeningSelfTest() noexcept;
    static constexpr UINT kSettingsChangedMessage = WM_APP + 2;
    // The chrome mirrors the session (RF-1001): SyncChrome after anything that may have changed it, each region
    // writing only what changed; SyncView after a pan or a zoom, which changes only the status bar's zoom and what the
    // overlay draws over the canvas.
    void SyncChrome() noexcept;
    void SyncView() noexcept;
    void SyncStatus() noexcept;
    [[nodiscard]] TransformInspectorState TransformInspector() const;
    // The Move tool's box in view pixels (nullopt when it is not shown), and the box and snap guides on the overlay.
    [[nodiscard]] std::optional<TransformOverlayGeometry> TransformBox() const;
    void SyncTransformOverlay() noexcept;
    // The selection outline and the lasso draft over the canvas; `shown` null keeps the selection shown last.
    void SyncSelectionOverlay(const SelectionDisplayValue* shown) noexcept;
    [[nodiscard]] bool AdoptPreparedSelectionOutlineOwner(PreparedSelectionOutline outline, PreparedSelectionOutline::Loops& retired) noexcept;
    [[nodiscard]] float ChromeDpi() const noexcept;
#if defined(ENABLE_TESTS)
    [[nodiscard]] bool InitializePreparedDisplayOwner(bool allowHidden) noexcept;
    [[nodiscard]] bool InitializeResponsiveSourcesOwner(bool allowHidden, bool includeSelection = false) noexcept;
#endif
    void DocumentChanged() noexcept;
    void BindCompositionDevice() noexcept;
    void CloseMainWindow() noexcept;
    bool WaitUntilMessage(DWORD timeout = INFINITE) noexcept;
    bool WaitForFrameLatency() noexcept;
    void CheckDeviceAdapter() noexcept;
    // The frame loop (Rendering_Composition.md "Failures"): one frame with device-loss recovery, the canvas failure
    // notice, the stop that asks to close through the save prompt, surfaces dropped while unseen, the exit code.
    void RenderFrame() noexcept;
    [[nodiscard]] const CanvasDocument* DirectDisplayDocumentForFrame() const;
    void InvalidateFrame() noexcept;
    void ReportCanvasFailure(HRESULT failure) noexcept;
    void OnFrameLoopFailure(HRESULT failure) noexcept;
    [[nodiscard]] HostFrameState ReadHostFrameState() const noexcept;
    void UpdateWindowCloaked(bool cloaked) noexcept;
    void ReleaseSurfacesWhileUnseen() noexcept;
    [[nodiscard]] int ExitCode(int quitCode) const noexcept;
    int RunRenderingSelfTest() noexcept;
    void OnPointer(UINT message, WPARAM wParam, LPARAM lParam) noexcept;
    // The pointer's one interaction (RF-904, `_drag` below): a press on the canvas with nothing in flight begins the
    // one its tool (or Space) picks; the moves and the release go to the interaction in flight whatever the tool or
    // Space say by then; the pointer leaving the window without a capture, or lost to a dialog, a menu or another
    // app (Specs/UI/UI_Windowing.md "Pointer loss"), ends it without a release.
    enum class PointerEnd : std::uint8_t
    {
        Left, // the pointer left the window and no capture holds it: a drag ends as its release would
        Lost, // capture, focus or activation went elsewhere: a Move-tool drag goes back and a shape draft drops
    };
    void PressCanvas(const DxUi::PointerEvent& event, UINT message, Vec2 view, POINT client) noexcept;
    [[nodiscard]] bool DragPointer(const DxUi::PointerEvent& event, Vec2 view) noexcept;
    void HoverCanvas(const DxUi::PointerEvent& event, Vec2 view, bool inHole) noexcept;
    void EndPointerDrag(PointerEnd end) noexcept;
    [[nodiscard]] bool PointerBusy() const noexcept;
    struct CanvasBrushContext final
    {
        std::uint64_t documentSerial;
        Guid target;
        EditorTool tool;
        BrushKind kind;
        BrushSettings settings;
        bool mask;
        bool maskWhite;
        std::optional<SamplerColorDependency> sampledColor;
        GradientSettings gradient;
        std::uint32_t foreground = 0xFF000000u;
        std::uint32_t background = 0xFFFFFFFFu;
        ShapeKind shape          = ShapeKind::Rectangle;
        double cornerRadius      = 0;
        std::optional<Vec2> cloneOffset;
        bool cloneAllLayers     = false;
        SpotHealingMode healing = SpotHealingMode::ContentAware;
        SmearMode smear         = SmearMode::Liquify; // mode captured at physical Down, never reread from a later header
    };
    struct CanvasBrushSample final
    {
        Vec2 point; // document coordinates at physical event time, including moves after a view change
        unsigned int modifiers;
        bool alt             = false;
        bool keepShapeOnLoss = false;
    };
    using CanvasBrushInput = PointerInputStream<CanvasBrushContext, CanvasBrushSample, 512>;
    [[nodiscard]] bool CanDeferCanvasBrush() const noexcept;
    [[nodiscard]] bool RouteDeferredCanvasPan(const DxUi::PointerEvent& event, UINT message) noexcept;
    [[nodiscard]] EditorTool CapturedCanvasTool() const noexcept;
    [[nodiscard]] bool QueueCanvasBrush(const DxUi::PointerEvent& event, Vec2 view) noexcept;
    void RecordCanvasBrush(const DxUi::PointerEvent& event, Vec2 view) noexcept;
    void LoseCanvasBrush(bool keepShape = false) noexcept;
    void SealCanvasBrushForBoundary() noexcept;
    [[nodiscard]] bool CanvasBrushSealedStrokePending() const noexcept;
    [[nodiscard]] bool CancelCanvasBrush(bool physicalOnly = false) noexcept;
    void ReplayCanvasBrush() noexcept;
    void RetireCanvasBrush(ContinuationOutcome outcome, std::uint64_t opening) noexcept;
    void BeginBrushStrokeAt(
        Vec2 pixel, unsigned int modifiers, BrushKind kind, const CanvasBrushContext* captured = nullptr, const Raster* cloneComposite = nullptr) noexcept;
    class StrokeFinishJob;
// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4626 5027)
    class StrokeFinishSource final : public OwnerWorkPump
    {
    public:
        explicit StrokeFinishSource(Application& owner) noexcept : _owner(owner)
        {
        }
        [[nodiscard]] bool Start() noexcept;
        [[nodiscard]] bool HasPending() const noexcept override;
        [[nodiscard]] bool HasReady() const noexcept override;
        void Pump() noexcept override;
        void DeviceChangedOwner() noexcept;
        void PrepareDeviceReplacementOwner() noexcept;
        void CloseAfterWorkers() noexcept;

    private:
        Application& _owner;
        bool _attached = false;
    };
#pragma warning(pop)

    [[nodiscard]] HRESULT StartStrokeFinish(std::uint64_t opening) noexcept;
    [[nodiscard]] HRESULT StartWarpFinish(std::uint64_t opening) noexcept;
    [[nodiscard]] HRESULT StartWarpLive(std::uint64_t opening) noexcept;
    [[nodiscard]] HRESULT StartStrokeSamples(std::uint64_t opening) noexcept;
    [[nodiscard]] HRESULT StartStrokeProcessing(std::uint64_t opening, bool processingSamples, bool warpReplay = false, bool warpLive = false) noexcept;
    void PrepareStrokeFinishJoinedShutdownOwner() noexcept;
    StrokeFinishJob* _strokeFinishCurrent = nullptr;
#if defined(ENABLE_TESTS)
    std::shared_ptr<struct StrokeFinishTestGate> _strokeFinishTestGate;
#endif
    bool _asyncStrokeFinishEnabled  = false;
    bool _asyncStrokeSamplesEnabled = false;
    bool _asyncWarpLiveEnabled      = false; // ordinary activation requires actual lifecycle and G1 qualification
    class StrokeOpeningJob;
    [[nodiscard]] HRESULT StartStrokeOpening(std::uint64_t opening) noexcept;
    void BeginPreparedBrushStrokeAt(Vec2 point, unsigned int modifiers) noexcept;
    int RunStrokeOpeningHostSelfTest() noexcept;
    int RunSealedStrokeHostSelfTest() noexcept;
    int RunSealedCloneHostSelfTest() noexcept;
#if defined(ENABLE_TESTS)
    std::shared_ptr<struct StrokeOpeningTestGate> _strokeOpeningTestGate;
#endif
    class CloneReadbackJob;
    class CloneLayerSourceJob;
    [[nodiscard]] HRESULT StartCloneReadback(std::uint64_t opening) noexcept;
    [[nodiscard]] HRESULT StartCloneLayerSource(std::uint64_t opening) noexcept;
    int RunCloneLayerSourceSelfTest() noexcept;
    int RunCloneLayerSourceCaptureFailureSelfTest() noexcept;
    int RunCloneReadbackSelfTest() noexcept;
    int RunCloneInputPolicySelfTest() noexcept;
    std::unique_ptr<CloneReadbackState, CloneReadbackState::Retire> _canvasCloneSample;
#if defined(ENABLE_TESTS)
    std::shared_ptr<CloneReadbackTestGate> _cloneReadbackTestGate;
#endif
    void ContinueBrushStrokeAt(Vec2 pixel) noexcept;
    int RunCanvasBrushOpacitySelfTest() noexcept;
    int RunCanvasBrushCancellationSelfTest() noexcept;
    int RunCanvasBrushPaletteSelfTest() noexcept;
    int RunCanvasBrushCompetingSelfTest() noexcept;
    int RunCanvasBrushBoundarySelfTest() noexcept;
    int RunCanvasBrushMaskPaletteExtensionSelfTest() noexcept;
    int RunCanvasBrushLifetimeCancelSelfTest() noexcept;
    int RunCanvasBrushLifetimeAcceptedSelfTest() noexcept;
    int RunCanvasBrushLifetimeModalSelfTest() noexcept;
    int RunCanvasBrushLifetimeAuthoritySelfTest() noexcept;
    int RunCanvasBrushLifetimeWindowSelfTest() noexcept;
    CanvasBrushInput _canvasBrushInput;
    CanvasBrushSample _canvasBrushLastSample{};
    ContinuationReceipt _canvasBrushReceipt;
    std::uint64_t _canvasBrushOpening          = 0;
    std::uint64_t _canvasBrushCancelledOpening = 0;
    std::optional<std::uint64_t> _canvasBrushSessionOpening;
    bool _canvasBrushReplayed               = false;
    std::uint32_t _canvasResolvedForeground = 0xFF000000u;
    // A key, a command or a header button ended what a `Drag` drags: the drag ends with it.
    template <class Drag> void DropDrag() noexcept
    {
        if (std::holds_alternative<Drag>(_drag))
        {
            _drag = PointerDrag{};
        }
    }
    void OnCommand(int command) noexcept override;
    [[nodiscard]] static bool SkipsTransformSettle(int command) noexcept;
    void OnTool(EditorTool tool) noexcept;
    // The chrome's layers panel, color picker and layout events (next to InitializeChrome).
    void OnLayerSelected(Guid id) noexcept override;
    // RF-907: the layers panel's Mask badge and the Layer menu target a layer's mask or its pixels (legacy
    // selectLayerTarget); `toggleMask` (a Shift press on the badge) also turns the mask off or on.
    void TargetLayer(Guid id, bool mask, bool toggleMask) noexcept;
    void OnLayerExpanded(Guid id, bool expanded) noexcept override;
    void OnLayerReordered(Guid source, Guid target, std::optional<Guid> parent, DxUi::TreeDropPlace place) noexcept override;
    void OnPickerColor(PickerTarget target, ChromeEditPhase phase, uint32_t argb) noexcept override;
    void OnChromeLayout() noexcept override;
    // Move tool (C8, Specs/Document/Document_Tools.md): header actions, pointer drags, cursor and the demo document.
    void OnTransformAction(TransformAction action, double value) noexcept override;
    void ChangeTransform(const std::function<void(LayerTransform&)>& update) noexcept;
    void BeginTransformDrag(Vec2 view, UINT modifiers) noexcept;
    void ContinueTransformDrag(Vec2 view, UINT modifiers) noexcept;
    void EndTransformDrag() noexcept;
    void ApplyTransformDragGeometry(const TransformDrag& drag, Vec2 pixel, UINT modifiers, bool alt) noexcept;
    [[nodiscard]] bool StartDuplicateGesture(const TransformDrag& drag, Vec2 pixel, UINT modifiers, bool alt) noexcept;
    [[nodiscard]] bool FinishDuplicateGesture(bool cancel) noexcept;
    void PublishDuplicateGesture() noexcept;
    void CompleteDuplicateGestureInput(ContinuationOutcome outcome) noexcept;
    // What a Move-tool press picks: the session's part of the rule (the pending edit, the active layer and whether it
    // can transform alone, the group box, auto-select), then the pointer's (RF-1002: the cursor keeps one rule per
    // `_cursorRevision`, as building it walks every layer).
    struct TransformPressRule
    {
        bool document   = false;
        bool picks      = false; // no pending edit: a press may pick another layer
        bool autoSelect = false;
        std::optional<Guid> active;
        bool group = false; // the selected layers or the active folder transform together
        std::optional<LayerTransform> groupBox;
        std::optional<LayerTransform> activeBox; // the active layer's box, when it can transform alone
    };
    [[nodiscard]] TransformPressRule CurrentTransformPressRule() const;
    [[nodiscard]] std::optional<std::pair<Guid, bool>> TransformPressLayer(const TransformPressRule& rule, Vec2 pixel, bool control) const;
    [[nodiscard]] std::optional<std::pair<Guid, bool>> TransformPressLayer(Vec2 pixel, bool control) const
    {
        return TransformPressLayer(CurrentTransformPressRule(), pixel, control);
    }
    // The top-most visible pixel layer at a document point.
    [[nodiscard]] std::optional<Guid> LayerUnderPointer(Vec2 pixel) const;
    [[nodiscard]] bool ApplyCanvasCursor() noexcept;
    // The canvas's cursor at a client point (RF-1002): nullopt off the canvas (the chrome decides); a null id hides
    // the cursor (the brush tip is the cursor). The parts that depend on the pixel under the pointer are decided once
    // per pointer position and session state: WM_SETCURSOR comes with every pointer message.
    [[nodiscard]] std::optional<LPCWSTR> CanvasCursorAt(POINT client) noexcept;
    [[nodiscard]] bool CursorPressesLayer(Vec2 pixel, bool control) noexcept;
    [[nodiscard]] bool CursorOverSelection(Vec2 pixel) noexcept;
    class SelectionCursorJob;
    [[nodiscard]] bool PreparedCursorOverSelection(Vec2 pixel) noexcept;
    void StartSelectionCursorOwner() noexcept;
    void InvalidateSelectionCursorOwner() noexcept;
    void ApplyDemo() noexcept;
    // Selection tools (C9, Specs/Document/Document_Tools.md): header actions, pointer rules, keys and the wand's
    // composite sample. Outline and draft changes touch chrome only; the canvas never re-composites for them.
    void OnSelectionAction(SelectionAction action, double value) noexcept override;
    void SelectionPress(Vec2 view, UINT modifiers, POINT client) noexcept;
    // Private qualification route. Complete cached bounds and remaining physical branches gate activation.
    [[nodiscard]] bool QueueSelectionPressOwner(Vec2 pixel, UINT modifiers) noexcept;
    [[nodiscard]] bool RouteSelectionPressOwner(const DxUi::PointerEvent&, UINT message) noexcept;
    void LoseSelectionPressOwner() noexcept;
    void PumpSelectionPressOwner() noexcept;
    [[nodiscard]] bool AddPixelFinalAdmissionOwner(SelectionOutlineGestureMemory&, std::uint64_t& cpu, std::uint64_t& gpu) const noexcept;
    class FinalPublicationJob;
    static std::unique_ptr<Job> MakePixelFinalForWork(void*, SelectionOutlineGestureState&, SelectionPixelFinalWork);
    static std::unique_ptr<Job> MakeSizeFinalForWork(void*, FinalPublicationCallbacks, SizeFinalPublicationWork&&);
    void PumpFinalPublicationOwner() noexcept;
    [[nodiscard]] bool FinalPublicationPendingOwner() const noexcept;
    [[nodiscard]] bool FinalPublicationReadyOwner() const noexcept;
    bool _selectionPixelFinalPublicationEnabled   = false;
    FinalPublicationJob* _finalPublicationCurrent = nullptr;
    void SelectionPressEventOwner(SelectionOutlineGestureState::Event) noexcept;
    [[nodiscard]] HRESULT StartSelectionPressGesture(std::uint64_t opening) noexcept;

    HostSelectionPressInput _selectionPressInput;
    std::optional<SelectionOutlineGestureState> _selectionPressState;
    std::optional<HistoryWorkStamp> _selectionPressStamp;
    ContinuationReceipt _selectionPressReceipt;
    std::uint64_t _selectionPressOpening           = 0;
    std::uint64_t _selectionPressMovePresentations = 0;
    bool _selectionPressTestEnabled                = false;

    // Selected full physical dispatcher candidate. Stable journal outlives every parent/receipt/token.
    bool _polygonalPressTestEnabled  = false;
    bool _polygonalPixelPressEnabled = false; // Complete pixel admission/typed lineage opt-in; ordinary activation remains gated.
    HostPolygonalInputJournal _polygonalPressInput;
    std::optional<SelectionOutlineGestureState> _polygonalPressState;
    std::optional<HistoryWorkStamp> _polygonalPressStamp;
    HostPolygonalInputJournal::Sample _polygonalPressLast;
    ContinuationReceipt _polygonalPressLastReceipt;
    std::uint64_t _polygonalPressFamily = 0, _polygonalPressRecord = 0, _polygonalPressDownOrdinal = 0;
    std::uint64_t _polygonalPressParents = 0;
    bool _polygonalPressLeftDown = false, _polygonalPressFailed = false, _polygonalPressStopping = false;
    ContinuationReceipt::Result _polygonalPressFailure{HostOutcome::Failed, E_ABORT};
    [[nodiscard]] bool QueuePolygonalPressOwner(const DxUi::PointerEvent&, UINT message, Vec2 view, POINT client) noexcept;
    [[nodiscard]] bool RoutePolygonalPressOwner(const DxUi::PointerEvent&, UINT message, POINT client) noexcept;
    [[nodiscard]] bool QueuePolygonalKeyOwner(HostPolygonalInputJournal::Action) noexcept;
    [[nodiscard]] HostPolygonalInputJournal::Sample PolygonalPhysicalSample(const DxUi::PointerEvent&,
                                                                            Vec2 view,
                                                                            std::uint64_t ordinal,
                                                                            bool doubleClick = false) const noexcept;
    [[nodiscard]] std::optional<std::uint64_t> QueuePolygonalRecordOwner(HostCanvasInputKind, std::uint64_t record) noexcept;
    [[nodiscard]] HRESULT PreparePolygonalRecordOwner(std::uint64_t ordinal) noexcept;
    [[nodiscard]] HRESULT StartPolygonalPressOwner(std::uint64_t family) noexcept;
    [[nodiscard]] HRESULT StartPolygonalConditionalOwner(std::uint64_t family) noexcept;
    [[nodiscard]] HRESULT StopPolygonalPressForHost() noexcept;
    [[nodiscard]] bool PolygonalPressMayReplay(std::uint64_t ordinal) const noexcept;
    [[nodiscard]] bool PolygonalPressMayFinish(std::uint64_t ordinal, bool cancelled) const noexcept;
    [[nodiscard]] bool AdmitPolygonalPressTerminal(std::uint64_t ordinal, bool cancelled) noexcept;
    void PolygonalPressEventOwner(SelectionOutlineGestureState::Event) noexcept;
    void PumpPolygonalPressOwner() noexcept;
    void LosePolygonalPressOwner() noexcept;
    void RetirePolygonalPressOwner() noexcept;

    // Selected private qualification route; ordinary activation retains the P1 gates.
    bool _polygonalDrawingTestEnabled       = false;
    bool _polygonalDrawingAntialiased       = true;
    bool _polygonalStopForHost              = false;
    std::uint64_t _polygonalTerminalOrdinal = 0;
    std::optional<PolygonalDrawingState> _polygonalDrawing;
    std::optional<HistoryWorkStamp> _polygonalStamp;
    [[nodiscard]] bool PolygonalInputOwner(std::uint64_t opening) const noexcept;
    [[nodiscard]] bool PolygonalHostInputSupported(const HostRequestInput& input) const noexcept;
    [[nodiscard]] bool PolygonalHostInputStops(const HostRequestInput& input) const noexcept;
    [[nodiscard]] HRESULT StartPolygonalDrawing(std::uint64_t opening) noexcept;
    [[nodiscard]] HRESULT StartPolygonalTerminal(std::uint64_t opening) noexcept;
    [[nodiscard]] HRESULT StartPolygonalHostCancel() noexcept;
    void PumpPolygonalDrawing() noexcept;
    void PolygonalDrawingEvent(PolygonalDrawingState::Event) noexcept;
    [[nodiscard]] bool PolygonalMayReplay(std::uint64_t ordinal) const noexcept;
    [[nodiscard]] bool PolygonalMayFinish(std::uint64_t ordinal, std::uint64_t intent, bool cancelled) const noexcept;
    void PolygonalPressResolved(std::uint64_t ordinal, std::uint64_t intent, bool closes) noexcept;

    [[nodiscard]] bool SelectionPointerMove(Vec2 view, UINT modifiers) noexcept;
    void SelectionRelease(Vec2 view) noexcept;
    void EndSelectionInteraction(bool keepDraft) noexcept;
    void UpdateSelectionModifiers() noexcept;
    void SelectionChanged() noexcept;
    void RunMagicWand(Vec2 pixel, SelectionMode mode) noexcept;
    [[nodiscard]] std::optional<Raster> WandComposite() noexcept;
    // Pixel edits (C9b, Specs/Document/Document_Tools.md): the Edit menu's fills, clear, invert and clipboard,
    // Ctrl-drag and Ctrl-arrow pixel moves (shown through the stroke preview), Ctrl+T on a selection, the Delete
    // key and masks from the selection. A copy mirrors to the system clipboard as PNG and DIB; Paste brings another
    // app's image in when the system clipboard changed since that copy.
    void BeginPixelDrag(Vec2 pixel, bool duplicate) noexcept;
    void DragPixels(Vec2 pixel, bool constrain) noexcept;
    void FinishPixelDrag() noexcept;
    void CancelPixelDrag() noexcept;

    class ClipboardCopyJob;
    class ClipboardMergedJob;
    [[nodiscard]] HRESULT StartClipboardCopy(bool cut) noexcept;
    [[nodiscard]] HRESULT StartClipboardMerged() noexcept;
    class ClipboardPasteProbeJob;
    class ClipboardPasteJob;
    [[nodiscard]] HRESULT StartClipboardPaste() noexcept;
    class ClipboardPrefillJob;
    void StartClipboardPrefill() noexcept;
    void CancelClipboardPrefill() noexcept;
    int RunClipboardPrefillSelfTest() noexcept;
    int RunClipboardDelayedSelfTest() noexcept;
    int RunClipboardFaultSelfTest() noexcept;
    int RunClipboardEndSessionSelfTest() noexcept;
    [[nodiscard]] HRESULT SubmitClipboardPaste(HistoryWorkStamp stamp,
                                               ImageImportAuthority authority,
                                               ClipboardTransfer::Inspection inspection,
                                               bool privatePreference,
                                               ClipboardReceipt::Key key,
                                               std::optional<ClipboardFingerprint::Binding> binding,
                                               unsigned int attempts) noexcept;

    // Color adjustments and filters (C12, ApplicationAdjust.cpp): the Image and Filter menus, the adjustment panel's
    // actions, adjustment layers edited over the composite beneath them, and the eyedroppers on the canvas.
    bool BeginColorEdit(int command) noexcept;
    void AddAdjustmentLayer(int command) noexcept;
    void EditActiveAdjustment() noexcept;
    void OpenAdjustmentEditor() noexcept;
    class AdjustmentOpeningJob;
    [[nodiscard]] HRESULT StartAdjustmentOpening() noexcept;
    int RunAdjustmentOpeningSelfTest() noexcept;
    void ApplyColorEdit() noexcept;
    using HostOutcome = ContinuationOutcome;
    class ColorCommitJob;
    class AdjustmentClosureJob;
    class ColorDismissalJob;
    [[nodiscard]] HostOutcome StartColorCancellation(std::uint64_t ordinal) noexcept;
    void CompleteColorDismissal(
        HistoryWorkStamp stamp, bool current, JobResult completion, PreparedColorDismissal* publication, std::int32_t captureError) noexcept;
    int RunColorCancellationSelfTest() noexcept;
    [[nodiscard]] HostOutcome StartColorCommit(std::uint64_t ordinal) noexcept;
    [[nodiscard]] HostOutcome StartAdjustmentClosure(std::uint64_t ordinal, bool commit) noexcept;
    void CompleteAdjustmentClosure(
        HistoryWorkStamp stamp, bool current, JobResult completion, PreparedAdjustmentClosure* publication, std::int32_t captureError) noexcept;
    [[nodiscard]] bool ColorCommitBusy() const noexcept
    {
        return _colorCommitStamp.has_value();
    }
    [[nodiscard]] bool ColorCancelPending() const noexcept
    {
        const auto& panel = _session.PendingColorEdit();
        return _pendingCancelOpening && panel && _pendingCancelOpening.value() == panel->openingSequence &&
               _pendingCancelDocumentSerial == _session.DocumentSerial() && _pendingCancelReceipt.Read().outcome == HostOutcome::Pending;
    }
    [[nodiscard]] bool ColorControlsFrozen() const noexcept
    {
        const auto& panel = _session.PendingColorEdit();
        return _hueInput.Busy() || ColorCommitBusy() || PanelWandBusyOwner() ||
               (_pendingPanelOpening && panel && _pendingPanelOpening.value() == panel->openingSequence) || ColorCancelPending();
    }
    void CancelColorCommit() noexcept;
    void CompleteColorCommit(HistoryWorkStamp stamp,
                             std::uint64_t opening,
                             ColorEditJobResult& result,
                             JobResult completion,
                             PreparedColorEdit* publication = nullptr,
                             std::int32_t captureError      = 0) noexcept;
    int RunColorCommitSelfTest() noexcept;
    int RunAdjustmentClosureSelfTest() noexcept;
    using HostRequestQueue = ContinuationQueue<HostRequest>;
// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4623 4625 4626)
    struct CanvasLifetimePreflight final
    {
        HostRequestQueue::Entry entry;
        std::uint64_t brushOpening;
        ContinuationReceipt brushReceipt;
        bool presenting = false;
        bool save       = false;
        ContinuationReceipt::Result interrupted{HostOutcome::Pending, 0};
    };
#pragma warning(pop)

    static bool CanvasLifetimeInput(const HostRequestInput& input) noexcept;
    [[nodiscard]] bool CanvasLifetimeCurrent() const noexcept;
    void RunCanvasLifetimePreflight() noexcept;
    void FinishCanvasLifetimePreflight(ContinuationReceipt::Result result) noexcept;
// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4626 5027)
    class ContinuationAction final : public UiAction
    {
    public:
        explicit ContinuationAction(Application& owner) noexcept : _owner(owner)
        {
        }
        void Run() noexcept override;

    private:
        Application& _owner;
    };
#pragma warning(pop)

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
    class HistoryResidencySource final : public OwnerWorkPump
    {
    public:
        explicit HistoryResidencySource(Application& owner) noexcept : _owner(owner)
        {
        }
        [[nodiscard]] bool Start() noexcept;
        void StopNotifications() noexcept;
        void CloseAfterWorkers() noexcept;
        void RetryDeferred() noexcept;
        [[nodiscard]] bool HasPending() const noexcept override;
        [[nodiscard]] bool HasReady() const noexcept override;
        void Pump() noexcept override;

    private:
        Application& _owner;
        Raster::ResidencySubscription _subscription;
        std::atomic<bool> _ready{false};
        bool _enabled  = false;
        bool _attached = false;
        bool _deferred = false;
    };
#pragma warning(pop)

    struct LayerRowsKey final
    {
        std::uint64_t documentSerial   = 0;
        std::uint64_t generation       = 0;
        std::uint64_t collapseRevision = 0;
        std::optional<DocumentReadAuthority> authority;
        const void* root                                                  = nullptr; // descriptor only; capture follows successful original admission
        [[nodiscard]] bool operator==(const LayerRowsKey&) const noexcept = default;
    };
// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4626 5027)
    class LayerRowsSource final : public OwnerWorkPump
    {
    public:
        explicit LayerRowsSource(Application& owner) noexcept : _owner(owner)
        {
        }
        [[nodiscard]] bool Start() noexcept;
        void StopNotifications() noexcept;
        void CloseAfterWorkers() noexcept;
        void Request() noexcept;
        [[nodiscard]] bool HasPending() const noexcept override
        {
            return HasReady();
        }
        [[nodiscard]] bool HasReady() const noexcept override
        {
            return _enabled && _ready;
        }
        void Pump() noexcept override;

    private:
        Application& _owner;
        bool _enabled  = false;
        bool _attached = false;
        bool _ready    = false;
    };
#pragma warning(pop)

    class LayerRowsJob;
    [[nodiscard]] LayerRowsKey CurrentLayerRowsKey() const noexcept;
    [[nodiscard]] bool EnablePreparedLayerRows() noexcept;
    void SyncPreparedLayerRows() noexcept;
    void ClearPreparedLayerRows() noexcept;
    void ReportLayerRowsFailure() noexcept;
    void RetryPreparedLayerRows() noexcept;
    int RunPreparedLayerRowsSelfTest() noexcept;
    class HistoryResidencyJob;
    [[nodiscard]] bool CanStartHistoryResidencyMaintenance() const noexcept;
    [[nodiscard]] HRESULT StartHistoryResidencyMaintenance() noexcept;
    int RunHistoryResidencySelfTest() noexcept;
    [[nodiscard]] bool InitializeHostContinuations() noexcept;
    [[nodiscard]] ContinuationReceipt QueuePanelCommit(std::uint64_t opening) noexcept;
    [[nodiscard]] ContinuationReceipt QueuePanelCancel(std::uint64_t opening) noexcept;
    [[nodiscard]] ContinuationReceipt QueueSelectionMoveClose(bool cancel) noexcept;
    [[nodiscard]] ContinuationReceipt QueueSelectionMoveClick(std::optional<HostWandLayerNewInput> wand) noexcept;
    [[nodiscard]] ContinuationReceipt QueueSelectionMoveHeader(SelectionAction action, double value) noexcept;
    [[nodiscard]] static bool SelectionMoveHeaderAction(SelectionAction action) noexcept;
    [[nodiscard]] bool CanQueueSelectionMoveClick(const HostWandLayerNewInput* wand = nullptr) const noexcept;
    [[nodiscard]] bool CanQueueSelectionSizeOutline() const noexcept;
    [[nodiscard]] bool CanQueueSelectionLifecycleOutline() const noexcept;
    [[nodiscard]] bool SelectionLifecycleOutlineCurrent() const noexcept;
    [[nodiscard]] static std::optional<std::uint64_t> SelectionLifecycleRequestOpening(const HostRequestInput& input) noexcept;
    enum class SelectionMoveClosePolicy : std::uint8_t
    {
        Preserve,
        End,
        Cancel
    };
    [[nodiscard]] SelectionMoveClosePolicy SelectionMovePolicy(const HostRequestInput& input) const noexcept;
    [[nodiscard]] static std::optional<std::uint64_t> SelectionMoveRequestOpening(const HostRequestInput& input) noexcept;
    [[nodiscard]] static bool SelectionMoveEndCommand(int command) noexcept;
    [[nodiscard]] ContinuationReceipt QueueHostInput(HostRequestInput input) noexcept;
    [[nodiscard]] ContinuationReceipt QueueHostRequest(HostRequest request) noexcept;
    [[nodiscard]] ContinuationReceipt QueueHostPaths(std::span<const std::wstring_view> paths, HostPathAction action, std::optional<Vec2> point = {}) noexcept;
    [[nodiscard]] ContinuationReceipt QueueHostWrite(HostWriteFormat format, bool saveAs) noexcept;
    void ReportHostAdmission(const ContinuationReceipt& receipt) noexcept;
    void RunHostContinuation() noexcept;
    void FinishHostContinuation(ContinuationReceipt::Result result) noexcept;
    // Every asynchronous history finisher calls this after apply/drop and HistoryWork::Finish.
    void ResumeHostHistory(HistoryWorkStamp stamp, HostOutcome outcome, std::int32_t error) noexcept;
    void CancelHostContinuations(bool preserveSealedStroke = false) noexcept;
    void StopHostContinuations() noexcept;
    static void RetireHostContinuation(HostRequestQueue::Entry&& entry, ContinuationRetirement reason) noexcept;
    int RunHostContinuationSelfTest() noexcept;
    int RunHostFlowSelfTest() noexcept;
    class PathClassificationJob;
    [[nodiscard]] HRESULT StartPathClassification(const HostPathsInput& input) noexcept;
    [[nodiscard]] bool HostPathIsProject(std::size_t index) const noexcept;
    int RunPathClassificationSelfTest() noexcept;
    class ProjectOpenJob;
    [[nodiscard]] HRESULT StartProjectOpen(const std::wstring& path) noexcept;
    [[nodiscard]] HRESULT SubmitProjectOpen(HistoryWorkStamp stamp,
                                            std::uint64_t generation,
                                            std::wstring path,
                                            std::optional<ProjectLoadLimits> limits) noexcept;
    int RunProjectOpenSelfTest() noexcept;
    [[nodiscard]] Prompts::Answer AskDiscardChanges() noexcept;
    [[nodiscard]] HRESULT SelectHostOutput(HostWriteFormat format, bool saveAs) noexcept;
    [[nodiscard]] HRESULT SelectHostOutput(HostRequest& request, HostWriteFormat format, bool saveAs) noexcept;
    [[nodiscard]] HRESULT WriteHostOutput(HostWriteFormat format) noexcept;
    class ProjectSaveJob;
    [[nodiscard]] HRESULT StartProjectSave() noexcept;
    int RunProjectSaveSelfTest() noexcept;
    class ExportReadbackJob;
    [[nodiscard]] HRESULT StartExportReadback(HostWriteFormat format) noexcept;
    int RunExportReadbackSelfTest() noexcept;
    [[nodiscard]] bool ExecuteHostInput() noexcept;
    class ImageImportJob;
    [[nodiscard]] HRESULT StartImageImport(std::span<const std::wstring_view> paths, bool newProject, std::optional<Vec2> center) noexcept;
    [[nodiscard]] HRESULT SubmitImageImport(HistoryWorkStamp stamp,
                                            std::uint64_t generation,
                                            std::vector<std::wstring> paths,
                                            std::optional<std::vector<ImageImportFilePlan>> files,
                                            bool newProject,
                                            std::optional<Vec2> center) noexcept;
    int RunImageImportSelfTest() noexcept;
    int RunImageImportResidencySelfTest(std::span<const std::wstring_view> paths) noexcept;
    int RunImageWrapperResidencySelfTest(unsigned int kind) noexcept;
    class ColorPreviewJob;
    class ColorHistogramJob;
    class ColorFailureAction;
    class MergeReadbackJob;
    class MergePlanProbeJob;
    struct MergeProbePayload;
    [[nodiscard]] HRESULT StartMergeReadback() noexcept;
    [[nodiscard]] HRESULT StartPreparedMergeReadback(HistoryWorkStamp stamp, std::uint64_t generation, std::shared_ptr<MergeProbePayload> source) noexcept;
    void FinishMergeWork(HistoryWorkStamp stamp, HostOutcome outcome, std::int32_t error, bool budgetRefusal = false) noexcept;
    [[nodiscard]] HRESULT PrepareUtilityDevice(HRESULT reason) noexcept;
    [[nodiscard]] HRESULT PrepareRecordedUtilityAdmission(const CanvasDocument& source,
                                                          std::uint64_t additionalCpuBytes,
                                                          UtilityReadbackAdmission::Envelope& envelope,
                                                          GpuResidencyReservation& reservation) noexcept;
    int RunUtilityReadbackSelfTest() noexcept;
    void RefreshColorJobs() noexcept;
    void ConfigureColorLookupPreview(ColorEditJobInput& input) const;
    void SyncColorLookupPreview() noexcept;
    void CancelColorJobs() noexcept;
    void LaunchColorPreview() noexcept;
    [[nodiscard]] std::int32_t OfferColorPreview() noexcept;
    struct ColorPreviewRequest final
    {
        std::uint64_t documentSerial = 0;
        std::uint64_t opening        = 0;
        std::uint64_t sequence       = 0;
        std::uint64_t generation     = 0;
        bool lookupOnly              = false;
        bool lookupPreview           = false;
    };
    [[nodiscard]] std::int32_t SubmitColorPreview(PreviewMailbox<ColorPreviewRequest>::Launch launch) noexcept;
    [[nodiscard]] std::int32_t SubmitColorHistogram() noexcept;
    void QueueColorFailure() noexcept;
    int RunColorJobsSelfTest() noexcept;
    int RunColorDisplayHostSelfTest() noexcept;
    void CancelColorEdit(bool cancelQueued = true) noexcept;
#if defined(ENABLE_TESTS)
    void CancelColorEditForTest() noexcept;
#endif
    void OnAdjustAction(AdjustAction action, double value) noexcept override;
    void OnCurveChanged(std::vector<CurvePoint> points) noexcept override;
    void OnBandChanged(int index, double degrees) noexcept override;
    void OnAdjustColor(ChromeEditPhase phase, uint32_t argb, bool highlights) noexcept;
    void SyncAdjustPanel() noexcept;
    // The panel's live DxUi controls (review fixes wave 1b, RF-1107): typed decimals, the Gradient Map picker's
    // lifetime, the spectrum's handle strip and the drawn editors in the UI Automation tree.
    int RunAdjustSelfTest() noexcept;
    int RunAdjustBusySelfTest() noexcept;
    // ApplicationSize.cpp (C16, Specs/UI/UI_ApplicationChrome.md "Size cards"): the New Canvas, Canvas Size and
    // Image Size cards edit a draft the Application owns; Apply resizes as one entry.
    [[nodiscard]] bool SizeCardOpen() const noexcept;
    void OpenSizeCard(SizeCardKind kind) noexcept;
    void CancelSizeCard() noexcept;
    void ApplySizeCard(std::optional<std::uint32_t> extensionArgb = std::nullopt) noexcept;
    void OnSizeAction(SizeAction action, double value) noexcept override;
    void OnSizeColor(ChromeEditPhase phase, uint32_t argb) noexcept;
    void SyncSizeCard() noexcept;
    int RunSizeSelfTest() noexcept;
    int RunSizingWorkSelfTest() noexcept;
    class SizingJob;
    class DocumentLifecycleJob;
    [[nodiscard]] static std::optional<std::array<int, 2>> NewCanvasDimensions(const HostSizeDraft& draft) noexcept;
    [[nodiscard]] HRESULT StartDocumentLifecycle(std::optional<std::array<int, 2>> dimensions, std::optional<std::uint64_t> invocation = {}) noexcept;
    int RunDocumentLifecycleSelfTest() noexcept;
    int RunDocumentLifecycleRefusalSelfTest() noexcept;
    int RunDocumentLifecycleCloseSelfTest() noexcept;
    class SelectionCommandJob;
    class InverseSelectionJob;
    class SelectionOffsetJob;
    int RunSelectionOffsetHostSelfTest() noexcept;
    int RunSelectionOffsetFailureSelfTest() noexcept;
    int RunSelectionOffsetFailureForAmountSelfTest(int amount) noexcept;
    int RunSelectionOffsetLargeOutputSelfTest() noexcept;
    class LayerMetadataJob;
    enum class OpacityAcknowledgement : std::uint8_t
    {
        Preview,
        Commit,
        Cancel,
        Close
    };
    struct OpacityMetadataContext final
    {
        std::uint64_t opening;
        OpacityInputOrder::Stamp order;
        OpacityAcknowledgement action;
    };
    void ExecuteLayerOpacityInput(const HostLayerOpacityInput& request) noexcept;
    [[nodiscard]] bool NewerOpacityInputPending(Guid target, OpacityInputOrder::Stamp order) const noexcept;
    [[nodiscard]] HRESULT StartOpacityClosure() noexcept;
    void AcknowledgeOpacityMetadata(Guid target, double value, OpacityMetadataContext context) noexcept;
    enum class OpacityMetadataIntent : std::uint8_t
    {
        Recorded,
        Preview,
        TypedCommit,
    };
    int RunLayerMetadataSelfTest() noexcept;
    int RunLayerOpacityHostSelfTest() noexcept;
    int RunLayerOpacityContextsSelfTest() noexcept;
#if defined(ENABLE_TESTS)
    bool OpenOpacityEditForTest(double value) noexcept;
    [[nodiscard]] bool MetadataAccountingSettledForTest() noexcept;
#endif
    [[nodiscard]] HRESULT StartLayerMetadata(LayerMetadataKind kind,
                                             Guid target,
                                             std::wstring_view name                        = {},
                                             double opacity                                = 1.0,
                                             LayerBlendMode blendMode                      = LayerBlendMode::Normal,
                                             OpacityMetadataIntent intent                  = OpacityMetadataIntent::Recorded,
                                             std::optional<double> opening                 = {},
                                             std::optional<OpacityMetadataContext> context = {}) noexcept;
    class SelectionNudgeJob;
    [[nodiscard]] HRESULT StartSelectionNudge(int dx, int dy) noexcept;
    int RunSelectionNudgeSelfTest() noexcept;
    int RunSelectionNudgeFaultSelfTest() noexcept;
    int RunSelectionSizeOutlineLiteralSelfTest() noexcept;
    int RunSelectionSizeOutlineFaultSelfTest() noexcept;
    int RunSelectionNewCanvasLiteralSelfTest() noexcept;
    int RunSelectionNewCanvasFaultSelfTest() noexcept;
    int RunSelectionCloseProjectLiteralSelfTest() noexcept;
    int RunSelectionCloseProjectFaultSelfTest() noexcept;
    int RunSelectionLifecycleOutlineLiteralSelfTest() noexcept;
    int RunSelectionLifecycleOutlineFaultSelfTest() noexcept;
    [[nodiscard]] HRESULT StartSelectionCommand(SelectionCommandKind kind) noexcept;
    int RunSelectionCommandSelfTest() noexcept;
    [[nodiscard]] HRESULT StartInverseSelection() noexcept;
    [[nodiscard]] HRESULT StartSelectionOffset(int amount) noexcept;
    int RunInverseSelectionHostSelfTest() noexcept;
    int RunInverseSelectionFailureSelfTest() noexcept;
    class SelectionMoveCloseJob;
    [[nodiscard]] HRESULT StartSelectionMoveClose(std::uint64_t opening, bool cancel) noexcept;
    int RunSelectionMoveCloseSelfTest() noexcept;
    int RunSelectionMoveCallerSelfTest() noexcept;
    int RunSelectionMoveFollowupSelfTest() noexcept;
    int RunSelectionMoveHeaderSelfTest() noexcept;
    class WandLayerHostJob;
    [[nodiscard]] HRESULT StartWandLayerSelection(const HostWandLayerNewInput& input) noexcept;
    [[nodiscard]] HRESULT StartLoadedLayerSelection(bool mask) noexcept;
    [[nodiscard]] HRESULT StartLayerSelection(const HostWandLayerNewInput& input, LayerSelectionSource source) noexcept;
    int RunWandLayerHostSelfTest() noexcept;
    int RunPanelWandHostSelfTest() noexcept;
    int RunPanelWandLifecycleSelfTest() noexcept;
    [[nodiscard]] bool PanelWandBusyOwner() const noexcept;
    class WandCompositeHostJob;
    [[nodiscard]] HRESULT StartWandCompositeSelection(const HostWandCompositeNewInput& input) noexcept;
    int RunWandCompositeHostSelfTest() noexcept;
    [[nodiscard]] bool RunSamplerIntentHostSelfTest() noexcept;
    int RunSamplerHostSelfTest() noexcept;
    int RunSamplerCallerSelfTest() noexcept;
    [[nodiscard]] bool CanQueueSampler(bool paletteInput = false) const noexcept;
    [[nodiscard]] bool CanChangePaletteDuringSampling() const noexcept;
    class HueReadbackHostJob;
    [[nodiscard]] HRESULT StartHueReadbackOwner(std::uint64_t opening) noexcept;
    [[nodiscard]] bool HueInputCurrentOwner(std::uint64_t opening) const noexcept;
    void CompleteHueReadbackOwner(std::uint64_t opening, HistoryWorkStamp stamp, JobResult result, std::optional<double> hue) noexcept;
    void CancelHueReadbackOwner() noexcept;
    [[nodiscard]] bool ReplayHueInputOwner() noexcept;
    void DropHueInputOwner(std::uint64_t opening) noexcept;
    [[nodiscard]] bool QueueHuePressOwner(Vec2 pixel, double viewX, HostHueInput::Purpose purpose, HueSampleMode mode) noexcept;
    void RecordHueMoveOwner(std::uint64_t opening, double viewX, bool adjustsHue) noexcept;
    void SealHueInputOwner(std::uint64_t opening, bool lost) noexcept;
    void SealHueForBoundaryOwner(std::uint64_t ordinal) noexcept;
    HostHueInput _hueInput;
    std::uint64_t _hueInputOpening    = 0;
    std::uint64_t _huePanelSequence   = 0;
    std::uint64_t _hueAcquiredOpening = 0;
    std::optional<JobTicket> _hueReadbackTicket;
    std::optional<HistoryWorkStamp> _hueReadbackStamp;
    bool _hueReadbackEnabled  = false;
    bool _hueCloseAfterPrefix = false; // Clock exhaustion drains accepted input before exact caller-owned drop.
#if defined(ENABLE_TESTS)
    std::shared_ptr<ColorWorkTestGate> _hueReadbackTestGate; // Original descriptor owns the optional harness gate.
    std::uint32_t* _hueCapturesForTest = nullptr;            // Borrowed owner-only, cleared before the fixture exits.
#endif
    int RunHueReadbackHostSelfTest() noexcept;
    class SamplerHostJob;
#if defined(ENABLE_TESTS)
    HANDLE _samplerAcknowledgedForTest           = nullptr; // Owner-only borrowed harness event, cleared before its owner exits.
    std::uint32_t* _samplerSourceCapturesForTest = nullptr; // Borrowed owner-only counter; never read by a worker.
#endif
    [[nodiscard]] SamplerOpening* FindSamplerOpening(std::uint64_t opening) noexcept;
    [[nodiscard]] const SamplerOpening* FindSamplerOpening(std::uint64_t opening) const noexcept;
    void SweepSamplerOpenings() noexcept;
    [[nodiscard]] std::optional<std::uint64_t> BeginSamplerOpening(Vec2 pixel) noexcept;
    void RecordSamplerPoint(std::uint64_t opening, Vec2 pixel) noexcept;
    void SealSamplerOpening(std::uint64_t opening) noexcept;
    void SealSamplerForBoundary() noexcept;
    void ReplaySamplerOpening(std::uint64_t opening) noexcept;
    [[nodiscard]] HRESULT StartSamplerReadback(std::uint64_t opening) noexcept;
    void AdvanceSamplerReadback() noexcept;
    void CancelSamplerReadback() noexcept;
    void RetireSamplerOpening(std::uint64_t opening) noexcept;
    void PublishSamplerPoint(std::uint64_t opening, const SamplerIntentPoint& point, std::optional<std::uint32_t> opaqueArgb) noexcept;
    [[nodiscard]] std::optional<SamplerColorDependency> CaptureSamplerColorDependency() noexcept;
    [[nodiscard]] std::uint32_t ResolveSamplerColor(const SamplerColorDependency& dependency) const noexcept;
    void ReleaseSamplerColorDependency(const SamplerColorDependency& dependency) noexcept;
    class HistoryRestoreJob;
    [[nodiscard]] HRESULT StartHistoryRestore(bool redo) noexcept;
    int RunHistoryRestoreSelfTest() noexcept;
    [[nodiscard]] HRESULT StartSizing(std::variant<CanvasSizeOptions, ImageSizeOptions> options) noexcept;
    class RasterEditJob;
    class ShapeJob;
    class MaskJob;
    [[nodiscard]] HRESULT StartMask(bool revealing) noexcept;
    int RunMaskWorkSelfTest() noexcept;
    enum class TransformWorkKind : std::uint8_t
    {
        OpenFloating,
        Commit,
        Cancel,
        OpenDuplicate
    };
    class TransformJob;
    struct TransformRestoreOwner;
    [[nodiscard]] HRESULT StartTransformWork(TransformWorkKind kind) noexcept;
    void RetireTransformRestore() noexcept;
    [[nodiscard]] bool RestoreTransformOpening() noexcept;
    void ExecuteLayerNudge(Vec2 offset) noexcept;
    int RunTransformWorkSelfTest() noexcept;
    int RunTransformShapeRedrawSelfTest() noexcept;
    int RunDuplicateGestureSelfTest() noexcept;
    int RunTransformPolicySelfTest() noexcept;
    struct TransformPreviewRequest final
    {
        std::uint64_t opening = 0, revision = 0, generation = 0;
    };
    class TransformPreviewJob;
    void RefreshTransformPreviewJobs() noexcept;
    void CancelTransformPreviewJobs() noexcept;
    void LaunchTransformPreview() noexcept;
    [[nodiscard]] HRESULT SubmitTransformPreview(TransformPreviewRequest request, PreviewStamp stamp) noexcept;
    int RunTransformPreviewSelfTest() noexcept;
    class LayerCopyJob;
    [[nodiscard]] HRESULT StartLayerCopy() noexcept;
    int RunLayerCopyWorkSelfTest() noexcept;
    [[nodiscard]] HRESULT StartShape(const ShapeDraft& draft, std::uint32_t foreground) noexcept;
    int RunShapeWorkSelfTest() noexcept;
    [[nodiscard]] HRESULT StartRasterEdit(RasterEditKind kind, FillSource fill = FillSource::Background) noexcept;
    void ExecuteRasterEditCommand(RasterEditKind kind, FillSource fill = FillSource::Background) noexcept;
    int RunRasterEditSelfTest() noexcept;
    struct GradientRequest final
    {
        Guid target;
        std::uint64_t opening  = 0;
        std::uint64_t sequence = 0;
        bool mask              = false;
        Vec2 start;
        Vec2 end;
        GradientShape shape = GradientShape::Linear;
        std::array<double, 4> color{};
        std::array<double, 4> endColor{};
        double opacity = 1;
    };
    class GradientJob;
    [[nodiscard]] GradientRequest CaptureGradientRequest() const noexcept;
    void RefreshGradientJobs() noexcept;
    void CancelGradientJobs() noexcept;
    void LaunchGradientPreview() noexcept;
    [[nodiscard]] HRESULT SubmitGradientJob(GradientRequest request, std::optional<PreviewStamp> preview, std::optional<HistoryWorkStamp> commit) noexcept;
    [[nodiscard]] HRESULT StartGradientCommit(std::uint64_t ordinal) noexcept;
    int RunGradientWorkSelfTest() noexcept;
    struct PixelMoveRequest final
    {
        Guid target;
        std::uint64_t opening  = 0;
        std::uint64_t sequence = 0;
        Vec2 offset;
        bool duplicate = false;
    };
    class PixelMoveJob;
    [[nodiscard]] PixelMoveRequest CapturePixelMoveRequest() const noexcept;
    void RefreshPixelMoveJobs() noexcept;
    void CancelPixelMoveJobs(bool keepOpening = false) noexcept;
    void LaunchPixelMovePreview() noexcept;
    [[nodiscard]] HRESULT SubmitPixelMoveJob(PixelMoveRequest request, std::optional<PreviewStamp> preview, std::optional<HistoryWorkStamp> commit) noexcept;
    [[nodiscard]] HRESULT StartPixelMoveCommit(std::uint64_t ordinal) noexcept;
    void ExecutePixelNudge(Vec2 offset) noexcept;
    int RunPixelMoveWorkSelfTest() noexcept;
    [[nodiscard]] bool AdjustPointer(const DxUi::PointerEvent& event, Vec2 view, bool inHole) noexcept;
    // Brush and Eraser (C10, Specs/Rendering/Rendering_Brush.md): header actions, strokes through the compute
    // engine, the live preview in the composition, keys and the tip circle.
    void OnBrushAction(BrushAction action, double value) noexcept override;
    void BeginBrushStroke(Vec2 view, UINT modifiers) noexcept;
    void ContinueBrushStroke(Vec2 view) noexcept;
    void FinishBrushStroke() noexcept;
    void CancelBrushStroke() noexcept;
    // The composition's stroke preview shows the one raster edit under way (RF-904): a stroke and a warp begin their
    // own; SyncStrokePreview shows a pending gradient or lifted pixels, and is the one place a preview ends once no
    // raster edit is under way; PushPreviewTiles uploads what the edit under way changed since the last push.
    void SyncStrokePreview() noexcept;
    void PushPreviewTiles() noexcept;
    // Ends the composition's stroke preview; its working texture becomes `commit`'s only when the commit landed on
    // the preview's own layer and target (RF-407).
    void EndStrokePreview(const std::optional<BrushCommitInfo>& commit) noexcept;
    void SyncBrushCursor() noexcept;
    void DropBrushEngine() noexcept;
    // Retouch tools (C11): Spot Healing, Clone Stamp and Blur go through the brush pipeline with a kind; Liquify
    // and Smudge through the warp pipeline (a document-size working copy shown through the stroke preview); the
    // Gradient's pending raster shows through the preview until Apply; the Shape's draft and the Eyedropper's ring
    // draw on the overlay.
    [[nodiscard]] BrushKind BrushKindFor() const noexcept;
    [[nodiscard]] bool WarpsWithSmear() const noexcept;
    void BeginWarpStroke(Vec2 view) noexcept;
    void ContinueWarpStroke(Vec2 view) noexcept;
    void FinishWarpStroke() noexcept;
    void CancelWarpStroke() noexcept;
    void OnGradientAction(GradientAction action, double value) noexcept override;
    void BeginGradientDrag(Vec2 view) noexcept;
    [[nodiscard]] static Vec2 SnappedGradientPoint(Vec2 point, Vec2 anchor) noexcept;
    void DragGradient(Vec2 view, UINT modifiers) noexcept;
    void EndGradientDrag() noexcept;
    void CommitGradient() noexcept;
    void CancelGradient() noexcept;
    void OnShapeAction(ShapeAction action, double value) noexcept override;
    void CancelShapeDraft() noexcept;
    void FinishShapeDraft() noexcept;
    // ApplicationCrop.cpp (C16, Specs/UI/UI_ApplicationChrome.md "Crop tool"): the frame's drags, the header's
    // actions, Enter / Escape, the cursor and the self-test.
    void BeginCropDrag(Vec2 view) noexcept;
    void ContinueCropDrag(Vec2 view) noexcept;
    void EndCropDrag() noexcept;
    void ApplyCrop() noexcept;
    void CancelCropFrame() noexcept;
    void OnCropAction(CropAction action, double value) noexcept override;
    void SyncCropChrome() noexcept;
    [[nodiscard]] LPCWSTR CropCursor(Vec2 view) const noexcept;
    int RunCropSelfTest() noexcept;
    // ApplicationLayerEdits.cpp (C16): the Rename Layer card and Merge Down through the composition.
    void RenameActiveLayer() noexcept;
    void OnLayerInvoked(Guid id) noexcept override;
    void OnRename(std::optional<std::wstring_view> name) noexcept override;
    // The card closes without renaming: its layer or the document went away, or an interaction settled.
    void CloseRenameCard() noexcept;
    void MergeLayersCommand() noexcept;
    // The layers panel's opacity stepper: a typed edit previews on the layer it started on and records one entry
    // when it commits, or when anything else (a command, a tool, a canvas press, another layer, a save) closes it.
    void OnLayerOpacity(double opacity, ChromeEditPhase phase) noexcept override;
    [[nodiscard]] bool CloseOpacityEdit() noexcept;
    [[nodiscard]] const ImageLayer* OpacityEditLayer() noexcept;
    int RunLayerEditsSelfTest() noexcept;
    [[nodiscard]] bool SamplesColor() const noexcept;
    [[nodiscard]] bool SamplesColor(EditorTool tool) const noexcept;
    void SampleColorAt(Vec2 view) noexcept;
    void EndColorSampling() noexcept;
    void SyncToolOverlays() noexcept;
    // ApplicationKeyboard.cpp (Specs/UI/UI_ApplicationChrome.md "Menus and accelerators"): a key down goes to the
    // gestures of an edit in progress, then the effective binding table (`_bindings`), then the chrome; the menu
    // bar takes a tapped Alt, F10 and Alt+letter.
    LRESULT OnKeyDown(HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept;
    LRESULT OnKeyUp(HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept;
    LRESULT OnCharacter(HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept;
    // The message loop's step for one queued message: a key down of the window is dispatched before it is translated,
    // and translated only when the key down left its character (TranslateAccelerator's order).
    void DispatchQueuedMessage(MSG& message) noexcept;
    // A replacement chord in the catalog's form for the active layout: a `vk` naming a key the layout places on a
    // position key becomes that position (CommandBindings::Build compares chords in that form).
    [[nodiscard]] static KeyChord NormalizeLayoutChord(KeyChord chord) noexcept;
    // WM_INPUTLANGCHANGE: the binding table follows the new layout, and the chrome retitles its chords.
    void OnKeyboardLayoutChanged() noexcept;
    void OnKeyMenu(wchar_t character) noexcept;
    bool HandleKey(const KeyPress& press) noexcept;
    bool HandleEditGesture(const KeyPress& press) noexcept;
    bool HandleCanvasKey(const KeyPress& press) noexcept;
    [[nodiscard]] KeyState CurrentKeyState() const noexcept;
    // Self-test driver: one key press through the window procedure as the message loop delivers it — the key down
    // (a system key with Alt), the character TranslateMessage posts, the key up — with the thread's key state
    // holding the modifiers (MK_CONTROL, MK_SHIFT, kKeyAlt, kKeyAltGr) and a real scan code (the US OEM bracket and
    // number-row keys name their physical position). True when the key path took the key down.
    static constexpr UINT kKeyAlt   = 0x0100;
    static constexpr UINT kKeyAltGr = 0x0200; // AltGr: the right Alt, with the left Ctrl Windows adds to it
    bool HandleAccelerator(UINT virtualKey, UINT modifiers, bool repeat = false) noexcept;
    int RunKeyboardSelfTest() noexcept;
    void NewDocument() noexcept;
    void OpenDocument() noexcept;
    void SaveDocument(bool saveAs) noexcept;
    void ExportFlattened(bool jpeg) noexcept;
    void OpenPath(const wchar_t* path) noexcept;
    // ApplicationFiles.cpp (C16, Specs/UI/UI_ApplicationChrome.md "Files" and "Unimplemented functions"): images
    // opened as a layer or a new project, the save prompt, Import Images, Close Project and the notice for a
    // function that has no implementation yet.
    using ImageOpenChoice                    = HostImageOpenChoice;
    static constexpr UINT kEndSessionMessage = WM_APP + 8; // the save prompt a refused session end posts
    static constexpr UINT kNoticeMessage     = WM_APP + 9; // a notice card to show (wParam: its string id)
    [[nodiscard]] ImageOpenChoice PromptImageOpen(const std::wstring& firstName, std::size_t count) noexcept;
    // Modified history, or a pending edit that Save would record (a live stroke or warp, a pending gradient, a
    // changed transform, a typed opacity).
    [[nodiscard]] bool HasUnsavedWork() const noexcept;
    // Before Save and Export (Decision D2): the typed opacity records its entry, a live stroke, warp or pending
    // gradient commits, a pending transform applies, and an open panel applies as its OK would.
    [[nodiscard]] bool SettleForWrite() noexcept;
    // Session end (Specs/UI/UI_Windowing.md): a modified document refuses with a block reason and asks through the
    // posted prompt; the settings are saved when the session ends.
    [[nodiscard]] bool OnQueryEndSession(LPARAM reasons) noexcept;
    void OnEndSession(bool ending) noexcept;
    void ClearEndSessionWriteBlock() noexcept;
    void WaitForEndSessionWriter(const std::shared_ptr<WorkerWriteCompletion>& write,
                                 const std::optional<JobTicket>& ticket,
                                 const std::optional<HistoryWorkStamp>& stamp,
                                 ULONGLONG deadline) noexcept;
    int RunFileEndSessionSelfTest() noexcept;
    void RunEndSessionPrompt() noexcept;
    // A close or the session-end prompt waits while a message it arrived inside (a modal loop, a chrome dispatch) is
    // still on the stack; the outermost window-procedure return posts it again.
    [[nodiscard]] bool CloseMustWait() const noexcept;
    void ReleaseDeferredClose() noexcept;
    // Capture or focus went elsewhere (a dialog, a menu, another app): every pointer interaction ends.
    void EndPointerInteractions() noexcept;
    // Quiet runs drive the pointer synthetically from a hidden window: they honor only the losses their own thread
    // causes, never a capture or focus change another thread or process sends.
    [[nodiscard]] bool HonorsPointerLoss() const noexcept;
    // `dropPoint`: where a drop landed on the canvas, in document pixels; images added as layers center on it.
    void OpenPaths(const std::vector<std::wstring>& paths, std::optional<Vec2> dropPoint = std::nullopt) noexcept;
    void ReplaceDocument(CanvasDocument document, const std::optional<Guid>& active, std::wstring path) noexcept;
    void FinishPreparedDocumentReplacement() noexcept;
    void ImportImages() noexcept;
    void CloseProject() noexcept;
    // Ends every interaction in flight before a tool switch (panels apply) or before the document goes (they cancel).
    [[nodiscard]] bool SettleInteractions(bool applyPanels) noexcept;
    // The edits under way, in the one order Escape, Enter, Undo and a settle consult them (RF-904): the size card and
    // an open panel first (a card comes before the canvas), then the canvas's drags, then what stays pending between
    // drags. Outside the cards at most one of them is under way at a time.
    enum class CanvasEdit : std::uint8_t
    {
        SizeCard,
        Panel,
        PixelMove,
        Warp,
        Brush,
        Shape,
        OutlineMove,
        Lasso,
        Gradient,
        Transform,
        Crop,
    };
    // What ends an edit under way: Escape cancels it and Enter applies it; Undo or Redo drops it and history stays put
    // (an open panel keeps history where it is until OK or Cancel, while a lasso outline and the crop frame go and
    // history moves); a tool switch settles it with a panel applying, a document on its way out with a panel
    // cancelling; a write (Decision D2) records what Save would and leaves the rest.
    enum class EditEnd : std::uint8_t
    {
        Escape,
        Enter,
        Undo,
        ToolSwitch,
        DocumentGoes,
        Write,
    };
    [[nodiscard]] bool EditUnderWay(CanvasEdit edit) const noexcept;
    // Ends `edit` when it is under way; true when Escape, Enter or Undo stops there.
    bool EndCanvasEdit(CanvasEdit edit, EditEnd end) noexcept;
    // Escape, Enter or Undo go to the first edit under way that takes them; true when one did.
    bool EndFirstCanvasEdit(EditEnd end) noexcept;
    // A settle or a write ends every edit under way, in order.
    void EndCanvasEdits(EditEnd end) noexcept;
    void ShowUnavailable(UINT captionId) noexcept;
    int RunFilesSelfTest() noexcept;
    int RunSessionSelfTest() noexcept;
    int RunClipboardSelfTest() noexcept;
    int RunClipboardWorkSelfTest() noexcept;
    // Refusals the host reports (review fixes wave 1b): Load Mask / Layer Selection past the outline limit, and edits
    // the document's pixel budget refused (Decision D7).
    int RunRefusalSelfTest() noexcept;
    // ApplicationChromeSync.cpp (review fixes RF-1001, RF-1002): what a pointer move costs the chrome and the cursor.
    int RunChromeSyncSelfTest() noexcept;
    void ZoomBy(double factor) noexcept;
    void ShowError(UINT stringId) noexcept;
    // An edit the document's 100 M pixel budget refused (Decision D7, `DocumentSession::TakeBudgetRefusal`) shows
    // IDS_ERROR_TOO_LARGE in the notice card, from the message loop; SyncChrome reports it once, whichever path ran
    // the edit.
    void ReportBudgetRefusal() noexcept;
    [[nodiscard]] Vec2 DocumentSize() const noexcept;
    // The document (or a caller-built variant of it) flattened at full resolution, never the canvas's preview
    // composite (RF-402): binds the composition device, reads back through CanvasRenderer::ComposeReadback and
    // wraps the bytes in a Raster. nullopt only when the compose itself failed; the caller still checks
    // Raster::HasStorage() when an empty allocation matters to it.
    [[nodiscard]] std::optional<Raster> ComposeDocumentReadback(const CanvasDocument& document) noexcept;
    LRESULT HandleMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept;
    LRESULT OnSize(UINT width, UINT height) noexcept;
    LRESULT OnDpiChanged(HWND window, const RECT* suggestedBounds) noexcept;
    void OnGetMinMaxInfo(HWND window, MINMAXINFO* info) const noexcept;

    HINSTANCE _instance = nullptr;
    wil::unique_hwnd _window;
    wil::unique_hpowernotify _displayPowerNotification;
    wil::unique_any<HWINEVENTHOOK, decltype(&::UnhookWinEvent), ::UnhookWinEvent> _windowCloakNotification;
    Renderer _renderer;
    std::unique_ptr<ChromeHost> _chrome;
    // Declared before the session: a pending stroke tells its engine when the session drops it.
    GpuBrushCoverage _brushEngine;
    DocumentSession _session;
#if defined(ENABLE_TESTS)
    ApplicationShutdownTestProbe* _shutdownTestProbe     = nullptr;
    ApplicationProcessingTestProbe* _processingTestProbe = nullptr;
#endif
    JobScheduler _jobs;
    OwnerWorkMultiplexer _ownerWork;
    UtilityReadbackOwnerService _utilityReadback;
    bool _utilityReadbackInitialized        = false;
    bool _recordedCommandsInitialized       = false;
    bool _preparedDisplayAcquisitionStarted = false;
    RetryWaitQueue _retryWait;
    PathReadWait _pathReadWait;
    PathClassificationReadSource _pathReadSource; // Absent in production; test contexts survive Close.
    GpuWorkQueue _gpuWork;
    GpuCommandPump _recordedCommands;
    GpuResidencyBudget _graphGpuBudget;
    GpuResidencyReservation _finalPublicationShutdownGpu;
    GpuResidencyReservation _strokeFinishShutdownGpu;
    GpuResidencyReservation _strokeFinishShutdownDisplayGpu;
    StrokeFinishSource _strokeFinishSource{*this};
    SelectionOutlineDisplayController _selectionOutlineDisplay;
    PreparedSelectionOutlineRaster::GridKey _selectionOutlineGrid;
    std::array<float, 4> _selectionOutlineHole{};
    std::optional<DocumentReadAuthority> _selectionOutlineDocument;
    std::uint64_t _selectionOutlineViewEpoch = 0;
    bool _selectionOutlineInitialized        = false;
    bool _lassoDraftDisplayEnabled           = false;
    bool _lassoDraftViewValid                = false;
    bool _lassoDraftEpochExhausted           = false;
    std::uint64_t _lassoDraftViewEpoch       = 0;
    std::optional<BoundedLassoGesture::Display> _overlayLassoDraft;
    PreparedLassoDraftRaster::GridKey _lassoDraftGrid;
    std::array<float, 4> _lassoDraftHole{};
    std::optional<DocumentReadAuthority> _lassoDraftDocument;
    HRESULT _lassoDraftDisplayFailure = S_OK;

#if defined(ENABLE_TESTS)
    bool _selectionOutlineAllowHiddenForTest = false;
#endif
    bool _selectionOutlineViewValid      = false;
    bool _selectionOutlineEpochExhausted = false;
    HRESULT _selectionOutlineFailure     = S_OK;
    CommittedDisplayController _committedDisplay;
    PendingDisplayClient _pendingDisplayClient{*this};
    CommittedDisplayController _pendingDisplay;
    bool _pendingDisplayInitialized = false;
    HRESULT _pendingDisplayFailure  = S_OK;
    std::optional<CommittedDisplayKey> _pendingDisplayFailureKey;
    RecordedDisplayGraph* _acknowledgedCommittedDisplay = nullptr;
    RecordedDisplayGraph* _acknowledgedStrokePreview    = nullptr;
    bool _committedDisplayInitialized                   = false;
#if defined(ENABLE_TESTS)
    bool _committedDisplayAllowHiddenForTest = false;
#endif
    HRESULT _committedDisplayFailure = S_OK;
    std::optional<CommittedDisplayKey> _committedDisplayFailureKey;
    bool _gpuWorkInitialized = false;
    HRESULT _gpuBindingError = E_PENDING;
    HistoryWork _historyWork;
    HistoryResidencySource _historyResidencySource{*this};
    LayerRowsSource _layerRowsSource{*this};
    std::shared_ptr<const PreparedLayerRows> _preparedLayerRows;
    // Publication identity only. The shared graph itself owns its original retained-memory lease.
    std::optional<JobTicket> _layerRowsCacheTicket;
    // Never reuse an item ID while this Tree control can have retained providers. The first range is disjoint
    // from the legacy path's <= 10,000 visible ordinals; document replacement does not reset this counter.
    std::uint64_t _nextLayerRowItemId = std::uint64_t{1} << 32;
    std::optional<LayerRowsKey> _layerRowsPublishedKey;
    std::optional<LayerRowsKey> _layerRowsRequestedKey;
    std::optional<JobTicket> _layerRowsTicket;
    std::wstring _layerRowsHiddenPattern;
    bool _preparedLayerRowsEnabled = false;
    bool _layerRowsRetryAvailable  = false;
#if defined(ENABLE_TESTS)
    std::shared_ptr<LayerRowsTestGate> _layerRowsTestGate;
#endif

    std::optional<JobTicket> _historyResidencyTicket;
    std::optional<HistoryWorkStamp> _historyResidencyStamp;
#if defined(ENABLE_TESTS)
    std::shared_ptr<HistoryResidencyTestGate> _historyResidencyTestGate;
#endif

    HostLassoInput _lassoInput;
    std::uint64_t _lassoInputOpening = 0, _lassoAcquiredOpening = 0, _lassoSessionOpening = 0;
    std::uint64_t _lassoCancelledOpening = 0;
    Vec2 _lassoInputFirstPoint{};
    std::uint64_t _lassoClosingIntent = 0, _lassoReplayedClosingIntent = 0;
    bool _lassoReplayedCloseChosen = false;

    bool _lassoFinishQueued = false;
    ContinuationReceipt _lassoOpeningReceipt, _lassoFinishReceipt;
    std::optional<JobTicket> _lassoOpeningTicket, _lassoFinishTicket;
    std::optional<HistoryWorkStamp> _lassoOpeningStamp, _lassoFinishStamp;
    ContinuationAction _continuationAction{*this}; // stable borrowed source; unregister before joining jobs
    HostInputBudget _hostInputBudget;              // outlives queued and active request reservations
    std::optional<HostRequest> _startupPaths;      // owned until Run initializes the document and can bind its serial
    HostRequestQueue _hostRequests;
    std::optional<HostRequestQueue::Entry> _activeHostRequest;
    // One additional bounded owner for a prompt ahead of a live stream; its original ordinal never changes.
    std::optional<CanvasLifetimePreflight> _canvasLifetime;
    std::optional<HistoryWorkStamp> _hostCommitStamp;
    std::optional<HistoryWorkStamp> _hostFinishedStamp;
    std::optional<HistoryWorkStamp> _utilityStamp;
    std::optional<JobTicket> _utilityTicket;
#if defined(ENABLE_TESTS)
    std::shared_ptr<UtilityWorkTestGate> _utilityWorkTestGate;
#endif
    std::optional<HistoryWorkStamp> _sizingStamp;
    std::optional<HistoryWorkStamp> _selectionCommandStamp;
    std::optional<JobTicket> _selectionCommandTicket;
    std::optional<HistoryWorkStamp> _layerMetadataStamp;
    std::optional<JobTicket> _layerMetadataTicket;
#if defined(ENABLE_TESTS)
    std::shared_ptr<LayerMetadataTestGate> _layerMetadataTestGate;
    std::shared_ptr<SelectionCommandTestGate> _selectionCommandTestGate;
    std::shared_ptr<SelectionCommandTestGate> _inverseSelectionTestGate;
#endif
    std::optional<HistoryWorkStamp> _inverseSelectionStamp;
    std::optional<JobTicket> _inverseSelectionTicket;
#if defined(ENABLE_TESTS)
    std::shared_ptr<SelectionOffsetTestGate> _selectionOffsetTestGate;
#endif
    std::optional<HistoryWorkStamp> _selectionOffsetStamp;
    std::optional<JobTicket> _selectionOffsetTicket;
    std::optional<HistoryWorkStamp> _selectionNudgeStamp;
    std::optional<JobTicket> _selectionNudgeTicket;
#if defined(ENABLE_TESTS)
    std::shared_ptr<SelectionNudgeTestGate> _selectionNudgeTestGate;
#endif
    std::optional<HistoryWorkStamp> _selectionMoveCloseStamp;
    std::optional<JobTicket> _selectionMoveCloseTicket;
#if defined(ENABLE_TESTS)
    std::shared_ptr<SelectionMoveCloseTestGate> _selectionMoveCloseTestGate;
#endif
    std::optional<std::uint64_t> _pendingSelectionMoveCloseOpening;
    std::uint64_t _pendingSelectionMoveCloseDocumentSerial = 0;
    bool _pendingSelectionMoveCloseCancel                  = false;
    ContinuationReceipt _pendingSelectionMoveCloseReceipt;
    std::optional<HistoryWorkStamp> _wandLayerHostStamp;
    std::optional<JobTicket> _wandLayerHostTicket;
#if defined(ENABLE_TESTS)
    std::shared_ptr<WandLayerHostTestGate> _wandLayerHostTestGate;
    std::shared_ptr<WandLayerHostTestGate> _wandOutputLifetimeTestGate;
    bool _traceWandForTest = false;
#endif
    std::optional<HistoryWorkStamp> _historyRestoreStamp;
    std::optional<JobTicket> _historyRestoreTicket;
#if defined(ENABLE_TESTS)
    std::shared_ptr<HistoryRestoreTestGate> _historyRestoreTestGate;
#endif
    std::optional<JobTicket> _sizingTicket;
#if defined(ENABLE_TESTS)
    std::shared_ptr<SizingWorkTestGate> _sizingWorkTestGate;
#endif
    std::optional<JobTicket> _documentLifecycleTicket;
    std::optional<HistoryWorkStamp> _documentLifecycleStamp;
#if defined(ENABLE_TESTS)
    std::shared_ptr<struct DocumentLifecycleTestGate> _documentLifecycleTestGate;
#endif
    std::optional<HistoryWorkStamp> _rasterEditStamp;
    std::optional<JobTicket> _rasterEditTicket;
    std::optional<HistoryWorkStamp> _clipboardStamp;
    std::optional<JobTicket> _clipboardTicket;
    std::optional<JobTicket> _clipboardPrefillTicket;
    std::uint64_t _clipboardPrefillInvocation = 0;
    bool _newCanvasEdited                     = false;
    std::optional<ClipboardFingerprint::Binding> _clipboardBinding;
#if defined(ENABLE_TESTS)
    std::shared_ptr<struct ClipboardWorkTestGate> _clipboardWorkTestGate;
    std::shared_ptr<RasterEditTestGate> _rasterEditTestGate;
#endif
    std::optional<JobTicket> _shapeTicket;
    std::optional<JobTicket> _maskTicket;
    std::optional<HistoryWorkStamp> _maskStamp;
#if defined(ENABLE_TESTS)
    std::shared_ptr<MaskWorkTestGate> _maskWorkTestGate;
#endif
    std::optional<JobTicket> _transformWorkTicket;
    std::optional<HistoryWorkStamp> _transformWorkStamp;
    std::shared_ptr<TransformRestoreOwner> _transformRestoreOwner;
#if defined(ENABLE_TESTS)
    std::shared_ptr<TransformWorkTestGate> _transformWorkTestGate;
#endif
    PreviewMailbox<TransformPreviewRequest> _transformPreviews;
    bool _transformPreviewMailboxOpen           = false;
    std::uint64_t _transformPreviewSeenRevision = 0, _transformPreviewSerial = 0;
    std::uint64_t _transformPreviewOpening = 0, _transformPreviewGeneration = 0;
    std::optional<JobTicket> _transformPreviewTicket;
#if defined(ENABLE_TESTS)
    std::shared_ptr<struct TransformPreviewTestGate> _transformPreviewTestGate;
#endif
    std::optional<JobTicket> _layerCopyTicket;
    std::optional<HistoryWorkStamp> _layerCopyStamp;
#if defined(ENABLE_TESTS)
    std::shared_ptr<LayerCopyWorkTestGate> _layerCopyWorkTestGate;
#endif
    std::optional<HistoryWorkStamp> _shapeStamp;
#if defined(ENABLE_TESTS)
    std::shared_ptr<ShapeWorkTestGate> _shapeWorkTestGate;
#endif
    std::optional<ShapeDraft> _shapeCommitPreview;
    std::uint64_t _shapePreviewDocumentSerial = 0;
    std::uint32_t _shapePreviewArgb           = DocumentSession::kDefaultForegroundArgb;
    std::optional<JobTicket> _pathClassificationTicket;
    PathClassificationBatch _pathClassifications;
    bool _pathClassificationCancelled = false;
#if defined(ENABLE_TESTS)
    std::shared_ptr<FileWorkTestGate> _fileWorkTestGate;
#endif
    std::optional<HistoryWorkStamp> _projectOpenStamp;
    std::optional<JobTicket> _projectOpenTicket;
#if defined(ENABLE_TESTS)
    std::shared_ptr<ProjectOpenTestGate> _projectOpenTestGate;
#endif
    std::optional<HistoryWorkStamp> _imageImportStamp;
    std::optional<JobTicket> _imageImportTicket;
#if defined(ENABLE_TESTS)
    std::shared_ptr<ImageImportTestGate> _imageImportTestGate;
#endif
    std::optional<HistoryWorkStamp> _projectSaveStamp;
    std::optional<JobTicket> _projectSaveTicket;
#if defined(ENABLE_TESTS)
    std::shared_ptr<ProjectSaveTestGate> _projectSaveTestGate;
#endif
    std::shared_ptr<WorkerWriteCompletion> _projectSaveWrite;
    std::optional<HistoryWorkStamp> _exportStamp;
    std::optional<JobTicket> _exportTicket;
#if defined(ENABLE_TESTS)
    std::shared_ptr<ExportWorkTestGate> _exportWorkTestGate;
#endif
    std::shared_ptr<WorkerWriteCompletion> _exportWrite;
#if defined(ENABLE_TESTS)
    std::shared_ptr<EndSessionWriteTestGate> _endSessionWriteTestGate;
#endif
    ContinuationReceipt::Result _hostPrerequisite{HostOutcome::Pending, 0};
    bool _hostSourceRegistered = false;
#if defined(ENABLE_TESTS)
    bool _hostAdmissionAllocationFailureForTest = false;
#endif
    enum class HostStage : std::uint8_t
    {
        Begin,
        PathProject,
        PathImages,
        Confirm,
        Output,
        Settle,
        OpacitySettle,
        CanvasBrush,
        Sampler,
        PolygonalOpening,
        PolygonalTerminal,
        PolygonalConditional,
        CancelPanel,
        GradientSettle,
        PixelMoveSettle,
        TransformSettle,
        TransformDiscard,
        Write,
        SelectionMoveSettle,
        LifecycleOutline,
        SelectionMoveFollowup,
        SelectionHeaderFollowup,
        Execute,
        FileComplete,
        Complete
    };
    HostStage _hostStage                = HostStage::Begin;
    HostStage _hostAfterPrerequisite    = HostStage::Execute;
    HostStage _hostAfterPanelCancel     = HostStage::Execute;
    HostStage _hostAfterOpacity         = HostStage::Execute;
    HostWriteFormat _hostWriteFormat    = HostWriteFormat::Project;
    std::size_t _hostPathIndex          = 0;
    bool _hostSawProject                = false;
    bool _hostImportNewProject          = false;
    bool _hostSaveBeforeAction          = false;
    bool _hostWriteInFlight             = false;
    bool _hostBatchFailed               = false;
    std::int32_t _hostBatchError        = S_OK;
    bool _hostExecuting                 = false; // only the selected runner can enter an already approved action
    HRESULT _hostExecutionError         = S_OK;
    std::uint64_t _sizeInvocation       = 0;
    std::uint64_t _endSessionGeneration = 0;
    std::optional<Prompts::Answer> _forcedDiscardAnswer;
    std::optional<HistoryWorkStamp> _colorCommitStamp;
    std::optional<std::uint64_t> _pendingPanelOpening;
    std::optional<std::uint64_t> _pendingCancelOpening;
    std::uint64_t _pendingCancelDocumentSerial = 0;
    ContinuationReceipt _pendingCancelReceipt;
    std::optional<JobTicket> _colorCommitTicket;
    HostOutcome _colorCommitOutcome = HostOutcome::Succeeded;
    std::int32_t _colorCommitError  = 0;
    PreviewMailbox<ColorPreviewRequest> _colorPreviews;
    PreviewMailbox<GradientRequest> _gradientPreviews;
    bool _gradientMailboxOpen             = false;
    bool _gradientCompleting              = false;
    std::uint64_t _gradientPreviewSerial  = 0;
    std::uint64_t _gradientPreviewOpening = 0;
    std::uint64_t _gradientSeenSequence   = 0;
    std::optional<JobTicket> _gradientPreviewTicket;
    std::optional<JobTicket> _gradientCommitTicket;
    std::optional<HistoryWorkStamp> _gradientCommitStamp;
#if defined(ENABLE_TESTS)
    std::shared_ptr<GradientWorkTestGate> _gradientWorkTestGate;
#endif
    PreviewMailbox<PixelMoveRequest> _pixelMovePreviews;
    bool _pixelMoveMailboxOpen             = false;
    bool _pixelMoveCompleting              = false;
    std::uint64_t _pixelMovePreviewSerial  = 0;
    std::uint64_t _pixelMovePreviewOpening = 0;
    std::uint64_t _pixelMoveSeenSequence   = 0;
    std::optional<JobTicket> _pixelMovePreviewTicket;
    std::optional<JobTicket> _pixelMoveCommitTicket;
    std::optional<HistoryWorkStamp> _pixelMoveCommitStamp;
#if defined(ENABLE_TESTS)
    std::shared_ptr<PixelMoveWorkTestGate> _pixelMoveWorkTestGate;
#endif
    std::shared_ptr<const PixelMoveOpening> _pixelMoveOpening;
    std::uint64_t _pixelMoveOpeningSerial     = 0;
    std::uint64_t _pixelMoveOpeningId         = 0;
    std::uint64_t _pixelMoveOpeningGeneration = 0;
    bool _colorMailboxOpen                    = false;
    bool _colorCompleting                     = false;
    std::uint64_t _colorDocumentSerial        = 0;
    std::uint64_t _colorOpening               = 0;
    std::uint64_t _colorSeenSequence          = 0;
    std::uint64_t _colorSeenGeneration        = 0;
    bool _colorHistogramAttempted             = false;
    std::optional<JobTicket> _colorPreviewTicket;
    std::optional<JobTicket> _colorHistogramTicket;
#if defined(ENABLE_TESTS)
    std::shared_ptr<ColorWorkTestGate> _colorWorkTestGate;
#endif
    JobActivity _jobActivity;
    std::uint64_t _jobQpcFrequency = 0;
    std::optional<JobTicket> _jobIndicatorTimer;
    CanvasViewport _viewport;
    CanvasRenderer _composition;
    std::wstring _screenshotPath;
    std::wstring _documentPath;
    std::optional<FileOutputVersion> _documentArchiveVersion;
    std::optional<ProjectFolderVersion> _documentFolderVersion;
    bool _documentIsArchive = false;
    uint32_t _screenshotDpi = 0;
    EditorTool _tool        = EditorTool::Move;
    // The Move tool's and the selection tools' header choices: host state, never the document session's (RF-810).
    // The eyedropper's comparison ring follows the settings (`_settings.sampleRing`).
    bool _locksTransformRatio    = true;
    bool _transformAutoSelect    = false;
    bool _showsTransformControls = true;
    int _selectionExpandAmount   = 1; // 1…DocumentSession::kSelectionModifyLimit
    int _selectionContractAmount = 1;
    bool _spacePan               = false;
    // A new physical pan may follow a sealed deferred paint path. View points never enter that paint FIFO.
    std::optional<Vec2> _canvasPanLast;
    bool _acceleratorShift = false;
    CommandBindings _bindings;            // the effective binding table: catalog defaults and the settings' replacements
    bool _suppressCharacter      = false; // the key down ran a command or a gesture: its WM_CHAR / WM_SYSCHAR types nothing
    bool _lastKeyHandled         = false; // the last key down went to a command or a gesture (read by the self-test driver)
    std::uint16_t _keyMovedFocus = 0;     // a held key whose press moved the keyboard: its repeats go nowhere
    bool _releasingCapture       = false; // a button-up releases the capture: not a capture loss
    // The typed opacity edit: the layer it started on, that layer's opacity before the first preview (what history
    // holds) and the value previewed. Previews change the document outside history; one entry records the edit.
    struct OpacityEdit
    {
        Guid layer;
        double start                 = 1.0;
        double shown                 = 1.0;
        std::uint64_t opening        = 0;
        std::uint64_t documentSerial = 0;
    };
    std::optional<OpacityEdit> _opacityEdit;
    std::uint64_t _opacityOpening = 0;
    OpacityInputOrder _opacityInputOrder;
    struct OpacityProducerKey final
    {
        std::uint64_t documentSerial;
        Guid layer;
        [[nodiscard]] bool operator==(const OpacityProducerKey&) const noexcept = default;
    };
    std::optional<OpacityProducerKey> _opacityProducerKey;
    // The value an edit closed from outside recorded while the field kept its text: the field's late commit of that
    // same value is already in history and changes nothing (not even another document's layer).
    std::optional<double> _opacityRecorded;
    std::optional<Guid> _renameLayer;       // the layer the open Rename card renames
    int _messageDepth              = 0;     // window-procedure calls on the stack
    bool _closeDeferred            = false; // a WM_CLOSE waits for the stack to unwind
    bool _jobCloseRequested        = false; // a close message during a completion/action waits for the outer loop
    bool _shutdownDeferred         = false; // an already-confirmed close waits for a completion/action to return
    bool _shutdownStarted          = false;
    bool _shutdownComplete         = false;
    bool _closeConfirmed           = false; // the session-end prompt already asked: the next WM_CLOSE does not
    bool _endSessionPending        = false; // a session end was refused and its prompt has not answered yet
    bool _endSessionPromptDeferred = false;
    bool _endSessionWriteBlocked   = false; // this reason is independent from the posted unsaved prompt
    bool _layoutDirty              = false;
    // The pointer's one interaction in flight (RF-904). A brush stroke, a warp and a shape draft are the session's own
    // pending edits (PendingBrush, PendingWarp, PendingShape) and keep no state here.
    struct PanDrag
    {
        Vec2 last{}; // the Hand, or Space held at the press: the view point the canvas was dragged to last
    };
    struct ZoomDrag
    {
        Vec2 anchor{}; // the Zoom tool's press (view pixels), the zoom then, and whether the drag passed the click slop
        double zoom = 1;
        bool moved  = false;
    };
    struct MoveToolDrag
    {
        TransformDrag drag;
        bool duplicateOnMove = false; // an Alt-drag duplicates the layer once the pointer moves
    };
    struct DuplicateGesture final
    {
        std::uint64_t serial, documentSerial;
        Guid source;
        std::uint64_t sourceRevision, sourceOpening;
        TransformDrag drag;
        Vec2 latest;
        UINT modifiers;
        bool alt;
        bool pointerDown  = true;
        bool finishQueued = false;
        bool finishCancel = false;
        bool abandoned    = false;
        std::optional<Guid> copy;
        std::uint64_t copyOpening = 0;
    };
    std::optional<DuplicateGesture> _duplicateGesture;
    std::uint64_t _duplicateGestureSerial = 0;
    struct OutlineDrag
    {
        Vec2 start{};  // document point where the selection outline was grabbed
        Vec2 offset{}; // the whole-pixel offset it has been dragged by
    };
    struct DraftDrag
    {
        std::optional<Vec2> marqueePixel; // the Marquee's last point, redrawn when Shift changes without a move
        bool constrainArmed = true;       // Shift squares the box, except a Shift held at the press until let go
    };
    struct PixelDrag
    {
        Vec2 start{}; // document point where a Ctrl-drag lifted the selected pixels
    };
    struct GradientDrag
    {
        int handle = 1; // 0 the start, 1 the end of the pending line
    };
    struct ColorSampling
    {
        uint32_t original = 0xFF000000u;      // the color before the press (the sample ring's lower half)
        std::optional<Raster> composite;      // the canvas read at the press
        std::optional<Vec2> point;            // the document point sampled last
        std::optional<std::uint64_t> opening; // asynchronous opening; the production caller migrates with its consumers
    };
    struct HueTargetDrag
    {
        double startX = 0;                    // view x where a targeted Hue/Saturation drag began
        std::optional<std::uint64_t> opening; // Event-owned async sample/drag; absent for the legacy reference.
    };
    using PointerDrag =
        std::variant<std::monostate, PanDrag, ZoomDrag, MoveToolDrag, CropDrag, OutlineDrag, DraftDrag, PixelDrag, GradientDrag, ColorSampling, HueTargetDrag>;
    PointerDrag _drag;
    std::unique_ptr<SamplerState> _samplerState;
    SamplerHostJob* _samplerHostJob = nullptr; // borrowed only until acknowledged job destruction
    std::optional<JobTicket> _samplerHostTicket;
    std::optional<HistoryWorkStamp> _samplerHostStamp;
    std::optional<TransformOverlayGeometry> _overlayGeometry;
    GradientMapSettings _adjustColorOriginal; // the Gradient Map ends when its color picker opened
    DWORD _clipboardSequence      = 0;        // the system clipboard's sequence number right after the last copy was offered to it
    bool _clipboardWriteSucceeded = false;    // observed by failure diagnostics; does not change copy/Paste policy
    ULONGLONG _lastPressTick      = 0;
    POINT _lastPressPoint{};
    std::optional<DocumentSelection> _overlaySelection;
    Vec2 _overlaySelectionTranslation{};
    Vec2 _overlaySelectionAnchor{};
    std::optional<Vec2> _brushHover; // document point under the pointer while a brush tool is active
    std::wstring _bench;
#if defined(ENABLE_TESTS)
    std::unique_ptr<UiCancellationObservation> _preUiCancellationObservation;
    std::unique_ptr<UiBenchmarkState> _uiBenchmark;
#endif
    Vec2 _overlayOrigin{};
    double _overlayScale       = 0.0;
    double _overlayBacking     = 0.0;
    bool _marchingAnts         = false; // a non-empty selection outline shows (SyncChrome); the frame loop steps its dash
    std::uint64_t _chromeSyncs = 0;     // SyncChrome runs (the self-test counts what a pointer move costs)
    std::vector<float> _guideXs;        // the snap guides in view pixels, reused between syncs
    std::vector<float> _guideYs;
    // What the status bar's texts were formatted from (SyncStatus).
    struct StatusKey
    {
        int percent                                                    = 0;
        bool document                                                  = false;
        int width                                                      = 0;
        int height                                                     = 0;
        EditorTool tool                                                = EditorTool::Move;
        std::uint64_t chrome                                           = 0; // ChromeHost::DisplayRevision: rebuilt controls or new chords
        [[nodiscard]] bool operator==(const StatusKey&) const noexcept = default;
    };
    std::optional<StatusKey> _statusKey;
    // The cursor's decisions that depend on the pixel under the pointer (RF-1002): each holds for one document pixel
    // (and Ctrl, for the layer) until SyncChrome, through which every session change passes, moves `_cursorRevision`.
    struct CursorProbe
    {
        Vec2 pixel{};
        bool control           = false;
        std::uint64_t revision = 0;
        bool result            = false;
        bool valid             = false;
    };
    std::uint64_t _cursorRevision = 1;
    TransformPressRule _pressRule; // the cursor's, as of `_pressRuleRevision`
    std::uint64_t _pressRuleRevision = 0;
    CursorProbe _layerProbe;
    CursorProbe _selectionProbe;
    SelectionCursorRequests _selectionCursorRequests;
    std::optional<JobTicket> _selectionCursorTicket;
    bool _asyncSelectionCursorEnabled = false;
    // Optional worker-only event diagnostic; its borrowed context outlives the scheduler join.
    SelectionHitObserver _selectionCursorObserver{};
    struct SelectionCursorWorkerProbe final
    {
        void* context                                    = nullptr;
        void (*ready)(void*, const JobContext&) noexcept = nullptr;
        void (*retired)(void*) noexcept                  = nullptr;
    };
    SelectionCursorWorkerProbe _selectionCursorWorkerProbe{};
    std::uint64_t _selectionCursorDispatches         = 0;
    std::uint64_t _selectionCursorCaptures           = 0;
    std::uint64_t _selectionCursorCompletedCallbacks = 0;
    std::optional<SelectionBounds> _selectionReach; // the selection's bounds: nothing outside them is inside it
    std::uint64_t _selectionReachRevision = 0;
    // LayerUnderPointer's visible pixel layers top-first (index into the document's layers, id), per `_cursorRevision`.
    mutable std::vector<std::pair<std::size_t, Guid>> _pointerLayers;
    mutable std::uint64_t _pointerLayersRevision = 0;
    mutable std::uint64_t _pointerLayerScans     = 0; // LayerUnderPointer runs (the self-test counts them)
    std::uint64_t _cursorSelectionTests          = 0; // CanMoveSelection calls the cursor made (the self-test counts them)
    // The gradient or pixel-move raster the composition's stroke preview was begun for (never dereferenced: a new
    // raster, or an expired one, restarts the preview).
    std::weak_ptr<const BrushStroke> _previewSource;
    std::wstring _demo;
    bool _quietUi = false;
    // Real UI by default; the self-test, screenshot and benchmark modes point this at QuietPrompts() wherever they
    // set `_quietUi = true`. Both are stateless singletons (Prompts.h), so this never owns anything.
    const Prompts* _prompts = &RealPrompts();
    int _errorsShown        = 0;                     // ShowError calls; quiet runs count instead of showing them
    UINT _lastErrorId       = 0;                     // the string the last ShowError named
    int _budgetNotices      = 0;                     // budget refusals reported (ReportBudgetRefusal)
    std::optional<ImageOpenChoice> _forcedImageOpen; // the self-test's answer to the image-open prompt
    std::optional<bool> _forcedDiscard;              // the self-test's answer to the save prompt (true: Don't Save)
    using SizeDialog = HostSizeDraft;
    SizeDialog _sizeDialog;
    bool _forceWarp = false;
    std::wstring _settingsPath;
    std::optional<FileOutputTarget> _settingsFileTarget;
    std::optional<FileOutputTarget> _settingsDeferredLegacy;
    AppSettings _settings;
    std::optional<FileOutputVersion> _settingsSeenVersion;
    wil::unique_event_nothrow _settingsWatchStop;
    std::jthread _settingsWatchThread;
    std::atomic_bool _settingsWatchPending = false;
    WPARAM _settingsWatchGeneration        = 0;
    bool _restoreMaximized                 = false;
    bool _classRegistered                  = false;
    bool _rendererReady                    = false;
    bool _windowVisible                    = false;
    bool _windowMinimized                  = false;
    bool _windowCloaked                    = false;
    bool _displayPoweredOn                 = true;
    bool _systemSuspended                  = false;
    bool _frameInvalidated                 = true;
    bool _mouseTracked                     = false;
    bool _screenshotArmed                  = false;
    HRESULT _runtimeFailure                = S_OK;
    HRESULT _screenshotResult              = S_OK;
    HRESULT _frameLoopFailure              = S_OK; // drawing stopped; the close it asked for prompts to save (RF-401)
    HRESULT _lastFrameFailure              = S_OK;
    int _failedFrames                      = 0;
    bool _canvasFailureShown               = false;
    int _canvasFailureNotices              = 0; // quiet runs count them
    std::uint64_t _boundDeviceGeneration   = 0;
};
