#include "Application.h"

#include "RecordedDocumentReadbackJob.h"
#if defined(ENABLE_TESTS)
#include "Runtime.Tests.CloneReadbackTestGate.h"
#endif

#include <algorithm>
#include <limits>
#include <memory>
#include <new>
#include <utility>

CloneReadbackState::~CloneReadbackState()
{
#if defined(ENABLE_TESTS)
    if (gate)
    {
        gate->retiredOffOwner.store(GetCurrentThreadId() != ownerThread);
        gate->retired.store(true, std::memory_order_release);
    }
#endif
}

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626)
class Application::CloneReadbackJob final : public RecordedDocumentReadbackJob
{
public:
    CloneReadbackJob(Application& owner,
                     HistoryWorkStamp stamp,
                     std::uint64_t opening,
                     DocumentReadAuthority authority,
                     D3D11_BOX region,
                     UtilityReadbackAdmission::Envelope envelope,
                     GpuResidencyReservation reservation) noexcept
        : RecordedDocumentReadbackJob(owner._jobs,
                                      owner._gpuWork,
                                      owner._recordedCommands,
                                      owner._utilityReadback,
                                      owner._graphGpuBudget,
                                      envelope,
                                      std::move(reservation),
                                      region,
                                      owner._renderer.IsWarp()),
          _owner(owner),
          _stamp(stamp),
          _opening(opening),
          _authority(authority),
          _bytes(envelope.cpuBytes)
#if defined(ENABLE_TESTS)
          ,
          _gate(owner._cloneReadbackTestGate),
          _ownerThread(GetCurrentThreadId())
#endif
    {
    }
    ~CloneReadbackJob() override
    {
        if (_payload && ! _payload->memory)
            TransferReadbackOwners(_payload->document, _payload->pixels, _payload->image, _payload->memory);
    }

private:
    [[nodiscard]] bool Current() const noexcept
    {
        const auto* captured = _owner._canvasBrushInput.CapturedContext(_opening);
        return ! _owner._shutdownStarted && _owner._utilityStamp == _stamp && _owner._historyWork.IsCurrent(_stamp) && captured &&
               captured->kind == BrushKind::Clone && captured->cloneAllLayers && _owner._session.IsDocumentReadCurrent(_authority) &&
               _owner._session.ActiveLayerID() == captured->target && ! _owner._session.IsMaskSelected();
    }
    HRESULT CaptureReadbackDocument(CanvasDocument& document) noexcept override
    {
        if (! Current() || _owner._historyWork.CancelRequested(_stamp))
            return E_ABORT;
        try
        {
#if defined(ENABLE_TESTS)
            if (_gate && _gate->throwCaptureFailure)
                throw std::bad_alloc{};
#endif
            _payload.reset(std::make_unique<CloneReadbackState>().release());
            _payload->bytes   = (std::max)(_bytes, kDeferredReleaseThreshold);
            _payload->opening = _opening;
#if defined(ENABLE_TESTS)
            _payload->gate        = _gate;
            _payload->ownerThread = _ownerThread;
#endif
            document = _owner._session.Document().value();
#if defined(ENABLE_TESTS)
            if (_gate)
                _gate->captures.fetch_add(1);
#endif
            return S_OK;
        }
        catch (const std::bad_alloc&)
        {
            return E_OUTOFMEMORY; // Admitted construction boundary; no stroke or history is published.
        }
    }
    HRESULT PrepareReadbackDevice(HRESULT reason) noexcept override
    {
#if defined(ENABLE_TESTS)
        if (_gate)
        {
            _gate->preparations.fetch_add(1);
            if (FAILED(reason))
                _gate->recoveries.fetch_add(1);
        }
        const HRESULT result = _owner.PrepareUtilityDevice(reason);
        if (SUCCEEDED(result) && _gate && _gate->recoveries.load() < _gate->rebindsBeforeCopy)
        {
            if (! PostThreadMessageW(_ownerThread, CloneReadbackTestGate::kMessage, 0, 0))
                return HRESULT_FROM_WIN32(GetLastError());
        }
        return result;
#else
        return _owner.PrepareUtilityDevice(reason);
#endif
    }
    bool ProcessReadbackDetached() const noexcept override
    {
        return true;
    }
    JobResult ProcessReadback(Raster& image, JobContext& context) override
    {
        if (context.cancellation.IsCancelled())
            return {JobStatus::Cancelled};
        if (! image.HasStorage() || image.Format() != RasterFormat::Bgra8888 || image.Width() != _authority.canvasWidth ||
            image.Height() != _authority.canvasHeight)
            return {JobStatus::Failed, E_UNEXPECTED};
#if defined(ENABLE_TESTS)
        if (_gate && _gate->holdAfterCopy)
        {
            _gate->visits.fetch_add(1);
            if (! PostThreadMessageW(_ownerThread, CloneReadbackTestGate::kMessage, 1, 0))
                return {JobStatus::Failed, HRESULT_FROM_WIN32(GetLastError())};
            const HANDLE waits[]{_gate->release.get(), context.shutdownEvent};
            const auto waited = WaitForMultipleObjects(2, waits, FALSE, 10000);
            if (context.cancellation.IsCancelled() || waited == WAIT_OBJECT_0 + 1)
                return {JobStatus::Cancelled};
            return waited == WAIT_OBJECT_0 ? _gate->result : JobResult{JobStatus::Failed, HRESULT_FROM_WIN32(ERROR_TIMEOUT)};
        }
#endif
        return {};
    }
    void ReadbackCompleted(JobResult result, Raster image, std::uint64_t) noexcept override
    {
        HostOutcome outcome = result.status == JobStatus::Cancelled ? HostOutcome::Cancelled
                              : result.status == JobStatus::Failed  ? HostOutcome::Failed
                                                                    : HostOutcome::Succeeded;
        std::int32_t error  = result.error;
        if (! Current())
        {
            outcome = HostOutcome::Stale;
            error   = E_ABORT;
        }
        else if (_owner._historyWork.CancelRequested(_stamp) || _owner._canvasBrushCancelledOpening == _opening)
        {
            outcome = HostOutcome::Cancelled;
            error   = E_ABORT;
        }
        if (_payload)
            _payload->composite = std::move(image);
        if (outcome == HostOutcome::Succeeded)
        {
            if (! _payload)
            {
                error   = E_UNEXPECTED;
                outcome = HostOutcome::Failed;
            }
            else
            {
                TransferReadbackOwners(_payload->document, _payload->pixels, _payload->image, _payload->memory);
                _owner._canvasCloneSample = std::move(_payload);
#if defined(ENABLE_TESTS)
                if (_gate && _gate->observeAdoption)
                    (void)PostThreadMessageW(_ownerThread, CloneReadbackTestGate::kMessage, 2, 0);
#endif
            }
        }
        _owner._utilityTicket.reset();
        _owner._utilityStamp.reset();
        (void)_owner._historyWork.Finish(_stamp);
        _owner.ResumeHostHistory(_stamp, outcome, error);
    }

    Application& _owner;
    const HistoryWorkStamp _stamp;
    const std::uint64_t _opening;
    const DocumentReadAuthority _authority;
    const std::uint64_t _bytes;
#if defined(ENABLE_TESTS)
    const std::shared_ptr<CloneReadbackTestGate> _gate;
    const DWORD _ownerThread;
#endif
    std::unique_ptr<CloneReadbackState, CloneReadbackState::Retire> _payload;
};
#pragma warning(pop)

HRESULT Application::StartCloneReadback(std::uint64_t opening) noexcept
{
    const auto* captured = _canvasBrushInput.CapturedContext(opening);
    const auto& document = _session.Document();
    const auto authority = _session.CaptureDocumentReadAuthority();
    if (! captured || captured->kind != BrushKind::Clone || ! captured->cloneAllLayers || ! captured->cloneOffset || ! document || ! authority ||
        _utilityTicket || _canvasCloneSample || ! _activeHostRequest)
        return E_UNEXPECTED;
    const D3D11_BOX region{0, 0, 0, static_cast<unsigned int>(document->width), static_cast<unsigned int>(document->height), 1};
    auto bytes          = RecordedDocumentReadbackJob::RequiredMemory(region);
    const auto metadata = sizeof(CloneReadbackJob) + sizeof(CloneReadbackState) + 8192ULL + SharedPublicationMemory::OwnershipAllowance();
    const auto maximum  = (std::numeric_limits<std::uint64_t>::max)();
    if (! bytes || metadata > maximum - bytes)
        return HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);
    bytes += metadata;
    UtilityReadbackAdmission::Envelope envelope;
    GpuResidencyReservation reservation;
    RETURN_IF_FAILED(PrepareRecordedUtilityAdmission(document.value(), bytes, envelope, reservation));
    const auto ordinal = _activeHostRequest->ordinal;
    auto stamp         = _historyWork.Begin(_session.DocumentSerial(), ordinal, HistoryWorkKind::Selection);
    if (! stamp && _hostFinishedStamp && _hostFinishedStamp->ordinal == ordinal)
        stamp = _historyWork.Continue(_hostFinishedStamp.value(), _session.DocumentSerial(), HistoryWorkKind::Selection);
    if (! stamp)
        return E_UNEXPECTED;
    _utilityStamp  = stamp;
    HRESULT result = E_OUTOFMEMORY;
    try
    {
        std::unique_ptr<Job> job =
            std::make_unique<CloneReadbackJob>(*this, stamp.value(), opening, authority.value(), region, envelope, std::move(reservation));
        JobTicket ticket;
        result = _jobs.Submit(job,
                              {.kind                  = JobClass::Stroke,
                               .serialKey             = _session.DocumentSerial(),
                               .memoryBytes           = envelope.cpuBytes,
                               .deferredRetirement    = true,
                               .allowMemoryWaiting    = true,
                               .reserveRetainedMemory = true},
                              ticket);
        if (SUCCEEDED(result))
            _utilityTicket = ticket;
    }
    catch (const std::bad_alloc&)
    {
        // Descriptor admission fails before source capture or GPU recording; preserve the accepted receipt.
    }
    if (FAILED(result))
    {
        (void)_historyWork.Finish(stamp.value());
        _hostFinishedStamp = stamp;
        _utilityStamp.reset();
        return result;
    }
    _hostCommitStamp       = stamp;
    _hostAfterPrerequisite = HostStage::CanvasBrush;
    return S_OK;
}
