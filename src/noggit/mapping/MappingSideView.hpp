#pragma once

#include "MappingBrowser.hpp"
#include <noggit/Camera.hpp>
#include <noggit/rendering/WorldRender.hpp>
#include <deque>

class MapView;

namespace Noggit::Mapping
{
  struct CaptureView
  {
    QString name;
    glm::vec3 eye;
    glm::mat4 modelView, projection;
  };

  class SideView
  {
  public:
    explicit SideView(MapView& view) : _view(view) {}
    Camera& camera();
    void reset();
    BrowserFrame render(int maxSize, QJsonObject const& args = {});
    std::vector<BrowserFrame> renderViews(QSize size, std::vector<CaptureView> const& views, QJsonObject const& args);
    bool isCurrentFrame(QString const& id) const;
    bool canPaintFrame(QString const& id) const;
    QJsonObject pick(QString const& id, float u, float v, bool objects, bool changeSelection = true);
    QJsonObject select(std::optional<std::uint32_t> uid);
    QJsonValue selection() const;

  private:
    struct Frame
    {
      QString id;
      glm::vec3 eye;
      glm::mat4 modelView, projection;
      WorldRenderCoverage coverage;
      int animationTime;
      bool exterior;
    };
    MapView& _view;
    std::optional<Camera> _camera;
    std::optional<std::uint32_t> _selected;
    std::deque<Frame> _frames;
    std::deque<Frame> _analysisFrames;
  };
}
