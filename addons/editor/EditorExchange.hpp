#pragma once
#include "addons/editor/EditorCommands.hpp"
#include <map>
#include <tuple>

namespace engine::renderer::addons::editor::exchange {

using Key = std::tuple<std::string, std::string, std::string>; // GUID, component, field
struct Snapshot
{
    std::string scene, project;
    std::map<Key, std::string> values;
    std::map<std::string, EntityID> entities;
    size_t skipped = 0;
};

struct Change
{
    Key key;
    std::string before, after, local;
    bool conflict;
    bool operator==(const Change&) const = default;
};

Snapshot Capture(EditorFrameContext& ctx);
std::string Export(const Snapshot& base, const Snapshot& now);
bool Preview(const Snapshot& now, const std::string& data, std::vector<Change>& changes);
bool Apply(EditorFrameContext& ctx, const std::string& data, const std::vector<Change>& preview);
void Draw(EditorFrameContext& ctx, bool& open);

} // namespace engine::renderer::addons::editor::exchange
