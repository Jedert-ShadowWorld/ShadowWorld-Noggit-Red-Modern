// Run the production Line methods against a device that records GPU ownership.
#include <array>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <glm/glm.hpp>
using GLuint=unsigned;
constexpr unsigned GL_ARRAY_BUFFER=1,GL_ELEMENT_ARRAY_BUFFER=2,GL_STATIC_DRAW=3,
 GL_DYNAMIC_DRAW=4,GL_VERTEX_SHADER=5,GL_FRAGMENT_SHADER=6,GL_FLOAT=7,
 GL_FALSE=0,GL_LINE_STRIP=8,GL_UNSIGNED_SHORT=9;
void require(bool ok,char const* message){if(!ok)throw std::runtime_error(message);}
struct Device {
 unsigned next=1,vao=999,element=777,programs=0,programCreates=0,uploads=0,draws=0;
 std::set<unsigned> buffers,vaos;
 template<unsigned target,typename T>void bufferData(unsigned id,std::vector<T> const&,unsigned){
  require(buffers.contains(id),"upload to a dead buffer");
  require(vao!=999 && vaos.contains(vao),"upload modified the caller VAO");
  ++uploads;
 }
 void drawElements(unsigned,unsigned id,int count,unsigned,void*){
  require(vaos.contains(vao)&&buffers.contains(id)&&count>0,"invalid line draw");++draws;
 }
} gl;
namespace OpenGL {
 struct shader{static std::string src_from_qrc(char const* s){return s;}};
 struct program {
  program(std::initializer_list<std::pair<unsigned,std::string>>){++gl.programs;++gl.programCreates;}
  ~program(){--gl.programs;}
 };
 namespace Scoped {
  template<std::size_t N,bool Vao>struct Resources {
   std::array<unsigned,N> ids{};bool generated=false;
   unsigned const& operator[](std::size_t i)const{return ids[i];}
   void upload(){for(auto& i:ids){i=gl.next++;(Vao?gl.vaos:gl.buffers).insert(i);}generated=true;}
   void unload(){if(generated)for(auto i:ids)(Vao?gl.vaos:gl.buffers).erase(i);generated=false;}
   ~Resources(){unload();}
  };
  template<std::size_t N>using deferred_upload_vertex_arrays=Resources<N,true>;
  template<std::size_t N>using deferred_upload_buffers=Resources<N,false>;
  struct vao_binder {
   unsigned old;
   explicit vao_binder(unsigned id):old(gl.vao){gl.vao=id;}
   ~vao_binder(){gl.vao=old;}
  };
  template<unsigned>struct buffer_binder{explicit buffer_binder(unsigned){}};
  struct index_buffer_manual_binder{explicit index_buffer_manual_binder(unsigned){}void bind(){}};
  struct use_program {
   explicit use_program(program&){}
   template<typename T>void uniform(char const*,T const&){}
   void attrib(char const*,int,unsigned,unsigned,int,int){}
  };
 }
}
struct Line {
 void initSpline();
 void draw(glm::mat4x4 const&,std::vector<glm::vec3> const&,glm::vec4 const&,bool);
 void setup_buffers(std::vector<glm::vec3> const&);
 void setup_buffers_interpolated(std::vector<glm::vec3> const&);
 glm::vec3 interpolate(float,glm::vec3,glm::vec3,glm::vec3,glm::vec3);
 void setup_shader();
 void upload_buffers(std::vector<glm::vec3> const&,std::vector<std::uint16_t> const&);
 void unload();
 bool _buffers_are_setup=false;
 int _indice_count=0;
 OpenGL::Scoped::deferred_upload_vertex_arrays<1> _vao;
 OpenGL::Scoped::deferred_upload_buffers<2> _buffers;
 unsigned const& _vertices_vbo=_buffers[0];
 unsigned const& _indices_vbo=_buffers[1];
 std::unique_ptr<OpenGL::program> _program;
};
// ACTUAL_LINE_RENDERER
int main(){try{
 Line line;
 glm::mat4 mvp{1};glm::vec4 color{1};
 line.draw(mvp,{},color,false);
 line.draw(mvp,{{1,2,3}},color,true);
 require(gl.buffers.empty()&&gl.vaos.empty(),"empty lines allocated resources");
 for(int i=0;i<10000;++i){
  line.draw(mvp,{{0,0,0},{1,1,1},{2,0,1}},color,(i%2)!=0);
  require(gl.buffers.size()==2&&gl.vaos.size()==1&&gl.programs==1,"GPU resources grew per frame");
  require(gl.vao==999&&gl.element==777,"line renderer changed caller bindings");
 }
 require(gl.programCreates==1&&gl.draws==10000&&gl.uploads==20000,"unexpected per-frame shader or draw work");
 line.unload();
 require(gl.buffers.empty()&&gl.vaos.empty()&&gl.programs==0,"unload leaked GPU resources");
 line.draw(mvp,{{0,0,0},{1,1,1}},color,true);
 require(gl.buffers.size()==2&&gl.vaos.size()==1&&gl.programs==1,"context reload failed");
 line.unload();
 require(gl.buffers.empty()&&gl.vaos.empty()&&gl.programs==0,"reload teardown leaked");
 std::cout<<"Production line renderer: 10000 straight/spline frames, bounded GPU resources, caller VAO preserved, unload/reload passed\n";
 return 0;
}catch(std::exception const& e){std::cerr<<e.what()<<'\n';return 1;}}
