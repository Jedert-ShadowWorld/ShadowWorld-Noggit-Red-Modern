// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

namespace Noggit::ClientData
{
  struct LightingFile
  {
    QString path;
    std::optional<QByteArray> previous;
    QByteArray next;
  };

  inline QByteArray readLightingFile(QString const& path)
  {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) throw std::runtime_error("Cannot open " + path.toStdString());
    auto bytes = file.readAll();
    if (file.error() != QFile::NoError || file.size() != bytes.size() || bytes.isEmpty())
      throw std::runtime_error("Cannot read " + path.toStdString());
    return bytes;
  }

  // Encode and validate every table before entering this function. Stage once per
  // changed table, keeping the previous bytes in RAM for rollback on commit errors.
  inline void publishLighting(std::vector<LightingFile> const& files)
  {
    std::vector<std::unique_ptr<QSaveFile>> staged;
    for (auto const& file : files)
    {
      if (file.next.isEmpty() || !QDir().mkpath(QFileInfo(file.path).absolutePath()))
        throw std::runtime_error("Invalid lighting output: " + file.path.toStdString());
      auto output = std::make_unique<QSaveFile>(file.path);
      output->setDirectWriteFallback(false);
      if (!output->open(QIODevice::WriteOnly) || output->write(file.next) != file.next.size())
        throw std::runtime_error("Cannot stage " + file.path.toStdString());
      staged.push_back(std::move(output));
    }
    for (auto const& file : files)
      if (QFileInfo::exists(file.path) != file.previous.has_value()
          || (file.previous && readLightingFile(file.path) != *file.previous))
        throw std::runtime_error("Project DB2 changed during save: " + file.path.toStdString());

    for (std::size_t i = 0; i < files.size(); ++i)
    {
      if (staged[i]->commit()) continue;
      std::string message = "Cannot commit " + files[i].path.toStdString();
      while (i)
      {
        auto const& file = files[--i];
        QSaveFile restore(file.path);
        restore.setDirectWriteFallback(false);
        bool restored = file.previous
            ? restore.open(QIODevice::WriteOnly) && restore.write(*file.previous) == file.previous->size() && restore.commit()
            : QFile::remove(file.path);
        if (!restored) message += "; rollback failed for " + file.path.toStdString();
      }
      throw std::runtime_error(message);
    }
  }
}
