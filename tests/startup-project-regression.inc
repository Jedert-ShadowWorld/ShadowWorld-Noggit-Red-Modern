// Execute the launcher's production startup routing with isolated real Qt
// settings. The archive/project loader is recorded so accidental eager loading
// fails without touching a client, downloading data or opening modal dialogs.
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QString>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#define Log std::cout
#define LogError std::cerr
struct Configuration { std::string ApplicationProjectPath; };
struct Application
{
  std::shared_ptr<Configuration> configuration = std::make_shared<Configuration>();
  bool forceSelector = false, clientLoaded = false;
  bool GetCommand(int) const { return forceSelector; }
  bool hasClientData() const { return clientLoaded; }
  auto getConfiguration() const { return configuration; }
};
namespace Noggit::Project
{
  struct NoggitProject {};
  struct CurrentProject
  {
    static inline unsigned initializations = 0;
    static void initialize(NoggitProject*) { ++initializations; }
  };
  struct ApplicationProjectReader
  {
    std::optional<NoggitProject> readProject(std::filesystem::path const& path)
    {
      return std::filesystem::exists(path / "fixture.noggitproj")
        ? std::optional<NoggitProject>{NoggitProject{}} : std::nullopt;
    }
  };
}
namespace Noggit::Ui::Windows
{
  struct NoggitWindow
  {
    bool shown = false;
    NoggitWindow(std::shared_ptr<Configuration>, std::shared_ptr<Project::NoggitProject>) {}
    void showMaximized() { shown = true; }
  };
}
struct Launcher;
struct Loader
{
  std::vector<QString> opened;
  std::shared_ptr<Noggit::Project::NoggitProject> loadProject(Launcher*, QString const& path)
  {
    opened.push_back(path);
    return std::make_shared<Noggit::Project::NoggitProject>();
  }
};
struct Launcher
{
  Application* _noggit_application;
  std::unique_ptr<Loader> _load_project_component = std::make_unique<Loader>();
  std::unique_ptr<Noggit::Ui::Windows::NoggitWindow> _project_selection_page;
  bool closed = false, menuReady = false;
  void close() { closed = true; }
  void start()
  {
    auto* noggit_app = _noggit_application;
    // PRODUCTION_STARTUP_ROUTING
    menuReady = true;
  }
};
void require(bool value, char const* message)
{
  if (!value) throw std::runtime_error(message);
}
void testCascPreload();
int main(int argc, char** argv)
{
  QCoreApplication app(argc, argv);
  testCascPreload();
  QTemporaryDir temporary;
  require(temporary.isValid(), "temporary project/settings directory");
  QCoreApplication::setOrganizationName("NoggitRegression");
  QCoreApplication::setApplicationName("StartupRouting");
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary.path());
  auto const collection = temporary.filePath("projects");
  auto const favorite = temporary.filePath("retail-project");
  for (auto const& path : {collection, favorite})
  {
    require(QDir().mkpath(path), "create project directory");
    QFile file(QDir(path).filePath("fixture.noggitproj"));
    require(file.open(QIODevice::WriteOnly), "create project marker");
  }
  QSettings settings;
  settings.clear();
  Application application;
  application.configuration->ApplicationProjectPath = collection.toStdString();
  Launcher initial{&application};
  initial.start();
  require(initial.menuReady && initial._load_project_component->opened.empty()
    && !initial.closed && Noggit::Project::CurrentProject::initializations == 0,
    "opening the menu must not load an unrelated project from the configured collection");
  settings.setValue("favorite_project", 0);
  settings.setValue("auto_load_fav_project", true);
  settings.beginWriteArray("recent_projects", 1);
  settings.setArrayIndex(0);
  settings.setValue("project_path", favorite);
  settings.endArray();
  settings.sync();
  Launcher selected{&application};
  selected.start();
  require(selected._load_project_component->opened == std::vector<QString>{favorite}
    && selected._project_selection_page && selected._project_selection_page->shown && selected.closed,
    "an enabled favorite loads once without probing the project collection");
  for (int mode = 0; mode < 3; ++mode)
  {
    application.forceSelector = mode == 0;
    application.clientLoaded = mode == 1;
    settings.setValue("auto_load_fav_project", mode != 2);
    settings.sync();
    Launcher menu{&application};
    menu.start();
    require(menu.menuReady && menu._load_project_component->opened.empty(),
      "forced menu, returning from an editor and disabled favorite must not load a client");
  }
  std::cout << "PASS: startup menu does not preload the configured project collection\n";
}
