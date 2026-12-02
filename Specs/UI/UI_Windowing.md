# RedPrism windowing and host command line

Status: current normative product contract
Last reviewed: 2026-10-21
Owner: `Application` HWND, DPI, and `RedPrism/CommandLine.h`

## Scope

This specification owns the top-level window, Per-Monitor-V2 DPI, occlusion/power interaction with the message loop,
and the host command line. Direct3D device and swap-chain ownership remain in `Renderer`
([`Core/Core_Architecture.md`](../Core/Core_Architecture.md)).

The terms **MUST**, **MUST NOT**, **SHOULD**, and **MAY** are normative.

## Process DPI

- The application MUST run as Per-Monitor-V2 DPI aware. `RedPrism/app.manifest` is the persistent declaration.
  `wWinMain` MUST request `DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2` before creating an HWND.
- The default titled-window client canvas is **1280×800** logical pixels at `USER_DEFAULT_SCREEN_DPI` (96). Physical
  client size is `MulDiv(logicalSize, monitorDpi, 96)`.
- Initial outer size MUST use `AdjustWindowRectExForDpi` for `WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN` and
  `WS_EX_APPWINDOW | WS_EX_NOREDIRECTIONBITMAP`.
- After HWND creation, `GetDpiForWindow` MUST correct the outer size before the window is shown, so a shell-selected
  monitor whose DPI differs from the system DPI does not keep the wrong client area.
- `WM_DPICHANGED` MUST apply the suggested rectangle with `SetWindowPos` (`SWP_NOZORDER | SWP_NOACTIVATE`) and
  invalidate one frame.

## Window

| Item | Required |
| --- | --- |
| Class | `RedPrism.Window` |
| Title | `RedPrism` |
| Icon | The embedded `RedPrism/res/RedPrism.ico` supplies the large and small window-class icons; the same resource is visible on the executable. |
| Style | `WS_OVERLAPPEDWINDOW \| WS_CLIPCHILDREN` |
| Extended | `WS_EX_APPWINDOW \| WS_EX_NOREDIRECTIONBITMAP` |
| Binding | `Application*` at `WM_NCCREATE`; destroy via `wil::unique_hwnd::reset()` |
| Background | `WM_ERASEBKGND` returns 1; no GDI fill |
| Paint | `WM_PAINT` invalidates one coalesced GPU frame and `ValidateRect`; no `Present` |
| Close | `WM_CLOSE` asks for a document with unsaved work ([`UI_ApplicationChrome.md`](UI_ApplicationChrome.md) Files), then shuts the renderer down and resets the HWND. A close that arrives while another window-procedure call is on the stack (a modal loop: a dialog, a message box, a menu, a caption drag) or inside a chrome dispatch MUST wait: it is posted again once the outermost call returns, so the chrome is never destroyed under its own stack and one prompt never opens over another |
| Session end | See below |
| Pointer loss | See below |
| Minimum size | `WM_GETMINMAXINFO` keeps the client at least the rail, a 200 DIP canvas, the splitter and the minimum layers panel wide, and the menu, tabs, tool header, a 200 DIP canvas and the status strip tall, at the window's DPI (or the `--dpi` layout DPI) |
| Presentation | The window owns visibility, minimize state and DWM cloak notifications. It observes session display power through `GUID_SESSION_DISPLAY_STATUS` and system suspend and resume through `WM_POWERBROADCAST`. The frame scheduler waits on events while presentation is unavailable. The screenshot and bounded `ui-smoke` correctness harnesses can draw with the display off. |
| Adapter follow | `WM_EXITSIZEMOVE`, `WM_DISPLAYCHANGE`, and `WM_DPICHANGED` call `EnsureDeviceForWindowMonitor` |

No chrome child HWND is created over the swap chain. Common file dialogs (`IFileDialog`) are allowed from C7; they are
not chrome.

### Session end

- `WM_QUERYENDSESSION` for a document with unsaved work (the save prompt's test) MUST NOT return TRUE at once unless
  the end is critical (`ENDSESSION_CRITICAL`): it calls `ShutdownBlockReasonCreate` with `IDS_SHUTDOWN_UNSAVED`,
  returns FALSE and posts the save prompt (`kEndSessionMessage`), which runs like a close (after any modal loop has
  unwound). A second request while the prompt waits is refused again without a second prompt. Quiet runs never ask
  unless the self-test answers.
- The posted prompt carries the session-end generation. An old message cannot prompt for a later request.
  Failed continuation admission destroys this request's reason and preserves the document. A critical query
  returns TRUE even while a previous ordinary request remains pending.
- Save (when it saved) or Don't Save destroys the reason and closes the window without asking again, and Windows goes
  on ending the session; Cancel destroys the reason and keeps the window.
- Save before close waits for successful color settlement and write completion. Failed, cancelled or stale
  prerequisites suppress the close; `WM_ENDSESSION(FALSE)` invalidates this generation's late continuation.
- `WM_ENDSESSION(TRUE)` saves the settings as a close does ([`Core_Settings.md`](../Core/Core_Settings.md)): the
  process may end as soon as it returns. `WM_ENDSESSION(FALSE)` (the end was cancelled) destroys the reason, and a
  prompt still waiting or showing no longer closes the window.
- File-write session-end policy is additional to the unsaved-document policy; see [Job activity and end-session policy](#job-activity-and-end-session-policy).

### Pointer loss

Capture, focus and activation loss end every pointer interaction, as the legacy canvas does when it resigns first
responder: `WM_CAPTURECHANGED` (another window or the system took the pointer; the window's own release at
button-up is not a loss), `WM_CANCELMODE` (a dialog or message box is about to show; DefWindowProc then releases the
capture), `WM_KILLFOCUS` and `WM_ACTIVATEAPP(FALSE)`. A brush stroke or warp keeps what it painted, as a release
would; a transform drag goes back to where it started (a drag-only edit drops, an Alt-drag's duplicate with it);
marquee and freehand outlines drop while a polygonal one stays; an outline move keeps its place; lifted pixels and a
shape draft drop; crop, gradient and eyedropper drags stop where they are; Space panning ends (its key-up goes
elsewhere); and DxUi receives `PointerAction::Cancel` then `Leave`, so its own drags restore (the layers splitter
goes back to its start). `WM_KILLFOCUS` and `WM_ACTIVATEAPP(FALSE)` also take the keyboard back from the menu bar a
tapped Alt or F10 gave it ([`UI_ApplicationChrome.md`](UI_ApplicationChrome.md) "Menus and accelerators").
`WM_MOUSELEAVE` reaches the canvas as well as DxUi's hover (the tip circle goes, a drag
without a capture ends); while a drag holds the capture, leaving the window does not end it. Quiet runs (the
self-test, screenshots, the benchmark) drive the pointer synthetically from a hidden window whose capture follows no
real button, so Windows may take it back whenever the user's mouse moves: they honor only the losses their own thread
sends (`InSendMessage` false), never a change another thread or process reports.

Debug and Release use the same titled window. There is no XENEON-only placement path and no missing-display prompt.

### Job pump and shutdown

`Application` owns the `JobScheduler`. Each outer loop pass pumps queued messages, drains worker completions on the
UI thread, then runs at most one queued UI action. Completion application and UI actions do not recurse from a
nested window/control dispatch; reentrant completion-drain and UI-action calls are ignored. UI actions may enter a modal loop only after
revalidating their captured target, and the modal loop cannot recursively drain jobs. The scheduler wake event is
waited with the message queue while idle, hidden or suspended, and with the frame-latency object while waiting to
render. A scheduler wake returns control to the outer pump so hidden/suspended completions are still drained.
`SettleJobs` is reserved for harness/headless use, not a UI command.

The outer pump and `WindowProcedure` have separate optional timing scopes. They measure inclusive wall time;
nested/modal dispatch is included and the two duration streams overlap. Completion apply and deferred UI
actions have their own scopes. No timer or extra wakeup is introduced; details and ETW fields are specified in
[`Core_PerformanceAndResources.md`](../Core/Core_PerformanceAndResources.md#ui-duration-instrumentation).

On shutdown, the application requests cancellation and hides the window before joining scheduler workers. It keeps
their inputs and dependent owners alive until they return, drops undelivered callbacks, then tears down chrome,
renderer/device, HWND and localization/COM state. A shutdown request from inside a job UI callback is deferred
until that callback returns.
Completion-suppressed sampler jobs retain their original ticket, source and history stamp through the scheduler's
worker/retirement join. The join is their shutdown acknowledgement; only then does the host clear that ticket,
finish the exact stamp and sweep scalar openings. Normal completion remains the ordinary acknowledgement path.

### Job activity and end-session policy

The application observes scheduler submissions, progress and retirements on the UI thread. One timer targets the
oldest foreground job's 250 ms deadline; it is killed before handling its message. Progress/completion events
update the indicator without periodic polling. Already-queued timer messages revalidate current activity and cannot
revive a completed job. Shutdown removes the timer and clears its fixed-capacity activity state.

`GetEndSessionWorkPolicy` is the tested policy used by production file flows. Flags may overlap; each row contributes
its action:

| Work | Noncritical query | Critical query | Confirmed session end |
| --- | --- | --- | --- |
| Project save queued or writing | Block with localized saving reason | Allow | Wait for its worker event within the shared 1500 ms total budget |
| Export writing | Block with localized saving reason | Allow | Wait for its worker event within the shared 1500 ms total budget |
| Export in readback | No work-specific block; continue the existing unsaved-document check | Allow | Cancel readback if cancellation wins the atomic worker-entry boundary; otherwise the entered writer is covered above |
| Clipboard transfer | No work-specific block; continue the existing unsaved-document check | Allow | Cancel the exact ticket and current stamp; do not wait |
| None of these | Existing unsaved-document policy | Allow | No worker-write wait |

A saving block takes precedence over an earlier pending unsaved-document prompt without replacing that prompt's
generation. The existing unsaved-document policy remains in force: a modified document still refuses an ordinary
query (unless it is critical) and posts the existing prompt when no file writer takes precedence.

`WM_ENDSESSION(TRUE)` cancels export readback only if its atomic transition to Writing has not already succeeded,
and requests cancellation of the exact clipboard ticket/current stamp. A file-writer wait uses the same total 1500 ms
deadline across Save and export. It waits on the worker event only: it pumps no messages, applies no completion or
receipt, performs no GPU work, and grants no saved-revision or publication authority. Timeout requests cancellation
of the exact writer ticket/current stamp while retaining the original job, event, result and reservation until
ordinary acknowledgement or shutdown join. `WM_ENDSESSION(FALSE)` clears the session-end block/prompt state and
cancels and waits for no worker.

HostTests enumerates all 32 pure-policy combinations including the critical flag. The actual-message file matrix has
108 assertions across 12 cases; the protocol suite has 16 assertions. The clipboard matrix has 48 assertions across
six cases. Fresh qualification of the registered file-writer controls is recorded in
[P1FileSessionEnd](../TestRuns/P1FileSessionEnd_2026-10-06.md). The earlier
clipboard oracle passed its 48 controls in Debug r275; Release r276 failed a combined publication-counter
assertion. The current, repaired oracle permits the supported pre-Empty Busy retry and verifies that acquisition
count does not increase after Empty; production retry behavior is unchanged;
fresh qualification is recorded in [P1ClipboardSessionEnd](../TestRuns/P1ClipboardSessionEnd_2026-10-06.md). Full
configuration/native/resource and measured P1/G1 qualification remains required. Details live in
[`Testing_Validation.md`](../Testing/Testing_Validation.md).

## Command line

Every switch is declared once in `RedPrism/CommandLine.h`. `--help`, `-h`, `/?`, and `-?` print the catalog and exit 0
before any other switch is applied: to the parent console (a GUI process attaches), to redirected stdout as UTF-8, or,
without either, a message box. `--self-test` suppresses the message box (debugger output only). Preflight recognizes
switches only before `--` and skips separate switch values, so a path/value named `--help` or `--self-test` is not
a switch.

The first unknown token is a command-line error (exit 2, `Unknown argument "<token>". Run RedPrism.exe --help for the
command line.`) shown the same way.

Ordinary runs accept up to 256 positional paths of at most 32767 UTF-16 units each. Order is preserved;
leading `-` requires `--`, after which every token is positional. Empty/null/overlong arguments, excessive
path counts, invalid switches and positional paths mixed with diagnostic/harness modes are refused before
Application construction. Parsing is atomic: failure preserves the previous output value. The parser probes
no filesystem. Startup copies all path views into a request admitted under the host input byte budget, then
queues it only after the initial document exists, binding that document serial before normal interaction.
It follows the ordered OpenPaths flow. Owned paths are released on admission failure or shutdown; failure to
own/admit startup paths fails startup locally.

| Switch | Behavior |
| --- | --- |
| *(none)* | Create the titled Direct3D 11 window and run the idle message loop |
| `--warp` | Force WARP (Microsoft Basic Render Driver) |
| `--isa scalar\|sse2\|avx2\|avx512\|neon` | Force a CPU kernel tier before worker startup. Missing, empty, duplicate, unknown and `auto` values are refused. Unsupported or unimplemented tiers exit 2 with a localized diagnostic before creating the application. Currently only Scalar is implemented; no override selects Auto, which selects Scalar. |
| `--self-test` | Create the titled window **hidden**, force WARP, assert the DPI-adjusted 1280×800 logical client, composite DxUi chrome, prove visible surface then 0 when hidden, exit 0 |
| `--capture <png>` (also `--screenshot <png>`) | Show the titled window without activating it, present chrome and the canvas (including while the display is off or the window is hidden or cloaked), start the capture delay after the first frame that reached the display, capture through Windows.Graphics.Capture, exit 0, 8 when this system cannot capture a window (`E_NOTIMPL`, the capture API absent) or 9 when the capture failed or never happened |
| `--dpi 96\|144` | Override layout DPI and the 1280×800 logical client scale for `--screenshot` |
| `--bench brush` | Run the brush benchmark on the selected device and exit |
| `--bench kernels` | Run the CPU kernel benchmark at 3840×2160 with 10 samples, without creating a window or initializing the GPU |
| `--bench kernels45` | Run the CPU kernel benchmark at 8192×5464 with 10 samples, without creating a window or initializing the GPU |
| `--bench kernels-smoke` | Run the CPU kernel benchmark at 32×24 with 2 samples, without creating a window or initializing the GPU; this smoke run is not a performance measurement |
| `--bench buffers`, `--bench buffers45` | Compare ten alternating copy/adopt pairs for Levels, Hue/Saturation and uniform noise at 4K or 45 MP, checking identical outputs; no window or GPU |
| `--bench ui`, `--bench ui45`, `--bench ui100`, `--bench ui-smoke` | Measure 15 validated commands through the real application loop on 4K, 45 MP, 100 MP, or a 64×48 smoke fixture; one warmup, then 10 runs (2 for smoke). Smoke has no timing threshold. See [`Testing_Benchmarks.md`](../Testing/Testing_Benchmarks.md). |
| `--crash-probe <directory>` | Run the crash-handling probe using `<directory>` for its dump and pending marker. |
| `--crash-probe-worker` | Fault two private-pool threads in this process; requires `--crash-probe <directory>`. The two switches may appear in either order. |
| `--help` | Print the catalog and exit 0 |

Test-enabled builds list `--self-test`, `--crash-probe` and `--crash-probe-worker`. Production help omits
them and production invocations refuse them with exit 2. Benchmarks and both capture spellings ship.
`--self-test` without `--warp` still uses WARP, and it must refuse a non-WARP device with exit 5.

Exit codes: 0 ok, 1 allocation, 2 command line or window, 5 graphics (including a frame loop that stopped drawing
after repeated failures; the window closed through the save prompt), 8 screenshot capture unsupported, 9 screenshot
capture failed.

## Self-test window checks

The initial hidden self-test/benchmark and screenshot fixture resize uses `SWP_NOSENDCHANGING` together with `SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE`. This preserves the specified off-screen client canvas when a CI desktop is smaller than the fixture, without changing the display mode. Subsequent window messages and ordinary visible-window startup retain their normal minimum/maximum tracking policy. The independent Win32 preflight is a geometry check; it does not replace application, rendering, capture or performance qualification.


Before initializing the renderer, `--self-test` MUST verify:

- `GetDpiForWindow` is non-zero
- style includes `WS_CLIPCHILDREN`
- extended style includes `WS_EX_NOREDIRECTIONBITMAP`
- client size equals the 1280×800 logical canvas scaled to that DPI

The hidden self-test records the actual DPI, styles, client/outer rectangles, requested default outer size,
monitor/work rectangles and OS maximum-track metrics before evaluating these checks. Failed Win32 rectangle
queries retain their error codes. Diagnostics MUST NOT relax the default-size assertion or infer which of its
combined predicates failed without the recorded values.

Synthetic document-pointer scenarios MUST explicitly frame their intended document region inside the canvas hole.
At 100% zoom a centered 1280×800 document is larger than the 96-DPI canvas area; document-space points such as
(40, 40) can otherwise map outside the input surface. The selection, brush, retouch and pixel-edit fixtures use
an actual-pixel viewport anchored at the document origin, preserving every literal selection/pixel assertion.
Independent viewport controls cover 96/144/216-DPI canvas sizes and prior zoom/pan state. This harness framing
does not change ordinary window sizing, production pan/zoom, display settings or pointer-loss handling.

## Validation

```powershell
.\test.ps1 -Platform x64 -Configuration Debug
```

`HostTests` pins the catalog. `test.ps1` runs `--help` with redirected stdout, rejects `--no-such-switch` with exit 2,
runs hidden `--self-test --warp`, and captures `--screenshot --dpi 96` and `--dpi 144` without stealing focus. The
self-test sends `WM_CLOSE` from inside a chrome command callback (the window and the chrome survive, and the close is
posted once the click has returned), sends `WM_QUERYENDSESSION` to a modified document (refused with the block
reason, the posted prompt's Cancel keeps the window, Don't Save posts a close that does not ask again, a critical end
is allowed) and `WM_ENDSESSION(TRUE)` (the settings file is written), and sends `WM_CAPTURECHANGED`, `WM_KILLFOCUS`,
`WM_ACTIVATEAPP` and `WM_MOUSELEAVE` mid-gesture (a stroke commits, a Move drag goes back, a splitter drag
restores, Space panning ends).

### Sampler Escape while admission waits

Escape on a live sampler MUST seal accepted input and release its pointer gesture/capture immediately,
including while the original scheduler ticket awaits memory admission. It requests cancellation without
publishing or releasing unfinished source/row/GPU owners. The selected receipt, ticket, history barrier and
reservation survive until acknowledgement; then the original receipt reports cancellation and joined cleanup
drains all opening references. Previously published color remains selected. No source is captured on refusal
or cancellation before admission; palette, document and history stay unchanged in that case.

## Selected preserving marquee messages

Under the explicit selection-press gate, Rectangle/Ellipse Add/Subtract Down records a fixed descriptor
before source capture. Ordered Move/Up/Lost remain attached to its original history barrier and prefix.
Changing live kind/mode preferences cannot rewrite an accepted Down; Up contributes AA only. Refused
admission performs no geometry capture, stale target preserves foreign state, and joined Close suppresses
useful completion while retaining borrowed owners until acknowledgement. No ordinary activation follows
from the selected gate's Release/ASan proof.

## Selected cursor worker messages

Pointer leave invalidates the selected cursor request before the capture-related early return. The
existing focus/capture/cancel interaction cleanup also invalidates it. Cancellation retains the original
ticket until acknowledgement, including before source capture. A visible successful completion may
post `WM_SETCURSOR` only to its own still-visible window when that window is under the actual pointer.
Workers perform no window access. Joined shutdown acknowledges captured work after worker retirement
and cannot restart a closed request state. The selected route remains gated pending ordinary activation.

## Selected Polygonal native input

The selected test-only Polygonal owner consumes actual Win32 Down/Up, hover and paired key transitions.
Up preserves a drawing draft; Enter may be captured before original controller admission. Provisional
near-first/double-click closure waits for ordered replay and retains its own receipt. Capture/writer
cleanup belongs to original completion or scheduler join; a generic cancellation path MUST NOT drop the
input/prepared writer while the original job can still access it. Pointer leave that keeps a Polygonal
draft retains that original owner. The gate remains disabled for ordinary input pending complete scope,
view/device, full-profile and latency qualification.


### Polygonal live view and pointer leave

Queued Zoom In/Out during a selected live Polygonal drawing changes the viewport while retaining its
original ticket, prepared writer, committed selection and history. Subsequent native corner coordinates
use the current viewport mapping; already captured document coordinates and drawing mode stay unchanged.
Native `WM_MOUSELEAVE` without capture clears hover tracking and the transient pointer drag while retaining
the original drawing owner/draft. Reentry continues that same prepared writer. Terminal selection/history
and joined refunds keep their existing rules. These input invariants do not qualify complete DPI/device/
hidden-display scope, ordinary activation or measured presentation latency.


### Selected Polygonal terminal and DPI-message validation

Native Escape, Backspace-to-zero, two-corner near-first and true double-click handling preserve original
job/input/history ownership in the selected Polygonal caller. A mode callback preserves its captured mode.
Before accepting drawing input, the DPI fixture establishes normally tracked window bounds with a
non-activating resize; its contained DPI suggestion and restored rectangle use those accepted bounds.
The DPI fixture uses a screenshot-DPI override plus native `WM_DPICHANGED`, restores the override and window
bounds, and verifies that the same writer survives with unchanged committed state. This is harness-DPI
message-path evidence; actual monitor transitions, widget interaction and ordinary activation remain
separate gates. [Evidence](../TestRuns/P1PolygonalTerminal_2026-10-18.md).


### Polygonal draft and chrome pointer release

A parked selected Polygonal journal cannot consume the Up belonging to an outside-canvas chrome press. Forward it
to DxUi before reserving any Polygonal ordinal/raw input, unless the original owns a canvas left press. A canvas
press released outside retains its original capture/terminal rules. This changes no DxUi dependency or API.
The actual header-button regression uses the public UIA tree and real HWND Down/Up dispatch; the selected gate
remains disabled for ordinary input. [Evidence](../TestRuns/P1PolygonalHeaderWidget_2026-10-19.md).
