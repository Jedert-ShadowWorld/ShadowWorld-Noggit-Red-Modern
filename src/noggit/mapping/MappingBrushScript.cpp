// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "MappingBrushScript.hpp"
#include <QJsonObject>
#include <lua.hpp>
#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <array>
#include <random>
#include <memory>
#include <optional>
#include <stdexcept>

namespace
{
  constexpr size_t heapLimit = 2 * 1024 * 1024;

  void* allocate(void* user, void* ptr, size_t oldSize, size_t newSize)
  {
    auto& used = *static_cast<size_t*>(user);
    if (!ptr) oldSize = 0; // Lua supplies a type tag for fresh allocations.
    if (!newSize)
    {
      used -= oldSize;
      std::free(ptr);
      return nullptr;
    }
    if (newSize > heapLimit - (used - oldSize)) return nullptr;
    void* result = std::realloc(ptr, newSize);
    if (result) used = used - oldSize + newSize;
    return result;
  }

  void check(lua_State* vm, int status)
  {
    if (status != LUA_OK)
    {
      auto msg = lua_tostring(vm, -1);
      throw std::runtime_error(msg ? msg : "Lua brush failed.");
    }
  }

  QString stringAt(lua_State* vm, int index)
  {
    size_t size;
    auto value = lua_tolstring(vm, index, &size);
    if (size > 512) throw std::runtime_error("Brush field exceeds 512 bytes.");
    return QString::fromUtf8(value, int(size));
  }
}

QJsonArray Noggit::Mapping::planBrushScript(QString const& source, QJsonArray const& origin, double radius, int stroke)
{
  auto code = source.toUtf8();
  if (code.isEmpty() || code.size() > 24000) throw std::runtime_error("Expected 1 to 24000 bytes of Lua source.");
  size_t used = 0;
  std::unique_ptr<lua_State, decltype(&lua_close)> state(lua_newstate(allocate, &used), lua_close);
  if (!state) throw std::runtime_error("Could not create brush interpreter.");
  auto* vm = state.get();
  luaL_requiref(vm, LUA_MATHLIBNAME, luaopen_math, 1);
  // Preview and apply start from the same random sequence for this stroke.
  lua_getfield(vm, -1, "randomseed");
  lua_pushinteger(vm, stroke);
  check(vm, lua_pcall(vm, 1, 0, 0));
  lua_pushnil(vm);
  lua_setfield(vm, -2, "randomseed");
  lua_pop(vm, 1);
  lua_sethook(vm, [](lua_State* l, lua_Debug*) { luaL_error(l, "Brush instruction budget exceeded."); },
              LUA_MASKCOUNT, 100000);
  check(vm, luaL_loadbufferx(vm, code.constData(), size_t(code.size()), "mapping brush", "t"));
  check(vm, lua_pcall(vm, 0, 1, 0));
  if (!lua_isfunction(vm, -1)) throw std::runtime_error("Return a function(x, y, z, radius, stroke).");
  if (origin.isEmpty()) return {};
  for (auto coord : origin) lua_pushnumber(vm, coord.toDouble());
  lua_pushnumber(vm, radius);
  lua_pushinteger(vm, stroke);
  check(vm, lua_pcall(vm, 5, 1, 0));
  if (!lua_istable(vm, -1)) throw std::runtime_error("Brush must return an array of stamps.");
  QJsonArray stamps;
  int count = int(lua_rawlen(vm, -1));
  if (count < 1 || count > 64) throw std::runtime_error("Expected 1 to 64 stamps.");
  // Reject sparse arrays and non-array keys before touching the map.
  lua_pushnil(vm);
  while (lua_next(vm, -2))
  {
    if (!lua_isinteger(vm, -2) || lua_tointeger(vm, -2) < 1 || lua_tointeger(vm, -2) > count)
      throw std::runtime_error("Invalid stamp array key.");
    lua_pop(vm, 1);
  }
  for (int i = 1; i <= count; ++i)
  {
    lua_rawgeti(vm, -1, i);
    if (!lua_istable(vm, -1)) throw std::runtime_error("Expected a stamp table.");
    QJsonObject stamp;
    lua_pushnil(vm);
    while (lua_next(vm, -2))
    {
      if (stamp.size() >= 16 || lua_type(vm, -2) != LUA_TSTRING)
        throw std::runtime_error("Invalid stamp fields.");
      auto key = stringAt(vm, -2);
      switch (lua_type(vm, -1))
      {
        case LUA_TNUMBER:
          if (!std::isfinite(lua_tonumber(vm, -1))) throw std::runtime_error("Expected a finite stamp value.");
          stamp[key] = lua_tonumber(vm, -1);
          break;
        case LUA_TSTRING: stamp[key] = stringAt(vm, -1); break;
        case LUA_TBOOLEAN: stamp[key] = bool(lua_toboolean(vm, -1)); break;
        default: throw std::runtime_error("Expected a number, string or boolean stamp field.");
      }
      lua_pop(vm, 1);
    }
    lua_pop(vm, 1);
    stamp["position"] = QJsonArray{stamp.take("x"), stamp.take("y"), stamp.take("z")};
    stamps.append(stamp);
  }
  return stamps;
}

namespace
{
  using Noggit::Mapping::takeField;
  using Point = std::array<double, 3>;
  constexpr double tau = 6.2831853071795864769;

  double bounded(QJsonValue const& value, double min, double max, char const* field)
  {
    if (!value.isDouble() || !std::isfinite(value.toDouble()) || value.toDouble() < min || value.toDouble() > max)
      throw std::runtime_error(std::string("Invalid texture stroke ") + field + ".");
    return value.toDouble();
  }

  double positive(QJsonValue const& value, double max, char const* field)
  {
    auto number = bounded(value, 0, max, field);
    if (number <= 0) throw std::runtime_error(std::string(field) + " must be positive.");
    return number;
  }

  Point point(QJsonValue const& value)
  {
    auto p = value.toArray();
    if (p.size() != 3) throw std::runtime_error("Expected [x,height,z] world position.");
    return {bounded(p[0], -100000, 100000, "x"), bounded(p[1], -100000, 100000, "height"),
            bounded(p[2], -100000, 100000, "z")};
  }

  // Pattern centers and endpoints are horizontal, so [x,z] means height 0 and
  // [x,height,z] keeps an explicit terrain height.
  Point planePoint(QJsonValue const& value)
  {
    auto p = value.toArray();
    if (p.size() != 2 && p.size() != 3) throw std::runtime_error("Expected [x,z] or [x,height,z] position.");
    return {bounded(p[0], -100000, 100000, "x"), p.size() == 3 ? bounded(p[1], -100000, 100000, "height") : 0,
            bounded(p[p.size() - 1], -100000, 100000, "z")};
  }

  int integerField(QJsonValue const& value, int min, int max, char const* field)
  {
    auto number = bounded(value, min, max, field);
    if (number != std::floor(number)) throw std::runtime_error(std::string(field) + " must be an integer.");
    return static_cast<int>(number);
  }

  void checkDabBudget(double count, int budget, char const* shape)
  {
    if (count > budget) throw std::runtime_error(std::string(shape) + " exceeds the dab limit. Increase spacing or shrink the shape.");
  }

  void rejectFields(QJsonObject const& remaining)
  {
    if (!remaining.isEmpty()) throw std::runtime_error(("Unexpected texture stroke field: " + remaining.keys().first()).toStdString());
  }

  int subdivisions(double length, double spacing, int budget)
  {
    double count = std::ceil(length / spacing);
    if (count > budget) throw std::runtime_error("Texture stroke exceeds the dab limit. Increase spacing or shorten the path.");
    return static_cast<int>(count);
  }

  QJsonArray pathPositions(QJsonObject path, double radius, int budget)
  {
    auto shape = takeField(path, "shape").toString();
    bool hasSpacing = path.contains("spacing");
    auto spacing = hasSpacing ? positive(takeField(path, "spacing"), radius, "spacing") : .75 * radius;
    QJsonArray positions;
    if (shape == "ellipse")
    {
      auto center = point(takeField(path, "center"));
      auto radii = takeField(path, "radii").toArray();
      if (radii.size() != 2) throw std::runtime_error("Ellipse requires two radii in world units.");
      double rx = positive(radii[0], 4096, "ellipse radius"), rz = positive(radii[1], 4096, "ellipse radius");
      double angle = path.contains("rotation_degrees") ? bounded(takeField(path, "rotation_degrees"), -360, 360, "rotation") * tau / 360 : 0;
      int count = subdivisions(tau * std::max(rx, rz), spacing, budget);
      count = std::max(8, ((count + 3) / 4) * 4);
      if (count > budget) throw std::runtime_error("Ellipse exceeds the dab limit.");
      for (int i = 0; i < count; ++i)
      {
        double t = tau * i / count;
        double x = rx * std::cos(t), z = rz * std::sin(t);
        positions.append(QJsonArray{center[0] + x * std::cos(angle) - z * std::sin(angle), center[1],
                                    center[2] + x * std::sin(angle) + z * std::cos(angle)});
      }
    }
    else if (shape == "ring")
    {
      // Magic circles, craters and shorelines: dabs evenly spaced on a circle.
      auto center = planePoint(takeField(path, "center"));
      double ringRadius = positive(takeField(path, "radius"), 4096, "ring radius");
      int count;
      if (path.contains("points"))
      {
        if (hasSpacing) throw std::runtime_error("Provide ring points or spacing, not both.");
        count = integerField(takeField(path, "points"), 3, Noggit::Mapping::maxPatternDabs, "ring points");
        checkDabBudget(count, budget, "Ring");
      }
      else
      {
        count = subdivisions(tau * ringRadius, spacing, budget);
        // An even count keeps the start angle and every quarter of the circle aligned.
        count = std::max(8, ((count + 3) / 4) * 4);
        checkDabBudget(count, budget, "Ring");
      }
      for (int i = 0; i < count; ++i)
      {
        double t = tau * i / count;
        positions.append(QJsonArray{center[0] + ringRadius * std::cos(t), center[1],
                                    center[2] + ringRadius * std::sin(t)});
      }
    }
    else if (shape == "square" || shape == "rect")
    {
      // Axis-aligned rectangle: a filled grid or a clean single border.
      auto center = planePoint(takeField(path, "center"));
      double width = positive(takeField(path, "width"), 4096, "rectangle width");
      double height = positive(takeField(path, "height"), 4096, "rectangle height");
      auto filledValue = takeField(path, "filled");
      if (!filledValue.isUndefined() && !filledValue.isBool()) throw std::runtime_error("filled must be a boolean.");
      bool filled = filledValue.toBool();
      // Whole steps per axis, so the actual gap never exceeds the requested spacing.
      double nx = std::max(1.0, std::ceil(width / spacing));
      double nz = std::max(1.0, std::ceil(height / spacing));
      double x0 = center[0] - width / 2, z0 = center[2] - height / 2;
      if (filled)
      {
        double columns = nx + 1, rows = nz + 1;
        checkDabBudget(columns * rows, budget, "Rectangle");
        for (int j = 0; j < int(rows); ++j)
          for (int i = 0; i < int(columns); ++i)
            positions.append(QJsonArray{x0 + width * i / (columns - 1), center[1], z0 + height * j / (rows - 1)});
      }
      else
      {
        checkDabBudget(2 * (nx + nz), budget, "Rectangle border");
        double stepX = width / nx, stepZ = height / nz;
        // Walk the perimeter once so shared corners are emitted exactly once.
        for (int i = 0; i < int(nx); ++i) positions.append(QJsonArray{x0 + stepX * i, center[1], z0});
        for (int j = 0; j < int(nz); ++j) positions.append(QJsonArray{x0 + width, center[1], z0 + stepZ * j});
        for (int i = 0; i <= int(nx); ++i) positions.append(QJsonArray{x0 + width - stepX * i, center[1], z0 + height});
        for (int j = 1; j < int(nz); ++j) positions.append(QJsonArray{x0, center[1], z0 + height - stepZ * j});
      }
    }
    else if (shape == "gradient_line")
    {
      // A straight stroke whose brush pressure fades from start to end.
      auto from = planePoint(takeField(path, "from"));
      auto to = planePoint(takeField(path, "to"));
      double startPressure = path.contains("start_pressure")
        ? bounded(takeField(path, "start_pressure"), 0, 1, "start pressure") : 1;
      double endPressure = path.contains("end_pressure")
        ? bounded(takeField(path, "end_pressure"), 0, 1, "end pressure") : startPressure;
      double dx = to[0] - from[0], dz = to[2] - from[2];
      int segments = subdivisions(std::hypot(dx, dz), spacing, budget - 1);
      if (segments < 1) throw std::runtime_error("A gradient line needs distinct from and to positions.");
      for (int i = 0; i <= segments; ++i)
      {
        double t = double(i) / segments;
        // The fourth value is the pressure of this dab in [0, 1].
        positions.append(QJsonArray{from[0] + dx * t, from[1] + (to[1] - from[1]) * t, from[2] + dz * t,
                                    startPressure + (endPressure - startPressure) * t});
      }
    }
    else if (shape == "polyline")
    {
      auto anchors = takeField(path, "points").toArray();
      auto closedValue = takeField(path, "closed");
      if (!closedValue.isUndefined() && !closedValue.isBool()) throw std::runtime_error("closed must be a boolean.");
      bool closed = closedValue.toBool();
      if (anchors.size() > 128 || anchors.size() < (closed ? 3 : 2)) throw std::runtime_error("Invalid polyline anchor count.");
      // A supplied closing point is equivalent to the implicit last segment.
      if (closed && anchors.first() == anchors.last()) anchors.removeLast();
      auto start = point(anchors.first());
      int segments = closed ? anchors.size() : anchors.size() - 1;
      if (closed)
      {
        auto second = point(anchors[1]);
        bool third = false;
        for (int i = 2; i < segments; ++i)
        {
          auto candidate = point(anchors[i]);
          if ((candidate[0] != start[0] || candidate[2] != start[2]) &&
              (candidate[0] != second[0] || candidate[2] != second[2])) { third = true; break; }
        }
        if (!third) throw std::runtime_error("A closed polyline needs three distinct horizontal vertices.");
      }
      for (int i = 0; i < segments; ++i)
      {
        auto end = point(anchors[(i + 1) % anchors.size()]);
        double dx = end[0] - start[0], dz = end[2] - start[2];
        int count = subdivisions(std::hypot(dx, dz), spacing, budget - positions.size() - (closed ? 0 : 1));
        if (!count) throw std::runtime_error("A polyline segment has zero horizontal length.");
        for (int j = 0; j < count; ++j)
        {
          double t = double(j) / count;
          positions.append(QJsonArray{start[0] + dx * t, start[1] + (end[1] - start[1]) * t, start[2] + dz * t});
        }
        start = end;
      }
      if (!closed) positions.append(anchors.last());
    }
    else throw std::runtime_error(("Expected polyline, ellipse, ring, square or gradient_line texture path; got '" + shape + "'.").toStdString());
    rejectFields(path);
    return positions;
  }

  // Path shapes emit world positions; gradient_line dabs add a pressure value.
  Point pathDab(QJsonValue const& value, std::optional<double>& pressure)
  {
    auto p = value.toArray();
    if (p.size() == 4) pressure = bounded(p[3], 0, 1, "pressure");
    else if (p.size() != 3) throw std::runtime_error("Expected [x,height,z] world position.");
    return {bounded(p[0], -100000, 100000, "x"), bounded(p[1], -100000, 100000, "height"),
            bounded(p[2], -100000, 100000, "z")};
  }
}

QJsonArray Noggit::Mapping::planTextureStroke(QJsonObject const& args, double radius)
{
  if (!std::isfinite(radius) || radius <= 0 || radius > 256) throw std::runtime_error("Invalid texture brush radius.");
  auto spray = args.value("spray").toObject();
  int count = 1;
  QString pattern;
  double spread = 0;
  std::mt19937 random;
  if (args.contains("spray"))
  {
    pattern = takeField(spray, "pattern").toString();
    if (pattern != "uniform" && pattern != "centered" && pattern != "rim") throw std::runtime_error("Unknown spray pattern.");
    spread = positive(takeField(spray, "spread"), 256, "spray spread");
    auto quantity = bounded(takeField(spray, "count"), 1, 32, "spray count");
    auto seed = spray.contains("seed") ? bounded(takeField(spray, "seed"), 0, 2147483647, "spray seed") : 1;
    if (quantity != std::floor(quantity) || seed != std::floor(seed)) throw std::runtime_error("Spray count and seed must be integers.");
    count = int(quantity);
    random.seed(static_cast<unsigned>(seed));
    rejectFields(spray);
  }
  if (args.contains("path") == args.contains("positions")) throw std::runtime_error("Provide positions or a texture path.");
  bool fromPath = args.contains("path");
  auto positions = args["positions"].toArray();
  if (fromPath) positions = pathPositions(args["path"].toObject(), radius, maxPatternDabs / count);
  else if (positions.isEmpty() || positions.size() > 64) throw std::runtime_error("Expected 1 to 64 brush points.");
  if (pattern.isEmpty()) return positions;
  QJsonArray drops;
  // Draw directly from mt19937 so seeds are portable between standard libraries.
  auto unit = [&random]() { return double(random()) / 4294967296.0; };
  for (auto value : positions)
  {
    std::optional<double> pressure;
    auto p = fromPath ? pathDab(value, pressure) : point(value);
    for (int i = 0; i < count; ++i)
    {
      double t = tau * unit(), u = unit();
      // sqrt(u) distributes by area in a disk, sqrt(.64+.36*u) in an annulus.
      double r = spread * (pattern == "uniform" ? std::sqrt(u) : pattern == "rim" ? std::sqrt(.64 + .36 * u) : u);
      QJsonArray drop{p[0] + r * std::cos(t), p[1], p[2] + r * std::sin(t)};
      // Sprayed dabs keep the pressure of the dab they were scattered from.
      if (pressure) drop.append(*pressure);
      drops.append(drop);
    }
  }
  return drops;
}
