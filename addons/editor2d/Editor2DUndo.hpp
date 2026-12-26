#pragma once
// =============================================================================
// KROM Engine - addons/editor2d/Editor2DUndo.hpp
// Undo of the 2D inspector cards (ImGui builds only).
// =============================================================================
#include "addons/editor/EditorCommands.hpp"
#include "addons/editor/EditorComponents.hpp"
#include "ecs/World.hpp"

#include "imgui.h"

#include <functional>
#include <string>
#include <string_view>

namespace engine::renderer::addons::editor::editor2d {

// The first change of a widget is remembered and committed when the gesture ends,
// like the built-in sections do (one undo step per drag).
template<typename T, typename Equal = std::equal_to<T>>
class UndoScope
{
public:
    UndoScope(EditorFrameContext& ctx, EntityID entity, std::string_view field, const char* label)
        : m_ctx(ctx), m_entity(entity), m_key(MakeEditHistoryKey(entity, field)), m_label(label)
    {
        if (const T* component = std::as_const(ctx.world).Get<T>(entity);
            component && !std::as_const(ctx.world).Get<EditorRuntimeGizmoTag>(entity))
        {
            m_before = *component;
            m_valid = true;
        }
    }
    ~UndoScope()
    {
        if (!m_valid || !m_ctx.world.IsAlive(m_entity))
            return;
        const T* component = std::as_const(m_ctx.world).Get<T>(m_entity);
        if (!component)
            return;
        if (!Equal{}(*component, m_before))
            BeginPendingComponentEdit<T>(m_ctx, m_key, m_label, m_entity, &m_before);
        if (m_commitNow || !ImGui::IsAnyItemActive())
            CommitPendingComponentEdit(m_ctx, m_key);
    }
    void CommitOnExit() noexcept { m_commitNow = true; }
    UndoScope(const UndoScope&) = delete;
    UndoScope& operator=(const UndoScope&) = delete;

private:
    EditorFrameContext& m_ctx;
    EntityID m_entity;
    std::string m_key;
    const char* m_label;
    T m_before{};
    bool m_valid = false;
    bool m_commitNow = false;
};

} // namespace engine::renderer::addons::editor::editor2d
