#include <noggit/mapping/MappingEndpoint.hpp>
#include <noggit/mapping/MappingBrowser.hpp>

#include <QBuffer>
#include <QCoreApplication>
#include <QImage>
#include <QJsonArray>
#include <QThread>
#include <QTimer>
#include <cstdio>
#include <stdexcept>

// Exercise the production endpoint on its Qt event loop with no user project or GPU.
int main(int argc, char** argv)
{
  QCoreApplication app(argc, argv);
  if (app.arguments().size() != 2) return 2;
  int calls = 0;
  int frames = 0;
  QString viewId(64, 'a');
  QTimer paint;
  paint.setSingleShot(true);
  Noggit::Mapping::MappingBrowser browser([&] { paint.start(0); }, [&] {
    QImage image(640, 360, QImage::Format_RGB32);
    image.fill(++frames % 2 ? Qt::darkCyan : Qt::darkGreen);
    return Noggit::Mapping::BrowserFrame{image, viewId, "Test Map"};
  }, [&](QJsonObject const& args) -> QJsonObject {
    if (args["view_id"] != viewId) throw std::runtime_error("The camera or viewport changed.");
    return {{"position", QJsonArray{args["u"], 12, args["v"]}}};
  }, [&](QJsonObject const& args) -> QJsonObject {
    if (args["view_id"] != viewId) throw std::runtime_error("The camera or viewport changed.");
    viewId.fill('c');
    return {{"action", args["action"]}};
  });
  QObject::connect(&paint, &QTimer::timeout, &browser, &Noggit::Mapping::MappingBrowser::frameRendered);
  QString sideId(64, 'd');
  Noggit::Mapping::MappingBrowser side({}, [&] {
    QImage image(64, 32, QImage::Format_RGB32);
    image.fill(Qt::yellow);
    return Noggit::Mapping::BrowserFrame{image, sideId, "Side"};
  }, {}, [&](QJsonObject const& args) -> QJsonObject {
    if (args["view_id"] != sideId) throw std::runtime_error("Expired side frame.");
    if (args["action"] == "select") return {{"model", QJsonObject{{"uid", 42}}}};
    sideId.fill('e');
    return {};
  });
  side.useSideView();
  Noggit::Mapping::Endpoint endpoint(app.arguments().at(1), [&](const QString& tool, const QJsonObject& args) -> QJsonObject {
    if (QThread::currentThread() != app.thread()) throw std::runtime_error("Unexpected dispatch thread");
    ++calls;
    if (tool == "browser_view") return {{"url", browser.url().toString()}};
    if (tool == "browser_side_view") return {{"url", side.url(true).toString()}};
    if (tool == "browser_camera_view") return {{"url", browser.url(true).toString()}};
    if (tool == "rotate_camera") { viewId.fill('b'); return {}; }
    if (tool == "stop_browser") { browser.stop(); return {}; }
    if (tool == "map_info") return {{"calls", calls}};
    if (tool == "render_view")
    {
      if (args.value("max_size").toInt() != 320) throw std::runtime_error("Unexpected render arguments");
      QImage image(2, 1, QImage::Format_RGB32);
      image.fill(Qt::green);
      QBuffer buffer;
      if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG"))
        throw std::runtime_error("Could not encode fixture frame");
      return {{"mimeType", "image/png"}, {"data", QString::fromLatin1(buffer.data().toBase64())},
              {"width", image.width()}, {"height", image.height()}};
    }
    if (tool == "quit_fixture")
    {
      QTimer::singleShot(0, &app, &QCoreApplication::quit);
      return {};
    }
    throw std::runtime_error("Unknown fixture operation");
  });
  endpoint.start();
  std::puts("ready");
  std::fflush(stdout);
  QTimer::singleShot(15000, &app, &QCoreApplication::quit);
  return app.exec();
}
