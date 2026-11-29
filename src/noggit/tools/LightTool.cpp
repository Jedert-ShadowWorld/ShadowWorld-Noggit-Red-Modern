// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include "LightTool.hpp"

#include <noggit/ActionManager.hpp>
#include <noggit/MapHeaders.h>
#include <noggit/MapView.h>
#include <noggit/MapChunk.h>
#include <noggit/ui/tools/ViewToolbar/Ui/ViewToolbar.hpp>
#include <noggit/ui/tools/ViewportGizmo/ViewportGizmo.hpp>
#include <noggit/ui/tools/LightEditor/LightEditor.hpp>
#include <noggit/ui/tools/ToolPanel/ToolPanel.hpp>
#include <noggit/World.h>
#include <external/glm/gtc/matrix_transform.hpp>
#include <external/glm/gtc/type_ptr.hpp>
#include <QApplication>
#include <cmath>

namespace Noggit
{
    namespace
    {
        std::optional<glm::vec2> zoneDragPosition(MapView const& view, QPoint mouse, float height)
        {
            if (!view.rect().contains(mouse)) return {};
            glm::dvec2 const ndc{2.0 * mouse.x() / view.width() - 1.0, 1.0 - 2.0 * mouse.y() / view.height()};
            glm::dmat4 const projection(view.viewProjection());
            auto const inverse = glm::inverse(projection);
            auto const unproject = [&](double depth) {
                auto const point = inverse * glm::dvec4(ndc, depth, 1.0);
                return glm::dvec3(point) / point.w;
            };
            glm::dvec3 const start = unproject(-1.0);
            glm::dvec3 const direction = glm::normalize(unproject(0.0) - start);
            if (std::abs(direction.y) < 0.001) return {};
            double const distance = (height - start.y) / direction.y;
            auto const point = start + distance * direction;
            if (distance < 0.0 || !std::isfinite(point.x) || !std::isfinite(point.z)) return {};
            auto const clip = projection * glm::dvec4(point, 1.0);
            if (clip.w <= 0.0 || clip.z > clip.w) return {};
            return glm::vec2(point.x, point.z);
        }
    }

    LightTool::LightTool(MapView* mapView)
        : Tool{ mapView }
    {
    }

    LightTool::~LightTool()
    {
        delete _lightEditor;
    }

    char const* LightTool::name() const
    {
        return "Lightning Editor";
    }

    editing_mode LightTool::editingMode() const
    {
        return editing_mode::light;
    }

    Ui::FontNoggit::Icons LightTool::icon() const
    {
        return Ui::FontNoggit::TOOL_LIGHT;
    }

    void LightTool::setupUi(Ui::Tools::ToolPanel* toolPanel)
    {
        _lightEditor = new Noggit::Ui::Tools::LightEditor(mapView(), mapView());
        toolPanel->registerTool(this, _lightEditor);
        QObject::connect(NOGGIT_ACTION_MGR, &ActionManager::currentActionChanged, _lightEditor, [this]
        {
          if (_lightEditor->isTerrainLightingEditing()) _lightEditor->refreshTerrainSample();
        });
    }

    void LightTool::onTick(float deltaTime, TickParameters const& params)
    {
        if (mapView()->timeSpeed() > 0.0f)
          _lightEditor->UpdateToolTime();

        if (params.camera_moved_since_last_draw)
          _lightEditor->updateActiveLights();

        if (params.camera_moved_since_last_draw || mapView()->timeSpeed() > 0.0f)
          _lightEditor->updateLightningInfo();
    }

    void LightTool::onSelected()
    {
      mapView()->getWorld()->renderer()->setMapLightEditorActive(_lightEditor->isMapPointEditing());
      mapView()->getWorld()->renderer()->showAtmosphereVolumes = !_lightEditor->isRetailLighting() || _lightEditor->isAtmosphereEditing();
      _lightEditor->UpdateToolTime();
      _lightEditor->updateActiveLights();
      _lightEditor->updateLightningInfo();

      // force lightning update when swapping tool because of local lightning always rendering in light mode
      // See : updateLightingUniformBlock()
      mapView()->_world->renderer()->skies()->force_update();
    }

    void LightTool::onMousePress(MousePressParameters const& params)
    {
      if (params.button != Qt::LeftButton || params.mod_shift_down || params.mod_ctrl_down
          || params.mod_alt_down || params.mod_num_down || params.mod_space_down
          || !_lightEditor->isRetailLighting())
        return;

      _pickPress = params.mouse_position;
      if (beginZoneVertexDrag(params.mouse_position))
        return;
      std::uint64_t key;
      if (_lightEditor->movableLightPosition(&key))
        _pressedLight = key;
    }

    void LightTool::onMouseMove(MouseMoveParameters const& params)
    {
      if (_zoneVertexDrag && params.left_mouse && !params.right_mouse)
        previewZoneVertexDrag(params.mouse_position);
    }

    void LightTool::onMouseRelease(MouseReleaseParameters const& params)
    {
      if (params.button != Qt::LeftButton)
        return;

      if (_zoneVertexDrag)
      {
        if (previewZoneVertexDrag(params.mouse_position))
        {
          mapView()->getWorld()->renderer()->skies()->finishZoneVertexMove(true);
          _zoneVertexDrag.reset();
        }
        resetPointerInteraction();
        _lightEditor->updateLightning();
        return;
      }

      auto const click = _pickPress;
      resetPointerInteraction();
      if (click && (params.mouse_position - *click).manhattanLength() < QApplication::startDragDistance())
      {
        pickLight(*click);
      }
    }

    void LightTool::onFocusLost()
    {
      resetPointerInteraction();
    }

    void LightTool::resetPointerInteraction()
    {
      if (_zoneVertexDrag)
      {
        auto* renderer = mapView()->getWorld()->renderer();
        auto& skies = *renderer->skies();
        skies.finishZoneVertexMove(false);
        if (auto const vertex = renderer->selectedZoneLightVertex)
          if (auto const point = skies.zoneVertexPosition(*vertex))
            _lightEditor->showZoneLightVertex(vertex->zoneId, vertex->pointId, {point->x, point->z});
        _zoneVertexDrag.reset();
      }
      if (_draggingLight)
      {
        ImGuizmo::Enable(false);
        ImGuizmo::Enable(true);
      }
      _draggingLight = false;
      _pressedLight.reset();
      _pickPress.reset();
    }

    bool LightTool::hasIndependentGizmo() const
    {
      return _draggingLight || _lightEditor->movableLightPosition().has_value();
    }

    bool LightTool::beginZoneVertexDrag(QPoint const& mousePosition)
    {
      auto* view = mapView();
      auto* renderer = view->getWorld()->renderer();
      if (!_lightEditor->isAtmosphereEditing() || !renderer->previewLocalDb2Lights
          || view->getLeftSecondaryViewToolbar()->getAlphaSphereLight() <= 0.f) return false;
      auto const selected = renderer->selectedAtmosphereLight();
      auto& skies = *renderer->skies();
      auto const* sky = selected ? skies.findSkyById(*selected) : nullptr;
      if (!sky || !sky->zone_light) return false;

      std::optional<glm::vec3> terrainHit;
      auto const hits = view->intersect_result(true, mousePosition);
      if (!hits.empty() && hits.front().second.index() == eEntry_MapChunk)
        terrainHit = std::get<selected_chunk_type>(hits.front().second).position;
      auto const vertex = skies.zoneVertexAt(glm::vec2(mousePosition.x(), mousePosition.y()),
        glm::vec2(view->width(), view->height()), view->viewProjection(), terrainHit, *selected);
      if (!vertex) return false;

      auto const point = skies.zoneVertexPosition(*vertex);
      if (!point) return false;
      _lightEditor->showZoneLightVertex(vertex->zoneId, vertex->pointId, {point->x, point->z});
      auto const cursor = zoneDragPosition(*view, mousePosition, point->y);
      if (cursor && skies.beginZoneVertexMove(*vertex))
        _zoneVertexDrag = VertexDrag{point->y, glm::vec2(point->x, point->z) - *cursor};
      else
        _pickPress.reset();
      return true;
    }

    bool LightTool::previewZoneVertexDrag(QPoint const& mousePosition)
    {
      auto* view = mapView();
      auto* renderer = view->getWorld()->renderer();
      auto const vertex = renderer->selectedZoneLightVertex;
      if (!vertex || !_lightEditor->isAtmosphereEditing() || !renderer->previewLocalDb2Lights)
        return false;
      if (_pickPress && (mousePosition - *_pickPress).manhattanLength() < QApplication::startDragDistance())
        return true;
      _pickPress.reset();

      auto const cursor = zoneDragPosition(*view, mousePosition, _zoneVertexDrag->height);
      if (!cursor) return false;
      auto const position = *cursor + _zoneVertexDrag->offset;
      if (position.x < 0.f || position.y < 0.f || position.x >= 64 * TILESIZE || position.y >= 64 * TILESIZE)
        return false;
      if (renderer->skies()->previewZoneVertexMove(position))
        _lightEditor->showZoneLightVertex(vertex->zoneId, vertex->pointId, position);
      return true;
    }

    void LightTool::renderIndependentGizmo(glm::mat4 const& view, glm::mat4 const& projection)
    {
      std::uint64_t key;
      auto const position = _lightEditor->movableLightPosition(&key);
      if (_draggingLight && (!position || _pressedLight != key))
        onFocusLost();
      if (!position)
        return;

      ImGuizmo::SetID(Ui::Tools::ViewportGizmo::MAP_LIGHT);
      ImGuizmo::SetDrawlist();
      ImGuizmo::SetOrthographic(projection[3][3] != 0.f);
      ImGuizmo::BeginFrame();
      auto const& io = ImGui::GetIO();
      ImGuizmo::SetRect(0.f, 0.f, io.DisplaySize.x, io.DisplaySize.y);
      // A drag belongs to the target under the original unmodified press.
      if (io.MouseDown[0] && _pressedLight != key)
        return;
      auto model = glm::translate(glm::mat4(1.f), *position);
      bool const moved = ImGuizmo::Manipulate(glm::value_ptr(view), glm::value_ptr(projection),
        ImGuizmo::TRANSLATE, ImGuizmo::WORLD, glm::value_ptr(model));
      if (ImGuizmo::IsUsing() && _pressedLight == key)
      {
        _draggingLight = true;
        _pickPress.reset();
        if (moved)
          _lightEditor->queueSelectedLightMove(glm::vec3(model[3]));
      }
    }

    void LightTool::pickLight(QPoint const& mousePosition)
    {
      auto* view = mapView();
      auto* renderer = view->getWorld()->renderer();
      // cursorPosition() retains the previous ground hit when the mouse points
      // at the sky. A fresh intersection avoids selecting that stale pool.
      std::optional<glm::vec3> terrainHit;
      MapChunk* chunk = nullptr;
      glm::vec3 normal{0.f, 1.f, 0.f};
      auto const hits = view->intersect_result(true, mousePosition);
      if (!hits.empty() && hits.front().second.index() == eEntry_MapChunk)
      {
        auto const& hit = std::get<selected_chunk_type>(hits.front().second);
        terrainHit = hit.position;
        chunk = hit.chunk;
        auto const& vertices = hit.chunk->mVertices;
        auto const& p0 = vertices[std::get<0>(hit.triangle)];
        normal = glm::cross(vertices[std::get<1>(hit.triangle)] - p0,
                            vertices[std::get<2>(hit.triangle)] - p0);
        if (normal.y < 0.f)
          normal = -normal;
      }
      if (_lightEditor->isTerrainLightingEditing() && chunk)
      {
        _lightEditor->inspectTerrainLight(*chunk, *terrainHit);
        return;
      }
      glm::vec2 const mouse{mousePosition.x(), mousePosition.y()};
      glm::vec2 const viewport{view->width(), view->height()};
      auto const transform = view->viewProjection();
      auto* toolbar = view->getLeftSecondaryViewToolbar();
      if (_lightEditor->isAtmosphereEditing() && toolbar->getAlphaSphereLight() > 0.f
          && _lightEditor->pickAtmosphere(mouse, viewport, transform, terrainHit,
                                         toolbar->drawOnlyInsideSphereLight()))
        return;
      if (auto point = renderer->pickMapLight(mouse, viewport, transform, terrainHit, normal))
      {
        _lightEditor->selectMapPointLight(*point);
        return;
      }
      if (chunk && view->_draw_baked_shadows.get()
          && chunk->_shadow_map[_lightEditor->shadowSampleAt(*chunk, *terrainHit)])
      {
        _lightEditor->inspectTerrainLight(*chunk, *terrainHit);
        return;
      }
      _lightEditor->clearViewportSelection();
    }

    void LightTool::onDeselected()
    {
      onFocusLost();
      mapView()->getWorld()->renderer()->setMapLightEditorActive(false);
      mapView()->getWorld()->renderer()->inspectedShadowPosition.reset();
      _lightEditor->clearViewportSelection();
      mapView()->_world->renderer()->skies()->force_update();
      // todo, hide light info popup, or make it work in all modes
      _lightEditor->_lightning_info_dialog->hide();
    }
}
