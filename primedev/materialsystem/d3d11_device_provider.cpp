#define NORTHSTAR_D3D11_PROVIDER_IMPL
#include "materialsystem/d3d11_device_provider.h"

#include <mutex>

namespace
{
//  The provider is process local.
//
//  A single mutex guards the published state, so the device and the immediate
//  context are always published and observed together. The lock is only held
//  for the few instructions of a copy: never across a D3D call and never
//  across the reset callback.
//
//  The pending slots hold what the owner published. The pair that consumers
//  observe is only valid when both slots are filled, so a half published pair
//  is never handed out.
struct ProviderState
{
    std::mutex mutex;

    ID3D11Device* pendingDevice = nullptr;
    ID3D11DeviceContext* pendingContext = nullptr;

    NS::D3D11::DeviceResetCallback resetCallback = nullptr;
};

ProviderState& GetProviderState()
{
    //  The state is constant initialised, so it is safe to use it from any
    //  translation unit without relying on the static initialisation order.
    static ProviderState state;
    return state;
}

//  The result of a publish operation, to be reported to the reset callback
//  after the provider lock has been released.
struct Transition
{
    NS::D3D11::DevicePair previous;
    NS::D3D11::DevicePair current;
    NS::D3D11::DeviceResetCallback callback = nullptr;
};

//  Builds the pair that consumers observe.
//
//  A pair is only published when the device and the immediate context are both
//  present: everything else is the fail-closed state.
NS::D3D11::DevicePair BuildPublishedPair(ID3D11Device* device, ID3D11DeviceContext* context)
{
    NS::D3D11::DevicePair pair;
    if (!device || !context)
        return pair;

    pair.device = device;
    pair.context = context;
    return pair;
}

//  Applies a new set of pending slots and reports what changed.
//
//  The caller has to hold state.mutex.
Transition ApplyPendingLocked(ProviderState& state, ID3D11Device* device, ID3D11DeviceContext* context)
{
    Transition transition;

    //  What consumers observed before this change.
    transition.previous = BuildPublishedPair(state.pendingDevice, state.pendingContext);

    state.pendingDevice = device;
    state.pendingContext = context;

    //  What consumers observe now.
    transition.current = BuildPublishedPair(state.pendingDevice, state.pendingContext);

    //  The observable pair only changed when the published pair changed.
    //  Publishing the other half of a half filled pair does not change what
    //  consumers observe, so it does not notify the reset callback.
    if (transition.previous.device != transition.current.device || transition.previous.context != transition.current.context)
        transition.callback = state.resetCallback;

    return transition;
}

//  Invokes the reset callback outside of the provider lock, so that the
//  callback may call back into the provider.
void NotifyReset(const Transition& transition)
{
    if (transition.callback)
        transition.callback(transition.previous, transition.current);
}
} // namespace

namespace NS::D3D11
{
void SetDeviceAndContext(ID3D11Device* device, ID3D11DeviceContext* context)
{
    ProviderState& state = GetProviderState();

    Transition transition;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        transition = ApplyPendingLocked(state, device, context);
    }
    NotifyReset(transition);
}

void SetDevice(ID3D11Device* device)
{
    ProviderState& state = GetProviderState();

    Transition transition;
    {
        std::lock_guard<std::mutex> lock(state.mutex);

        //  The immediate context of the previous device is dropped: it
        //  belongs to that device and must never be paired with a different
        //  one. Until a matching context is published the provider stays in
        //  the fail-closed state.
        transition = ApplyPendingLocked(state, device, nullptr);
    }

    NotifyReset(transition);
}

void SetDeviceContext(ID3D11DeviceContext* context)
{
    ProviderState& state = GetProviderState();

    Transition transition;
    {
        std::lock_guard<std::mutex> lock(state.mutex);

        //  The context is paired with the currently published device.
        transition = ApplyPendingLocked(state, state.pendingDevice, context);
    }

    NotifyReset(transition);
}

void Clear()
{
    ProviderState& state = GetProviderState();

    Transition transition;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        transition = ApplyPendingLocked(state, nullptr, nullptr);
    }

    NotifyReset(transition);
}

void ClearDevice()
{
    ProviderState& state = GetProviderState();

    Transition transition;
    {
        std::lock_guard<std::mutex> lock(state.mutex);

        //  The immediate context belongs to the device that is cleared, so it
        //  is dropped with it.
        transition = ApplyPendingLocked(state, nullptr, nullptr);
    }

    NotifyReset(transition);
}

void ClearDeviceContext()
{
    ProviderState& state = GetProviderState();

    Transition transition;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        transition = ApplyPendingLocked(state, state.pendingDevice, nullptr);
    }

    NotifyReset(transition);
}

NS::D3D11::DevicePair Get()
{
    ProviderState& state = GetProviderState();

    std::lock_guard<std::mutex> lock(state.mutex);

    return BuildPublishedPair(state.pendingDevice, state.pendingContext);
}

ID3D11Device* GetDevice()
{
    return Get().device;
}

ID3D11DeviceContext* GetDeviceContext()
{
    return Get().context;
}

bool IsConfigured()
{
    return Get().IsValid();
}

void SetDeviceResetCallback(NS::D3D11::DeviceResetCallback callback)
{
    ProviderState& state = GetProviderState();

    std::lock_guard<std::mutex> lock(state.mutex);

    state.resetCallback = callback;
}
} // namespace NS::D3D11
