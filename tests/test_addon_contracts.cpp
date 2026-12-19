// This target is intentionally independent of all production render features.
#include "NullDevice.hpp"
#include "renderer/FeatureRegistry.hpp"
#include "renderer/ShaderRuntime.hpp"
#include <cstdio>
#include <string>
#include <vector>

using namespace engine::renderer;

namespace {
using Trace = std::vector<std::string>;

struct Feature : IEngineFeature
{
    Feature(std::string_view id, Trace& log) : name(id), trace(log) {}
    std::string name;
    Trace& trace;
    std::vector<FeatureID> required;
    std::vector<FeatureID> optional;
    std::vector<FeatureID> GetOptionalDependencies() const override { return optional; }
    std::string_view GetName() const noexcept override { return name; }
    FeatureID GetID() const noexcept override { return FeatureID::FromString(name); }
    std::vector<FeatureID> GetDependencies() const noexcept override { return required; }
    std::vector<SceneBindingClaim> claims;
    void Register(FeatureRegistrationContext& context) override
    {
        for (auto claim : claims)
            context.RegisterSceneBinding(claim);
    }
    bool Initialize(const FeatureInitializationContext&) override
    {
        trace.push_back(name);
        return true;
    }
    void Shutdown(const FeatureShutdownContext&) override { trace.push_back("-" + name); }
};

#define REQUIRE(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return false; } } while (false)

bool CheckRegistry(const FeatureInitializationContext& context)
{
    Trace trace;
    FeatureRegistry registry;
    auto consumer = std::make_unique<Feature>("consumer", trace);
    consumer->required.push_back(FeatureID::FromString("provider"));
    REQUIRE(registry.AddFeature(std::move(consumer)));
    REQUIRE(!registry.InitializeAll(context));
    REQUIRE(trace.empty());
    REQUIRE(registry.AddFeature(std::make_unique<Feature>("provider", trace)));
    REQUIRE(registry.InitializeAll(context));
    REQUIRE((trace == Trace{"provider", "consumer"}));
    registry.ShutdownAll({});
    REQUIRE((trace == Trace{"provider", "consumer", "-consumer", "-provider"}));

    for (bool present : {false, true})
    {
        trace.clear();
        FeatureRegistry ordered;
        auto dependent = std::make_unique<Feature>("dependent", trace);
        dependent->optional.push_back(FeatureID::FromString("optional"));
        REQUIRE(ordered.AddFeature(std::move(dependent)));
        if (present)
            REQUIRE(ordered.AddFeature(std::make_unique<Feature>("optional", trace)));
        REQUIRE(ordered.InitializeAll(context));
        REQUIRE(trace == (present ? Trace{"optional", "dependent"} : Trace{"dependent"}));
        ordered.ShutdownAll({});
    }

    FeatureRegistry cycle;
    auto first = std::make_unique<Feature>("first", trace);
    auto second = std::make_unique<Feature>("second", trace);
    first->optional.push_back(second->GetID());
    second->required.push_back(first->GetID());
    REQUIRE(cycle.AddFeature(std::move(first)));
    REQUIRE(cycle.AddFeature(std::move(second)));
    REQUIRE(!cycle.InitializeAll(context));

    auto accept = [&](SceneBindingClaim claim) {
        FeatureRegistry bindings;
        auto a = std::make_unique<Feature>("a", trace);
        auto b = std::make_unique<Feature>("b", trace);
        a->claims.push_back({DescriptorType::ShaderResource, 18u, 2u});
        b->claims.push_back(claim);
        if (!bindings.AddFeature(std::move(a)) || !bindings.AddFeature(std::move(b)))
            return false;
        const bool ok = bindings.InitializeAll(context);
        bindings.ShutdownAll({});
        return ok;
    };
    REQUIRE(accept({DescriptorType::ShaderResource, 20u, 4u}));
    REQUIRE(!accept({DescriptorType::ShaderResource, 19u, 2u}));
    REQUIRE(!accept({DescriptorType::ShaderResource, 17u}));
    REQUIRE(!accept({DescriptorType::ShaderResource, 20u, UINT32_MAX}));
    REQUIRE(!accept({DescriptorType::ShaderResource, 24u}));
    REQUIRE(accept({DescriptorType::StorageBuffer, 24u, 4u}));
    REQUIRE(!accept({DescriptorType::StorageBuffer, 24u, 1u, ShaderStageMask::Compute}));
    return true;
}
} // namespace

int main()
{
    null_backend::NullDevice device;
    ShaderRuntime runtime;
    if (!device.Initialize({}) || !runtime.Initialize(device))
        return 1;
    const bool success = CheckRegistry({device, runtime});
    runtime.Shutdown();
    device.Shutdown();
    if (success)
        std::puts("Add-on contracts passed");
    return success ? 0 : 1;
}
