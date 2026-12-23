// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/formats/adt/RetailObjectTransfer.hpp>
#include <glm/vec3.hpp>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <cmath>

namespace Noggit::Ui::Prefabs
{
  namespace Transfer = Formats::ADT::RetailObjectTransfer;
  constexpr int maxParts = 256;
  constexpr int maxBytes = 2 * 1024 * 1024;

  struct Part
  {
    QString path;
    std::uint32_t id = 0;
    bool wmo = false;
    glm::vec3 offset{}, angles{};
    float scale = 1.f;
    Transfer::WmoState state; // state.source also carries M2 OBJ0/OBJ1 metadata.
  };

  struct Prefab
  {
    QString name;
    std::vector<Part> parts;
  };

  inline glm::vec3 rotateOffset(glm::vec3 p, float yaw)
  {
    float a = yaw * 0.017453292519943295f;
    return {p.x * std::cos(a) + p.z * std::sin(a), p.y, p.z * std::cos(a) - p.x * std::sin(a)};
  }

  // Reuse the editor's verified OBJ0 / OBJ1 transfer codec, including multi-set
  // WMOs and model LOD definitions. Never carry the original placement UID.
  inline QString pack(Transfer::Instance row, bool lod)
  {
    Transfer::store(row.record, 4, std::uint32_t(0));
    auto bytes = Transfer::write({}, {{std::move(row), {}}}, lod);
    return QString::fromLatin1(QByteArray(reinterpret_cast<char const*>(bytes.data()), int(bytes.size())).toBase64());
  }

  inline Transfer::Instance unpack(QString const& encoded, bool lod, Part const& part)
  {
    if (encoded.size() > 65536)
      throw std::runtime_error("Prefab metadata is too large.");
    auto data = QByteArray::fromBase64(encoded.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
    Transfer::Bytes bytes(data.begin(), data.end());
    auto rows = Transfer::read(bytes, lod);
    if (rows.size() != 1 || rows.begin()->second.wmo != part.wmo ||
        Transfer::word(rows.begin()->second.record, 0) != part.id)
      throw std::runtime_error("Prefab metadata does not match the model.");
    return std::move(rows.begin()->second);
  }

  inline QByteArray encode(Prefab const& value)
  {
    QJsonArray rows;
    auto vector = [](glm::vec3 v) { return QJsonArray{v.x, v.y, v.z}; };
    for (auto const& part : value.parts)
    {
      QJsonObject row{{"path", part.path}, {"fileDataID", double(part.id)}, {"wmo", part.wmo},
                      {"offset", vector(part.offset)}, {"rotation", vector(part.angles)}, {"scale", part.scale}};
      if (part.wmo)
      {
        row["flags"] = part.state.flags;
        row["nameSet"] = part.state.nameSet;
        row["doodadSet"] = part.state.doodadSet;
      }
      if (auto const& source = part.state.source)
      {
        if (!source->lodKnown)
          throw std::runtime_error("Reload the source tiles before saving this selection. LOD information is incomplete.");
        row["obj0"] = pack(source->primary, false);
        if (source->lod) row["obj1"] = pack(*source->lod, true);
      }
      rows.append(row);
    }
    return QJsonDocument(QJsonObject{{"version", 1}, {"name", value.name}, {"parts", rows}}).toJson(QJsonDocument::Compact);
  }

  inline Prefab decode(QByteArray const& bytes)
  {
    if (bytes.size() > maxBytes)
      throw std::runtime_error("This prefab exceeds 2 MiB.");
    auto json = QJsonDocument::fromJson(bytes).object();
    auto parts = json.value("parts").toArray();
    Prefab value{json.value("name").toString().trimmed(), {}};
    if (json.value("version").toInt() != 1 || value.name.isEmpty() || value.name.size() > 80 ||
        parts.isEmpty() || parts.size() > maxParts)
      throw std::runtime_error("Invalid prefab name, part count or version.");

    auto number = [](QJsonValue v, double low, double high)
    {
      if (!v.isDouble() || !std::isfinite(v.toDouble()) || v.toDouble() < low || v.toDouble() > high)
        throw std::runtime_error("Invalid numeric value in prefab.");
      return v.toDouble();
    };
    auto integer = [&](QJsonValue v, std::uint32_t limit)
    {
      auto n = number(v, 0, limit);
      if (n != std::trunc(n)) throw std::runtime_error("Invalid prefab ID.");
      return std::uint32_t(n);
    };
    auto vector = [&](QJsonArray v)
    {
      if (v.size() != 3) throw std::runtime_error("Invalid prefab vector.");
      glm::vec3 result;
      for (int i = 0; i < 3; ++i) result[i] = float(number(v[i], -100000, 100000));
      return result;
    };
    for (auto item : parts)
    {
      auto row = item.toObject();
      if (!row.value("wmo").isBool() || !row.value("path").isString() ||
          (row.contains("obj1") && !row.contains("obj0")))
        throw std::runtime_error("Invalid prefab model or orphaned OBJ1 metadata.");
      Part part;
      part.path = row["path"].toString().replace('\\', '/');
      part.id = integer(row["fileDataID"], UINT32_MAX);
      part.wmo = row["wmo"].toBool();
      if (part.path.isEmpty())
      {
        if (!part.id) throw std::runtime_error("A prefab model has no filename or FileDataID.");
      }
      else
      {
        static QRegularExpression const bad(R"([<>:"|?*\x00-\x1f])");
        if (part.path.size() > 512 || bad.match(part.path).hasMatch() ||
            !part.path.endsWith(part.wmo ? ".wmo" : ".m2", Qt::CaseInsensitive))
          throw std::runtime_error("Expected a client model path.");
        for (auto const& segment : part.path.split('/'))
          if (segment.isEmpty() || segment.endsWith('.') || segment.endsWith(' '))
            throw std::runtime_error("Invalid client model path.");
      }
      part.offset = vector(row["offset"].toArray());
      part.angles = vector(row["rotation"].toArray());
      part.scale = float(number(row["scale"], 1. / 1024., 65535. / 1024.));
      if (part.wmo)
      {
        part.state.flags = std::uint16_t(integer(row["flags"], UINT16_MAX));
        part.state.nameSet = std::uint16_t(integer(row["nameSet"], UINT16_MAX));
        part.state.doodadSet = std::uint16_t(integer(row["doodadSet"], UINT16_MAX));
      }
      if (row.contains("obj0"))
      {
        auto& source = part.state.source.emplace();
        source.primary = unpack(row["obj0"].toString(), false, part);
        source.lodKnown = true;
        if (row.contains("obj1")) source.lod = unpack(row["obj1"].toString(), true, part);
      }
      if ((part.state.flags & 0x80) && (!part.state.source || part.state.source->primary.sets.empty()))
        throw std::runtime_error("Missing WMO doodad sets.");
      value.parts.push_back(std::move(part));
    }
    return value;
  }
}
