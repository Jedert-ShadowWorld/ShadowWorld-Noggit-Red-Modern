#include <noggit/formats/wdt/RetailMapLights.hpp>

#include <math/coordinates.hpp>
#include <noggit/formats/RetailWorldTables.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace Noggit::Formats::RetailMapLights
{
  namespace
  {
    constexpr std::size_t pointSize = 56;
    constexpr std::size_t spotSize = 64;

    struct Layout
    {
      std::optional<RetailWorldTables::Chunk> point;
      std::optional<RetailWorldTables::Chunk> spot;
    };

    Layout readLayout(Bytes const& bytes)
    {
      auto const chunks = RetailWorldTables::chunks(bytes);
      auto const version = RetailWorldTables::required(chunks, "MVER", sizeof(std::uint32_t));
      if (RetailWorldTables::read(bytes, version.payload) != 20)
        throw std::runtime_error("Unsupported _lgt.wdt version.");

      Layout layout;
      for (auto const& chunk : chunks)
      {
        if (chunk.tag == "MPL3")
        {
          if (layout.point || chunk.size % pointSize)
            throw std::runtime_error("Invalid _lgt.wdt MPL3 chunk.");
          layout.point = chunk;
        }
        else if (chunk.tag == "MSLT")
        {
          if (layout.spot || chunk.size % spotSize)
            throw std::runtime_error("Invalid _lgt.wdt MSLT chunk.");
          layout.spot = chunk;
        }
        else if (chunk.tag == "MPL2" || chunk.tag == "MPLT")
          throw std::runtime_error("Unsupported legacy point lights in _lgt.wdt.");
      }
      return layout;
    }

    template<class T>
    T read(char const* record, std::size_t offset)
    {
      T value;
      std::memcpy(&value, record + offset, sizeof(T));
      return value;
    }

    template<class T>
    void write(char* record, std::size_t offset, T value)
    {
      std::memcpy(record + offset, &value, sizeof(T));
    }

    PointLight readPoint(char const* record)
    {
      PointLight point;
      point.id = read<std::uint32_t>(record, 0);
      point.color = {read<std::uint8_t>(record, 6), read<std::uint8_t>(record, 5),
                     read<std::uint8_t>(record, 4), read<std::uint8_t>(record, 7)};
      point.position = math::to_client(read<float>(record, 8), read<float>(record, 12), read<float>(record, 16));
      point.attenuationStart = read<float>(record, 20);
      point.attenuationEnd = read<float>(record, 24);
      point.intensity = read<float>(record, 28);
      point.tileX = read<std::uint16_t>(record, 44);
      point.tileY = read<std::uint16_t>(record, 46);
      point.flags = read<std::uint16_t>(record, 52);
      return point;
    }

    bool sameFloat(float a, float b)
    {
      return std::bit_cast<std::uint32_t>(a) == std::bit_cast<std::uint32_t>(b);
    }

    bool samePoint(PointLight const& a, PointLight const& b)
    {
      return a.id == b.id && a.color == b.color && a.flags == b.flags
          && sameFloat(a.position.x, b.position.x) && sameFloat(a.position.y, b.position.y)
          && sameFloat(a.position.z, b.position.z)
          && sameFloat(a.attenuationStart, b.attenuationStart)
          && sameFloat(a.attenuationEnd, b.attenuationEnd) && sameFloat(a.intensity, b.intensity);
    }

    void writePoint(char* record, PointLight const& point, bool added)
    {
      auto const old = readPoint(record);
      auto const& p = point.position;
      if (added || !sameFloat(old.position.x, p.x) || !sameFloat(old.position.y, p.y) || !sameFloat(old.position.z, p.z))
      {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)
            || p.x < 0.f || p.x >= 64.f * TILESIZE || p.z < 0.f || p.z >= 64.f * TILESIZE)
          throw std::runtime_error("Map light position must be finite and inside the map grid.");
        auto const native = math::to_server(p.x, p.y, p.z);
        write(record, 8, native.x);
        write(record, 12, native.y);
        write(record, 16, native.z);
        write(record, 44, static_cast<std::uint16_t>(static_cast<double>(p.x) / TILESIZE));
        write(record, 46, static_cast<std::uint16_t>(static_cast<double>(p.z) / TILESIZE));
      }

      if (added || !sameFloat(old.attenuationStart, point.attenuationStart)
          || !sameFloat(old.attenuationEnd, point.attenuationEnd))
      {
        if (!std::isfinite(point.attenuationStart) || !std::isfinite(point.attenuationEnd)
            || point.attenuationStart < 0.f || point.attenuationEnd < point.attenuationStart)
          throw std::runtime_error("Map light attenuation requires 0 <= start <= end.");
        write(record, 20, point.attenuationStart);
        write(record, 24, point.attenuationEnd);
      }
      if (added || !sameFloat(old.intensity, point.intensity))
      {
        if (!std::isfinite(point.intensity) || point.intensity < 0.f)
          throw std::runtime_error("Map light intensity must be finite and nonnegative.");
        write(record, 28, point.intensity);
      }
      if (added || old.color != point.color)
      {
        write(record, 4, point.color[2]);
        write(record, 5, point.color[1]);
        write(record, 6, point.color[0]);
        write(record, 7, point.color[3]);
      }
      if (added || old.flags != point.flags)
        write(record, 52, point.flags);

      if (added)
      {
        write(record, 0, point.id);
        write(record, 48, std::int16_t{-1}); // No animation
        write(record, 50, std::int16_t{-1}); // No projected texture
        write(record, 54, std::uint16_t{0x3800}); // Half-precision 0.5
      }
    }
  }

  std::vector<PointLight> parse(Bytes const& bytes)
  {
    auto const layout = readLayout(bytes);
    std::vector<PointLight> points;
    if (!layout.point)
      return points;

    points.reserve(layout.point->size / pointSize);
    std::unordered_set<std::uint32_t> ids;
    for (std::size_t offset = 0; offset < layout.point->size; offset += pointSize)
    {
      auto const point = readPoint(bytes.data() + layout.point->payload + offset);
      if (!ids.insert(point.id).second)
        throw std::runtime_error("Duplicate point light ID in _lgt.wdt.");
      points.push_back(point);
    }
    return points;
  }

  PointChanges changes(Bytes const& original, std::vector<PointLight> const& points)
  {
    auto const baseline = parse(original);
    std::unordered_map<std::uint32_t, PointLight const*> byId;
    for (auto const& point : baseline)
      byId.emplace(point.id, &point);

    PointChanges result;
    std::unordered_set<std::uint32_t> ids;
    for (auto const& point : points)
    {
      if (!ids.insert(point.id).second)
        throw std::runtime_error("Duplicate edited point light ID.");
      auto const saved = byId.find(point.id);
      if (saved == byId.end())
        ++result.added;
      else
      {
        if (!samePoint(point, *saved->second))
          ++result.updated;
        byId.erase(saved);
      }
    }
    result.removed = byId.size();
    return result;
  }

  Bytes update(Bytes const& original, std::vector<PointLight> const& points)
  {
    auto const layout = readLayout(original);
    if (points.size() > std::numeric_limits<std::uint32_t>::max() / pointSize)
      throw std::runtime_error("Too many point lights in _lgt.wdt.");
    if (!layout.point && points.empty())
      return original;

    std::unordered_map<std::uint32_t, char const*> originalPoints;
    if (layout.point)
    {
      for (std::size_t offset = 0; offset < layout.point->size; offset += pointSize)
      {
        auto const record = original.data() + layout.point->payload + offset;
        if (!originalPoints.emplace(read<std::uint32_t>(record, 0), record).second)
          throw std::runtime_error("Duplicate point light ID in _lgt.wdt.");
      }
    }

    std::unordered_set<std::uint32_t> spotIds;
    if (layout.spot)
    {
      for (std::size_t offset = 0; offset < layout.spot->size; offset += spotSize)
        spotIds.insert(RetailWorldTables::read(original, layout.spot->payload + offset));
    }

    auto const header = layout.point ? layout.point->header : original.size();
    auto const tail = layout.point ? layout.point->payload + layout.point->size : original.size();
    Bytes result(original.begin(), original.begin() + header);
    auto const pointBytes = static_cast<std::uint32_t>(points.size() * pointSize);
    result.resize(header + 8 + pointBytes);
    std::memcpy(result.data() + header, "3LPM", 4);
    write(result.data() + header, 4, pointBytes);

    std::unordered_set<std::uint32_t> ids;
    auto record = result.data() + header + 8;
    for (auto const& point : points)
    {
      if (!ids.insert(point.id).second)
        throw std::runtime_error("Duplicate edited point light ID.");
      auto const old = originalPoints.find(point.id);
      bool const added = old == originalPoints.end();
      if (added && (point.id == 0 || spotIds.contains(point.id)))
        throw std::runtime_error("New point light needs a unique positive ID.");
      if (!added)
        std::memcpy(record, old->second, pointSize);
      writePoint(record, point, added);
      record += pointSize;
    }

    result.insert(result.end(), original.begin() + tail, original.end());
    return result;
  }

  std::size_t spotCount(Bytes const& bytes)
  {
    auto const layout = readLayout(bytes);
    return layout.spot ? layout.spot->size / spotSize : 0;
  }

  std::uint32_t nextPointId(Bytes const& bytes)
  {
    auto const layout = readLayout(bytes);
    std::uint32_t maximum = 0;
    if (layout.point)
    {
      for (std::size_t offset = 0; offset < layout.point->size; offset += pointSize)
        maximum = std::max(maximum, RetailWorldTables::read(bytes, layout.point->payload + offset));
    }
    if (layout.spot)
    {
      for (std::size_t offset = 0; offset < layout.spot->size; offset += spotSize)
        maximum = std::max(maximum, RetailWorldTables::read(bytes, layout.spot->payload + offset));
    }
    return maximum < std::numeric_limits<std::uint32_t>::max() ? maximum + 1 : 0;
  }
}
