#include <noggit/client_data/RetailMapLightFile.hpp>

#include <ClientData.hpp>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QSaveFile>

#include <stdexcept>
#include <utility>

namespace
{
  namespace MapLights = Noggit::Formats::RetailMapLights;

  std::runtime_error fileError(QString const& path, QString const& error)
  {
    return std::runtime_error(QStringLiteral("%1: %2").arg(path, error).toStdString());
  }

  MapLights::Bytes readProjectFile(QString const& path)
  {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
      throw fileError(path, file.errorString());

    auto const data = file.readAll();
    if (file.error() != QFileDevice::NoError)
      throw fileError(path, file.errorString());

    return {data.cbegin(), data.cend()};
  }
}

namespace Noggit::ClientData
{
  RetailMapLightFile RetailMapLightFile::load(BlizzardArchive::ClientData& client, std::string const& basename,
                                             std::uint32_t fileDataId)
  {
    using BlizzardArchive::Listfile::FileKey;
    RetailMapLightFile file;
    file._basename = basename;
    file._fileDataId = fileDataId;
    if (basename.empty() || basename == "." || basename == ".." || basename.find_first_of("/\\:") != std::string::npos)
    {
      file.error = "Invalid map directory for map lights.";
      return file;
    }

    auto const filename = "world/maps/" + basename + '/' + basename + "_lgt.wdt";
    file._virtualPath = filename;
    try
    {
      file._projectPath = QString::fromStdString(client.getDiskPath(FileKey(filename)));
      if (!QFileInfo::exists(file._projectPath) && fileDataId)
      {
        auto const idPath = QString::fromStdString(client.getDiskPath(FileKey(fileDataId)));
        if (QFileInfo::exists(idPath))
          file._projectPath = idPath;
      }

      file._projectOverride = QFileInfo::exists(file._projectPath);
      if (file._projectOverride)
        file._bytes = readProjectFile(file._projectPath);
      else if (!fileDataId)
        return file;
      else if (!client.readFile(FileKey(fileDataId), file._bytes))
        throw std::runtime_error("CASC could not read FileDataID " + std::to_string(fileDataId) + '.');

      file.spotCount = MapLights::spotCount(file._bytes);
      file._nextPointId = MapLights::nextPointId(file._bytes);
      file.lights = MapLights::parse(file._bytes);
    }
    catch (std::exception const& exception)
    {
      file.error = "Could not load " + filename + " (FileDataID " + std::to_string(fileDataId) + "): " + exception.what();
      file.spotCount = 0;
      file._nextPointId = 0;
    }
    return file;
  }

  Formats::RetailMapLights::PointChanges RetailMapLightFile::pendingChanges() const
  {
    return lights ? MapLights::changes(_bytes, *lights) : MapLights::PointChanges{};
  }

  void RetailMapLightFile::discardChanges()
  {
    if (!lights)
      return;
    *lights = MapLights::parse(_bytes);
    _nextPointId = MapLights::nextPointId(_bytes);
  }

  void RetailMapLightFile::reload(BlizzardArchive::ClientData& client)
  {
    auto reloaded = load(client, _basename, _fileDataId);
    if (!reloaded.lights)
      throw std::runtime_error(reloaded.error.empty() ? "The map lighting file is no longer available." : reloaded.error);
    *this = std::move(reloaded);
  }

  std::uint32_t RetailMapLightFile::allocatePointId()
  {
    return _nextPointId ? _nextPointId++ : 0;
  }

  void RetailMapLightFile::save(std::vector<PointLight> points)
  {
    if (!lights)
      throw std::runtime_error("This map has no readable _lgt.wdt to edit.");

    auto data = MapLights::update(_bytes, points);
    if (data == _bytes)
      return;

    auto savedPoints = MapLights::parse(data);
    auto const nextSavedId = MapLights::nextPointId(data);
    if (!QDir().mkpath(QFileInfo(_projectPath).absolutePath()))
      throw fileError(_projectPath, QStringLiteral("Could not create the project directory."));

    QLockFile lock(_projectPath + QStringLiteral(".lock"));
    if (!lock.tryLock(0))
      throw fileError(_projectPath, QStringLiteral("Could not lock the project map lights for saving."));
    if (_projectOverride != QFileInfo::exists(_projectPath)
        || (_projectOverride && readProjectFile(_projectPath) != _bytes))
      throw fileError(_projectPath, QStringLiteral("The project file changed on disk. Reopen the map and retry."));

    QSaveFile destination(_projectPath);
    destination.setDirectWriteFallback(false);
    if (!destination.open(QIODevice::WriteOnly)
        || destination.write(data.data(), static_cast<qint64>(data.size())) != static_cast<qint64>(data.size())
        || !destination.commit())
      throw fileError(_projectPath, destination.errorString());

    _bytes = std::move(data);
    lights = std::move(savedPoints);
    if (_nextPointId && (!nextSavedId || nextSavedId > _nextPointId))
      _nextPointId = nextSavedId;
    _projectOverride = true;
  }
}
