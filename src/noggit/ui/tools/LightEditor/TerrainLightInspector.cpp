// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "LightEditor.hpp"

#include <noggit/ActionManager.hpp>
#include <noggit/MapChunk.h>
#include <noggit/MapTile.h>
#include <noggit/World.h>
#include <noggit/rendering/WorldRender.hpp>
#include <QComboBox>
#include <QLabel>
#include <QPushButton>
#include <algorithm>

using Noggit::Ui::Tools::LightEditor;

int LightEditor::shadowSampleAt(MapChunk const& chunk, glm::vec3 position)
{
  auto pixel = [](float offset)
  {
    return std::clamp(static_cast<int>(offset * (64.f / CHUNKSIZE)), 0, 63);
  };
  return 64 * pixel(position.z - chunk.zbase) + pixel(position.x - chunk.xbase);
}

void LightEditor::inspectTerrainLight(MapChunk const& chunk, glm::vec3 position)
{
  if (!_retail_source) return;
  auto const sample = shadowSampleAt(chunk, position);
  position.x = chunk.xbase + ((sample % 64) + 0.5f) * (CHUNKSIZE / 64.f);
  position.z = chunk.zbase + ((sample / 64) + 0.5f) * (CHUNKSIZE / 64.f);
  _terrain_target = TerrainLightTarget{chunk.mt->index, chunk.px, chunk.py, sample, position, chunk.shadowsInRoot()};
  _retail_source->setCurrentIndex(2); // Terrain colors and shadows
  refreshRetailLightingSource();
  _map_view->update();
}

MapChunk* LightEditor::inspectedTerrainChunk() const
{
  if (!_terrain_target || !_world->mapIndex.tileLoaded(_terrain_target->tile))
    return nullptr;
  auto const& target = *_terrain_target;
  return _world->mapIndex.getTile(target.tile)->getChunk(target.chunkX, target.chunkZ);
}

void LightEditor::refreshTerrainSample()
{
  auto* chunk = inspectedTerrainChunk();
  if (chunk) _terrain_target->rootShadow = chunk->shadowsInRoot();
  _world->renderer()->inspectedShadowPosition = chunk ? std::optional{_terrain_target->position} : std::nullopt;
  bool const shaded = chunk && chunk->_shadow_map[_terrain_target->sample] != 0;
  _paint_shadow->setEnabled(chunk && !shaded);
  _erase_shadow->setEnabled(shaded);
  _clear_terrain_selection->setVisible(_terrain_target.has_value());
  QString text;
  if (_terrain_target)
  {
    auto const& target = *_terrain_target;
    text = tr("Tile %1, %2 · chunk %3, %4\nMCSH cell %5, %6 · %7")
      .arg(target.tile.x).arg(target.tile.z).arg(target.chunkX).arg(target.chunkZ)
      .arg(target.sample % 64).arg(target.sample / 64)
      .arg(!chunk ? tr("tile unloaded") : shaded ? tr("shadowed") : tr("clear"));
  }
  else text = tr("Select a terrain cell in the viewport");
  if (_terrain_sample_label->text() != text) _terrain_sample_label->setText(text);
}

void LightEditor::editTerrainShadow(bool shadow)
{
  auto* chunk = inspectedTerrainChunk();
  if (!chunk || (chunk->_shadow_map[_terrain_target->sample] != 0) == shadow || NOGGIT_CUR_ACTION)
    return;
  auto* action = NOGGIT_ACTION_MGR->beginAction(_map_view, Noggit::ActionFlags::eCHUNK_SHADOWS);
  if (!action) return;
  action->registerChunkShadowChange(chunk);
  chunk->_shadow_map[_terrain_target->sample] = shadow ? 85 : 0;
  chunk->registerChunkUpdate(ChunkUpdateFlags::SHADOW);
  NOGGIT_ACTION_MGR->endAction();
  refreshTerrainSample();
  _map_view->update();
}
