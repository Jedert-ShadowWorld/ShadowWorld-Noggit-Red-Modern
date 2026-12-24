// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once
#include <noggit/ContextObject.hpp>
#include <glm/mat4x4.hpp>
#include <QOpenGLShaderProgram>
#include <QString>
#include <map>
#include <memory>
#include <utility>

class QJsonArray;

namespace Noggit::Rendering
{
  // Visual only. No World registration, UIDs, tile updates or animation ticks.
  class ScatterPreview
  {
  public:
    ScatterPreview();
    ~ScatterPreview();
    void clear();
    // Refresh the layout only when it changes. GPU writes run inside draw's state guard.
    void updateInstances(QJsonArray const& placements, NoggitRenderContext context);
    unsigned draw(QJsonArray const& placements, NoggitRenderContext context, glm::mat4 const& mvp);
  private:
    struct Mesh;
    std::map<std::pair<unsigned, QString>, std::unique_ptr<Mesh>> _meshes;
    NoggitRenderContext _context = NoggitRenderContext::MAP_VIEW;
    QOpenGLShaderProgram _shader;
    bool _failed = false;
  };
}
