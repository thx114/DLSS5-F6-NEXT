#pragma once
#include <atomic>

class StreamlineDeviceStartup
{
    enum class Phase { Cold, Initializing, Unbound, Binding, Ready, Failed };
    std::atomic<Phase> phase{Phase::Cold};
    std::atomic<void*> firstDevice{nullptr};
    std::atomic<void*> secondDevice{nullptr};

public:
    void ObserveDevice(void* device) noexcept
    {
        void* empty = nullptr;
        if (device && !firstDevice.compare_exchange_strong(empty, device) && empty != device) {
            empty = nullptr;
            secondDevice.compare_exchange_strong(empty, device);
        }
    }

    bool Ready() const noexcept { return phase.load() == Phase::Ready; }

    template<class Init, class Bind>
    bool Ensure(void* device, bool deferred, Init init, Bind bind)
    {
        if (!device) return false;
        auto state = phase.load();
        if (state == Phase::Cold && phase.compare_exchange_strong(state, Phase::Initializing)) {
            try { state = init() ? Phase::Unbound : Phase::Failed; }
            catch (...) { phase.store(Phase::Failed); throw; }
            phase.store(state);
        }
        if (deferred && secondDevice.load() != device) return false;
        if (state == Phase::Ready) return true;
        if (state != Phase::Unbound) return false;
        if (!phase.compare_exchange_strong(state, Phase::Binding)) return state == Phase::Ready;
        bool bound;
        try { bound = bind(); }
        catch (...) { phase.store(Phase::Unbound); throw; }
        phase.store(bound ? Phase::Ready : Phase::Unbound);
        return bound;
    }
};
