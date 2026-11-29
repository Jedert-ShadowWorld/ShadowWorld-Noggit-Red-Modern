// This file is part of Noggit3, licensed under GNU General Public License (version 3).
//
// Artist workflow safety and visual diff tools for the mapping MCP:
//   list_dirty_changes  read the unsaved state of the current session
//   undo_last_action    step the shared action history backwards or forwards
//   snapshot_view       capture the assistant camera and remember its exact pose
//   compare_view        restore that pose, capture again and return BEFORE | AFTER | DIFF
//
// Everything runs on the editor thread. The only state that survives between two
// MCP calls is the bounded snapshot store below; it is process-local, capped at
// eight entries and rejected on compare when a different map is open.

#include "MappingArtist.hpp"
#include "MappingSideView.hpp"

#include <noggit/ActionManager.hpp>
#include <noggit/DerivedMapState.hpp>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/World.h>
#include <noggit/project/CurrentProject.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <QBuffer>
#include <QColor>
#include <QFont>
#include <QImage>
#include <QJsonArray>
#include <QPainter>
#include <QRect>
#include <QSize>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <deque>
#include <limits>
#include <map>
#include <stdexcept>
#include <utility>
#include <vector>

namespace Noggit::Mapping
{
  namespace
  {
    constexpr std::size_t maxSnapshots = 8;
    constexpr int comparisonLimitMin = 128;
    constexpr int comparisonLimitMax = 1024;
    constexpr int comparisonLimitDefault = 768;
    // A pixel counts as changed when any RGB channel differs by more than this.
    constexpr int changedPixelThreshold = 8;
    // The DIFF panel brightens small differences so one changed texel is visible.
    constexpr int diffAmplification = 4;

    [[noreturn]] void fail(QString const& message)
    {
      throw std::runtime_error(message.toStdString());
    }

    int integerArgument(QJsonObject const& args, char const* key, int fallback, int low, int high)
    {
      if (!args.contains(key))
        return fallback;
      auto const value = args[key];
      auto const number = value.toDouble(std::numeric_limits<double>::quiet_NaN());
      if (!value.isDouble() || !std::isfinite(number) || number < low || number > high
          || std::floor(number) != number)
        fail(QString("Argument %1 must be an integer between %2 and %3.")
               .arg(QString::fromLatin1(key)).arg(low).arg(high));
      return static_cast<int>(number);
    }

    bool booleanArgument(QJsonObject const& args, char const* key, bool fallback)
    {
      if (!args.contains(key))
        return fallback;
      if (!args[key].isBool())
        fail(QString("Argument %1 must be a boolean.").arg(QString::fromLatin1(key)));
      return args[key].toBool();
    }

    QString stringArgument(QJsonObject const& args, char const* key, QString fallback, int maxLength)
    {
      if (!args.contains(key))
        return fallback;
      if (!args[key].isString())
        fail(QString("Argument %1 must be a string.").arg(QString::fromLatin1(key)));
      auto const value = args[key].toString();
      if (value.isEmpty() || value.size() > maxLength)
        fail(QString("Argument %1 must contain 1 to %2 characters.")
               .arg(QString::fromLatin1(key)).arg(maxLength));
      return value;
    }

    World* worldOrFail(MapView& view)
    {
      auto* world = view.getWorld();
      if (!world)
        fail("No map is open in the editor.");
      return world;
    }

    QJsonArray vectorJson(glm::vec3 const& point)
    {
      return {point.x, point.y, point.z};
    }

    QJsonObject cameraPose(Camera const& camera)
    {
      return {{"position", vectorJson(camera.position)},
              {"yaw", camera.yaw()._},
              {"pitch", camera.pitch()._}};
    }

    QJsonArray tileList(std::vector<TileIndex> const& tiles)
    {
      QJsonArray result;
      for (auto const& tile : tiles)
        result.append(QJsonArray{static_cast<int>(tile.x), static_cast<int>(tile.z)});
      return result;
    }

    // A captured assistant frame plus everything needed to reproduce its exact
    // projection later. The camera pose is the JSON-visible part; the matrices
    // keep the BEFORE and AFTER frames pixel-aligned even if the FOV setting or
    // the editor camera changes in between.
    struct Snapshot
    {
      QImage image;
      glm::mat4 modelView{1.f};
      glm::mat4 projection{1.f};
      glm::vec3 position{0.f};
      float yaw = 0.f;
      float pitch = 0.f;
      // The owning World identifies the map session; a reopened map must not
      // silently compare against a frame from the previous session.
      World const* owner = nullptr;
      QString map;
    };

    class SnapshotStore
    {
    public:
      Snapshot* find(QString const& name)
      {
        auto const found = _snapshots.find(name);
        return found == _snapshots.end() ? nullptr : &found->second;
      }

      void insert(QString const& name, Snapshot snapshot)
      {
        remove(name);
        _snapshots.emplace(name, std::move(snapshot));
        _order.push_back(name);
        while (_order.size() > maxSnapshots)
        {
          _snapshots.erase(_order.front());
          _order.pop_front();
        }
      }

    private:
      void remove(QString const& name)
      {
        if (!_snapshots.erase(name))
          return;
        _order.erase(std::remove(_order.begin(), _order.end(), name), _order.end());
      }

      std::map<QString, Snapshot> _snapshots;
      std::deque<QString> _order;
    };

    SnapshotStore& snapshots()
    {
      static SnapshotStore store;
      return store;
    }

    struct Difference
    {
      QImage image;
      std::size_t pixels = 0;
      std::size_t changed = 0;
      double absoluteSum = 0.;
    };

    Difference differenceImage(QImage const& before, QImage const& after)
    {
      if (before.size() != after.size())
        fail("The assistant frame changed size between the snapshot and the comparison.");
      Difference result;
      result.image = QImage(before.size(), QImage::Format_RGB32);
      auto const width = before.width();
      auto const height = before.height();
      for (int y = 0; y < height; ++y)
      {
        auto const* first = reinterpret_cast<QRgb const*>(before.constScanLine(y));
        auto const* second = reinterpret_cast<QRgb const*>(after.constScanLine(y));
        auto* output = reinterpret_cast<QRgb*>(result.image.scanLine(y));
        for (int x = 0; x < width; ++x)
        {
          auto const red = std::abs(qRed(first[x]) - qRed(second[x]));
          auto const green = std::abs(qGreen(first[x]) - qGreen(second[x]));
          auto const blue = std::abs(qBlue(first[x]) - qBlue(second[x]));
          if (std::max({red, green, blue}) > changedPixelThreshold)
            ++result.changed;
          result.absoluteSum += red + green + blue;
          output[x] = qRgb(std::min(255, red * diffAmplification),
                           std::min(255, green * diffAmplification),
                           std::min(255, blue * diffAmplification));
        }
      }
      result.pixels = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
      return result;
    }

    // Draw the three panels at their native resolution and only ever shrink them:
    // upscaling would blur the pair and make the diff harder to read.
    QImage composeComparison(QImage before, QImage after, QImage difference, int limit)
    {
      auto const largest = std::max(before.width(), before.height());
      if (largest > limit)
      {
        auto const target = QSize(before.width(), before.height())
                              .scaled(QSize(limit, limit), Qt::KeepAspectRatio);
        if (!target.isEmpty())
        {
          before = before.scaled(target, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
          after = after.scaled(target, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
          difference = difference.scaled(target, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        }
      }
      int const gap = 8;
      int const padding = 8;
      int const header = 24;
      auto const panelWidth = before.width();
      auto const panelHeight = before.height();
      QImage composite(2 * padding + 3 * panelWidth + 2 * gap,
                       2 * padding + header + panelHeight, QImage::Format_RGB32);
      composite.fill(QColor(14, 17, 22));
      QPainter painter(&composite);
      painter.setRenderHint(QPainter::Antialiasing, false);
      painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
      painter.setRenderHint(QPainter::TextAntialiasing, true);
      QFont font = painter.font();
      font.setBold(true);
      font.setPointSize(10);
      painter.setFont(font);
      struct Panel
      {
        QImage const* image;
        char const* label;
      };
      Panel const panels[] = {{&before, "BEFORE"}, {&after, "AFTER"}, {&difference, "DIFF"}};
      int x = padding;
      for (auto const& panel : panels)
      {
        painter.setPen(QColor(230, 233, 240));
        painter.drawText(QRect(x, padding, panelWidth, header), Qt::AlignCenter,
                         QString::fromLatin1(panel.label));
        painter.drawImage(x, padding + header, *panel.image);
        painter.setPen(QColor(54, 62, 76));
        painter.drawRect(QRect(x - 1, padding + header - 1, panelWidth + 1, panelHeight + 1));
        x += panelWidth + gap;
      }
      painter.end();
      return composite;
    }

    QJsonObject listDirtyChanges(MapView& view)
    {
      auto* world = worldOrFail(view);
      QJsonArray changed;
      for (auto* tile : world->mapIndex.loaded_tiles())
        if (tile->changed.load())
          changed.append(QJsonArray{static_cast<int>(tile->index.x), static_cast<int>(tile->index.z)});
      // A read-only safety report must stay available even when the session has no
      // project metadata; only a corrupt state file (runtime_error) is surfaced.
      std::vector<TileIndex> pendingDerived;
      auto* project = Project::CurrentProject::get();
      if (project && !project->ProjectPath.empty())
      {
        try
        {
          pendingDerived = DerivedMapState::pending(project->ProjectPath, world->basename);
        }
        catch (std::invalid_argument const&)
        {
          // This map has no representable derived-map state file.
        }
      }
      auto* actions = NOGGIT_ACTION_MGR;
      return {{"changed_tiles", changed},
              {"changed_tile_count", changed.size()},
              {"map_definition_unsaved", world->mapIndex.hasUnsavedMapDefinition()},
              {"undo_depth", static_cast<double>(actions->undoDepth())},
              {"redo_depth", static_cast<double>(actions->redoDepth())},
              {"lights_pending", world->renderer()->hasUnsavedMapLights()},
              {"pending_derived", tileList(pendingDerived)}};
    }

    QJsonObject undoLastAction(MapView& view, QJsonObject const& args)
    {
      auto* world = worldOrFail(view);
      if (NOGGIT_CUR_ACTION)
        fail("Finish the current edit before undoing or redoing an action.");
      auto const steps = integerArgument(args, "steps", 1, 1, 10);
      bool const redo = booleanArgument(args, "redo", false);
      auto* actions = NOGGIT_ACTION_MGR;
      // Never step past the end of the history: undo()/redo() are no-ops there,
      // but reporting the requested count would be misleading.
      auto const available = redo ? actions->redoDepth() : actions->undoDepth();
      auto const applied = static_cast<int>(
        std::min<std::size_t>(static_cast<std::size_t>(steps), available));
      for (int step = 0; step < applied; ++step)
      {
        if (redo)
          actions->redo();
        else
          actions->undo();
      }
      world->wait_for_all_tile_updates();
      view.update();
      return {{"applied_steps", applied},
              {"undo_depth", static_cast<double>(actions->undoDepth())},
              {"redo_depth", static_cast<double>(actions->redoDepth())}};
    }

    QJsonObject snapshotView(MapView& view, SideView& assistant, QJsonObject const& args)
    {
      auto* world = worldOrFail(view);
      auto const name = stringArgument(args, "name", "before", 64);
      auto const limit = integerArgument(args, "max_size", comparisonLimitDefault,
                                         comparisonLimitMin, comparisonLimitMax);
      auto const syncEditor = booleanArgument(args, "sync_editor", true);
      if (syncEditor)
        assistant.camera() = *view.getCamera();
      auto& camera = assistant.camera();
      // Square frames share the aspect ratio of render_views, so two snapshots of
      // the same pose are always the same size regardless of the viewport layout.
      auto const projection = glm::perspective(
        camera.fov()._, 1.f, .1f, std::max(1.f, world->renderer()->_view_distance));
      auto const modelView = camera.look_at_matrix();
      auto const size = QSize(limit, limit);
      auto frames = assistant.renderViews(size, {{name, camera.position, modelView, projection}}, {});
      auto& image = frames.front().image;
      if (image.isNull())
        fail("The assistant camera produced no frame. Keep the 3D map visible and retry.");
      Snapshot snapshot;
      snapshot.image = std::move(image);
      snapshot.modelView = modelView;
      snapshot.projection = projection;
      snapshot.position = camera.position;
      snapshot.yaw = camera.yaw()._;
      snapshot.pitch = camera.pitch()._;
      snapshot.owner = world;
      snapshot.map = QString::fromStdString(world->basename);
      auto const pose = cameraPose(camera);
      auto const width = snapshot.image.width();
      auto const height = snapshot.image.height();
      snapshots().insert(name, std::move(snapshot));
      return {{"name", name}, {"width", width}, {"height", height}, {"camera", pose}};
    }

    QJsonObject compareView(MapView& view, SideView& assistant, QJsonObject const& args)
    {
      auto* world = worldOrFail(view);
      auto const name = stringArgument(args, "name", "before", 64);
      auto const limit = integerArgument(args, "max_size", comparisonLimitDefault,
                                         comparisonLimitMin, comparisonLimitMax);
      auto const* found = snapshots().find(name);
      if (!found)
        fail(QString("No snapshot named \"%1\". Capture one with snapshot_view first.").arg(name));
      auto const& snapshot = *found;
      if (snapshot.owner != world)
        fail(QString("The snapshot \"%1\" belongs to a different map session (map \"%2\").")
               .arg(name, snapshot.map));

      // Restore the assistant camera so the browser shows the compared pose again.
      auto& camera = assistant.camera();
      camera.position = snapshot.position;
      camera.yaw(math::degrees(snapshot.yaw));
      camera.pitch(math::degrees(snapshot.pitch));
      auto frames = assistant.renderViews(snapshot.image.size(),
                                          {{name + "_after", camera.position,
                                            snapshot.modelView, snapshot.projection}}, {});
      auto const& afterFrame = frames.front().image;
      if (afterFrame.isNull())
        fail("The assistant camera produced no frame. Keep the 3D map visible and retry.");

      auto const before = snapshot.image.convertToFormat(QImage::Format_RGB32);
      auto const after = afterFrame.convertToFormat(QImage::Format_RGB32);
      auto const difference = differenceImage(before, after);
      auto const composite = composeComparison(before, after, difference.image, limit);
      QByteArray png;
      QBuffer output(&png);
      if (!output.open(QIODevice::WriteOnly) || !composite.save(&output, "PNG"))
        fail("Could not encode the comparison image.");
      auto const ratio = difference.pixels
        ? static_cast<double>(difference.changed) / static_cast<double>(difference.pixels) : 0.;
      auto const mean = difference.pixels
        ? difference.absoluteSum / (static_cast<double>(difference.pixels) * 3.) : 0.;
      return {{"mimeType", "image/png"},
              {"data", QString::fromLatin1(png.toBase64())},
              {"changed_pixel_ratio", ratio},
              {"mean_abs_diff", mean},
              {"width", composite.width()},
              {"height", composite.height()}};
    }
  }

  QJsonObject artistCommand(MapView& view, SideView& assistant, QString const& name, QJsonObject const& args)
  {
    if (name == "list_dirty_changes")
      return listDirtyChanges(view);
    if (name == "undo_last_action")
      return undoLastAction(view, args);
    if (name == "snapshot_view")
      return snapshotView(view, assistant, args);
    if (name == "compare_view")
      return compareView(view, assistant, args);
    fail("Unknown artist workflow tool.");
  }
}
