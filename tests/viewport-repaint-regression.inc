// Exercise the production paint entry using a real Qt widget and framebuffer.
// Only the heavy world renderer after the entry guards is replaced by a color.
#include <QApplication>
#include <QElapsedTimer>
#include <QImage>
#include <QLabel>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLWidget>
#include <QThread>
#include <QVBoxLayout>
#include <cmath>
#include <iostream>
#include <stdexcept>

#define ZoneScoped

struct MapView : QOpenGLWidget
{
  bool retail = true;
  bool _uid_fix_failed = false, _uid_fix_pending = false;
  // Model the old timer flag. Qt repaints between timer ticks must still draw.
  bool _needs_redraw = false;
  unsigned frames = 0;
  QColor scene{40, 120, 210};
  bool usesRetailMapWorkflow() const { return retail; }
  void paintGL() override;
};

// ACTUAL_PAINT_ENTRY
  auto* gl = context()->functions();
  gl->glClearColor(scene.redF(), scene.greenF(), scene.blueF(), 1.f);
  gl->glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  ++frames;
}

void require(bool value, char const* message)
{
  if (!value) throw std::runtime_error(message);
}

template<class Predicate> bool waitFor(Predicate predicate)
{
  QElapsedTimer timer;
  timer.start();
  while (!predicate() && timer.elapsed() < 2000)
  {
    QApplication::processEvents();
    QThread::msleep(1);
  }
  return predicate();
}

int main(int argc, char** argv)
{
  QApplication app(argc, argv);
  QWidget window;
  auto* layout = new QVBoxLayout(&window);
  auto* panel = new QLabel("Lighting Editor", &window);
  auto* view = new MapView;
  layout->addWidget(panel);
  layout->addWidget(view);
  window.resize(320, 240);
  view->setUpdateBehavior(QOpenGLWidget::NoPartialUpdate);
  view->_needs_redraw = true;
  window.show();
  waitFor([&] { return view->isValid(); });
  if (!view->isValid())
  {
    std::cout << "SKIP: Qt OpenGL widget unavailable\n";
    return 77;
  }
  try
  {
    require(waitFor([&] { return view->frames > 0; }), "Initial scene was not drawn");
    for (bool retail : {true, false})
    {
      view->retail = retail;
      for (int i = 0; i < 12; ++i)
      {
        unsigned const previous = view->frames;
        view->_needs_redraw = false;
        view->scene = QColor(40 + i * 4, 120, 210);
        panel->setText(QString("Moving light %1").arg(i));
        view->update();
        require(waitFor([&] { return view->frames > previous; }),
          "Qt repaint between timer ticks skipped the scene (black viewport)");
        auto const pixels = view->grabFramebuffer();
        auto const pixel = pixels.pixelColor(pixels.width() / 2, pixels.height() / 2);
        require(std::abs(pixel.red() - view->scene.red()) <= 1
          && std::abs(pixel.green() - 120) <= 1 && std::abs(pixel.blue() - 210) <= 1,
          "A Qt repaint displayed stale or empty framebuffer pixels");
      }
    }
    // A resize also requests a frame independently of the FPS timer.
    unsigned const previous = view->frames;
    window.resize(360, 260);
    require(waitFor([&] { return view->frames > previous; }), "Resize skipped scene redraw");
    std::cout << "PASS: Qt repaints between timer ticks retain a complete scene\n";
  }
  catch (std::exception const& error)
  {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
