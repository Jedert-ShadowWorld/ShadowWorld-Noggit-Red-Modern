// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#pragma once

#include <noggit/Tool.hpp>
#include <cstdint>
#include <optional>

namespace Noggit
{
    namespace Ui::Tools
    {
        class LightEditor;
    }

    class LightTool final : public Tool
    {
    public:
        LightTool(MapView* mapView);
        ~LightTool();

        [[nodiscard]]
        virtual char const* name() const override;

        [[nodiscard]]
        virtual editing_mode editingMode() const override;

        [[nodiscard]]
        virtual Ui::FontNoggit::Icons icon() const override;

        void setupUi(Ui::Tools::ToolPanel* toolPanel) override;
        Ui::Tools::LightEditor* editor() const { return _lightEditor; }

        void onTick(float deltaTime, TickParameters const& params) override;

        void onMousePress(MousePressParameters const& params) override;
        void onMouseMove(MouseMoveParameters const& params) override;
        void onMouseRelease(MouseReleaseParameters const& params) override;
        void onFocusLost() override;
        bool hasIndependentGizmo() const override;
        void renderIndependentGizmo(glm::mat4 const& view, glm::mat4 const& projection) override;

        void onSelected() override;

        void onDeselected() override;

    private:
        struct VertexDrag
        {
            float height;
            glm::vec2 offset;
        };
        bool beginZoneVertexDrag(QPoint const& mousePosition);
        bool previewZoneVertexDrag(QPoint const& mousePosition);
        void resetPointerInteraction();
        void pickLight(QPoint const& mousePosition);
        std::optional<QPoint> _pickPress;
        std::optional<std::uint64_t> _pressedLight;
        std::optional<VertexDrag> _zoneVertexDrag;
        bool _draggingLight = false;
        Ui::Tools::LightEditor* _lightEditor = nullptr;
    };
}
