#include <noggit/mapping/MappingBrushScript.hpp>
#include <QJsonObject>
#include <iostream>
#include <cmath>
#include <set>
#include <stdexcept>

using Noggit::Mapping::planBrushScript;
using Noggit::Mapping::planTextureStroke;

int main() try
{
  QJsonArray pos{30, 6, 22};
  QString source = "return function(x,y,z,r,n) return {{x=x,y=y,z=z+n,radius=r,kind='raise',amount=math.random()}} end";
  auto stamps = planBrushScript(source, pos, 7, 2);
  if (stamps.size() != 1 || stamps != planBrushScript(source, pos, 7, 2)) return 1;
  auto first = stamps.first().toObject();
  if (first["position"].toArray() != QJsonArray{30, 6, 24} || first["radius"].toInt() != 7) return 1;
  QJsonObject line{{"shape", "polyline"}, {"spacing", 2},
                   {"points", QJsonArray{QJsonArray{4, 1, 0}, QJsonArray{4, 9, 4}, QJsonArray{6, 8, 4}}}};
  if (planTextureStroke({{"path", line}}, 3) != QJsonArray{QJsonArray{4,1,0},QJsonArray{4,5,2},QJsonArray{4,9,4},QJsonArray{6,8,4}})
    return 1;
  line["closed"] = true;
  auto closed = planTextureStroke({{"path",line}}, 3);
  if (closed.first() == closed.last() || closed.size() != 6) return 1;
  QJsonObject ellipse{{"shape", "ellipse"}, {"center", pos}, {"radii", QJsonArray{70,25}}, {"rotation_degrees",90}};
  auto ring = planTextureStroke({{"path", ellipse}}, 3);
  if (ring.size() <= 64 || ring.size()%4 || ring.first() == ring.last()) return 1;
  for (int i = 0; i < ring.size(); ++i)
  {
    auto a = ring[i].toArray(), b = ring[(i+1)%ring.size()].toArray();
    auto x = (a[0].toDouble()-30)/25, z = (a[2].toDouble()-22)/70;
    if (std::abs(x*x+z*z-1) > 1e-8 || std::hypot(a[0].toDouble()-b[0].toDouble(),a[2].toDouble()-b[2].toDouble()) > 2.25) return 1;
  }
  for (auto pattern : {"centered", "uniform", "rim"})
  {
    QJsonObject spray{{"pattern",pattern},{"spread",12},{"count",13},{"seed",762}};
    QJsonObject req{{"spray",spray},{"positions",QJsonArray{QJsonValue(pos)}}};
    auto drops=planTextureStroke(req, 4);
    if (drops.size()!=13 || drops!=planTextureStroke(req,4)) return 1;
    for (auto value : drops)
    {
      auto p=value.toArray();
      auto r=std::hypot(p[0].toDouble()-30,p[2].toDouble()-22);
      if (p[1].toDouble()!=6 || r>12 || (QString(pattern)=="rim" && r<9.6)) return 1;
    }
    spray["seed"]=763; req["spray"]=spray;
    if (drops==planTextureStroke(req,4)) return 1;
  }
  // Ring: an explicit dab count is exact; spaced rings stay on the circle.
  QJsonObject circlePath{{"shape", "ring"}, {"center", QJsonArray{30, 6, 22}}, {"radius", 40}, {"points", 64}};
  auto circle = planTextureStroke({{"path", circlePath}}, 10);
  if (circle.size() != 64 || circle.first().toArray() != QJsonArray{70, 6, 22} || circle.first() == circle.last()) return 1;
  for (auto value : circle)
  {
    auto p = value.toArray();
    if (p.size() != 3 || p[1].toDouble() != 6
        || std::abs(std::hypot(p[0].toDouble() - 30, p[2].toDouble() - 22) - 40) > 1.e-9) return 1;
  }
  QJsonObject spacedRing{{"shape", "ring"}, {"center", QJsonArray{30, 22}}, {"radius", 40}, {"spacing", 5}};
  auto evenRing = planTextureStroke({{"path", spacedRing}}, 10);
  if (evenRing.size() != 52 || evenRing.size() % 4) return 1;
  for (int i = 0; i < evenRing.size(); ++i)
  {
    auto a = evenRing[i].toArray(), b = evenRing[(i + 1) % evenRing.size()].toArray();
    // A [x,z] center uses height 0 and every gap is at most the requested spacing.
    if (a.size() != 3 || a[1].toDouble() != 0
        || std::abs(std::hypot(a[0].toDouble() - 30, a[2].toDouble() - 22) - 40) > 1.e-9) return 1;
    if (std::hypot(a[0].toDouble() - b[0].toDouble(), a[2].toDouble() - b[2].toDouble()) > 5 + 1.e-9) return 1;
  }
  QJsonObject defaultRing{{"shape", "ring"}, {"center", QJsonArray{30, 22}}, {"radius", 40}};
  auto defaultRingDabs = planTextureStroke({{"path", defaultRing}}, 10);
  // Default spacing is .75 * radius; an even dab count keeps the ring symmetric.
  if (defaultRingDabs.size() != 36 || defaultRingDabs.size() % 4) return 1;
  for (auto value : defaultRingDabs)
  {
    auto p = value.toArray();
    if (std::abs(std::hypot(p[0].toDouble() - 30, p[2].toDouble() - 22) - 40) > 1.e-9) return 1;
  }
  // Square border covers the perimeter once; filled square is a clean grid.
  QJsonObject border{{"shape", "square"}, {"center", QJsonArray{30, 6, 22}}, {"width", 20}, {"height", 12}, {"spacing", 4}};
  auto edge = planTextureStroke({{"path", border}}, 10);
  if (edge.size() != 16) return 1;
  std::set<QString> edgeKeys;
  for (auto value : edge)
  {
    auto p = value.toArray();
    if (p.size() != 3 || p[1].toDouble() != 6) return 1;
    double x = p[0].toDouble(), z = p[2].toDouble();
    if (x < 20 || x > 40 || z < 16 || z > 28) return 1;
    if (x != 20 && x != 40 && z != 16 && z != 28) return 1;
    edgeKeys.insert(QString::number(x) + ',' + QString::number(z));
  }
  if (edgeKeys.size() != 16) return 1;
  for (auto corner : {QJsonArray{20, 6, 16}, QJsonArray{40, 6, 16}, QJsonArray{40, 6, 28}, QJsonArray{20, 6, 28}})
  {
    int seen = 0;
    for (auto value : edge) if (value.toArray() == corner) ++seen;
    if (seen != 1) return 1;
  }
  border["filled"] = true;
  auto grid = planTextureStroke({{"path", border}}, 10);
  if (grid.size() != 24) return 1;
  std::set<double> columns, rows;
  std::set<QString> gridKeys;
  for (auto value : grid)
  {
    auto p = value.toArray();
    if (p.size() != 3 || p[1].toDouble() != 6 || p[0].toDouble() < 20 || p[0].toDouble() > 40
        || p[2].toDouble() < 16 || p[2].toDouble() > 28) return 1;
    columns.insert(p[0].toDouble());
    rows.insert(p[2].toDouble());
    gridKeys.insert(QString::number(p[0].toDouble()) + ',' + QString::number(p[2].toDouble()));
  }
  if (columns.size() != 6 || rows.size() != 4 || gridKeys.size() != 24) return 1;
  QJsonObject narrow{{"shape", "rect"}, {"center", QJsonArray{0, 0}}, {"width", 2}, {"height", 3}, {"spacing", 4}};
  // A rectangle narrower than one spacing still gets its four corners.
  if (planTextureStroke({{"path", narrow}}, 10).size() != 4) return 1;
  QJsonObject rectPath = border;
  rectPath["shape"] = "rect";
  if (planTextureStroke({{"path", rectPath}}, 10) != grid) return 1;
  // Gradient line dabs interpolate position and brush pressure together.
  QJsonObject fadePath{{"shape", "gradient_line"}, {"from", QJsonArray{0, 6, 0}}, {"to", QJsonArray{100, 16, 0}},
                       {"start_pressure", 0}, {"end_pressure", 1}, {"spacing", 10}};
  auto fade = planTextureStroke({{"path", fadePath}}, 10);
  if (fade.size() != 11) return 1;
  for (int i = 0; i < fade.size(); ++i)
  {
    auto p = fade[i].toArray();
    if (p.size() != 4) return 1;
    if (std::abs(p[0].toDouble() - 10. * i) > 1.e-9 || std::abs(p[1].toDouble() - (6. + i)) > 1.e-9
        || std::abs(p[2].toDouble()) > 1.e-9 || std::abs(p[3].toDouble() - i / 10.) > 1.e-12) return 1;
  }
  QJsonObject flatFade{{"shape", "gradient_line"}, {"from", QJsonArray{0, 0}}, {"to", QJsonArray{30, 40}},
                       {"start_pressure", 0.25}, {"spacing", 5}};
  auto flat = planTextureStroke({{"path", flatFade}}, 10);
  if (flat.size() != 11) return 1;
  for (auto value : flat)
  {
    auto p = value.toArray();
    // A missing end_pressure repeats start_pressure; [x,z] endpoints use height 0.
    if (p.size() != 4 || p[1].toDouble() != 0 || p[3].toDouble() != 0.25) return 1;
  }
  QJsonObject fadeSpray{{"pattern", "uniform"}, {"spread", 2}, {"count", 3}, {"seed", 9}};
  auto scattered = planTextureStroke({{"path", fadePath}, {"spray", fadeSpray}}, 10);
  if (scattered.size() != 33) return 1;
  for (int i = 0; i < scattered.size(); ++i)
  {
    auto p = scattered[i].toArray(), source = fade[i / 3].toArray();
    // Sprayed dabs keep the pressure of the dab they were scattered from.
    if (p.size() != 4 || p[1].toDouble() != source[1].toDouble() || p[3].toDouble() != source[3].toDouble()) return 1;
    if (std::hypot(p[0].toDouble() - source[0].toDouble(), p[2].toDouble() - source[2].toDouble()) > 2. + 1.e-9) return 1;
  }
  ellipse["spacing"]=1.e-12;
  auto retraced=line;
  retraced["points"]=QJsonArray{QJsonArray{4,1,0},QJsonArray{4,9,4},QJsonArray{4,1,0},QJsonArray{4,9,4}};
  for (auto invalid : {QJsonObject{{"path",ellipse}}, QJsonObject{{"path",retraced}}, QJsonObject{{"path",line},{"positions",QJsonArray{QJsonValue(pos)}}},
                       QJsonObject{{"spray",QJsonObject{{"pattern","uniform"},{"spread",10},{"count",1.5}}},{"positions",QJsonArray{QJsonValue(pos)}}},
                       QJsonObject{{"path",QJsonObject{{"shape","ring"},{"center",QJsonArray{0,0}},{"radius",5},{"points",16},{"spacing",1}}}},
                       QJsonObject{{"path",QJsonObject{{"shape","ring"},{"center",QJsonArray{0,0}},{"radius",5},{"points",2}}}},
                       QJsonObject{{"path",QJsonObject{{"shape","ring"},{"center",QJsonArray{0,0}},{"radius",5},{"spacing",1.e-9}}}},
                       QJsonObject{{"path",QJsonObject{{"shape","square"},{"center",QJsonArray{0,0}},{"width",0},{"height",5}}}},
                       QJsonObject{{"path",QJsonObject{{"shape","rect"},{"center",QJsonArray{0,0}},{"width",5},{"height",5},{"filled","yes"}}}},
                       QJsonObject{{"path",QJsonObject{{"shape","square"},{"center",QJsonArray{0,0}},{"width",500},{"height",500},{"spacing",1.e-9}}}},
                       QJsonObject{{"path",QJsonObject{{"shape","square"},{"center",QJsonArray{0,0}},{"width",5},{"height",5},{"filled",true},{"rotation",5}}}},
                       QJsonObject{{"path",QJsonObject{{"shape","gradient_line"},{"from",QJsonArray{0,0}},{"to",QJsonArray{10,0}},{"start_pressure",1.5}}}},
                       QJsonObject{{"path",QJsonObject{{"shape","gradient_line"},{"from",QJsonArray{0,0}},{"to",QJsonArray{0,0}}}}},
                       QJsonObject{{"path",QJsonObject{{"shape","gradient_line"},{"from",QJsonArray{0,0,0,0}},{"to",QJsonArray{10,0}}}}}})
  {
    try { planTextureStroke(invalid, 3); }
    catch (std::runtime_error const&) { continue; }
    std::cerr << "Invalid texture stroke accepted\n";
    return 1;
  }
  for (auto invalid : {"not Lua!", "return 1", "while true do end",
                       "return function() return io.open('file') end",
                       "return function() local a={} for i=1,32 do a[i]={} end while true do a={a,a} end end",
                       "return function() return {[1]={},[8]={}} end",
                       "return function() return {{radius=0/0}} end",
                       "return function() return {{kind={}}} end"})
  {
    try { planBrushScript(invalid, pos); }
    catch (std::runtime_error const&) { continue; }
    std::cerr << "Invalid brush accepted: " << invalid << '\n';
    return 1;
  }
  return 0;
}
catch (std::exception const& error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
