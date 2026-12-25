#pragma once

#include "DeferredRelease.h"
#include "Document.h"
#include "Jobs.h"
#include "PixelBuffer.h"
#include "SharedPublicationMemory.h"

#include <memory>

#if defined(ENABLE_TESTS)
struct CloneReadbackTestGate;
#endif
// The original source admission stays charged through the live clone stroke and final worker retirement.
// Declare the lease first so the document/pixel owners die before its acknowledgement releases the charge.
#pragma warning(push)
#pragma warning(disable : 4324)
// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626)
struct CloneReadbackState final : DeferredReleaseNode
{
    std::shared_ptr<SharedPublicationMemory> memory;
    SharedRetainedMemoryLease lease; // The CPU layer-source route retains its existing original lease.
    CanvasDocument document;
    PixelBuffer pixels;
    Raster image;
    LayerTransform sourceTransform{};
    Raster composite;
    std::uint64_t opening = 0;
#if defined(ENABLE_TESTS)
    std::shared_ptr<CloneReadbackTestGate> gate;
    std::uint32_t ownerThread = 0;
#endif

    CloneReadbackState() noexcept
    {
        bytes   = kDeferredReleaseThreshold;
        destroy = [](DeferredReleaseNode* node) noexcept { const std::unique_ptr<CloneReadbackState> owned(static_cast<CloneReadbackState*>(node)); };
    }
    ~CloneReadbackState();
    [[nodiscard]] bool HasReservation() const noexcept
    {
        return memory ? memory->IsBound() : static_cast<bool>(lease);
    }
    [[nodiscard]] std::uint64_t ReservationBytes() const noexcept
    {
        return memory ? memory->Bytes() : lease.Bytes();
    }
    struct Retire final
    {
        void operator()(CloneReadbackState* state) const noexcept
        {
            if (state && ! TryDeferRelease(*state, DeferredReleasePolicy::AlwaysOnOwner))
            {
                const std::unique_ptr<CloneReadbackState> owned(state);
            }
        }
    };
};
#pragma warning(pop)

#pragma warning(pop)
