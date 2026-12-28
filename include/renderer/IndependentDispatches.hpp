#pragma once
#include "core/Types.hpp"

namespace engine::renderer {

// Only for a write-only initialization kernel. The named buffers must be
// private to the graphics queue and have no earlier use in this recording.
// All consumers in this submission must be downstream of a compute dispatch.
class EarlyCompute
{
public:
    virtual bool CanInitialize(BufferHandle first, BufferHandle second) const = 0;
    virtual bool TryInitialize(uint32_t groups) = 0;
protected:
    virtual ~EarlyCompute() = default;
};

class ComputeWaveSupport
{
public:
    virtual bool HasWaveArithmetic() const = 0;
protected:
    virtual ~ComputeWaveSupport() = default;
};

// Optional command-list capability. Only pipeline/descriptor binds and independent
// compute dispatches belong inside a group. No dispatch may consume another's
// writes. The final barrier publishes all of them before the next consumer.
class IndependentDispatches
{
public:
    class Scope
    {
    public:
        explicit Scope(IndependentDispatches* commands) : commands_(commands)
        {
            if (commands_) commands_->BeginGroup();
        }
        ~Scope() { if (commands_) commands_->EndGroup(); }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        IndependentDispatches* commands_;
    };

protected:
    virtual ~IndependentDispatches() = default;
    virtual void BeginGroup() = 0;
    virtual void EndGroup() = 0;
};

} // namespace engine::renderer
