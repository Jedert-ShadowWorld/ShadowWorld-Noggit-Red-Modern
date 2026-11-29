// Execute production skybox draw and light selection with a synthetic mesh.
#include <opengl/scoped.hpp>
#include <opengl/shader.hpp>
#include <noggit/ModelHeaders.h>
#include <noggit/client_data/ModernMapDB2Writer.hpp>
#include <math/bounding_box.hpp>
#include <math/trig.hpp>
#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLFramebufferObject>
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <unordered_set>
#include <array>
#include <map>
#include <math/ray.hpp>
#include <math/sphere.hpp>

void check(bool ok, char const* message) { if (!ok) throw std::runtime_error(message); }
namespace math { struct frustum {}; }
enum class display_mode { in_3D };
struct ModelInstance {
  glm::mat4 matrix{1.f};
  glm::mat4 transformMatrix() const { return matrix; }
  bool isInFrustum(math::frustum const&) const { return true; }
  bool isInRenderDist(float, glm::vec3 const&, display_mode) const { return true; }
};
struct Model {
  bool animated=false, anim_calculated=false, _per_instance_animation=false, animBones=false;
  bool finishedLoading() const { return true; }
  bool loading_failed() const { return false; }
  void animate(glm::mat4 const&, int, int) {}
};
struct ModelRenderPass {
  int index_count=3, index_start=0;
  bool prepareDraw(OpenGL::Scoped::use_program&, Model*, OpenGL::M2RenderState&) { return true; }
  void afterDraw() {}
};
struct ModelRender {
  Model* _model;
  bool _uploaded=false, _single_vao_setup=false;
  GLuint _vao=0, _single_vao=0, _vertices_buffer=0, _indices_buffer=0, _transform_buffer=0, _bone_matrices_buf_tex=0;
  std::vector<ModelRenderPass> _render_passes{ModelRenderPass{}};
  void upload() { _uploaded=true; }
  void updateBoneMatrices() {}
  void draw(glm::mat4 const&, ModelInstance&, OpenGL::Scoped::use_program&, OpenGL::M2RenderState&,
            math::frustum const&, float const&, glm::vec3 const&, int, display_mode, bool, bool);
};
// ACTUAL_DRAW
using Noggit::ClientData::RetailZoneLightPointEdit;
struct Sky { int Id; glm::vec3 pos; float r1=10.f, r2=20.f, weight=0.f;
  unsigned skyParams[8]{12,13,10,13,3,0,0,0}; int curr_sky_param=0; bool global=false, zone_light=false;
  std::vector<RetailZoneLightPointEdit> savedEdits;
  void saveRetail(std::span<RetailZoneLightPointEdit const> edits) { savedEdits.assign(edits.begin(), edits.end()); }
};
struct ZoneLight { unsigned lightId; std::array<glm::vec2,2> _extents; std::vector<glm::vec2> points;
  float zMin=-64000.f,zMax=64000.f; unsigned playerConditionId=0; unsigned id; std::vector<unsigned> pointIds; };
struct ZoneLightVertex { unsigned zoneId, pointId; bool operator==(ZoneLightVertex const&) const = default; };
struct Skies {
  std::vector<Sky> skies;
  std::vector<ZoneLight> zoneLightsWotlk;
  bool _last_global_only=false;
  int _previewLightId=0;
  bool _retailLighting=true;
  struct ZoneVertexMove { ZoneLightVertex vertex; glm::vec2 before; };
  struct ZoneVertexEdit { glm::vec2 saved, current; };
  std::optional<ZoneVertexMove> _movingZoneVertex;
  std::vector<ZoneVertexMove> _zoneVertexUndo;
  std::map<unsigned, ZoneVertexEdit> _zoneVertexEdits;
  std::pair<ZoneLight*,glm::vec2*> findZoneVertex(ZoneLightVertex);
  bool setZoneVertexPosition(ZoneLightVertex, glm::vec2);
  void force_update() {}
  std::optional<ZoneLightVertex> zoneVertexAt(glm::vec2, glm::vec2, glm::mat4 const&, std::optional<glm::vec3>, int) const;
  std::optional<glm::vec3> zoneVertexPosition(ZoneLightVertex);
  bool beginZoneVertexMove(ZoneLightVertex);
  bool previewZoneVertexMove(glm::vec2);
  void finishZoneVertexMove(bool);
  bool canUndoZoneVertexMove() const { return !_movingZoneVertex && !_zoneVertexUndo.empty(); }
  std::optional<ZoneLightVertex> undoZoneVertexMove();
  bool hasUnsavedZoneLightVertices() const;
  void saveRetailLighting(Sky&);
  int atmosphereAt(glm::vec3) const;
  int volumeAt(glm::vec2, glm::vec2, glm::mat4 const&, glm::vec3, float, std::optional<glm::vec3>, bool, int);
  Sky* findSkyById(int id) { for(auto& sky:skies) if(sky.Id==id) return &sky; return nullptr; }
  Sky* findSkyWeights(glm::vec3);
  Sky* findDominantSky(bool global_only=false);
};
// ACTUAL_WEIGHTS

int main(int argc, char** argv) {
  try {
    Skies skies{{{1,{0,0,0}}, {2,{100,0,0}}, {3,{200,0,0}}}};
    for(float x : {95.f, 195.f, 95.f, 400.f}) {
      auto* global=skies.findSkyWeights({x,0,0});
      check(global && global->Id==1, "Sorting substituted a local light for the global light");
      check(global->weight==0.f, "Global light received a local blend weight");
      if(x==95.f) check(skies.findSkyById(2)->weight==1.f, "Nearest local light lost its weight");
      if(x==195.f) check(skies.findSkyById(3)->weight==1.f, "Moving camera failed to switch local light");
    }
    check(skies.findDominantSky()->Id==1, "Global skybox not selected outside local lights");
    skies.findSkyWeights({95,0,0});
    check(skies.findDominantSky()->Id==2, "Local skybox not selected");
    skies.findSkyById(2)->skyParams[0]=0; // death is valid, clear is absent
    skies.findSkyWeights({95,0,0});
    check(skies.findDominantSky()->Id==1, "Missing clear state leaked a conditional sky");
    skies.findSkyById(2)->skyParams[0]=12;
    skies.findSkyById(2)->weight=.4f;
    skies.findSkyById(3)->weight=.5f;
    // Reverse blend: near contributes .4, far .3, global .3.
    check(skies.findDominantSky()->Id==2, "Raw weights overrode effective sky contribution");
    check(skies.findDominantSky(true)->Id==1, "Global preview selected a local sky");
    skies._last_global_only=true;
    check(skies.findDominantSky()->Id==1, "Disabling local atmosphere retained its skybox");
    skies._last_global_only=false;
    check(skies.findDominantSky()->Id==2, "Restoring local atmosphere failed to restore its skybox");
    ZoneLight zone{2, {{{300,300},{310,310}}}, {{300,300},{310,300},{310,310},{300,310}}};
    zone.id=158; zone.pointIds={101,102,103,104};
    zone.zMin=10; zone.zMax=20; skies.zoneLightsWotlk={zone};
    skies.findSkyWeights({305,15,305});
    check(skies.findSkyById(2)->weight==1.f, "Unconditional zone not applied within height range");
    skies.findSkyWeights({305,25,305});
    check(skies.findSkyById(2)->weight==0.f, "Zone leaked above its height range");
    skies.zoneLightsWotlk[0].playerConditionId=123;
    skies.findSkyWeights({305,15,305});
    check(skies.findSkyById(2)->weight==0.f, "PlayerCondition activated without player state");
    check(skies.atmosphereAt({305,15,305})==1, "Ground probe ignored player condition");
    skies.zoneLightsWotlk[0].playerConditionId=0;
    check(skies.atmosphereAt({305,15,305})==2 && skies.atmosphereAt({305,25,305})==1,
          "Ground probe must use the polygon and its height interval");
    check(skies.findSkyById(2)->weight==0.f, "Ground probe mutated camera preview weights");
    ZoneLightVertex const corner{158,103};
    check(skies.beginZoneVertexMove(corner) && skies.previewZoneVertexMove({330,310}),
          "A selected zone vertex did not move in preview");
    check(skies.atmosphereAt({320,15,309})==2, "Zone preview did not refresh polygon bounds");
    skies.finishZoneVertexMove(false);
    check(!skies.hasUnsavedZoneLightVertices() && skies.atmosphereAt({320,15,309})==1,
          "Cancelling the move left changed zone bounds");
    check(skies.beginZoneVertexMove(corner) && skies.previewZoneVertexMove({330,310}), "Reopening vertex drag failed");
    skies.finishZoneVertexMove(true);
    check(skies.hasUnsavedZoneLightVertices() && skies.undoZoneVertexMove()==corner
      && !skies.hasUnsavedZoneLightVertices(), "Undo before saving did not restore the original dirty state");
    check(skies.beginZoneVertexMove(corner) && skies.previewZoneVertexMove({330,310}), "Starting final drag failed");
    skies.finishZoneVertexMove(true);
    auto* zoneSky=skies.findSkyById(2);
    skies.saveRetailLighting(*zoneSky);
    check(!skies.hasUnsavedZoneLightVertices() && zoneSky->savedEdits.size()==1
      && zoneSky->savedEdits.front().id==103 && zoneSky->savedEdits.front().editorX==330.f,
      "Saving did not record the edited vertex and update the dirty baseline");
    check(skies.undoZoneVertexMove()==corner && skies.hasUnsavedZoneLightVertices(),
          "Undo after saving did not schedule a reverse edit");
    skies._previewLightId=2;
    skies.findSkyWeights({400,100,0});
    check(skies.findDominantSky()->Id==2, "Held atmosphere vanished with camera distance");
    skies._previewLightId=0;
    skies.findSkyWeights({400,100,0});
    check(skies.findDominantSky()->Id==1, "Returning to camera preview failed");
    Skies geometry{{{14,{0.f,0.f,0.4f},0.1f,0.2f}}};
    auto pick = [&](glm::vec2 pixel, std::optional<glm::vec3> terrain={}, bool currentOnly=false, int selected=0) {
      return geometry.volumeAt(pixel, {100,100}, glm::mat4(1.f), {0,0,-1}, 2.f, terrain, currentOnly, selected);
    };
    check(pick({50,50})==14, "Visible atmosphere sphere was not picked");
    check(!pick({50,50}, glm::vec3(0.f)), "Terrain in front of the sphere did not occlude volume pick");
    check(!pick({50,50},{},true), "A hidden inactive volume stole a click in current-only mode");
    check(pick({50,50},{},true,14)==14, "The highlighted volume should remain pickable in current-only mode");
    geometry.skies[0].zone_light=true;
    check(pick({60,40})==14, "Clicking a visible ZoneLight box edge missed the source");
    geometry.zoneLightsWotlk = {{14,{},{{0.6f,0.2f},{0.9f,0.2f},{0.8f,0.6f}},-64000.f,64000.f,0,158,{11,12,13}}};
    check(pick({90,50})==14 && !pick({90,65}), "Visible polygon edge selection does not match the rendered line");
    check(geometry.zoneVertexAt({80,50},{100,100},glm::mat4(1.f),{},14)==ZoneLightVertex{158,11},
          "The vertex handle did not pick its exact ZoneLightPoint ID");
    check(!geometry.zoneVertexAt({80,50},{100,100},glm::mat4(1.f),glm::vec3{.6f,0.f,0.f},14)
      && !geometry.zoneVertexAt({80,50},{100,100},glm::mat4(1.f),{},0),
      "An occluded or unselected zone vertex stole a viewport click");
    QGuiApplication app(argc,argv);
    QSurfaceFormat format; format.setVersion(4,1); format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context; context.setFormat(format);
    QOffscreenSurface surface; surface.setFormat(format); surface.create();
    if(!context.create() || !surface.isValid() || !context.makeCurrent(&surface)) return 77;
    auto* f=context.versionFunctions<QOpenGLFunctions_4_1_Core>();
    if(!f || !f->initializeOpenGLFunctions()) return 77;
    OpenGL::context::scoped_setter current(gl,&context);
    OpenGL::program program({
      OpenGL::shader(GL_VERTEX_SHADER, "#version 410 core\nin vec3 pos; in vec3 normal;"
        "in vec2 texcoord1; in vec2 texcoord2; in uvec4 bones_weight; in uvec4 bones_indices;"
        "uniform mat4 transform; uniform bool anim_bones;"
        "void main(){vec3 p=pos; if(anim_bones) p+=normal+vec3(texcoord1+texcoord2,0)"
        "+vec3(bones_weight.xyz+bones_indices.xyz); gl_Position=transform*vec4(p,1);}"),
      OpenGL::shader(GL_FRAGMENT_SHADER, "#version 410 core\nout vec4 color;void main(){color=vec4(0,1,0,1);}")});
    GLuint vaos[3], buffers[2]; gl.genVertexArrays(3,vaos); gl.genBuffers(2,buffers);
    gl.bindVertexArray(vaos[2]);
    ModelVertex vertices[3]{};
    vertices[0].position={-1,-1,0}; vertices[1].position={3,-1,0}; vertices[2].position={-1,3,0};
    std::uint16_t indices[]={0,1,2};
    gl.bindBuffer(GL_ARRAY_BUFFER,buffers[0]);
    gl.bufferData(GL_ARRAY_BUFFER,sizeof(vertices),vertices,GL_STATIC_DRAW);
    gl.bindBuffer(GL_ELEMENT_ARRAY_BUFFER,buffers[1]);
    gl.bufferData(GL_ELEMENT_ARRAY_BUFFER,sizeof(indices),indices,GL_STATIC_DRAW);
    Model model; ModelRender render{&model};
    render._vao=vaos[0]; render._single_vao=vaos[1];
    render._vertices_buffer=buffers[0]; render._indices_buffer=buffers[1];
    ModelInstance instance; OpenGL::M2RenderState state;
    QOpenGLFramebufferObject target(8,8);
    check(target.isValid() && target.bind(), "Cannot create framebuffer");
    f->glViewport(0,0,8,8);
    for(int frame=0;frame<4;++frame) {
      // A caller may leave either no VAO or another mesh bound.
      GLuint previous=frame%2 ? vaos[2] : 0;
      gl.bindVertexArray(previous);
      instance.matrix[3].x=frame==1 ? 10.f : 0.f;
      f->glClearColor(0,0,0,1); f->glClear(GL_COLOR_BUFFER_BIT);
      {
        OpenGL::Scoped::use_program shader(program);
        render.draw(glm::mat4(1.f),instance,shader,state,math::frustum{},1000.f,{},0,display_mode::in_3D,true,true);
      }
      check(f->glGetError()==GL_NO_ERROR, "Skybox draw generated an OpenGL error");
      GLint bound=0; gl.getIntegerv(GL_VERTEX_ARRAY_BINDING,&bound);
      check(static_cast<GLuint>(bound)==previous, "Skybox draw did not restore caller VAO");
      unsigned char pixel[4]{}; f->glReadPixels(4,4,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
      check(pixel[1]==(frame==1 ? 0 : 255), "Skybox disappeared or retained the previous frame transform");
    }
    f->glDeleteVertexArrays(3,vaos); gl.deleteBuffers(2,buffers);
    std::cout<<"PASS: stable global light across sorting; skybox pixels, repeated draw and moving transform on OpenGL\n";
    return 0;
  } catch(std::exception const& e) { std::cerr<<e.what()<<'\n'; return 1; }
}
