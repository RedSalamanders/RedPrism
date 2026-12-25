#include "Application.h"

#include "MonitorDiagnostics.h"
#if defined(ENABLE_TESTS)
#include "Runtime.Tests.ViewportFixture.h"
#endif
#include <DxUi/Failure.h>

#include "DocumentDraft.h"
#if defined(ENABLE_TESTS)
#include "Runtime.Tests.ApplicationProcessingTestProbe.h"
#include "Runtime.Tests.ApplicationShutdownTestProbe.h"
#endif
#include "SelectionCommandWork.h"
#if defined(ENABLE_TESTS)
#include "Tests/Support/Support.Tests.DocumentFixture.h"
#endif

#include "PipelineTrace.h"

#include "Adjust.h"

#include "BrushStroke.h"
#include "ChromeHost.h"
#include "FileDialogs.h"
#include "FrameScheduler.h"
#include "ImageCodecs.h"
#include "KernelBenchmark.h"
#include "KeyboardState.h"
#include "LucideToolButton.h"
#include "ProjectStore.h"
#include "Resources.h"
#include "Selection.h"
#include "SystemClipboard.h"
#include "UiBenchmark.h"
#include "UiTiming.h"
#include "Version.h"
#include "VersionInfo.h"
#include "WarpStroke.h"
#include "WindowCapture.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dwmapi.h>
#include <format>
#include <new>
#include <powrprof.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>
#include <windowsx.h>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/com.h>
#include <wil/resource.h>
#pragma warning(pop)

namespace
{
constexpr int kDefaultClientWidth            = 1280;
constexpr int kDefaultClientHeight           = 800;
constexpr UINT kScreenshotDelayMilliseconds  = 800;
constexpr double kCommandZoomStep            = 1.25;
constexpr UINT kWindowCloakChangedMessage    = WM_APP + 1;
constexpr wchar_t kWindowCloakHookProperty[] = L"RedPrism.WindowCloakHook";
// Frames in a row that may fail before drawing stops and the window asks to close (RF-401).
constexpr int kFailedFramesBeforeClose = 3;

[[nodiscard]] bool ReadWindowCloaked(HWND window) noexcept
{
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

void CALLBACK OnWindowCloakEvent(HWINEVENTHOOK hook, DWORD, HWND window, LONG object, LONG child, DWORD, DWORD) noexcept
{
    if (window && object == OBJID_WINDOW && child == CHILDID_SELF && GetPropW(window, kWindowCloakHookProperty) == hook)
    {
        PostMessageW(window, kWindowCloakChangedMessage, 0, 0);
    }
}

[[nodiscard]] std::uint64_t HostHistoryLimit() noexcept
{
    MEMORYSTATUSEX memory{sizeof(memory)};
    return HistoryLimitForPhysicalMemory(GlobalMemoryStatusEx(&memory) ? memory.ullTotalPhys : 0);
}

[[nodiscard]] SIZE ScaleDefaultClientSize(UINT dpi) noexcept
{
    return SIZE{MulDiv(kDefaultClientWidth, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI),
                MulDiv(kDefaultClientHeight, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI)};
}

HRESULT CalculateWindowSizeForDpi(DWORD windowStyle, DWORD extendedStyle, UINT dpi, SIZE& windowSize) noexcept
{
    if (dpi == 0)
    {
        return E_INVALIDARG;
    }

    const SIZE clientSize = ScaleDefaultClientSize(dpi);
    RECT bounds{0, 0, clientSize.cx, clientSize.cy};
    if (! AdjustWindowRectExForDpi(&bounds, windowStyle, FALSE, extendedStyle, dpi))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    windowSize = SIZE{bounds.right - bounds.left, bounds.bottom - bounds.top};
    return S_OK;
}

[[nodiscard]] UINT KeyModifiers() noexcept
{
    UINT modifiers = 0;
    if (KeyboardState::Held(VK_SHIFT))
    {
        modifiers |= MK_SHIFT;
    }
    if (KeyboardState::Held(VK_CONTROL))
    {
        modifiers |= MK_CONTROL;
    }
    return modifiers;
}

} // namespace

#if defined(ENABLE_TESTS)
// A solid premultiplied BGRA raster for the demo document and the self-tests across Application*.cpp (Application.h).
[[nodiscard]] Raster SolidRaster(int width, int height, std::uint32_t argb)
{
    const std::uint8_t alpha = static_cast<std::uint8_t>(argb >> 24);
    const auto premultiply   = [alpha](std::uint32_t channel) { return static_cast<std::uint8_t>((channel & 0xFFu) * alpha / 255u); };
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(width) * 4u * static_cast<std::size_t>(height));
    for (std::size_t index = 0; index + 3 < bytes.size(); index += 4)
    {
        bytes[index]     = premultiply(argb);
        bytes[index + 1] = premultiply(argb >> 8);
        bytes[index + 2] = premultiply(argb >> 16);
        bytes[index + 3] = alpha;
    }
    return Raster::Make(width, height, RasterFormat::Bgra8888, bytes.data(), bytes.size());
}

// A painted layer added on top as one Import Image history entry, then made active.
Guid InsertPaintedLayer(DocumentSession& session, const wchar_t* name, int width, int height, Vec2 origin, double rotation, std::uint32_t argb)
{
    if (! session.Document().has_value())
    {
        return Guid{};
    }
    ImageLayer layer         = ImageLayer::Blank(name, Vec2{static_cast<double>(width), static_cast<double>(height)});
    const Raster raster      = SolidRaster(width, height, argb);
    layer.asset              = RasterAsset{raster, Raster::MakeThumbnail(raster), name};
    layer.transform.origin   = origin;
    layer.transform.rotation = rotation;
    auto draft               = CanvasDocumentDraft::Clone(session.Document().value(), session.Document()->layers.size() + 1);
    if (! draft || ! draft.value().Append(layer))
        return Guid{};
    auto document = draft.value().Seal();
    return document && session.ApplyImportedDocument(std::move(document.value()), layer.id, L"Import Image") ? layer.id : Guid{};
}
#endif

Application::Application(
    HINSTANCE instance, bool forceWarp, const wchar_t* screenshotPath, uint32_t screenshotDpi, const wchar_t* demo, const wchar_t* bench) noexcept
    : _instance(instance),
      _session(HostHistoryLimit()),
      _forceWarp(forceWarp)
{
    _session.SetColorDisplayJobsEnabled(true);
#if defined(ENABLE_TESTS)
    if (demo != nullptr && demo[0] != L'\0')
    {
        _demo = demo;
    }
    if (bench != nullptr && bench[0] != L'\0')
    {
        _bench = bench;
    }
#else
    (void)demo;
    (void)bench;
#endif
    if (screenshotPath && screenshotPath[0] != L'\0')
    {
        _screenshotPath = screenshotPath;
        _quietUi        = true;
        _prompts        = &QuietPrompts();
        // A run that closes before its capture has failed it (exit 9), whatever else happened.
        _screenshotResult = E_PENDING;
    }
#if defined(ENABLE_TESTS)
    if (screenshotDpi == 96 || screenshotDpi == 144 || screenshotDpi == 192)
    {
        _screenshotDpi = screenshotDpi;
    }
#else
    (void)screenshotDpi;
#endif
}

Application::~Application()
{
    assert(_shutdownComplete);
}

HRESULT Application::InitializeProcessing() noexcept
{
    LARGE_INTEGER frequency{};
    if (! QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
    {
        return E_FAIL;
    }
    _jobQpcFrequency = static_cast<std::uint64_t>(frequency.QuadPart);
#if defined(ENABLE_TESTS)
    const auto checkpoint = [this](ApplicationProcessingStage stage) noexcept -> HRESULT
    {
        return _processingTestProbe && _processingTestProbe->afterStage
                   ? static_cast<HRESULT>(_processingTestProbe->afterStage(_processingTestProbe->context, stage))
                   : S_OK;
    };
#define REDPRISM_INIT_CHECKPOINT(stage) RETURN_IF_FAILED(checkpoint(stage))
#else
#define REDPRISM_INIT_CHECKPOINT(stage) ((void)0)
#endif
    RETURN_IF_FAILED(static_cast<HRESULT>(InitializePipelineTrace()));
    REDPRISM_INIT_CHECKPOINT(ApplicationProcessingStage::Trace);
#if defined(ENABLE_TESTS)
    RETURN_IF_FAILED(PrepareUiCancellationObservation());
    RETURN_IF_FAILED(static_cast<HRESULT>(_jobs.Initialize(_processingTestProbe ? _processingTestProbe->workerCount : 0,
                                                           {JobNoticeThunk, this},
                                                           _processingTestProbe ? _processingTestProbe->memory : MemorySource{},
                                                           UiCancellationObserver())));
#else
    RETURN_IF_FAILED(static_cast<HRESULT>(_jobs.Initialize(0, {JobNoticeThunk, this}, MemorySource{}, {})));
#endif
    REDPRISM_INIT_CHECKPOINT(ApplicationProcessingStage::Jobs);
    if (! _jobs.RegisterOwnerWork(_ownerWork))
        return E_UNEXPECTED;
    REDPRISM_INIT_CHECKPOINT(ApplicationProcessingStage::OwnerWork);
    RETURN_IF_FAILED(_gpuWork.Initialize(_jobs, &_ownerWork));
    _gpuWorkInitialized = true;
    REDPRISM_INIT_CHECKPOINT(ApplicationProcessingStage::GpuWork);
#if defined(ENABLE_TESTS)
    RETURN_IF_FAILED(
        static_cast<HRESULT>(_retryWait.Initialize(_jobs, _ownerWork, _processingTestProbe ? _processingTestProbe->retryWait : RetryWaitObserver{})));
#else
    RETURN_IF_FAILED(static_cast<HRESULT>(_retryWait.Initialize(_jobs, _ownerWork, RetryWaitObserver{})));
#endif
    REDPRISM_INIT_CHECKPOINT(ApplicationProcessingStage::RetryWait);
    if (! InitializeHostContinuations())
    {
        return E_UNEXPECTED;
    }
    REDPRISM_INIT_CHECKPOINT(ApplicationProcessingStage::Continuations);
    if (! _jobs.EnableDeferredRelease())
    {
        return E_OUTOFMEMORY;
    }
    REDPRISM_INIT_CHECKPOINT(ApplicationProcessingStage::DeferredRelease);
    if (! _jobs.EnableMemoryRecycling())
    {
        return E_OUTOFMEMORY;
    }
    REDPRISM_INIT_CHECKPOINT(ApplicationProcessingStage::Recycling);
#if defined(ENABLE_TESTS)
    RETURN_IF_FAILED(
        static_cast<HRESULT>(_pathReadWait.Initialize(_jobs, _ownerWork, _processingTestProbe ? _processingTestProbe->pathReadWait : PathReadWaitObserver{})));
#else
    RETURN_IF_FAILED(static_cast<HRESULT>(_pathReadWait.Initialize(_jobs, _ownerWork, PathReadWaitObserver{})));
#endif
    REDPRISM_INIT_CHECKPOINT(ApplicationProcessingStage::NativeRead);
    RETURN_IF_FAILED(static_cast<HRESULT>(_utilityReadback.InitializeOwner(_jobs, _ownerWork)));
    _utilityReadbackInitialized = true;
    REDPRISM_INIT_CHECKPOINT(ApplicationProcessingStage::UtilityReadback);
    RETURN_IF_FAILED(InitializeRecordedCommandsOwner());
    REDPRISM_INIT_CHECKPOINT(ApplicationProcessingStage::RecordedCommands);
#undef REDPRISM_INIT_CHECKPOINT
    return S_OK;
}

bool Application::OpenCommandLinePaths(std::span<const std::wstring_view> paths) noexcept
{
    if (paths.empty())
        return true;
    if (_startupPaths || _rendererReady || _shutdownStarted)
        return false;
    try
    {
        _startupPaths = HostRequest::TryCopyPaths(paths, HostPathAction::OpenPaths, std::nullopt, _hostInputBudget);
        return _startupPaths.has_value();
    }
    catch (const std::bad_alloc&)
    {
        return false; // explicit owning startup boundary; Main aborts startup on failure
    }
}

void Application::DispatchMessageThunk(void* context, void* message) noexcept
{
    static_cast<Application*>(context)->DispatchQueuedMessage(*static_cast<MSG*>(message));
}

void Application::RequestFrameThunk(void* context) noexcept
{
    auto* application = static_cast<Application*>(context);
    if (application)
    {
        application->InvalidateFrame();
    }
}

int Application::Run(int showCommand) noexcept
{
    HRESULT result = RegisterWindowClass();
    if (FAILED(result))
    {
        OutputDebugStringW(L"RegisterWindowClass failed.\n");
        return 2;
    }

    result = CreateMainWindow(true);
    if (FAILED(result))
    {
        OutputDebugStringW(L"CreateMainWindow failed.\n");
        return 2;
    }

    result = InitializeRenderer();
    if (FAILED(result))
    {
        OutputDebugStringW(L"Renderer initialization failed.\n");
        return 5;
    }

    result = InitializeChrome();
    if (FAILED(result))
    {
        OutputDebugStringW(L"DxUi chrome initialization failed.\n");
        return 5;
    }

    result = InitializeDocument();
    if (FAILED(result))
    {
        OutputDebugStringW(L"Document initialization failed.\n");
        return 5;
    }
    ApplySettings(_settings);

    // Arm the qualified history-only maintenance source before accepting startup paths or ordinary input.
    // Failed subscription/route admission is a startup failure; Shutdown joins notices before the pool closes.
    if (! _historyResidencySource.Start())
    {
        OutputDebugStringW(L"History residency subscription failed.\n");
        return 5;
    }
#if defined(ENABLE_TESTS)
    if (_processingTestProbe && (_processingTestProbe->responsiveSourcesForTest || _processingTestProbe->responsiveSelectionSourcesForTest) &&
        ! InitializeResponsiveSourcesOwner(false, _processingTestProbe->responsiveSelectionSourcesForTest))
        return 5;
#endif
    // Cursor containment is independently admitted by the compute scheduler. It needs neither prepared GPU
    // display nor stroke activation; every ordinary input path uses its latest-request worker after startup.
    _asyncSelectionCursorEnabled = true;
    // Recorded Hue sampling uses the common admitted utility route already initialized by processing.
    // Its scalar press queues an original host request; no synchronous readback fallback is enabled.
    _hueReadbackEnabled = true;
#if defined(ENABLE_TESTS)
    if (_processingTestProbe && _processingTestProbe->afterRuntimeSources &&
        FAILED(static_cast<HRESULT>(_processingTestProbe->afterRuntimeSources(_processingTestProbe->context))))
        return 5;
#endif

    if (_startupPaths)
    {
        const auto receipt = QueueHostRequest(std::move(_startupPaths.value()));
        _startupPaths.reset();
        if (receipt.Read().outcome == HostOutcome::Failed)
            return 1;
    }

#if defined(ENABLE_TESTS)
    if (_uiBenchmark && FAILED(InitializeUiBenchmark()))
    {
        return 5;
    }
#endif

    if (! _screenshotPath.empty())
    {
        // The capture timer starts after the first frame that reached the display (RenderFrame, RF-409).
        ShowWindow(_window.get(), SW_SHOWNOACTIVATE);
        _windowVisible = true;
        InvalidateFrame();
        if (_chrome)
        {
            _chrome->SetVisible(true);
        }
    }
    else
    {
        const bool plain = showCommand == SW_SHOWNORMAL || showCommand == SW_SHOWDEFAULT || showCommand == SW_SHOW;
        ShowWindow(_window.get(), _restoreMaximized && plain ? SW_SHOWMAXIMIZED : showCommand);
    }

    while (_window)
    {
        if (_shutdownDeferred)
        {
            Shutdown();
            break;
        }
        if (std::exchange(_jobCloseRequested, false))
        {
            SendMessageW(_window.get(), WM_CLOSE, 0, 0);
        }
        const auto messages = PumpMessages(DispatchMessageThunk, this);
        if (messages.quit)
        {
            return ExitCode(messages.exitCode);
        }
        (void)DrainCompletions(_jobs);
        (void)RunUiActions(_jobs);
        if (_shutdownDeferred || _jobCloseRequested)
        {
            continue;
        }
        if (! _window)
        {
            break;
        }
#if defined(ENABLE_TESTS)
        if (_uiBenchmark)
        {
            AdvanceUiBenchmark();
        }
#endif
        if (FAILED(_frameLoopFailure))
        {
            // Drawing stopped after a failure it could not get past; the close it asked for prompts to save
            // (RF-401). Until then the window only answers messages.
            if (! WaitUntilMessage())
            {
                break;
            }
            continue;
        }

        ReleaseSurfacesWhileUnseen();
        auto state           = ReadHostFrameState();
        const bool canRender = CanRenderHostFrame(state);
        if (_chrome)
        {
            // Also pause the embedded clock for minimized, cloaked and suspended presentations.
            _chrome->SetVisible(canRender);
        }

        using AnimationKind     = DxUi::EmbeddedAnimationRequest::Kind;
        auto animation          = _chrome && canRender ? _chrome->GetAnimationRequest() : DxUi::EmbeddedAnimationRequest{};
        const std::uint64_t now = GetTickCount64();
        if (animation.kind == AnimationKind::Deadline && animation.dueTickMs <= now)
        {
            // A deadline can merely set the baseline or change input state. Let the view's dirty flag decide if it needs a frame.
            animation = _chrome->AdvanceAnimation(now);
        }

        // Marching ants: the dash steps one DIP every 120 ms while a non-empty outline shows and a frame can reach
        // the display; the wait below wakes for the next step, nothing else (RF-408).
        const bool marchingAnts = _marchingAnts && _chrome;
        if (marchingAnts && canRender)
        {
            const float phase = MarchingAntsPhase(now);
            if (phase != _chrome->SelectionAntPhase())
            {
                _chrome->SetSelectionAntPhase(phase);
                InvalidateFrame();
            }
        }
        if (_chrome && _chrome->NeedsPreparation())
        {
            InvalidateFrame();
        }

        state.frameInvalidated   = _frameInvalidated;
        state.chromeAnimating    = animation.kind == AnimationKind::Continuous;
        state.completionsPending = _jobs.HasUiWork();
        const auto frameAction   = SelectHostFrameAction(state);
        if (frameAction == HostFrameAction::DrainCompletions)
        {
            continue; // a producer published after this pass's drain; return to the shared outer pump
        }

        if (frameAction == HostFrameAction::WaitForMessage)
        {
            const auto deadline = animation.kind == AnimationKind::Deadline ? std::optional{animation.dueTickMs} : std::nullopt;
            (void)WaitUntilMessage(HostIdleTimeout(state, now, marchingAnts, deadline));
            continue;
        }

        if (! WaitForFrameLatency())
        {
            continue;
        }

        const ScopedUiTiming timing{UiTimingKind::Frame};
        const std::uint64_t frameTick = GetTickCount64();
        if (animation.kind == AnimationKind::Continuous || (animation.kind == AnimationKind::Deadline && animation.dueTickMs <= frameTick))
        {
            (void)_chrome->AdvanceAnimation(frameTick);
        }
        if (_layoutDirty)
        {
            // A splitter change moved the canvas hole; re-sync the viewport before the frame that shows it.
            _layoutDirty = false;
            SyncChrome();
        }
        RenderFrame();
    }

    return ExitCode(0);
}

int Application::ExitCode(int quitCode) const noexcept
{
    if (FAILED(_frameLoopFailure) || FAILED(_runtimeFailure))
    {
        return 5;
    }
    if (! _screenshotPath.empty())
    {
        // 8: this system cannot capture a window at all; 9: the capture was possible and failed, or never happened
        // (RF-409, Testing_Validation.md "Harness screenshot").
        if (SUCCEEDED(_screenshotResult))
        {
            return 0;
        }
        return _screenshotResult == E_NOTIMPL || _screenshotResult == REGDB_E_CLASSNOTREG ? 8 : 9;
    }
    return quitCode;
}

void Application::InvalidateFrame() noexcept
{
    _frameInvalidated = true;
    NoteUiFrameInvalidation();
}

const CanvasDocument* Application::DirectDisplayDocumentForFrame() const
{
    // Accepted Cancel hides useful preview immediately; the panel and its cached display stay owned
    // until the original closure acknowledges. Refused, stale and discarded Cancel retain the preview.
    const auto& document = _session.Document();
    return ColorCancelPending() ? (document ? &document.value() : nullptr) : _session.DisplayDocument();
}

void Application::RenderFrame() noexcept
{
    const auto previousPresents = _renderer.PresentCount();
    BindCompositionDevice();
    bool cancellationSourceSelected = false;
    const auto render               = [this, &cancellationSourceSelected]() noexcept
    {
        auto* const selection = _selectionOutlineInitialized ? this : nullptr;
        if (_committedDisplayInitialized)
        {
            struct FrameSource
            {
                Application* owner;
                bool* cancellationSourceSelected;
            } frameSource{this, &cancellationSourceSelected};
            return _renderer.Render(_chrome.get(),
                                    nullptr,
                                    &_viewport,
                                    nullptr,
                                    [](void* context) noexcept
            {
                auto& source = *static_cast<FrameSource*>(context);
                auto& owner  = *source.owner;
                auto* graph  = owner._acknowledgedStrokePreview;
                if (! graph && owner._pendingDisplayInitialized)
                    graph = owner._pendingDisplay.GraphForFrameOwner();
                if (! graph)
                    graph = owner._committedDisplay.GraphForFrameOwner();
#if defined(ENABLE_TESTS)
                *source.cancellationSourceSelected = owner._uiBenchmark && owner.UiCancellationSourceSelected(graph, nullptr);
#else
                *source.cancellationSourceSelected = false;
#endif
                return graph;
            },
                                    &frameSource,
                                    selection);
        }
        const auto* direct = DirectDisplayDocumentForFrame();
#if defined(ENABLE_TESTS)
        cancellationSourceSelected = _uiBenchmark && UiCancellationSourceSelected(nullptr, direct);
#endif
        return _renderer.Render(_chrome.get(), &_composition, &_viewport, direct, nullptr, nullptr, selection);
    };
    HRESULT result = S_FALSE;
    for (unsigned attempt = 0; attempt < 2 && result == S_FALSE; ++attempt)
    {
        const auto generation = _renderer.DeviceGeneration();
        result                = render();
        if (result != S_FALSE || _renderer.DeviceGeneration() == generation)
            continue; // An API 4 chrome supersession does not reset or consume the recovery budget.

        _lastFrameFailure = _renderer.LastDeviceLoss();
        BindCompositionDevice();
        if (++_failedFrames >= kFailedFramesBeforeClose)
        {
            _frameInvalidated = false;
            AbandonUiFrameLatency();
            OnFrameLoopFailure(_lastFrameFailure);
            return;
        }
    }
    if (FAILED(result))
    {
        // A failed frame never closes the window on its own (RF-401): it is tried again on the next change, and
        // only a failure that keeps repeating stops drawing and asks to close, through the save prompt.
        ++_failedFrames;
        _lastFrameFailure = result;
        _frameInvalidated = false;
        AbandonUiFrameLatency();
        OutputDebugStringW(L"Frame rendering failed.\n");
        MonitorDiagnostics::Write(RedMonitor::Severity::Error, L"frame rendering failed");
        if (_failedFrames >= kFailedFramesBeforeClose)
        {
            OnFrameLoopFailure(result);
        }
        return;
    }
    if (result == S_FALSE)
    {
        // Rebuilt or superseded twice in a row: draw again on the next pass.
        return;
    }
    _frameInvalidated = false;
    if (_renderer.PresentCount() > previousPresents)
    {
        _failedFrames = 0;
        NoteUiFramePresentation();
#if defined(ENABLE_TESTS)
        if (_uiBenchmark)
            NoteUiCancellationPresentation(cancellationSourceSelected);
#else
        (void)cancellationSourceSelected;
#endif
    }
    else
        AbandonUiFrameLatency(); // An occluded Present is not a completed visible frame.
    const HRESULT committedFailure = _committedDisplayInitialized ? CurrentCommittedDisplayFailureOwner() : S_OK;
    HRESULT canvasFailure          = FAILED(committedFailure) ? committedFailure : _renderer.CanvasFailure();
    if (_pendingDisplayInitialized && _pendingDisplayFailureKey && FAILED(_pendingDisplayFailure))
    {
        CommittedDisplayDescriptor current;
        if (_pendingDisplayClient.DescribeCommittedDisplayOwner(current) && current.key == _pendingDisplayFailureKey.value())
            canvasFailure = _pendingDisplayFailure;
    }
    ReportCanvasFailure(canvasFailure);
    // The screenshot capture waits for a frame that reached the display (RF-409).
    if (! _screenshotPath.empty() && ! _screenshotArmed && _window && _renderer.PresentCount() > 0)
    {
        _screenshotArmed = true;
        (void)SetTimer(_window.get(), kScreenshotTimerId, kScreenshotDelayMilliseconds, nullptr);
    }
}

void Application::ReportCanvasFailure(HRESULT failure) noexcept
{
    if (SUCCEEDED(failure))
    {
        _canvasFailureShown = false;
        return;
    }
    if (_canvasFailureShown)
    {
        return;
    }
    // Once per failure: the canvas is empty but the document is intact and the chrome works, so it can be saved.
    _canvasFailureShown = true;
    ++_canvasFailureNotices;
    OutputDebugStringW(L"The canvas could not be drawn; the chrome still presents.\n");
    _prompts->ShowNotice(_chrome.get(), FormatStringResource(nullptr, IDS_ERROR_CANVAS_DRAW, static_cast<std::uint32_t>(failure)));
}

void Application::OnFrameLoopFailure(HRESULT failure) noexcept
{
    if (FAILED(_frameLoopFailure) || ! _window)
    {
        return;
    }
    _frameLoopFailure = failure;
    OutputDebugStringW(L"Frame rendering stopped; the window asks to close through the save prompt.\n");
    // The normal close: a modified document asks to be saved first (RF-401).
    PostMessageW(_window.get(), WM_CLOSE, 0, 0);
}

HostFrameState Application::ReadHostFrameState() const noexcept
{
    // Smoke validates result ordering with the display powered off and still observes the window and system state.
    return HostFrameState{
        .windowVisible   = _windowVisible,
        .windowMinimized = _windowMinimized,
        .windowCloaked   = _windowCloaked,
#if defined(ENABLE_TESTS)
        .displayPoweredOn = _displayPoweredOn || (_uiBenchmark && _uiBenchmark->smoke),
#else
        .displayPoweredOn = _displayPoweredOn,
#endif
        .systemSuspended   = _systemSuspended,
        .rendererSuspended = _renderer.IsSuspended(),
        .capturing         = ! _screenshotPath.empty(),
    };
}

void Application::UpdateWindowCloaked(bool cloaked) noexcept
{
    if (std::exchange(_windowCloaked, cloaked) == cloaked)
    {
        return;
    }
    ReleaseSurfacesWhileUnseen();
    if (! cloaked)
    {
        InvalidateFrame();
    }
}

void Application::ReleaseSurfacesWhileUnseen() noexcept
{
    // When presentation is unavailable, retire document surfaces until the next visible frame (RF-411).
    const bool unseen = ! CanRenderHostFrame(ReadHostFrameState());
    if (_committedDisplayInitialized)
    {
#if defined(ENABLE_TESTS)
        _committedDisplay.SetSuspendedOwner(unseen && ! _committedDisplayAllowHiddenForTest);
        _pendingDisplay.SetSuspendedOwner(unseen && ! _committedDisplayAllowHiddenForTest);
#else
        _committedDisplay.SetSuspendedOwner(unseen);
        _pendingDisplay.SetSuspendedOwner(unseen);
#endif
    }
    if (_selectionOutlineInitialized)
#if defined(ENABLE_TESTS)
        _selectionOutlineDisplay.SetSuspendedOwner(unseen && ! _selectionOutlineAllowHiddenForTest);
#else
        _selectionOutlineDisplay.SetSuspendedOwner(unseen);
#endif
    if (unseen && _composition.CanvasSurfaceBytes() != 0)
    {
        _composition.ReleaseDocumentSurfaces();
    }
}

#if defined(ENABLE_TESTS)
// Self-test diagnostics go to the debugger and, when the parent redirected it, to stderr so test logs name the check.
void SelfTestFailure(const wchar_t* message) noexcept
{
    OutputDebugStringW(message);
    HANDLE error = GetStdHandle(STD_ERROR_HANDLE);
    if (error == nullptr || error == INVALID_HANDLE_VALUE)
    {
        return;
    }
    const int length = static_cast<int>(wcslen(message));
    const int size   = WideCharToMultiByte(CP_UTF8, 0, message, length, nullptr, 0, nullptr, nullptr);
    if (size <= 0)
    {
        return;
    }
    std::string utf8(static_cast<size_t>(size), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, message, length, utf8.data(), size, nullptr, nullptr) != size)
    {
        return;
    }
    DWORD written = 0;
    (void)WriteFile(error, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
}

int Application::RunSelfTest() noexcept
{
    (void)std::setvbuf(stdout, nullptr, _IONBF, 0);
    const ULONGLONG selfTestStarted = GetTickCount64();
    const auto traceSelfTest        = [selfTestStarted](const char* stage) noexcept
    { std::printf("BEGIN self-test.%s elapsed_ms=%llu\n", stage, static_cast<unsigned long long>(GetTickCount64() - selfTestStarted)); };
    if (_session.history.RetainedByteLimit() != HostHistoryLimit())
    {
        SelfTestFailure(L"The application session did not receive its physical-memory history limit.\n");
        return 5;
    }
    const auto hostKey = [this](UINT key, UINT modifiers, bool repeat = false) noexcept
    {
        const bool handled = HandleAccelerator(key, modifiers, repeat);
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
        {
            SelfTestFailure(L"The host key harness could not settle admitted work.\n");
            std::_Exit(5);
        }
        return handled;
    };

    const auto hostCommand = [this](int command) noexcept
    {
        OnCommand(command);
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
        {
            SelfTestFailure(L"The host command harness could not settle admitted work.\n");
            std::_Exit(5);
        }
    };

    const auto undoTo = [&](int count) noexcept
    {
        const int allowance = (std::max)(0, _session.history.UndoCount() - count) + 2;
        int attempts        = 0;
        while (_session.history.CanUndo() && _session.history.UndoCount() > count)
        {
            if (attempts++ >= allowance)
            {
                SelfTestFailure(L"The host Undo fixture made no bounded progress toward its original history.\n");
                return false;
            }
            hostCommand(ChromeHost::kCommandUndo);
        }
        if (_session.history.UndoCount() != count)
        {
            SelfTestFailure(L"The host Undo fixture did not restore its original entry count.\n");
            return false;
        }
        return true;
    };

    traceSelfTest("RunJobShutdownSelfTest");
    if (const int failed = RunJobShutdownSelfTest(); failed != 0)
    {
        return failed;
    }
    // A self-test never waits on a message box: errors it provokes must report through its own checks.
    _quietUi = true;
    _prompts = &QuietPrompts();
    // Nor does it read the user's keyboard: its drivers hold the keys each step names (KeyboardState.h, RF-1110).
    const KeyboardState::ScopedSynthetic syntheticKeyboard;
    _screenshotDpi = 0;
    _renderer.SetLayoutDpi(0);
    HRESULT result = RegisterWindowClass();
    if (FAILED(result))
    {
        SelfTestFailure(L"RegisterWindowClass failed.\n");
        return 2;
    }

    result = CreateMainWindow(false);
    if (FAILED(result))
    {
        SelfTestFailure(L"CreateMainWindow failed.\n");
        return 2;
    }

    RECT clientBounds{};
    const UINT windowDpi             = GetDpiForWindow(_window.get());
    const SIZE expectedClientSize    = ScaleDefaultClientSize(windowDpi);
    const DWORD windowStyle          = static_cast<DWORD>(GetWindowLongPtrW(_window.get(), GWL_STYLE));
    const DWORD windowExtendedStyle  = static_cast<DWORD>(GetWindowLongPtrW(_window.get(), GWL_EXSTYLE));
    const bool clientBoundsAvailable = GetClientRect(_window.get(), &clientBounds) != FALSE;
    const DWORD clientBoundsError    = clientBoundsAvailable ? ERROR_SUCCESS : GetLastError();
    RECT windowBounds{};
    const bool windowBoundsAvailable = GetWindowRect(_window.get(), &windowBounds) != FALSE;
    const DWORD windowBoundsError    = windowBoundsAvailable ? ERROR_SUCCESS : GetLastError();
    MONITORINFO monitor{sizeof(monitor)};
    const bool monitorAvailable = GetMonitorInfoW(MonitorFromWindow(_window.get(), MONITOR_DEFAULTTONEAREST), &monitor) != FALSE;
    const DWORD monitorError    = monitorAvailable ? ERROR_SUCCESS : GetLastError();
    SIZE requestedWindowSize{};
    const HRESULT requestedWindowResult =
        CalculateWindowSizeForDpi(WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, WS_EX_APPWINDOW | WS_EX_NOREDIRECTIONBITMAP, windowDpi, requestedWindowSize);
    // Retain every original predicate. The hosted ARM64 failure combined several independent
    // facts; report the actual values before choosing a DPI, style or OS sizing repair.
    std::printf("INFO default-client window-dpi=%u system-dpi=%u style=0x%08lX extended-style=0x%08lX "
                "client-ok=%d client-error=%lu client=[%ld,%ld,%ld,%ld] expected=[%ld,%ld] "
                "outer-ok=%d outer-error=%lu outer=[%ld,%ld,%ld,%ld] requested-hr=0x%08lX requested=[%ld,%ld] "
                "monitor-ok=%d monitor-error=%lu monitor=[%ld,%ld,%ld,%ld] work=[%ld,%ld,%ld,%ld] "
                "max-track=[%d,%d]\n",
                windowDpi,
                GetDpiForSystem(),
                windowStyle,
                windowExtendedStyle,
                clientBoundsAvailable,
                clientBoundsError,
                clientBounds.left,
                clientBounds.top,
                clientBounds.right,
                clientBounds.bottom,
                expectedClientSize.cx,
                expectedClientSize.cy,
                windowBoundsAvailable,
                windowBoundsError,
                windowBounds.left,
                windowBounds.top,
                windowBounds.right,
                windowBounds.bottom,
                static_cast<unsigned long>(requestedWindowResult),
                requestedWindowSize.cx,
                requestedWindowSize.cy,
                monitorAvailable,
                monitorError,
                monitor.rcMonitor.left,
                monitor.rcMonitor.top,
                monitor.rcMonitor.right,
                monitor.rcMonitor.bottom,
                monitor.rcWork.left,
                monitor.rcWork.top,
                monitor.rcWork.right,
                monitor.rcWork.bottom,
                GetSystemMetricsForDpi(SM_CXMAXTRACK, windowDpi),
                GetSystemMetricsForDpi(SM_CYMAXTRACK, windowDpi));
    const bool hiddenFixture = ! IsWindowVisible(_window.get());
    if (windowDpi == 0 || (windowStyle & WS_CLIPCHILDREN) == 0 || (windowExtendedStyle & WS_EX_NOREDIRECTIONBITMAP) == 0 || ! clientBoundsAvailable ||
        ! hiddenFixture || clientBounds.right - clientBounds.left != expectedClientSize.cx || clientBounds.bottom - clientBounds.top != expectedClientSize.cy)
    {
        SelfTestFailure(std::format(L"The default client area does not match the current monitor DPI: dpi={}, "
                                    L"read={}, client={}x{}, expected={}x{}, style=0x{:08X}, extended=0x{:08X}, "
                                    L"desktop={}x{}, hidden={}.\n",
                                    windowDpi,
                                    clientBoundsAvailable,
                                    clientBounds.right - clientBounds.left,
                                    clientBounds.bottom - clientBounds.top,
                                    expectedClientSize.cx,
                                    expectedClientSize.cy,
                                    windowStyle,
                                    windowExtendedStyle,
                                    GetSystemMetrics(SM_CXSCREEN),
                                    GetSystemMetrics(SM_CYSCREEN),
                                    hiddenFixture));
        return 2;
    }

    std::printf("WINDOWFIXTURE dpi=%u client=%ldx%ld desktop=%dx%d hidden=1\n",
                windowDpi,
                clientBounds.right - clientBounds.left,
                clientBounds.bottom - clientBounds.top,
                GetSystemMetrics(SM_CXSCREEN),
                GetSystemMetrics(SM_CYSCREEN));
    result = InitializeRenderer();
    if (FAILED(result))
    {
        SelfTestFailure(L"Renderer initialization failed.\n");
        return 5;
    }
    if (! _renderer.IsWarp())
    {
        SelfTestFailure(L"Self-test requires a WARP device.\n");
        return 5;
    }

    result = InitializeChrome();
    if (FAILED(result))
    {
        SelfTestFailure(L"DxUi chrome initialization failed.\n");
        return 5;
    }
    result = InitializeDocument();
    if (FAILED(result))
    {
        SelfTestFailure(L"Document initialization failed.\n");
        return 5;
    }
    ApplySettings(_settings);

    BindCompositionDevice();
    SyncChrome();
    // The first model publication must use the real viewport before Tree selects/scrolls its first row.
    const float initialLayerTitleBottom = ChromeHost::kMenuHeightDip + ChromeHost::kTabHeightDip + ChromeHost::kLayersTitleDip;
    const auto initialLayerRow          = _chrome->LayerRowBoundsDip(0);
    if (initialLayerRow.bottom <= initialLayerRow.top || initialLayerRow.top < initialLayerTitleBottom)
    {
        std::fprintf(stderr,
                     "DIAG initial-layer-row before-prepare top=%.2f bottom=%.2f titleBottom=%.2f\n",
                     static_cast<double>(initialLayerRow.top),
                     static_cast<double>(initialLayerRow.bottom),
                     static_cast<double>(initialLayerTitleBottom));
        SelfTestFailure(L"The first layer row overlaps the title/opacity band before preparation.\n");
        return 5;
    }
    std::puts("PASS layers.initial-row-below-header-before-prepare");
    const CanvasDocument* document = _session.DisplayDocument();
    result                         = _renderer.Render(_chrome.get(), &_composition, &_viewport, document);
    if (FAILED(result))
    {
        SelfTestFailure(L"Self-test Present failed.\n");
        return 5;
    }
    const auto preparedLayerRow = _chrome->LayerRowBoundsDip(0);
    if (preparedLayerRow.bottom <= preparedLayerRow.top || preparedLayerRow.top < initialLayerTitleBottom)
    {
        SelfTestFailure(L"The first layer row overlaps the title/opacity band after preparation.\n");
        return 5;
    }
    std::puts("PASS layers.initial-row-below-header-after-prepare");
    const DxUi::EmbeddedStatistics visible = _chrome->Statistics();
    if (visible.surfaceBytes == 0 || visible.composites == 0)
    {
        SelfTestFailure(L"Visible DxUi chrome did not allocate a surface or composite.\n");
        return 5;
    }
    const int visibleTools = _chrome->VisibleToolButtonCount();
    traceSelfTest("RunJobActivitySelfTest");
    if (const int failed = RunJobActivitySelfTest(); failed != 0)
    {
        return failed;
    }
    if (LucideIconsPrepared() < static_cast<int>(kEditorToolCount) || LucideIconsDrawn() < visibleTools || visibleTools < 1)
    {
        const std::wstring missed =
            std::format(L"The tool rail prepared {} Lucide icons and drew {} of {} visible tools.\n", LucideIconsPrepared(), LucideIconsDrawn(), visibleTools);
        SelfTestFailure(missed.c_str());
        return 5;
    }
    if (visibleTools < static_cast<int>(kEditorToolCount))
    {
        const float scale      = static_cast<float>(windowDpi) / 96.0f;
        const D2D1_RECT_F more = _chrome->MoreToolsBoundsDip();
        if (more.bottom <= more.top)
        {
            SelfTestFailure(L"The rail overflowed without a More button.\n");
            return 5;
        }
        DxUi::PointerEvent pointer{};
        const auto click = [&](const D2D1_RECT_F& rect)
        {
            pointer.action     = DxUi::PointerAction::Down;
            pointer.xPixels    = (rect.left + rect.right) * 0.5f * scale;
            pointer.yPixels    = (rect.top + rect.bottom) * 0.5f * scale;
            const bool pressed = _chrome->DispatchPointer(pointer);
            pointer.action     = DxUi::PointerAction::Up;
            return _chrome->DispatchPointer(pointer) && pressed;
        };
        if (! click(more) || ! _chrome->MoreToolsOpen())
        {
            SelfTestFailure(L"More did not open the hidden tools.\n");
            return 5;
        }
        (void)_chrome->Prepare(_renderer.Width(), _renderer.Height(), static_cast<float>(windowDpi));
        EditorTool hidden = EditorTool::Count;
        D2D1_RECT_F hiddenBounds{};
        for (std::size_t index = 0; index < kEditorToolCount; ++index)
        {
            const D2D1_RECT_F bounds = _chrome->OverflowToolBoundsDip(EditorToolAt(index));
            if (bounds.bottom > bounds.top)
            {
                hidden       = EditorToolAt(index);
                hiddenBounds = bounds;
                break;
            }
        }
        if (hidden == EditorTool::Count || ! click(hiddenBounds) || _tool != hidden || _chrome->MoreToolsOpen())
        {
            SelfTestFailure(L"A hidden tool in the More card did not become the current tool.\n");
            return 5;
        }
        (void)_chrome->Prepare(_renderer.Width(), _renderer.Height(), static_cast<float>(windowDpi));
        const D2D1_RECT_F move = _chrome->ToolButtonBoundsDip(EditorTool::Move);
        if (! click(move) || _tool != EditorTool::Move)
        {
            SelfTestFailure(L"The rail did not return to the Move tool after More.\n");
            return 5;
        }
    }
    else if (_chrome->MoreToolsBoundsDip().bottom > _chrome->MoreToolsBoundsDip().top)
    {
        SelfTestFailure(L"More was shown when every tool fit on the rail.\n");
        return 5;
    }
    // A settled rail parses no SVG documents (RF-505): frames that repaint it under a moving pointer add none, and a
    // tool switch adds at most the two icons whose latch changed.
    {
        const float scale     = static_cast<float>(windowDpi) / 96.0f;
        const auto hoverFrame = [&](EditorTool tool)
        {
            const D2D1_RECT_F button = _chrome->ToolButtonBoundsDip(tool);
            OnPointer(WM_MOUSEMOVE,
                      0,
                      MAKELPARAM(static_cast<int>(std::lround((button.left + button.right) / 2.0f * scale)),
                                 static_cast<int>(std::lround((button.top + button.bottom) / 2.0f * scale))));
            (void)_chrome->AdvanceAnimation(GetTickCount64());
            (void)_renderer.Render(_chrome.get(), &_composition, &_viewport, _session.DisplayDocument());
        };
        hoverFrame(EditorTool::Move);
        const int settled = LucideSvgCreateCount();
        for (const EditorTool tool : {EditorTool::Marquee, EditorTool::Lasso, EditorTool::Brush, EditorTool::Move})
        {
            hoverFrame(tool);
        }
        const int hovered = LucideSvgCreateCount();
        OnTool(EditorTool::Brush);
        hoverFrame(EditorTool::Marquee);
        hoverFrame(EditorTool::Lasso);
        const int switched = LucideSvgCreateCount();
        OnTool(EditorTool::Move);
        hoverFrame(EditorTool::Marquee);
        const int returned = LucideSvgCreateCount();
        if (hovered != settled || switched - hovered > 2 || returned - switched > 2)
        {
            SelfTestFailure(std::format(L"The rail parsed SVG documents while settled or beyond the two latched icons "
                                        L"of a tool switch (repaints {}, switch {}, back {}).\n",
                                        hovered - settled,
                                        switched - hovered,
                                        returned - switched)
                                .c_str());
            return 5;
        }
    }
    if (visible.surfaceBytes > (64ull * 1024ull * 1024ull))
    {
        SelfTestFailure(L"Visible DxUi chrome exceeded the 64 MiB surface cap.\n");
        return 5;
    }
    if (_composition.CanvasSurfaceBytes() == 0)
    {
        SelfTestFailure(L"Visible document did not allocate canvas surfaces.\n");
        return 5;
    }
    // A settled document must not re-composite: the second frame reuses the canvas.
    const std::uint64_t composites = _composition.CompositeCount();
    result                         = _renderer.Render(_chrome.get(), &_composition, &_viewport, document);
    if (FAILED(result) || _composition.CompositeCount() != composites)
    {
        SelfTestFailure(L"A settled document was re-composited.\n");
        return 5;
    }
    // Marching ants change the dash, not the document composite.
    _session.ApplySelection(SelectionGeometry::Rect(10, 10, 80, 40), SelectionMode::New, L"Select");
    SyncChrome();
    {
        const std::uint64_t antComposites = _composition.CompositeCount();
        _chrome->SetSelectionAntPhase(3.0f);
        result = _renderer.Render(_chrome.get(), &_composition, &_viewport, _session.DisplayDocument());
        if (FAILED(result) || _composition.CompositeCount() != antComposites || std::fabs(_chrome->SelectionAntPhase() - 3.0f) > 0.01f)
        {
            SelfTestFailure(L"Marching ants recomposited the document or did not keep the dash phase.\n");
            return 5;
        }
    }
    _session.Deselect();
    SyncChrome();
    // Device loss rebuilds the device, then the composition and the brush engine bind to the new one.
    {
        ID3D11Device* previous  = _renderer.Device();
        const HRESULT recovered = _renderer.RecoverDeviceForTest();
        if (FAILED(recovered))
        {
            const std::wstring message = std::format(L"RecoverDevice failed {:#010X}.\n", static_cast<std::uint32_t>(recovered));
            SelfTestFailure(message.c_str());
            return 5;
        }
        BindCompositionDevice();
        if (_renderer.Device() == nullptr || _renderer.Device() == previous || ! _brushEngine.Ready() || _composition.Device() != _renderer.Device())
        {
            SelfTestFailure(L"Device recovery did not rebind the composition and the brush engine.\n");
            return 5;
        }
        // The rail's icon documents belonged to the old device: the chrome released them with it (RF-1110).
        if (const int stale = LucideCachedDocumentCount(); stale != 0)
        {
            SelfTestFailure(std::format(L"Device recovery kept {} icon documents of the old device.\n", stale).c_str());
            return 5;
        }
        result = _renderer.Render(_chrome.get(), &_composition, &_viewport, _session.DisplayDocument());
        if (FAILED(result) || _composition.CanvasSurfaceBytes() == 0)
        {
            SelfTestFailure(L"The frame after device recovery did not present.\n");
            return 5;
        }
        if (LucideIconsPrepared() != static_cast<int>(kEditorToolCount))
        {
            SelfTestFailure(std::format(L"The rail prepared {} of {} icons on the new device.\n", LucideIconsPrepared(), kEditorToolCount).c_str());
            return 5;
        }
    }

    // The DxUi splitter, palette wells with the color picker, and the opacity stepper are wired to the session.
    {
        const float scale           = static_cast<float>(windowDpi) / 96.0f;
        const CanvasHole before     = _chrome->HolePixels();
        const float beforeWidth     = _chrome->LayersWidthDip();
        const D2D1_RECT_F separator = _chrome->SplitterBoundsDip();
        const float centerX         = (separator.left + separator.right) * 0.5f;
        const float centerY         = (separator.top + separator.bottom) * 0.5f;
        DxUi::PointerEvent pointer{};
        pointer.action  = DxUi::PointerAction::Down;
        pointer.xPixels = centerX * scale;
        pointer.yPixels = centerY * scale;
        if (! _chrome->DispatchPointer(pointer))
        {
            SelfTestFailure(L"The layers splitter did not take the pointer press.\n");
            return 5;
        }
        pointer.action  = DxUi::PointerAction::Move;
        pointer.xPixels = (centerX - 40.0f) * scale;
        if (! _chrome->DispatchPointer(pointer))
        {
            SelfTestFailure(L"The layers splitter did not take the pointer move.\n");
            return 5;
        }
        // The frame between moves lays the panes out. That bounds change must not snap the drag back.
        (void)_chrome->Prepare(_renderer.Width(), _renderer.Height(), static_cast<float>(windowDpi));
        if (std::fabs(_chrome->LayersWidthDip() - (beforeWidth + 40.0f)) > 0.5f)
        {
            SelfTestFailure(L"A frame during the drag snapped the splitter back.\n");
            return 5;
        }
        pointer.action  = DxUi::PointerAction::Move;
        pointer.xPixels = (centerX - 80.0f) * scale;
        if (! _chrome->DispatchPointer(pointer))
        {
            SelfTestFailure(L"A frame during the drag cancelled the splitter.\n");
            return 5;
        }
        pointer.action = DxUi::PointerAction::Up;
        if (! _chrome->DispatchPointer(pointer))
        {
            SelfTestFailure(L"The layers splitter did not take the pointer release.\n");
            return 5;
        }
        if (! _layoutDirty)
        {
            SelfTestFailure(L"The layers splitter did not report a layout change.\n");
            return 5;
        }
        if (std::fabs(_chrome->LayersWidthDip() - (beforeWidth + 80.0f)) > 0.5f)
        {
            const std::wstring text =
                std::format(L"The layers splitter did not resize the panel: {} DIP, expected {} DIP.\n", _chrome->LayersWidthDip(), beforeWidth + 80.0f);
            SelfTestFailure(text.c_str());
            return 5;
        }
        _layoutDirty = false;
        SyncChrome();
        if (_chrome->HolePixels().width >= before.width)
        {
            SelfTestFailure(L"The canvas hole did not follow the splitter.\n");
            return 5;
        }

        const D2D1_RECT_F well = _chrome->PaletteWellBoundsDip(false);
        pointer.action         = DxUi::PointerAction::Down;
        pointer.xPixels        = (well.left + well.right) * 0.5f * scale;
        pointer.yPixels        = (well.top + well.bottom) * 0.5f * scale;
        bool handled           = _chrome->DispatchPointer(pointer);
        pointer.action         = DxUi::PointerAction::Up;
        handled                = _chrome->DispatchPointer(pointer) && handled;
        if (! handled || ! _chrome->ColorPickerOpen())
        {
            SelfTestFailure(L"The foreground well did not open the color picker.\n");
            return 5;
        }
        const D2D1_RECT_F picker = _chrome->ColorPickerBoundsDip();
        if (picker.bottom > well.top + 1.0f || picker.left < well.right)
        {
            SelfTestFailure(L"The color picker opened at the top of the canvas instead of beside the wells.\n");
            return 5;
        }
        const auto pickerOpening = _chrome->CapturePickerSampleAuthority();
        if (! pickerOpening)
        {
            SelfTestFailure(L"The visible picker has no sampling authority.\n");
            return 5;
        }
        auto sampleAuthority = pickerOpening.value();
        if (! _chrome->ApplySampledPickerColor(sampleAuthority, 0xFF102030u) || ! _chrome->ApplySampledPickerColor(sampleAuthority, 0xFF203040u) ||
            sampleAuthority == pickerOpening.value() || _chrome->PickerColor() != 0xFF203040u)
        {
            SelfTestFailure(L"The picker did not renew its own sampled-color authority.\n");
            return 5;
        }
        std::printf("PASS sampler-authority.picker.own-samples-renew-exact-input-stamp\n");
        auto foreignPicker = sampleAuthority;
        foreignPicker.host = Guid::Generate();
        if (_chrome->ApplySampledPickerColor(foreignPicker, 0xFFFFFFFFu) || _chrome->PickerColor() != 0xFF203040u)
        {
            SelfTestFailure(L"The picker accepted a foreign host's sample.\n");
            return 5;
        }
        std::printf("PASS sampler-authority.picker.foreign-host-refused-without-color-change\n");
        _chrome->SampleColor(0xFF336699u);
        if (_chrome->ApplySampledPickerColor(sampleAuthority, 0xFFFFFFFFu) || _chrome->PickerColor() != 0xFF336699u)
        {
            SelfTestFailure(L"A delayed sample overwrote a newer picker input.\n");
            return 5;
        }
        std::printf("PASS sampler-authority.picker.manual-input-refuses-older-sample\n");
        _chrome->CloseColorPicker(true);
        if (_chrome->ColorPickerOpen() || _session.ForegroundColor() != 0xFF336699u)
        {
            SelfTestFailure(L"The color picker did not commit the foreground color.\n");
            return 5;
        }
        _chrome->OpenColorPicker(PickerTarget::Background, _session.BackgroundColor());
        auto backgroundAuthority = _chrome->CapturePickerSampleAuthority().value();
        _chrome->SampleColor(DocumentSession::kDefaultBackgroundArgb);
        if (_chrome->ApplySampledPickerColor(backgroundAuthority, 0xFF000000u) || _chrome->PickerColor() != DocumentSession::kDefaultBackgroundArgb)
        {
            SelfTestFailure(L"An equal explicit picker input rebound an older sample.\n");
            return 5;
        }
        std::printf("PASS sampler-authority.picker.equal-manual-input-refuses-older-sample\n");
        backgroundAuthority = _chrome->CapturePickerSampleAuthority().value();
        if (! _chrome->ApplySampledPickerColor(backgroundAuthority, 0x00445566u) || _chrome->PickerColor() != 0xFF445566u)
        {
            SelfTestFailure(L"The background picker did not select its own opaque sample.\n");
            return 5;
        }
        std::printf("PASS sampler-authority.picker.background-sample-selects-opaque-chosen-value\n");
        _chrome->SampleColor(0xFF112233u);
        _chrome->SampleColor(0xFF445566u);
        if (_chrome->ApplySampledPickerColor(backgroundAuthority, 0xFF000000u) || _chrome->PickerColor() != 0xFF445566u)
        {
            SelfTestFailure(L"An equal-color picker A-B-A edit rebound an older sample.\n");
            return 5;
        }
        std::printf("PASS sampler-authority.picker.manual-a-b-a-refuses-older-sample\n");
        backgroundAuthority = _chrome->CapturePickerSampleAuthority().value();
        _chrome->SampleColor(0xFF112233u);
        _chrome->CloseColorPicker(false);
        if (_chrome->ColorPickerOpen() || _session.BackgroundColor() != DocumentSession::kDefaultBackgroundArgb)
        {
            SelfTestFailure(L"Cancelling the color picker changed the palette.\n");
            return 5;
        }
        if (_chrome->CapturePickerSampleAuthority() || _chrome->ApplySampledPickerColor(backgroundAuthority, 0xFF000000u))
        {
            SelfTestFailure(L"A closed picker accepted a delayed sample.\n");
            return 5;
        }
        std::printf("PASS sampler-authority.picker.closed-card-refuses-delayed-sample\n");
        _chrome->OpenColorPicker(PickerTarget::Background, _session.BackgroundColor());
        if (_chrome->ApplySampledPickerColor(backgroundAuthority, 0xFF000000u) || _chrome->PickerColor() != DocumentSession::kDefaultBackgroundArgb)
        {
            SelfTestFailure(L"Reopening an equal picker rebound an old sampling opening.\n");
            return 5;
        }
        std::printf("PASS sampler-authority.picker.equal-target-reopen-refuses-older-sample\n");
        _chrome->CloseColorPicker(false);
        if (! RunSamplerIntentHostSelfTest())
            return 5;
        if (RunSamplerHostSelfTest() != 0)
            return 5;
        if (RunSamplerCallerSelfTest() != 0)
            return 5;
        if (RunHueReadbackHostSelfTest() != 0)
            return 5;
        // Palette keys apply while the canvas has focus; the well click and the picker moved focus to chrome.
        _chrome->SetCanvasFocused(true);
        if (! hostKey('X', 0) || _session.ForegroundColor() != DocumentSession::kDefaultBackgroundArgb || _session.BackgroundColor() != 0xFF336699u)
        {
            SelfTestFailure(L"X did not swap the palette.\n");
            return 5;
        }
        if (! hostKey('D', 0) || _chrome->ForegroundColor() != DocumentSession::kDefaultForegroundArgb ||
            _chrome->BackgroundColor() != DocumentSession::kDefaultBackgroundArgb)
        {
            SelfTestFailure(L"D did not reset the palette into the wells.\n");
            return 5;
        }
        // Keys through the window procedure (ApplicationKeyboard.cpp): replacements, text fields, AltGr, the Command
        // List, the menu bar, the Move tool's digits and the chords the chrome shows. It leaves the palette at
        // black over white, the document and the settings as they were.
        traceSelfTest("RunKeyboardSelfTest");
        if (const int keyboard = RunKeyboardSelfTest(); keyboard != 0)
        {
            return keyboard;
        }
        const auto clickPalette = [&](const D2D1_RECT_F& rect)
        {
            pointer.action     = DxUi::PointerAction::Down;
            pointer.xPixels    = (rect.left + rect.right) * 0.5f * scale;
            pointer.yPixels    = (rect.top + rect.bottom) * 0.5f * scale;
            const bool pressed = _chrome->DispatchPointer(pointer);
            pointer.action     = DxUi::PointerAction::Up;
            return _chrome->DispatchPointer(pointer) && pressed;
        };
        if (! clickPalette(_chrome->PaletteHotBoundsDip(false)) || _session.ForegroundColor() != DocumentSession::kDefaultBackgroundArgb ||
            _session.BackgroundColor() != DocumentSession::kDefaultForegroundArgb)
        {
            SelfTestFailure(L"The palette swap hot zone did not invert foreground and background.\n");
            return 5;
        }
        if (! clickPalette(_chrome->PaletteHotBoundsDip(true)) || _session.ForegroundColor() != DocumentSession::kDefaultForegroundArgb ||
            _session.BackgroundColor() != DocumentSession::kDefaultBackgroundArgb)
        {
            SelfTestFailure(L"The palette reset hot zone did not restore black and white.\n");
            return 5;
        }

        _chrome->ShowNotice(L"Merge Down is not implemented yet.");
        const D2D1_RECT_F notice = _chrome->NoticeBoundsDip();
        if (! _chrome->NoticeOpen() || notice.bottom <= notice.top ||
            _chrome->IsCanvasPoint((notice.left + notice.right) * 0.5f * scale, (notice.top + notice.bottom) * 0.5f * scale))
        {
            SelfTestFailure(L"The unimplemented-function notice did not open as an overlay.\n");
            return 5;
        }
        _chrome->CloseNotice();
        if (_chrome->NoticeOpen())
        {
            SelfTestFailure(L"The unimplemented-function notice stayed open.\n");
            return 5;
        }
        const int editsBeforeFilter = _session.history.UndoCount();
        const Guid painted          = InsertPaintedLayer(_session, L"Filter", 16, 16, Vec2{}, 0.0, 0xFFFF0000u);
        if (painted != Guid{} && ! BeginColorEdit(ChromeHost::kCommandGaussianBlur))
        {
            SelfTestFailure(L"Gaussian Blur did not open on a painted layer.\n");
            return 5;
        }
        SyncChrome();
        if (painted != Guid{} && ! _chrome->FilterOptionsVisible())
        {
            SelfTestFailure(L"The Gaussian Blur panel did not show its Radius option.\n");
            return 5;
        }
        CancelColorEditForTest();
        if (! undoTo(editsBeforeFilter))
            return 5;

        const int editsBeforeDrag = _session.history.UndoCount();
        _session.AddBlankLayer();
        SyncChrome();
        const std::vector<HierarchyEntry> beforeRows = _session.LayerRows();
        const D2D1_RECT_F topRow                     = _chrome->LayerRowBoundsDip(0);
        const D2D1_RECT_F lowerRow                   = _chrome->LayerRowBoundsDip(1);
        if (beforeRows.size() < 2 || topRow.bottom <= topRow.top || lowerRow.bottom <= lowerRow.top)
        {
            SelfTestFailure(L"The layers tree did not lay out two rows to drag.\n");
            return 5;
        }
        const Guid dragged = beforeRows[0].id;
        (void)_chrome->Prepare(_renderer.Width(), _renderer.Height(), static_cast<float>(windowDpi));
        DxUi::PointerEvent drag{};
        drag.action  = DxUi::PointerAction::Down;
        drag.xPixels = (topRow.left + topRow.right) * 0.5f * scale;
        drag.yPixels = (topRow.top + topRow.bottom) * 0.5f * scale;
        if (! _chrome->DispatchPointer(drag))
        {
            const std::wstring missed = std::format(L"The layers tree did not take the drag press at {:.1f},{:.1f} "
                                                    L"(row {:.1f},{:.1f}-{:.1f},{:.1f}, hit {}).\n",
                                                    drag.xPixels,
                                                    drag.yPixels,
                                                    topRow.left,
                                                    topRow.top,
                                                    topRow.right,
                                                    topRow.bottom,
                                                    _chrome->HitKindForTest(drag.xPixels, drag.yPixels));
            SelfTestFailure(missed.c_str());
            return 5;
        }
        drag.action  = DxUi::PointerAction::Move;
        drag.xPixels = (lowerRow.left + lowerRow.right) * 0.5f * scale;
        drag.yPixels = (lowerRow.bottom - 3.0f) * scale;
        if (! _chrome->DispatchPointer(drag))
        {
            SelfTestFailure(L"The layers tree did not take the drag move.\n");
            return 5;
        }
        drag.action = DxUi::PointerAction::Up;
        if (! _chrome->DispatchPointer(drag))
        {
            SelfTestFailure(L"The layers tree did not take the drag release.\n");
            return 5;
        }
        const std::vector<HierarchyEntry> afterRows = _session.LayerRows();
        if (afterRows.empty() || afterRows[0].id == dragged)
        {
            SelfTestFailure(L"Dragging a layer did not reorder it.\n");
            return 5;
        }
        if (! undoTo(editsBeforeDrag))
            return 5;
        SyncChrome();

        if (! _chrome->RequestLayerOpacity(50.0))
        {
            SelfTestFailure(L"The opacity stepper refused a value.\n");
            return 5;
        }
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
        {
            SelfTestFailure(L"The opacity stepper did not acknowledge its worker.\n");
            return 5;
        }
        const ImageLayer* layer = _session.ActiveLayer();
        if (layer == nullptr || std::fabs(layer->opacity - 0.5) > 1e-9 || ! _session.history.CanUndo() || _session.history.UndoName() != L"Layer Opacity")
        {
            SelfTestFailure(L"The opacity stepper did not record an undoable edit.\n");
            return 5;
        }
    }

    // Move tool: the transform box, a pointer drag, Free Transform with the header actions, flips and keys are wired.
    {
        InsertPaintedLayer(_session, L"Painted", 200, 150, Vec2{300, 200}, 0.0, 0xFF2F6FB0u);
        DocumentChanged();
        if (! _overlayGeometry.has_value())
        {
            SelfTestFailure(L"The Move tool did not show a transform box for a painted layer.\n");
            return 5;
        }
        const CanvasHole hole       = _chrome->HolePixels();
        const ImageLayer* layer     = _session.ActiveLayer();
        const LayerTransform before = layer->transform;
        const Vec2 center           = _viewport.ViewFromDocument(before.Center(), DocumentSize());
        const auto pointer          = [&](UINT message, double x, double y)
        { OnPointer(message, 0, MAKELPARAM(static_cast<int>(hole.left + x), static_cast<int>(hole.top + y))); };
        pointer(WM_LBUTTONDOWN, center.x, center.y);
        pointer(WM_MOUSEMOVE, center.x + 40.0, center.y + 24.0);
        pointer(WM_LBUTTONUP, center.x + 40.0, center.y + 24.0);
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
        {
            SelfTestFailure(L"The transform pointer release did not acknowledge its worker.\n");
            return 5;
        }
        layer = _session.ActiveLayer();
        if (std::holds_alternative<MoveToolDrag>(_drag) || layer == nullptr || layer->transform.origin.x <= before.origin.x ||
            layer->transform.origin.y <= before.origin.y || _session.PendingTransformEdit().has_value() || _session.history.UndoName() != L"Transform Layer")
        {
            SelfTestFailure(L"Dragging with the Move tool did not move the layer as one history entry.\n");
            return 5;
        }
        hostCommand(ChromeHost::kCommandFreeTransform);
        OnTransformAction(TransformAction::SetRotation, 30.0);
        if (! _session.PendingTransformEdit().has_value() || _session.PendingTransformEdit()->draft.rotation != 30.0 ||
            _session.ActiveLayer()->transform.rotation != 0.0)
        {
            SelfTestFailure(L"Free Transform did not preview a typed rotation.\n");
            return 5;
        }
        OnTransformAction(TransformAction::Apply, 0.0);
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
        {
            SelfTestFailure(L"The transform header Apply did not acknowledge its worker.\n");
            return 5;
        }
        if (_session.PendingTransformEdit().has_value() || _session.ActiveLayer()->transform.rotation != 30.0)
        {
            SelfTestFailure(L"Apply did not commit the typed rotation.\n");
            return 5;
        }
        hostCommand(ChromeHost::kCommandFreeTransform);
        OnTransformAction(TransformAction::SetX, 999.0);
        _chrome->SetCanvasFocused(true);
        if (! hostKey(VK_ESCAPE, 0) || _session.PendingTransformEdit().has_value() || _session.ActiveLayer()->transform.origin.x == 999.0)
        {
            SelfTestFailure(L"Escape did not cancel the pending transform.\n");
            return 5;
        }
        const double x = _session.ActiveLayer()->transform.origin.x;
        if (! hostKey(VK_RIGHT, MK_SHIFT) || _session.ActiveLayer()->transform.origin.x != x + 10.0)
        {
            SelfTestFailure(L"Shift+Right did not nudge the layer by ten pixels.\n");
            return 5;
        }
        hostCommand(ChromeHost::kCommandFlipCanvasHorizontal);
        if (! _session.ActiveLayer()->transform.flipX || _session.history.UndoName() != L"Flip Canvas Horizontal")
        {
            SelfTestFailure(L"Flip Canvas Horizontal did not mirror the layer.\n");
            return 5;
        }
        hostCommand(ChromeHost::kCommandFlipLayerVertical);
        if (! _session.ActiveLayer()->transform.flipY || _session.history.UndoName() != L"Flip Vertical")
        {
            SelfTestFailure(L"Flip Layer Vertical did not mirror the layer.\n");
            return 5;
        }
    }

    // Selection tools: a marquee drag, Shift adding, M switching the shape, an outline move, a click deselecting,
    // the wand, the Select menu keys, a polygonal lasso closed with Enter, Expand from the header and Escape.
    {
        RedPrismTestViewport::FrameActualPixelsAtOrigin(_viewport, DocumentSize());
        SyncChrome();
        const CanvasHole hole = _chrome->HolePixels();
        const auto pointer    = [&](UINT message, WPARAM wParam, double documentX, double documentY)
        {
            const Vec2 view = _viewport.ViewFromDocument(Vec2{documentX, documentY}, DocumentSize());
            OnPointer(message, wParam, MAKELPARAM(static_cast<int>(std::lround(hole.left + view.x)), static_cast<int>(std::lround(hole.top + view.y))));
        };
        const auto bounds = [&]() -> std::optional<SelectionBounds>
        {
            const std::optional<DocumentSelection>& selection = _session.Selection();
            return selection.has_value() ? selection->Bounds() : std::nullopt;
        };
        const auto closeTo = [](double a, double b) { return std::fabs(a - b) <= 2.0; };
        OnTool(EditorTool::Marquee);
        _chrome->SetCanvasFocused(true);
        pointer(WM_LBUTTONDOWN, 0, 40.0, 40.0);
        pointer(WM_MOUSEMOVE, MK_LBUTTON, 120.0, 100.0);
        pointer(WM_LBUTTONUP, 0, 120.0, 100.0);
        std::optional<SelectionBounds> box = bounds();
        if (! box.has_value() || ! closeTo(box->minX, 40.0) || ! closeTo(box->minY, 40.0) || ! closeTo(box->maxX, 120.0) || ! closeTo(box->maxY, 100.0) ||
            _session.history.UndoName() != L"Rectangular Marquee" || _session.PendingLasso().has_value())
        {
            std::fprintf(stderr,
                         "self-test.marquee synthetic=%u shift=%u control=%u alt=%u tool=%u kind=%u selected=%u "
                         "bounds=%.3f,%.3f,%.3f,%.3f pending-lasso=%u history-busy=%u host-active=%u host-queued=%zu\n",
                         KeyboardState::Detail::g_synthetic.active ? 1u : 0u,
                         KeyboardState::Held(VK_SHIFT) ? 1u : 0u,
                         KeyboardState::Held(VK_CONTROL) ? 1u : 0u,
                         KeyboardState::Held(VK_MENU) ? 1u : 0u,
                         static_cast<unsigned int>(_tool),
                         static_cast<unsigned int>(_session.marqueeKind),
                         box.has_value() ? 1u : 0u,
                         box ? box->minX : 0.0,
                         box ? box->minY : 0.0,
                         box ? box->maxX : 0.0,
                         box ? box->maxY : 0.0,
                         _session.PendingLasso().has_value() ? 1u : 0u,
                         _historyWork.Busy() ? 1u : 0u,
                         _activeHostRequest.has_value() ? 1u : 0u,
                         _hostRequests.Size());
            SelfTestFailure(L"Dragging the Marquee did not select a whole-pixel rectangle.\n");
            return 5;
        }
        pointer(WM_LBUTTONDOWN, MK_SHIFT, 200.0, 40.0);
        pointer(WM_MOUSEMOVE, MK_LBUTTON | MK_SHIFT, 280.0, 100.0);
        pointer(WM_LBUTTONUP, MK_SHIFT, 280.0, 100.0);
        box = bounds();
        if (! box.has_value() || ! closeTo(box->minX, 40.0) || ! closeTo(box->maxX, 280.0) || ! closeTo(box->maxY, 100.0))
        {
            SelfTestFailure(L"Shift-dragging the Marquee did not add a second rectangle.\n");
            return 5;
        }
        if (! hostKey('M', 0, false) || _session.marqueeKind != LassoKind::Ellipse || ! hostKey('M', 0, true) || _session.marqueeKind != LassoKind::Ellipse ||
            ! hostKey('M', 0, false) || _session.marqueeKind != LassoKind::Rectangle)
        {
            SelfTestFailure(L"M did not switch the Marquee's shape exactly once per press.\n");
            return 5;
        }
        const double before = box->minX;
        pointer(WM_LBUTTONDOWN, 0, 60.0, 60.0);
        pointer(WM_MOUSEMOVE, MK_LBUTTON, 90.0, 70.0);
        pointer(WM_LBUTTONUP, 0, 90.0, 70.0);
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
            return 5;
        box = bounds();
        if (! box.has_value() || ! closeTo(box->minX, before + 30.0) || _session.history.UndoName() != L"Move Selection" || _session.IsMovingSelection())
        {
            SelfTestFailure(L"Dragging inside the selection did not move its outline as one entry.\n");
            return 5;
        }
        // Escape during an outline drag puts the outline back and ends the drag, and so does Ctrl+Z, history staying
        // where it was either way (RF-904): the release that follows neither moves nor deselects.
        {
            const std::optional<SelectionBounds> placed = bounds();
            const int entries                           = _session.history.UndoCount();
            const auto dragThen                         = [&](UINT key, UINT modifiers)
            {
                pointer(WM_LBUTTONDOWN, 0, 100.0, 70.0);
                pointer(WM_MOUSEMOVE, MK_LBUTTON, 130.0, 90.0);
                const bool dragged = _session.IsMovingSelection() && bounds() != placed;
                const bool taken   = hostKey(key, modifiers);
                const bool restored =
                    ! _session.IsMovingSelection() && bounds() == placed && _session.history.UndoCount() == entries && _session.history.CanUndo();
                pointer(WM_MOUSEMOVE, MK_LBUTTON, 150.0, 100.0);
                pointer(WM_LBUTTONUP, 0, 150.0, 100.0);
                return dragged && taken && restored && bounds() == placed && _session.history.UndoCount() == entries;
            };
            const bool escaped = dragThen(VK_ESCAPE, 0);
            const bool undone  = dragThen('Z', MK_CONTROL);
            if (! escaped || ! undone)
            {
                SelfTestFailure(std::format(L"Escape or Ctrl+Z during an outline drag did not put the outline back "
                                            L"(Escape {}, Ctrl+Z {}).\n",
                                            escaped,
                                            undone)
                                    .c_str());
                return 5;
            }
        }
        pointer(WM_LBUTTONDOWN, 0, 100.0, 70.0);
        pointer(WM_LBUTTONUP, 0, 100.0, 70.0);
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
            return 5;
        if (_session.Selection().has_value() || _session.history.UndoName() != L"Deselect")
        {
            SelfTestFailure(L"A click inside the selection did not deselect.\n");
            return 5;
        }
        const Guid swatchId      = InsertPaintedLayer(_session, L"Swatch", 120, 80, Vec2{40, 40}, 0.0, 0xFFE58A2Eu);
        const ImageLayer* swatch = _session.ActiveLayer();
        if (swatchId == Guid{} || swatch == nullptr || swatch->id != swatchId)
        {
            SelfTestFailure(L"The Magic Wand Swatch layer was not inserted and made active.\n");
            return 5;
        }
        DocumentChanged();
        {
            _traceWandForTest     = true;
            const auto clearTrace = wil::scope_exit([this]() noexcept { _traceWandForTest = false; });
            OnTool(EditorTool::Wand);
            std::printf("WAND FIXTURE before-pointer tool=%u queued=%zu active=%d history_busy=%d opacity=%d "
                        "all_layers=%d tolerance=%d\n",
                        static_cast<unsigned int>(_tool),
                        _hostRequests.Size(),
                        _activeHostRequest.has_value(),
                        _historyWork.Busy(),
                        _opacityEdit.has_value(),
                        _session.wandSettings.sampleAllLayers,
                        _session.wandSettings.tolerance);
            const Vec2 expectedView = _viewport.ViewFromDocument(Vec2{100.0, 80.0}, DocumentSize());
            const LPARAM clickLParam =
                MAKELPARAM(static_cast<int>(std::lround(hole.left + expectedView.x)), static_cast<int>(std::lround(hole.top + expectedView.y)));
            const std::uint64_t generationBeforeClick  = _session.Generation();
            const WandSettings wandSettingsBeforeClick = _session.wandSettings;
            const bool antialiasedBeforeClick          = _session.selectionAntialiased;
            pointer(WM_LBUTTONDOWN, 0, 100.0, 80.0);
            pointer(WM_LBUTTONUP, 0, 100.0, 80.0);
            const SettleResult wandSettleResult = SettleJobs(_jobs, 10000, DispatchMessageThunk, this);
            if (wandSettleResult != SettleResult::Settled)
            {
                const wchar_t* reason = wandSettleResult == SettleResult::TimedOut
                                            ? L"WAND fixture: job settlement timed out.\n"
                                            : (wandSettleResult == SettleResult::Quit ? L"WAND fixture: job settlement received WM_QUIT.\n"
                                                                                      : L"WAND fixture: job settlement failed.\n");
                SelfTestFailure(reason);
                return 5;
            }
            box = bounds();
            if (! box.has_value() || *box != SelectionBounds{40.0, 40.0, 160.0, 120.0} || _session.history.UndoName() != L"Magic Wand")
            {
                const auto actual                = box.value_or(SelectionBounds{});
                const ImageLayer* active         = _session.ActiveLayer();
                const bool hasRaster             = active != nullptr && active->asset.has_value();
                const int rasterWidth            = hasRaster ? active->asset->image.Width() : 0;
                const int rasterHeight           = hasRaster ? active->asset->image.Height() : 0;
                const std::wstring activeLayerId = active != nullptr ? active->id.ToString() : L"<none>";
                const std::wstring undoName      = _session.history.UndoName();
                std::fprintf(stderr,
                             "WAND SWATCH failure bounds_present=%d bounds=[%.3f,%.3f,%.3f,%.3f] "
                             "undo='%ls' active_id='%ls' inserted_id='%ls' raster_present=%d raster=%dx%d "
                             "origin=(%.3f,%.3f) rotation=%.3f wand={tolerance=%d sample_size=%d radius=%d "
                             "contiguous=%d sample_all_layers=%d antialiased=%d} generation_before=%llu "
                             "generation_after=%llu down_lParam=0x%08lX down_client=(%d,%d) "
                             "up_lParam=0x%08lX up_client=(%d,%d) expected_document_click=(100,80)\n",
                             box.has_value(),
                             actual.minX,
                             actual.minY,
                             actual.maxX,
                             actual.maxY,
                             undoName.c_str(),
                             activeLayerId.c_str(),
                             swatchId.ToString().c_str(),
                             hasRaster,
                             rasterWidth,
                             rasterHeight,
                             active != nullptr ? active->transform.origin.x : 0.0,
                             active != nullptr ? active->transform.origin.y : 0.0,
                             active != nullptr ? active->transform.rotation : 0.0,
                             wandSettingsBeforeClick.tolerance,
                             static_cast<int>(wandSettingsBeforeClick.sampleSize),
                             wandSettingsBeforeClick.Radius(),
                             wandSettingsBeforeClick.contiguous,
                             wandSettingsBeforeClick.sampleAllLayers,
                             antialiasedBeforeClick,
                             static_cast<unsigned long long>(generationBeforeClick),
                             static_cast<unsigned long long>(_session.Generation()),
                             static_cast<unsigned long>(static_cast<std::uint32_t>(clickLParam)),
                             static_cast<int>(static_cast<short>(LOWORD(clickLParam))),
                             static_cast<int>(static_cast<short>(HIWORD(clickLParam))),
                             static_cast<unsigned long>(static_cast<std::uint32_t>(clickLParam)),
                             static_cast<int>(static_cast<short>(LOWORD(clickLParam))),
                             static_cast<int>(static_cast<short>(HIWORD(clickLParam))));
                SelfTestFailure(std::format(L"The Magic Wand did not select the painted layer's pixels exactly "
                                            L"(has bounds {}, [{}, {}, {}, {}], history '{}', tool {}, queued {}, "
                                            L"active {}, history busy {}, opacity {}, host error {:08X}).\n",
                                            box.has_value(),
                                            actual.minX,
                                            actual.minY,
                                            actual.maxX,
                                            actual.maxY,
                                            _session.history.UndoName(),
                                            static_cast<unsigned int>(_tool),
                                            _hostRequests.Size(),
                                            _activeHostRequest.has_value(),
                                            _historyWork.Busy(),
                                            _opacityEdit.has_value(),
                                            static_cast<std::uint32_t>(_hostExecutionError))
                                    .c_str());
                return 5;
            }
        }
        if (! hostKey('I', MK_CONTROL | MK_SHIFT) || _session.history.UndoName() != L"Inverse" || ! hostKey('A', MK_CONTROL) ||
            _session.history.UndoName() != L"Select All" || bounds() != SelectionBounds{0.0, 0.0, DocumentSize().x, DocumentSize().y} ||
            ! hostKey('D', MK_CONTROL) || _session.Selection().has_value() || _session.history.UndoName() != L"Deselect")
        {
            SelfTestFailure(L"Ctrl+Shift+I, Ctrl+A and Ctrl+D did not drive the Select menu.\n");
            return 5;
        }
        OnTool(EditorTool::Lasso);
        _session.lassoKind = LassoKind::Polygonal;
        pointer(WM_LBUTTONDOWN, 0, 300.0, 300.0);
        pointer(WM_LBUTTONUP, 0, 300.0, 300.0);
        pointer(WM_LBUTTONDOWN, 0, 400.0, 300.0);
        pointer(WM_LBUTTONUP, 0, 400.0, 300.0);
        pointer(WM_LBUTTONDOWN, 0, 400.0, 400.0);
        pointer(WM_LBUTTONUP, 0, 400.0, 400.0);
        if (! _session.PendingLasso().has_value() || _session.PendingLasso()->PointCount() != 3 || ! hostKey(VK_RETURN, 0) ||
            _session.PendingLasso().has_value() || _session.history.UndoName() != L"Polygonal Lasso")
        {
            SelfTestFailure(L"Polygonal lasso clicks and Enter did not close an outline.\n");
            return 5;
        }
        OnSelectionAction(SelectionAction::SetExpandAmount, 5.0);
        OnSelectionAction(SelectionAction::Expand, 0.0);
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
            return 5;
        box = bounds();
        if (_session.history.UndoName() != L"Expand Selection" || ! box.has_value() || ! closeTo(box->minX, 295.0))
        {
            SelfTestFailure(L"Expand from the header did not grow the selection by five pixels.\n");
            return 5;
        }
        pointer(WM_LBUTTONDOWN, 0, 500.0, 500.0);
        pointer(WM_LBUTTONUP, 0, 500.0, 500.0);
        if (! _session.PendingLasso().has_value() || ! hostKey(VK_ESCAPE, 0) || _session.PendingLasso().has_value())
        {
            SelfTestFailure(L"Escape did not cancel the lasso outline in progress.\n");
            return 5;
        }
        OnTool(EditorTool::Move);
    }

    // Brush and Eraser: a stroke through the compute engine commits one sparse entry that never assembles its
    // pixels, the eraser clears them, [ and ] and the digit keys change the tip, Escape drops a stroke.
    {
        OnTool(EditorTool::Brush);
        _chrome->SetCanvasFocused(true);
        // The selection block leaves a lasso outline behind, and strokes are clipped to the selection.
        hostCommand(ChromeHost::kCommandDeselect);
        hostCommand(ChromeHost::kCommandNewLayer);
        _session.brushSettings = BrushSettings{30, 1, 1, 0, 0, 1};
        RedPrismTestViewport::FrameActualPixelsAtOrigin(_viewport, DocumentSize());
        SyncChrome();
        const CanvasHole hole    = _chrome->HolePixels();
        bool pointerAcknowledged = true;
        const auto pointer       = [&](UINT message, WPARAM wParam, double documentX, double documentY)
        {
            const Vec2 view = _viewport.ViewFromDocument(Vec2{documentX, documentY}, DocumentSize());
            OnPointer(message, wParam, MAKELPARAM(static_cast<int>(std::lround(hole.left + view.x)), static_cast<int>(std::lround(hole.top + view.y))));
            // These compatibility fixtures inspect completed previews/edits. The separate event-gated opening
            // suite proves that the real callback returns before the worker and keeps view input live.
            pointerAcknowledged = SettleJobs(_jobs, 10000, DispatchMessageThunk, this) == SettleResult::Settled && pointerAcknowledged;
        };
        const auto pixelAt = [&](int x, int y, std::array<int, 4>& out) -> bool
        {
            (void)_renderer.Render(_chrome.get(), &_composition, &_viewport, _session.DisplayDocument());
            std::vector<std::uint8_t> bgra;
            UINT width  = 0;
            UINT height = 0;
            if (FAILED(_composition.Readback(bgra, width, height)) || x < 0 || y < 0 || static_cast<UINT>(x) >= width || static_cast<UINT>(y) >= height)
            {
                return false;
            }
            const std::size_t index = (static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x)) * 4u;
            out                     = {bgra[index], bgra[index + 1], bgra[index + 2], bgra[index + 3]};
            return true;
        };
        if (! _brushEngine.Ready())
        {
            SelfTestFailure(L"The brush compute engine did not initialize on the WARP device.\n");
            return 5;
        }
        std::array<int, 4> before{};
        std::array<int, 4> besideBefore{};
        if (! pixelAt(300, 600, before) || ! pixelAt(300, 500, besideBefore))
        {
            SelfTestFailure(L"The canvas could not be read back before the stroke.\n");
            return 5;
        }
        pointer(WM_LBUTTONDOWN, 0, 200.0, 600.0);
        if (! pointerAcknowledged || _session.PendingBrush() == nullptr || ! _composition.HasStroke())
        {
            SelfTestFailure(L"Pressing with the Brush did not start a stroke with a live preview.\n");
            return 5;
        }
        pointer(WM_MOUSEMOVE, MK_LBUTTON, 400.0, 600.0);
        std::array<int, 4> live{};
        if (! pixelAt(300, 600, live) || live[2] < 250 || live[1] > 5 || live[0] > 5 || live[3] < 250)
        {
            SelfTestFailure(L"The live stroke did not show red paint on the canvas.\n");
            return 5;
        }
        pointer(WM_LBUTTONUP, 0, 400.0, 600.0);
        const ImageLayer* painted = _session.ActiveLayer();
        if (_session.PendingBrush() != nullptr || _composition.HasStroke() || painted == nullptr || ! painted->asset.has_value() ||
            ! painted->asset->image.IsSparse() || painted->asset->image.IsMaterialized() || _session.history.UndoName() != L"Brush Stroke")
        {
            SelfTestFailure(L"Releasing the Brush did not commit one sparse Brush Stroke entry.\n");
            return 5;
        }
        std::array<int, 4> committed{};
        std::array<int, 4> beside{};
        if (! pixelAt(300, 600, committed) || committed[2] < 250 || committed[3] < 250 || ! pixelAt(300, 500, beside) || beside != besideBefore ||
            painted->asset->image.IsMaterialized())
        {
            SelfTestFailure(L"The committed stroke did not draw from the adopted texture.\n");
            return 5;
        }
        OnTool(EditorTool::Eraser);
        pointer(WM_LBUTTONDOWN, 0, 300.0, 600.0);
        pointer(WM_LBUTTONUP, 0, 300.0, 600.0);
        std::array<int, 4> erased{};
        if (_session.history.UndoName() != L"Erase" || ! pixelAt(300, 600, erased) || erased != before)
        {
            SelfTestFailure(L"The Eraser did not clear the painted pixels.\n");
            return 5;
        }
        OnTool(EditorTool::Brush);
        _session.brushSettings.diameter = 30;
        if (! hostKey(VK_OEM_6, 0) || _session.brushSettings.diameter != 36 || ! hostKey(VK_OEM_4, MK_SHIFT) || _session.brushSettings.hardness != 0.75 ||
            ! hostKey('5', 0) || _session.brushSettings.opacity != 0.5)
        {
            SelfTestFailure(L"The bracket and digit keys did not change the brush tip.\n");
            return 5;
        }
        pointer(WM_LBUTTONDOWN, 0, 500.0, 500.0);
        if (_session.PendingBrush() == nullptr || ! hostKey(VK_ESCAPE, 0) || _session.PendingBrush() != nullptr || _composition.HasStroke() ||
            _session.history.UndoName() != L"Erase")
        {
            SelfTestFailure(L"Escape did not drop the stroke in progress.\n");
            return 5;
        }
        pointer(WM_LBUTTONDOWN, 0, 500.0, 500.0);
        if (_session.PendingBrush() == nullptr || _composition.HasStroke() == false)
        {
            SelfTestFailure(L"The stroke for Undo was not live.\n");
            return 5;
        }
        const int undoBeforeStroke = _session.history.UndoCount();
        if (! hostKey('Z', MK_CONTROL) || _session.PendingBrush() != nullptr || _composition.HasStroke() || _session.history.UndoCount() != undoBeforeStroke)
        {
            SelfTestFailure(L"Ctrl+Z did not drop the stroke without moving history.\n");
            return 5;
        }
        pointer(WM_LBUTTONUP, 0, 500.0, 500.0);
        if (_session.history.UndoCount() != undoBeforeStroke || _session.PendingBrush() != nullptr)
        {
            SelfTestFailure(L"Mouse-up after Undo painted the cancelled stroke.\n");
            return 5;
        }
        // The save prompt counts a live stroke as a change, so a clean document with one still asks; Cancel leaves
        // the stroke live (nothing settles before the answer), and the release then records it.
        _session.history.MarkSaved();
        pointer(WM_LBUTTONDOWN, 0, 520.0, 500.0);
        _forcedDiscard         = false;
        const int beforePrompt = _session.history.UndoCount();
        const bool stayed      = AskDiscardChanges() == Prompts::Answer::Cancel;
        _forcedDiscard.reset();
        const bool strokeLive = _session.PendingBrush() != nullptr;
        pointer(WM_LBUTTONUP, 0, 520.0, 500.0);
        if (! pointerAcknowledged || ! stayed || ! strokeLive || _session.history.UndoCount() != beforePrompt + 1 ||
            _session.history.UndoName() != L"Brush Stroke")
        {
            SelfTestFailure(L"The save prompt did not ask for a live stroke on a clean document, or its Cancel did "
                            L"not leave the stroke live.\n");
            return 5;
        }
        OnTool(EditorTool::Move);
    }

    // Retouch tools: Clone Stamp copies from a source, Spot Healing blends the copy away, Smudge and Blur commit
    // their entries, a Gradient previews until Enter and takes the digit keys, a Shape drag adds a layer, Shift-U
    // switches the kind, Escape drops a draft, and the Eyedropper reads the canvas into the foreground.
    {
        OnTool(EditorTool::Brush);
        _chrome->SetCanvasFocused(true);
        InsertPaintedLayer(_session, L"Plate", 300, 300, Vec2{0, 0}, 0.0, 0xFF808080u);
        RedPrismTestViewport::FrameActualPixelsAtOrigin(_viewport, DocumentSize());
        SyncChrome();
        const CanvasHole hole    = _chrome->HolePixels();
        bool pointerAcknowledged = true;
        const auto pointer       = [&](UINT message, WPARAM wParam, double documentX, double documentY)
        {
            const Vec2 view = _viewport.ViewFromDocument(Vec2{documentX, documentY}, DocumentSize());
            OnPointer(message, wParam, MAKELPARAM(static_cast<int>(std::lround(hole.left + view.x)), static_cast<int>(std::lround(hole.top + view.y))));
            // These compatibility fixtures inspect completed previews/edits. The separate event-gated opening
            // suite proves that the real callback returns before the worker and keeps view input live.
            pointerAcknowledged = SettleJobs(_jobs, 10000, DispatchMessageThunk, this) == SettleResult::Settled && pointerAcknowledged;
        };
        const auto pixelAt = [&](int x, int y, std::array<int, 4>& out) -> bool
        {
            (void)_renderer.Render(_chrome.get(), &_composition, &_viewport, _session.DisplayDocument());
            std::vector<std::uint8_t> bgra;
            UINT width  = 0;
            UINT height = 0;
            if (FAILED(_composition.Readback(bgra, width, height)) || x < 0 || y < 0 || static_cast<UINT>(x) >= width || static_cast<UINT>(y) >= height)
            {
                return false;
            }
            const std::size_t index = (static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x)) * 4u;
            out                     = {bgra[index], bgra[index + 1], bgra[index + 2], bgra[index + 3]};
            return true;
        };
        // A red mark to copy.
        _session.brushMode     = BrushToolMode::Paint;
        _session.brushSettings = BrushSettings{12, 1, 1, 0, 0, 1};
        pointer(WM_LBUTTONDOWN, 0, 100.0, 100.0);
        pointer(WM_LBUTTONUP, 0, 100.0, 100.0);
        std::array<int, 4> mark{};
        if (! pointerAcknowledged || _session.history.UndoName() != L"Brush Stroke" || ! pixelAt(100, 100, mark) || mark[2] < 250 || mark[1] > 5)
        {
            SelfTestFailure(L"The red mark for the retouch block did not paint.\n");
            return 5;
        }
        // Clone Stamp: its own soft tip, nothing without a source, then a stamp of the mark elsewhere.
        OnTool(EditorTool::Clone);
        if (_session.brushSettings.hardness != 0 || _session.brushSettings.diameter != 40)
        {
            SelfTestFailure(L"Clone Stamp did not get its own soft tip.\n");
            return 5;
        }
        _session.brushSettings = BrushSettings{12, 1, 0, 0, 0, 1};
        pointer(WM_LBUTTONDOWN, 0, 200.0, 200.0);
        pointer(WM_LBUTTONUP, 0, 200.0, 200.0);
        if (_session.history.UndoName() != L"Brush Stroke" || _session.PendingBrush() != nullptr)
        {
            SelfTestFailure(L"Clone Stamp stamped without a source.\n");
            return 5;
        }
        _session.SetCloneSource(Vec2{100, 100});
        pointer(WM_LBUTTONDOWN, 0, 200.0, 200.0);
        pointer(WM_MOUSEMOVE, MK_LBUTTON, 260.0, 200.0);
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
        {
            SelfTestFailure(L"Clone Stamp's admitted source did not acknowledge before the live crosshair check.\n");
            return 5;
        }
        const std::optional<D2D1_POINT_2F> sourceMark = _chrome->CloneSourceMarkDip();
        const Vec2 sourceView                         = _viewport.ViewFromDocument(Vec2{160, 100}, DocumentSize());
        const float sourceDip                         = _chrome->LayoutDpi() > 0.0f ? 96.0f / _chrome->LayoutDpi() : 1.0f;
        if (! sourceMark.has_value() || std::fabs(sourceMark->x - sourceView.x * sourceDip) > 1.5 || std::fabs(sourceMark->y - sourceView.y * sourceDip) > 1.5)
        {
            SelfTestFailure(L"Clone Stamp's source crosshair did not follow the stroke.\n");
            return 5;
        }
        pointer(WM_LBUTTONUP, 0, 260.0, 200.0);
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
        {
            SelfTestFailure(L"Clone Stamp's accepted release did not acknowledge.\n");
            return 5;
        }
        std::array<int, 4> stamped{};
        if (_session.history.UndoName() != L"Clone Stamp" || ! pixelAt(200, 200, stamped) || stamped[2] < 250 || stamped[1] > 5)
        {
            SelfTestFailure(L"Clone Stamp did not copy the mark.\n");
            return 5;
        }
        // Spot Healing blends the stamped mark into the plate.
        OnTool(EditorTool::Heal);
        _session.brushSettings = BrushSettings{24, 1, 0, 0, 0, 1};
        pointer(WM_LBUTTONDOWN, 0, 200.0, 200.0);
        pointer(WM_MOUSEMOVE, MK_LBUTTON, 200.5, 200.0);
        pointer(WM_LBUTTONUP, 0, 200.5, 200.0);
        std::array<int, 4> healed{};
        if (_session.history.UndoName() != L"Spot Healing" || ! pixelAt(200, 200, healed) || healed[2] - healed[1] >= 30)
        {
            SelfTestFailure(L"Spot Healing did not blend the mark away.\n");
            return 5;
        }
        // Smear: Smudge drags the red along through a live warp; Blur commits its own entry.
        OnTool(EditorTool::Smear);
        _session.smearMode     = SmearMode::Smudge;
        _session.brushSettings = BrushSettings{10, 0.5, 0, 0, 0, 0.8};
        pointer(WM_LBUTTONDOWN, 0, 100.0, 100.0);
        pointer(WM_MOUSEMOVE, MK_LBUTTON, 130.0, 100.0);
        if (_session.PendingWarp() == nullptr || ! _composition.HasStroke())
        {
            SelfTestFailure(L"Smudge did not start a warp with a live preview.\n");
            return 5;
        }
        pointer(WM_LBUTTONUP, 0, 130.0, 100.0);
        std::array<int, 4> smudged{};
        if (_session.HasPendingWarp() || _session.history.UndoName() != L"Smudge" || ! pixelAt(115, 100, smudged) || smudged[2] <= smudged[0])
        {
            SelfTestFailure(L"Smudge did not drag the red mark along.\n");
            return 5;
        }
        _session.smearMode = SmearMode::Blur;
        pointer(WM_LBUTTONDOWN, 0, 100.0, 100.0);
        pointer(WM_LBUTTONUP, 0, 100.0, 100.0);
        if (! pointerAcknowledged || _session.history.UndoName() != L"Blur")
        {
            SelfTestFailure(L"Blur did not commit.\n");
            return 5;
        }
        // Gradient: a drag previews, a digit sets its opacity, Enter applies one entry.
        OnTool(EditorTool::Gradient);
        _session.SetForegroundColor(0xFF000000u);
        _session.SetBackgroundColor(0xFFFFFFFFu);
        _session.gradientSettings = GradientSettings{};
        const int beforeGradient  = _session.history.UndoCount();
        pointer(WM_LBUTTONDOWN, 0, 10.0, 250.0);
        pointer(WM_MOUSEMOVE, MK_LBUTTON, 290.0, 250.0);
        pointer(WM_LBUTTONUP, 0, 290.0, 250.0);
        std::array<int, 4> pendingPixel{};
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled || _session.PendingGradient() == nullptr ||
            ! _composition.HasStroke() || ! pixelAt(20, 250, pendingPixel) || pendingPixel[2] > 40 || _session.history.UndoCount() != beforeGradient)
        {
            SelfTestFailure(L"Dragging the Gradient did not show a pending line on the canvas.\n");
            return 5;
        }
        if (! hostKey('5', 0) || _session.gradientSettings.opacity != 0.5)
        {
            SelfTestFailure(L"The digit keys did not set the gradient opacity.\n");
            return 5;
        }
        if (! hostKey(VK_RETURN, 0) || SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled || _session.PendingGradient() != nullptr ||
            _composition.HasStroke() || _session.history.UndoCount() != beforeGradient + 1 || _session.history.UndoName() != L"Gradient")
        {
            SelfTestFailure(L"Enter did not apply the gradient as one entry.\n");
            return 5;
        }
        std::array<int, 4> gradientStart{};
        std::array<int, 4> gradientEnd{};
        if (! pixelAt(20, 250, gradientStart) || ! pixelAt(280, 250, gradientEnd) || gradientStart[2] >= gradientEnd[2])
        {
            SelfTestFailure(L"The committed gradient did not darken its start more than its end.\n");
            return 5;
        }
        // A targeted mask has its own black/white palette (RF-1105): a pending mask gradient follows the brush
        // header's Paint choice (maskPaintWhite), and X flips and D resets that choice, leaving the colors alone.
        {
            hostCommand(ChromeHost::kCommandAddMask);
            _session.maskPaintWhite        = false;
            const std::uint32_t foreground = _session.ForegroundColor();
            const std::uint32_t background = _session.BackgroundColor();
            pointer(WM_LBUTTONDOWN, 0, 10.0, 250.0);
            pointer(WM_MOUSEMOVE, MK_LBUTTON, 290.0, 250.0);
            pointer(WM_LBUTTONUP, 0, 290.0, 250.0);
            const bool maskLine = SettleJobs(_jobs, 10000, DispatchMessageThunk, this) == SettleResult::Settled && _session.IsMaskSelected() &&
                                  _session.PendingGradient() != nullptr && _session.PendingGradient()->raster && _session.PendingGradient()->raster->IsMask();
            OnBrushAction(BrushAction::SetMaskPaint, 1.0);
            const bool applied = hostKey(VK_RETURN, 0) && SettleJobs(_jobs, 10000, DispatchMessageThunk, this) == SettleResult::Settled &&
                                 _session.history.UndoName() == L"Gradient Mask";
            std::uint8_t start = 0;
            if (const ImageLayer* masked = _session.ActiveLayer(); masked != nullptr && masked->mask.has_value())
            {
                const Raster& mask = masked->mask->asset.image;
                const Vec2 cell    = PixelToDocument(masked->transform, mask.Width(), mask.Height()).Inverted().Apply(Vec2{12.5, 250.5});
                mask.ReadRegion(static_cast<int>(std::floor(cell.x)), static_cast<int>(std::floor(cell.y)), 1, 1, &start, 1, 0);
            }
            const bool swapped     = hostKey('X', 0) && ! _session.maskPaintWhite;
            const bool swappedBack = hostKey('X', 0) && _session.maskPaintWhite;
            const bool reset       = hostKey('D', 0) && ! _session.maskPaintWhite;
            if (! maskLine || ! applied || start < 240 || ! swapped || ! swappedBack || ! reset || _session.ForegroundColor() != foreground ||
                _session.BackgroundColor() != background)
            {
                SelfTestFailure(std::format(L"The mask palette did not follow Paint, X and D (line {}, applied {}, "
                                            L"start {}, X {} {}, D {}, colors kept {}).\n",
                                            maskLine,
                                            applied,
                                            start,
                                            swapped,
                                            swappedBack,
                                            reset,
                                            _session.ForegroundColor() == foreground && _session.BackgroundColor() == background)
                                    .c_str());
                return 5;
            }
        }
        // The rail's wells show that mask palette (RF-1113, legacy ColorPalette.swift paletteColor and
        // openColorPicker): black and white per Paint, swapped by X, whatever the colors are; a well click opens no
        // picker, and a picker open on a well closes unchanged once the mask becomes the target.
        {
            constexpr std::uint32_t kRed         = 0xFFCC3322u;
            constexpr std::uint32_t kGreen       = 0xFF22AA44u;
            constexpr std::uint32_t kBlack       = 0xFF000000u;
            constexpr std::uint32_t kWhite       = 0xFFFFFFFFu;
            const Guid maskedLayer               = _session.ActiveLayerID().value_or(Guid{});
            const std::uint32_t foregroundBefore = _session.ForegroundColor();
            const std::uint32_t backgroundBefore = _session.BackgroundColor();
            _session.SetForegroundColor(kRed);
            _session.SetBackgroundColor(kGreen);
            _session.maskPaintWhite = false;
            SyncChrome();
            const auto wells = [&](std::uint32_t foreground, std::uint32_t background)
            { return _chrome->ForegroundWellForTest() == foreground && _chrome->BackgroundWellForTest() == background; };
            const bool blackWhite = _session.IsMaskSelected() && wells(kBlack, kWhite);
            const bool swapped    = hostKey('X', 0) && wells(kWhite, kBlack);
            const bool reset      = hostKey('D', 0) && wells(kBlack, kWhite);
            const float wellScale = static_cast<float>(GetDpiForWindow(_window.get())) / 96.0f;
            const auto clickWell  = [&](bool background)
            {
                const D2D1_RECT_F well = _chrome->PaletteWellBoundsDip(background);
                const LPARAM at        = MAKELPARAM(static_cast<int>(std::lround((well.left + well.right) * 0.5f * wellScale)),
                                                    static_cast<int>(std::lround((well.top + well.bottom) * 0.5f * wellScale)));
                OnPointer(WM_MOUSEMOVE, 0, at);
                OnPointer(WM_LBUTTONDOWN, MK_LBUTTON, at);
                OnPointer(WM_LBUTTONUP, 0, at);
            };
            clickWell(false);
            const bool refused = ! _chrome->ColorPickerOpen();
            TargetLayer(maskedLayer, false, false);
            const bool colors = ! _session.IsMaskSelected() && wells(kRed, kGreen);
            clickWell(true);
            const bool opened = _chrome->ColorPickerOpen();
            TargetLayer(maskedLayer, true, false);
            const bool closed = _session.IsMaskSelected() && ! _chrome->ColorPickerOpen() && _session.BackgroundColor() == kGreen && wells(kBlack, kWhite);
            TargetLayer(maskedLayer, false, false);
            _session.SetForegroundColor(foregroundBefore);
            _session.SetBackgroundColor(backgroundBefore);
            SyncChrome();
            if (! blackWhite || ! swapped || ! reset || ! refused || ! colors || ! opened || ! closed)
            {
                SelfTestFailure(std::format(L"The rail's wells did not show the mask palette (black and white {}, X {}, "
                                            L"D {}, picker refused {}, colors back {}, picker opened {}, closed {}).\n",
                                            blackWhite,
                                            swapped,
                                            reset,
                                            refused,
                                            colors,
                                            opened,
                                            closed)
                                    .c_str());
                return 5;
            }
        }
        // Shape: a drag adds a filled layer, Shift-U switches the kind, Escape drops a draft.
        OnTool(EditorTool::Shape);
        _session.SetForegroundColor(0xFF3366CCu);
        const std::size_t layersBefore = _session.Document().value().layers.size();
        pointer(WM_LBUTTONDOWN, 0, 20.0, 20.0);
        pointer(WM_MOUSEMOVE, MK_LBUTTON, 60.0, 50.0);
        if (! _session.PendingShape().has_value())
        {
            SelfTestFailure(L"Dragging the Shape did not start a draft.\n");
            return 5;
        }
        pointer(WM_LBUTTONUP, 0, 60.0, 50.0);
        if (SettleJobs(_jobs, 15000, DispatchMessageThunk, this) != SettleResult::Settled)
        {
            SelfTestFailure(L"The Shape release did not acknowledge its worker publication.\n");
            std::_Exit(5);
        }
        std::array<int, 4> filled{};
        if (_session.Document().value().layers.size() != layersBefore + 1 || _session.ActiveLayer() == nullptr ||
            _session.ActiveLayer()->name != L"Rectangle 1" || _session.history.UndoName() != L"Rectangle" || ! pixelAt(40, 35, filled) || filled[0] != 0xCC ||
            filled[1] != 0x66 || filled[2] != 0x33)
        {
            SelfTestFailure(L"Releasing the Shape did not add a Rectangle layer in the foreground color.\n");
            return 5;
        }
        if (! hostKey('U', MK_SHIFT) || _session.shapeKind != ShapeKind::Ellipse)
        {
            SelfTestFailure(L"Shift-U did not switch the shape kind.\n");
            return 5;
        }
        pointer(WM_LBUTTONDOWN, 0, 100.0, 100.0);
        pointer(WM_MOUSEMOVE, MK_LBUTTON, 140.0, 140.0);
        if (! hostKey(VK_ESCAPE, 0) || _session.PendingShape().has_value())
        {
            SelfTestFailure(L"Escape did not drop the shape draft.\n");
            return 5;
        }
        pointer(WM_LBUTTONUP, 0, 140.0, 140.0);
        if (_session.Document().value().layers.size() != layersBefore + 1)
        {
            SelfTestFailure(L"A dropped shape draft still made a layer.\n");
            return 5;
        }
        // Eyedropper: pressing admits sampling; Up hides the ring and acknowledges its accepted color prefix.
        OnTool(EditorTool::Eyedropper);
        _session.SetForegroundColor(0xFF000000u);
        pointer(WM_LBUTTONDOWN, 0, 40.0, 35.0);
        if (! std::holds_alternative<ColorSampling>(_drag))
        {
            SelfTestFailure(L"The Eyedropper did not sample the shape's color.\n");
            return 5;
        }
        pointer(WM_LBUTTONUP, 0, 40.0, 35.0);
        if (std::holds_alternative<ColorSampling>(_drag) || SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled ||
            _session.ForegroundColor() != 0xFF3366CCu)
        {
            SelfTestFailure(L"Releasing the Eyedropper did not end sampling.\n");
            return 5;
        }
        OnTool(EditorTool::Move);
    }

    // Pixel edits: Fill with Foreground Color from the Edit menu, Ctrl+X cuts to the clipboard (mirrored to the
    // system clipboard), Ctrl+V pastes in place as a new layer, Ctrl+I inverts it, a Ctrl-drag with the Marquee
    // moves the selected pixels through the live preview as one `Move Pixels` entry, Ctrl+Right nudges them, Delete
    // clears them, Ctrl+T on a selection floats them (Escape restores exactly, Enter merges one `Transform
    // Selection` entry with the outline moved), Ctrl+J copies them to a layer, Add Mask hides them and Ctrl+Shift+C
    // copies the composite.
    {
        RedPrismTestViewport::FrameActualPixelsAtOrigin(_viewport, DocumentSize());
        SyncChrome();
        const CanvasHole hole = _chrome->HolePixels();
        const auto pointer    = [&](UINT message, WPARAM wParam, double documentX, double documentY)
        {
            const Vec2 view = _viewport.ViewFromDocument(Vec2{documentX, documentY}, DocumentSize());
            OnPointer(message, wParam, MAKELPARAM(static_cast<int>(std::lround(hole.left + view.x)), static_cast<int>(std::lround(hole.top + view.y))));
        };
        const auto pixelAt = [&](int x, int y, std::array<int, 4>& out) -> bool
        {
            (void)_renderer.Render(_chrome.get(), &_composition, &_viewport, _session.DisplayDocument());
            std::vector<std::uint8_t> bgra;
            UINT width  = 0;
            UINT height = 0;
            if (FAILED(_composition.Readback(bgra, width, height)) || x < 0 || y < 0 || static_cast<UINT>(x) >= width || static_cast<UINT>(y) >= height)
            {
                return false;
            }
            const std::size_t index = (static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x)) * 4u;
            out                     = {bgra[index], bgra[index + 1], bgra[index + 2], bgra[index + 3]};
            return true;
        };
        const auto bounds = [&]() -> std::optional<SelectionBounds>
        {
            const std::optional<DocumentSelection>& selection = _session.Selection();
            return selection.has_value() ? selection->Bounds() : std::nullopt;
        };
        const auto shown = [&]() -> std::optional<SelectionBounds>
        {
            const std::optional<DocumentSelection> displayed = _session.DisplayedSelection();
            return displayed.has_value() ? displayed->Bounds() : std::nullopt;
        };
        const auto closeTo    = [](double a, double b) { return std::fabs(a - b) <= 2.0; };
        const auto layerPixel = [&](int x, int y, std::array<std::uint8_t, 4>& out) -> bool
        {
            const ImageLayer* layer = _session.ActiveLayer();
            if (layer == nullptr || ! layer->asset.has_value())
            {
                return false;
            }
            const Raster& image = layer->asset->image;
            const Vec2 pixel    = PixelToDocument(layer->transform, image.Width(), image.Height()).Inverted().Apply(Vec2{x + 0.5, y + 0.5});
            image.ReadRegion(static_cast<int>(std::floor(pixel.x)), static_cast<int>(std::floor(pixel.y)), 1, 1, out.data(), 4, 0);
            return true;
        };
        // The block borrows the user's clipboard: it comes back on every way out, and it starts empty so the mirror
        // checks below read this run's copies, never an image that was there before.
        SystemClipboard::SavedContents userClipboard;
        if (! SystemClipboard::SaveContents(_window.get(), userClipboard) || ! SystemClipboard::Clear(_window.get()))
        {
            SelfTestFailure(L"The self-test could not set the user's clipboard aside.\n");
            return 5;
        }
        const auto restoreClipboard = wil::scope_exit([&]() noexcept { (void)SystemClipboard::RestoreContents(_window.get(), userClipboard); });
        // The system clipboard holds exactly the session's clip: same size, same first pixel. Other applications'
        // clipboard listeners read every change for a moment, so the read waits them out (SystemClipboard.h).
        const auto mirrorsClip = [&]() -> bool
        {
            const std::optional<PixelClipboard>& clip = _session.Clipboard();
            Raster mirrored;
            if (! clip.has_value() || ! SystemClipboard::ReadImage(_window.get(), kMaxLayerPixels, mirrored, SystemClipboard::kHarnessAttempts) ||
                mirrored.Width() != clip->image.Width() || mirrored.Height() != clip->image.Height())
            {
                return false;
            }
            std::array<std::uint8_t, 4> expected{};
            std::array<std::uint8_t, 4> actual{};
            clip->image.ReadRegion(0, 0, 1, 1, expected.data(), 4, 0);
            mirrored.ReadRegion(0, 0, 1, 1, actual.data(), 4, 0);
            return expected == actual;
        };
        const Guid sheet = InsertPaintedLayer(_session, L"Sheet", 200, 200, Vec2{0, 0}, 0.0, 0xFF2F6FB0u);
        OnTool(EditorTool::Marquee);
        _chrome->SetCanvasFocused(true);
        pointer(WM_LBUTTONDOWN, 0, 20.0, 20.0);
        pointer(WM_MOUSEMOVE, MK_LBUTTON, 60.0, 60.0);
        pointer(WM_LBUTTONUP, 0, 60.0, 60.0);
        _session.SetForegroundColor(0xFFFF0000u);
        hostCommand(ChromeHost::kCommandFillForeground);
        std::array<int, 4> pixel{};
        if (_session.history.UndoName() != L"Fill" || ! pixelAt(40, 40, pixel) || pixel[2] < 250 || pixel[0] > 5)
        {
            SelfTestFailure(L"Fill with Foreground Color did not fill the selection.\n");
            return 5;
        }
        const std::size_t layersBefore = _session.Document()->layers.size();
        // A user's copy waits only briefly for the clipboard: let the listeners of the last change finish first.
        (void)SystemClipboard::WaitUntilFree(_window.get());
        if (! hostKey('X', MK_CONTROL) || _session.history.UndoName() != L"Clear" || ! _session.CanPaste() || ! pixelAt(40, 40, pixel) || pixel[2] > 250 ||
            ! mirrorsClip())
        {
            SelfTestFailure(L"Ctrl+X did not cut the selection to the clipboard and mirror it to the system.\n");
            return 5;
        }
        if (! hostKey('V', MK_CONTROL) || _session.history.UndoName() != L"Paste" || _session.Document()->layers.size() != layersBefore + 1 ||
            _session.Selection().has_value() || _session.ActiveLayer() == nullptr || _session.ActiveLayer()->transform.origin != Vec2{20, 20} ||
            ! pixelAt(40, 40, pixel) || pixel[2] < 250 || pixel[0] > 5)
        {
            SelfTestFailure(L"Ctrl+V did not paste the cut pixels in place as a new layer.\n");
            return 5;
        }
        if (! hostKey('I', MK_CONTROL) || _session.history.UndoName() != L"Invert" || ! pixelAt(40, 40, pixel) || pixel[2] > 5 || pixel[1] < 250 ||
            pixel[0] < 250)
        {
            SelfTestFailure(L"Ctrl+I did not invert the pasted layer.\n");
            return 5;
        }
        // A Ctrl-drag with the Marquee lifts the selected pixels into the live preview; the outline follows.
        pointer(WM_LBUTTONDOWN, 0, 20.0, 20.0);
        pointer(WM_MOUSEMOVE, MK_LBUTTON, 60.0, 60.0);
        pointer(WM_LBUTTONUP, 0, 60.0, 60.0);
        pointer(WM_LBUTTONDOWN, MK_CONTROL, 40.0, 40.0);
        pointer(WM_MOUSEMOVE, MK_LBUTTON | MK_CONTROL, 140.0, 40.0);
        if (SettleJobs(_jobs, 15000, DispatchMessageThunk, this) != SettleResult::Settled)
        {
            SelfTestFailure(L"The selected-pixel preview did not acknowledge its worker.\n");
            return 5;
        }
        std::optional<SelectionBounds> box       = bounds();
        std::optional<SelectionBounds> displayed = shown();
        if (! std::holds_alternative<PixelDrag>(_drag) || _session.PendingPixelMove() == nullptr)
        {
            SelfTestFailure(L"Ctrl-dragging inside the selection did not lift the selected pixels.\n");
            return 5;
        }
        if (! _composition.HasStroke())
        {
            SelfTestFailure(L"The pixel move did not start the stroke preview.\n");
            return 5;
        }
        if (! displayed.has_value() || ! closeTo(displayed->minX, 120.0) || ! box.has_value() || ! closeTo(box->minX, 20.0))
        {
            SelfTestFailure(L"The outline did not follow the pixel drag while the stored selection stayed put.\n");
            return 5;
        }
        if (! pixelAt(140, 40, pixel) || pixel[1] < 250)
        {
            SelfTestFailure(L"The moving pixels did not show at their new place through the preview.\n");
            return 5;
        }
        if (! pixelAt(40, 40, pixel) || pixel[1] > 250)
        {
            SelfTestFailure(L"The moved pixels still showed at their old place through the preview.\n");
            return 5;
        }
        pointer(WM_LBUTTONUP, MK_CONTROL, 140.0, 40.0);
        if (SettleJobs(_jobs, 15000, DispatchMessageThunk, this) != SettleResult::Settled)
        {
            SelfTestFailure(L"The selected-pixel release did not acknowledge its ordered commit.\n");
            return 5;
        }
        box = bounds();
        if (std::holds_alternative<PixelDrag>(_drag) || _session.PendingPixelMove() != nullptr || _composition.HasStroke() ||
            _session.history.UndoName() != L"Move Pixels" || ! box.has_value() || ! closeTo(box->minX, 120.0) || ! pixelAt(140, 40, pixel) || pixel[1] < 250)
        {
            SelfTestFailure(L"Releasing the Ctrl-drag did not commit one Move Pixels entry.\n");
            return 5;
        }
        // The Marquee landed on whole pixels near 20; the nudge is exact relative to where the drag left the outline.
        const double beforeNudge = box.has_value() ? box->minX : 0.0;
        if (! hostKey(VK_RIGHT, MK_CONTROL) || _session.history.UndoName() != L"Move Pixels" || ! bounds().has_value() ||
            std::fabs(bounds()->minX - (beforeNudge + 1.0)) > 0.01)
        {
            SelfTestFailure(L"Ctrl+Right did not nudge the selected pixels by one.\n");
            return 5;
        }
        if (! hostKey(VK_DELETE, 0) || _session.history.UndoName() != L"Clear" || ! pixelAt(141, 40, pixel) || pixel[1] > 250)
        {
            SelfTestFailure(L"Delete did not clear the selected pixels.\n");
            return 5;
        }
        // Ctrl+T on a selection floats the pixels: Escape restores exactly, Enter merges one entry.
        hostCommand(ChromeHost::kCommandDeselect);
        _session.SelectLayer(sheet);
        OnTool(EditorTool::Marquee);
        pointer(WM_LBUTTONDOWN, 0, 100.0, 100.0);
        pointer(WM_MOUSEMOVE, MK_LBUTTON, 140.0, 140.0);
        pointer(WM_LBUTTONUP, 0, 140.0, 140.0);
        const std::wstring entryBefore   = _session.history.UndoName();
        const std::size_t layersFloating = _session.Document()->layers.size();
        if (! hostKey('T', MK_CONTROL) || _tool != EditorTool::Move || ! _session.PendingTransformEdit().has_value() ||
            ! _session.PendingTransformEdit()->floating.has_value() || _session.Document()->layers.size() != layersFloating + 1)
        {
            SelfTestFailure(L"Ctrl+T with a selection did not float the selected pixels.\n");
            return 5;
        }
        if (! hostKey(VK_ESCAPE, 0) || _session.PendingTransformEdit().has_value() || _session.Document()->layers.size() != layersFloating ||
            _session.history.UndoName() != entryBefore || _session.ActiveLayerID() != sheet)
        {
            SelfTestFailure(L"Escape did not restore the floating selection exactly.\n");
            return 5;
        }
        if (! hostKey('T', MK_CONTROL) || ! _session.PendingTransformEdit().has_value())
        {
            SelfTestFailure(L"Ctrl+T did not float the selection a second time.\n");
            return 5;
        }
        LayerTransform draft = _session.PendingTransformEdit()->draft;
        draft.origin.x += 50.0;
        _session.PreviewTransform(draft);
        DocumentChanged();
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
        {
            SelfTestFailure(L"The floating outline fixture could not settle its admitted preview.\n");
            return 5;
        }
        displayed = shown();
        if (! displayed.has_value() || ! closeTo(displayed->minX, 150.0) || ! closeTo(bounds()->minX, 100.0))
        {
            SelfTestFailure(L"The outline did not follow the floating pixels.\n");
            return 5;
        }
        std::array<std::uint8_t, 4> cleared{};
        std::array<std::uint8_t, 4> landed{};
        if (! hostKey(VK_RETURN, 0) || _session.PendingTransformEdit().has_value() || _session.history.UndoName() != L"Transform Selection" ||
            _session.Document()->layers.size() != layersFloating || _session.ActiveLayerID() != sheet || ! closeTo(bounds()->minX, 150.0) ||
            ! layerPixel(120, 120, cleared) || cleared[3] != 0 || ! layerPixel(170, 120, landed) || landed[3] != 255 || landed[0] != 0xB0)
        {
            SelfTestFailure(L"Enter did not merge the floating selection as one Transform Selection entry.\n");
            return 5;
        }
        // Layer via Copy and Add Mask use the selection; Copy Merged takes the composite.
        if (! hostKey('J', MK_CONTROL) || _session.history.UndoName() != L"Layer via Copy" || _session.Document()->layers.size() != layersFloating + 1 ||
            _session.Selection().has_value())
        {
            SelfTestFailure(L"Ctrl+J did not copy the selection to a new layer.\n");
            return 5;
        }
        hostCommand(ChromeHost::kCommandUndo);
        hostCommand(ChromeHost::kCommandAddMask);
        if (_session.history.UndoName() != L"Add Mask from Selection" || ! _session.IsMaskSelected() || _session.Selection().has_value() ||
            _session.ActiveLayer() == nullptr || ! _session.ActiveLayer()->mask.has_value())
        {
            SelfTestFailure(L"Add Mask did not make a mask from the selection.\n");
            return 5;
        }
        hostCommand(ChromeHost::kCommandSelectAll);
        const bool clipboardFreeBeforeCopy     = SystemClipboard::WaitUntilFree(_window.get());
        const auto clipboardSequenceBeforeCopy = SystemClipboard::SequenceNumber();
        const bool mergedCopyKeyHandled        = hostKey('C', MK_CONTROL | MK_SHIFT);
        const auto& mergedClip                 = _session.Clipboard();
        const bool mergedClipDimensions =
            mergedClip && mergedClip->image.Width() == _session.Document()->width && mergedClip->image.Height() == _session.Document()->height;
        const bool mergedClipMirrored = mergedCopyKeyHandled && mergedClipDimensions && mirrorsClip();
        if (! mergedCopyKeyHandled || ! mergedClipDimensions || ! mergedClipMirrored)
        {
            DWORD clipboardHolderPID = 0;
            (void)GetWindowThreadProcessId(GetOpenClipboardWindow(), &clipboardHolderPID);
            SelfTestFailure(std::format(L"Ctrl+Shift+C did not copy the merged canvas and mirror it to the system (free before {}, key {}, "
                                        L"clip {}x{}, document {}x{}, mirrored {}, write {}, sequence {} -> {} / offered {}, holder PID {}, "
                                        L"history busy {}, queued {}).\n",
                                        clipboardFreeBeforeCopy,
                                        mergedCopyKeyHandled,
                                        mergedClip ? mergedClip->image.Width() : 0,
                                        mergedClip ? mergedClip->image.Height() : 0,
                                        _session.Document()->width,
                                        _session.Document()->height,
                                        mergedClipMirrored,
                                        _clipboardWriteSucceeded,
                                        clipboardSequenceBeforeCopy,
                                        SystemClipboard::SequenceNumber(),
                                        _clipboardSequence,
                                        clipboardHolderPID,
                                        _historyWork.Busy(),
                                        _hostRequests.Size()));
            return 5;
        }
        hostCommand(ChromeHost::kCommandDeselect);
        OnTool(EditorTool::Move);
    }

    // Color adjustments: Ctrl+L opens Levels on a painted layer and its output white previews black through the
    // display document, Escape restores, an input white of 128 turns the gray white and Enter records one `Levels`
    // entry; the Filter menu's Gaussian Blur applies as one entry; a Hue/Saturation adjustment layer opens its panel
    // over the red beneath, a hue of 120 rotates it live on the canvas and Enter keeps the record as one entry;
    // Shift+= steps the blend mode.
    {
        RedPrismTestViewport::FrameActualPixelsAtOrigin(_viewport, DocumentSize());
        SyncChrome();
        const auto pixelAt = [&](int x, int y, std::array<int, 4>& out) -> bool
        {
            // Harness-only: observe the completed worker preview before reading its numeric canvas result.
            if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
            {
                return false;
            }
            (void)_renderer.Render(_chrome.get(), &_composition, &_viewport, _session.DisplayDocument());
            std::vector<std::uint8_t> bgra;
            UINT width  = 0;
            UINT height = 0;
            if (FAILED(_composition.Readback(bgra, width, height)) || x < 0 || y < 0 || static_cast<UINT>(x) >= width || static_cast<UINT>(y) >= height)
            {
                return false;
            }
            const std::size_t index = (static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x)) * 4u;
            out                     = {bgra[index], bgra[index + 1], bgra[index + 2], bgra[index + 3]};
            return true;
        };
        InsertPaintedLayer(_session, L"Gray", 120, 120, Vec2{0, 0}, 0.0, 0xFF808080u);
        OnTool(EditorTool::Move);
        _chrome->SetCanvasFocused(true);
        std::array<int, 4> pixel{};
        if (! hostKey('L', MK_CONTROL) || ! _session.HasColorEdit(FilterKind::Levels) || ! _chrome->AdjustPanelOpen())
        {
            SelfTestFailure(L"Ctrl+L did not open the Levels panel.\n");
            return 5;
        }
        OnAdjustAction(AdjustAction::SetOutputWhite, 0.0);
        if (! pixelAt(50, 50, pixel) || pixel[0] > 5)
        {
            SelfTestFailure(L"The Levels preview did not show through the canvas.\n");
            return 5;
        }
        if (! hostKey(VK_ESCAPE, 0) || _session.HasColorEdit(FilterKind::Levels) || _chrome->AdjustPanelOpen() || ! pixelAt(50, 50, pixel) || pixel[0] < 120)
        {
            SelfTestFailure(L"Escape did not cancel the Levels edit.\n");
            return 5;
        }
        // RF-809: choosing the Red channel only switches to it; the input black set on RGB stays on RGB.
        static_cast<void>(hostKey('L', MK_CONTROL));
        OnAdjustAction(AdjustAction::SetInputBlack, 40.0);
        OnAdjustAction(AdjustAction::SetChannel, 1.0);
        if (const std::optional<ColorEdit>& edit = _session.PendingColorEdit();
            ! edit.has_value() || edit->settings.levels.channel != LevelsChannel::Red || edit->settings.levels.ranges[0].black != 40.0 ||
            ! (edit->settings.levels.ranges[1] == LevelRange{}) || ! hostKey(VK_ESCAPE, 0) || _session.HasColorEdit())
        {
            SelfTestFailure(L"Choosing the Red channel in Levels copied the RGB range onto it.\n");
            return 5;
        }
        const int levelsCount = _session.history.UndoCount();
        static_cast<void>(hostKey('L', MK_CONTROL));
        OnAdjustAction(AdjustAction::SetInputWhite, 128.0);
        if (! hostKey(VK_RETURN, 0) || _session.HasColorEdit(FilterKind::Levels) || _session.history.UndoCount() != levelsCount + 1 ||
            _session.history.UndoName() != L"Levels" || ! pixelAt(50, 50, pixel) || pixel[0] < 250)
        {
            SelfTestFailure(L"Enter did not apply the Levels edit as one entry.\n");
            return 5;
        }
        hostCommand(ChromeHost::kCommandGaussianBlur);
        if (! _session.HasColorEdit(FilterKind::GaussianBlur) || ! _chrome->AdjustPanelOpen())
        {
            SelfTestFailure(L"The Filter menu did not open Gaussian Blur.\n");
            return 5;
        }
        OnAdjustAction(AdjustAction::SetRadius, 2.0);
        OnAdjustAction(AdjustAction::Apply, 0.0);
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
        {
            SelfTestFailure(L"The Gaussian Apply receipt did not settle in the harness.\n");
            return 5;
        }
        if (_session.HasColorEdit() || _session.history.UndoName() != L"Gaussian Blur")
        {
            SelfTestFailure(L"Applying Gaussian Blur did not record one entry.\n");
            return 5;
        }
        // Content-Aware Fill: a red block filled into a selection on the white plate fills back to white through
        // Shift+Delete and Enter as one entry; with everything selected there is nothing to copy from, so Enter
        // refuses and Escape closes the panel.
        _session.ApplySelection(SelectionGeometry::Rect(40.0, 40.0, 20.0, 20.0), SelectionMode::New, L"Select");
        _session.SetForegroundColor(0xFFFF0000u);
        hostCommand(ChromeHost::kCommandFillForeground);
        const int fillCount = _session.history.UndoCount();
        if (! pixelAt(50, 50, pixel) || pixel[2] < 250 || pixel[0] > 5 || ! hostKey(VK_DELETE, MK_SHIFT) ||
            ! _session.HasColorEdit(FilterKind::ContentAwareFill) || _session.PendingColorEdit()->previewFailed || ! _chrome->AdjustPanelOpen())
        {
            SelfTestFailure(L"Shift+Delete did not open Content-Aware Fill on the selection.\n");
            return 5;
        }
        if (! hostKey(VK_RETURN, 0) || _session.HasColorEdit() || _session.history.UndoCount() != fillCount + 1 ||
            _session.history.UndoName() != L"Content-Aware Fill" || ! pixelAt(50, 50, pixel) || pixel[0] < 240 || pixel[1] < 240 || pixel[2] < 240)
        {
            SelfTestFailure(L"Enter did not apply Content-Aware Fill as one entry.\n");
            return 5;
        }
        hostCommand(ChromeHost::kCommandSelectAll);
        if (! hostKey(VK_DELETE, MK_SHIFT) || ! _session.HasColorEdit() || SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled ||
            ! _session.PendingColorEdit()->previewFailed || ! hostKey(VK_RETURN, 0) || ! _session.HasColorEdit() || ! hostKey(VK_ESCAPE, 0) ||
            _session.HasColorEdit() || _chrome->AdjustPanelOpen())
        {
            SelfTestFailure(L"Content-Aware Fill with nothing to copy from did not refuse Enter and close on Escape.\n");
            return 5;
        }
        hostCommand(ChromeHost::kCommandDeselect);
        InsertPaintedLayer(_session, L"Red", 120, 120, Vec2{0, 0}, 0.0, 0xFFFF0000u);
        const std::size_t layersBefore = _session.Document()->layers.size();
        hostCommand(ChromeHost::kCommandNewHueSaturationAdjustment);
        if (_session.Document()->layers.size() != layersBefore + 1 || _session.ActiveLayer() == nullptr || ! _session.ActiveLayer()->adjustment.has_value() ||
            ! _session.HasColorEdit(FilterKind::HueSaturation) || ! _chrome->AdjustPanelOpen())
        {
            SelfTestFailure(L"New Hue/Saturation Adjustment did not add a layer and open its panel.\n");
            return 5;
        }
        OnAdjustAction(AdjustAction::SetHue, 120.0);
        if (! pixelAt(50, 50, pixel) || pixel[1] < 200 || pixel[2] > 60)
        {
            SelfTestFailure(L"The adjustment layer did not rotate the red beneath it live.\n");
            return 5;
        }
        if (! hostKey(VK_RETURN, 0) || _session.HasColorEdit(FilterKind::HueSaturation) || _session.history.UndoName() != L"Edit Hue/Saturation Adjustment" ||
            std::fabs(Adjust::RangeOf(_session.ActiveLayer()->adjustment->ResolvedHsv()).hue - 120.0) > 0.01 || ! pixelAt(50, 50, pixel) || pixel[1] < 200)
        {
            SelfTestFailure(L"Enter did not keep the adjustment layer's settings.\n");
            return 5;
        }
        if (! hostKey(VK_OEM_PLUS, MK_SHIFT) || _session.ActiveLayer()->blendMode != LayerBlendMode::Multiply ||
            _session.history.UndoName() != L"Layer Blend Mode")
        {
            SelfTestFailure(L"Shift+= did not step the blend mode.\n");
            return 5;
        }
        OnTool(EditorTool::Move);
    }

    // Product hardening (C14): accessible names and the UIA root, the settings file's live reload and the theme.
    traceSelfTest("RunProductHardeningSelfTest");
    if (const int hardening = RunProductHardeningSelfTest(); hardening != 0)
    {
        return hardening;
    }
    // Files and the unimplemented-function notice (C16).
    traceSelfTest("RunFilesSelfTest");
    if (const int files = RunFilesSelfTest(); files != 0)
    {
        return files;
    }
    traceSelfTest("RunSizeSelfTest");
    if (const int sizes = RunSizeSelfTest(); sizes != 0)
    {
        return sizes;
    }
    traceSelfTest("RunSizingWorkSelfTest");
    if (const int sizing = RunSizingWorkSelfTest(); sizing != 0)
        return sizing;
    traceSelfTest("RunDocumentLifecycleSelfTest");
    if (const int lifecycle = RunDocumentLifecycleSelfTest(); lifecycle != 0)
        return lifecycle;
    traceSelfTest("RunDocumentLifecycleRefusalSelfTest");
    if (const int lifecycle = RunDocumentLifecycleRefusalSelfTest(); lifecycle != 0)
        return lifecycle;
    traceSelfTest("RunDocumentLifecycleCloseSelfTest");
    if (const int lifecycle = RunDocumentLifecycleCloseSelfTest(); lifecycle != 0)
        return lifecycle;
    traceSelfTest("RunHistoryRestoreSelfTest");
    if (const int restore = RunHistoryRestoreSelfTest(); restore != 0)
        return restore;
    traceSelfTest("RunSelectionCommandSelfTest");
    if (const int selection = RunSelectionCommandSelfTest(); selection != 0)
        return selection;
    traceSelfTest("RunInverseSelectionHostSelfTest");
    if (const int inverse = RunInverseSelectionHostSelfTest(); inverse != 0)
        return inverse;
    traceSelfTest("RunInverseSelectionFailureSelfTest");
    if (const int failures = RunInverseSelectionFailureSelfTest(); failures != 0)
        return failures;
    traceSelfTest("RunSelectionOffsetHostSelfTest");
    if (const int offset = RunSelectionOffsetHostSelfTest(); offset != 0)
        return offset;
    traceSelfTest("RunSelectionOffsetFailureSelfTest");
    if (const int offset = RunSelectionOffsetFailureSelfTest(); offset != 0)
        return offset;
    traceSelfTest("RunSelectionOffsetLargeOutputSelfTest");
    if (const int large = RunSelectionOffsetLargeOutputSelfTest(); large != 0)
        return large;
    traceSelfTest("RunLayerMetadataSelfTest");
    if (const int metadata = RunLayerMetadataSelfTest(); metadata != 0)
        return metadata;
    traceSelfTest("RunLayerOpacityHostSelfTest");
    if (const int opacity = RunLayerOpacityHostSelfTest(); opacity != 0)
        return opacity;
    traceSelfTest("RunLayerOpacityContextsSelfTest");
    if (const int opacityContexts = RunLayerOpacityContextsSelfTest(); opacityContexts != 0)
        return opacityContexts;
    traceSelfTest("RunCanvasBrushOpacitySelfTest");
    if (const int canvasBrush = RunCanvasBrushOpacitySelfTest(); canvasBrush != 0)
        return canvasBrush;
    traceSelfTest("RunCloneReadbackSelfTest");
    if (const int cloneReadback = RunCloneReadbackSelfTest(); cloneReadback != 0)
        return cloneReadback;
    traceSelfTest("RunCloneLayerSourceSelfTest");
    if (const int cloneSource = RunCloneLayerSourceSelfTest(); cloneSource != 0)
        return cloneSource;
    traceSelfTest("RunCloneLayerSourceCaptureFailureSelfTest");
    if (const int cloneCapture = RunCloneLayerSourceCaptureFailureSelfTest(); cloneCapture != 0)
        return cloneCapture;
    traceSelfTest("RunStrokeOpeningHostSelfTest");
    if (RunStrokeOpeningHostSelfTest() != 0)
        return 5;
    traceSelfTest("RunSealedStrokeHostSelfTest");
    if (RunSealedStrokeHostSelfTest() != 0)
        return 5;
    traceSelfTest("RunSealedCloneHostSelfTest");
    if (RunSealedCloneHostSelfTest() != 0)
        return 5;
    traceSelfTest("RunCloneInputPolicySelfTest");
    if (const int clonePolicy = RunCloneInputPolicySelfTest(); clonePolicy != 0)
        return clonePolicy;
    traceSelfTest("RunCanvasBrushCancellationSelfTest");
    if (const int canvasCancellation = RunCanvasBrushCancellationSelfTest(); canvasCancellation != 0)
        return canvasCancellation;
    traceSelfTest("RunCanvasBrushPaletteSelfTest");
    if (const int canvasPalette = RunCanvasBrushPaletteSelfTest(); canvasPalette != 0)
        return canvasPalette;
    traceSelfTest("RunCanvasBrushCompetingSelfTest");
    if (const int canvasCompeting = RunCanvasBrushCompetingSelfTest(); canvasCompeting != 0)
        return canvasCompeting;
    traceSelfTest("RunCanvasBrushMaskPaletteExtensionSelfTest");
    if (const int canvasMaskPalette = RunCanvasBrushMaskPaletteExtensionSelfTest(); canvasMaskPalette != 0)
        return canvasMaskPalette;
    traceSelfTest("RunCanvasBrushBoundarySelfTest");
    if (const int canvasBoundary = RunCanvasBrushBoundarySelfTest(); canvasBoundary != 0)
        return canvasBoundary;
    traceSelfTest("RunCanvasBrushLifetimeCancelSelfTest");
    if (const int canvasLifetimeCancel = RunCanvasBrushLifetimeCancelSelfTest(); canvasLifetimeCancel != 0)
        return canvasLifetimeCancel;
    traceSelfTest("RunCanvasBrushLifetimeAcceptedSelfTest");
    if (const int canvasLifetimeAccepted = RunCanvasBrushLifetimeAcceptedSelfTest(); canvasLifetimeAccepted != 0)
        return canvasLifetimeAccepted;
    traceSelfTest("RunCanvasBrushLifetimeModalSelfTest");
    if (const int canvasLifetimeModal = RunCanvasBrushLifetimeModalSelfTest(); canvasLifetimeModal != 0)
        return canvasLifetimeModal;
    traceSelfTest("RunCanvasBrushLifetimeAuthoritySelfTest");
    if (const int canvasLifetimeAuthority = RunCanvasBrushLifetimeAuthoritySelfTest(); canvasLifetimeAuthority != 0)
        return canvasLifetimeAuthority;
    traceSelfTest("RunCanvasBrushLifetimeWindowSelfTest");
    if (const int canvasLifetimeWindow = RunCanvasBrushLifetimeWindowSelfTest(); canvasLifetimeWindow != 0)
        return canvasLifetimeWindow;
    traceSelfTest("RunSelectionMoveCloseSelfTest");
    if (const int close = RunSelectionMoveCloseSelfTest(); close != 0)
        return close;
    traceSelfTest("RunSelectionMoveCallerSelfTest");
    if (const int callers = RunSelectionMoveCallerSelfTest(); callers != 0)
        return callers;
    traceSelfTest("RunSelectionMoveFollowupSelfTest");
    if (const int followup = RunSelectionMoveFollowupSelfTest(); followup != 0)
        return followup;
    traceSelfTest("RunSelectionMoveHeaderSelfTest");
    if (const int header = RunSelectionMoveHeaderSelfTest(); header != 0)
        return header;
    traceSelfTest("RunSelectionSizeOutlineLiteralSelfTest");
    if (const int sizeOutline = RunSelectionSizeOutlineLiteralSelfTest(); sizeOutline != 0)
        return sizeOutline;
    traceSelfTest("RunSelectionSizeOutlineFaultSelfTest");
    if (const int sizeOutlineFault = RunSelectionSizeOutlineFaultSelfTest(); sizeOutlineFault != 0)
        return sizeOutlineFault;
    traceSelfTest("RunSelectionNewCanvasLiteralSelfTest");
    if (const int newCanvasOutline = RunSelectionNewCanvasLiteralSelfTest(); newCanvasOutline != 0)
        return newCanvasOutline;
    traceSelfTest("RunSelectionNewCanvasFaultSelfTest");
    if (const int newCanvasFault = RunSelectionNewCanvasFaultSelfTest(); newCanvasFault != 0)
        return newCanvasFault;
    traceSelfTest("RunSelectionCloseProjectLiteralSelfTest");
    if (const int closeProjectOutline = RunSelectionCloseProjectLiteralSelfTest(); closeProjectOutline != 0)
        return closeProjectOutline;
    traceSelfTest("RunSelectionCloseProjectFaultSelfTest");
    if (const int closeProjectFault = RunSelectionCloseProjectFaultSelfTest(); closeProjectFault != 0)
        return closeProjectFault;
    traceSelfTest("RunSelectionLifecycleOutlineLiteralSelfTest");
    if (const int lifecycleOutlineLiteral = RunSelectionLifecycleOutlineLiteralSelfTest(); lifecycleOutlineLiteral != 0)
        return lifecycleOutlineLiteral;
    traceSelfTest("RunSelectionLifecycleOutlineFaultSelfTest");
    if (const int lifecycleOutlineFault = RunSelectionLifecycleOutlineFaultSelfTest(); lifecycleOutlineFault != 0)
        return lifecycleOutlineFault;
    traceSelfTest("RunSelectionNudgeSelfTest");
    if (const int nudge = RunSelectionNudgeSelfTest(); nudge != 0)
    {
        return nudge;
    }
    traceSelfTest("RunSelectionNudgeFaultSelfTest");
    if (const int nudgeFaults = RunSelectionNudgeFaultSelfTest(); nudgeFaults != 0)
        return nudgeFaults;
    traceSelfTest("RunRasterEditSelfTest");
    if (const int rasterEdits = RunRasterEditSelfTest(); rasterEdits != 0)
        return rasterEdits;
    traceSelfTest("RunMaskWorkSelfTest");
    if (const int maskWork = RunMaskWorkSelfTest(); maskWork != 0)
    {
        SelfTestFailure(L"SELF-TEST STAGE failed: mask-work.\n");
        return maskWork;
    }

    traceSelfTest("RunLayerCopyWorkSelfTest");
    if (const int layerCopy = RunLayerCopyWorkSelfTest(); layerCopy != 0)
    {
        SelfTestFailure(L"SELF-TEST STAGE failed: layer-copy.\n");
        return layerCopy;
    }
    traceSelfTest("RunTransformWorkSelfTest");
    if (const int transformWork = RunTransformWorkSelfTest(); transformWork != 0)
    {
        SelfTestFailure(L"SELF-TEST STAGE failed: transform-work.\n");
        return transformWork;
    }
    traceSelfTest("RunTransformShapeRedrawSelfTest");
    if (const int shapeRedraw = RunTransformShapeRedrawSelfTest(); shapeRedraw != 0)
        return shapeRedraw;
    traceSelfTest("RunTransformPreviewSelfTest");
    if (const int transformPreview = RunTransformPreviewSelfTest(); transformPreview != 0)
    {
        SelfTestFailure(L"SELF-TEST STAGE failed: transform-preview.\n");
        return transformPreview;
    }
    traceSelfTest("RunDuplicateGestureSelfTest");
    if (const int duplicateGesture = RunDuplicateGestureSelfTest(); duplicateGesture != 0)
    {
        SelfTestFailure(L"SELF-TEST STAGE failed: duplicate-gesture.\n");
        return duplicateGesture;
    }
    traceSelfTest("RunTransformPolicySelfTest");
    if (const int transformPolicy = RunTransformPolicySelfTest(); transformPolicy != 0)
    {
        SelfTestFailure(L"SELF-TEST STAGE failed: transform-policy.\n");
        return transformPolicy;
    }
    traceSelfTest("RunShapeWorkSelfTest");
    if (const int shapeWork = RunShapeWorkSelfTest(); shapeWork != 0)
    {
        SelfTestFailure(L"SELF-TEST STAGE failed: shape-work.\n");
        return shapeWork;
    }
    traceSelfTest("RunGradientWorkSelfTest");
    if (const int gradientWork = RunGradientWorkSelfTest(); gradientWork != 0)
        return gradientWork;
    traceSelfTest("RunPixelMoveWorkSelfTest");
    if (const int pixelMoveWork = RunPixelMoveWorkSelfTest(); pixelMoveWork != 0)
        return pixelMoveWork;
    traceSelfTest("RunCropSelfTest");
    if (const int crop = RunCropSelfTest(); crop != 0)
    {
        return crop;
    }
    traceSelfTest("RunLayerEditsSelfTest");
    if (const int edits = RunLayerEditsSelfTest(); edits != 0)
    {
        return edits;
    }
    // The adjustment panel's live controls (review fixes wave 1b: RF-1107).
    traceSelfTest("RunUtilityReadbackSelfTest");
    if (const int utility = RunUtilityReadbackSelfTest(); utility != 0)
    {
        return utility;
    }
    traceSelfTest("RunAdjustSelfTest");
    if (const int adjust = RunAdjustSelfTest(); adjust != 0)
    {
        return adjust;
    }
    traceSelfTest("RunColorJobsSelfTest");
    if (const int colorJobs = RunColorJobsSelfTest(); colorJobs != 0)
    {
        return colorJobs;
    }
    traceSelfTest("RunAdjustBusySelfTest");
    if (const int adjustBusy = RunAdjustBusySelfTest(); adjustBusy != 0)
    {
        return adjustBusy;
    }
    traceSelfTest("RunColorCommitSelfTest");
    if (const int colorCommit = RunColorCommitSelfTest(); colorCommit != 0)
    {
        return colorCommit;
    }
    traceSelfTest("RunAdjustmentClosureSelfTest");
    if (const int adjustmentClosure = RunAdjustmentClosureSelfTest(); adjustmentClosure != 0)
    {
        return adjustmentClosure;
    }
    traceSelfTest("RunColorCancellationSelfTest");
    if (const int cancellation = RunColorCancellationSelfTest(); cancellation != 0)
    {
        return cancellation;
    }
    traceSelfTest("RunUiCancellationDispatchSelfTest");
    if (const int dispatch = RunUiCancellationDispatchSelfTest(); dispatch != 0)
        return dispatch;
    traceSelfTest("RunAdjustmentOpeningSelfTest");
    if (const int adjustmentOpening = RunAdjustmentOpeningSelfTest(); adjustmentOpening != 0)
    {
        return adjustmentOpening;
    }
    traceSelfTest("RunHostContinuationSelfTest");
    if (const int continuations = RunHostContinuationSelfTest(); continuations != 0)
    {
        return continuations;
    }
    traceSelfTest("RunHostFlowSelfTest");
    if (const int flows = RunHostFlowSelfTest(); flows != 0)
    {
        return flows;
    }
    traceSelfTest("RunPathClassificationSelfTest");
    if (const int classification = RunPathClassificationSelfTest(); classification != 0)
    {
        return classification;
    }
    traceSelfTest("RunProjectOpenSelfTest");
    if (const int opened = RunProjectOpenSelfTest(); opened != 0)
        return opened;
    traceSelfTest("RunImageImportSelfTest");
    if (const int imported = RunImageImportSelfTest(); imported != 0)
        return imported;
    traceSelfTest("RunProjectSaveSelfTest");
    if (const int projectSave = RunProjectSaveSelfTest(); projectSave != 0)
        return projectSave;
    traceSelfTest("RunExportReadbackSelfTest");
    if (const int exported = RunExportReadbackSelfTest(); exported != 0)
        return exported;
    // What a pointer move costs the chrome and its UI Automation snapshot (review fixes RF-1001).
    traceSelfTest("RunPreparedLayerRowsSelfTest");
    if (const int rows = RunPreparedLayerRowsSelfTest(); rows != 0)
        return rows;

    traceSelfTest("RunChromeSyncSelfTest");
    if (const int chromeSync = RunChromeSyncSelfTest(); chromeSync != 0)
    {
        SelfTestFailure(L"SELF-TEST STAGE failed: chrome-sync.\n");
        return chromeSync;
    }
    // Session and interaction state (review fixes RF-603, RF-607…RF-609, RF-612): the clipboard, capture and focus
    // loss, a close inside a chrome dispatch and the session end.
    traceSelfTest("RunClipboardSelfTest");
    if (const int clipboard = RunClipboardSelfTest(); clipboard != 0)
    {
        SelfTestFailure(L"SELF-TEST STAGE failed: clipboard-compatibility.\n");
        return clipboard;
    }
    traceSelfTest("RunClipboardWorkSelfTest");
    if (const int clipboardWork = RunClipboardWorkSelfTest(); clipboardWork != 0)
    {
        SelfTestFailure(L"SELF-TEST STAGE failed: clipboard-work.\n");
        return clipboardWork;
    }
    traceSelfTest("RunClipboardPrefillSelfTest");
    if (const int clipboardPrefill = RunClipboardPrefillSelfTest(); clipboardPrefill != 0)
    {
        SelfTestFailure(L"SELF-TEST STAGE failed: clipboard-prefill.\n");
        return clipboardPrefill;
    }
    traceSelfTest("RunClipboardDelayedSelfTest");
    if (const int clipboardDelayed = RunClipboardDelayedSelfTest(); clipboardDelayed != 0)
    {
        SelfTestFailure(L"SELF-TEST STAGE failed: clipboard-delayed.\n");
        return clipboardDelayed;
    }
    traceSelfTest("RunClipboardFaultSelfTest");
    if (const int clipboardFault = RunClipboardFaultSelfTest(); clipboardFault != 0)
    {
        SelfTestFailure(L"SELF-TEST STAGE failed: clipboard-fault.\n");
        return clipboardFault;
    }
    traceSelfTest("RunClipboardEndSessionSelfTest");
    if (const int clipboardEndSession = RunClipboardEndSessionSelfTest(); clipboardEndSession != 0)
        return clipboardEndSession;
    traceSelfTest("RunFileEndSessionSelfTest");
    if (const int fileEndSession = RunFileEndSessionSelfTest(); fileEndSession != 0)
        return fileEndSession;
    traceSelfTest("RunSessionSelfTest");
    if (const int session = RunSessionSelfTest(); session != 0)
    {
        SelfTestFailure(L"SELF-TEST STAGE failed: session.\n");
        return session;
    }
    // Rendering, viewport and frame loop (review fixes WP4).
    traceSelfTest("RunRenderingSelfTest");
    if (const int rendering = RunRenderingSelfTest(); rendering != 0)
    {
        return rendering;
    }

    traceSelfTest("HideChrome");
    _chrome->SetVisible(false);
    traceSelfTest("ReleaseDocumentSurfaces");
    _composition.ReleaseDocumentSurfaces();
    traceSelfTest("HiddenStatistics");
    const DxUi::EmbeddedStatistics hidden = _chrome->Statistics();
    if (hidden.surfaceBytes != 0)
    {
        SelfTestFailure(L"Hidden DxUi chrome retained a cached surface.\n");
        return 5;
    }
    if (_composition.CanvasSurfaceBytes() != 0)
    {
        SelfTestFailure(L"Hidden composition retained canvas surfaces.\n");
        return 5;
    }

    traceSelfTest("CloseMainWindow");
    CloseMainWindow();
    traceSelfTest("VerifyClosedChrome");
    // No Direct2D object of the chrome may outlive it: a cached icon document left for the static destructors at
    // exit releases the factory's last reference inside d2d1 and faults there (RF-1110).
    if (const int kept = LucideCachedDocumentCount(); kept != 0)
    {
        SelfTestFailure(std::format(L"{} icon documents outlived the chrome.\n", kept).c_str());
        return 5;
    }
    return 0;
}

#endif

HRESULT Application::RegisterWindowClass() noexcept
{
    WNDCLASSEXW windowClass{};
    windowClass.cbSize      = sizeof(windowClass);
    windowClass.style       = 0;
    windowClass.lpfnWndProc = WindowProcedure;
    windowClass.hInstance   = _instance;
    windowClass.hIcon       = static_cast<HICON>(
        LoadImageW(_instance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_SHARED));
    windowClass.hIconSm = static_cast<HICON>(
        LoadImageW(_instance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    if (! windowClass.hIcon || ! windowClass.hIconSm)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    windowClass.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.lpszClassName = kWindowClassName;

    if (! RegisterClassExW(&windowClass))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    _classRegistered = true;
    return S_OK;
}

HRESULT Application::CreateMainWindow(bool visible) noexcept
{
    constexpr DWORD extendedStyle = WS_EX_APPWINDOW | WS_EX_NOREDIRECTIONBITMAP;
    constexpr DWORD windowStyle   = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;

    const UINT dpi = _screenshotDpi != 0 ? _screenshotDpi : GetDpiForSystem();
    SIZE windowSize{};
    HRESULT result = CalculateWindowSizeForDpi(windowStyle, extendedStyle, dpi, windowSize);
    if (FAILED(result))
    {
        return result;
    }

    const std::wstring title = LoadStringResource(nullptr, IDS_APP_TITLE);
    const HWND window        = CreateWindowExW(extendedStyle,
                                               kWindowClassName,
                                               title.c_str(),
                                               windowStyle,
                                               CW_USEDEFAULT,
                                               CW_USEDEFAULT,
                                               windowSize.cx,
                                               windowSize.cy,
                                               nullptr,
                                               nullptr,
                                               _instance,
                                               this);
    if (! window)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    const UINT windowDpi = _screenshotDpi != 0 ? _screenshotDpi : GetDpiForWindow(window);
    result               = CalculateWindowSizeForDpi(windowStyle, extendedStyle, windowDpi, windowSize);
    if (FAILED(result))
    {
        return result;
    }
    // Fixed harness canvases must not be clamped to a hosted runner's small desktop by WM_GETMINMAXINFO.
    // This changes only the initial harness fixture; later window messages retain their ordinary policy.
    const UINT sizingFlags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE | ((! visible || ! _screenshotPath.empty()) ? SWP_NOSENDCHANGING : 0u);
    if (! SetWindowPos(window, nullptr, 0, 0, windowSize.cx, windowSize.cy, sizingFlags))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    // A saved placement (Specs/Core/Core_Settings.md) replaces the default size when it still meets a monitor.
    if (_settings.window.valid && _screenshotDpi == 0 && visible)
    {
        WINDOWPLACEMENT placement{};
        placement.length  = sizeof(placement);
        placement.showCmd = SW_HIDE;
        placement.rcNormalPosition =
            RECT{_settings.window.x, _settings.window.y, _settings.window.x + _settings.window.width, _settings.window.y + _settings.window.height};
        if (MonitorFromRect(&placement.rcNormalPosition, MONITOR_DEFAULTTONULL) != nullptr && SetWindowPlacement(window, &placement))
        {
            _restoreMaximized = _settings.window.maximized;
        }
    }

    result = RegisterDisplayPowerNotification(window);
    if (FAILED(result))
    {
        return result;
    }

    SetLastError(ERROR_SUCCESS);
    _windowCloakNotification.reset(SetWinEventHook(
        EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED, nullptr, OnWindowCloakEvent, GetCurrentProcessId(), GetCurrentThreadId(), WINEVENT_OUTOFCONTEXT));
    if (! _windowCloakNotification || ! SetPropW(window, kWindowCloakHookProperty, _windowCloakNotification.get()))
    {
        const DWORD error = GetLastError();
        _windowCloakNotification.reset();
        return error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_FAIL;
    }
    _windowCloaked = ReadWindowCloaked(window);

    DragAcceptFiles(window, TRUE);
    if (_screenshotDpi != 0)
    {
        _renderer.SetLayoutDpi(static_cast<float>(_screenshotDpi));
    }

    if (! visible)
    {
        ShowWindow(window, SW_HIDE);
    }
    if (! _settingsPath.empty() && ! StartSettingsWatch())
    {
        OutputDebugStringW(L"Settings live reload could not start.\n");
    }
    if (_settingsDeferredLegacy)
        (void)PostMessageW(window, kNoticeMessage, IDS_SETTINGS_MIGRATION_DEFERRED, 0);
    return S_OK;
}

HRESULT Application::RegisterDisplayPowerNotification(HWND window) noexcept
{
    _displayPowerNotification.reset(RegisterPowerSettingNotification(window, &GUID_SESSION_DISPLAY_STATUS, DEVICE_NOTIFY_WINDOW_HANDLE));
    if (! _displayPowerNotification)
    {
        const DWORD error = GetLastError();
        return error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_FAIL;
    }
    return S_OK;
}

HRESULT Application::InitializeRenderer() noexcept
{
    const HRESULT result = _renderer.Initialize(_window.get(), _forceWarp);
    if (FAILED(result))
    {
        return result;
    }
    _rendererReady = true;
    InvalidateFrame();
    if (_committedDisplayInitialized)
    {
        // The first admitted display needs this actual queue context before its initial source request.
        // Waiting for RenderFrame would settle that request without a graph and bind only afterwards.
        BindCompositionDevice();
        RETURN_IF_FAILED(_gpuBindingError);
    }
    return S_OK;
}

HRESULT Application::InitializeChrome() noexcept
{
    // Every chrome event lands on this Application (ChromeEvents).
    const DxUi::Failure::Scope failureScope;
    auto chrome = std::unique_ptr<ChromeHost>(new (std::nothrow) ChromeHost(*this));
    if (! chrome)
    {
        return E_OUTOFMEMORY;
    }
    const HRESULT result = chrome->Attach(_renderer.Device(), this, &Application::RequestFrameThunk);
    if (FAILED(result))
    {
        return result;
    }
    chrome->SetOwnerWindow(_window.get());
    _chrome = std::move(chrome);
    _renderer.SetChrome(_chrome.get());
    InvalidateFrame();
    return S_OK;
}

void Application::OnLayerSelected(Guid id) noexcept
{
    if (! _hostExecuting && (PolygonalInputOwner(_lassoInput.Opening()) || _historyWork.Busy() || _session.HasColorEdit() || _session.PendingGradient() ||
                             _session.PendingTransformEdit() || _opacityEdit || _activeHostRequest || _hostRequests.Size()))
    {
        ReportHostAdmission(QueueHostInput(HostLayerSelectInput{id}));
        return;
    }
    // A typed opacity belongs to the layer it started on: it records its entry before another is active.
    if (! CloseOpacityEdit())
        return;
    _session.SelectLayer(id);
    SyncChrome();
    InvalidateFrame();
}

void Application::TargetLayer(Guid id, bool mask, bool toggleMask) noexcept
{
    if (! _hostExecuting && (PolygonalInputOwner(_lassoInput.Opening()) || _historyWork.Busy() || _session.HasColorEdit() || _session.PendingGradient() ||
                             _session.PendingTransformEdit() || _opacityEdit || _activeHostRequest || _hostRequests.Size()))
    {
        ReportHostAdmission(QueueHostInput(HostLayerTargetInput{id, mask, toggleMask}));
        return;
    }
    // A stroke or warp in progress keeps its target (legacy selectLayerTarget waits for it).
    if (_session.PendingBrush() != nullptr || _session.HasPendingWarp())
    {
        return;
    }
    // As a command does: a typed opacity records its entry and a pending transform applies (legacy clickedLayer);
    // the session applies a pending gradient on a target switch (Decision D3).
    if (! CloseOpacityEdit())
        return;
    (void)EndCanvasEdit(CanvasEdit::Transform, EditEnd::Enter);
    _session.SelectLayerTarget(id, mask);
    if (toggleMask && _session.IsMaskSelected())
    {
        _session.ToggleLayerMask(id);
    }
    DocumentChanged();
}

void Application::OnLayerExpanded(Guid id, bool expanded) noexcept
{
    if (expanded)
    {
        _session.SetGroupCollapsed(id, false);
    }
    else
    {
        _session.SetGroupCollapsed(id, true);
    }
    if (_session.CollapsedGroupIDs().contains(id) != ! expanded)
        _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_ERROR_LAYER_ROWS);
    SyncChrome();
    InvalidateFrame();
}

void Application::OnLayerReordered(Guid source, Guid target, std::optional<Guid> parent, DxUi::TreeDropPlace place) noexcept
{
    if (! _hostExecuting && (PolygonalInputOwner(_lassoInput.Opening()) || _historyWork.Busy() || _session.HasColorEdit() || _session.PendingGradient() ||
                             _session.PendingTransformEdit() || _opacityEdit || _activeHostRequest || _hostRequests.Size()))
    {
        ReportHostAdmission(QueueHostInput(HostLayerReorderInput{source, target, parent, place}));
        return;
    }
    if (! CloseOpacityEdit())
        return;
    bool moved = false;
    if (place == DxUi::TreeDropPlace::Inside)
    {
        moved = _session.PlaceLayer(source, target);
    }
    else if (place == DxUi::TreeDropPlace::Before)
    {
        moved = _session.PlaceLayer(source, parent, target);
    }
    else
    {
        moved = _session.PlaceLayer(source, parent, target, false, true);
    }
    if (moved)
    {
        DocumentChanged();
    }
}

void Application::OnPickerColor(PickerTarget target, ChromeEditPhase phase, uint32_t argb) noexcept
{
    if (phase != ChromeEditPhase::Preview)
        SealSamplerForBoundary(); // A terminal picker callback ends its exact physical sampling target.
    switch (target)
    {
        case PickerTarget::Foreground:
        case PickerTarget::Background:
            // A well previews in the chrome and OK sets the palette. Reached from inside a DxUi callback: sync chrome on
            // the next frame rather than re-entering Prepare.
            if (phase == ChromeEditPhase::Commit)
            {
                if (_gradientCommitTicket)
                {
                    _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_STATUS_BUSY);
                    return;
                }
                if (target == PickerTarget::Foreground)
                {
                    _session.SetForegroundColor(argb);
                }
                else
                {
                    _session.SetBackgroundColor(argb);
                }
                RefreshGradientJobs();
                _layoutDirty = true;
                InvalidateFrame();
            }
            return;
        case PickerTarget::GradientShadows:
        case PickerTarget::GradientHighlights: OnAdjustColor(phase, argb, target == PickerTarget::GradientHighlights); return;
        case PickerTarget::SizeExtension: OnSizeColor(phase, argb); return;
    }
}

void Application::OnChromeLayout() noexcept
{
    _layoutDirty = true;
    InvalidateFrame();
}

HRESULT Application::InitializeDocument() noexcept
{
    _session.CreateDocument(kDefaultClientWidth, kDefaultClientHeight, true);
    _tool = EditorTool::Move;
    if (_chrome)
    {
        _chrome->SetTool(_tool);
    }
    // A demo may pick its own tool; its layers and selection count as saved.
#if defined(ENABLE_TESTS)
    ApplyDemo();
#endif
    _session.history.MarkSaved();
    _documentPath.clear();
    _documentIsArchive = false;
    _documentArchiveVersion.reset();
    _documentFolderVersion.reset();
    BindCompositionDevice();
    DocumentChanged();
    return S_OK;
}

Vec2 Application::DocumentSize() const noexcept
{
    if (! _session.Document().has_value())
    {
        return Vec2{1, 1};
    }
    return Vec2{static_cast<double>(_session.Document().value().width), static_cast<double>(_session.Document().value().height)};
}

void Application::DocumentChanged() noexcept
{
    if (! _shutdownStarted && _polygonalPressState && _polygonalPressState->controller && _polygonalPressState->admissionSource &&
        _polygonalPressState->admissionSource->document.documentSerial != _session.DocumentSerial())
    {
        // A replaced/cleared document supplies readiness even when no further raw input can reach
        // this parked original. Cancel and resume its existing ticket; never mutate the new session
        // through the old writer or wait for another pointer event to release its retained owners.
        (void)_jobs.Cancel(_polygonalPressState->original);
        if (_polygonalPressState->waiting)
            (void)_jobs.Resume(_polygonalPressState->original);
    }
    if (_committedDisplayInitialized)
        _committedDisplay.RequestOwner();
    _historyResidencySource.RetryDeferred();
    RefreshColorJobs();
    SyncColorLookupPreview();
    _composition.InvalidateDocument();
    SyncChrome();
    InvalidateFrame();
}

void Application::SyncChrome() noexcept
{
    const ScopedUiTiming timing{UiTimingKind::ChromeSync};
    RefreshGradientJobs();
    RefreshPixelMoveJobs();
    RefreshTransformPreviewJobs();
    if (! _chrome)
    {
        return;
    }
    ++_chromeSyncs;
    ++_cursorRevision; // the session may have changed: the cursor decides afresh (RF-1002)
    // Every document change ends here: an edit the document's pixel budget refused (a paste, Layer via Copy, a
    // duplicate, a mask, the floating selection's merge, a filter's grown grid, a distortion, a shape) says so once,
    // whichever path ran it (Decision D7).
    if (_session.TakeBudgetRefusal())
    {
        ReportBudgetRefusal();
    }
    if (_renameLayer.has_value())
    {
        // The Rename card closes once its layer is gone (Undo, a delete, a merge, another document).
        const bool present = _session.Document().has_value() && std::any_of(_session.Document()->layers.begin(),
                                                                            _session.Document()->layers.end(),
                                                                            [&](const ImageLayer& layer) { return layer.id == _renameLayer.value(); });
        if (! present)
        {
            CloseRenameCard();
        }
    }
    // Each push below writes only what changed (ChromeHost's `_resync`, RF-1001): a sync that finds the chrome as it
    // shows writes nothing and costs no preparation.
    const bool dirty = _session.history.IsModified();
    _chrome->SetDocumentTitle(FileTitle(_documentPath), dirty);
    // The active layer's mask: its row's badge shows the target, and the Layer menu's mask commands follow it (RF-907).
    const ImageLayer* maskOwner = _session.ActiveLayer();
    const bool hasMask          = maskOwner != nullptr && maskOwner->mask.has_value();
    const bool maskTargeted     = hasMask && _session.IsMaskSelected();
    _chrome->SetMaskCommands(hasMask, maskTargeted, hasMask && maskOwner->mask->linked, ! hasMask || maskOwner->mask->enabled);
    _chrome->SetUndoRedoNames(_session.history.UndoName(), _session.history.RedoName(), _session.history.CanUndo(), _session.history.CanRedo());
    _chrome->SetEditTargets(_session.IsMaskSelected() && _session.ActiveLayer() != nullptr && _session.ActiveLayer()->mask.has_value(),
                            _session.CanTransformSelection(),
                            _session.ActiveLayer() != nullptr && _session.ActiveLayer()->maskSourceID.has_value(),
                            [&]
    {
        const std::optional<DocumentSession::MergePlan> plan = _session.PlanMerge();
        return ! plan.has_value() ? 0 : plan->action == L"Merge Group" ? 1 : plan->action == L"Merge Layers" ? 2 : 0;
    }());
    SyncAdjustPanel();
    SyncSizeCard();
    SyncStatus();
    _chrome->SetTool(_tool);
    // A targeted mask's wells show the mask palette per the Paint choice (RF-1113, legacy paletteColor).
    _chrome->SetPalette(_session.ForegroundColor(), _session.BackgroundColor(), maskTargeted ? std::optional<bool>(_session.maskPaintWhite) : std::nullopt);
    const ImageLayer* activeLayer = _session.ActiveLayer();
    // The stepper waits while a panel owns the document (legacy canEditAppearance).
    _chrome->SetActiveLayerOpacity(activeLayer != nullptr && ! activeLayer->isGroup && ! _session.HasColorEdit() ? std::optional<double>(activeLayer->opacity)
                                                                                                                 : std::nullopt);

    // The canvas hole follows the layout the pushes above asked for, and the overlays below follow the hole: lay out,
    // push the rest. Renderer::Render prepares the chrome once at the frame boundary (RF-1001).
    // Command dispatch and completed-result publication must not paint a chrome surface here.
    const float dpi = ChromeDpi();
    _chrome->Layout(_renderer.Width(), _renderer.Height(), dpi);
    // Tree selection scrolls immediately. Publish rows only after its actual viewport is arranged;
    // publication into the initial zero-size bounds leaves a stale one-row scroll offset.
    if (_preparedLayerRowsEnabled)
        SyncPreparedLayerRows();
    else
        _chrome->SetLayers(_session.LayerRows(), _session.ActiveLayerID(), maskTargeted);
    const CanvasHole hole = _chrome->HolePixels();
    _viewport.Resize(Vec2{std::max(1.0f, hole.width), std::max(1.0f, hole.height)}, std::max(1.0f, dpi / 96.0f), DocumentSize());

    // The Move tool's header, box and snap guides follow the pending edit or the active layer.
    _chrome->SetTransformInspector(TransformInspector());
    SyncTransformOverlay();

    // Selection tools: the header mirrors the session; the outline shows in every tool.
    const bool hasDocument = _session.Document().has_value();
    SelectionInspectorState selection;
    selection.visible     = EditorToolIsSelection(_tool);
    selection.enabled     = hasDocument;
    selection.tool        = selection.visible ? _tool : EditorTool::Marquee;
    selection.marqueeKind = _session.marqueeKind == LassoKind::Ellipse ? 1 : 0;
    selection.lassoKind   = _session.lassoKind == LassoKind::Polygonal ? 1 : 0;
    selection.mode        = static_cast<int>(_session.DisplayedSelectionMode());
    selection.antialiasVisible =
        _tool == EditorTool::Lasso || _tool == EditorTool::Wand || (_tool == EditorTool::Marquee && _session.marqueeKind == LassoKind::Ellipse);
    selection.antialiased     = _session.selectionAntialiased;
    selection.tolerance       = _session.wandSettings.tolerance;
    selection.sampleSize      = static_cast<int>(_session.wandSettings.sampleSize);
    selection.sampleAllLayers = _session.wandSettings.sampleAllLayers;
    selection.contiguous      = _session.wandSettings.contiguous;
    selection.canModify       = _session.CanModifySelection();
    selection.expandAmount    = _selectionExpandAmount;
    selection.contractAmount  = _selectionContractAmount;
    // The overlay shares the original pixel-move geometry; dragging changes only its scalar mapping.
    const SelectionDisplayValue current = _session.DisplayedSelectionValue();
    selection.hasSelection              = current.selection.has_value();
    selection.isEmpty                   = current.selection.has_value() && current.selection->IsEmpty();
    _chrome->SetSelectionInspector(selection);
    SyncSelectionOverlay(&current);

    // Brush and Eraser: the header mirrors the session; the tip circle follows the pointer.
    BrushInspectorState brush;
    brush.visible        = EditorToolIsBrush(_tool);
    brush.enabled        = hasDocument;
    brush.tool           = EditorToolIsBrush(_tool) ? _tool : EditorTool::Brush;
    brush.mode           = _session.brushMode == BrushToolMode::Erase ? 1 : 0;
    brush.size           = _session.brushSettings.diameter;
    brush.hardness       = _session.brushSettings.hardness * 100.0;
    brush.opacity        = _session.brushSettings.opacity * 100.0;
    brush.maskSelected   = _session.IsMaskSelected();
    brush.maskPaintWhite = _session.maskPaintWhite;
    brush.foregroundArgb = _session.ForegroundColor();
    brush.healMode       = static_cast<int>(_session.spotHealingMode);
    brush.cloneAligned   = _session.cloneSettings.aligned;
    brush.cloneAllLayers = _session.cloneSettings.sampleAllLayers;
    brush.cloneHasSource = _session.cloneSource.has_value();
    brush.smearMode      = static_cast<int>(_session.smearMode);
    _chrome->SetBrushInspector(brush);
    SyncBrushCursor();

    // Gradient and Shape headers.
    const auto argbOf = [](const std::array<double, 4>& color)
    {
        const auto byte = [](double value) { return static_cast<uint32_t>(std::lround(std::clamp(value, 0.0, 1.0) * 255.0)); };
        return (byte(color[3]) << 24) | (byte(color[0]) << 16) | (byte(color[1]) << 8) | byte(color[2]);
    };
    const std::array<std::array<double, 4>, 2> ends = _session.GradientColors();
    GradientInspectorState gradient;
    gradient.enabled      = hasDocument;
    gradient.shape        = _session.gradientSettings.shape == GradientShape::Radial ? 1 : 0;
    gradient.style        = _session.gradientSettings.style == GradientStyle::ForegroundToTransparent ? 1 : 0;
    gradient.reversed     = _session.gradientSettings.reversed;
    gradient.opacity      = _session.gradientSettings.opacity * 100.0;
    gradient.maskSelected = _session.IsMaskSelected();
    gradient.pending      = _session.PendingGradient() != nullptr;
    gradient.startArgb    = argbOf(ends[0]);
    gradient.endArgb      = argbOf(ends[1]);
    _chrome->SetGradientInspector(gradient);
    ShapeInspectorState shape;
    shape.enabled        = hasDocument;
    shape.kind           = _session.shapeKind == ShapeKind::Ellipse ? 1 : 0;
    shape.radius         = _session.shapeCornerRadius;
    shape.foregroundArgb = _session.ForegroundColor();
    _chrome->SetShapeInspector(shape);
    SyncCropChrome();
    SyncToolOverlays();
    SyncStrokePreview();
    // Rapid independent gestures need current live bounds before the next frame. This acknowledges layout only;
    // painting, surface allocation and accessibility/text-geometry publication stay in the frame preparation.
    (void)_chrome->PrepareInteraction(_renderer.Width(), _renderer.Height(), dpi);
}

void Application::SyncView() noexcept
{
    if (! _chrome)
    {
        return;
    }
    // A pan or a zoom moves the canvas under the chrome: the status bar's zoom and what the overlay draws over the
    // canvas follow it. No header, panel, menu, title or layer row depends on the view, so none is rebuilt, and the
    // frame prepares whatever changed (RF-1001).
    SyncStatus();
    SyncTransformOverlay();
    SyncSelectionOverlay(nullptr);
    SyncBrushCursor();
    SyncCropChrome();
    SyncToolOverlays();
    InvalidateFrame();
}

float Application::ChromeDpi() const noexcept
{
    const float dpi = _screenshotDpi != 0 ? static_cast<float>(_screenshotDpi) : (_window ? static_cast<float>(GetDpiForWindow(_window.get())) : 96.0f);
    return dpi > 0.0f ? dpi : 96.0f;
}

void Application::SyncStatus() noexcept
{
    // The three texts are formatted only when what they show changed: a pan changes none of them.
    const std::optional<CanvasDocument>& document = _session.Document();
    StatusKey key;
    key.percent  = static_cast<int>(_viewport.zoom * 100.0 + 0.5);
    key.document = document.has_value();
    key.width    = document.has_value() ? document->width : 0;
    key.height   = document.has_value() ? document->height : 0;
    key.tool     = _tool;
    key.chrome   = _chrome->DisplayRevision();
    if (_statusKey == key)
    {
        return;
    }
    _statusKey        = key;
    std::wstring zoom = FormatStringResource(nullptr, IDS_STATUS_ZOOM, key.percent);
    std::wstring size =
        key.document ? FormatStringResource(nullptr, IDS_STATUS_SIZE, key.width, key.height) : LoadStringResource(nullptr, IDS_STATUS_NO_DOCUMENT);
    // The tool's effective chord (a replacement or the catalog default); a tool whose key was cleared shows its name.
    std::wstring toolName        = LoadStringResource(nullptr, EditorToolNameId(_tool));
    const std::wstring toolChord = _chrome->CommandChordText(ChromeHost::SelectToolCommand(_tool));
    std::wstring tool            = toolChord.empty() ? std::move(toolName) : FormatStringResource(nullptr, IDS_STATUS_TOOL, toolName, toolChord);
    _chrome->SetStatus(std::move(zoom), std::move(size), std::move(tool));
}

TransformInspectorState Application::TransformInspector() const
{
    TransformInspectorState inspector;
    inspector.visible = _tool == EditorTool::Move;
    if (! _session.Document().has_value() || ! inspector.visible)
    {
        return inspector;
    }
    const std::optional<TransformEdit>& edit = _session.PendingTransformEdit();
    const ImageLayer* active                 = _session.ActiveLayer();
    std::optional<LayerTransform> value;
    if (edit.has_value())
    {
        value = edit->draft;
    }
    else if (active != nullptr)
    {
        value = _session.EditedTransform(*active);
    }
    inspector.enabled     = _session.CanTransform() || edit.has_value();
    inspector.editing     = edit.has_value();
    inspector.distorted   = edit.has_value() && edit->corners.has_value();
    inspector.targetsMask = _session.TransformTargetsMask();
    if (value.has_value())
    {
        const std::optional<Vec2> pixels = _session.TransformPixelSize();
        Vec2 pixelSize                   = value->size;
        if (pixels.has_value())
        {
            pixelSize = pixels.value();
        }
        else if (active != nullptr && active->asset.has_value() && active->asset->image.HasStorage())
        {
            pixelSize = Vec2{static_cast<double>(active->asset->image.Width()), static_cast<double>(active->asset->image.Height())};
        }
        inspector.x        = value->origin.x;
        inspector.y        = value->origin.y;
        inspector.width    = value->size.x;
        inspector.height   = value->size.y;
        inspector.scale    = value->ScalePercent(pixelSize);
        inspector.rotation = value->rotation;
        inspector.sampling = value->sampling == LayerSampling::Nearest ? 0 : value->sampling == LayerSampling::Smooth ? 1 : 2;
    }
    inspector.autoSelect   = _transformAutoSelect;
    inspector.showControls = _showsTransformControls;
    inspector.lockRatio    = _locksTransformRatio;
    return inspector;
}

std::optional<TransformOverlayGeometry> Application::TransformBox() const
{
    if (_tool != EditorTool::Move || ! _session.Document().has_value())
    {
        return std::nullopt;
    }
    const Vec2 documentSize                  = DocumentSize();
    const std::optional<TransformEdit>& edit = _session.PendingTransformEdit();
    const ImageLayer* active                 = _session.ActiveLayer();
    if (! _showsTransformControls && ! (edit.has_value() && edit->persistent))
    {
        return std::nullopt;
    }
    if ((edit.has_value() && edit->group.has_value()) || (! edit.has_value() && _session.TransformsAsGroup()))
    {
        if (edit.has_value() && edit->corners.has_value())
        {
            return TransformOverlayGeometry::FromCorners(edit->corners.value(), _viewport, documentSize);
        }
        const std::optional<LayerTransform> box = edit.has_value() ? std::optional<LayerTransform>(edit->draft) : _session.GroupTransformBox();
        if (box.has_value())
        {
            return TransformOverlayGeometry::FromTransform(box.value(), _viewport, documentSize);
        }
        return std::nullopt;
    }
    if (active != nullptr && active->asset.has_value() && ! active->isGroup && _session.CanTransform())
    {
        if (edit.has_value() && edit->layerID == active->id && edit->corners.has_value())
        {
            return TransformOverlayGeometry::FromCorners(edit->corners.value(), _viewport, documentSize);
        }
        return TransformOverlayGeometry::FromTransform(_session.EditedTransform(*active), _viewport, documentSize);
    }
    return std::nullopt;
}

void Application::SyncTransformOverlay() noexcept
{
    // The Crop tool's frame is the box there (SyncCropChrome).
    const bool hasDocument = _session.Document().has_value();
    if (_tool == EditorTool::Crop && hasDocument)
    {
        return;
    }
    _overlayGeometry = TransformBox();
    // The guides go through buffers kept between calls: a drag's guides allocate nothing once they have room.
    _guideXs.clear();
    _guideYs.clear();
    if (_tool == EditorTool::Move && hasDocument)
    {
        const Vec2 documentSize = DocumentSize();
        for (const double x : _session.LastSnapGuides().xs)
        {
            _guideXs.push_back(static_cast<float>(_viewport.ViewFromDocument(Vec2{x, 0.0}, documentSize).x));
        }
        for (const double y : _session.LastSnapGuides().ys)
        {
            _guideYs.push_back(static_cast<float>(_viewport.ViewFromDocument(Vec2{0.0, y}, documentSize).y));
        }
    }
    _chrome->SetTransformOverlay(_overlayGeometry, _guideXs, _guideYs);
}

bool Application::AdoptPreparedSelectionOutlineOwner(PreparedSelectionOutline outline, std::vector<CanvasOverlay::OutlineLoop>& retired) noexcept
{
    if (! _chrome || ! _session.Document() || ! outline.HasStorage() || _selectionOutlineInitialized)
        return false; // The original numeric result retires in its original worker; no unused owner cache.
    const auto shown    = _session.DisplayedSelectionValue();
    const auto identity = shown.selection ? shown.selection->loops.Identity() : nullptr;
    if (outline.SourceIdentity() != identity)
        return false; // Another displayed edit cannot adopt a different source's points.
    const auto anchor = outline.Anchor();
    if (! _chrome->SetPreparedSelectionOutline(std::move(outline), retired))
        return false;
    _overlaySelection       = shown.selection;
    _overlaySelectionAnchor = anchor;
    _overlayScale           = 0; // Force the existing scalar mapping update at the ensuing SelectionChanged sync.
    return true;
}

void Application::SyncSelectionOverlay(const SelectionDisplayValue* shown) noexcept
{
    if (_selectionOutlineInitialized)
    {
        SyncPreparedSelectionOutlineOwner(shown);
        return;
    }
    const bool hasDocument  = _session.Document().has_value();
    const auto& current     = shown ? shown->selection : _overlaySelection;
    const Vec2 translation  = shown ? shown->translation : _overlaySelectionTranslation;
    const Vec2 documentSize = DocumentSize();
    const Vec2 origin       = _viewport.DocumentRectOrigin(documentSize);
    const double scale      = _viewport.ViewScale();
    _marchingAnts           = hasDocument && current.has_value() && ! current->IsEmpty();
    // Source identity is held by the cache. View and pixel-move changes never compare or convert every point.
    const bool geometryChanged = shown && (current.has_value() != _overlaySelection.has_value() ||
                                           (current && current.value().loops.Identity() != _overlaySelection.value().loops.Identity()));
    if (! hasDocument)
    {
        if (_overlaySelection)
        {
            _overlaySelection.reset();
            _overlaySelectionTranslation = {};
            _overlaySelectionAnchor      = {};
            _chrome->SetSelectionOutline({});
        }
    }
    else if (geometryChanged)
    {
        std::vector<std::vector<D2D1_POINT_2F>> loops;
        _overlaySelectionAnchor = {};
        if (current)
        {
            if (const auto bounds = current.value().Bounds())
                _overlaySelectionAnchor = {bounds->minX, bounds->minY};
            loops.reserve(current.value().loops.size());
            for (const SelectionLoop& loop : current.value().loops)
            {
                std::vector<D2D1_POINT_2F> converted;
                converted.reserve(loop.size());
                for (const Vec2& point : loop)
                    converted.push_back(
                        D2D1::Point2F(static_cast<float>(point.x - _overlaySelectionAnchor.x), static_cast<float>(point.y - _overlaySelectionAnchor.y)));
                loops.push_back(std::move(converted));
            }
        }
        _overlaySelection = current;
        _chrome->SetSelectionOutline(std::move(loops));
    }
    if (hasDocument && (geometryChanged || origin != _overlayOrigin || scale != _overlayScale || _viewport.backingScale != _overlayBacking ||
                        translation != _overlaySelectionTranslation))
    {
        // Add the anchor in double before narrowing; large translated coordinates do not cancel in float.
        const Vec2 mapped{origin.x + (_overlaySelectionAnchor.x + translation.x) * scale, origin.y + (_overlaySelectionAnchor.y + translation.y) * scale};
        _chrome->SetSelectionMapping(mapped, scale, ChromeDpi());
        _overlayOrigin               = origin;
        _overlayScale                = scale;
        _overlayBacking              = _viewport.backingScale;
        _overlaySelectionTranslation = translation;
    }
    SyncLassoOverlay();
}

void Application::SyncLassoOverlay() noexcept
{
    if (_lassoDraftDisplayEnabled)
    {
        SyncPreparedLassoDraftOwner();
        return;
    }
    const bool hasDocument = _session.Document().has_value();
    const Vec2 origin      = _viewport.DocumentRectOrigin(DocumentSize());
    const double scale     = _viewport.ViewScale();
    std::optional<CanvasOverlay::Draft> draft;
    if (hasDocument && _session.PendingLasso().has_value())
    {
        const LassoDraft& pending = _session.PendingLasso().value();
        CanvasOverlay::Draft converted;
        converted.kind = pending.kind;
        converted.points.reserve(pending.points.size());
        for (const Vec2& point : pending.points)
        {
            converted.points.push_back(D2D1::Point2F(static_cast<float>(origin.x + point.x * scale), static_cast<float>(origin.y + point.y * scale)));
        }
        if (pending.cursor.has_value())
        {
            converted.cursor =
                D2D1::Point2F(static_cast<float>(origin.x + pending.cursor->x * scale), static_cast<float>(origin.y + pending.cursor->y * scale));
        }
        draft = std::move(converted);
    }
    _chrome->SetLassoDraft(std::move(draft));
}

void Application::BindCompositionDevice() noexcept
{
    ID3D11Device* device         = _renderer.Device();
    ID3D11DeviceContext* context = _renderer.Context();
    if (! device || ! context)
    {
        _strokeFinishSource.PrepareDeviceReplacementOwner();
        _gpuWork.RetireDevice();
        _gpuBindingError = E_UNEXPECTED;
        _composition.ReleaseDeviceResources();
        DropBrushEngine();
        _boundDeviceGeneration = 0;
        if (_recordedCommandsInitialized)
            _recordedCommands.DeviceChangedOwner();
        if (_committedDisplayInitialized)
        {
            _committedDisplay.DeviceChangedOwner();
            _pendingDisplay.DeviceChangedOwner();
        }
        if (_selectionOutlineInitialized)
            _selectionOutlineDisplay.RetryOwner();
        _strokeFinishSource.DeviceChangedOwner();
        return;
    }
    // A rebuilt device can come back at the old one's address: the generation tells them apart.
    if (_composition.Device() != device || _boundDeviceGeneration != _renderer.DeviceGeneration())
    {
        _strokeFinishSource.PrepareDeviceReplacementOwner();
        _boundDeviceGeneration = _renderer.DeviceGeneration();
        _gpuBindingError       = _composition.CreateDeviceResources(device, context);
        if (_gpuWorkInitialized)
        {
            _gpuWork.RetireDevice();
            if (SUCCEEDED(_gpuBindingError))
                _gpuBindingError = _gpuWork.Bind(device, context);
        }
        // The brush computes coverage on the same device; without it the CPU kernel paints. A stroke in
        // flight on the old device is dropped with it.
        DropBrushEngine();
        (void)_brushEngine.Initialize(device, context);
        _session.SetBrushEngine(_brushEngine.Ready() ? &_brushEngine : nullptr);
        if (_recordedCommandsInitialized)
            _recordedCommands.DeviceChangedOwner();
        if (_committedDisplayInitialized)
        {
            _committedDisplay.DeviceChangedOwner();
            _pendingDisplay.DeviceChangedOwner();
        }
        if (_selectionOutlineInitialized)
            _selectionOutlineDisplay.RetryOwner();
        _strokeFinishSource.DeviceChangedOwner();
    }
}

void Application::DropBrushEngine() noexcept
{
    _session.CancelBrush();
    _brushEngine.Release();
    _session.SetBrushEngine(nullptr);
}

void Application::CloseMainWindow() noexcept
{
    Shutdown();
}

void Application::Shutdown() noexcept
{
#if defined(ENABLE_TESTS)
    DisarmUiCancellationTimer(); // The diagnostic event/log remain owned until after the scheduler joins Close.
#endif
    if (_jobs.InUiCallback())
    {
        _shutdownDeferred = true;
        return;
    }
    if (_shutdownStarted)
    {
        return;
    }
    _shutdownStarted  = true;
    _shutdownDeferred = false;
    _selectionCursorRequests.Close();
    if (_selectionCursorTicket)
        (void)_jobs.Cancel(_selectionCursorTicket.value());
    if (_selectionOutlineInitialized)
        _selectionOutlineDisplay.StopOwner();
    if (_utilityReadbackInitialized)
        _utilityReadback.StopOwner();
    if (_committedDisplayInitialized)
    {
        _pendingDisplay.StopOwner();
        _committedDisplay.StopOwner();
    }
    if (_recordedCommandsInitialized)
        _recordedCommands.StopOwner();
    _historyResidencySource.StopNotifications();
    _layerRowsSource.StopNotifications();
    StopHostContinuations();
    CancelColorJobs();
    CancelGradientJobs();
    CancelPixelMoveJobs();
    CancelTransformPreviewJobs();
    _jobs.RequestStop();
    RetireTransformRestore();
    _duplicateGesture.reset();
    if (_window)
    {
        ShowWindow(_window.get(), SW_HIDE);
    }
    _pathReadWait.StopNotifications();
    _retryWait.StopNotifications();
    _gpuWork.StopNotifications();
    // The only normal host join: the window is hidden and its close has already been confirmed. All borrowed
    // session/device/chrome owners and the localization satellite remain alive until every callback returns.
    _jobs.Close({[](void* opaque) noexcept
    {
        auto& owner = *static_cast<Application*>(opaque);
        // Producer callbacks and their wrappers have joined; graphics ownership remains here.
#if defined(ENABLE_TESTS)
        if (auto* probe = owner._shutdownTestProbe; probe && probe->checkJoined)
            probe->checkJoined(probe->checkContext);
#endif
        // The native callback joined, but its event remains alive through final worker IO acknowledgement.
        owner._pathReadWait.DetachJoinedOwner();
        // Detach engines without CancelBrush's synchronous CPU-graph destruction.
        owner._session.DetachCoverageForShutdown();
        owner._brushEngine.Release();
        owner._retryWait.CloseAfterWorkers();
        owner.ClearPreparedLayerRows();
        // Retire the owner-held semantic snapshot while the full-graph sink/pool still exist. External
        // providers retain their independent immutable source and endpoint through later disconnection.
        if (owner._chrome)
            owner._chrome->DetachAccessibility();
        owner._layerRowsSource.CloseAfterWorkers();
        owner._historyResidencySource.CloseAfterWorkers();
        owner.PrepareStrokeFinishJoinedShutdownOwner();
        if (owner._recordedCommandsInitialized)
            owner._recordedCommands.AcknowledgeJoinedShutdownOwner();
        if (owner._committedDisplayInitialized)
        {
            owner._pendingDisplay.JoinedShutdownOwner();
            owner._committedDisplay.JoinedShutdownOwner();
        }
        if (owner._selectionOutlineInitialized)
            owner._selectionOutlineDisplay.JoinedShutdownOwner();
        owner._gpuWork.CloseAfterWorkers();
        owner._gpuWorkInitialized = false;
        owner._shapeCommitPreview.reset();
        owner._composition.EndStroke();
        owner._composition.SetAdjustmentPreview(std::nullopt);
        owner._composition.ReleaseDeviceResources();
#if defined(ENABLE_TESTS)
        if (auto* probe = owner._shutdownTestProbe)
        {
            ++probe->ownerCalls;
            probe->draftAliveAtDetach      = ! probe->draft.expired();
            probe->liveDraftAliveAtDetach  = ! probe->liveDraft.expired();
            probe->graphicsDetachedOnOwner = GetCurrentThreadId() == probe->owner && ! owner._brushEngine.Ready() && owner._renderer.Device();
            probe->reservationAndWakeAlive = owner._jobs.WakeHandle() && owner._jobs.ReservedMemoryBytes() != 0;
            if (probe->checkOwner)
                probe->checkOwner(probe->checkContext);
        }
#endif
    },
                 [](void* opaque) noexcept
    {
        auto& owner = *static_cast<Application*>(opaque);
        if (owner._committedDisplayInitialized)
        {
            owner._pendingDisplay.RetireShutdownForWork();
            owner._committedDisplay.RetireShutdownForWork();
        }
        if (owner._selectionOutlineInitialized)
            owner._selectionOutlineDisplay.RetireShutdownForWork();
        // MSVC hash-container move construction can allocate. Release every large owning root
        // directly on the final worker instead; shutdown must remain safe under allocation refusal.
        owner._session.RetireCpuForShutdown();
        owner._canvasCloneSample.reset();
        // Producer callbacks and owner-affine graphics detachment have finished. These host caches own
        // only CPU pixels/selection geometry and can otherwise keep the final large reference on owner.
        owner._drag.emplace<std::monostate>();
        owner._overlaySelection.reset();
        owner._overlayLassoDraft.reset();
#if defined(ENABLE_TESTS)
        if (owner._uiBenchmark)
        {
            // RunUiBenchmark and UiTimingCapture still borrow the state after Run returns. Keep result/
            // timing/path metadata alive; release only its immutable document and raster ownership here.
            static_assert(std::is_nothrow_default_constructible_v<CanvasDocument> && std::is_nothrow_move_assignable_v<CanvasDocument>);
            owner._uiBenchmark->fixture             = {};
            owner._uiBenchmark->imageImportBaseline = {};
            owner._uiBenchmark->previousImage       = {};
            owner._uiBenchmark->previousPreview     = {};
        }
#endif
#if defined(ENABLE_TESTS)
        if (auto* probe = owner._shutdownTestProbe)
        {
            APTTYPE apartment{};
            APTTYPEQUALIFIER qualifier{};
            probe->mta.store(SUCCEEDED(CoGetApartmentType(&apartment, &qualifier)) && apartment == APTTYPE_MTA);
            probe->offOwner.store(GetCurrentThreadId() != probe->owner);
            probe->draftRetired.store(probe->draft.expired());
            probe->liveDraftRetired.store(probe->liveDraft.expired());
            probe->hostCpuRootsRetired.store(
                std::holds_alternative<std::monostate>(owner._drag) && ! owner._overlaySelection &&
                (! owner._uiBenchmark || (owner._uiBenchmark->fixture.layers.empty() && owner._uiBenchmark->imageImportBaseline.layers.empty() &&
                                          ! owner._uiBenchmark->previousImage.HasStorage() && ! owner._uiBenchmark->previousPreview.HasStorage())));
            probe->workerCalls.fetch_add(1);
        }
#endif
    },
                 this});
    _pathClassificationTicket.reset();
    _pathReadWait.CloseAfterFinalWorkers();
    // Real Close has returned from final worker retirement; no useful parent or borrowed route remains.
    if (_utilityReadbackInitialized)
    {
        if (! _utilityReadback.ReleaseJoinedChargesOwner() || ! _utilityReadback.CloseOwner())
            std::terminate();
        _utilityReadbackInitialized = false;
    }
    if (_selectionOutlineInitialized)
    {
        if (! _selectionOutlineDisplay.CloseAfterWorkersOwner())
            std::terminate();
        _selectionOutlineInitialized = false;
        _selectionOutlineViewValid   = false;
        _lassoDraftDisplayEnabled    = false;
        _lassoDraftViewValid         = false;
    }
    _finalPublicationShutdownGpu.ResetOwner();
    _strokeFinishShutdownGpu.ResetOwner();
    _strokeFinishShutdownDisplayGpu.ResetOwner();
    if (_committedDisplayInitialized)
    {
        if (! _pendingDisplay.CloseAfterWorkersOwner() || ! _committedDisplay.CloseAfterWorkersOwner())
            std::terminate();
        _pendingDisplayInitialized   = false;
        _committedDisplayInitialized = false;
#if defined(ENABLE_TESTS)
        _committedDisplayAllowHiddenForTest = false;
#endif
        _acknowledgedCommittedDisplay = nullptr;
    }
    if (_recordedCommandsInitialized)
    {
        if (! _recordedCommands.CloseOwner())
            std::terminate();
        _recordedCommandsInitialized = false;
    }
    if (_clipboardStamp)
        (void)_historyWork.Finish(_clipboardStamp.value());
    _clipboardStamp.reset();
    _clipboardTicket.reset();
    // Suppressed file completions keep their exact writer/stamp alive until this completed join.
    if (_projectSaveStamp)
        (void)_historyWork.Finish(_projectSaveStamp.value());
    _projectSaveStamp.reset();
    _projectSaveTicket.reset();
    _projectSaveWrite.reset();
    if (_exportStamp)
        (void)_historyWork.Finish(_exportStamp.value());
    _exportStamp.reset();
    _exportTicket.reset();
    _exportWrite.reset();
    ClearEndSessionWriteBlock();
    _shapeTicket.reset();
    _maskTicket.reset();
    _maskStamp.reset();
    _layerCopyTicket.reset();
    _layerCopyStamp.reset();
    _transformWorkTicket.reset();
    _transformWorkStamp.reset();
    // Close joins and retires every job while deliberately suppressing completion callbacks. Clear the
    // preview's owner ticket only after that acknowledgement; CancelTransformPreviewJobs closed its mailbox.
    _transformPreviewTicket.reset();
    // Cancellation retains these admitted records until acknowledgement. Close deliberately suppresses
    // Completed callbacks, so its producer/retirement join is the shutdown acknowledgement instead.
    _colorPreviewTicket.reset();
    _colorHistogramTicket.reset();
    // Close suppresses callbacks; the joined worker retirement is this exact cursor request acknowledgement.
    if (const auto request = _selectionCursorRequests.Active())
        (void)_selectionCursorRequests.Acknowledge(request.value(), std::nullopt);
    _selectionCursorTicket.reset();
    if (_documentLifecycleStamp)
        (void)_historyWork.Finish(_documentLifecycleStamp.value());
    _documentLifecycleStamp.reset();
    _documentLifecycleTicket.reset();
    // Undo/Redo completion is suppressed by Close too. Its joined retirement acknowledges the original
    // restore record; retain both fields until that join, then finish only its exact history stamp.
    if (_historyRestoreStamp)
        (void)_historyWork.Finish(_historyRestoreStamp.value());
    _historyRestoreTicket.reset();
    _historyRestoreStamp.reset();
    // Close suppresses Inverse completions. Its joined retirement acknowledges the original selection
    // record; finish its exact stamp and clear the ticket only after all producers and payloads join.
    if (_inverseSelectionStamp)
        (void)_historyWork.Finish(_inverseSelectionStamp.value());
    _inverseSelectionStamp.reset();
    _inverseSelectionTicket.reset();
    if (_lassoOpeningStamp)
        (void)_historyWork.Finish(_lassoOpeningStamp.value());
    if (_lassoFinishStamp)
        (void)_historyWork.Finish(_lassoFinishStamp.value());
    _lassoOpeningStamp.reset();
    _lassoFinishStamp.reset();
    _lassoOpeningTicket.reset();
    _lassoFinishTicket.reset();
    if (_lassoInput.Busy())
        (void)_lassoInput.Drop(_lassoInput.Opening());
    _lassoAcquiredOpening = 0;
    _lassoSessionOpening  = 0;
    _lassoFinishQueued    = false;
    if (_selectionOffsetStamp)
        (void)_historyWork.Finish(*_selectionOffsetStamp);
    _selectionOffsetStamp.reset();
    _selectionOffsetTicket.reset();
    // Close suppresses useful completion callbacks. Its joined retirement acknowledges the original
    // selection-press parent; only now finish its exact barrier and discard a never-started prefix.
    assert(! _selectionPressState || ! _selectionPressState->controller);
    if (_selectionPressStamp)
        (void)_historyWork.Finish(*_selectionPressStamp);
    _selectionPressStamp.reset();
    // Joined Close suppresses useful Polygonal notifications too; only its acknowledgement releases this stamp.
    assert(! _polygonalPressState || ! _polygonalPressState->controller);
    if (_polygonalPressStamp)
        (void)_historyWork.Finish(*_polygonalPressStamp);
    _polygonalPressStamp.reset();
    _polygonalPressState.reset(); // Joined producer/retirement acknowledgement precedes borrowed-family destruction.
    if (_polygonalPressInput.Busy())
    {
        while (_polygonalPressInput.Take(_polygonalPressFamily))
        {
        }
        if (! _polygonalPressInput.Closed())
            (void)_polygonalPressInput.CloseInput(_polygonalPressFamily);
        if (! _polygonalPressInput.Finish(_polygonalPressFamily))
            std::terminate();
    }
    assert(! _polygonalDrawing || ! _polygonalDrawing->controller);
    if (_polygonalStamp)
        (void)_historyWork.Finish(_polygonalStamp.value());
    _polygonalStamp.reset();
    if (_selectionPressInput.Busy())
        (void)_selectionPressInput.Drop(_selectionPressInput.Opening());
    // Utility completions are suppressed by Close too. Its join is the acknowledgement for retained
    // readback/export/merge/clone tickets; retire their exact history stamp only after producers/maps join.
    if (_utilityStamp)
        (void)_historyWork.Finish(_utilityStamp.value());
    _utilityStamp.reset();
    _utilityTicket.reset();
    // Close suppresses Completed callbacks. Its completed worker/retirement join acknowledges the sampler's
    // original record; clearing these earlier would let its borrowed source or opening retire before that join.
    assert(_samplerHostJob == nullptr);
    if (_samplerHostStamp)
        (void)_historyWork.Finish(_samplerHostStamp.value());
    _samplerHostStamp.reset();
    _samplerHostTicket.reset();
    SweepSamplerOpenings();
    if (_samplerState)
        _samplerState->palettePrefix.reset();
    _shapeStamp.reset();
    _shapeCommitPreview.reset();
    _clipboardPrefillTicket.reset();
    _retryWait.CloseAfterWorkers();
    _gpuWork.CloseAfterWorkers();
    _gpuWorkInitialized = false;
    _jobActivity.Clear();
    _jobIndicatorTimer.reset();
    SaveSettings();
    StopSettingsWatch();
    if (_historyResidencyStamp)
        (void)_historyWork.Finish(_historyResidencyStamp.value());
    _historyResidencyTicket.reset();
    _historyResidencyStamp.reset();
    _displayPowerNotification.reset();
    if (_window)
    {
        (void)KillTimer(_window.get(), kScreenshotTimerId);
        (void)KillTimer(_window.get(), kJobIndicatorTimerId);
        if (_endSessionPending)
        {
            (void)ShutdownBlockReasonDestroy(_window.get());
        }
    }
    _endSessionPending        = false;
    _endSessionPromptDeferred = false;
    _closeDeferred            = false;
    _closeConfirmed           = false;
    _renderer.SetChrome(nullptr);
    DropBrushEngine();
    _composition.ReleaseDeviceResources();
    if (_chrome)
    {
        _chrome->Detach();
    }
    _chrome.reset();
    _renderer.Shutdown();
    _rendererReady = false;
    _window.reset();
    if (_classRegistered)
    {
        UnregisterClassW(kWindowClassName, _instance);
        _classRegistered = false;
    }
    _shutdownComplete = true;
    ClosePipelineTrace();
}

bool Application::WaitUntilMessage(DWORD timeout) noexcept
{
    // Jobs and observations also wake the owner while its window is hidden.
    HANDLE handles[2]{};
    DWORD count            = 0;
    const DWORD noIndex    = MAXDWORD;
    DWORD jobIndex         = noIndex;
    DWORD observationIndex = noIndex;
    if (const HANDLE wake = _jobs.WakeHandle(); wake != nullptr)
    {
        jobIndex         = count;
        handles[count++] = wake;
    }
#if defined(ENABLE_TESTS)
    if (const HANDLE observation = UiCancellationWakeHandle(); observation != nullptr)
    {
        observationIndex = count;
        handles[count++] = observation;
    }
#endif
    const DWORD waitResult = MsgWaitForMultipleObjectsEx(count, count ? handles : nullptr, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    if (waitResult == WAIT_OBJECT_0 + count || waitResult == WAIT_TIMEOUT)
    {
        return true;
    }
    if (observationIndex != noIndex && waitResult == WAIT_OBJECT_0 + observationIndex)
        return true; // Read fixed samples only in the outer owner loop.
    if (jobIndex != noIndex && waitResult == WAIT_OBJECT_0 + jobIndex)
    {
        return true; // drain only after returning to the outer loop
    }
    const DWORD error = waitResult == WAIT_FAILED ? GetLastError() : ERROR_INVALID_DATA;
    OnFrameLoopFailure(error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_FAIL);
    return false;
}

bool Application::WaitForFrameLatency() noexcept
{
    const HANDLE waitable = _renderer.FrameLatencyWaitableObject();
    if (! waitable)
    {
        return true;
    }
    HANDLE handles[3]{};
    DWORD count            = 0;
    DWORD observationIndex = MAXDWORD;
    DWORD jobIndex         = MAXDWORD;
    if (const HANDLE wake = _jobs.WakeHandle(); wake != nullptr)
    {
        jobIndex         = count;
        handles[count++] = wake;
    }
    const DWORD frameIndex = count;
    handles[count++]       = waitable;
#if defined(ENABLE_TESTS)
    if (const HANDLE observation = UiCancellationWakeHandle(); observation != nullptr)
    {
        observationIndex = count;
        handles[count++] = observation;
    }
#endif
    const DWORD waitResult = MsgWaitForMultipleObjectsEx(count, handles, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    if (waitResult == WAIT_OBJECT_0 + frameIndex)
    {
        return true;
    }
    if (observationIndex != MAXDWORD && waitResult == WAIT_OBJECT_0 + observationIndex)
        return false;
    if (jobIndex != MAXDWORD && waitResult == WAIT_OBJECT_0 + jobIndex)
    {
        return false;
    }
    if (waitResult == WAIT_OBJECT_0 + count)
    {
        return false;
    }
    const DWORD error = waitResult == WAIT_FAILED ? GetLastError() : ERROR_INVALID_DATA;
    OnFrameLoopFailure(error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_FAIL);
    return false;
}

void Application::CheckDeviceAdapter() noexcept
{
    if (! _rendererReady || ! _window)
    {
        return;
    }
    const HRESULT result = _renderer.EnsureDeviceForWindowMonitor();
    if (result == S_OK)
    {
        BindCompositionDevice();
        InvalidateFrame();
        return;
    }
    if (FAILED(result))
    {
        // Never a close without the save prompt (RF-401).
        OutputDebugStringW(L"Direct3D device could not follow the window to its new adapter.\n");
        OnFrameLoopFailure(result);
    }
}

void Application::ZoomBy(double factor) noexcept
{
    _viewport.SetZoom(_viewport.zoom * factor, _viewport.Center(), DocumentSize());
    SyncView();
}

void Application::OnPointer(UINT message, WPARAM wParam, LPARAM lParam) noexcept
{
#if defined(ENABLE_TESTS)
    if (_uiBenchmark && _uiBenchmark->cancellation && message != WM_MOUSEMOVE && message != WM_MOUSELEAVE)
    {
        _uiBenchmark->cancellation->ambientInput = true;
        FailUiBenchmark("cancel-ambient-pointer-input");
        return;
    }
#endif

    if (! _chrome)
    {
        return;
    }

    DxUi::PointerEvent event{};
    event.modifiers = GET_KEYSTATE_WPARAM(wParam) | KeyModifiers();
    POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
#if defined(ENABLE_TESTS)
    if (_traceWandForTest)
    {
        const CanvasHole hole = _chrome->HolePixels();
        const Vec2 view{static_cast<float>(point.x) - hole.left, static_cast<float>(point.y) - hole.top};
        const Vec2 pixel  = _viewport.DocumentFromView(view, DocumentSize());
        const bool inside = view.x >= 0 && view.y >= 0 && view.x < hole.width && view.y < hole.height;
        std::printf("WAND POINTER message=%u client=%ld,%ld document=%.3f,%.3f modifiers=%u inside=%d\n",
                    message,
                    point.x,
                    point.y,
                    pixel.x,
                    pixel.y,
                    event.modifiers,
                    inside);
    }
#endif
    if (message == WM_MOUSEWHEEL)
    {
        POINT screen{point};
        if (! ScreenToClient(_window.get(), &screen))
        {
            return;
        }
        point            = screen;
        event.wheelDelta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam));
        event.action     = DxUi::PointerAction::Wheel;
    }
    else if (message == WM_MOUSELEAVE)
    {
        event.action = DxUi::PointerAction::Leave;
        if (_asyncSelectionCursorEnabled)
            InvalidateSelectionCursorOwner();
        _mouseTracked = false;
        if (GetCapture() == _window.get())
        {
            // A drag holds the pointer: leaving the window does not end it; losing the capture does.
            return;
        }
    }
    else if (message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN)
    {
        event.action = DxUi::PointerAction::Down;
        (void)SetCapture(_window.get());
    }
    else if (message == WM_LBUTTONUP || message == WM_RBUTTONUP)
    {
        event.action = DxUi::PointerAction::Up;
        if (GetCapture() == _window.get() && ! (message == WM_RBUTTONUP && (_canvasBrushInput.Sampling() || _canvasPanLast || _selectionPressInput.Sampling() ||
                                                                            (_polygonalPressInput.Busy() && _polygonalPressLeftDown))))
        {
            // A refused right gesture cannot release an admitted left path's capture. Its own left release
            // below ends that path; this release is not a capture loss.
            _releasingCapture = true;
            ReleaseCapture();
            _releasingCapture = false;
        }
    }
    else
    {
        event.action = DxUi::PointerAction::Move;
        if (! _mouseTracked)
        {
            TRACKMOUSEEVENT track{};
            track.cbSize    = sizeof(track);
            track.dwFlags   = TME_LEAVE;
            track.hwndTrack = _window.get();
            _mouseTracked   = TrackMouseEvent(&track) != FALSE;
        }
    }
    event.xPixels = static_cast<float>(point.x);
    event.yPixels = static_cast<float>(point.y);
    if (_canvasBrushInput.Busy() && _canvasBrushReceipt.Read().outcome != HostOutcome::Pending)
        RetireCanvasBrush(_canvasBrushReceipt.Read().outcome, _canvasBrushInput.Opening());
    if (RoutePolygonalPressOwner(event, message, point))
        return;
    if (RouteSelectionPressOwner(event, message))
        return;
    if (RouteDeferredCanvasPan(event, message))
        return;
    if (_canvasBrushInput.Busy() && event.action != DxUi::PointerAction::Wheel)
    {
        const CanvasHole capturedHole = _chrome->HolePixels();
        const Vec2 capturedView{event.xPixels - capturedHole.left, event.yPixels - capturedHole.top};
        if (event.action == DxUi::PointerAction::Down)
        {
            // A repeated left press is a refused new gesture. Seal the accepted prefix before its later
            // indistinguishable moves can append to this opening. Right-button input leaves the left path live.
            if (message == WM_LBUTTONDOWN)
                LoseCanvasBrush();
            _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_STATUS_BUSY);
        }
        else if (event.action == DxUi::PointerAction::Move || message == WM_LBUTTONUP)
            RecordCanvasBrush(event, capturedView);
        else if (event.action == DxUi::PointerAction::Leave && ! (_canvasLifetime && _canvasLifetime->presenting))
            LoseCanvasBrush(true);
        return; // A canvas press owns its captured samples over chrome until its terminal is acknowledged.
    }
    if (event.action == DxUi::PointerAction::Down && ! PointerBusy())
    {
        // RF-907 (legacy NativeLayerList's thumbnails): a press on a layer row's Mask badge targets that mask, Shift
        // turning it off or on, and takes the press; a press elsewhere on the row whose mask is the target targets
        // the layer's pixels and goes on to the tree, which selects the row as usual.
        if (const std::optional<ChromeHost::LayerTargetPress> target = _chrome->LayerTargetAt(event.xPixels, event.yPixels); target.has_value())
        {
            TargetLayer(target->id, target->mask, target->mask && (event.modifiers & MK_SHIFT) != 0);
            if (target->mask)
            {
                InvalidateFrame();
                return;
            }
        }
    }
    // An interaction the canvas took keeps the pointer's moves and release until it ends, over the chrome too (the
    // view that took the press keeps the drag, as the legacy canvas did); anything else lands on the chrome first.
    const bool canvasDrag = PointerBusy() && (event.action == DxUi::PointerAction::Move || event.action == DxUi::PointerAction::Up);
    if (! canvasDrag && _chrome->DispatchPointer(event))
    {
        InvalidateFrame();
        // DxUi takes every leave for its hover; the canvas still hears it (the tip circle and a drag end there).
        if (event.action != DxUi::PointerAction::Leave)
        {
            if (_brushHover.has_value() && _session.PendingBrush() == nullptr)
            {
                // The pointer is over the chrome: the tip circle leaves the canvas.
                _brushHover.reset();
                SyncBrushCursor();
            }
            return;
        }
    }

    const CanvasHole hole = _chrome->HolePixels();
    const bool inHole =
        event.xPixels >= hole.left && event.yPixels >= hole.top && event.xPixels < hole.left + hole.width && event.yPixels < hole.top + hole.height;
    const Vec2 view{event.xPixels - hole.left, event.yPixels - hole.top};
    switch (event.action)
    {
        case DxUi::PointerAction::Wheel:
            if (inHole)
            {
                // 1.1 per notch, a fraction of it per partial delta: a precision touchpad's many small deltas (or a
                // pinch) zoom as far as the notches they add up to, and a zero delta does nothing (RF-404).
                const double factor = CanvasViewport::WheelZoomFactor(static_cast<double>(event.wheelDelta));
                if (factor != 1.0)
                {
                    _viewport.SetZoom(_viewport.zoom * factor, view, DocumentSize());
                    SyncView();
                }
            }
            return;
        case DxUi::PointerAction::Down:
            if (inHole)
            {
                if (message == WM_LBUTTONDOWN && ! _spacePan && QueueCanvasBrush(event, view))
                    return;
                // Read-only pan/sampling input remains available while a typed edit is settling.
                // A mutation press must obtain the acknowledged prerequisite or explicitly refuse admission.
                const bool viewPress = _spacePan || _tool == EditorTool::Hand || SamplesColor();
                if (! viewPress && ! CloseOpacityEdit())
                {
                    if (! _hostExecuting)
                        ReportHostAdmission(ContinuationReceipt::Failure(HRESULT_FROM_WIN32(ERROR_BUSY)));
                    return;
                }
                if (! PointerBusy())
                {
                    PressCanvas(event, message, view, point);
                }
            }
            return;
        case DxUi::PointerAction::Leave:
            // No capture holds the pointer: a drag ends where it is, as its release would; the tip circle goes.
            EndPointerDrag(PointerEnd::Left);
            if (_brushHover.has_value())
            {
                _brushHover.reset();
                SyncBrushCursor();
            }
            return;
        case ::DxUi::PointerAction::Cancel:
        case ::DxUi::PointerAction::Move:
        case ::DxUi::PointerAction::Up:
        case ::DxUi::PointerAction::MiddleDown: // The host sends no middle button to DxUi.
        case ::DxUi::PointerAction::MiddleUp:
        default:
            if (! DragPointer(event, view) && event.action == DxUi::PointerAction::Move)
            {
                HoverCanvas(event, view, inHole);
            }
            return;
    }
}

bool Application::PointerBusy() const noexcept
{
    return (_polygonalPressInput.Busy() && _polygonalPressLeftDown) || ! std::holds_alternative<std::monostate>(_drag) || _session.PendingBrush() != nullptr ||
           _session.HasPendingWarp() || _session.PendingShape().has_value();
}

void Application::PressCanvas(const DxUi::PointerEvent& event, UINT message, Vec2 view, POINT client) noexcept
{
    if (_spacePan || _tool == EditorTool::Hand)
    {
        _drag = PanDrag{view};
        InvalidateFrame();
        return;
    }
    // An open panel's armed eyedropper or targeted adjustment takes the press first.
    if (AdjustPointer(event, view, true))
    {
        return;
    }
    const bool left  = message == WM_LBUTTONDOWN;
    const Vec2 pixel = _viewport.DocumentFromView(view, DocumentSize());
    if (left && SamplesColor())
    {
        // Only a scalar descriptor is captured here. One admitted original root serves this accepted prefix.
        const auto opening = CanQueueSampler() ? BeginSamplerOpening(pixel) : std::nullopt;
        if (! opening)
        {
            _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_STATUS_BUSY);
            return;
        }
        const auto* source = FindSamplerOpening(opening.value());
        _drag              = ColorSampling{source->originalArgb, std::nullopt, pixel, opening};
        _layoutDirty       = true;
        InvalidateFrame();
        return;
    }
    // A multi-click continuation belongs to its original input even while an ordered Save is busy.
    // mayReplay yields its fixed records before older mutating descriptors; this accepts no foreign edit.
    if (left && PolygonalInputOwner(_lassoInput.Opening()))
    {
        SelectionPress(view, event.modifiers, client);
        return;
    }
    if (left && QueuePolygonalPressOwner(event, message, view, client))
        return;
    if (left && EditorToolIsSelection(_tool) && QueueSelectionPressOwner(pixel, event.modifiers))
        return;
    if ((_historyWork.Busy() || _activeHostRequest || _hostRequests.Size()) && _tool != EditorTool::Zoom)
    {
        _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_STATUS_BUSY);
        return;
    }
    if (left && EditorToolIsBrush(_tool))
    {
        if (_tool == EditorTool::Clone && KeyboardState::Held(VK_MENU))
        {
            // Alt-click with Clone Stamp sets where it copies from.
            _session.SetCloneSource(pixel);
            SyncChrome();
        }
        else if (WarpsWithSmear())
        {
            BeginWarpStroke(view);
        }
        else if (_session.CanPaint() && ! (_tool == EditorTool::Heal && _session.IsMaskSelected()))
        {
            // Accepted paint/erase/healing/blur presses already entered QueueCanvasBrush. A refused or
            // unsupported opening cannot fall through to owner coverage/sample construction.
            _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_STATUS_BUSY);
        }
        return;
    }
    if (left && _tool == EditorTool::Gradient)
    {
        BeginGradientDrag(view);
        return;
    }
    if (left && _tool == EditorTool::Crop)
    {
        BeginCropDrag(view);
        return;
    }
    if (left && _tool == EditorTool::Shape)
    {
        _session.BeginShape(pixel);
        SyncToolOverlays();
        return;
    }
    if (EditorToolIsSelection(_tool))
    {
        SelectionPress(view, event.modifiers, client);
        return;
    }
    if (_tool == EditorTool::Move)
    {
        BeginTransformDrag(view, event.modifiers);
    }
    else if (_tool == EditorTool::Zoom)
    {
        _drag = ZoomDrag{view, _viewport.zoom, false};
    }
    InvalidateFrame();
}

bool Application::DragPointer(const DxUi::PointerEvent& event, Vec2 view) noexcept
{
    const bool release = event.action == DxUi::PointerAction::Up;
    if (! release && event.action != DxUi::PointerAction::Move)
    {
        return false;
    }
    // The session's own drags: a warp, a stroke, a shape draft.
    if (_session.HasPendingWarp())
    {
        ContinueWarpStroke(view);
        if (release)
        {
            FinishWarpStroke();
        }
        return true;
    }
    if (_session.PendingBrush() != nullptr)
    {
        ContinueBrushStroke(view);
        if (release)
        {
            FinishBrushStroke();
        }
        return true;
    }
    if (_session.PendingShape().has_value())
    {
        // Shift squares; Alt, which has no other job here, draws from the center as in Photoshop.
        _session.DragShape(_viewport.DocumentFromView(view, DocumentSize()), (event.modifiers & MK_SHIFT) != 0, KeyboardState::Held(VK_MENU));
        if (release)
        {
            FinishShapeDraft();
        }
        else
        {
            SyncToolOverlays();
        }
        return true;
    }
    if (PanDrag* pan = std::get_if<PanDrag>(&_drag))
    {
        const Vec2 delta{view.x - pan->last.x, view.y - pan->last.y};
        pan->last = view;
        if (release)
        {
            _drag = PointerDrag{};
            return true;
        }
        _viewport.Translate(delta);
        SyncView();
        return true;
    }
    if (ZoomDrag* zoom = std::get_if<ZoomDrag>(&_drag))
    {
        // Right zooms in, left out: doubling for every 100 DIPs from the press, around the press (legacy EditorCanvas),
        // however many moves the pointer reports on the way (RF-404). A click zooms in twice around the press, or out
        // with Alt.
        const ZoomDrag drag = *zoom;
        if (release)
        {
            _drag = PointerDrag{};
            if (! drag.moved)
            {
                _viewport.SetZoom(_viewport.zoom * (KeyboardState::Held(VK_MENU) ? 0.5 : 2.0), drag.anchor, DocumentSize());
                SyncView();
            }
            return true;
        }
        const double dragDip = (view.x - drag.anchor.x) / _viewport.DipToView(1.0);
        zoom->moved          = drag.moved || std::fabs(dragDip) >= 3.0;
        if (zoom->moved)
        {
            _viewport.SetZoom(drag.zoom * CanvasViewport::DragZoomFactor(dragDip), drag.anchor, DocumentSize());
            SyncView();
        }
        return true;
    }
    if (std::holds_alternative<MoveToolDrag>(_drag))
    {
        if (release)
        {
            EndTransformDrag();
        }
        else
        {
            ContinueTransformDrag(view, event.modifiers);
        }
        return true;
    }
    if (std::holds_alternative<CropDrag>(_drag))
    {
        ContinueCropDrag(view);
        if (release)
        {
            EndCropDrag();
        }
        return true;
    }
    if (std::holds_alternative<GradientDrag>(_drag))
    {
        if (release)
        {
            EndGradientDrag();
        }
        else
        {
            DragGradient(view, event.modifiers);
        }
        return true;
    }
    if (std::holds_alternative<OutlineDrag>(_drag) || std::holds_alternative<DraftDrag>(_drag) || std::holds_alternative<PixelDrag>(_drag))
    {
        if (release)
        {
            SelectionRelease(view);
        }
        else
        {
            (void)SelectionPointerMove(view, event.modifiers);
        }
        return true;
    }
    if (std::holds_alternative<ColorSampling>(_drag))
    {
        if (release)
        {
            EndColorSampling();
        }
        else
        {
            SampleColorAt(view);
        }
        return true;
    }
    if (const HueTargetDrag* hue = std::get_if<HueTargetDrag>(&_drag))
    {
        if (hue->opening)
        {
            const auto opening = hue->opening.value();
            if (release)
            {
                _drag = PointerDrag{};
                SealHueInputOwner(opening, false);
            }
            else
                RecordHueMoveOwner(opening, view.x, (event.modifiers & MK_CONTROL) != 0);
            return true;
        }
        // A targeted Hue/Saturation drag changes the picked color's saturation, or its hue with Ctrl, measured from
        // where it started.
        if (release)
        {
            _drag = PointerDrag{};
            _session.EndHueTargeting();
        }
        else
        {
            _session.DragHueTargeting(view.x - hue->startX, (event.modifiers & MK_CONTROL) != 0);
            DocumentChanged();
        }
        return true;
    }
    return false;
}

void Application::HoverCanvas(const DxUi::PointerEvent& event, Vec2 view, bool inHole) noexcept
{
    // An open panel's armed eyedropper keeps the pointer; Space and the Hand only pan.
    if (_spacePan || _tool == EditorTool::Hand || AdjustPointer(event, view, inHole))
    {
        return;
    }
    if (EditorToolIsBrush(_tool))
    {
        // The tip circle follows the pointer over the canvas, and Clone Stamp's source crosshair with it.
        _brushHover = inHole ? std::optional<Vec2>(_viewport.DocumentFromView(view, DocumentSize())) : std::nullopt;
        SyncBrushCursor();
        if (_tool == EditorTool::Clone)
        {
            SyncToolOverlays();
        }
    }
    else if (EditorToolIsSelection(_tool))
    {
        // The header shows the mode a press would use; a polygonal outline's rubber band follows the pointer.
        (void)SelectionPointerMove(view, event.modifiers);
    }
}

void Application::EndPointerDrag(PointerEnd end) noexcept
{
    if (_polygonalPressInput.Busy())
    {
        if (std::holds_alternative<PanDrag>(_drag))
        {
            _drag = PointerDrag{};
            return; // A temporary view drag ends without generic settlement of the prepared Polygonal writer.
        }
        if (end == PointerEnd::Lost || _polygonalPressLeftDown)
            LosePolygonalPressOwner();
        return; // Outside leave is cursor metadata, not a lost multi-click family.
    }
    if (_selectionPressInput.Busy() || (_selectionPressState && _selectionPressState.value().controller))
    {
        // The original admitted parent owns loss, rollback and its writer/history acknowledgement.
        // Generic cleanup must not cancel that writer before its accepted Lost reaches the parent.
        LoseSelectionPressOwner();
        return;
    }
    const bool lost = end == PointerEnd::Lost;
    // A warp and a stroke keep what they painted either way (Decision D10); a shape draft adds its layer as a release
    // would, and drops when the pointer was lost.
    FinishWarpStroke();
    FinishBrushStroke();
    if (_session.PendingShape().has_value())
    {
        if (lost)
        {
            CancelShapeDraft();
        }
        else
        {
            FinishShapeDraft();
        }
    }
    if (_duplicateGesture && _duplicateGesture->pointerDown && lost)
    {
        DropDrag<MoveToolDrag>();
        (void)FinishDuplicateGesture(true); // The duplicate can be opening with no live TransformEdit yet.
        DocumentChanged();
    }
    else if (const MoveToolDrag* move = std::get_if<MoveToolDrag>(&_drag); move != nullptr && lost)
    {
        // The box goes back to where the drag started: a drag-only edit drops, an Alt-drag's duplicate with it.
        const TransformDrag drag                 = move->drag;
        _drag                                    = PointerDrag{};
        const std::optional<TransformEdit>& edit = _session.PendingTransformEdit();
        if (edit.has_value() && ! edit->persistent)
        {
            (void)EndCanvasEdit(CanvasEdit::Transform, EditEnd::Escape);
        }
        else if (edit.has_value() && edit->corners.has_value() && drag.originalCorners.has_value())
        {
            _session.PreviewCorners(drag.originalCorners.value());
        }
        else if (edit.has_value())
        {
            _session.PreviewTransform(drag.original);
        }
        DocumentChanged();
    }
    else if (std::holds_alternative<MoveToolDrag>(_drag))
    {
        EndTransformDrag();
    }
    else if (std::holds_alternative<OutlineDrag>(_drag) && _session.IsMovingSelection() && ! _hostExecuting)
    {
        (void)QueueSelectionMoveClose(false);
        SelectionChanged();
    }
    else if (std::holds_alternative<OutlineDrag>(_drag) || std::holds_alternative<DraftDrag>(_drag) || std::holds_alternative<PixelDrag>(_drag) ||
             _session.PendingLasso().has_value())
    {
        // Marquee and freehand outlines drop while a polygonal one stays; an outline move keeps its place; lifted
        // pixels drop.
        EndSelectionInteraction(true);
    }
    else if (std::holds_alternative<GradientDrag>(_drag))
    {
        EndGradientDrag();
    }
    else if (std::holds_alternative<CropDrag>(_drag))
    {
        EndCropDrag();
    }
    else if (std::holds_alternative<ColorSampling>(_drag))
    {
        EndColorSampling();
    }
    else if (const auto* hue = std::get_if<HueTargetDrag>(&_drag))
    {
        const auto opening = hue->opening;
        _drag              = PointerDrag{};
        if (opening)
            SealHueInputOwner(opening.value(), true);
        else
            _session.EndHueTargeting();
    }
    else
    {
        _drag = PointerDrag{}; // a pan or a zoom drag
    }
}

bool Application::SkipsTransformSettle(int command) noexcept
{
    switch (command)
    {
        // The save prompt's Cancel keeps a pending transform: these settle after the answer, or apply it as they write.
        case ChromeHost::kCommandNew:
        case ChromeHost::kCommandNewCanvas:
        case ChromeHost::kCommandOpen:
        case ChromeHost::kCommandCloseProject:
        case ChromeHost::kCommandExit:
        case ChromeHost::kCommandUndo:
        case ChromeHost::kCommandRedo:
        case ChromeHost::kCommandZoomFit:
        case ChromeHost::kCommandZoomActual:
        case ChromeHost::kCommandZoomIn:
        case ChromeHost::kCommandZoomOut:
        case ChromeHost::kCommandSampleRing:
        case ChromeHost::kCommandKeyboardShortcuts:
        case ChromeHost::kCommandAbout:
        case ChromeHost::kCommandFreeTransform:
        case ChromeHost::kCommandRenameLayer:
        case ChromeHost::kCommandSwapPalette:
        case ChromeHost::kCommandResetPalette:
        case ChromeHost::kCommandNudgeSelectionLeft:
        case ChromeHost::kCommandNudgeSelectionRight:
        case ChromeHost::kCommandNudgeSelectionUp:
        case ChromeHost::kCommandNudgeSelectionDown:
        case ChromeHost::kCommandNudgeLayerLeft:
        case ChromeHost::kCommandNudgeLayerRight:
        case ChromeHost::kCommandNudgeLayerUp:
        case ChromeHost::kCommandNudgeLayerDown:
        case ChromeHost::kCommandNudgePixelsLeft:
        case ChromeHost::kCommandNudgePixelsRight:
        case ChromeHost::kCommandNudgePixelsUp:
        case ChromeHost::kCommandNudgePixelsDown:
        case ChromeHost::kCommandBrushSmaller:
        case ChromeHost::kCommandBrushLarger:
        case ChromeHost::kCommandBrushSofter:
        case ChromeHost::kCommandBrushHarder:
        case ChromeHost::kCommandBlendPrevious:
        case ChromeHost::kCommandBlendNext:
        case ChromeHost::kCommandToggleMarqueeKind:
        case ChromeHost::kCommandToggleLassoKind:
        case ChromeHost::kCommandToggleShapeKind: return true;
        default: return false;
    }
}

void Application::OnCommand(int command) noexcept
{
    if (command == ChromeHost::kCommandRetryLayerList)
    {
        RetryPreparedLayerRows();
        return; // Derived display retry neither settles nor changes an open editing transaction.
    }
    if (! _hostExecuting && (command == ChromeHost::kCommandSwapPalette || command == ChromeHost::kCommandResetPalette) && CanChangePaletteDuringSampling())
    {
        if (_chrome && _chrome->ColorPickerOpen())
            _chrome->CloseColorPicker(false);
        if (command == ChromeHost::kCommandSwapPalette)
            _session.SwapPaletteColors();
        else
            _session.ResetPaletteColors();
        RefreshGradientJobs();
        _layoutDirty = true;
        InvalidateFrame();
        return; // Explicit input invalidates old sample publication at event time, outside document history.
    }
    if (! _hostExecuting && (command == ChromeHost::kCommandUndo || command == ChromeHost::kCommandRedo) && CancelCanvasBrush(true))
        return; // Pointer-down cancels its draft; a sealed stroke retains its ordinal and queues Undo below.
    // View/chrome commands keep pumping. Every document mutation waits behind admitted history/input, preserving
    // its event-time command instead of settling a panel inline and falling through on failure.
    const bool view       = command == ChromeHost::kCommandZoomFit || command == ChromeHost::kCommandZoomActual || command == ChromeHost::kCommandZoomIn ||
                            command == ChromeHost::kCommandZoomOut || command == ChromeHost::kCommandAbout || command == ChromeHost::kCommandSampleRing ||
                            command == ChromeHost::kCommandKeyboardShortcuts;
    const bool file       = command == ChromeHost::kCommandNew || command == ChromeHost::kCommandOpen || command == ChromeHost::kCommandImportImages ||
                            command == ChromeHost::kCommandSave || command == ChromeHost::kCommandSaveAs || command == ChromeHost::kCommandExportPng ||
                            command == ChromeHost::kCommandExportJpeg || command == ChromeHost::kCommandCloseProject || command == ChromeHost::kCommandExit;
    const bool rasterEdit = command == ChromeHost::kCommandFillForeground || command == ChromeHost::kCommandFillBackground ||
                            command == ChromeHost::kCommandClearPixels || command == ChromeHost::kCommandInvert || command == ChromeHost::kCommandDeleteKey;
    const bool clipboard  = command == ChromeHost::kCommandCut || command == ChromeHost::kCommandCopy || command == ChromeHost::kCommandCopyMerged ||
                            command == ChromeHost::kCommandPaste;
    const bool maskEdit   = command == ChromeHost::kCommandAddMask || command == ChromeHost::kCommandAddBlackMask;
    const bool layerCopy  = command == ChromeHost::kCommandLayerViaCopy;
    const bool loadedSelection = command == ChromeHost::kCommandLoadLayerSelection || command == ChromeHost::kCommandLoadMaskSelection;
    const bool settledSelection =
        (command == ChromeHost::kCommandSelectAll || command == ChromeHost::kCommandDeselect || command == ChromeHost::kCommandInverse) &&
        _session.CanApplyHistoryRestore(_session.CaptureHistoryRestoreAuthority());
    const auto selectedTool = ChromeHost::ToolForSelectCommand(command);
    const bool closesOutline =
        _session.IsMovingSelection() && (SelectionMoveEndCommand(command) || (selectedTool != EditorTool::Count && selectedTool != _tool));
    if (! _hostExecuting && (rasterEdit || clipboard || maskEdit || layerCopy || settledSelection || loadedSelection || closesOutline ||
                             command == ChromeHost::kCommandFreeTransform))
    {
        ReportHostAdmission(QueueHostInput(HostCommandInput{command}));
        return;
    }
    if (! _hostExecuting && file)
    {
        switch (command)
        {
            case ChromeHost::kCommandNew: NewDocument(); break;
            case ChromeHost::kCommandOpen: OpenDocument(); break;
            case ChromeHost::kCommandImportImages: ImportImages(); break;
            case ChromeHost::kCommandSave: (void)SaveDocument(false); break;
            case ChromeHost::kCommandSaveAs: (void)SaveDocument(true); break;
            case ChromeHost::kCommandExportPng: ExportFlattened(false); break;
            case ChromeHost::kCommandExportJpeg: ExportFlattened(true); break;
            case ChromeHost::kCommandCloseProject: CloseProject(); break;
            case ChromeHost::kCommandExit: ReportHostAdmission(QueueHostInput(HostCloseWindowInput{})); break;
        }
        return;
    }
    if (! _hostExecuting && ! _historyWork.Busy() && ! _activeHostRequest && _hostRequests.Size() == 0 && _session.HasColorEdit() &&
        (command == ChromeHost::kCommandUndo || command == ChromeHost::kCommandRedo))
    {
        return; // an open, uncommitted panel owns history until OK/Cancel
    }
    if (! _hostExecuting && command >= ChromeHost::kCommandNudgeSelectionLeft && command <= ChromeHost::kCommandNudgeSelectionDown &&
        ! _session.IsMovingSelection() && CanQueueSelectionMoveClick())
    {
        const int step = _acceleratorShift ? 10 : 1;
        const int dx   = command == ChromeHost::kCommandNudgeSelectionLeft ? -step : command == ChromeHost::kCommandNudgeSelectionRight ? step : 0;
        const int dy   = command == ChromeHost::kCommandNudgeSelectionUp ? -step : command == ChromeHost::kCommandNudgeSelectionDown ? step : 0;
        ReportHostAdmission(QueueHostInput(HostSelectionNudgeInput{dx, dy}));
        return;
    }
    if (! _hostExecuting && command >= ChromeHost::kCommandNudgePixelsLeft && command <= ChromeHost::kCommandNudgePixelsDown)
    {
        const double step = _acceleratorShift ? 10.0 : 1.0;
        const Vec2 offset{command == ChromeHost::kCommandNudgePixelsLeft    ? -step
                          : command == ChromeHost::kCommandNudgePixelsRight ? step
                                                                            : 0.0,
                          command == ChromeHost::kCommandNudgePixelsUp     ? -step
                          : command == ChromeHost::kCommandNudgePixelsDown ? step
                                                                           : 0.0};
        ReportHostAdmission(QueueHostInput(HostPixelNudgeInput{offset}));
        return;
    }
    if (! _hostExecuting && command >= ChromeHost::kCommandNudgeLayerLeft && command <= ChromeHost::kCommandNudgeLayerDown)
    {
        const double step = _acceleratorShift ? 10.0 : 1.0;
        const Vec2 offset{command == ChromeHost::kCommandNudgeLayerLeft    ? -step
                          : command == ChromeHost::kCommandNudgeLayerRight ? step
                                                                           : 0.0,
                          command == ChromeHost::kCommandNudgeLayerUp     ? -step
                          : command == ChromeHost::kCommandNudgeLayerDown ? step
                                                                          : 0.0};
        ReportHostAdmission(QueueHostInput(HostLayerNudgeInput{offset}));
        return;
    }
    if (! _hostExecuting && ! view && ! file &&
        (_polygonalPressInput.Busy() || PolygonalInputOwner(_lassoInput.Opening()) || _historyWork.Busy() || _session.HasColorEdit() ||
         _session.PendingGradient() || _session.PendingTransformEdit() || _opacityEdit || _activeHostRequest || _hostRequests.Size()))
    {
        if (_duplicateGesture && (command == ChromeHost::kCommandUndo || command == ChromeHost::kCommandRedo))
            _duplicateGesture->pointerDown = false;
        if (_session.PendingTransformEdit() && (command == ChromeHost::kCommandUndo || command == ChromeHost::kCommandRedo))
            DropDrag<MoveToolDrag>(); // The admitted history request ends pointer input before worker acknowledgement.
        ReportHostAdmission(QueueHostInput(HostCommandInput{command}));
        return;
    }
    // A typed opacity edit records its entry before any command runs, so nothing folds into it or bakes it in.
    if (! view)
    {
        if (! CloseOpacityEdit())
            return;
    }
    // Commands that change layers or files settle a pending transform first, as Enter would; view, history and About
    // do not.
    if (! SkipsTransformSettle(command))
    {
        (void)EndCanvasEdit(CanvasEdit::Transform, EditEnd::Enter);
    }
    if (const EditorTool selected = ChromeHost::ToolForSelectCommand(command); selected != EditorTool::Count)
    {
        OnTool(selected);
        return;
    }
    switch (command)
    {
        case ChromeHost::kCommandNew: NewDocument(); break;
        case ChromeHost::kCommandOpen: OpenDocument(); break;
        case ChromeHost::kCommandNewCanvas: OpenSizeCard(SizeCardKind::NewCanvas); break;
        case ChromeHost::kCommandImportImages: ImportImages(); break;
        case ChromeHost::kCommandCloseProject: CloseProject(); break;
        case ChromeHost::kCommandCanvasSize: OpenSizeCard(SizeCardKind::CanvasSize); break;
        case ChromeHost::kCommandImageSize: OpenSizeCard(SizeCardKind::ImageSize); break;
        case ChromeHost::kCommandGroupLayers:
            _session.GroupSelectedLayers();
            DocumentChanged();
            break;
        case ChromeHost::kCommandRenameLayer: RenameActiveLayer(); break;
        case ChromeHost::kCommandMoveLayerUp:
            _session.MoveActiveLayer(1);
            DocumentChanged();
            break;
        case ChromeHost::kCommandMoveLayerDown:
            _session.MoveActiveLayer(-1);
            DocumentChanged();
            break;
        case ChromeHost::kCommandClipToggle:
            if (const ImageLayer* active = _session.ActiveLayer(); active != nullptr)
            {
                _session.ToggleClippingMask(active->id);
                DocumentChanged();
            }
            break;
        case ChromeHost::kCommandMergeDown: MergeLayersCommand(); break;
        case ChromeHost::kCommandSave: (void)SaveDocument(false); break;
        case ChromeHost::kCommandSaveAs: (void)SaveDocument(true); break;
        case ChromeHost::kCommandExportPng: ExportFlattened(false); break;
        case ChromeHost::kCommandExportJpeg: ExportFlattened(true); break;
        case ChromeHost::kCommandExit:
            if (_window)
            {
                PostMessageW(_window.get(), WM_CLOSE, 0, 0);
            }
            break;
        case ChromeHost::kCommandUndo:
        case ChromeHost::kCommandRedo:
            // The first Undo or Redo goes to the edit under way, in the order Escape uses (RF-904): it drops with its drag
            // (a transform drag too, so moving on after an Alt-press duplicates nothing) and its preview, and history
            // stays put; otherwise history moves.
            if (! EndFirstCanvasEdit(EditEnd::Undo))
            {
                if (! _hostExecuting)
                {
                    ReportHostAdmission(QueueHostInput(HostCommandInput{command}));
                    return;
                }
                _hostExecutionError = StartHistoryRestore(command == ChromeHost::kCommandRedo);
                if (FAILED(_hostExecutionError))
                    _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_ERROR_HISTORY_RESTORE);
            }
            DocumentChanged();
            break;
        case ChromeHost::kCommandNewLayer:
            _session.AddBlankLayer();
            DocumentChanged();
            break;
        case ChromeHost::kCommandNewFolder:
            _session.AddGroup();
            DocumentChanged();
            break;
        case ChromeHost::kCommandDeleteLayer:
            // The item follows the layers panel target: the mask when it is targeted, else the layer.
            _session.DeleteLayerOrMask();
            DocumentChanged();
            break;
        case ChromeHost::kCommandToggleLayerVisibility:
            if (_session.ActiveLayerID().has_value())
            {
                _hostExecutionError = StartLayerMetadata(LayerMetadataKind::ToggleVisibility, _session.ActiveLayerID().value());
                if (FAILED(_hostExecutionError))
                    _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_ERROR_PIXEL_EDIT);
            }
            break;
        case ChromeHost::kCommandMoveOutOfGroup:
            _session.MoveActiveLayerOutOfGroup();
            DocumentChanged();
            break;
        case ChromeHost::kCommandZoomFit:
            _viewport.Fit(DocumentSize());
            SyncView();
            break;
        case ChromeHost::kCommandZoomActual:
            _viewport.SetZoom(1.0, _viewport.Center(), DocumentSize());
            SyncView();
            break;
        case ChromeHost::kCommandZoomIn: ZoomBy(kCommandZoomStep); break;
        case ChromeHost::kCommandZoomOut: ZoomBy(1.0 / kCommandZoomStep); break;
        case ChromeHost::kCommandSampleRing:
            _settings.sampleRing = ! _settings.sampleRing;
            if (_chrome)
            {
                _chrome->SetCommandChecked(ChromeHost::kCommandSampleRing, _settings.sampleRing);
            }
            break;
        case ChromeHost::kCommandKeyboardShortcuts:
            if (_chrome)
            {
                if (_chrome->ShortcutsOpen())
                {
                    _chrome->CloseShortcuts();
                }
                else
                {
                    _chrome->OpenShortcuts();
                }
            }
            break;
        case ChromeHost::kCommandAbout:
        {
            // REDPRISM_VERSION_BUILD is a ResourceCompile-only define (Specs/Build/Build_Toolchain.md), so the
            // compile-time REDPRISM_VERSION_STRING_W is always "0.1.0.0"; read this module's own VS_VERSIONINFO
            // resource instead, falling back to the compile-time string if that ever fails (RF-704).
            const std::wstring text = FormatStringResource(nullptr, IDS_ABOUT_TEXT, RedPrism::FormatRunningModuleVersion(L"" REDPRISM_VERSION_STRING_W));
            _prompts->ShowInfo(_window.get(), text, LoadStringResource(nullptr, IDS_APP_TITLE));
        }
        break;
        case ChromeHost::kCommandSwapPalette:
            if (_chrome != nullptr && _chrome->ColorPickerOpen())
            {
                _chrome->CloseColorPicker(false);
            }
            _session.SwapPaletteColors();
            SyncChrome();
            InvalidateFrame();
            break;
        case ChromeHost::kCommandResetPalette:
            if (_chrome != nullptr && _chrome->ColorPickerOpen())
            {
                _chrome->CloseColorPicker(false);
            }
            _session.ResetPaletteColors();
            SyncChrome();
            InvalidateFrame();
            break;
        case ChromeHost::kCommandNudgeSelectionLeft:
        case ChromeHost::kCommandNudgeSelectionRight:
        case ChromeHost::kCommandNudgeSelectionUp:
        case ChromeHost::kCommandNudgeSelectionDown:
        case ChromeHost::kCommandNudgeLayerLeft:
        case ChromeHost::kCommandNudgeLayerRight:
        case ChromeHost::kCommandNudgeLayerUp:
        case ChromeHost::kCommandNudgeLayerDown:
        case ChromeHost::kCommandNudgePixelsLeft:
        case ChromeHost::kCommandNudgePixelsRight:
        case ChromeHost::kCommandNudgePixelsUp:
        case ChromeHost::kCommandNudgePixelsDown:
        {
            const double step = _acceleratorShift ? 10.0 : 1.0;
            const double x    = (command == ChromeHost::kCommandNudgeSelectionLeft || command == ChromeHost::kCommandNudgeLayerLeft ||
                                 command == ChromeHost::kCommandNudgePixelsLeft)
                                    ? -step
                                : (command == ChromeHost::kCommandNudgeSelectionRight || command == ChromeHost::kCommandNudgeLayerRight ||
                                   command == ChromeHost::kCommandNudgePixelsRight)
                                    ? step
                                    : 0.0;
            const double y =
                (command == ChromeHost::kCommandNudgeSelectionUp || command == ChromeHost::kCommandNudgeLayerUp || command == ChromeHost::kCommandNudgePixelsUp)
                    ? -step
                : (command == ChromeHost::kCommandNudgeSelectionDown || command == ChromeHost::kCommandNudgeLayerDown ||
                   command == ChromeHost::kCommandNudgePixelsDown)
                    ? step
                    : 0.0;
            if (command >= ChromeHost::kCommandNudgePixelsLeft)
            {
                ExecutePixelNudge(Vec2{x, y});
            }
            else if (command >= ChromeHost::kCommandNudgeLayerLeft)
            {
                ExecuteLayerNudge(Vec2{x, y});
            }
            else
            {
                _session.NudgeSelection(x, y);
                SelectionChanged();
            }
            break;
        }
        case ChromeHost::kCommandBrushSmaller:
        case ChromeHost::kCommandBrushLarger:
            _session.ChangeBrushSize(command == ChromeHost::kCommandBrushLarger);
            SyncChrome();
            break;
        case ChromeHost::kCommandBrushSofter:
        case ChromeHost::kCommandBrushHarder:
            _session.ChangeBrushHardness(command == ChromeHost::kCommandBrushHarder);
            SyncChrome();
            break;
        case ChromeHost::kCommandBlendPrevious:
        case ChromeHost::kCommandBlendNext:
            if (const auto* layer = _session.ActiveLayer(); layer && ! layer->isGroup && ! _session.HasColorEdit())
            {
                const int direction = command == ChromeHost::kCommandBlendNext ? 1 : -1;
                const int count     = LayerBlendModeCount();
                const auto mode     = static_cast<LayerBlendMode>((static_cast<int>(layer->blendMode) + direction + count) % count);
                _hostExecutionError = StartLayerMetadata(LayerMetadataKind::SetBlendMode, layer->id, {}, 1.0, mode);
                if (FAILED(_hostExecutionError))
                    _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_ERROR_PIXEL_EDIT);
            }
            break;
        case ChromeHost::kCommandDeleteKey:
            if (_session.Selection())
            {
                ExecuteRasterEditCommand(RasterEditKind::Clear);
                break;
            }
            _session.DeleteKeyPressed();
            static_cast<void>(_session.TakeLastBrushCommit());
            DocumentChanged();
            break;
        case ChromeHost::kCommandToggleMarqueeKind:
            if (_lassoInput.Busy())
                CancelLassoInputOwner(_lassoInput.Opening(), HostOutcome::Cancelled);
            _session.ToggleMarqueeKind();
            SyncChrome();
            break;
        case ChromeHost::kCommandToggleLassoKind:
            if (_lassoInput.Busy())
                CancelLassoInputOwner(_lassoInput.Opening(), HostOutcome::Cancelled);
            _session.ToggleLassoKind();
            SyncChrome();
            break;
        case ChromeHost::kCommandToggleShapeKind:
            // The session drops a draft with the switch.
            _session.ToggleShapeKind();
            SyncChrome();
            break;
        case ChromeHost::kCommandFreeTransform:
            if (_tool != EditorTool::Move)
            {
                OnTool(EditorTool::Move);
            }
            // With a selection the selected pixels float and transform; otherwise the layer.
            if (_session.CanTransformSelection())
            {
                _hostExecutionError = StartTransformWork(TransformWorkKind::OpenFloating);
                if (FAILED(_hostExecutionError))
                {
                    ++_errorsShown;
                    _lastErrorId = _hostExecutionError == HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE) ? IDS_ERROR_TOO_LARGE : IDS_ERROR_PIXEL_EDIT;
                    _prompts->PostNotice(_window.get(), kNoticeMessage, _lastErrorId);
                }
            }
            else
            {
                (void)_session.BeginDeferredTransform(true);
                DocumentChanged();
            }
            break;
        case ChromeHost::kCommandFlipLayerHorizontal:
        case ChromeHost::kCommandFlipLayerVertical:
            if (! _hostExecuting)
            {
                ReportHostAdmission(QueueHostInput(HostCommandInput{command}));
                break;
            }
            if (_session.ActiveLayerID() && _session.history.CaptureState().Depth() == 0 &&
                _session.CanApplyHistoryRestore(_session.CaptureHistoryRestoreAuthority()) && ! _session.TransformsAsGroup())
            {
                // Complete admission precedes immutable capture. Record cloning, mask placement and history
                // preparation run on the existing metadata worker; failure never falls back to owner work.
                const auto kind     = command == ChromeHost::kCommandFlipLayerHorizontal ? LayerMetadataKind::FlipHorizontal : LayerMetadataKind::FlipVertical;
                _hostExecutionError = StartLayerMetadata(kind, _session.ActiveLayerID().value());
                if (FAILED(_hostExecutionError))
                    _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_ERROR_PIXEL_EDIT);
            }
            else
            {
                _session.FlipLayers(command == ChromeHost::kCommandFlipLayerHorizontal);
                DocumentChanged();
            }
            break;
        case ChromeHost::kCommandFlipCanvasHorizontal:
            _session.FlipCanvas(true);
            DocumentChanged();
            break;
        case ChromeHost::kCommandFlipCanvasVertical:
            _session.FlipCanvas(false);
            DocumentChanged();
            break;
        case ChromeHost::kCommandCut:
            EndSelectionInteraction(false);
            _hostExecutionError = StartClipboardCopy(true);
            break;
        case ChromeHost::kCommandCopy:
            // The copy takes the pixels the canvas shows: a pending gradient applies first as its own entry (Decision D3,
            // as CopySelection would), and its preview ends with it.
            _hostExecutionError = StartClipboardCopy(false);
            break;
        case ChromeHost::kCommandCopyMerged: _hostExecutionError = StartClipboardMerged(); break;
        case ChromeHost::kCommandPaste:
            EndSelectionInteraction(false);
            _hostExecutionError = StartClipboardPaste();
            break;
        case ChromeHost::kCommandFillForeground:
        case ChromeHost::kCommandFillBackground:
            ExecuteRasterEditCommand(RasterEditKind::Fill, command == ChromeHost::kCommandFillForeground ? FillSource::Foreground : FillSource::Background);
            break;
        case ChromeHost::kCommandClearPixels: ExecuteRasterEditCommand(RasterEditKind::Clear); break;
        case ChromeHost::kCommandInvert: ExecuteRasterEditCommand(RasterEditKind::Invert); break;
        case ChromeHost::kCommandLayerViaCopy:
        {
            EndSelectionInteraction(false);
            const auto result = StartLayerCopy();
            if (FAILED(result))
            {
                _hostExecutionError = result;
                if (result == HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE))
                    ReportBudgetRefusal();
                else
                {
                    ++_errorsShown;
                    _lastErrorId = IDS_ERROR_PIXEL_EDIT;
                    _prompts->PostNotice(_window.get(), kNoticeMessage, _lastErrorId);
                }
            }
            break;
        }
        case ChromeHost::kCommandCurves:
        case ChromeHost::kCommandLevels:
        case ChromeHost::kCommandHueSaturation:
        case ChromeHost::kCommandExposure:
        case ChromeHost::kCommandGradientMap:
        case ChromeHost::kCommandGrain:
        case ChromeHost::kCommandGaussianBlur:
        case ChromeHost::kCommandMotionBlur:
        case ChromeHost::kCommandAddNoise:
        case ChromeHost::kCommandLensCorrection:
        case ChromeHost::kCommandContentAwareFill:
            EndSelectionInteraction(false);
            static_cast<void>(BeginColorEdit(command));
            break;
        case ChromeHost::kCommandNewLevelsAdjustment:
        case ChromeHost::kCommandNewCurvesAdjustment:
        case ChromeHost::kCommandNewHueSaturationAdjustment:
        case ChromeHost::kCommandNewExposureAdjustment:
        case ChromeHost::kCommandNewGradientMapAdjustment:
        case ChromeHost::kCommandNewGrainAdjustment:
            EndSelectionInteraction(false);
            AddAdjustmentLayer(command);
            break;
        case ChromeHost::kCommandEditAdjustment: EditActiveAdjustment(); break;
        case ChromeHost::kCommandAddMask:
        case ChromeHost::kCommandAddBlackMask:
        {
            EndSelectionInteraction(false);
            const auto result = StartMask(command == ChromeHost::kCommandAddMask);
            if (FAILED(result))
            {
                _hostExecutionError = result;
                if (result == HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE))
                    ReportBudgetRefusal();
                else
                {
                    ++_errorsShown;
                    _lastErrorId = IDS_ERROR_PIXEL_EDIT;
                    _prompts->PostNotice(_window.get(), kNoticeMessage, _lastErrorId);
                }
            }
            break;
        }
        case ChromeHost::kCommandTargetLayerMask:
            // The active layer's mask, or its pixels when the mask is the target (RF-907).
            if (const ImageLayer* active = _session.ActiveLayer(); active != nullptr && active->mask.has_value())
            {
                TargetLayer(active->id, ! _session.IsMaskSelected(), false);
            }
            break;
        case ChromeHost::kCommandToggleMaskLink:
        case ChromeHost::kCommandToggleLayerMask:
            // Not under a stroke or warp in progress (legacy canEditLayers), whose layer and mask they change.
            if (const ImageLayer* active = _session.ActiveLayer();
                active != nullptr && active->mask.has_value() && _session.PendingBrush() == nullptr && ! _session.HasPendingWarp())
            {
                // The link and the switch change what the layer shows: a pending gradient applies first (Decision D3).
                const Guid id = active->id;
                CommitGradient();
                if (command == ChromeHost::kCommandToggleMaskLink)
                {
                    _session.ToggleMaskLink(id);
                }
                else
                {
                    _session.ToggleLayerMask(id);
                }
                DocumentChanged();
            }
            break;
        case ChromeHost::kCommandSelectAll:
        case ChromeHost::kCommandDeselect:
            if (_hostExecuting && _session.CanApplyHistoryRestore(_session.CaptureHistoryRestoreAuthority()))
            {
                _hostExecutionError =
                    StartSelectionCommand(command == ChromeHost::kCommandSelectAll ? SelectionCommandKind::SelectAll : SelectionCommandKind::Deselect);
                if (FAILED(_hostExecutionError))
                    _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_ERROR_SELECTION_EDIT);
            }
            else
            {
                // Live selection/stroke closure keeps its qualified legacy route until ordered replay lands.
                EndSelectionInteraction(false);
                if (command == ChromeHost::kCommandSelectAll)
                    _session.SelectAll();
                else
                    _session.Deselect();
                SelectionChanged();
            }
            break;
        case ChromeHost::kCommandInverse:
            if (_hostExecuting && _session.CanApplyHistoryRestore(_session.CaptureHistoryRestoreAuthority()))
            {
                _hostExecutionError = StartInverseSelection();
                if (FAILED(_hostExecutionError))
                    _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_ERROR_SELECTION_EDIT);
            }
            else
            {
                // Live selection/stroke closure retains the reference route until ordered replay qualifies.
                EndSelectionInteraction(false);
                _session.InvertSelection();
                SelectionChanged();
            }
            break;
        case ChromeHost::kCommandLoadLayerSelection:
        case ChromeHost::kCommandLoadMaskSelection:
            if (! _hostExecuting)
            {
                _hostExecutionError = E_ABORT;
                return; // Ordinary commands must retain their original ordered request through acknowledgement.
            }
            _hostExecutionError = StartLoadedLayerSelection(command == ChromeHost::kCommandLoadMaskSelection);
            if (FAILED(_hostExecutionError))
            {
                ++_errorsShown;
                _lastErrorId = _hostExecutionError == HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE) ? IDS_ERROR_TOO_LARGE : IDS_ERROR_SELECTION_EDIT;
                _prompts->PostNotice(_window.get(), kNoticeMessage, _lastErrorId);
            }
            break;
        default: break;
    }
}

bool Application::SettleInteractions(bool applyPanels) noexcept
{
    if (! CloseOpacityEdit())
        return false;
    CloseRenameCard();
    EndCanvasEdits(applyPanels ? EditEnd::ToolSwitch : EditEnd::DocumentGoes);
    _session.ClearSnapGuides();
    // What is left in flight views or samples the canvas (a pan, a zoom drag, the eyedropper): it ends where it is.
    EndPointerDrag(PointerEnd::Left);
    return true;
}

bool Application::EditUnderWay(CanvasEdit edit) const noexcept
{
    switch (edit)
    {
        case CanvasEdit::SizeCard: return SizeCardOpen();
        case CanvasEdit::Panel: return _session.HasColorEdit();
        case CanvasEdit::PixelMove: return _session.PendingPixelMove() != nullptr || std::holds_alternative<PixelDrag>(_drag);
        case CanvasEdit::Warp: return _session.HasPendingWarp();
        case CanvasEdit::Brush: return _session.PendingBrush() != nullptr;
        case CanvasEdit::Shape: return _session.PendingShape().has_value();
        case CanvasEdit::OutlineMove: return _session.IsMovingSelection();
        case CanvasEdit::Lasso: return _session.PendingLasso().has_value() || _lassoInput.Busy();
        case CanvasEdit::Gradient: return _session.PendingGradient() != nullptr;
        case CanvasEdit::Transform: return _session.PendingTransformEdit().has_value() || std::holds_alternative<MoveToolDrag>(_drag);
        case CanvasEdit::Crop:
            // The Crop tool always shows a frame: the whole canvas when none is pending.
            return _tool == EditorTool::Crop || _session.CropFrame().has_value() || std::holds_alternative<CropDrag>(_drag);
    }
    return false;
}

bool Application::EndCanvasEdit(CanvasEdit edit, EditEnd end) noexcept
{
    if (! EditUnderWay(edit))
    {
        return false;
    }
    const bool drops = end == EditEnd::Escape || end == EditEnd::Undo;
    switch (edit)
    {
        case CanvasEdit::SizeCard:
            // A card, not a document edit: history moves under it and a write leaves it open.
            if (end == EditEnd::Undo || end == EditEnd::Write)
            {
                return false;
            }
            if (end == EditEnd::Enter)
            {
                ApplySizeCard();
            }
            else
            {
                CancelSizeCard();
            }
            return true;
        case CanvasEdit::Panel:
            if (end == EditEnd::Undo)
            {
                return true; // the panel owns the document: history waits for OK or Cancel
            }
            if (end == EditEnd::Enter || end == EditEnd::ToolSwitch || end == EditEnd::Write)
            {
                ApplyColorEdit();
            }
            if (end == EditEnd::Escape || end == EditEnd::DocumentGoes)
            {
                // Explicit discard/cancel is independent of a failed required commit.
                CancelColorEdit(end != EditEnd::DocumentGoes);
            }
            return true;
        case CanvasEdit::PixelMove:
            // Lifted pixels record nothing before their release: whatever else ends them drops them.
            if (end == EditEnd::Enter || end == EditEnd::Write)
            {
                return false;
            }
            CancelPixelDrag();
            return true;
        case CanvasEdit::Warp:
            if (end == EditEnd::Enter)
            {
                return false;
            }
            if (drops)
            {
                CancelWarpStroke();
            }
            else
            {
                FinishWarpStroke();
            }
            return true;
        case CanvasEdit::Brush:
            if (end == EditEnd::Enter)
            {
                return false;
            }
            if (drops)
            {
                CancelBrushStroke();
            }
            else
            {
                FinishBrushStroke();
            }
            return true;
        case CanvasEdit::Shape:
            if (end == EditEnd::Enter || end == EditEnd::Write)
            {
                return false;
            }
            CancelShapeDraft();
            return true;
        case CanvasEdit::OutlineMove:
            // Escape and Undo put the outline back where the drag began, ending the drag, and history stays where it was;
            // a settle ends the move where the outline is.
            if (end == EditEnd::Enter || end == EditEnd::Write)
            {
                return false;
            }
            if (drops)
            {
                DropDrag<OutlineDrag>();
                if (! _hostExecuting)
                    (void)QueueSelectionMoveClose(true);
                else
                    _session.CancelSelectionMove();
                SelectionChanged();
            }
            else
            {
                EndSelectionInteraction(false);
            }
            return true;
        case CanvasEdit::Lasso:
            if (end == EditEnd::Write)
            {
                return false;
            }
            if (end == EditEnd::Enter)
            {
                if (! QueueLassoFinishOwner(_session.selectionAntialiased))
                    _session.FinishLasso();
            }
            else
            {
                if (_lassoInput.Busy())
                    CancelLassoInputOwner(_lassoInput.Opening(), HostOutcome::Cancelled);
                else
                    _session.CancelLasso();
            }
            DropDrag<DraftDrag>();
            SelectionChanged();
            return end != EditEnd::Undo; // Undo drops the outline and history still moves, as the session's Undo does
        case CanvasEdit::Gradient:
            if (drops)
            {
                CancelGradient();
            }
            else
            {
                CommitGradient();
            }
            return true;
        case CanvasEdit::Transform:
            DropDrag<MoveToolDrag>();
            if (! _hostExecuting && FinishDuplicateGesture(drops))
                return true;
            if (! _session.PendingTransformEdit())
                return true;
            if (_hostExecuting && _session.PendingTransformEdit()->deferred)
            {
                // Selected production requests must settle through their preceding host stage. Refuse an
                // unexpected direct dispatch instead of running a reference kernel or removing its draft.
                _hostExecutionError = E_ABORT;
                return true;
            }
            if (! _hostExecuting)
            {
                const auto& pending = _session.PendingTransformEdit();
                const HostTransformFinishInput input{pending->layerID, _session.TransformDraftRevision(), drops};
                if (drops)
                    CancelHostContinuations();
                ReportHostAdmission(QueueHostInput(input));
                return true;
            }
            if (drops)
            {
                _session.CancelTransform();
            }
            else
            {
                _session.CommitTransform();
            }
            DocumentChanged();
            return true;
        case CanvasEdit::Crop:
            if (end == EditEnd::Write)
            {
                return false;
            }
            if (end == EditEnd::Undo)
            {
                // Not an edit in progress: the session's Undo drops the frame and still moves history, as legacy restore()
                // cancels the crop (with nothing to undo the frame stays).
                DropDrag<CropDrag>();
                return false;
            }
            if (end == EditEnd::Enter)
            {
                ApplyCrop();
            }
            else
            {
                CancelCropFrame();
            }
            return true;
    }
    return false;
}

bool Application::EndFirstCanvasEdit(EditEnd end) noexcept
{
    // In their declaration order (Application.h): the cards, the canvas's drags, then the pending edits.
    for (int edit = static_cast<int>(CanvasEdit::SizeCard); edit <= static_cast<int>(CanvasEdit::Crop); ++edit)
    {
        if (EndCanvasEdit(static_cast<CanvasEdit>(edit), end))
        {
            return true;
        }
    }
    return false;
}

void Application::EndCanvasEdits(EditEnd end) noexcept
{
    for (int edit = static_cast<int>(CanvasEdit::SizeCard); edit <= static_cast<int>(CanvasEdit::Crop); ++edit)
    {
        (void)EndCanvasEdit(static_cast<CanvasEdit>(edit), end);
    }
}

void Application::OnTool(EditorTool tool) noexcept
{
    if (! _hostExecuting && tool != _tool &&
        (PolygonalInputOwner(_lassoInput.Opening()) || _historyWork.Busy() || _session.IsMovingSelection() || _session.HasColorEdit() ||
         _session.PendingGradient() || _session.PendingTransformEdit() || _opacityEdit || _activeHostRequest || _hostRequests.Size()))
    {
        ReportHostAdmission(QueueHostInput(HostToolInput{tool}));
        return;
    }
    if (tool != _tool)
    {
        // Switching tools settles a pending transform, as selecting another layer does.
        if (! SettleInteractions(true))
            return;
        _session.SwitchBrushTipFamily(EditorToolTipFamily(_tool), EditorToolTipFamily(tool));
        if (tool == EditorTool::Crop)
        {
            // The Crop tool starts with the whole canvas framed (legacy selectTool).
            _session.SetCropFrame(_session.VisibleCropRect());
        }
        _session.ClearPendingOpacityDigit();
    }
    _tool = tool;
    SyncBrushCursor();
    if (_chrome)
    {
        _chrome->SetTool(tool);
    }
    SyncChrome();
    InvalidateFrame();
}

void Application::NewDocument() noexcept
{
    if (! _hostExecuting)
    {
        ReportHostAdmission(QueueHostInput(HostNewInput{}));
        return;
    }
    _hostExecutionError = StartDocumentLifecycle(std::array<int, 2>{{kDefaultClientWidth, kDefaultClientHeight}});
    if (FAILED(_hostExecutionError))
    {
        ++_errorsShown;
        _lastErrorId = IDS_ERROR_DOCUMENT_LIFECYCLE;
        _prompts->PostNotice(_window.get(), kNoticeMessage, _lastErrorId);
    }
}

void Application::OpenDocument() noexcept
{
    // A quiet run never waits on a dialog: a stray Open, Save As or Export in the self-test fails its step instead
    // of blocking the run behind a file dialog on the user's desktop (RF-1110).
    if (_quietUi || ! _window)
    {
        return;
    }
    std::optional<HostRequest> request;
    const auto result = PickOpenRequest(_window.get(), _hostInputBudget, request);
    if (FAILED(result))
    {
        if (result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
            ReportHostAdmission(ContinuationReceipt::Failure(result));
        return;
    }
    ReportHostAdmission(QueueHostRequest(std::move(request.value())));
}

void Application::ShowError(UINT stringId) noexcept
{
    ++_errorsShown;
    _lastErrorId = stringId;
    _prompts->ShowError(_window.get(), stringId);
}

void Application::ReportBudgetRefusal() noexcept
{
    // The notice card, not a message box, posted so it never lands inside a DxUi dispatch (a header's Apply, a menu
    // command, a layer row) the refused edit may have run inside, where neither a modal loop nor the card's focus
    // change may land. Quiet runs count it instead.
    ++_budgetNotices;
    _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_ERROR_TOO_LARGE);
}

void Application::SaveDocument(bool saveAs) noexcept
{
    ReportHostAdmission(QueueHostWrite(HostWriteFormat::Project, saveAs));
}

std::optional<Raster> Application::ComposeDocumentReadback(const CanvasDocument& document) noexcept
{
    BindCompositionDevice();
    Raster image;
    if (FAILED(_composition.ComposeReadback(document, image)))
    {
        return std::nullopt;
    }
    return image;
}

void Application::ExportFlattened(bool jpeg) noexcept
{
    ReportHostAdmission(QueueHostWrite(jpeg ? HostWriteFormat::Jpeg : HostWriteFormat::Png, false));
}

LRESULT CALLBACK Application::WindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept
{
    const ScopedUiTiming timing{UiTimingKind::WindowMessage, message};
    Application* application = reinterpret_cast<Application*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE)
    {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        application        = static_cast<Application*>(create->lpCreateParams);
        application->_window.reset(window);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(application));
    }

    if (application)
    {
        // Depth counts the window-procedure calls on the stack: above one, a modal loop (a dialog, a menu, a caption
        // drag) runs inside another message, so a close that arrives there waits until the outermost call returns.
        ++application->_messageDepth;
        const LRESULT result = application->HandleMessage(window, message, wParam, lParam);
        if (--application->_messageDepth == 0)
        {
            application->ReleaseDeferredClose();
        }
        return result;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

LRESULT Application::HandleMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept
{
#if defined(ENABLE_TESTS)
    if (_uiBenchmark && _uiBenchmark->displayContinuityCaptured)
    {
        const bool monitorIdentityChanged =
            message == WM_MOVE && reinterpret_cast<std::uintptr_t>(MonitorFromWindow(window, MONITOR_DEFAULTTONULL)) != _uiBenchmark->initialMonitorIdentity;
        _uiBenchmark->displayContinuity.ObserveMessage(message, monitorIdentityChanged);
    }
#endif
    switch (message)
    {
#if defined(ENABLE_TESTS)
        case kUiBenchmarkMessage: ExecuteUiBenchmarkStep(); return 0;
#endif
        case WM_SIZE: _windowMinimized = wParam == SIZE_MINIMIZED; return _windowMinimized ? OnSize(0, 0) : OnSize(LOWORD(lParam), HIWORD(lParam));
        case WM_GETMINMAXINFO: OnGetMinMaxInfo(window, reinterpret_cast<MINMAXINFO*>(lParam)); return 0;
        case WM_DPICHANGED:
        {
            const LRESULT dpiResult = OnDpiChanged(window, reinterpret_cast<const RECT*>(lParam));
            CheckDeviceAdapter();
            return dpiResult;
        }
        case WM_GETOBJECT:
            if (_chrome)
            {
                if (const LRESULT provider = _chrome->HandleGetObject(wParam, lParam); provider != 0)
                {
                    return provider;
                }
            }
            break;
        case WM_MOVE:
        case WM_SETFOCUS:
            if (_chrome)
            {
                _chrome->UpdateAccessibilityPlacement();
            }
            break;
        case WM_KILLFOCUS:
            // The keys and the pointer go elsewhere: a Space held for panning or a drag would never hear its release.
            if (HonorsPointerLoss())
            {
                EndPointerInteractions();
            }
            if (_chrome)
            {
                _chrome->LeaveMenuKeyboard(); // a tapped Alt's menu bar does not keep the keyboard either
                _chrome->UpdateAccessibilityPlacement();
            }
            break;
        case WM_CAPTURECHANGED:
            // Our own button-up release ends its drag itself; a dialog, a menu or another window taking the pointer
            // ends every drag as the legacy canvas does when it resigns first responder.
            if (! _releasingCapture && reinterpret_cast<HWND>(lParam) != window && HonorsPointerLoss())
            {
                EndPointerInteractions();
            }
            return 0;
        case WM_CANCELMODE:
            // A dialog or message box is about to show: end the drags, then let DefWindowProc release the capture.
            if (HonorsPointerLoss())
            {
                EndPointerInteractions();
            }
            break;
        case WM_ACTIVATEAPP:
            if (wParam == FALSE && HonorsPointerLoss())
            {
                EndPointerInteractions();
            }
            if (wParam == FALSE && _chrome)
            {
                _chrome->LeaveMenuKeyboard();
            }
            break;
        case WM_QUERYENDSESSION: return OnQueryEndSession(lParam) ? TRUE : FALSE;
        case WM_ENDSESSION: OnEndSession(wParam != FALSE); return 0;
        case kEndSessionMessage:
            if (static_cast<std::uint64_t>(wParam) == _endSessionGeneration)
            {
                RunEndSessionPrompt();
            }
            return 0;
        case WM_SETTINGCHANGE:
            if (_chrome)
            {
                _chrome->RefreshUserSettings();
            }
            RefreshTheme();
            break;
        case WM_THEMECHANGED:
        case WM_SYSCOLORCHANGE:
            // High contrast or the app mode changed: the palette follows (Specs/UI/UI_ApplicationChrome.md, Theme).
            RefreshTheme();
            break;
        case WM_EXITSIZEMOVE: CheckDeviceAdapter(); break;
        case WM_DISPLAYCHANGE: CheckDeviceAdapter(); break;
        case WM_SHOWWINDOW:
            _windowVisible = wParam != FALSE;
            ReleaseSurfacesWhileUnseen();
            if (_chrome)
            {
                _chrome->SetVisible(_windowVisible);
            }
            if (! _windowVisible)
            {
                _composition.ReleaseDocumentSurfaces();
            }
            if (_windowVisible)
            {
                InvalidateFrame();
            }
            return 0;
        case WM_DROPFILES:
        {
            const HDROP drop   = reinterpret_cast<HDROP>(wParam);
            const auto release = wil::scope_exit([drop] { DragFinish(drop); });
            const UINT count   = DragQueryFileW(drop, 0xFFFFFFFFu, nullptr, 0);
            if (count == 0)
                return 0;
            if (count > HostInputBudget::kMaxPaths)
            {
                ReportHostAdmission(ContinuationReceipt::Failure(HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_QUOTA)));
                return 0;
            }
            std::array<std::size_t, HostInputBudget::kMaxPaths> lengths{};
            for (UINT index = 0; index < count; ++index)
            {
                const UINT length = DragQueryFileW(drop, index, nullptr, 0);
                if (length == 0 || length > HostInputBudget::kMaxPathUnits)
                {
                    ReportHostAdmission(ContinuationReceipt::Failure(HRESULT_FROM_WIN32(ERROR_INVALID_DATA)));
                    return 0;
                }
                lengths[index] = length;
            }
            // Images added as layers center on the drop point when it lands on the canvas (legacy ContentView.onDrop),
            // anywhere else on the canvas's middle.
            std::optional<Vec2> dropPoint;
            POINT client{};
            if (DragQueryPoint(drop, &client) != FALSE && _chrome && _session.Document().has_value() &&
                _chrome->IsCanvasPoint(static_cast<float>(client.x), static_cast<float>(client.y)))
            {
                const CanvasHole hole = _chrome->HolePixels();
                dropPoint =
                    _viewport.DocumentFromView(Vec2{static_cast<double>(client.x) - hole.left, static_cast<double>(client.y) - hole.top}, DocumentSize());
            }
            try
            {
                HostPathReadFailure failure;
                auto request = HostRequest::TryReadPaths(std::span<const std::size_t>(lengths.data(), count),
                                                         HostPathAction::OpenPaths,
                                                         dropPoint,
                                                         _hostInputBudget,
                                                         [drop](std::size_t index, std::span<wchar_t> destination) noexcept
                {
                    return DragQueryFileW(drop, static_cast<UINT>(index), destination.data(), static_cast<UINT>(destination.size())) ==
                               destination.size() - 1 &&
                           destination.back() == L'\0';
                },
                                                         failure);
                ReportHostAdmission(request ? QueueHostRequest(std::move(request.value()))
                                            : ContinuationReceipt::Failure(
                                                  HRESULT_FROM_WIN32(failure == HostPathReadFailure::Quota ? ERROR_NOT_ENOUGH_QUOTA : ERROR_INVALID_DATA)));
            }
            catch (const std::bad_alloc&)
            {
                ReportHostAdmission(ContinuationReceipt::Failure(E_OUTOFMEMORY));
            }
            return 0;
        }
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_MOUSEWHEEL:
        case WM_MOUSELEAVE: OnPointer(message, wParam, lParam); return 0;
        case WM_INPUTLANGCHANGE:
            OnKeyboardLayoutChanged(); // ApplicationKeyboard.cpp
            break;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            // ApplicationKeyboard.cpp: the effective binding table, edit gestures and the chrome, in that order.
            return OnKeyDown(window, message, wParam, lParam);
        case WM_KEYUP:
        case WM_SYSKEYUP: return OnKeyUp(window, message, wParam, lParam);
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT)
            {
                if (ApplyCanvasCursor())
                {
                    return TRUE;
                }
                // Off the canvas the chrome decides (the arrow, the splitter's resize arrows): a tool cursor never lingers.
                POINT point{};
                if (_chrome && GetCursorPos(&point) && ScreenToClient(window, &point) &&
                    _chrome->ApplyChromeCursor(static_cast<float>(point.x), static_cast<float>(point.y)))
                {
                    return TRUE;
                }
            }
            break;
        case WM_CHAR:
        case WM_SYSCHAR: return OnCharacter(window, message, wParam, lParam);
        case WM_SYSCOMMAND:
            // SC_KEYMENU (a tapped Alt, F10, an Alt+letter no command took) goes to the DxUi menu bar, never to the
            // system-menu loop of a window that has no menu; Alt+Space still opens the system menu.
            if ((wParam & 0xFFF0u) == SC_KEYMENU && lParam != L' ')
            {
                OnKeyMenu(static_cast<wchar_t>(lParam));
                return 0;
            }
            break;
        case kSettingsChangedMessage:
            if (wParam == _settingsWatchGeneration)
            {
                if (lParam != 0)
                {
                    StopSettingsWatch();
                    OutputDebugStringW(L"The settings directory watch stopped.\n");
                }
                else
                {
                    _settingsWatchPending.store(false, std::memory_order_release);
                }
                ReloadSettingsIfChanged();
            }
            return 0;
        case WM_TIMER:
#if defined(ENABLE_TESTS)
            if (_uiBenchmark && OnUiCancellationTimer(wParam))
                return 0;
            if (wParam == kUiBenchmarkTimerId && _uiBenchmark)
            {
                (void)KillTimer(window, kUiBenchmarkTimerId);
                FailUiBenchmark("failure-timeout");
                return 0;
            }
#endif
            if (wParam == kJobIndicatorTimerId)
            {
                OnJobIndicatorTimer();
                return 0;
            }
            if (wParam == kScreenshotTimerId && ! _screenshotPath.empty() && _window)
            {
                (void)KillTimer(window, kScreenshotTimerId);
                _screenshotResult = RedPrism::SaveWindowScreenshot(window, _screenshotPath.c_str());
                if (FAILED(_screenshotResult))
                {
                    OutputDebugStringW(L"Screenshot capture failed.\n");
                }
                PostMessageW(window, WM_CLOSE, 0, 0);
                return 0;
            }
            break;
        case WM_POWERBROADCAST:
            if (wParam == PBT_APMSUSPEND)
            {
                _systemSuspended = true;
                ReleaseSurfacesWhileUnseen();
            }
            else if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND)
            {
                if (std::exchange(_systemSuspended, false))
                {
                    ReleaseSurfacesWhileUnseen();
                    InvalidateFrame();
                }
            }
            else if (wParam == PBT_POWERSETTINGCHANGE && lParam != 0)
            {
                const auto* setting = reinterpret_cast<const POWERBROADCAST_SETTING*>(lParam);
                if (setting && setting->PowerSetting == GUID_SESSION_DISPLAY_STATUS && setting->DataLength >= sizeof(DWORD))
                {
                    DWORD displayStatus = 0;
                    std::memcpy(&displayStatus, setting->Data, sizeof(displayStatus));
                    _displayPoweredOn = displayStatus != 0;
                    ReleaseSurfacesWhileUnseen();
                    if (_displayPoweredOn)
                    {
                        InvalidateFrame();
                    }
                }
            }
            return TRUE;
        case kWindowCloakChangedMessage: UpdateWindowCloaked(ReadWindowCloaked(window)); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT:
            InvalidateFrame();
            ValidateRect(window, nullptr);
            return 0;
        case WM_CLOSE:
            if (_jobs.InUiCallback())
            {
                _jobCloseRequested = true;
                return 0;
            }
            // Inside a modal loop or a chrome dispatch the chrome is still on the stack: the close runs once it unwinds.
            if (CloseMustWait())
            {
                _closeDeferred = true;
                return 0;
            }
            // A modified document asks first; a failure on its way out and a quiet run never ask, and neither does the
            // close the answered session-end prompt posted.
            if (! std::exchange(_closeConfirmed, false) && _runtimeFailure == S_OK && ! _quietUi)
            {
                ReportHostAdmission(QueueHostInput(HostCloseWindowInput{}));
                return 0;
            }
            CloseMainWindow();
            return 0;
        case kNoticeMessage:
            if (wParam == IDS_SETTINGS_MIGRATION_DEFERRED && ! _settingsDeferredLegacy)
                return 0; // The watcher already adopted a valid canonical version.
            if (_prompts->ShowNotice(_chrome.get(), FormatPostedNotice(static_cast<UINT>(wParam), static_cast<int>(lParam))))
            {
                InvalidateFrame();
            }
            return 0;
        case WM_DESTROY:
            _displayPowerNotification.reset();
            PostQuitMessage(0);
            return 0;
        case WM_NCDESTROY:
            StopSettingsWatch();
            RemovePropW(window, kWindowCloakHookProperty);
            _windowCloakNotification.reset();
            if (_window.get() == window)
            {
                (void)_window.release();
            }
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            return DefWindowProcW(window, message, wParam, lParam);
        default: break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

LRESULT Application::OnSize(UINT width, UINT height) noexcept
{
    if (_chrome)
    {
        _chrome->UpdateAccessibilityPlacement();
    }
    if (! _rendererReady)
    {
        return 0;
    }

    const HRESULT result = _renderer.Resize(width, height);
    ReleaseSurfacesWhileUnseen();
    if (width == 0 || height == 0)
    {
        // Minimized: nothing presents, and no document surfaces wait for a frame that cannot show (RF-411).
        _composition.ReleaseDocumentSurfaces();
    }
    if (SUCCEEDED(result) && width != 0 && height != 0)
    {
        SyncChrome();
        InvalidateFrame();
    }
    if (FAILED(result))
    {
        // Never a close without the save prompt (RF-401).
        OnFrameLoopFailure(result);
    }
    return 0;
}

void Application::OnGetMinMaxInfo(HWND window, MINMAXINFO* info) const noexcept
{
    // The smallest window the chrome lays out in (RF-413): the rail, a minimum canvas, the splitter and the layers
    // panel across; the menu, tabs, tool header, a minimum canvas and the status strip down.
    if (info == nullptr)
    {
        return;
    }
    const UINT dpi = _screenshotDpi != 0 ? _screenshotDpi : GetDpiForWindow(window);
    if (dpi == 0)
    {
        return;
    }
    const float widthDip = ChromeHost::kRailWidthDip + ChromeHost::kCanvasMinDip + ChromeHost::kSplitterWidthDip + ChromeHost::kLayersMinDip;
    const float heightDip =
        ChromeHost::kMenuHeightDip + ChromeHost::kTabHeightDip + ChromeHost::kHeaderHeightDip + ChromeHost::kCanvasMinDip + ChromeHost::kStatusHeightDip;
    RECT bounds{0,
                0,
                MulDiv(static_cast<int>(std::ceil(widthDip)), static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI),
                MulDiv(static_cast<int>(std::ceil(heightDip)), static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI)};
    const DWORD style         = static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE));
    const DWORD extendedStyle = static_cast<DWORD>(GetWindowLongPtrW(window, GWL_EXSTYLE));
    if (! AdjustWindowRectExForDpi(&bounds, style, FALSE, extendedStyle, dpi))
    {
        return;
    }
    info->ptMinTrackSize.x = std::max(info->ptMinTrackSize.x, bounds.right - bounds.left);
    info->ptMinTrackSize.y = std::max(info->ptMinTrackSize.y, bounds.bottom - bounds.top);
}

LRESULT Application::OnDpiChanged(HWND window, const RECT* suggestedBounds) noexcept
{
    if (! suggestedBounds)
    {
        return 0;
    }
    if (! SetWindowPos(window,
                       nullptr,
                       suggestedBounds->left,
                       suggestedBounds->top,
                       suggestedBounds->right - suggestedBounds->left,
                       suggestedBounds->bottom - suggestedBounds->top,
                       SWP_NOZORDER | SWP_NOACTIVATE))
    {
        return 0;
    }
    SyncChrome();
    InvalidateFrame();
    return 0;
}

// ── Move tool (C8) ───────────────────────────────────────────────────────

#if defined(ENABLE_TESTS)
void Application::ApplyDemo() noexcept
{
    if (! _session.Document().has_value())
    {
        return;
    }
    if (_demo == L"transform")
    {
        // Two painted layers, the active one rotated, so the documentation screenshot shows the Move tool's box.
        InsertPaintedLayer(_session, L"Backdrop", 520, 340, Vec2{110, 120}, 0.0, 0xFF2F6FB0u);
        InsertPaintedLayer(_session, L"Card", 340, 220, Vec2{560, 320}, 20.0, 0xFFE58A2Eu);
        return;
    }
    if (_demo == L"selection")
    {
        // The same layers with an elliptical marquee plus a rectangle, so the screenshot shows the outline and the
        // Marquee's header.
        InsertPaintedLayer(_session, L"Backdrop", 520, 340, Vec2{110, 120}, 0.0, 0xFF2F6FB0u);
        InsertPaintedLayer(_session, L"Card", 340, 220, Vec2{560, 320}, 0.0, 0xFFE58A2Eu);
        _session.marqueeKind = LassoKind::Ellipse;
        _session.ApplySelection(SelectionGeometry::Ellipse(180, 160, 380, 260), SelectionMode::New, L"Elliptical Marquee");
        _session.ApplySelection(SelectionGeometry::Rect(640, 380, 220, 130), SelectionMode::Add, L"Rectangular Marquee");
        OnTool(EditorTool::Marquee);
        return;
    }
    if (_demo == L"brush")
    {
        // A backdrop with a few strokes (soft, hard, erased) on a layer above it, and the Brush's header.
        InsertPaintedLayer(_session, L"Backdrop", 620, 400, Vec2{160, 120}, 0.0, 0xFF2F6FB0u);
        _session.AddBlankLayer();
        const auto stroke = [&](const BrushSettings& settings, std::initializer_list<Vec2> points, bool erase)
        {
            _session.brushSettings = settings;
            bool first             = true;
            for (const Vec2& point : points)
            {
                if (first)
                {
                    if (! _session.BeginBrush(point, erase))
                    {
                        return;
                    }
                    first = false;
                }
                else
                {
                    _session.ContinueBrush(point);
                }
            }
            _session.FinishBrush();
        };
        stroke(BrushSettings{90, 0, 0.90, 0.54, 0.18, 1}, {Vec2{220, 200}, Vec2{420, 160}, Vec2{620, 260}, Vec2{800, 200}}, false);
        stroke(BrushSettings{36, 1, 0.96, 0.96, 0.96, 1}, {Vec2{230, 360}, Vec2{500, 300}, Vec2{760, 380}}, false);
        stroke(BrushSettings{60, 0.5, 0.20, 0.72, 0.36, 0.6}, {Vec2{300, 440}, Vec2{700, 430}}, false);
        stroke(BrushSettings{70, 1, 0, 0, 0, 1}, {Vec2{560, 330}, Vec2{620, 420}}, true);
        _session.brushSettings = BrushSettings{60, 0.5, 0.90, 0.54, 0.18, 1};
        _brushHover            = Vec2{880, 430};
        OnTool(EditorTool::Brush);
        return;
    }
    if (_demo == L"adjust")
    {
        // A painted backdrop and swatch with a Levels adjustment layer above them, its panel open on the histogram.
        InsertPaintedLayer(_session, L"Backdrop", 620, 400, Vec2{160, 120}, 0.0, 0xFF2F6FB0u);
        InsertPaintedLayer(_session, L"Swatch", 260, 180, Vec2{300, 200}, 12.0, 0xFFE58A2Eu);
        OnTool(EditorTool::Move);
        _session.AddAdjustment(AdjustmentKind::Levels);
        OpenAdjustmentEditor();
        if (_session.HasColorEdit(FilterKind::Levels))
        {
            LevelsSettings settings = _session.PendingColorEdit()->settings.levels;
            Adjust::SetLevelsCurrent(settings, LevelRange{20, 1.2, 230, 0, 255});
            _session.UpdateLevels(settings, true);
            DocumentChanged();
        }
    }
    if (_demo == L"crop")
    {
        // The transform layers with the Crop tool framing the card and part of the backdrop.
        InsertPaintedLayer(_session, L"Backdrop", 520, 340, Vec2{110, 120}, 0.0, 0xFF2F6FB0u);
        InsertPaintedLayer(_session, L"Card", 340, 220, Vec2{560, 320}, 20.0, 0xFFE58A2Eu);
        OnTool(EditorTool::Crop);
        _session.SetCropFrame(CropRect{360, 200, 640, 400});
        return;
    }
    if (_demo == L"canvassize")
    {
        // The transform layers with the Canvas Size card open at a relative, anchored, white-extended size.
        InsertPaintedLayer(_session, L"Backdrop", 520, 340, Vec2{110, 120}, 0.0, 0xFF2F6FB0u);
        InsertPaintedLayer(_session, L"Card", 340, 220, Vec2{560, 320}, 20.0, 0xFFE58A2Eu);
        OpenSizeCard(SizeCardKind::CanvasSize);
        OnSizeAction(SizeAction::SetRelative, 1.0);
        OnSizeAction(SizeAction::SetWidth, 200.0);
        OnSizeAction(SizeAction::SetHeight, 100.0);
        OnSizeAction(SizeAction::SetAnchor, 0.0);
        OnSizeAction(SizeAction::SetExtension, 4.0);
        return;
    }
    if (_demo == L"retouch")
    {
        // A backdrop, a radial gradient on a layer above it, a rounded rectangle and an ellipse, and the Shape header.
        InsertPaintedLayer(_session, L"Backdrop", 620, 400, Vec2{160, 120}, 0.0, 0xFF2F6FB0u);
        _session.AddBlankLayer();
        _session.SetForegroundColor(0xFFFFFFFFu);
        _session.gradientSettings.shape = GradientShape::Radial;
        _session.gradientSettings.style = GradientStyle::ForegroundToTransparent;
        if (_session.BeginGradient(Vec2{470, 320}))
        {
            _session.MoveGradient(std::nullopt, Vec2{760, 320});
            _session.EndGradientDrag();
            _session.CommitGradient();
        }
        _session.SetForegroundColor(0xFFE58A2Eu);
        _session.shapeCornerRadius = 28;
        _session.BeginShape(Vec2{230, 200});
        _session.DragShape(Vec2{450, 330}, false, false);
        _session.FinishShape();
        _session.SetForegroundColor(0xFF3AA66Bu);
        _session.shapeKind = ShapeKind::Ellipse;
        _session.BeginShape(Vec2{520, 180});
        _session.DragShape(Vec2{720, 340}, false, false);
        _session.FinishShape();
        _session.shapeKind = ShapeKind::Rectangle;
        _session.SetForegroundColor(0xFFE58A2Eu);
        OnTool(EditorTool::Shape);
    }
}
#endif

void Application::OnTransformAction(TransformAction action, double value) noexcept
{
    if (! _hostExecuting && PolygonalInputOwner(_lassoInput.Opening()) && action != TransformAction::AutoSelect && action != TransformAction::ShowControls &&
        action != TransformAction::LockRatio)
    {
        _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_STATUS_BUSY);
        return; // Selected Polygonal scope does not admit a competing transform writer.
    }
    if (! _hostExecuting && (action == TransformAction::Apply || action == TransformAction::Cancel))
    {
        (void)EndCanvasEdit(CanvasEdit::Transform, action == TransformAction::Apply ? EditEnd::Enter : EditEnd::Escape);
        return;
    }
    if (! _hostExecuting && (_historyWork.Busy() || _activeHostRequest || _hostRequests.Size()) && action != TransformAction::AutoSelect &&
        action != TransformAction::ShowControls && action != TransformAction::LockRatio)
    {
        _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_STATUS_BUSY);
        return;
    }
    switch (action)
    {
        case TransformAction::Apply:
        case TransformAction::Cancel:
            // The header's Apply and Cancel are Enter and Escape of the pending transform.
            (void)EndCanvasEdit(CanvasEdit::Transform, action == TransformAction::Apply ? EditEnd::Enter : EditEnd::Escape);
            return;
        case TransformAction::AutoSelect:
            _transformAutoSelect = value != 0.0;
            SyncChrome();
            return;
        case TransformAction::ShowControls:
            _showsTransformControls = value != 0.0;
            SyncChrome();
            InvalidateFrame();
            return;
        case TransformAction::LockRatio:
            _locksTransformRatio = value != 0.0;
            SyncChrome();
            return;
        case TransformAction::FlipHorizontal: ChangeTransform([](LayerTransform& transform) { transform.flipX = ! transform.flipX; }); return;
        case TransformAction::FlipVertical: ChangeTransform([](LayerTransform& transform) { transform.flipY = ! transform.flipY; }); return;
        case TransformAction::SetX: ChangeTransform([value](LayerTransform& transform) { transform.origin.x = value; }); return;
        case TransformAction::SetY: ChangeTransform([value](LayerTransform& transform) { transform.origin.y = value; }); return;
        case TransformAction::SetWidth:
            if (value >= 1.0)
            {
                const bool lock = _locksTransformRatio;
                ChangeTransform([value, lock](LayerTransform& transform)
                {
                    if (lock)
                    {
                        transform.size.y *= value / transform.size.x;
                    }
                    transform.size.x = value;
                });
            }
            return;
        case TransformAction::SetHeight:
            if (value >= 1.0)
            {
                const bool lock = _locksTransformRatio;
                ChangeTransform([value, lock](LayerTransform& transform)
                {
                    if (lock)
                    {
                        transform.size.x *= value / transform.size.y;
                    }
                    transform.size.y = value;
                });
            }
            return;
        case TransformAction::SetScale:
            if (value > 0.0)
            {
                // 100 % draws the layer's pixels 1:1 (a blank layer's size before this edit, so typing never compounds).
                const std::optional<Vec2> pixels = _session.TransformPixelSize();
                ChangeTransform([value, pixels](LayerTransform& transform)
                { transform = transform.ScaledToPercent(value, pixels.has_value() ? pixels.value() : transform.size); });
            }
            return;
        case TransformAction::SetRotation: ChangeTransform([value](LayerTransform& transform) { transform.rotation = std::fmod(value, 360.0); }); return;
        case TransformAction::SetSampling:
            ChangeTransform([value](LayerTransform& transform) {
                transform.sampling = value <= 0.5 ? LayerSampling::Nearest : value <= 1.5 ? LayerSampling::Smooth : LayerSampling::High;
            });
            return;
    }
}

void Application::ChangeTransform(const std::function<void(LayerTransform&)>& update) noexcept
{
    if (! _session.PendingTransformEdit().has_value())
    {
        (void)_session.BeginDeferredTransform(true);
    }
    const std::optional<TransformEdit>& edit = _session.PendingTransformEdit();
    // Numbers describe an ordinary transform; while distorted, the handles are the controls.
    if (! edit.has_value() || edit->corners.has_value() || ! update)
    {
        return;
    }
    LayerTransform value = edit->draft;
    update(value);
    _session.PreviewTransform(value);
    DocumentChanged();
}

Application::TransformPressRule Application::CurrentTransformPressRule() const
{
    TransformPressRule rule;
    rule.document = _session.Document().has_value();
    if (! rule.document)
    {
        return rule;
    }
    const std::optional<TransformEdit>& edit = _session.PendingTransformEdit();
    const ImageLayer* active                 = _session.ActiveLayer();
    rule.picks                               = ! edit.has_value();
    rule.autoSelect                          = _transformAutoSelect;
    rule.active                              = _session.ActiveLayerID();
    rule.group                               = _session.TransformsAsGroup() && rule.active.has_value();
    if (rule.group)
    {
        rule.groupBox = edit.has_value() ? std::optional<LayerTransform>(edit->draft) : _session.GroupTransformBox();
    }
    if (active != nullptr && active->asset.has_value() && ! active->isGroup && ! _session.TransformsAsGroup() && _session.CanTransform())
    {
        rule.activeBox = _session.EditedTransform(*active);
    }
    return rule;
}

std::optional<std::pair<Guid, bool>> Application::TransformPressLayer(const TransformPressRule& rule, Vec2 pixel, bool control) const
{
    if (! rule.document)
    {
        return std::nullopt;
    }
    // The top-most visible pixel layer under the pointer, looked for only when a rule below needs it: with a usable
    // active layer and neither Ctrl nor auto-select, none does (RF-1002, the cursor asks on every move).
    std::optional<std::optional<Guid>> found;
    const auto underPointer = [&]() -> const std::optional<Guid>&
    {
        if (! found.has_value())
        {
            found = LayerUnderPointer(pixel);
        }
        return found.value();
    };
    // Ctrl picks the layer under the pointer; otherwise the active layer, unless auto-select finds another layer
    // under a press outside it. A press on empty canvas still drags the active layer.
    if (control && rule.picks && underPointer().has_value())
    {
        return std::make_pair(underPointer().value(), true);
    }
    if (rule.group)
    {
        if ((rule.groupBox.has_value() && rule.groupBox->Contains(pixel)) || ! (rule.picks && rule.autoSelect) || ! underPointer().has_value())
        {
            return std::make_pair(rule.active.value(), false);
        }
    }
    if (rule.activeBox.has_value() && rule.activeBox->Contains(pixel))
    {
        return std::make_pair(rule.active.value(), false);
    }
    if (rule.picks && (rule.autoSelect || control) && underPointer().has_value())
    {
        return std::make_pair(underPointer().value(), true);
    }
    if (rule.activeBox.has_value())
    {
        return std::make_pair(rule.active.value(), false);
    }
    return std::nullopt;
}

std::optional<Guid> Application::LayerUnderPointer(Vec2 pixel) const
{
    const CanvasDocument& document = _session.Document().value();
    ++_pointerLayerScans;
    // The visible pixel layers top-first, as indices into the document's layers, rebuilt once per session change
    // (`_cursorRevision`); an index that no longer names its layer rebuilds them before the scan goes on.
    const auto rebuild = [&]
    {
        _pointerLayers.clear();
        std::unordered_map<Guid, std::size_t> index;
        index.reserve(document.layers.size());
        for (std::size_t position = 0; position < document.layers.size(); ++position)
        {
            (void)index.try_emplace(document.layers[position].id, position);
        }
        const std::vector<Guid> order = RenderLayerIds(document);
        for (auto it = order.rbegin(); it != order.rend(); ++it)
        {
            if (const auto entry = index.find(*it); entry != index.end())
            {
                _pointerLayers.emplace_back(entry->second, *it);
            }
        }
        _pointerLayersRevision = _cursorRevision;
    };
    if (_pointerLayersRevision != _cursorRevision)
    {
        rebuild();
    }
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        bool stale = false;
        for (const auto& [position, id] : _pointerLayers)
        {
            if (position >= document.layers.size() || document.layers[position].id != id)
            {
                stale = true;
                break;
            }
            const ImageLayer& layer = document.layers[position];
            if (layer.asset.has_value() && _session.DisplayedTransform(layer).Contains(pixel))
            {
                return layer.id;
            }
        }
        if (! stale)
        {
            return std::nullopt;
        }
        rebuild();
    }
    return std::nullopt;
}

void Application::BeginTransformDrag(Vec2 view, UINT modifiers) noexcept
{
    if (! _session.Document().has_value() || _duplicateGesture)
    {
        return;
    }
    const Vec2 pixel   = _viewport.DocumentFromView(view, DocumentSize());
    const bool control = (modifiers & MK_CONTROL) != 0;
    const bool alt     = KeyboardState::Held(VK_MENU);
    std::optional<TransformHit> hit;
    if (_overlayGeometry.has_value())
    {
        hit = _overlayGeometry->Hit(view);
    }
    TransformDrag::Mode mode = TransformDrag::Mode::Move;
    int handle               = -1;
    if (hit.has_value())
    {
        mode   = hit->mode;
        handle = hit->handle;
    }
    else
    {
        const std::optional<std::pair<Guid, bool>> target = TransformPressLayer(pixel, control);
        if (! target.has_value())
        {
            return;
        }
        if (target->second)
        {
            _session.SelectLayer(target->first);
        }
    }
    if (! _session.PendingTransformEdit().has_value())
    {
        (void)_session.BeginDeferredTransform(false);
    }
    // Ctrl-dragging a handle distorts, as in Photoshop; once distorted, handles keep distorting.
    if (mode == TransformDrag::Mode::Resize && _session.PendingTransformEdit().has_value() && (control || _session.PendingTransformEdit()->corners.has_value()))
    {
        _session.BeginDistort();
        if (_session.PendingTransformEdit()->corners.has_value())
        {
            mode = TransformDrag::Mode::Distort;
        }
    }
    const std::optional<TransformEdit>& edit = _session.PendingTransformEdit();
    if (! edit.has_value())
    {
        return;
    }
    // Alt-dragging the body duplicates the layer once the pointer moves.
    _drag = MoveToolDrag{TransformDrag{mode, handle, edit->draft, pixel, edit->corners}, mode == TransformDrag::Mode::Move && alt};
    SyncChrome();
}

void Application::ContinueTransformDrag(Vec2 view, UINT modifiers) noexcept
{
    if (_duplicateGesture)
    {
        auto& gesture = _duplicateGesture.value();
        if (! gesture.pointerDown || gesture.finishQueued || gesture.abandoned || gesture.documentSerial != _session.DocumentSerial() || _hostRequests.Size() ||
            ! std::holds_alternative<MoveToolDrag>(_drag))
            return;
        gesture.latest    = _viewport.DocumentFromView(view, DocumentSize());
        gesture.modifiers = modifiers;
        gesture.alt       = KeyboardState::Held(VK_MENU);
        if (gesture.copy && ! _historyWork.Busy() && ! _activeHostRequest && _session.PendingTransformEdit() &&
            _session.PendingTransformEdit()->layerID == gesture.copy && _session.PendingTransformEdit()->opening == gesture.copyOpening)
        {
            ApplyTransformDragGeometry(gesture.drag, gesture.latest, gesture.modifiers, gesture.alt);
            DocumentChanged();
        }
        return;
    }
    if (_historyWork.Busy() || _activeHostRequest || _hostRequests.Size())
        return; // Released or queued geometry cannot mutate a captured worker input.
    MoveToolDrag* move = std::get_if<MoveToolDrag>(&_drag);
    if (move == nullptr || ! _session.Document().has_value())
    {
        return;
    }
    const TransformDrag drag = move->drag;
    const Vec2 pixel         = _viewport.DocumentFromView(view, DocumentSize());
    const bool alt           = KeyboardState::Held(VK_MENU);
    if (std::exchange(move->duplicateOnMove, false))
    {
        if (StartDuplicateGesture(drag, pixel, modifiers, alt))
            return;
    }
    ApplyTransformDragGeometry(drag, pixel, modifiers, alt);
    DocumentChanged();
}

void Application::ApplyTransformDragGeometry(const TransformDrag& drag, Vec2 pixel, UINT modifiers, bool alt) noexcept
{
    const bool shift                                 = (modifiers & MK_SHIFT) != 0;
    const bool control                               = (modifiers & MK_CONTROL) != 0;
    const std::optional<std::array<Vec2, 4>> corners = drag.Corners(pixel, shift);
    if (corners.has_value())
    {
        _session.PreviewCorners(corners.value());
    }
    else
    {
        // Dragging, scaling and rotating land on whole pixels and degrees; typed values stay exact. Moving snaps
        // to the canvas and the other layers unless Ctrl is held; resizing and rotating are left alone.
        LayerTransform draft = drag.Updated(pixel, _locksTransformRatio, shift, alt).Rounded();
        if (drag.mode == TransformDrag::Mode::Move && ! control)
        {
            std::unordered_set<Guid> moving;
            const std::optional<TransformEdit>& edit = _session.PendingTransformEdit();
            if (edit.has_value())
            {
                if (edit->group.has_value())
                {
                    for (const auto& [id, original] : edit->group->originals)
                    {
                        moving.insert(id);
                    }
                }
                else
                {
                    moving.insert(edit->layerID);
                }
            }
            draft = _session.SnappedMove(draft, moving, _viewport.DipToDocument(TransformSnap::kDistanceDip));
        }
        _session.PreviewTransform(draft);
    }
}

void Application::EndTransformDrag() noexcept
{
    DropDrag<MoveToolDrag>();
    _session.ClearSnapGuides();
    if (FinishDuplicateGesture(false))
    {
        DocumentChanged();
        return;
    }
    const std::optional<TransformEdit>& edit = _session.PendingTransformEdit();
    if (edit.has_value() && ! edit->persistent)
    {
        (void)EndCanvasEdit(CanvasEdit::Transform, EditEnd::Enter);
    }
    DocumentChanged();
}

bool Application::ApplyCanvasCursor() noexcept
{
    if (! _window || ! _chrome)
    {
        return false;
    }
    POINT point{};
    if (! GetCursorPos(&point) || ! ScreenToClient(_window.get(), &point))
    {
        return false;
    }
    const std::optional<LPCWSTR> cursor = CanvasCursorAt(point);
    if (! cursor.has_value())
    {
        return false;
    }
    SetCursor(cursor.value() != nullptr ? LoadCursorW(nullptr, cursor.value()) : nullptr);
    return true;
}

std::optional<LPCWSTR> Application::CanvasCursorAt(POINT point) noexcept
{
    if (! _chrome)
    {
        return std::nullopt;
    }
    const CanvasHole hole    = _chrome->HolePixels();
    const bool inHole        = _chrome->IsCanvasPoint(static_cast<float>(point.x), static_cast<float>(point.y));
    const MoveToolDrag* move = std::get_if<MoveToolDrag>(&_drag);
    if (! inHole && move == nullptr)
    {
        return std::nullopt;
    }
    LPCWSTR cursor = IDC_ARROW;
    const Vec2 view{static_cast<double>(point.x) - hole.left, static_cast<double>(point.y) - hole.top};
    if (_spacePan || _tool == EditorTool::Hand)
    {
        cursor = IDC_HAND;
    }
    else if (_tool == EditorTool::Zoom)
    {
        cursor = IDC_CROSS;
    }
    else if (std::holds_alternative<ColorSampling>(_drag) || SamplesColor() || _tool == EditorTool::Gradient || _tool == EditorTool::Shape)
    {
        cursor = IDC_CROSS;
    }
    else if (EditorToolIsBrush(_tool))
    {
        // Alt with Clone Stamp is waiting for the click that sets the source: a crosshair, not the tip ring.
        if (_tool == EditorTool::Clone && KeyboardState::Held(VK_MENU))
        {
            return IDC_CROSS;
        }
        // The tip circle in the overlay is the cursor; the arrow would only hide the pixels under it.
        return _session.Document().has_value() ? nullptr : IDC_CROSS;
    }
    else if (EditorToolIsSelection(_tool))
    {
        // A crosshair draws; over the selection in New mode (and while moving it) the four-way arrow moves the
        // outline. The add/subtract badges of the legacy cursors wait on custom cursors.
        const bool shift   = KeyboardState::Held(VK_SHIFT);
        const bool alt     = KeyboardState::Held(VK_MENU);
        const Vec2 pixel   = _viewport.DocumentFromView(view, DocumentSize());
        cursor             = IDC_CROSS;
        const bool control = KeyboardState::Held(VK_CONTROL);
        if (std::holds_alternative<OutlineDrag>(_drag) || std::holds_alternative<PixelDrag>(_drag) ||
            ((control || _session.LassoCursorMode(shift, alt) == SelectionMode::New) && CursorOverSelection(pixel)))
        {
            cursor = IDC_SIZEALL;
        }
    }
    else if (_tool == EditorTool::Crop)
    {
        cursor = CropCursor(view);
    }
    else if (_tool == EditorTool::Move)
    {
        std::optional<TransformHit> hit;
        if (move != nullptr)
        {
            hit = TransformHit{move->drag.mode, move->drag.handle};
        }
        else if (_overlayGeometry.has_value())
        {
            hit = _overlayGeometry->Hit(view);
        }
        const bool control = KeyboardState::Held(VK_CONTROL);
        if (hit.has_value())
        {
            const bool distorting = hit->mode == TransformDrag::Mode::Distort ||
                                    (hit->mode == TransformDrag::Mode::Resize &&
                                     (control || (_session.PendingTransformEdit().has_value() && _session.PendingTransformEdit()->corners.has_value())));
            if (distorting || hit->mode == TransformDrag::Mode::Rotate)
            {
                cursor = IDC_CROSS;
            }
            else if (hit->mode == TransformDrag::Mode::Resize)
            {
                const int direction = _overlayGeometry.has_value() ? _overlayGeometry->ResizeCursorDirection(hit->handle) : 0;
                cursor              = direction == 0 ? IDC_SIZEWE : direction == 1 ? IDC_SIZENWSE : direction == 2 ? IDC_SIZENS : IDC_SIZENESW;
            }
            else
            {
                cursor = IDC_SIZEALL;
            }
        }
        else if (CursorPressesLayer(_viewport.DocumentFromView(view, DocumentSize()), control))
        {
            cursor = IDC_SIZEALL;
        }
    }
    return cursor;
}

bool Application::CursorPressesLayer(Vec2 pixel, bool control) noexcept
{
    // Once per pointer position and session state: WM_SETCURSOR repeats for one position (every pointer message,
    // Alt), and the session changes only through SyncChrome, which moves `_cursorRevision` (RF-1002).
    CursorProbe& probe = _layerProbe;
    if (! probe.valid || probe.revision != _cursorRevision || probe.pixel != pixel || probe.control != control)
    {
        if (_pressRuleRevision != _cursorRevision)
        {
            _pressRule         = CurrentTransformPressRule();
            _pressRuleRevision = _cursorRevision;
        }
        probe = CursorProbe{pixel, control, _cursorRevision, TransformPressLayer(_pressRule, pixel, control).has_value(), true};
    }
    return probe.result;
}

bool Application::CursorOverSelection(Vec2 pixel) noexcept
{
    if (_asyncSelectionCursorEnabled)
        return PreparedCursorOverSelection(pixel);
    CursorProbe& probe = _selectionProbe;
    if (probe.valid && probe.revision == _cursorRevision && probe.pixel == pixel)
    {
        return probe.result;
    }
    // Outside the outline's bounds nothing can be inside it: the winding test walks every point of the selection.
    if (_selectionReachRevision != _cursorRevision)
    {
        _selectionReachRevision = _cursorRevision;
        _selectionReach.reset();
        const std::optional<DocumentSelection>& selection = _session.Selection();
        if (selection.has_value() && ! selection->loops.empty())
        {
            _selectionReach = selection->Bounds();
        }
    }
    // The winding test counts a point on the outline (within 1e-9) as inside: the bounds keep a margin for it.
    constexpr double kMargin = 1e-6;
    const bool reachable     = _selectionReach.has_value() && pixel.x >= _selectionReach->minX - kMargin && pixel.x <= _selectionReach->maxX + kMargin &&
                               pixel.y >= _selectionReach->minY - kMargin && pixel.y <= _selectionReach->maxY + kMargin;
    bool inside              = false;
    if (reachable)
    {
        ++_cursorSelectionTests;
        inside = _session.CanMoveSelection(pixel);
    }
    probe = CursorProbe{pixel, false, _cursorRevision, inside, true};
    return inside;
}

void Application::OnSelectionAction(SelectionAction action, double value) noexcept
{
    if (! _hostExecuting && (_polygonalPressInput.Busy() || PolygonalInputOwner(_lassoInput.Opening())))
    {
        if (action == SelectionAction::Deselect)
        {
            ReportHostAdmission(QueueHostInput(HostCommandInput{ChromeHost::kCommandDeselect}));
            return;
        }
        if (action == SelectionAction::Expand || action == SelectionAction::Contract)
        {
            ReportHostAdmission(ContinuationReceipt::Failure(HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED)));
            return; // Never fall through to owner geometry or a second serial selection producer.
        }
    }
    if (! _hostExecuting && (action == SelectionAction::Expand || action == SelectionAction::Contract) &&
        _session.CanApplyHistoryRestore(_session.CaptureHistoryRestoreAuthority()))
    {
        const int amount = action == SelectionAction::Expand ? _selectionExpandAmount : -_selectionContractAmount;
        ReportHostAdmission(QueueHostInput(HostSelectionOffsetInput{amount}));
        return;
    }
    if (! _hostExecuting && (_historyWork.Busy() || _activeHostRequest || _hostRequests.Size()))
    {
        _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_STATUS_BUSY);
        return;
    }
    if (! _hostExecuting && _session.IsMovingSelection() && CanQueueSelectionMoveClick() && SelectionMoveHeaderAction(action))
    {
        (void)QueueSelectionMoveHeader(action, value);
        return;
    }
    const auto whole = [value](int minimum, int maximum) { return std::clamp(static_cast<int>(std::lround(value)), minimum, maximum); };
    switch (action)
    {
        case SelectionAction::SetMarqueeKind:
            EndSelectionInteraction(false);
            _session.marqueeKind = value >= 0.5 ? LassoKind::Ellipse : LassoKind::Rectangle;
            break;
        case SelectionAction::SetLassoKind:
            EndSelectionInteraction(false);
            _session.lassoKind = value >= 0.5 ? LassoKind::Polygonal : LassoKind::Freehand;
            break;
        case SelectionAction::SetMode: _session.selectionModeChoice = static_cast<SelectionMode>(whole(0, 2)); break;
        case SelectionAction::SetAntialias: _session.selectionAntialiased = value != 0.0; break;
        case SelectionAction::SetTolerance: _session.wandSettings.tolerance = whole(0, 255); break;
        case SelectionAction::SetSampleSize: _session.wandSettings.sampleSize = static_cast<WandSampleSize>(whole(0, 2)); break;
        case SelectionAction::SetSampleAllLayers: _session.wandSettings.sampleAllLayers = value != 0.0; break;
        case SelectionAction::SetContiguous: _session.wandSettings.contiguous = value != 0.0; break;
        case SelectionAction::SetExpandAmount: _selectionExpandAmount = whole(1, DocumentSession::kSelectionModifyLimit); break;
        case SelectionAction::Expand: _session.ExpandSelection(_selectionExpandAmount); break;
        case SelectionAction::SetContractAmount: _selectionContractAmount = whole(1, DocumentSession::kSelectionModifyLimit); break;
        case SelectionAction::Contract: _session.ContractSelection(_selectionContractAmount); break;
        case SelectionAction::Deselect:
            EndSelectionInteraction(false);
            _session.Deselect();
            break;
    }
    SelectionChanged();
}

void Application::SelectionPress(Vec2 view, UINT modifiers, POINT client) noexcept
{
    if (! _session.Document().has_value())
    {
        return;
    }
    // A second press within the system double-click time and distance closes a polygonal outline.
    const ULONGLONG now     = GetTickCount64();
    const bool doubleClick  = now - _lastPressTick <= GetDoubleClickTime() && std::abs(client.x - _lastPressPoint.x) <= GetSystemMetrics(SM_CXDOUBLECLK) &&
                              std::abs(client.y - _lastPressPoint.y) <= GetSystemMetrics(SM_CYDOUBLECLK);
    _lastPressTick          = now;
    _lastPressPoint         = client;
    const Vec2 documentSize = DocumentSize();
    const Vec2 pixel        = _viewport.DocumentFromView(view, documentSize);
    const bool shift        = (modifiers & MK_SHIFT) != 0;
    const bool alt          = KeyboardState::Held(VK_MENU);
    if (_lassoInput.Busy() && ! LassoInputCurrentOwner(_lassoInput.Opening()))
        CancelLassoInputOwner(_lassoInput.Opening(), HostOutcome::Stale);
    if (_lassoInput.Busy())
    {
        const auto* captured = _lassoInput.CapturedContext(_lassoInput.Opening());
        if (captured && captured->kind == LassoKind::Polygonal)
        {
            const Vec2 first     = _viewport.ViewFromDocument(_lassoInputFirstPoint, documentSize);
            const bool nearFirst = std::hypot(view.x - first.x, view.y - first.y) <= _viewport.DipToView(8.0);
            RecordLassoPolygonPressOwner(pixel, nearFirst, doubleClick, _session.selectionAntialiased);
        }
        else
            ReportHostAdmission(ContinuationReceipt::Failure(HRESULT_FROM_WIN32(ERROR_BUSY)));
        return;
    }
    const std::optional<LassoDraft>& draft = _session.PendingLasso();
    if (draft.has_value() && draft->kind == LassoKind::Polygonal && draft->PointCount() != 0)
    {
        // Polygonal adds a corner per click and closes on a click near the first corner or a double-click.
        const Vec2 first           = _viewport.ViewFromDocument(draft->FirstPoint().value(), documentSize);
        const double closeDistance = _viewport.DipToView(8.0);
        if (doubleClick || (draft->PointCount() >= 3 && std::hypot(view.x - first.x, view.y - first.y) <= closeDistance))
        {
            _session.FinishLasso();
        }
        else
        {
            _session.ExtendLasso(pixel);
        }
        SelectionChanged();
        return;
    }
    if (_polygonalDrawingTestEnabled && _tool == EditorTool::Lasso && _session.lassoKind == LassoKind::Polygonal)
    {
        const auto mode       = _session.SelectionModeFor(shift, alt);
        const auto& selection = _session.Selection();
        if ((modifiers & MK_CONTROL) != 0 || KeyboardState::Held(VK_CONTROL) || (mode == SelectionMode::New && selection && ! selection.value().IsEmpty()))
        {
            ReportHostAdmission(ContinuationReceipt::Failure(HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED)));
            return; // Until the exact worker hit/lift dispatcher exists, refuse before any owner containment walk.
        }
    }
    // Ctrl-drag inside the selection cuts and moves its pixels (Photoshop's temporary Move tool); Alt duplicates.
    const bool control = (modifiers & MK_CONTROL) != 0 || KeyboardState::Held(VK_CONTROL);
    if (control && _session.CanMoveSelection(pixel))
    {
        BeginPixelDrag(pixel, alt);
        return;
    }
    const SelectionMode mode = _session.SelectionModeFor(shift, alt);
    // In New mode, dragging inside the selection moves its outline instead of drawing.
    if (mode == SelectionMode::New && _session.CanMoveSelection(pixel) && _session.BeginSelectionMove())
    {
        _drag = OutlineDrag{pixel, Vec2{}};
        SelectionChanged();
        return;
    }
    if (_tool == EditorTool::Wand)
    {
        RunMagicWand(pixel, mode);
        return;
    }
    if (QueueLassoOpeningOwner(pixel, mode, _tool == EditorTool::Marquee))
    {
        if (_lassoInput.Busy())
            _drag = DraftDrag{std::nullopt, ! shift};
        SelectionChanged();
        return;
    }
    if (_tool == EditorTool::Marquee)
    {
        _session.BeginMarquee(pixel, mode);
    }
    else
    {
        _session.BeginLasso(pixel, mode);
    }
    if (_session.PendingLasso().has_value())
    {
        // A Shift held at the press means Add; for the Marquee it squares only once pressed afresh.
        _drag = DraftDrag{std::nullopt, ! shift};
    }
    SelectionChanged();
}

bool Application::SelectionPointerMove(Vec2 view, UINT modifiers) noexcept
{
    if (! _session.Document().has_value())
    {
        return false;
    }
    const bool shift = (modifiers & MK_SHIFT) != 0;
    const bool alt   = KeyboardState::Held(VK_MENU);
    // Keys may have changed while the pointer was elsewhere; the header shows the mode a press would use.
    const bool changed = _session.UpdateHeldSelectionKeys(shift, alt);
    const Vec2 pixel   = _viewport.DocumentFromView(view, DocumentSize());
    if (std::holds_alternative<PixelDrag>(_drag))
    {
        DragPixels(pixel, shift);
        return true;
    }
    if (OutlineDrag* outline = std::get_if<OutlineDrag>(&_drag))
    {
        // Shift keeps the move on one axis: whichever way the drag has gone further.
        double dx = pixel.x - outline->start.x;
        double dy = pixel.y - outline->start.y;
        if (shift)
        {
            if (std::fabs(dx) >= std::fabs(dy))
            {
                dy = 0.0;
            }
            else
            {
                dx = 0.0;
            }
        }
        outline->offset = Vec2{std::round(dx), std::round(dy)};
        _session.MoveSelection(dx, dy);
        SelectionChanged();
        return true;
    }
    if (_lassoInput.Busy())
    {
        const auto* captured = _lassoInput.CapturedContext(_lassoInput.Opening());
        auto* drawing        = std::get_if<DraftDrag>(&_drag);
        if (! captured)
            return true;
        if (captured->kind == LassoKind::Freehand && drawing)
            RecordLassoInputOwner(_lassoInput.Point(_lassoInput.Opening(), pixel, NextLassoSampleOrdinalOwner()));
        else if (captured->kind == LassoKind::Polygonal)
            RecordLassoInputOwner(_lassoInput.Cursor(_lassoInput.Opening(), pixel, NextLassoSampleOrdinalOwner()));
        else if (drawing)
        {
            if (! shift)
                drawing->constrainArmed = true;
            drawing->marqueePixel = pixel;
            RecordLassoInputOwner(_lassoInput.Marquee(_lassoInput.Opening(), pixel, drawing->constrainArmed && shift, false, NextLassoSampleOrdinalOwner()));
        }
        if (changed)
            SelectionChanged();
        return true;
    }
    const std::optional<LassoDraft>& draft = _session.PendingLasso();
    if (draft.has_value())
    {
        DraftDrag* drawing = std::get_if<DraftDrag>(&_drag);
        switch (draft->kind)
        {
            case LassoKind::Freehand:
                if (drawing != nullptr)
                {
                    _session.ExtendLasso(pixel);
                }
                break;
            case LassoKind::Polygonal: _session.MoveLassoCursor(pixel); break;
            case LassoKind::Rectangle:
            case LassoKind::Ellipse:
                if (drawing != nullptr)
                {
                    // Shift squares the box, except a Shift already held when the drag began (it chose Add) until it
                    // has been let go and pressed again.
                    if (! shift)
                    {
                        drawing->constrainArmed = true;
                    }
                    drawing->marqueePixel = pixel;
                    _session.DragMarquee(pixel, drawing->constrainArmed && shift, false);
                }
                break;
        }
        SelectionChanged();
        return true;
    }
    if (changed)
    {
        SelectionChanged();
    }
    return false;
}

void Application::SelectionRelease(Vec2 view) noexcept
{
    static_cast<void>(view);
    if (std::holds_alternative<PixelDrag>(_drag))
    {
        FinishPixelDrag();
        return;
    }
    if (const OutlineDrag* outline = std::get_if<OutlineDrag>(&_drag))
    {
        const OutlineDrag ended = *outline;
        const bool moved        = ended.offset.x != 0.0 || ended.offset.y != 0.0;
        _drag                   = PointerDrag{};
        if (moved)
        {
            (void)QueueSelectionMoveClose(false);
            SelectionChanged();
            return;
        }
        const auto wand = _tool == EditorTool::Wand
                              ? std::optional(HostWandLayerNewInput{
                                    ended.start, _session.wandSettings, _session.selectionAntialiased, SelectionMode::New, _session.CapturePanelWandOpening()})
                              : std::nullopt;
        if (CanQueueSelectionMoveClick(wand ? &wand.value() : nullptr) && (! wand || ! wand->settings.sampleAllLayers || wand->panelOpening))
        {
            (void)QueueSelectionMoveClick(wand);
            SelectionChanged();
            return;
        }
        _session.EndSelectionMove(); // Composite/coexisting routes keep their reference behavior until migration.
        if (_tool == EditorTool::Wand)
            RunMagicWand(ended.start, SelectionMode::New);
        else
        {
            _session.Deselect();
            SelectionChanged();
        }
        return;
    }
    if (_lassoInput.Busy())
    {
        const auto* captured = _lassoInput.CapturedContext(_lassoInput.Opening());
        if (captured && captured->kind != LassoKind::Polygonal)
            (void)QueueLassoFinishOwner(_session.selectionAntialiased);
        DropDrag<DraftDrag>();
        SelectionChanged();
        return;
    }
    const std::optional<LassoDraft>& draft = _session.PendingLasso();
    if (draft.has_value() && draft->kind != LassoKind::Polygonal)
    {
        _session.FinishLasso();
    }
    DropDrag<DraftDrag>();
    SelectionChanged();
}

void Application::EndSelectionInteraction(bool keepDraft) noexcept
{
    if (_polygonalPressInput.Busy())
    {
        if (! keepDraft)
            LosePolygonalPressOwner();
        DropDrag<DraftDrag>();
        SelectionChanged();
        return; // The original's acknowledgment alone clears its prepared writer; leave preserves the draft.
    }
    if (PolygonalInputOwner(_lassoInput.Opening()))
    {
        if (! keepDraft)
            CancelLassoInputOwner(_lassoInput.Opening(), HostOutcome::Cancelled);
        DropDrag<DraftDrag>();
        SelectionChanged();
        return; // Original completion/join alone may clear its prepared writer; pointer leave preserves it.
    }
    // Capture lost or a tool change: a polygonal outline survives a pointer leave, a drag does not.
    if (_lassoInput.Busy())
    {
        const auto* captured = _lassoInput.CapturedContext(_lassoInput.Opening());
        if (! captured || ! keepDraft || captured->kind != LassoKind::Polygonal)
            CancelLassoInputOwner(_lassoInput.Opening(), HostOutcome::Cancelled);
    }
    const std::optional<LassoDraft>& draft = _session.PendingLasso();
    if (draft.has_value() && (! keepDraft || draft->kind != LassoKind::Polygonal))
    {
        _session.CancelLasso();
    }
    if (_session.IsMovingSelection())
    {
        _session.EndSelectionMove();
    }
    if (_session.PendingPixelMove() != nullptr)
    {
        CancelPixelDrag();
    }
    if (std::holds_alternative<OutlineDrag>(_drag) || std::holds_alternative<DraftDrag>(_drag) || std::holds_alternative<PixelDrag>(_drag))
    {
        _drag = PointerDrag{};
    }
    SelectionChanged();
}

void Application::UpdateSelectionModifiers() noexcept
{
    if (! EditorToolIsSelection(_tool))
    {
        return;
    }
    const bool shift = KeyboardState::Held(VK_SHIFT);
    const bool alt   = KeyboardState::Held(VK_MENU);
    bool changed     = _session.UpdateHeldSelectionKeys(shift, alt);
    // A Marquee drag reshapes as Shift goes down or up, without waiting for the pointer to move.
    if (DraftDrag* drawing = std::get_if<DraftDrag>(&_drag); drawing != nullptr && drawing->marqueePixel.has_value())
    {
        if (! shift)
        {
            drawing->constrainArmed = true;
        }
        if (_lassoInput.Busy())
            RecordLassoInputOwner(_lassoInput.Marquee(
                _lassoInput.Opening(), drawing->marqueePixel.value(), drawing->constrainArmed && shift, false, NextLassoSampleOrdinalOwner()));
        else
            _session.DragMarquee(drawing->marqueePixel.value(), drawing->constrainArmed && shift, false);
        changed = true;
    }
    if (changed)
    {
        SelectionChanged();
    }
}

void Application::SelectionChanged() noexcept
{
    SyncChrome();
    InvalidateFrame();
}

void Application::RunMagicWand(Vec2 pixel, SelectionMode mode) noexcept
{
    if (mode > SelectionMode::Subtract)
    {
        ReportHostAdmission(ContinuationReceipt::Failure(E_INVALIDARG));
        return; // No source capture, readback or synchronous reference for an invalid physical mode.
    }
    if (auto panel = _session.CapturePanelWandOpening())
    {
        ReportHostAdmission(QueueHostInput(HostWandLayerNewInput{pixel, _session.wandSettings, _session.selectionAntialiased, mode, std::move(panel)}));
        return;
    }
#if defined(ENABLE_TESTS)
    if (_traceWandForTest)
        std::printf("WAND ROUTE point=%.3f,%.3f mode=%u all_layers=%d applicable_history=%d generation=%llu\n",
                    pixel.x,
                    pixel.y,
                    static_cast<unsigned int>(mode),
                    _session.wandSettings.sampleAllLayers,
                    _session.CanApplyHistoryRestore(_session.CaptureHistoryRestoreAuthority()),
                    static_cast<unsigned long long>(_session.Generation()));
#endif
    if (mode <= SelectionMode::Subtract && _session.CanApplyHistoryRestore(_session.CaptureHistoryRestoreAuthority()))
    {
        const auto receipt = _session.wandSettings.sampleAllLayers
                                 ? QueueHostInput(HostWandCompositeNewInput{pixel, _session.wandSettings, _session.selectionAntialiased, mode})
                                 : QueueHostInput(HostWandLayerNewInput{pixel, _session.wandSettings, _session.selectionAntialiased, mode});
#if defined(ENABLE_TESTS)
        if (_traceWandForTest)
            std::printf("WAND ADMISSION outcome=%u\n", static_cast<unsigned int>(receipt.Read().outcome));
#endif
        ReportHostAdmission(receipt);
        return;
    }
    std::optional<Raster> composite;
    if (_session.wandSettings.sampleAllLayers)
    {
        composite = WandComposite();
        if (! composite.has_value())
        {
            ShowError(IDS_ERROR_READBACK);
            return;
        }
    }
    const WandFailure failure = _session.MagicWand(pixel, mode, composite.has_value() ? &composite.value() : nullptr);
    if (failure != WandFailure::None)
    {
        ShowError(failure == WandFailure::TooDetailed ? IDS_ERROR_WAND_DETAILED : IDS_ERROR_WAND_MEMORY);
    }
    SelectionChanged();
}

std::optional<Raster> Application::WandComposite() noexcept
{
    // Every visible layer of the committed document flattened at document size: never a panel's preview or a
    // pending stroke on the canvas (RF-402), as the legacy sampleCompositeColor draws the document itself.
    if (! _session.Document().has_value())
    {
        return std::nullopt;
    }
    const std::optional<Raster> raster = ComposeDocumentReadback(_session.Document().value());
    if (! raster.has_value() || ! raster->HasStorage())
    {
        return std::nullopt;
    }
    return raster;
}

// ── Brush and Eraser ──────────────────────────────────────────────────────

void Application::OnBrushAction(BrushAction action, double value) noexcept
{
    if (PolygonalInputOwner(_lassoInput.Opening()) &&
        ((action == BrushAction::SetMaskPaint && _session.PendingGradient()) || (action == BrushAction::SetSmearMode && _session.HasPendingWarp())))
    {
        _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_STATUS_BUSY);
        return;
    }
    // Reached from inside a DxUi callback: chrome re-syncs on the next frame rather than re-entering Prepare.
    switch (action)
    {
        case BrushAction::SetMode: _session.brushMode = value >= 0.5 ? BrushToolMode::Erase : BrushToolMode::Paint; break;
        case BrushAction::SetSize:
            if (std::isfinite(value))
            {
                _session.brushSettings.diameter = std::clamp(std::round(value), 1.0, 2000.0);
            }
            break;
        case BrushAction::SetHardness:
            if (std::isfinite(value))
            {
                _session.brushSettings.hardness = std::clamp(value, 0.0, 100.0) / 100.0;
            }
            break;
        case BrushAction::SetOpacity:
            if (std::isfinite(value))
            {
                _session.brushSettings.opacity = std::clamp(value, 1.0, 100.0) / 100.0;
            }
            break;
        case BrushAction::SetMaskPaint:
            // A pending mask gradient takes its ends from the mask palette (legacy maskPaintWhite didSet, RF-205).
            _session.maskPaintWhite = value >= 0.5;
            _session.RefreshGradient();
            break;
        case BrushAction::OpenColor:
            if (_chrome)
            {
                _chrome->OpenColorPicker(PickerTarget::Foreground, _session.ForegroundColor());
            }
            break;
        case BrushAction::SetHealMode:
            _session.spotHealingMode = value >= 1.5   ? SpotHealingMode::ProximityMatch
                                       : value >= 0.5 ? SpotHealingMode::CreateTexture
                                                      : SpotHealingMode::ContentAware;
            break;
        case BrushAction::SetCloneAligned: _session.cloneSettings.aligned = value >= 0.5; break;
        case BrushAction::SetCloneSample: _session.cloneSettings.sampleAllLayers = value >= 0.5; break;
        case BrushAction::SetSmearMode:
            FinishWarpStroke();
            _session.smearMode = value >= 1.5 ? SmearMode::Smudge : value >= 0.5 ? SmearMode::Blur : SmearMode::Liquify;
            break;
    }
    SyncChrome();
    InvalidateFrame();
}

namespace
{
// The stroke preview a raster edit shows through: its grid, placement and the pixels it started from.
[[nodiscard]] CanvasRenderer::StrokePreview PreviewFor(const BrushStroke& stroke)
{
    CanvasRenderer::StrokePreview preview;
    preview.layerID      = stroke.LayerID();
    preview.mask         = stroke.IsMask();
    preview.width        = stroke.Width();
    preview.height       = stroke.Height();
    preview.transform    = stroke.PaintTransform();
    preview.fill         = stroke.FillValue();
    const Raster& source = stroke.SourceImage();
    if (source.HasStorage() && source.Width() == stroke.SourceRect().width && source.Height() == stroke.SourceRect().height)
    {
        preview.source  = source;
        preview.sourceX = stroke.SourceRect().x;
        preview.sourceY = stroke.SourceRect().y;
    }
    else if (source.HasStorage())
    {
        // A uniform mask stretched over the grid is its one value everywhere.
        std::uint8_t uniform = preview.fill;
        source.ReadRegion(0, 0, 1, 1, &uniform, source.Channels(), preview.fill);
        preview.fill = uniform;
    }
    return preview;
}
} // namespace

void Application::BeginBrushStroke(Vec2 view, UINT modifiers) noexcept
{
    BeginBrushStrokeAt(_viewport.DocumentFromView(view, DocumentSize()), modifiers, BrushKindFor());
}

void Application::BeginBrushStrokeAt(
    Vec2 pixel, unsigned int modifiers, BrushKind kind, const CanvasBrushContext* captured, const Raster* cloneComposite) noexcept
{
    if (! _session.Document().has_value() || _session.PendingBrush() != nullptr)
    {
        return;
    }
    // Clone is image-only. Refuse a mask before preparing graphics or a committed source.
    if (kind == BrushKind::Clone && _session.IsMaskSelected())
        return;
    const bool couldPaint = _session.CanPaint();
    if (kind == BrushKind::Clone && ! (captured && captured->cloneOffset) && ! _session.CloneStrokeOffset(pixel).has_value())
    {
        ShowError(IDS_ERROR_CLONE_SOURCE);
        return;
    }
    if (kind == BrushKind::Clone && ! cloneComposite)
    {
        // Every host Clone stroke requires its admitted source. A refused or unsupported input must
        // not fall through to owner layer sampling or synchronous composition/readback.
        _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_STATUS_BUSY);
        return;
    }
    // The stroke's coverage and its preview live on the current device.
    BindCompositionDevice();
    const auto begin = [this, kind, cloneComposite, captured](Vec2 point)
    {
        return captured ? _session.BeginBrush(point, kind, cloneComposite, captured->settings, captured->maskWhite, captured->cloneOffset)
                        : _session.BeginBrush(point, kind, cloneComposite);
    };
    bool begun = false;
    if ((modifiers & MK_SHIFT) != 0)
    {
        // Shift-click paints a straight line from the end of the last stroke on this layer or mask.
        const std::optional<Vec2> start = _session.ShiftLineStart();
        if (start.has_value())
        {
            begun = begin(start.value());
            if (begun)
            {
                _session.ContinueBrush(pixel);
            }
        }
    }
    if (! begun)
    {
        begun = begin(pixel);
    }
    const BrushStroke* stroke = _session.PendingBrush();
    if (! begun || stroke == nullptr)
    {
        // Spot Healing and Clone Stamp have nothing to do on a mask; anything else that could paint ran out of
        // budget.
        const bool maskRefusal = _session.IsMaskSelected() && (kind == BrushKind::Heal || kind == BrushKind::Clone);
        if (couldPaint && ! maskRefusal)
        {
            ShowError(IDS_ERROR_BRUSH_BUDGET);
        }
        return;
    }
    (void)_composition.BeginStroke(PreviewFor(*stroke));
    _previewSource.reset();
    _brushHover = pixel;
    PushPreviewTiles();
    SyncBrushCursor();
    if (kind == BrushKind::Clone)
    {
        // The source crosshair moves with this stroke. Hover updates do not run while the button is down.
        SyncToolOverlays();
    }
}

void Application::BeginPreparedBrushStrokeAt(Vec2 pixel, unsigned int modifiers) noexcept
{
    auto* stroke = _session.MutableBrush();
    if (! stroke || _session.PendingBrushOpening() != _canvasBrushSessionOpening)
        return;
    // Empty typed worker draft is already attached under current authority. The accepted press supplies
    // the first sample; opening never deposits density. Shift preserves the existing endpoint rule.
    const auto start = (modifiers & MK_SHIFT) != 0 ? _session.ShiftLineStart() : std::nullopt;
    (void)_composition.BeginStroke(PreviewFor(*stroke));
    _previewSource.reset();
    if (start)
        _session.ContinueBrush(start.value());
    if (_session.PendingBrush())
        _session.ContinueBrush(pixel);
    _brushHover = pixel;
    if (_session.PendingBrush())
        PushPreviewTiles();
    else
    {
        _composition.EndStroke();
        DocumentChanged();
    }
    SyncBrushCursor();
}

void Application::PushPreviewTiles() noexcept
{
    // A detached Warp retains its last immutable preview. Never infer settlement or walk another draft
    // while its original worker exclusively owns the mutable tiles.
    if (_session.HasPendingWarp() && ! _session.PendingWarp())
        return;
    if (! _composition.HasStroke())
    {
        InvalidateFrame();
        return;
    }
    std::vector<RasterTile> tiles;
    if (WarpStroke* warp = _session.MutableWarp(); warp != nullptr)
    {
        // The warp's document-size working copy reports the tiles its dabs changed.
        tiles = warp->TakeChangedTiles();
    }
    else
    {
        // A stroke, a pending gradient or lifted pixels: the tiles of the raster edit that changed since the last
        // push, or every touched tile when the working texture is (re)built.
        GradientEdit* gradient = _session.MutableGradient();
        PixelMove* move        = _session.MutablePixelMove();
        BrushStroke* raster    = _session.MutableBrush();
        if (raster == nullptr && gradient != nullptr && gradient->raster)
        {
            raster = gradient->raster.get();
        }
        if (raster == nullptr && move != nullptr && move->raster)
        {
            raster = move->raster.get();
        }
        if (raster == nullptr)
        {
            InvalidateFrame();
            return;
        }
        if (_composition.StrokeTextureMissing())
        {
            tiles = raster->Patches();
            static_cast<void>(raster->TakeChanged());
        }
        else
        {
            for (const std::size_t index : raster->TakeChanged())
            {
                const BrushStroke::Tile& tile = raster->Tiles()[index];
                tiles.push_back(RasterTile{tile.rect.x, tile.rect.y, tile.image});
            }
        }
    }
    if (! tiles.empty())
    {
        (void)_composition.UpdateStrokeTiles(tiles);
    }
    InvalidateFrame();
}

void Application::ContinueBrushStroke(Vec2 view) noexcept
{
    ContinueBrushStrokeAt(_viewport.DocumentFromView(view, DocumentSize()));
}

void Application::ContinueBrushStrokeAt(Vec2 pixel) noexcept
{
    if (_session.PendingBrush() == nullptr)
    {
        return;
    }
    _brushHover = pixel;
    _session.ContinueBrush(pixel);
    if (_session.PendingBrush() == nullptr)
    {
        // The stroke ran out of pixel budget or the engine failed: it is gone, and its preview with it, adopting
        // nothing.
        static_cast<void>(_session.TakeLastBrushCommit());
        DocumentChanged();
        ShowError(IDS_ERROR_BRUSH_BUDGET);
        return;
    }
    PushPreviewTiles();
    SyncBrushCursor();
    if (_tool == EditorTool::Clone)
    {
        SyncToolOverlays();
    }
}

void Application::FinishBrushStroke() noexcept
{
    BrushStroke* pending = _session.MutableBrush();
    if (pending == nullptr)
    {
        return;
    }
    // Spot Healing rewrites the tiles after the last preview update, so its result uploads on its own instead of
    // adopting the working texture, which still shows the wash.
    const bool healing = pending->Healing();
    if (! healing)
    {
        // Mouse-up settles the provisional tail into the final curve segment: those tiles reach the working texture
        // before it is adopted, so the canvas and an export show the curve the raster holds (RF-405). The session's
        // own flush then finds nothing left to settle.
        (void)pending->Flush();
        PushPreviewTiles();
    }
    _session.FinishBrush();
    const std::optional<BrushCommitInfo> commit = _session.TakeLastBrushCommit();
    if (healing)
    {
        _composition.EndStroke();
    }
    else
    {
        EndStrokePreview(commit);
    }
    DocumentChanged();
}

void Application::EndStrokePreview(const std::optional<BrushCommitInfo>& commit) noexcept
{
    // The working texture becomes the committed raster's texture only for the layer that raster was installed on
    // (RF-407); the composition also checks the target and the crop. Anything else uploads on its own.
    const Guid* owner = nullptr;
    if (commit.has_value() && _session.Document().has_value())
    {
        for (const ImageLayer& layer : _session.Document().value().layers)
        {
            const Raster* installed =
                commit->mask ? (layer.mask.has_value() ? &layer.mask->asset.image : nullptr) : (layer.asset.has_value() ? &layer.asset->image : nullptr);
            if (installed != nullptr && installed->Identity() == commit->image.Identity())
            {
                owner = &layer.id;
                break;
            }
        }
    }
    if (owner != nullptr)
    {
        _composition.EndStroke(&commit->image, commit->x, commit->y, owner);
    }
    else
    {
        _composition.EndStroke();
    }
    _previewSource.reset();
}

void Application::SyncStrokePreview() noexcept
{
    if (_pendingDisplayInitialized)
    {
        _pendingDisplay.RequestOwner(); // Also excludes a closed/zero-input opening from future frames.
        if ((_session.PendingGradient() && _session.PendingGradient()->deferred) || (_session.PendingPixelMove() && _session.PendingPixelMove()->deferred))
        {
            // Completed immutable metadata is consumed by the admitted recorder. No owner tile walk,
            // BeginStroke upload, TakeChanged or mutable CPU preview crosses this route.
            InvalidateFrame();
            return;
        }
    }
    // A pending gradient or lifted pixels show their raster; a new one (a new line, another layer or target) ends
    // the preview of the one before, adopting its texture only for its own commit, and begins afresh (RF-407).
    BrushStroke* raster = nullptr;
    std::shared_ptr<const BrushStroke> source;
    if (GradientEdit* gradient = _session.MutableGradient(); gradient != nullptr && gradient->raster)
    {
        raster = gradient->raster.get();
        source = gradient->raster;
    }
    else if (PixelMove* move = _session.MutablePixelMove(); move != nullptr && move->raster)
    {
        raster = move->raster.get();
        source = move->raster;
    }
    if (raster != nullptr)
    {
        if (_composition.HasStroke() && _previewSource.lock() != source)
        {
            EndStrokePreview(_session.TakeLastBrushCommit());
        }
        if (! _composition.HasStroke())
        {
            BindCompositionDevice();
            (void)_composition.BeginStroke(PreviewFor(*raster));
            _previewSource = source;
        }
        PushPreviewTiles();
        return;
    }
    // The one teardown: with no raster edit under way (a stroke or warp dropped or committed, a gradient applied,
    // cancelled or undone, pixels put down) the preview ends, adopting its texture only for the commit the session
    // just made on its own layer and target.
    if (_composition.HasStroke() && _session.PendingBrush() == nullptr && ! _session.HasPendingWarp())
    {
        EndStrokePreview(_session.TakeLastBrushCommit());
        InvalidateFrame();
    }
}

void Application::CancelBrushStroke() noexcept
{
    if (_session.PendingBrush() == nullptr)
    {
        return;
    }
    // The preview ends with the stroke and adopts nothing (SyncStrokePreview).
    _session.CancelBrush();
    static_cast<void>(_session.TakeLastBrushCommit());
    DocumentChanged();
}

void Application::SyncBrushCursor() noexcept
{
    if (! _chrome)
    {
        return;
    }
    std::optional<CanvasOverlay::BrushCursor> cursor;
    const bool pickingCloneSource = _tool == EditorTool::Clone && KeyboardState::Held(VK_MENU);
    if (EditorToolIsBrush(_tool) && _brushHover.has_value() && _session.Document().has_value() && ! pickingCloneSource)
    {
        const Vec2 view = _viewport.ViewFromDocument(_brushHover.value(), DocumentSize());
        CanvasOverlay::BrushCursor circle;
        circle.center   = D2D1::Point2F(static_cast<float>(view.x), static_cast<float>(view.y));
        circle.radius   = static_cast<float>(_session.brushSettings.diameter * _viewport.ViewScale() / 2.0);
        circle.hardness = static_cast<float>(_session.brushSettings.hardness);
        cursor          = circle;
    }
    _chrome->SetBrushCursor(cursor);
    InvalidateFrame();
}

#if defined(ENABLE_TESTS)
namespace
{
// Benchmark lines go to stdout when the parent redirected it (and always to the debugger).
void BenchmarkReport(const std::wstring& text) noexcept
{
    OutputDebugStringW(text.c_str());
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (output == nullptr || output == INVALID_HANDLE_VALUE)
    {
        return;
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0)
    {
        return;
    }
    std::string utf8(static_cast<size_t>(size), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), utf8.data(), size, nullptr, nullptr) != size)
    {
        return;
    }
    DWORD written = 0;
    (void)WriteFile(output, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
}
} // namespace

int Application::RunBenchmark() noexcept
{
    if (_bench == L"layer-rows" || _bench == L"layer-rows-smoke")
    {
        return RunLayerRowsBenchmark();
    }
    if (_bench == L"ui" || _bench == L"ui45" || _bench == L"ui100" || _bench == L"ui-smoke" || _bench == L"ui-size-prepared" ||
        _bench == L"ui-size-prepared45" || _bench == L"ui-size-prepared100" || _bench == L"ui-size-prepared-smoke" || _bench == L"ui-sampler" ||
        _bench == L"ui-sampler45" || _bench == L"ui-sampler100" || _bench == L"ui-sampler-smoke" || _bench == L"ui-prepared" || _bench == L"ui-prepared45" ||
        _bench == L"ui-prepared100" || _bench == L"ui-prepared-smoke" || IsUiCancellationBenchmark(_bench))
    {
        return RunUiBenchmark();
    }
    if (_bench == L"kernels")
    {
        return RunKernelBenchmark();
    }
    if (_bench == L"kernels45")
    {
        return RunKernelBenchmark(8192, 5464, 10);
    }
    if (_bench == L"kernels-smoke")
    {
        return RunKernelBenchmark(32, 24, 2) == 0 ? RunBufferBenchmark(32, 24, 2) : 1;
    }
    if (_bench == L"buffers" || _bench == L"buffers45")
    {
        return _bench == L"buffers" ? RunBufferBenchmark(3840, 2160, 10) : RunBufferBenchmark(8192, 5464, 10);
    }
    if (_bench != L"brush")
    {
        return 2;
    }
    _quietUi       = true;
    _prompts       = &QuietPrompts();
    _screenshotDpi = 0;
    _renderer.SetLayoutDpi(0);
    if (FAILED(RegisterWindowClass()) || FAILED(CreateMainWindow(false)))
    {
        return 2;
    }
    if (FAILED(InitializeRenderer()) || FAILED(InitializeChrome()) || FAILED(InitializeDocument()))
    {
        return 5;
    }
    BindCompositionDevice();
    SyncChrome();
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    const auto now = [&]
    {
        LARGE_INTEGER counter{};
        QueryPerformanceCounter(&counter);
        return static_cast<double>(counter.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart);
    };
    std::wstring report =
        std::format(L"BRUSH BENCH device={} engine={}\n", _renderer.IsWarp() ? L"WARP" : L"hardware", _brushEngine.Ready() ? L"compute" : L"cpu");
    // The legacy scenario: 4000 x 4000, 40 and 800 px soft white strokes of 120 updates 40 px apart, blank and
    // opaque layers, two passes each; times include the frame that shows each update.
    for (const double diameter : {40.0, 800.0})
    {
        for (const bool opaque : {false, true})
        {
            _session.CreateDocument(4000, 4000, false);
            if (opaque)
            {
                InsertPaintedLayer(_session, L"Opaque 4K", 4000, 4000, Vec2{0, 0}, 0.0, 0xFF000000u);
            }
            else
            {
                _session.AddBlankLayer();
            }
            _session.history.MarkSaved();
            _viewport.followsFit   = true;
            _session.brushSettings = BrushSettings{diameter, 0, 1, 1, 1, 1};
            OnTool(EditorTool::Brush);
            DocumentChanged();
            (void)_renderer.Render(_chrome.get(), &_composition, &_viewport, _session.DisplayDocument());
            // `update` is the pointer update alone (curve, kernel dispatch and readback, tile composition, tile
            // upload); `frame` adds the composition, blit and Present that show it. Presenting paces the GPU queue
            // at the display's refresh and the preview readback waits behind it, so two more passes run the updates
            // without a frame in between (`alone`): the brush's own cost.
            std::vector<double> updates;
            std::vector<double> frames;
            std::vector<double> alone;
            for (int pass = 0; pass < 4; ++pass)
            {
                const bool presented = pass < 2;
                const double start   = now();
                BeginBrushStroke(_viewport.ViewFromDocument(Vec2{700, 3200}, DocumentSize()), 0);
                for (int i = 1; i <= 120; ++i)
                {
                    const double t   = now();
                    const Vec2 point = i <= 60 ? Vec2{700.0, 3200.0 - i * 40.0} : Vec2{700.0 + (i - 60) * 40.0, 800.0};
                    ContinueBrushStroke(_viewport.ViewFromDocument(point, DocumentSize()));
                    if (! presented)
                    {
                        alone.push_back(now() - t);
                        continue;
                    }
                    updates.push_back(now() - t);
                    (void)_renderer.Render(_chrome.get(), &_composition, &_viewport, _session.DisplayDocument());
                    frames.push_back(now() - t);
                }
                const double end = now();
                FinishBrushStroke();
                const double committedAt = now();
                (void)_renderer.Render(_chrome.get(), &_composition, &_viewport, _session.DisplayDocument());
                const bool committed = _session.history.UndoName() == L"Brush Stroke";
                report += std::format(L"BRUSH BENCH diameter={} opaque={} pass={} presented={} draw={:.1f}ms "
                                      L"commit={:.1f}ms mouseUp={:.1f}ms committed={}\n",
                                      static_cast<int>(diameter),
                                      opaque ? L"true" : L"false",
                                      pass,
                                      presented ? L"true" : L"false",
                                      end - start,
                                      committedAt - end,
                                      now() - end,
                                      committed ? L"true" : L"false");
            }
            const auto stats = [](std::vector<double>& samples)
            {
                std::sort(samples.begin(), samples.end());
                return std::format(L"median={:.2f} p95={:.2f} max={:.2f}ms",
                                   samples[samples.size() / 2],
                                   samples[static_cast<std::size_t>(static_cast<double>(samples.size()) * 0.95)],
                                   samples.back());
            };
            report += std::format(L"BRUSH BENCH diameter={} opaque={} update {} frame {} alone {}\n",
                                  static_cast<int>(diameter),
                                  opaque ? L"true" : L"false",
                                  stats(updates),
                                  stats(frames),
                                  stats(alone));
        }
    }
    BenchmarkReport(report);
    CloseMainWindow();
    return 0;
}
#endif

// ── Retouch tools (C11) ───────────────────────────────────────────────────

// Shift constrains a gradient line to 45° steps around the other end, as in Photoshop.
Vec2 Application::SnappedGradientPoint(Vec2 point, Vec2 anchor) noexcept
{
    const double dx     = point.x - anchor.x;
    const double dy     = point.y - anchor.y;
    const double length = std::hypot(dx, dy);
    const double step   = 3.14159265358979323846 / 4.0;
    const double angle  = std::round(std::atan2(dy, dx) / step) * step;
    return Vec2{anchor.x + std::cos(angle) * length, anchor.y + std::sin(angle) * length};
}

BrushKind Application::BrushKindFor() const noexcept
{
    switch (_tool)
    {
        case EditorTool::Eraser: return BrushKind::Erase;
        case EditorTool::Heal: return BrushKind::Heal;
        case EditorTool::Clone: return BrushKind::Clone;
        case EditorTool::Smear: return BrushKind::Blur;
        case ::EditorTool::Brush:
        case ::EditorTool::Count:
        case ::EditorTool::Crop:
        case ::EditorTool::Eyedropper:
        case ::EditorTool::Gradient:
        case ::EditorTool::Hand:
        case ::EditorTool::Lasso:
        case ::EditorTool::Marquee:
        case ::EditorTool::Move:
        case ::EditorTool::Shape:
        case ::EditorTool::Wand:
        case ::EditorTool::Zoom:
        default: return _session.brushMode == BrushToolMode::Erase ? BrushKind::Erase : BrushKind::Paint;
    }
}

bool Application::WarpsWithSmear() const noexcept
{
    return _tool == EditorTool::Smear && _session.smearMode != SmearMode::Blur;
}

void Application::BeginWarpStroke(Vec2 view) noexcept
{
    if (! _session.Document().has_value() || _session.HasPendingWarp() || _session.PendingBrush() != nullptr)
    {
        return;
    }
    BindCompositionDevice();
    const Vec2 pixel = _viewport.DocumentFromView(view, DocumentSize());
    if (_session.IsMaskSelected() && _session.CanPaint())
    {
        ShowError(IDS_ERROR_SMEAR_MASK);
        return;
    }
    if (! _session.BeginWarp(pixel))
    {
        return;
    }
    WarpStroke* warp        = _session.MutableWarp();
    const ImageLayer* layer = _session.ActiveLayer();
    if (warp == nullptr || layer == nullptr)
    {
        _session.CancelWarp();
        return;
    }
    // The working copy is document-sized: it shows placed over the whole canvas in the layer's stead.
    CanvasRenderer::StrokePreview preview;
    preview.layerID          = layer->id;
    preview.mask             = false;
    preview.width            = warp->Width();
    preview.height           = warp->Height();
    preview.transform.origin = Vec2{0, 0};
    preview.transform.size   = Vec2{static_cast<double>(warp->Width()), static_cast<double>(warp->Height())};
    preview.source           = warp->Image();
    preview.sourceX          = 0;
    preview.sourceY          = 0;
    preview.fill             = 0;
    (void)_composition.BeginStroke(preview);
    _previewSource.reset();
    _brushHover = pixel;
    PushPreviewTiles();
    SyncBrushCursor();
}

void Application::ContinueWarpStroke(Vec2 view) noexcept
{
    if (_session.PendingWarp() == nullptr)
    {
        return;
    }
    const Vec2 pixel = _viewport.DocumentFromView(view, DocumentSize());
    _brushHover      = pixel;
    _session.ContinueWarp(pixel);
    PushPreviewTiles();
    SyncBrushCursor();
}

void Application::FinishWarpStroke() noexcept
{
    const auto* captured = _canvasBrushInput.CapturedContext(_canvasBrushInput.Opening());
    if (_asyncWarpLiveEnabled && captured && captured->tool == EditorTool::Smear && captured->smear != SmearMode::Blur)
    {
        SealCanvasBrushForBoundary();
        return;
    }
    if (_session.PendingWarp() == nullptr)
    {
        return;
    }
    _session.FinishWarp();
    // The working copy sat on the document grid, not the layer's: the committed raster uploads on its own and the
    // preview ends without adopting it (SyncStrokePreview).
    static_cast<void>(_session.TakeLastBrushCommit());
    DocumentChanged();
}

void Application::CancelWarpStroke() noexcept
{
    const auto* captured = _canvasBrushInput.CapturedContext(_canvasBrushInput.Opening());
    if (_asyncWarpLiveEnabled && captured && captured->tool == EditorTool::Smear && captured->smear != SmearMode::Blur)
    {
        (void)CancelCanvasBrush(false);
        return;
    }
    if (_session.PendingWarp() == nullptr)
    {
        return;
    }
    _session.CancelWarp();
    static_cast<void>(_session.TakeLastBrushCommit());
    DocumentChanged();
}

void Application::OnGradientAction(GradientAction action, double value) noexcept
{
    if (! _hostExecuting && (_historyWork.Busy() || _activeHostRequest || _hostRequests.Size()))
    {
        _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_STATUS_BUSY);
        return;
    }
    switch (action)
    {
        case GradientAction::SetShape: _session.gradientSettings.shape = value >= 0.5 ? GradientShape::Radial : GradientShape::Linear; break;
        case GradientAction::SetStyle:
            _session.gradientSettings.style = value >= 0.5 ? GradientStyle::ForegroundToTransparent : GradientStyle::ForegroundToBackground;
            break;
        case GradientAction::SetReversed: _session.gradientSettings.reversed = value >= 0.5; break;
        case GradientAction::SetOpacity:
            if (std::isfinite(value))
            {
                _session.gradientSettings.opacity = std::clamp(value, 1.0, 100.0) / 100.0;
            }
            break;
        case GradientAction::Cancel: CancelGradient(); return;
        case GradientAction::Apply: CommitGradient(); return;
        case GradientAction::OpenColor:
            if (_chrome)
            {
                _chrome->OpenColorPicker(PickerTarget::Foreground, _session.ForegroundColor());
            }
            break;
    }
    _session.RefreshGradient();
    SyncChrome();
    InvalidateFrame();
}

void Application::BeginGradientDrag(Vec2 view) noexcept
{
    if (! _session.Document().has_value())
    {
        return;
    }
    BindCompositionDevice();
    const GradientEdit* pending = _session.PendingGradient();
    if (pending != nullptr && pending->HasLine())
    {
        // A press near an end of the pending line drags that end.
        const double reach = _viewport.DipToView(10.0);
        const Vec2 start   = _viewport.ViewFromDocument(pending->start, DocumentSize());
        const Vec2 end     = _viewport.ViewFromDocument(pending->end, DocumentSize());
        if (std::hypot(view.x - end.x, view.y - end.y) <= reach)
        {
            _drag = GradientDrag{1};
            return;
        }
        if (std::hypot(view.x - start.x, view.y - start.y) <= reach)
        {
            _drag = GradientDrag{0};
            return;
        }
    }
    if (! _session.BeginDeferredGradient(_viewport.DocumentFromView(view, DocumentSize())))
    {
        return;
    }
    _drag = GradientDrag{1};
    RefreshGradientJobs();
    SyncStrokePreview();
    SyncToolOverlays();
}

void Application::DragGradient(Vec2 view, UINT modifiers) noexcept
{
    const GradientEdit* pending = _session.PendingGradient();
    const GradientDrag* drag    = std::get_if<GradientDrag>(&_drag);
    if (drag == nullptr || pending == nullptr)
    {
        return;
    }
    const int handle = drag->handle;
    Vec2 pixel       = _viewport.DocumentFromView(view, DocumentSize());
    if ((modifiers & MK_SHIFT) != 0)
    {
        pixel = SnappedGradientPoint(pixel, handle == 0 ? pending->end : pending->start);
    }
    if (handle == 0)
    {
        _session.MoveGradient(pixel, std::nullopt);
    }
    else
    {
        _session.MoveGradient(std::nullopt, pixel);
    }
    RefreshGradientJobs();
    SyncStrokePreview();
    SyncToolOverlays();
}

void Application::EndGradientDrag() noexcept
{
    DropDrag<GradientDrag>();
    _session.EndGradientDrag();
    SyncChrome();
    InvalidateFrame();
}

void Application::CommitGradient() noexcept
{
    if (_session.PendingGradient() == nullptr)
    {
        return;
    }
    DropDrag<GradientDrag>();
    if (const auto* pending = _session.PendingGradient(); pending->deferred)
    {
        // Apply/Enter is an owned event. Dependent selected actions arrive only after GradientSettle, so an
        // unresolved opening here is never permission to run a synchronous kernel or continue a mutation.
        if (! _hostExecuting)
            ReportHostAdmission(QueueHostInput(HostGradientApplyInput{pending->opening}));
        else
            _hostExecutionError = E_UNEXPECTED;
        return;
    }
    // Direct session fixtures retain the existing inline oracle path.
    _session.CommitGradient();
    DocumentChanged();
}

void Application::CancelGradient() noexcept
{
    CancelGradientJobs();
    if (_gradientCommitTicket)
        CancelHostContinuations();
    if (_session.PendingGradient() == nullptr)
    {
        return;
    }
    DropDrag<GradientDrag>();
    _session.CancelGradient();
    static_cast<void>(_session.TakeLastBrushCommit()); // a dropped line adopts nothing
    DocumentChanged();
}

// ── Rendering, viewport and frame loop self-test (review fixes WP4) ──────────

#if defined(ENABLE_TESTS)
int Application::RunRenderingSelfTest() noexcept
{
    if (! _chrome || ! _window)
    {
        SelfTestFailure(L"The rendering self-test needs the chrome and the window.\n");
        return 5;
    }
    unsigned renderingFixture  = 0;
    unsigned renderingReadback = 0;
    unsigned renderingFrame    = 0;
    const auto fresh           = [&](int width, int height)
    {
        ++renderingFixture;
        std::printf("BEGIN rendering.fixture=%u size=%dx%d\n", renderingFixture, width, height);
        (void)SettleInteractions(false); // Reference rendering fixture replaces the document immediately.
        _session.CreateDocument(width, height, false);
        _session.history.MarkSaved();
        _viewport.followsFit = true;
        DocumentChanged();
        std::printf("END rendering.fixture=%u\n", renderingFixture);
    };
    const auto readCanvas = [&](int x, int y, std::array<int, 4>& out) -> bool
    {
        std::vector<std::uint8_t> bgra;
        UINT width  = 0;
        UINT height = 0;
        ++renderingReadback;
        std::printf("BEGIN rendering.readback=%u\n", renderingReadback);
        const HRESULT readback = _composition.Readback(bgra, width, height);
        std::printf("END rendering.readback=%u result=%08x\n", renderingReadback, static_cast<unsigned>(readback));
        if (FAILED(readback) || x < 0 || y < 0 || static_cast<UINT>(x) >= width || static_cast<UINT>(y) >= height)
        {
            return false;
        }
        const std::size_t index = (static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x)) * 4u;
        out                     = {bgra[index], bgra[index + 1], bgra[index + 2], bgra[index + 3]};
        return true;
    };
    const auto rasterPixel = [](const Raster& raster, int x, int y) -> std::array<int, 4>
    {
        std::array<std::uint8_t, 4> pixel{};
        raster.ReadRegion(x, y, 1, 1, pixel.data(), 4, 0);
        return {pixel[0], pixel[1], pixel[2], pixel[3]};
    };
    const auto frame = [&]()
    {
        ++renderingFrame;
        std::printf("BEGIN rendering.frame=%u\n", renderingFrame);
        InvalidateFrame();
        RenderFrame();
        std::printf("END rendering.frame=%u\n", renderingFrame);
    };

    // Zoom is device pixels per document pixel (RF-403): Actual Pixels draws the document 1:1 on this display.
    fresh(400, 300);
    OnTool(EditorTool::Move);
    const CanvasHole hole = _chrome->HolePixels();
    OnCommand(ChromeHost::kCommandZoomActual);
    const Vec2 size    = DocumentSize();
    const double drawn = _viewport.ViewFromDocument(Vec2{400, 0}, size).x - _viewport.ViewFromDocument(Vec2{0, 0}, size).x;
    const Vec2 origin  = _viewport.DocumentRectOrigin(size);
    if (_viewport.zoom != 1.0 || std::fabs(drawn - 400.0) > 1e-6 || origin.x != std::round(origin.x) || origin.y != std::round(origin.y))
    {
        SelfTestFailure(L"Actual Pixels did not draw one device pixel per document pixel on whole pixels.\n");
        return 5;
    }
    // Wheel zoom follows the delta (RF-404): ten 12-unit deltas of a precision touchpad zoom as far as one notch,
    // and a zero delta does nothing.
    const auto wheel = [&](int delta)
    {
        POINT screen{static_cast<LONG>(hole.left + hole.width / 2.0f), static_cast<LONG>(hole.top + hole.height / 2.0f)};
        (void)ClientToScreen(_window.get(), &screen);
        OnPointer(WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(static_cast<short>(delta))), MAKELPARAM(screen.x, screen.y));
    };
    const double beforeWheel = _viewport.zoom;
    for (int step = 0; step < 10; ++step)
    {
        wheel(12);
    }
    const double afterPartials = _viewport.zoom;
    wheel(0);
    if (std::fabs(afterPartials - beforeWheel * 1.1) > 1e-9 || _viewport.zoom != afterPartials)
    {
        SelfTestFailure(L"Wheel zoom did not follow the wheel delta.\n");
        return 5;
    }
    // The Zoom tool zooms by the drag's distance (doubling per 100 DIP right), however many moves report it, and a
    // click zooms in twice (RF-404).
    OnTool(EditorTool::Zoom);
    const int pressX        = static_cast<int>(hole.left + hole.width / 2.0f);
    const int pressY        = static_cast<int>(hole.top + hole.height / 2.0f);
    const int dragPixels    = static_cast<int>(std::lround(_viewport.DipToView(100.0)));
    const double beforeDrag = _viewport.zoom;
    OnPointer(WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(pressX, pressY));
    for (int step = 1; step <= 8; ++step)
    {
        OnPointer(WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(pressX + dragPixels * step / 8, pressY));
    }
    OnPointer(WM_LBUTTONUP, 0, MAKELPARAM(pressX + dragPixels, pressY));
    const double expectedDrag = beforeDrag * CanvasViewport::DragZoomFactor(static_cast<double>(dragPixels) / _viewport.DipToView(1.0));
    if (std::fabs(_viewport.zoom - expectedDrag) > 1e-9 || _viewport.zoom < beforeDrag * 1.9)
    {
        SelfTestFailure(L"The Zoom tool's drag did not zoom by its distance.\n");
        return 5;
    }
    const double beforeClick = _viewport.zoom;
    OnPointer(WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(pressX, pressY));
    OnPointer(WM_LBUTTONUP, 0, MAKELPARAM(pressX, pressY));
    if (std::fabs(_viewport.zoom - _viewport.ClampZoom(beforeClick * 2.0)) > 1e-9)
    {
        SelfTestFailure(L"A Zoom tool click did not zoom in twice.\n");
        return 5;
    }
    OnTool(EditorTool::Move);
    _viewport.followsFit = true;
    SyncChrome();

    // The renderer rebuilds a failed device and draws on the new device while keeping the window (RF-401).
    struct DeviceRecoveryCase
    {
        Renderer::Stage stage;
        HRESULT result;
        const wchar_t* name;
    };
    const std::array<DeviceRecoveryCase, 6> recoveryCases{{
        {Renderer::Stage::ChromePrepare, DXGI_ERROR_DEVICE_REMOVED, L"chrome Prepare"},
        {Renderer::Stage::Compose, DXGI_ERROR_DEVICE_REMOVED, L"the composition"},
        {Renderer::Stage::Blit, DXGI_ERROR_DEVICE_REMOVED, L"the blit"},
        {Renderer::Stage::ChromeComposite, DXGI_ERROR_DEVICE_REMOVED, L"chrome Composite"},
        {Renderer::Stage::Present, DXGI_ERROR_DEVICE_REMOVED, L"Present"},
        {Renderer::Stage::Present, DXGI_ERROR_DEVICE_HUNG, L"Present"},
    }};
    // Keep an old accessibility client and a held rail button across the first device loss.
    // The old provider must become stale, the held button cannot commit, and the next paint publishes a fresh root.
    frame();
    wil::com_ptr_nothrow<IRawElementProviderFragmentRoot> oldProvider;
    oldProvider            = _chrome->AccessibilityRoot();
    const auto brushBounds = _chrome->ToolButtonBoundsDip(EditorTool::Brush);
    const float pressScale = ChromeDpi() / 96.0f;
    DxUi::PointerEvent held{.action  = DxUi::PointerAction::Down,
                            .xPixels = (brushBounds.left + brushBounds.right) * 0.5f * pressScale,
                            .yPixels = (brushBounds.top + brushBounds.bottom) * 0.5f * pressScale};
    if (! oldProvider || ! _chrome->DispatchPointer(held))
    {
        SelfTestFailure(L"Device-loss fixture could not retain a provider and begin a rail press.\n");
        return 5;
    }
    _chrome->SetJobProgress(true, 37);
    for (const auto& [stage, result, name] : recoveryCases)
    {
        std::printf("BEGIN rendering.device-recovery stage=%u result=%#010x\n", static_cast<unsigned>(stage), static_cast<unsigned>(result));
        const std::uint64_t generation = _renderer.DeviceGeneration();
        _renderer.FailNextStageForTest(stage, result);
        frame();
        if (! _window || FAILED(_frameLoopFailure) || _failedFrames != 0 || _frameInvalidated || _renderer.DeviceGeneration() != generation + 1 ||
            _composition.Device() != _renderer.Device() || _boundDeviceGeneration != _renderer.DeviceGeneration() || ! _brushEngine.Ready() ||
            _composition.CanvasSurfaceBytes() == 0)
        {
            const std::wstring message = std::format(L"Device failure {:#010x} during {} did not recover (failed frames {}, last failure {:#010x} "
                                                     L"at stage {}, generation {} -> {}, bound {}, brush {}, surfaces {}).\n",
                                                     static_cast<std::uint32_t>(result),
                                                     name,
                                                     _failedFrames,
                                                     static_cast<std::uint32_t>(_lastFrameFailure),
                                                     static_cast<int>(_renderer.FailedStage()),
                                                     generation,
                                                     _renderer.DeviceGeneration(),
                                                     _composition.Device() == _renderer.Device(),
                                                     _brushEngine.Ready(),
                                                     _composition.CanvasSurfaceBytes());
            SelfTestFailure(message.c_str());
            return 5;
        }
        if (stage == Renderer::Stage::ChromePrepare)
        {
            wil::com_ptr_nothrow<IRawElementProviderFragment> staleFocus;
            auto* freshRoot = _chrome->AccessibilityRoot();
            held.action     = DxUi::PointerAction::Up;
            (void)_chrome->DispatchPointer(held);
            if (oldProvider->GetFocus(staleFocus.put()) != UIA_E_ELEMENTNOTAVAILABLE || staleFocus || ! freshRoot || freshRoot == oldProvider.get() ||
                _tool != EditorTool::Move || ! _chrome->JobProgressVisible())
            {
                SelfTestFailure(
                    L"Device replacement retained a stale provider or rail press instead of renewing accessibility and applying deferred progress.\n");
                return 5;
            }
            oldProvider.reset();
            _chrome->SetJobProgress(false, std::nullopt);
        }
    }
    // DxUi API revision 4: chrome Prepare's E_ABORT is a frame a callback superseded, not a failure. The retired frame
    // never reaches Present, the host draws once more on the same device at once, and nothing counts as failed.
    {
        const std::uint64_t generation = _renderer.DeviceGeneration();
        const std::uint64_t attempts   = _renderer.PresentAttemptCount();
        _renderer.FailNextStageForTest(Renderer::Stage::ChromePrepare, E_ABORT);
        frame();
        if (! _window || FAILED(_frameLoopFailure) || _failedFrames != 0 || _frameInvalidated || _renderer.DeviceGeneration() != generation ||
            _renderer.PresentAttemptCount() != attempts + 1)
        {
            const std::wstring message = std::format(L"A superseded chrome frame was not drawn again once (failed frames {}, last failure {:#010x}, "
                                                     L"generation {} -> {}, present attempts {} -> {}).\n",
                                                     _failedFrames,
                                                     static_cast<std::uint32_t>(_lastFrameFailure),
                                                     generation,
                                                     _renderer.DeviceGeneration(),
                                                     attempts,
                                                     _renderer.PresentAttemptCount());
            SelfTestFailure(message.c_str());
            return 5;
        }
    }
    // ChromeHost::Detach nulls every control pointer DxUi's own Detach frees (the tree is gone once _view.Detach()
    // returns): a card-open query must read that as closed, not read freed memory (RF-905 follow-up; ASan catches
    // the unfixed read as heap-use-after-free).
    {
        _chrome->Detach();
        const bool allClosedWhileDetached = ! _chrome->NoticeOpen() && ! _chrome->ShortcutsOpen() && ! _chrome->MoreToolsOpen() &&
                                            ! _chrome->ColorPickerOpen() && ! _chrome->AdjustPanelOpen() && ! _chrome->RenameCardOpen() &&
                                            ! _chrome->SizeCardOpen();
        const HRESULT reattached          = _chrome->Attach(_renderer.Device(), this, &Application::RequestFrameThunk);
        SyncChrome();
        InvalidateFrame();
        if (! allClosedWhileDetached || FAILED(reattached))
        {
            SelfTestFailure(std::format(L"A detached chrome did not read every card as closed, or did not "
                                        L"reattach (closed {}, reattached {:#010x}).\n",
                                        allClosedWhileDetached,
                                        static_cast<std::uint32_t>(reattached))
                                .c_str());
            return 5;
        }
    }
    // A canvas that cannot be drawn leaves the chrome working and says so once; the next frame draws it again.
    const int noticesBefore = _canvasFailureNotices;
    _renderer.FailNextStageForTest(Renderer::Stage::Compose, E_OUTOFMEMORY);
    frame();
    if (! _window || FAILED(_frameLoopFailure) || _failedFrames != 0 || _renderer.CanvasFailure() != E_OUTOFMEMORY ||
        _canvasFailureNotices != noticesBefore + 1)
    {
        SelfTestFailure(L"A canvas that could not be drawn stopped the frame or closed the window.\n");
        return 5;
    }
    frame();
    if (FAILED(_renderer.CanvasFailure()) || _canvasFailureShown || _composition.CanvasSurfaceBytes() == 0)
    {
        SelfTestFailure(L"The canvas did not draw again after a failed frame.\n");
        return 5;
    }

    // Documents and layers larger than the device's textures draw through a proxy, and read back at full
    // resolution (Decision D1).
    fresh(17000, 300);
    InsertPaintedLayer(_session, L"Left", 8500, 300, Vec2{0, 0}, 0.0, 0xFFFF0000u);
    InsertPaintedLayer(_session, L"Right", 8500, 300, Vec2{8500, 0}, 0.0, 0xFF0000FFu);
    DocumentChanged();
    frame();
    if (! _window || FAILED(_frameLoopFailure) || _failedFrames != 0 || FAILED(_renderer.CanvasFailure()) || _composition.CanvasScale() != 2 ||
        _composition.CanvasSurfaceBytes() == 0)
    {
        SelfTestFailure(L"A document wider than the device's textures did not draw through its proxy.\n");
        return 5;
    }
    {
        const std::optional<Raster> flat = WandComposite();
        if (! flat.has_value() || flat->Width() != 17000 || flat->Height() != 300 ||
            rasterPixel(flat.value(), 8499, 150) != std::array<int, 4>{0, 0, 255, 255} ||
            rasterPixel(flat.value(), 8500, 150) != std::array<int, 4>{255, 0, 0, 255})
        {
            SelfTestFailure(L"A document wider than the device's textures did not read back at full resolution.\n");
            return 5;
        }
    }
    InsertPaintedLayer(_session, L"Panorama", 17000, 300, Vec2{0, 0}, 0.0, 0xFF00FF00u);
    DocumentChanged();
    frame();
    {
        const std::optional<Raster> flat = WandComposite();
        if (_failedFrames != 0 || FAILED(_renderer.CanvasFailure()) || ! flat.has_value() ||
            rasterPixel(flat.value(), 16999, 299) != std::array<int, 4>{0, 255, 0, 255})
        {
            SelfTestFailure(L"A layer wider than the device's textures did not draw or read back.\n");
            return 5;
        }
    }

    // A readback composes the document itself, never the stroke preview on the canvas (RF-402).
    fresh(200, 150);
    InsertPaintedLayer(_session, L"White", 200, 150, Vec2{0, 0}, 0.0, 0xFFFFFFFFu);
    DocumentChanged();
    OnTool(EditorTool::Brush);
    _session.brushMode     = BrushToolMode::Paint;
    _session.brushSettings = BrushSettings{20, 1, 1, 0, 0, 1};
    _viewport.SetZoom(1.0, _viewport.Center(), DocumentSize());
    SyncChrome();
    BeginBrushStroke(_viewport.ViewFromDocument(Vec2{40, 75}, DocumentSize()), 0);
    ContinueBrushStroke(_viewport.ViewFromDocument(Vec2{160, 75}, DocumentSize()));
    frame();
    {
        std::array<int, 4> shown{};
        const bool read                       = readCanvas(100, 75, shown);
        const std::optional<Raster> composite = WandComposite();
        const std::array<int, 4> flat         = composite.has_value() ? rasterPixel(composite.value(), 100, 75) : std::array<int, 4>{-1, -1, -1, -1};
        if (! read || shown[2] < 250 || shown[1] > 5 || flat != std::array<int, 4>{255, 255, 255, 255})
        {
            const std::wstring message = std::format(L"The flattened composite read the stroke preview instead of the document (shown {} {} {} {}, "
                                                     L"flattened {} {} {} {}).\n",
                                                     shown[0],
                                                     shown[1],
                                                     shown[2],
                                                     shown[3],
                                                     flat[0],
                                                     flat[1],
                                                     flat[2],
                                                     flat[3]);
            SelfTestFailure(message.c_str());
            return 5;
        }
        frame();
        if (! readCanvas(100, 75, shown) || shown[2] < 250 || shown[1] > 5)
        {
            SelfTestFailure(L"The canvas did not show the stroke preview again after a readback.\n");
            return 5;
        }
    }
    CancelBrushStroke();

    // Mouse-up uploads the final curve segment before the working texture is adopted (RF-405): the canvas drawn from
    // the adopted texture equals the committed raster.
    fresh(400, 300);
    _session.AddBlankLayer();
    DocumentChanged();
    OnTool(EditorTool::Brush);
    _session.brushSettings = BrushSettings{12, 1, 1, 0, 0, 1};
    _viewport.SetZoom(1.0, _viewport.Center(), DocumentSize());
    SyncChrome();
    const std::uint64_t adoptionsBefore = _composition.AdoptionCount();
    BeginBrushStroke(_viewport.ViewFromDocument(Vec2{60, 200}, DocumentSize()), 0);
    ContinueBrushStroke(_viewport.ViewFromDocument(Vec2{200, 60}, DocumentSize()));
    ContinueBrushStroke(_viewport.ViewFromDocument(Vec2{340, 200}, DocumentSize()));
    FinishBrushStroke();
    frame();
    if (_composition.AdoptionCount() != adoptionsBefore + 1)
    {
        SelfTestFailure(L"The curved stroke's commit did not adopt its working texture.\n");
        return 5;
    }
    {
        const ImageLayer* painted = _session.ActiveLayer();
        std::vector<std::uint8_t> bgra;
        UINT width  = 0;
        UINT height = 0;
        int worst   = 255;
        if (painted != nullptr && painted->asset.has_value() && ! painted->asset->image.IsMaterialized() &&
            SUCCEEDED(_composition.Readback(bgra, width, height)) && width == 400 && height == 300)
        {
            const Raster& image = painted->asset->image;
            const int left      = static_cast<int>(std::lround(painted->transform.origin.x));
            const int top       = static_cast<int>(std::lround(painted->transform.origin.y));
            std::vector<std::uint8_t> row(static_cast<std::size_t>(image.Width()) * 4u);
            worst = 0;
            for (int y = 0; y < image.Height(); ++y)
            {
                image.ReadRegion(0, y, image.Width(), 1, row.data(), image.Width() * 4, 0);
                for (int x = 0; x < image.Width(); ++x)
                {
                    const int dx = left + x;
                    const int dy = top + y;
                    if (dx < 0 || dy < 0 || dx >= 400 || dy >= 300)
                    {
                        continue;
                    }
                    for (std::size_t c = 0; c < 4; ++c)
                    {
                        const int canvas = bgra[(static_cast<std::size_t>(dy) * 400u + static_cast<std::size_t>(dx)) * 4u + c];
                        worst            = std::max(worst, std::abs(canvas - row[static_cast<std::size_t>(x) * 4u + c]));
                    }
                }
            }
        }
        if (worst > 2)
        {
            const std::wstring message = std::format(L"The canvas drawn from the adopted stroke differs from the committed raster by {}.\n", worst);
            SelfTestFailure(message.c_str());
            return 5;
        }
    }

    // A new gradient never draws into another layer's preview texture (RF-407).
    fresh(300, 200);
    const Guid first  = InsertPaintedLayer(_session, L"First", 300, 200, Vec2{0, 0}, 0.0, 0xFF808080u);
    const Guid second = InsertPaintedLayer(_session, L"Second", 300, 200, Vec2{0, 0}, 0.0, 0xFF808080u);
    DocumentChanged();
    OnTool(EditorTool::Gradient);
    _session.SelectLayer(first);
    SyncChrome();
    BeginGradientDrag(_viewport.ViewFromDocument(Vec2{10, 100}, DocumentSize()));
    DragGradient(_viewport.ViewFromDocument(Vec2{290, 100}, DocumentSize()), 0);
    if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled || _composition.StrokeLayerID() != std::optional<Guid>(first))
    {
        SelfTestFailure(L"The gradient on the first layer did not preview on it.\n");
        return 5;
    }
    // The first gradient goes without the host hearing of it: its preview is stale when the next one starts.
    _drag = PointerDrag{};
    _session.CancelGradient();
    _session.SelectLayer(second);
    BeginGradientDrag(_viewport.ViewFromDocument(Vec2{10, 100}, DocumentSize()));
    DragGradient(_viewport.ViewFromDocument(Vec2{290, 100}, DocumentSize()), 0);
    if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled || _composition.StrokeLayerID() != std::optional<Guid>(second) ||
        _composition.StrokeTextureMissing())
    {
        SelfTestFailure(L"A gradient on another layer drew into the previous layer's preview texture.\n");
        return 5;
    }
    CancelGradient();
    EndGradientDrag();
    OnTool(EditorTool::Move);

    // A gradient pending on one layer when another is chosen (RF-1105, WP2's commit and WP4's restart together): the
    // session commits it, its preview ends by adopting its texture for that layer only, the next layer's line
    // previews on its own texture, Enter commits it the same way, and the canvas then equals both committed rasters.
    {
        fresh(300, 200);
        const Guid left  = InsertPaintedLayer(_session, L"Left", 150, 200, Vec2{0, 0}, 0.0, 0xFF808080u);
        const Guid right = InsertPaintedLayer(_session, L"Right", 150, 200, Vec2{150, 0}, 0.0, 0xFF808080u);
        OnTool(EditorTool::Gradient);
        _session.SetForegroundColor(0xFF000000u);
        _session.SetBackgroundColor(0xFFFFFFFFu);
        _session.gradientSettings = GradientSettings{};
        _viewport.SetZoom(1.0, _viewport.Center(), DocumentSize());
        // What a click on the layer's row does (ChromeEvents::OnLayerSelected).
        const auto chooseLayer = [&](const Guid& id)
        {
            OnLayerSelected(id);
            return SettleJobs(_jobs, 10000, DispatchMessageThunk, this) == SettleResult::Settled;
        };
        const auto line = [&](double fromX, double toX)
        {
            BeginGradientDrag(_viewport.ViewFromDocument(Vec2{fromX, 100}, DocumentSize()));
            DragGradient(_viewport.ViewFromDocument(Vec2{toX, 100}, DocumentSize()), 0);
            EndGradientDrag();
            return SettleJobs(_jobs, 10000, DispatchMessageThunk, this) == SettleResult::Settled;
        };
        if (! chooseLayer(left))
            return 5;
        const int entries             = _session.history.UndoCount();
        const std::uint64_t adoptions = _composition.AdoptionCount();
        if (! line(10.0, 140.0))
            return 5;
        const bool leftPreview = _composition.StrokeLayerID() == std::optional<Guid>(left);
        if (! chooseLayer(right))
            return 5;
        const bool leftCommitted = _session.PendingGradient() == nullptr && _session.history.UndoCount() == entries + 1 && ! _composition.HasStroke() &&
                                   _composition.AdoptionCount() == adoptions + 1;
        if (! line(160.0, 290.0))
            return 5;
        const bool rightPreview = _composition.StrokeLayerID() == std::optional<Guid>(right) && ! _composition.StrokeTextureMissing();
        _chrome->SetCanvasFocused(true);
        const bool entered        = HandleAccelerator(VK_RETURN, 0) && SettleJobs(_jobs, 10000, DispatchMessageThunk, this) == SettleResult::Settled;
        const bool rightCommitted = _session.PendingGradient() == nullptr && _session.history.UndoCount() == entries + 2 &&
                                    _session.history.UndoName() == L"Gradient" && ! _composition.HasStroke() && _composition.AdoptionCount() == adoptions + 2;
        // Each layer alone on the canvas (a gradient grows its layer over the canvas, so the upper one covers the
        // lower one): what the adopted texture draws equals the committed raster.
        const auto offBy = [&](const Guid& shown) -> int
        {
            EditLayerRecordsForTest(_session,
                                    [&](DocumentFixture& document)
            {
                for (ImageLayer& layer : document.layers)
                {
                    layer.visible = layer.id == shown;
                }
            });
            DocumentChanged();
            frame();
            std::vector<std::uint8_t> bgra;
            UINT width              = 0;
            UINT height             = 0;
            const ImageLayer* layer = nullptr;
            for (const ImageLayer& candidate : _session.Document().value().layers)
            {
                if (candidate.id == shown)
                {
                    layer = &candidate;
                }
            }
            if (layer == nullptr || ! layer->asset.has_value() || FAILED(_composition.Readback(bgra, width, height)) || width != 300 || height != 200)
            {
                return 255;
            }
            const Raster& image = layer->asset->image;
            const int originX   = static_cast<int>(std::lround(layer->transform.origin.x));
            const int originY   = static_cast<int>(std::lround(layer->transform.origin.y));
            std::vector<std::uint8_t> row(static_cast<std::size_t>(image.Width()) * 4u);
            int worst = 0;
            for (int y = 0; y < image.Height(); ++y)
            {
                image.ReadRegion(0, y, image.Width(), 1, row.data(), image.Width() * 4, 0);
                for (int x = 0; x < image.Width(); ++x)
                {
                    const int dx = originX + x;
                    const int dy = originY + y;
                    if (dx < 0 || dy < 0 || dx >= 300 || dy >= 200)
                    {
                        continue;
                    }
                    for (std::size_t c = 0; c < 4; ++c)
                    {
                        const int canvas = bgra[(static_cast<std::size_t>(dy) * 300u + static_cast<std::size_t>(dx)) * 4u + c];
                        worst            = std::max(worst, std::abs(canvas - row[static_cast<std::size_t>(x) * 4u + c]));
                    }
                }
            }
            return worst;
        };
        const int leftOff  = offBy(left);
        const int rightOff = offBy(right);
        OnTool(EditorTool::Move);
        if (! leftPreview || ! leftCommitted || ! rightPreview || ! entered || ! rightCommitted || leftOff > 2 || rightOff > 2)
        {
            SelfTestFailure(std::format(L"A gradient left pending on another layer did not end its preview with its "
                                        L"own commit (left preview {}, committed {}, right preview {}, Enter {}, "
                                        L"committed {}, adoptions {}, canvas off the rasters by {} and {}).\n",
                                        leftPreview,
                                        leftCommitted,
                                        rightPreview,
                                        entered,
                                        rightCommitted,
                                        _composition.AdoptionCount() - adoptions,
                                        leftOff,
                                        rightOff)
                                .c_str());
            return 5;
        }
    }

    // Marching ants follow the outline the overlay shows (RF-408).
    _session.ApplySelection(SelectionGeometry::Rect(10, 10, 80, 40), SelectionMode::New, L"Select");
    SyncChrome();
    const bool antsWithSelection = _marchingAnts;
    _session.Deselect();
    SyncChrome();
    if (! antsWithSelection || _marchingAnts)
    {
        SelfTestFailure(L"The marching ants did not follow the selection outline.\n");
        return 5;
    }

    // Minimize and cloak retire the document surfaces. The fixture supplies window and power transitions (RF-411).
    frame();
    RECT client{};
    (void)GetClientRect(_window.get(), &client);
    const UINT clientWidth      = static_cast<UINT>(client.right - client.left);
    const UINT clientHeight     = static_cast<UINT>(client.bottom - client.top);
    const bool displayPoweredOn = _displayPoweredOn;
    const bool wasCloaked       = _windowCloaked;
    _displayPoweredOn           = true;
    _windowCloaked              = false;
    (void)HandleMessage(_window.get(), WM_SIZE, SIZE_MINIMIZED, 0);
    const bool minimizedReleased = _composition.CanvasSurfaceBytes() == 0 && _renderer.IsSuspended();
    (void)HandleMessage(_window.get(), WM_SIZE, SIZE_RESTORED, MAKELPARAM(clientWidth, clientHeight));
    frame();
    const bool restoredDrawn      = _composition.CanvasSurfaceBytes() != 0;
    _windowVisible                = true;
    const auto requestNativeCloak = [&](BOOL desired) noexcept
    {
        if (FAILED(DwmSetWindowAttribute(_window.get(), DWMWA_CLOAK, &desired, sizeof(desired))))
            return false;
        const auto start = GetTickCount64();
        do
        {
            MSG cloak{};
            while (PeekMessageW(&cloak, _window.get(), kWindowCloakChangedMessage, kWindowCloakChangedMessage, PM_REMOVE))
                (void)HandleMessage(cloak.hwnd, cloak.message, cloak.wParam, cloak.lParam);
            if (_windowCloaked == (desired != FALSE))
                return true;
            (void)MsgWaitForMultipleObjectsEx(0, nullptr, 20, QS_POSTMESSAGE, 0);
        } while (GetTickCount64() - start < 2000);
        return false;
    };
    const auto beforeCloak        = _renderer.PresentAttemptCount();
    const bool receivedCloak      = requestNativeCloak(TRUE);
    auto cloakedState             = ReadHostFrameState();
    cloakedState.chromeAnimating  = true;
    cloakedState.frameInvalidated = true;
    const bool cloakedReleased    = receivedCloak && _composition.CanvasSurfaceBytes() == 0 &&
                                    SelectHostFrameAction(cloakedState) == HostFrameAction::WaitForMessage && _renderer.PresentAttemptCount() == beforeCloak;
    const bool restored           = requestNativeCloak(FALSE);
    const auto latency            = _renderer.FrameLatencyWaitableObject();
    const bool ready =
        restored && SelectHostFrameAction(ReadHostFrameState()) == HostFrameAction::Render && latency && WaitForSingleObject(latency, 1000) == WAIT_OBJECT_0;
    if (ready)
        frame();
    ReleaseSurfacesWhileUnseen();
    const auto afterCloak  = _renderer.PresentAttemptCount();
    const bool visibleKept = ready && _composition.CanvasSurfaceBytes() != 0 && afterCloak == beforeCloak + 1;
    std::printf("rendering.native-cloak events=%u restored=%u waitable=%u presents=%llu->%llu\n",
                receivedCloak ? 1u : 0u,
                restored ? 1u : 0u,
                ready ? 1u : 0u,
                static_cast<unsigned long long>(beforeCloak),
                static_cast<unsigned long long>(afterCloak));
    _windowCloaked    = wasCloaked;
    _windowVisible    = false;
    _displayPoweredOn = displayPoweredOn;
    if (! minimizedReleased || ! restoredDrawn || ! cloakedReleased || ! visibleKept)
    {
        SelfTestFailure(std::format(L"A minimized or cloaked window kept its document surfaces (minimized released "
                                    L"{}, restored drawn {}, cloaked released {}, visible kept {}).\n",
                                    minimizedReleased,
                                    restoredDrawn,
                                    cloakedReleased,
                                    visibleKept));
        return 5;
    }

    // The window never gets smaller than the chrome around a minimum canvas, and the crop shade of a window shorter
    // than the chrome draws nothing instead of clamping with inverted bounds (RF-413).
    {
        RECT frameBounds{};
        (void)GetWindowRect(_window.get(), &frameBounds);
        (void)SetWindowPos(_window.get(), nullptr, 0, 0, 120, 90, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        RECT shrunk{};
        (void)GetClientRect(_window.get(), &shrunk);
        const float scale = static_cast<float>(GetDpiForWindow(_window.get())) / 96.0f;
        const float minimumHeight =
            (ChromeHost::kMenuHeightDip + ChromeHost::kTabHeightDip + ChromeHost::kHeaderHeightDip + ChromeHost::kCanvasMinDip + ChromeHost::kStatusHeightDip) *
            scale;
        const bool clamped = static_cast<float>(shrunk.bottom - shrunk.top) >= minimumHeight - 1.0f;
        (void)SetWindowPos(_window.get(),
                           nullptr,
                           0,
                           0,
                           frameBounds.right - frameBounds.left,
                           frameBounds.bottom - frameBounds.top,
                           SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        const std::optional<D2D1_RECT_F> inverted = CanvasOverlay::ShadeFrame(D2D1::RectF(0.0f, 98.0f, 400.0f, 90.0f), D2D1::RectF(10.0f, 10.0f, 50.0f, 50.0f));
        const std::optional<D2D1_RECT_F> inside =
            CanvasOverlay::ShadeFrame(D2D1::RectF(0.0f, 98.0f, 400.0f, 300.0f), D2D1::RectF(-10.0f, 10.0f, 50.0f, 500.0f));
        if (! clamped || inverted.has_value() || ! inside.has_value() || inside->left != 0.0f || inside->top != 108.0f || inside->bottom != 300.0f)
        {
            SelfTestFailure(L"The window shrank below the chrome, or the crop shade clamped with inverted bounds.\n");
            return 5;
        }
        frame();
    }

    // Screenshot exit codes (RF-409): 8 only when this system cannot capture a window, 9 for a capture that failed
    // or never happened.
    {
        const std::wstring savedPath = _screenshotPath;
        const HRESULT savedResult    = _screenshotResult;
        _screenshotPath              = L"capture.png";
        _screenshotResult            = E_NOTIMPL;
        const int unsupported        = ExitCode(0);
        _screenshotResult            = E_ACCESSDENIED;
        const int failed             = ExitCode(0);
        _screenshotResult            = E_PENDING;
        const int missed             = ExitCode(0);
        _screenshotResult            = S_OK;
        const int captured           = ExitCode(0);
        _screenshotPath              = savedPath;
        _screenshotResult            = savedResult;
        if (unsupported != 8 || failed != 9 || missed != 9 || captured != 0)
        {
            SelfTestFailure(L"The screenshot exit codes do not tell an unsupported capture from a failed one.\n");
            return 5;
        }
    }

    // Two consecutive rebuilds use both attempts of one frame. A supersession cannot replenish the budget.
    // The next rebuild must ask to close through the same save path before issuing another Present.
    {
        MSG request{};
        const auto generation = _renderer.DeviceGeneration();
        const auto attempts   = _renderer.PresentAttemptCount();
        _renderer.FailNextStageForTest(Renderer::Stage::ChromePrepare, DXGI_ERROR_DEVICE_REMOVED, 2);
        frame();
        if (_failedFrames != 2 || _renderer.DeviceGeneration() != generation + 2 || _renderer.PresentAttemptCount() != attempts || FAILED(_frameLoopFailure) ||
            ! _frameInvalidated)
            return 5;
        _renderer.FailNextStageForTest(Renderer::Stage::ChromePrepare, E_ABORT, 2);
        frame();
        if (_failedFrames != 2 || _renderer.PresentAttemptCount() != attempts || FAILED(_frameLoopFailure))
            return 5;
        _renderer.FailNextStageForTest(Renderer::Stage::ChromePrepare, DXGI_ERROR_DEVICE_RESET);
        frame();
        const bool closedByOwner = PeekMessageW(&request, _window.get(), WM_CLOSE, WM_CLOSE, PM_REMOVE) != FALSE;
        if (! closedByOwner || _frameLoopFailure != DXGI_ERROR_DEVICE_RESET || _renderer.DeviceGeneration() != generation + 3 ||
            _renderer.PresentAttemptCount() != attempts || ! _window)
            return 5;
        std::puts("PASS rendering.persistent-device-rebuild-bounded-across-frame-attempts");
        _frameLoopFailure = S_OK;
        _failedFrames     = 0;
        frame();
    }

    // Frames that keep failing stop drawing and ask to close through the save prompt, never closing on their own
    // (RF-401). The close request is taken back so the self-test can finish.
    for (int attempt = 0; attempt < kFailedFramesBeforeClose; ++attempt)
    {
        _renderer.FailNextStageForTest(Renderer::Stage::ChromeComposite, E_FAIL);
        frame();
    }
    MSG close{};
    const bool asked   = PeekMessageW(&close, _window.get(), WM_CLOSE, WM_CLOSE, PM_REMOVE) != FALSE;
    const bool stopped = FAILED(_frameLoopFailure) && _runtimeFailure == S_OK && _window;
    _frameLoopFailure  = S_OK;
    _failedFrames      = 0;
    if (! asked || ! stopped)
    {
        SelfTestFailure(L"Failing frames closed the window without the save prompt or kept drawing.\n");
        return 5;
    }
    frame();
    return 0;
}

// ── Refusals the host reports (review fixes wave 1b) ─────────────────────────

int Application::RunRefusalSelfTest() noexcept
{
    if (! _chrome || ! _window)
    {
        SelfTestFailure(L"The refusal self-test needs the chrome and the window.\n");
        return 5;
    }
    const auto fresh = [&]()
    {
        _forcedDiscard = true;
        OnCommand(ChromeHost::kCommandNew);
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
        {
            SelfTestFailure(L"The New command did not settle in the harness.\n");
            std::_Exit(5);
        }
        _forcedDiscard.reset();
    };
    const auto layerCount = [&]() { return _session.Document().has_value() ? _session.Document()->layers.size() : std::size_t{0}; };
    const auto addLayer   = [&](ImageLayer layer, bool bottom)
    {
        _session.BeginEdit(L"Import Image");
        EditLayerRecordsForTest(_session,
                                [&](DocumentFixture& document)
        {
            std::vector<ImageLayer>& layers = document.layers;
            layers.insert(bottom ? layers.begin() : layers.end(), layer);
        });
        _session.EndEdit();
        _session.SelectLayer(layer.id);
        DocumentChanged();
        return layer.id;
    };

    // Load Mask / Layer Selection say why they loaded nothing (RF-1102, RF-217): a 2100 × 2100 checkerboard mask and
    // layer (8.8 M pixel edges, past the tracer's 8 000 000) raise IDS_ERROR_SELECTION_DETAILED; nothing to trace
    // stays silent.
    {
        fresh();
        constexpr int kSide      = 2100;
        const bool previousTrace = _traceWandForTest;
        _traceWandForTest        = true;
        const auto restoreTrace  = wil::scope_exit([this, previousTrace]() noexcept { _traceWandForTest = previousTrace; });
        std::vector<std::uint8_t> checker(static_cast<std::size_t>(kSide) * static_cast<std::size_t>(kSide));
        std::vector<std::uint8_t> dots(checker.size() * 4u, 0);
        for (int y = 0; y < kSide; ++y)
        {
            for (int x = 0; x < kSide; ++x)
            {
                const std::size_t index = static_cast<std::size_t>(y) * static_cast<std::size_t>(kSide) + static_cast<std::size_t>(x);
                const bool dark         = (x + y) % 2 == 0;
                checker[index]          = dark ? 0 : 255;
                dots[index * 4u + 3u]   = dark ? 255 : 0;
            }
        }
        const Raster mask   = Raster::Make(kSide, kSide, RasterFormat::Gray8, checker.data(), checker.size());
        const Raster pixels = Raster::Make(kSide, kSide, RasterFormat::Bgra8888, dots.data(), dots.size());
        ImageLayer layer    = ImageLayer::Blank(L"Dots", Vec2{static_cast<double>(kSide), static_cast<double>(kSide)});
        layer.asset         = RasterAsset{pixels, Raster::MakeThumbnail(pixels), layer.name};
        layer.mask          = LayerMask{RasterAsset{mask, Raster::MakeThumbnail(mask), layer.name}, true, std::nullopt, true};
        (void)addLayer(std::move(layer), false);
        const int errors = _errorsShown;
        OnCommand(ChromeHost::kCommandLoadMaskSelection);
        const bool maskAcknowledged = SettleJobs(_jobs, 15000, DispatchMessageThunk, this) == SettleResult::Settled;
        const int maskErrors        = _errorsShown - errors;
        const UINT maskErrorId      = _lastErrorId;
        const bool maskHasSelection = _session.Selection().has_value();
        const bool maskRefused =
            maskAcknowledged && _errorsShown == errors + 1 && _lastErrorId == IDS_ERROR_SELECTION_DETAILED && ! _session.Selection().has_value();
        OnCommand(ChromeHost::kCommandLoadLayerSelection);
        const bool layerAcknowledged = SettleJobs(_jobs, 15000, DispatchMessageThunk, this) == SettleResult::Settled;
        const int layerErrors        = _errorsShown - errors;
        const UINT layerErrorId      = _lastErrorId;
        const bool layerHasSelection = _session.Selection().has_value();
        const bool layerRefused =
            layerAcknowledged && _errorsShown == errors + 2 && _lastErrorId == IDS_ERROR_SELECTION_DETAILED && ! _session.Selection().has_value();
        OnCommand(ChromeHost::kCommandNewLayer);
        OnCommand(ChromeHost::kCommandLoadLayerSelection);
        const bool emptyAcknowledged = SettleJobs(_jobs, 15000, DispatchMessageThunk, this) == SettleResult::Settled;
        const bool emptySilent       = emptyAcknowledged && _errorsShown == errors + 2 && ! _session.Selection().has_value();
        if (! maskRefused || ! layerRefused || ! emptySilent)
        {
            SelfTestFailure(std::format(L"Load Mask / Layer Selection did not say why it loaded nothing (mask {}, "
                                        L"layer {}, blank layer silent {}, errors {}; "
                                        L"mask settled={} errors={} id={} selection={}; "
                                        L"layer settled={} errors={} id={} selection={}; canvas={}x{}).\n",
                                        maskRefused,
                                        layerRefused,
                                        emptySilent,
                                        _errorsShown - errors,
                                        maskAcknowledged,
                                        maskErrors,
                                        maskErrorId,
                                        maskHasSelection,
                                        layerAcknowledged,
                                        layerErrors,
                                        layerErrorId,
                                        layerHasSelection,
                                        _session.Document().has_value() ? _session.Document()->width : 0,
                                        _session.Document().has_value() ? _session.Document()->height : 0)
                                .c_str());
            return 5;
        }
    }

    // Edits the document's pixel budget refuses say so once, whichever path ran them (RF-1103, Decision D7). A hidden
    // 10 000 × 9 998 placeholder holds all but 9 200 of the 100 M image pixels without allocating them.
    {
        fresh();
        ImageLayer budget = ImageLayer::Blank(L"Budget", Vec2{100, 100});
        budget.asset =
            RasterAsset{Raster::MakeSparse(10000, 9998, RasterFormat::Bgra8888, Raster{}, 0, 0, {}, 0), Raster::Make(1, 1, RasterFormat::Bgra8888), L"Budget"};
        budget.visible = false;
        (void)addLayer(std::move(budget), true);
        (void)InsertPaintedLayer(_session, L"A", 20, 20, Vec2{0, 0}, 0.0, 0xFFFF0000u);
        const Guid b = InsertPaintedLayer(_session, L"B", 20, 20, Vec2{180, 180}, 0.0, 0xFF0000FFu);
        (void)InsertPaintedLayer(_session, L"R", 100, 100, Vec2{300, 300}, 0.0, 0xFF00FF00u);
        DocumentChanged();
        const std::size_t layers = layerCount();
        const int notices        = _budgetNotices;
        const int errors         = _errorsShown;
        // Layer via Copy duplicates the 10 000-pixel layer without a selection, and copies it with one.
        OnCommand(ChromeHost::kCommandLayerViaCopy);
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
            return 5;
        const bool duplicateRefused = layerCount() == layers && _budgetNotices == notices + 1;
        DocumentChanged();
        const bool once = _budgetNotices == notices + 1;
        OnCommand(ChromeHost::kCommandSelectAll);
        OnCommand(ChromeHost::kCommandLayerViaCopy);
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
            return 5;
        const bool copyRefused = layerCount() == layers && _budgetNotices == notices + 2;
        OnCommand(ChromeHost::kCommandDeselect);
        // A Gaussian Blur whose grown grid would not fit names the budget, not the layer.
        _session.filterSettings.radius = 10;
        OnCommand(ChromeHost::kCommandGaussianBlur);
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
            return 5;
        const bool blurRefused = ! _session.HasColorEdit() && _budgetNotices == notices + 3;
        // Merge Down of B onto A spans 200 × 200: the budget refuses it, and IDS_ERROR_FLATTEN is not raised.
        _session.SelectLayer(b);
        SyncChrome();
        OnCommand(ChromeHost::kCommandMergeDown);
        if (SettleJobs(_jobs, 10000, DispatchMessageThunk, this) != SettleResult::Settled)
        {
            SelfTestFailure(L"The refused merge did not acknowledge its readback work.\n");
            return 5;
        }
        const bool mergeRefused = layerCount() == layers && _budgetNotices == notices + 4 && _errorsShown == errors;
        fresh();
        if (! duplicateRefused || ! once || ! copyRefused || ! blurRefused || ! mergeRefused)
        {
            SelfTestFailure(std::format(L"An edit the pixel budget refused did not raise its notice once (duplicate "
                                        L"{}, once {}, copy {}, blur {}, merge {}, notices {}, errors {}).\n",
                                        duplicateRefused,
                                        once,
                                        copyRefused,
                                        blurRefused,
                                        mergeRefused,
                                        _budgetNotices - notices,
                                        _errorsShown - errors)
                                .c_str());
            return 5;
        }
    }
    OnTool(EditorTool::Move);
    return 0;
}
#endif

void Application::OnShapeAction(ShapeAction action, double value) noexcept
{
    if (! _hostExecuting && (_historyWork.Busy() || _activeHostRequest || _hostRequests.Size()))
    {
        _prompts->PostNotice(_window.get(), kNoticeMessage, IDS_STATUS_BUSY);
        return;
    }
    switch (action)
    {
        case ShapeAction::SetKind:
            CancelShapeDraft();
            _session.shapeKind = value >= 0.5 ? ShapeKind::Ellipse : ShapeKind::Rectangle;
            break;
        case ShapeAction::SetRadius:
            if (std::isfinite(value))
            {
                _session.shapeCornerRadius = std::clamp(std::round(value), 0.0, 5000.0);
            }
            break;
        case ShapeAction::OpenColor:
            if (_chrome)
            {
                _chrome->OpenColorPicker(PickerTarget::Foreground, _session.ForegroundColor());
            }
            break;
    }
    SyncChrome();
    InvalidateFrame();
}

void Application::CancelShapeDraft() noexcept
{
    // Escape, a pointer loss, a settle, Undo and the header's kind all drop a draft the one way (RF-904).
    if (! _session.PendingShape().has_value())
    {
        return;
    }
    _session.CancelShape();
    SyncToolOverlays();
    InvalidateFrame();
}

void Application::FinishShapeDraft() noexcept
{
    if (! _session.PendingShape())
    {
        return;
    }
    const auto receipt = QueueHostInput(HostShapeFinishInput{_session.PendingShape().value(), _session.ForegroundColor()});
    ReportHostAdmission(receipt);
    if (receipt.Read().outcome == HostOutcome::Pending)
    {
        _shapeCommitPreview         = _session.PendingShape();
        _shapePreviewDocumentSerial = _session.DocumentSerial();
        _shapePreviewArgb           = _session.ForegroundColor();
        CancelShapeDraft(); // The owned release keeps its event-time geometry/color through ordered settlement.
    }
}

bool Application::SamplesColor() const noexcept
{
    return SamplesColor(_tool);
}

bool Application::SamplesColor(EditorTool tool) const noexcept
{
    if (tool == EditorTool::Eyedropper)
    {
        return true;
    }
    // Alt turns the Brush, Spot Healing and Gradient into the eyedropper between strokes.
    const bool alt = KeyboardState::Held(VK_MENU);
    return alt && (tool == EditorTool::Brush || tool == EditorTool::Heal || tool == EditorTool::Gradient) && _session.PendingBrush() == nullptr &&
           ! std::holds_alternative<GradientDrag>(_drag);
}

void Application::SampleColorAt(Vec2 view) noexcept
{
    ColorSampling* sampling = std::get_if<ColorSampling>(&_drag);
    if (! _session.Document().has_value() || sampling == nullptr)
    {
        return;
    }
    const Vec2 pixel = _viewport.DocumentFromView(view, DocumentSize());
    sampling->point  = pixel;
    if (sampling->opening)
    {
        RecordSamplerPoint(sampling->opening.value(), pixel);
        _layoutDirty = true;
        InvalidateFrame();
        return;
    }
    if (sampling->composite.has_value())
    {
        const std::optional<uint32_t> color = DocumentSession::SampleCompositeColor(sampling->composite.value(), pixel);
        if (color.has_value())
        {
            if (_chrome && _chrome->ColorPickerOpen())
            {
                _chrome->SetPickerColor(color.value());
            }
            else if (_session.PendingBrush() == nullptr)
            {
                _session.SetForegroundColor(color.value());
            }
        }
    }
    SyncChrome();
    InvalidateFrame();
}

void Application::EndColorSampling() noexcept
{
    const auto* sampling = std::get_if<ColorSampling>(&_drag);
    if (! sampling)
    {
        return;
    }
    if (sampling->opening)
        SealSamplerOpening(sampling->opening.value()); // Up/leave/loss seal; they never add a release coordinate.
    _drag = PointerDrag{};
    SyncChrome();
    InvalidateFrame();
}

void Application::SyncToolOverlays() noexcept
{
    if (! _chrome)
    {
        return;
    }
    const bool hasDocument = _session.Document().has_value();
    const Vec2 size        = DocumentSize();
    const auto viewPoint   = [&](Vec2 document)
    {
        const Vec2 view = _viewport.ViewFromDocument(document, size);
        return D2D1::Point2F(static_cast<float>(view.x), static_cast<float>(view.y));
    };
    std::optional<std::pair<D2D1_POINT_2F, D2D1_POINT_2F>> line;
    if (const GradientEdit* pending = _session.PendingGradient(); hasDocument && pending != nullptr && pending->HasLine() && _tool == EditorTool::Gradient)
    {
        line = std::make_pair(viewPoint(pending->start), viewPoint(pending->end));
    }
    _chrome->SetGradientLine(line);
    std::optional<CanvasOverlay::ShapeDraftOverlay> draft;
    const auto& pendingShape   = _session.PendingShape();
    const auto& committedShape = _shapePreviewDocumentSerial == _session.DocumentSerial() ? _shapeCommitPreview : pendingShape;
    if (const std::optional<ShapeDraft>& shape = pendingShape ? pendingShape : committedShape;
        hasDocument && shape.has_value() && shape->rect.maxX > shape->rect.minX && shape->rect.maxY > shape->rect.minY)
    {
        const D2D1_POINT_2F a = viewPoint(Vec2{shape->rect.minX, shape->rect.minY});
        const D2D1_POINT_2F b = viewPoint(Vec2{shape->rect.maxX, shape->rect.maxY});
        CanvasOverlay::ShapeDraftOverlay overlay;
        overlay.ellipse      = shape->kind == ShapeKind::Ellipse;
        overlay.rect         = D2D1::RectF(a.x, a.y, b.x, b.y);
        overlay.cornerRadius = static_cast<float>(shape->cornerRadius * _viewport.ViewScale());
        const auto* captured = _canvasBrushInput.CapturedContext(_canvasBrushInput.Opening());
        overlay.argb         = ! pendingShape && committedShape                                          ? _shapePreviewArgb
                               : _canvasBrushReplayed && captured && captured->tool == EditorTool::Shape ? _canvasResolvedForeground
                                                                                                         : _session.ForegroundColor();
        draft                = overlay;
    }
    _chrome->SetShapeDraft(draft);
    std::optional<CanvasOverlay::SampleRing> ring;
    if (const ColorSampling* sampling = std::get_if<ColorSampling>(&_drag);
        hasDocument && sampling != nullptr && sampling->point.has_value() && _settings.sampleRing)
    {
        CanvasOverlay::SampleRing sample;
        sample.center       = viewPoint(sampling->point.value());
        sample.originalArgb = sampling->original;
        sample.sampledArgb  = _chrome->ColorPickerOpen() ? _chrome->PickerColor() : _session.ForegroundColor();
        ring                = sample;
    }
    _chrome->SetSampleRing(ring);
    std::optional<D2D1_POINT_2F> source;
    if (hasDocument && _tool == EditorTool::Clone && _session.cloneSource.has_value())
    {
        const std::optional<Vec2> point = _session.CloneSamplePoint(_brushHover.value_or(_session.cloneSource.value()));
        if (point.has_value())
        {
            source = viewPoint(point.value());
        }
    }
    _chrome->SetCloneSourceMark(source);
}

// ── Pixel edits (C9b) ────────────────────────────────────────────────────

void Application::BeginPixelDrag(Vec2 pixel, bool duplicate) noexcept
{
    static_cast<void>(_session.TakeLastBrushCommit());
    if (! _session.BeginDeferredPixelMove(duplicate))
    {
        return;
    }
    // The lifted pixels show through the stroke preview while they drag (SyncStrokePreview); the commit adopts its
    // texture like a stroke, a cancel drops it.
    _drag = PixelDrag{pixel};
    SyncStrokePreview();
    SelectionChanged();
}

void Application::DragPixels(Vec2 pixel, bool constrain) noexcept
{
    const PixelDrag* drag = std::get_if<PixelDrag>(&_drag);
    if (drag == nullptr)
    {
        return;
    }
    double dx = pixel.x - drag->start.x;
    double dy = pixel.y - drag->start.y;
    if (constrain)
    {
        // Shift keeps the move on one axis: whichever way the drag has gone further.
        if (std::fabs(dx) >= std::fabs(dy))
        {
            dy = 0.0;
        }
        else
        {
            dx = 0.0;
        }
    }
    _session.MovePixels(dx, dy);
    if (_session.PendingPixelMove() == nullptr)
    {
        // The move ran out of pixel budget: the drag ends with nothing to show.
        _drag = PointerDrag{};
    }
    SyncStrokePreview();
    SelectionChanged();
}

void Application::FinishPixelDrag() noexcept
{
    DropDrag<PixelDrag>();
    if (const auto* pending = _session.PendingPixelMove(); pending && pending->deferred)
    {
        if (pending->HasOffset())
        {
            const auto receipt = QueueHostInput(HostPixelMoveApplyInput{pending->opening});
            ReportHostAdmission(receipt);
            if (receipt.Read().outcome != HostOutcome::Pending)
                CancelPixelDrag(); // local queue refusal drops the uncommitted gesture
        }
        else
            CancelPixelDrag();
        return;
    }
    _session.FinishPixelMove();
    DocumentChanged();
}

void Application::CancelPixelDrag() noexcept
{
    DropDrag<PixelDrag>();
    _session.CancelPixelMove();
    CancelPixelMoveJobs();
    if (_pixelMoveCommitTicket)
        CancelHostContinuations();
    static_cast<void>(_session.TakeLastBrushCommit()); // dropped pixels adopt nothing
    DocumentChanged();
}
