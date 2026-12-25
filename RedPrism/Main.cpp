#if defined(ENABLE_TESTS)
#include "Application.Tests.RowPublication.h"
#endif
#include "Application.h"
#include "CommandLine.h"
#include "CrashDumps.h"
#include "Kernels.h"
#include "Localization.h"
#include "MonitorDiagnostics.h"
#include "Resources.h"
#include "SettingsStore.h"
#include "VersionInfo.h"
#include "WorkerPool.h"
#include "resource.h"

#include <DxUi/Failure.h>
#include <UIAutomation.h>
#include <algorithm>
#include <atomic>
#include <crtdbg.h>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <new>
#include <optional>
#include <shellapi.h>
#include <span>
#include <string>
#include <string_view>
#include <windows.h>

#include <wil/resource.h>

#pragma comment(lib, "uiautomationcore.lib")

namespace
{
// RedPrism links DxUi only in this EXE. Its reporter retains the original fault on the crashing thread
// while the prestarted writer uses the existing local minidump and pending marker.
class DxUiFailureRuntime final
{
public:
    DxUiFailureRuntime() noexcept                            = default;
    DxUiFailureRuntime(const DxUiFailureRuntime&)            = delete;
    DxUiFailureRuntime& operator=(const DxUiFailureRuntime&) = delete;
    ~DxUiFailureRuntime() noexcept
    {
        const HRESULT retired = Retire();
        if (FAILED(retired))
            DxUi::Failure::FailContract(retired);
        if (_writer)
        {
            (void)SetEvent(_stop.get());
            (void)WaitForSingleObject(_writer.get(), INFINITE);
        }
    }

    [[nodiscard]] HRESULT Start() noexcept
    {
        static_assert(DxUi::Failure::ProtocolVersion == 2u);
        _stop.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (! _stop)
            return HRESULT_FROM_WIN32(GetLastError());
        _request.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (! _request)
            return HRESULT_FROM_WIN32(GetLastError());
        _complete.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (! _complete)
            return HRESULT_FROM_WIN32(GetLastError());
        _writer.reset(CreateThread(nullptr, 0, WriteReport, this, 0, nullptr));
        if (! _writer)
            return HRESULT_FROM_WIN32(GetLastError());
        return _hooks.Install(Report, this);
    }

private:
    [[nodiscard]] static HRESULT Report(void* context, const DxUi::Failure::Record& record) noexcept
    {
        auto& self = *static_cast<DxUiFailureRuntime*>(context);
        if (self._reporting.exchange(true, std::memory_order_acq_rel))
            return HRESULT_FROM_WIN32(ERROR_BUSY);
        self._record = record;
        self._recordReady.store(true, std::memory_order_release);
        if (! SetEvent(self._request.get()))
            return HRESULT_FROM_WIN32(GetLastError());
        const DWORD waited = WaitForSingleObject(self._complete.get(), 15000);
        if (waited != WAIT_OBJECT_0)
            return HRESULT_FROM_WIN32(waited == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError());
        return self._reportResult.load(std::memory_order_acquire);
    }

    static DWORD WINAPI WriteReport(void* context) noexcept
    {
        auto& self = *static_cast<DxUiFailureRuntime*>(context);
        const HANDLE events[]{self._stop.get(), self._request.get()};
        const DWORD waited = WaitForMultipleObjects(2, events, FALSE, INFINITE);
        if (waited != WAIT_OBJECT_0 + 1u || ! self._recordReady.load(std::memory_order_acquire))
            return 0;
        EXCEPTION_POINTERS pointers{&self._record.exception, &self._record.context};
        const HRESULT result = CrashDumps::WriteFatalReport(&pointers, self._record.threadId);
        self._reportResult.store(result, std::memory_order_release);
        (void)SetEvent(self._complete.get());
        return 0;
    }

    [[nodiscard]] HRESULT Retire() noexcept
    {
        if (! _hooks.Services())
            return S_FALSE;
        constexpr ULONGLONG kDrainTimeoutMs = 5000;
        const ULONGLONG started             = GetTickCount64();
        bool sawQuit                        = false;
        int quitCode                        = 0;
        const auto restoreQuit              = wil::scope_exit([&]() noexcept
        {
            if (sawQuit)
                PostQuitMessage(quitCode);
        });
        for (;;)
        {
            const HRESULT result = _hooks.Uninstall();
            if (result != HRESULT_FROM_WIN32(ERROR_BUSY))
                return result;
            if (GetTickCount64() - started >= kDrainTimeoutMs)
                return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
            // Only the EXE asks UIA to release cross-apartment providers. Pump releases on the original STA.
            const HRESULT disconnected = DxUi::Failure::InvokeNative(&UiaDisconnectAllProviders);
            if (FAILED(disconnected))
                return disconnected;
            const ULONGLONG elapsed = GetTickCount64() - started;
            if (elapsed >= kDrainTimeoutMs)
                return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
            const DWORD wait   = static_cast<DWORD>(std::min<ULONGLONG>(50, kDrainTimeoutMs - elapsed));
            const DWORD waited = MsgWaitForMultipleObjectsEx(0, nullptr, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (waited == WAIT_FAILED)
                return HRESULT_FROM_WIN32(GetLastError());
            for (unsigned count = 0; waited == WAIT_OBJECT_0 && count < 64; ++count)
            {
                MSG message{};
                if (! PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
                    break;
                if (message.message == WM_QUIT)
                {
                    if (! sawQuit)
                        quitCode = static_cast<int>(message.wParam);
                    sawQuit = true;
                    continue;
                }
                (void)TranslateMessage(&message);
                (void)DispatchMessageW(&message);
            }
        }
    }

    wil::unique_handle _stop;
    wil::unique_handle _request;
    wil::unique_handle _complete;
    wil::unique_handle _writer;
    std::atomic<bool> _reporting{false};
    std::atomic<bool> _recordReady{false};
    std::atomic<HRESULT> _reportResult{E_PENDING};
    DxUi::Failure::Record _record{};
    DxUi::Failure::ProcessHooks _hooks;
};

#ifdef _DEBUG
constexpr bool kDebugBuild = true;
#else
constexpr bool kDebugBuild = false;
#endif

#if defined(_DEBUG)
// Installed only for harness runs. A Debug assertion or debug-heap error report has no one to click a dialog, and
// the CRT's own default handling does not always abort by itself on a report (RF-702,
// Specs/Testing/Testing_Validation.md): this hook writes the report to stderr itself and ends the process right
// away instead of letting an untrustworthy heap wander on into a later, unrelated failure.
int __cdecl HarnessCrtReportHook(int reportType, char* message, int* returnValue) noexcept
{
    if (reportType != _CRT_ERROR && reportType != _CRT_ASSERT)
    {
        return 0;
    }
    if (message)
    {
        std::fputs(message, stderr);
        (void)std::fflush(stderr);
    }
    if (returnValue)
    {
        *returnValue = 0;
    }
    std::_Exit(3);
}
#endif

void EmitCommandLineText(const std::wstring& text, bool error, bool quiet) noexcept
{
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    bool attached = false;
    if (! output || output == INVALID_HANDLE_VALUE)
    {
        attached = AttachConsole(ATTACH_PARENT_PROCESS) != FALSE;
        output   = attached ? GetStdHandle(STD_OUTPUT_HANDLE) : nullptr;
    }
    if (output && output != INVALID_HANDLE_VALUE)
    {
        DWORD mode = 0;
        if (GetConsoleMode(output, &mode))
        {
            const std::wstring console = L"\n" + text;
            DWORD written              = 0;
            (void)WriteConsoleW(output, console.c_str(), static_cast<DWORD>(console.size()), &written, nullptr);
        }
        else
        {
            const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
            std::string utf8(static_cast<size_t>(bytes > 0 ? bytes : 0), '\0');
            if (bytes > 0)
            {
                (void)WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), utf8.data(), bytes, nullptr, nullptr);
                DWORD written = 0;
                (void)WriteFile(output, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
            }
        }
        if (attached)
        {
            FreeConsole();
        }
        return;
    }
    if (quiet)
    {
        OutputDebugStringW(text.c_str());
        return;
    }
    const std::wstring caption = LoadStringResource(nullptr, IDS_COMMAND_LINE_CAPTION);
    MessageBoxW(nullptr, text.c_str(), caption.c_str(), static_cast<UINT>(MB_OK | (error ? MB_ICONERROR : MB_ICONINFORMATION)));
}

#if defined(ENABLE_TESTS)
int RunWorkerCrashProbe() noexcept
{
// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
    struct Probe final
    {
        std::atomic<unsigned int> started{0};
        wil::unique_handle ready{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    }
#pragma warning(pop)
    probe;
    if (! probe.ready)
    {
        return 1;
    }
    WorkerPool pool;
    const HRESULT started = pool.Initialize(2,
                                            [](void* context, WorkPriority, CancelToken) noexcept
    {
        auto& state              = *static_cast<Probe*>(context);
        const unsigned int index = state.started.fetch_add(1);
        if (index == 1)
        {
            (void)SetEvent(state.ready.get());
        }
        if (WaitForSingleObject(state.ready.get(), 5000) != WAIT_OBJECT_0)
        {
            ExitProcess(1);
        }
        if (index == 0)
        {
            std::terminate(); // verifies the per-worker UCRT handler as well as competing faults
        }
        CrashDumps::RaiseProbeCrash();
    },
                                            &probe);
    if (FAILED(started) || ! pool.Wake(WorkPriority::High) || ! pool.Wake(WorkPriority::High))
    {
        return 1;
    }
    // No teardown: the child exists only to fault. A missing worker/fault fails without leaving a dump.
    (void)WaitForSingleObject(GetCurrentProcess(), 15000);
    ExitProcess(1);
}
#endif

int RunApplication(HINSTANCE instance, int showCommand) noexcept
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    int argumentCount = 0;
    wil::unique_hlocal_ptr<wchar_t*[]> arguments{CommandLineToArgvW(GetCommandLineW(), &argumentCount)};
    if (! arguments)
    {
        return 1;
    }

    const RedPrismCommandLineScan commandLineScan = RedPrismScanCommandLine(arguments.get(), argumentCount);
    const bool selfTest                           = commandLineScan.selfTest;
    if (commandLineScan.help)
    {
#if defined(ENABLE_TESTS)
        constexpr bool includeTestSwitches = true;
#else
        constexpr bool includeTestSwitches = false;
#endif
        EmitCommandLineText(RedPrismFormatCommandLineHelp(includeTestSwitches), false, selfTest);
        return 0;
    }
    if (const wchar_t* unknown = RedPrismFindUnknownArgument(arguments.get(), argumentCount))
    {
        EmitCommandLineText(FormatStringResource(nullptr, IDS_ERROR_UNKNOWN_ARGUMENT, std::wstring_view{unknown}) + L"\n", true, selfTest);
        return 2;
    }
    if (commandLineScan.version)
    {
        try
        {
            const auto version = RedPrism::FormatRunningModuleVersion(nullptr);
            if (version.empty())
                return 1;
            EmitCommandLineText(version + L"\n", false, true);
            return 0;
        }
        catch (const std::bad_alloc&)
        {
            return 1;
        }
    }

    RedPrismCommandLine parsed{};
    const wchar_t* errorToken = nullptr;
    if (! RedPrismParseCommandLine(arguments.get(), argumentCount, parsed, &errorToken))
    {
        EmitCommandLineText(
            FormatStringResource(nullptr, IDS_ERROR_UNKNOWN_ARGUMENT, std::wstring_view{errorToken ? errorToken : L""}) + L"\n", true, selfTest);
        return 2;
    }

#if ! defined(ENABLE_TESTS)
    if (parsed.selfTest || parsed.crashProbeDirectory != nullptr || parsed.crashProbeWorker || parsed.crashProbeDxUi || parsed.bench != nullptr ||
        parsed.demo != nullptr || parsed.dpiSpecified || parsed.isaSpecified)
    {
        return 2;
    }
#endif

    // Settings, the language, and the user's real crash folder belong to ordinary runs: every harness switch
    // (self-test, a screenshot, a demo, a benchmark) keeps the defaults (dark chrome, English) and its own crash
    // dumps out of the user's directories (RF-708).
#if defined(ENABLE_TESTS)
    const bool harness = parsed.selfTest || parsed.bench != nullptr || parsed.screenshotPath != nullptr || parsed.demo != nullptr;
#else
    const bool harness = parsed.screenshotPath != nullptr;
#endif

    if (harness || parsed.crashProbeDirectory != nullptr)
    {
        // No one answers a dialog on a harness run: neither Windows Error Reporting's for a fast-fail that bypasses the
        // crash handler below, nor a critical-error box (an unreadable drive). The run ends instead, and the log keeps
        // its exit code (Specs/Testing/Testing_Validation.md).
        (void)SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    }

    // Crash handling comes first so every later failure leaves a dump (Specs/Core/Core_CrashHandling.md); the
    // probe raises a fault through it and never reaches the window.
    const std::wstring crashDirectory =
        harness || parsed.crashProbeDirectory ? CrashDumps::HarnessDirectory(parsed.crashProbeDirectory) : CrashDumps::DefaultDirectory();
    if (parsed.crashProbeDirectory && crashDirectory.empty())
    {
        return 2;
    }
    if (FAILED(CrashDumps::InstallCrashHandler(crashDirectory.c_str(), parsed.crashProbeWorker)))
    {
        return 1;
    }
#if defined(ENABLE_TESTS)
    const KernelSelection kernelSelection = InitializeKernels(parsed.isa);
    if (kernelSelection != KernelSelection::Selected)
    {
        const UINT messageId =
            kernelSelection == KernelSelection::UnsupportedHardware ? IDS_ERROR_KERNEL_ISA_UNSUPPORTED : IDS_ERROR_KERNEL_ISA_NOT_IMPLEMENTED;
        const bool quiet = harness || parsed.crashProbeDirectory != nullptr;
        EmitCommandLineText(FormatStringResource(nullptr, messageId, KernelIsaName(parsed.isa)) + L"\n", true, quiet);
        return 2;
    }
#else
    const KernelSelection kernelSelection = InitializeKernels(KernelIsa::Auto);
    if (kernelSelection != KernelSelection::Selected)
    {
        EmitCommandLineText(FormatStringResource(nullptr, IDS_ERROR_KERNEL_ISA_NOT_IMPLEMENTED, KernelIsaName(KernelIsa::Auto)) + L"\n", true, harness);
        return 2;
    }
#endif
#if defined(ENABLE_TESTS)
    if (parsed.crashProbeDirectory != nullptr && ! parsed.crashProbeDxUi)
    {
        if (parsed.crashProbeWorker)
        {
            return RunWorkerCrashProbe();
        }
        CrashDumps::RaiseProbeCrash();
    }
#endif

#if defined(_DEBUG)
    if (harness)
    {
        // No one can click a dialog on a harness run, and the CRT's own default handling does not always abort by
        // itself on a report (RF-702): install the hook that ends the process the moment one happens.
        _CrtSetReportHook2(_CRT_RPTHOOK_INSTALL, &HarnessCrtReportHook);
    }
#endif

    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(com) && com != RPC_E_CHANGED_MODE)
    {
        return 1;
    }
    // Declared before Application: its explicit Shutdown and destruction precede CoUninitialize (RF-710).
    // Armed only when this call actually initialized COM
    // (RPC_E_CHANGED_MODE means something else already did, and only that owner may uninitialize it).
#if defined(ENABLE_TESTS)
    const auto traceComExit = wil::scope_exit([enabled = parsed.selfTest && SUCCEEDED(com)]() noexcept
    {
        if (enabled)
            std::puts("END self-test.CoUninitialize");
    });
#endif
    wil::unique_couninitialize_call comScope{SUCCEEDED(com)};
#if defined(ENABLE_TESTS)
    const auto traceComRundown = wil::scope_exit([enabled = parsed.selfTest && SUCCEEDED(com)]() noexcept
    {
        if (enabled)
            std::puts("BEGIN self-test.CoUninitialize");
    });
#endif

    // Keep the reporter and STA alive through every early return and through the last application/provider release.
    DxUiFailureRuntime dxUi;
    if (FAILED(dxUi.Start()))
        return 1;
#if defined(ENABLE_TESTS)
    if (parsed.crashProbeDxUi)
    {
        std::fprintf(stderr, "DxUi crash probe fault_thread=%lu\n", static_cast<unsigned long>(GetCurrentThreadId()));
        std::fflush(stderr);
        DxUi::Failure::FailContract(E_UNEXPECTED);
    }
#endif

    const bool forceWarp = parsed.warp || parsed.selfTest;
#if defined(ENABLE_TESTS)
    if (parsed.selfTest)
    {
        (void)std::setvbuf(stdout, nullptr, _IONBF, 0);
        const ULONGLONG standaloneStarted  = GetTickCount64();
        const auto traceStandaloneSelfTest = [standaloneStarted](const char* name) noexcept
        { std::printf("BEGIN self-test.%s elapsed_ms=%llu\n", name, static_cast<unsigned long long>(GetTickCount64() - standaloneStarted)); };
        traceStandaloneSelfTest("RunStandaloneSelectionOutlineGpuHostSelfTest");
        if (const int failed = Application::RunStandaloneSelectionOutlineGpuHostSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneLassoDraftDisplaySelfTest");
        if (const int failed = Application::RunStandaloneLassoDraftDisplaySelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneDisplayOpeningRetirementSelfTest");
        if (const int failed = Application::RunStandaloneDisplayOpeningRetirementSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneCtrlPixelPressSelfTest");
        if (const int failed = Application::RunStandaloneCtrlPixelPressSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneSizeFinalPublicationSelfTest");
        if (const int failed = Application::RunStandaloneSizeFinalPublicationSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneSelectionPressGestureSelfTest");
        if (const int failed = Application::RunStandaloneSelectionPressGestureSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneRectanglePressSelfTest");
        if (const int failed = Application::RunStandaloneRectanglePressSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneEllipsePressSelfTest");
        if (const int failed = Application::RunStandaloneEllipsePressSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneClipboardContentionSelfTest");
        if (const int failed = Application::RunStandaloneClipboardContentionSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneMarqueeModesSelfTest");
        if (const int failed = Application::RunStandaloneMarqueeModesSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneFreehandPressSelfTest");
        if (const int failed = Application::RunStandaloneFreehandPressSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneSelectionCursorSelfTest");
        if (const int failed = Application::RunStandaloneSelectionCursorSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneSelectionPressShutdownSelfTest");
        if (const int failed = Application::RunStandaloneSelectionPressShutdownSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneLassoHostInputSelfTest");
        if (const int failed = Application::RunStandaloneLassoHostInputSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneSelectionOutlineParitySelfTest");
        const int parity = Application::RunStandaloneSelectionOutlineParitySelfTest(instance);
        if (parity != 0)
            return parity;
        traceStandaloneSelfTest("RunStandaloneSelectionOutlineOwnerCapacitySelfTest");
        if (const int failed = Application::RunStandaloneSelectionOutlineOwnerCapacitySelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneClipboardMergedShutdownSelfTest");
        if (const int failed = Application::RunStandaloneClipboardMergedShutdownSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneMergeReadbackSelfTest");
        if (const int failed = Application::RunStandaloneMergeReadbackSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneCanvasLifetimeShutdownSelfTest");
        if (const int failed = Application::RunStandaloneCanvasLifetimeShutdownSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneCloneReadbackShutdownSelfTest");
        if (const int failed = Application::RunStandaloneCloneReadbackShutdownSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneCloneLayerSourceShutdownSelfTest");
        if (const int failed = Application::RunStandaloneCloneLayerSourceShutdownSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandalonePreparedLayerRowsGroupSelectionSelfTest");
        if (const int failed = Application::RunStandalonePreparedLayerRowsGroupSelectionSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandalonePreparedLayerRowsBoundarySelfTest");
        if (const int failed = Application::RunStandalonePreparedLayerRowsBoundarySelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandalonePreparedLayerRowsInteractionSelfTest");
        if (const int failed = Application::RunStandalonePreparedLayerRowsInteractionSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandalonePreparedLayerRowsRetrySelfTest");
        if (const int failed = Application::RunStandalonePreparedLayerRowsRetrySelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandalonePreparedLayerRowsEditSelfTest");
        if (const int failed = Application::RunStandalonePreparedLayerRowsEditSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandalonePreparedLayerRowsIdentitySelfTest");
        if (const int failed = Application::RunStandalonePreparedLayerRowsIdentitySelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandalonePreparedLayerRowsAccessibilitySelfTest");
        if (const int failed = Application::RunStandalonePreparedLayerRowsAccessibilitySelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandalonePreparedLayerRowsCapacitySelfTest");
        if (const int failed = Application::RunStandalonePreparedLayerRowsCapacitySelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandalonePreparedLayerRowsNotificationSelfTest");
        if (const int failed = Application::RunStandalonePreparedLayerRowsNotificationSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneResponsiveStartupSelfTest");
        if (const int failed = Application::RunStandaloneResponsiveStartupSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneResponsiveSelectionStartupSelfTest");
        if (const int failed = Application::RunStandaloneResponsiveSelectionStartupSelfTest(instance); failed != 0)
            return failed;
        // This fixture owns a scheduler/TLS retirement sink and must precede the main Application owner.
        traceStandaloneSelfTest("RunStandalonePanelWandFollowthroughSelfTest");
        if (const int failed = Application::RunStandalonePanelWandFollowthroughSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneScalarSelectionClosureSelfTest");
        if (const int failed = Application::RunStandaloneScalarSelectionClosureSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneHistoryResidencyStartupSelfTest");
        if (const int failed = Application::RunStandaloneHistoryResidencyStartupSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandalonePathReadContinuationSelfTest");
        if (const int failed = Application::RunStandalonePathReadContinuationSelfTest(instance); failed != 0)
            return failed;
        if (const int failed = Application::RunStandaloneProcessingSelfTest(instance); failed != 0)
            return failed;
        if (const int failed = Application::RunStandaloneLeaseShutdownSelfTest(instance); failed != 0)
            return failed;
        if (const int failed = Application::RunStandaloneLiveShutdownSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandalonePendingDisplaySelfTest");
        if (const int failed = Application::RunStandalonePendingDisplaySelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandalonePendingRasterDisplaySelfTest");
        if (const int failed = Application::RunStandalonePendingRasterDisplaySelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandalonePendingDisplayTransportSelfTest");
        if (const int failed = Application::RunStandalonePendingDisplayTransportSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneCommittedDisplaySelfTest");
        if (const int failed = Application::RunStandaloneCommittedDisplaySelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneUiCancellationCanvasSelfTest");
        if (const int failed = Application::RunStandaloneUiCancellationCanvasSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunPreparedRowPublicationTests");
        if (const int failed = RunPreparedRowPublicationTests(); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneStrokeFinishSelfTest");
        if (const int failed = Application::RunStandaloneStrokeFinishSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneWarpFinishSelfTest");
        if (const int failed = Application::RunStandaloneWarpFinishSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunWarpLiveHostSelfTest");
        if (const int failed = Application::RunWarpLiveHostSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunWarpLiveFaultSelfTest");
        if (const int failed = Application::RunWarpLiveFaultSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunWarpLiveInputSelfTest");
        if (const int failed = Application::RunWarpLiveInputSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunWarpLiveTargetsSelfTest");
        if (const int failed = Application::RunWarpLiveTargetsSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunWarpLiveAdmissionSelfTest");
        if (const int failed = Application::RunWarpLiveAdmissionSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunWarpLiveStaleSelfTest");
        if (const int failed = Application::RunWarpLiveStaleSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneStrokeSampleSelfTest");
        if (const int failed = Application::RunStandaloneStrokeSampleSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneStrokeSampleFaultSelfTest");
        if (const int failed = Application::RunStandaloneStrokeSampleFaultSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneStrokeSampleInputSelfTest");
        if (const int failed = Application::RunStandaloneStrokeSampleInputSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneStrokeSampleAdmissionSelfTest");
        if (const int failed = Application::RunStandaloneStrokeSampleAdmissionSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandaloneStrokeSampleParitySelfTest");
        if (const int failed = Application::RunStandaloneStrokeSampleParitySelfTest(instance); failed != 0)
            return failed;
        if (const int failed = Application::RunStandaloneShutdownSelfTest(instance); failed != 0)
            return failed;
        // These fixtures own processing and an HWND. Run before the main owner installs its TLS sink
        // and registers the shared window class; each fixture joins before the next owner starts.
        traceStandaloneSelfTest("RunSelectionOutlineTimingSelfTest");
        if (const int failed = Application::RunSelectionOutlineTimingSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunOpacityClosureGuardSelfTest");
        if (const int failed = Application::RunOpacityClosureGuardSelfTest(instance); failed != 0)
            return failed;
        traceStandaloneSelfTest("RunStandalonePolygonalPressSelfTest");
        if (const int failed = Application::RunStandalonePolygonalPressSelfTest(instance); failed != 0)
            return failed;
    }
#endif
#if defined(ENABLE_TESTS)
    // Declared before Application so this observation follows its natural destruction.
    const auto selfTestLifetime = wil::scope_exit([selfTest = parsed.selfTest]() noexcept
    {
        if (selfTest)
            std::printf("END self-test.ApplicationLifetime\n");
    });
#endif
    const std::unique_ptr<Application> application{
        new (std::nothrow) Application(instance, forceWarp, parsed.screenshotPath, parsed.screenshotDpi, parsed.demo, parsed.bench)};
    if (! application)
    {
        return 1;
    }

    AppSettings settings;
    std::wstring settingsPath;
    std::optional<FileOutputTarget> settingsTarget;
    std::optional<FileOutputTarget> deferredLegacy;
    wil::unique_hmodule satellite;
    const auto shutdown = wil::scope_exit([&]() noexcept
    {
        application->Shutdown();
        SetStringResourceSatellite(nullptr);
    });
    if (harness)
    {
        settings.theme = ThemePreference::Dark;
    }
    else
    {
        settingsPath = SettingsStore::DefaultPath(kDebugBuild);
        if (! settingsPath.empty())
        {
            SettingsLoadResult loaded = SettingsStore::LoadCold(settingsPath);
            settings                  = std::move(loaded.settings);
            settingsTarget            = std::move(loaded.acceptedTarget);
            deferredLegacy            = std::move(loaded.deferredLegacyTarget);
            if (loaded.status == SettingsLoadStatus::MigrationDeferred)
                OutputDebugStringW(L"Legacy settings are active. Canonical settings migration is deferred.\n");
            if (loaded.status == SettingsLoadStatus::Invalid)
            {
                OutputDebugStringW(loaded.templateWritten ? L"The invalid settings were backed up and the template was saved.\n"
                                                          : L"Settings recovery could not publish the template. The current file was preserved.\n");
            }
            else if (loaded.status == SettingsLoadStatus::Incompatible)
            {
                OutputDebugStringW(L"The settings file uses an unsupported document shape. RedPrism is using defaults.\n");
            }
        }
        satellite.reset(Localization::LoadSatelliteModule(Localization::ExecutableDirectory(), settings.language, Localization::SystemUiLanguages()));
        SetStringResourceSatellite(satellite.get());
    }
    application->UseSettings(std::move(settingsPath), settings, std::move(settingsTarget), std::move(deferredLegacy));

    const HRESULT processing = application->InitializeProcessing();
    if (! harness && SUCCEEDED(processing))
    {
        // A crash last time: say where the report went (nothing is uploaded) and offer its folder.
        if (const std::optional<std::wstring> pending = CrashDumps::TakePending(crashDirectory); pending.has_value())
        {
            const std::wstring message = FormatStringResource(nullptr, IDS_CRASH_PROMPT, pending.value());
            const std::wstring caption = LoadStringResource(nullptr, IDS_APP_TITLE);
            if (MessageBoxW(nullptr, message.c_str(), caption.c_str(), MB_YESNO | MB_ICONWARNING) == IDYES)
            {
                const std::wstring select = L"/select,\"" + pending.value() + L"\"";
                (void)ShellExecuteW(nullptr, L"open", L"explorer.exe", select.c_str(), nullptr, SW_SHOWNORMAL);
            }
        }
        (void)CrashDumps::PruneDumps(crashDirectory, CrashDumps::kKeepNewest);
    }
    int exitCode = 1;
    if (SUCCEEDED(processing))
    {
        const std::span<const std::wstring_view> inputPaths{parsed.inputPaths.data(), parsed.inputPathCount};
        if (parsed.inputPathCount != 0 && ! application->OpenCommandLinePaths(inputPaths))
        {
            OutputDebugStringW(L"Command-line paths could not be queued.\n");
        }
#if defined(ENABLE_TESTS)
        else if (parsed.selfTest)
        {
            const ULONGLONG selfTestStarted = GetTickCount64();
            exitCode                        = application->RunSelfTest();
            std::printf("END self-test.body result=%d elapsed_ms=%llu\n", exitCode, static_cast<unsigned long long>(GetTickCount64() - selfTestStarted));
        }
        else if (parsed.bench != nullptr)
        {
            exitCode = application->RunBenchmark();
        }
#endif
        else
        {
            exitCode = application->Run(showCommand);
        }
    }
    // All modes, including early self-test/bench failures, join before UIA/device/satellite/STA teardown.
#if defined(ENABLE_TESTS)
    const ULONGLONG shutdownStarted = GetTickCount64();
    if (parsed.selfTest)
        std::printf("BEGIN self-test.Shutdown\n");
#endif
    application->Shutdown();
#if defined(ENABLE_TESTS)
    if (parsed.selfTest)
        std::printf("END self-test.Shutdown elapsed_ms=%llu\n", static_cast<unsigned long long>(GetTickCount64() - shutdownStarted));
#endif
    if (exitCode != 0 && ! parsed.selfTest && parsed.bench == nullptr && parsed.screenshotPath == nullptr)
    {
        UINT messageId = IDS_ERROR_START_GENERIC;
        switch (exitCode)
        {
            case 2: messageId = IDS_ERROR_START_WINDOW; break;
            case 5: messageId = IDS_ERROR_START_GRAPHICS; break;
            default: break;
        }
        const std::wstring message = LoadStringResource(nullptr, messageId);
        const std::wstring caption = LoadStringResource(nullptr, IDS_APP_TITLE);
        MessageBoxW(nullptr, message.c_str(), caption.c_str(), MB_OK | MB_ICONERROR);
    }
    return exitCode;
}
} // namespace

_Use_decl_annotations_ int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR command, int showCommand)
{
    MonitorDiagnostics::Initialize();
    const int monitorCommand = MonitorDiagnostics::HandleCommand(command ? command : L"");
    if (monitorCommand >= 0)
        return monitorCommand;
    MonitorDiagnostics::Write(RedMonitor::Severity::Info, L"application starting");
    return RunApplication(instance, showCommand);
}
