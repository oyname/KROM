#pragma once

namespace engine::renderer {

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
