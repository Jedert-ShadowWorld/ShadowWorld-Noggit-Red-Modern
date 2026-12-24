#include <QGuiApplication>
#include "../src/opengl/ShaderFog.hpp"
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLFunctions_4_1_Core>
#include <QFile>
#include <QDir>
#include <QImage>
#include <noggit/ModelHeaders.h>
#include <noggit/rendering/RetailM2Shader.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <cmath>
#include <array>
#include <vector>
#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool v, char const* message) { if (!v) throw std::runtime_error(message); }
QByteArray read(QString const& path) { QFile f(path);require(f.open(QIODevice::ReadOnly),"Cannot read fixture/shader");return OpenGL::expandFog(f.readAll(),f); }
template<class T> T value(QByteArray const& bytes, std::size_t offset) {
  require(offset <= std::size_t(bytes.size()) && sizeof(T) <= std::size_t(bytes.size())-offset,"Fixture range exceeds file");
  T out;std::memcpy(&out,bytes.constData()+offset,sizeof(T));return out;
}
template<class T> std::vector<T> array(QByteArray const& b, std::size_t offset, std::size_t count) {
  require(offset<=std::size_t(b.size()) && count <= (std::size_t(b.size())-offset)/sizeof(T),"Invalid fixture array");
  std::vector<T> out(count);std::memcpy(out.data(),b.constData()+offset,count*sizeof(T));return out;
}
}

int main(int argc, char** argv) {
  QGuiApplication app(argc,argv);
  QSurfaceFormat format;format.setVersion(4,1);format.setProfile(QSurfaceFormat::CoreProfile);
  QOpenGLContext context;context.setFormat(format);
  QOffscreenSurface surface;surface.setFormat(format);surface.create();
  if (!context.create() || !surface.isValid() || !context.makeCurrent(&surface)) return 77;
  auto* f=context.versionFunctions<QOpenGLFunctions_4_1_Core>();
  if (!f || !f->initializeOpenGLFunctions()) return 77;
  try {
    require(argc==2 || argc==4,"Expected GLSL directory [--skin SKIN]");
    auto compile=[&](GLenum kind, QByteArray const& source) {
      auto shader=f->glCreateShader(kind);auto* text=source.constData();GLint n=source.size();
      f->glShaderSource(shader,1,&text,&n);f->glCompileShader(shader);GLint ok=0;f->glGetShaderiv(shader,GL_COMPILE_STATUS,&ok);
      if(!ok){GLint size=0;f->glGetShaderiv(shader,GL_INFO_LOG_LENGTH,&size);QByteArray log(size,'\0');f->glGetShaderInfoLog(shader,size,nullptr,log.data());throw std::runtime_error(log.constData());}return shader;
    };
    QDir shaders(QString::fromLocal8Bit(argv[1]));
    auto vs=compile(GL_VERTEX_SHADER,read(shaders.filePath("m2_vert.glsl")));
    auto fs=compile(GL_FRAGMENT_SHADER,read(shaders.filePath("m2_frag.glsl")));
    auto program=f->glCreateProgram();f->glAttachShader(program,vs);f->glAttachShader(program,fs);f->glLinkProgram(program);
    GLint linked=0;f->glGetProgramiv(program,GL_LINK_STATUS,&linked);require(linked,"Production M2 shader link failed");f->glUseProgram(program);
    auto uniform=[&](char const* name){return f->glGetUniformLocation(program,name);};
    GLuint vao=0,vbo=0,ebo=0,matricesBuffer=0,lightingBuffer=0,texture=0,fbo=0,color=0;
    f->glGenVertexArrays(1,&vao);f->glBindVertexArray(vao);
    f->glGenBuffers(1,&vbo);f->glGenBuffers(1,&ebo);f->glGenBuffers(1,&matricesBuffer);f->glGenBuffers(1,&lightingBuffer);
    auto attrib=[&](char const* name,int size,std::size_t offset) {auto loc=f->glGetAttribLocation(program,name);if(loc<0)return;f->glEnableVertexAttribArray(loc);f->glVertexAttribPointer(loc,size,GL_FLOAT,GL_FALSE,sizeof(ModelVertex),reinterpret_cast<void*>(offset));};
    f->glBindBuffer(GL_ARRAY_BUFFER,vbo);attrib("pos",3,offsetof(ModelVertex,position));attrib("normal",3,offsetof(ModelVertex,normal));attrib("texcoord1",2,offsetof(ModelVertex,texcoords));attrib("texcoord2",2,offsetof(ModelVertex,texcoords)+sizeof(glm::vec2));
    f->glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,ebo);
    glm::mat4 identity(1.f);
    for(auto name:{"transform","tex_matrix_1","tex_matrix_2"}) f->glUniformMatrix4fv(uniform(name),1,GL_FALSE,glm::value_ptr(identity));
    f->glUniform1i(uniform("anim_bones"),0);f->glUniform1i(uniform("bone_matrices"),2);f->glUniform1i(uniform("tex_unit_lookup_1"),1);f->glUniform1i(uniform("tex_unit_lookup_2"),2);
    f->glUniform1i(uniform("tex1"),0);f->glUniform1i(uniform("tex2"),0);f->glUniform1i(uniform("tex1_index"),0);f->glUniform1i(uniform("tex2_index"),0);
    f->glUniform1i(uniform("blend_mode"),1);f->glUniform1i(uniform("pixel_shader"),5);f->glUniform1i(uniform("unlit"),1);f->glUniform1i(uniform("unfogged"),1);
    f->glUniform4f(uniform("mesh_color"),1,1,1,1);
    std::array<float,19*4> lighting{};lighting[4]=lighting[5]=lighting[6]=1;
    f->glBindBuffer(GL_UNIFORM_BUFFER,lightingBuffer);f->glBufferData(GL_UNIFORM_BUFFER,sizeof(lighting),lighting.data(),GL_STATIC_DRAW);
    f->glUniformBlockBinding(program,f->glGetUniformBlockIndex(program,"lighting"),1);f->glBindBufferBase(GL_UNIFORM_BUFFER,1,lightingBuffer);
    f->glUniformBlockBinding(program,f->glGetUniformBlockIndex(program,"matrices"),0);f->glBindBufferBase(GL_UNIFORM_BUFFER,0,matricesBuffer);
    auto matrices=[&](glm::mat4 view,glm::mat4 projection){std::array<glm::mat4,2> m{view,projection};f->glBindBuffer(GL_UNIFORM_BUFFER,matricesBuffer);f->glBufferData(GL_UNIFORM_BUFFER,sizeof(m),m.data(),GL_DYNAMIC_DRAW);};
    matrices(identity,identity);
    f->glGenTextures(1,&texture);f->glActiveTexture(GL_TEXTURE0);f->glBindTexture(GL_TEXTURE_2D_ARRAY,texture);
    f->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MIN_FILTER,GL_NEAREST);f->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MAG_FILTER,GL_NEAREST);f->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MAX_LEVEL,0);
    std::array<std::array<unsigned char,4>,4> rgba{{{40,180,50,127},{40,180,50,128},{40,180,50,223},{40,180,50,225}}};
    f->glTexImage3D(GL_TEXTURE_2D_ARRAY,0,GL_RGBA8,4,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,rgba.data());
    f->glGenFramebuffers(1,&fbo);f->glBindFramebuffer(GL_FRAMEBUFFER,fbo);f->glGenTextures(1,&color);f->glBindTexture(GL_TEXTURE_2D,color);
    auto viewport=[&](int w,int h){f->glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);f->glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,color,0);require(f->glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE,"Incomplete framebuffer");f->glViewport(0,0,w,h);};
    viewport(4,1);
    f->glDisable(GL_BLEND);f->glDisable(GL_DEPTH_TEST);f->glDisable(GL_CULL_FACE);f->glDisable(GL_DITHER);f->glDisable(GL_FRAMEBUFFER_SRGB);
    std::vector<ModelVertex> vertices(4);std::array<glm::vec3,4> positions{{{-1,-1,0},{1,-1,0},{1,1,0},{-1,1,0}}};std::array<glm::vec2,4> uv{{{0,0},{1,0},{1,1},{0,1}}};
    for(int i=0;i<4;++i){vertices[i].position=positions[i];vertices[i].normal={0,0,1};vertices[i].texcoords[0]=uv[i];}
    std::vector<std::uint16_t> indices{0,1,2,0,2,3};
    auto uploadMesh=[&]{f->glBindBuffer(GL_ARRAY_BUFFER,vbo);f->glBufferData(GL_ARRAY_BUFFER,vertices.size()*sizeof(ModelVertex),vertices.data(),GL_STATIC_DRAW);f->glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,ebo);f->glBufferData(GL_ELEMENT_ARRAY_BUFFER,indices.size()*sizeof(std::uint16_t),indices.data(),GL_STATIC_DRAW);};uploadMesh();
    auto draw=[&](bool retail,int w,int h){
      f->glUniform1i(uniform("retail_alpha_key"),retail);f->glUniform1i(uniform("retail_materials"),retail);f->glClearColor(0,0,0,0);f->glClear(GL_COLOR_BUFFER_BIT);f->glDrawElements(GL_TRIANGLES,GLsizei(indices.size()),GL_UNSIGNED_SHORT,nullptr);
      QImage pixels(w,h,QImage::Format_RGBA8888);f->glReadPixels(0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,pixels.bits());unsigned count=0;
      for(int y=0;y<h;++y)for(int x=0;x<w;++x)if(pixels.constScanLine(y)[4*x+3])++count;
      return count;
    };
    for(float opacity:{1.f,.5f}){f->glUniform4f(uniform("mesh_color"),1,1,1,opacity);auto legacy=draw(false,4,1),retail=draw(true,4,1);require(legacy==1,"Legacy alpha-key changed");require(retail==3,"Retail midpoint alpha-key/opacity boundary failed");}
    f->glUniform4f(uniform("mesh_color"),1,1,1,1);
    // Read the continuous alpha sent to MSAA, before implementation-defined sample quantization.
    auto cutout = rgba;
    cutout[0][3]=0; cutout[2][3]=128; cutout[3][3]=255;
    f->glTexSubImage3D(GL_TEXTURE_2D_ARRAY,0,0,0,0,4,1,1,GL_RGBA,GL_UNSIGNED_BYTE,cutout.data());
    f->glUniform1i(uniform("alpha_to_coverage"),1);
    draw(true,4,1);
    std::array<unsigned char,16> coverage{};
    f->glReadPixels(0,0,4,1,GL_RGBA,GL_UNSIGNED_BYTE,coverage.data());
    require(coverage[3]==0 && std::abs(int(coverage[7])-128)<=1
        && std::abs(int(coverage[11])-128)<=1 && coverage[15]==255,
        "Alpha-key coverage must preserve endpoints and midpoint");
    f->glUniform1i(uniform("alpha_to_coverage"),0);
    f->glTexSubImage3D(GL_TEXTURE_2D_ARRAY,0,0,0,0,4,1,1,GL_RGBA,GL_UNSIGNED_BYTE,rgba.data());
    {
      // Draw the instanced world variant with both the common VAO and the
      // MODD color/direction overrides used by interior decorations.
      GLuint const single = program;
      program = f->glCreateProgram();
      for (bool vertex : {true,false})
      {
        auto source = read(shaders.filePath(vertex ? "m2_vert.glsl" : "m2_frag.glsl"));
        source.insert(source.indexOf('\n', source.indexOf("#version")), "\n#define instanced");
        auto shader = compile(vertex ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER,source);
        f->glAttachShader(program,shader);
        f->glDeleteShader(shader);
      }
      f->glLinkProgram(program);
      f->glGetProgramiv(program,GL_LINK_STATUS,&linked);
      require(linked,"Instanced M2 shader link failed");
      f->glUseProgram(program);
      GLuint worldVao;
      f->glGenVertexArrays(1,&worldVao);
      f->glBindVertexArray(worldVao);
      f->glBindBuffer(GL_ARRAY_BUFFER,vbo);
      f->glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,ebo);
      attrib("pos",3,offsetof(ModelVertex,position));
      attrib("normal",3,offsetof(ModelVertex,normal));
      attrib("texcoord1",2,offsetof(ModelVertex,texcoords));
      int const transform = f->glGetAttribLocation(program,"transform");
      for(int i=0;i<4;++i)
        context.functions()->glVertexAttrib4f(transform+i,i==0,i==1,i==2,i==3);
      auto const block = f->glGetUniformBlockIndex(program,"lighting");
      f->glUniformBlockBinding(program,block,1);
      f->glUniformBlockBinding(program,f->glGetUniformBlockIndex(program,"matrices"),0);
      GLint bytes=0;
      f->glGetActiveUniformBlockiv(program,block,GL_UNIFORM_BLOCK_DATA_SIZE,&bytes);
      std::vector<float> worldLighting(bytes/sizeof(float),0.f);
      worldLighting[14]=-1.f;
      f->glBindBuffer(GL_UNIFORM_BUFFER,lightingBuffer);
      f->glBufferData(GL_UNIFORM_BUFFER,bytes,worldLighting.data(),GL_DYNAMIC_DRAW);
      f->glUniform1i(uniform("bone_matrices"),2);
      f->glUniform1i(uniform("tex_unit_lookup_1"),1);
      f->glUniformMatrix4fv(uniform("tex_matrix_1"),1,GL_FALSE,glm::value_ptr(identity));
      f->glUniform1i(uniform("pixel_shader"),5);
      f->glUniform4f(uniform("mesh_color"),1,1,1,1);
      f->glUniform1i(uniform("unfogged"),1);
      f->glUniform4f(uniform("doodad_ambient"),50.f/255.f,2.f/255.f,2.f/255.f,1.f);
      f->glUniform3f(uniform("doodad_direct"),0,0,1);
      auto sample = [&](float dir, bool unlit) {
        f->glUniform3f(uniform("doodad_direction"),0,0,dir);
        f->glUniform1i(uniform("unlit"),unlit);
        require(draw(true,4,1)==4,"Lost M2 surface coverage");
        std::array<unsigned char,4> pixel{};
        f->glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel.data());
        return std::array<int,3>{pixel[0],pixel[1],pixel[2]};
      };
      require(sample(-1,false)==std::array<int,3>{8,1,0},"MODD ambient or MOLT backface mismatch");
      require(sample(1,false)==std::array<int,3>{8,1,50},"MOLT direction or direct light lost");
      require(sample(1,true)==std::array<int,3>{40,180,50},"MODD overrides changed an unlit layer");
      f->glUniform4f(uniform("doodad_ambient"),0,0,0,0);
      require(sample(1,false)==std::array<int,3>{0,0,0},"MODD light leaked to an ordinary instance");
      // As in the single-bone glow mesh, local +X is the normal of a YZ quad.
      for (int i=0;i<4;++i)
      {
        vertices[i].position={0,positions[i].y,-positions[i].x};
        vertices[i].normal={1,0,0};
      }
      uploadMesh();
      f->glEnable(GL_CULL_FACE);
      f->glUniform1i(uniform("anim_bones"),1);
      f->glUniform1i(uniform("rigid_billboard"),1);
      require(sample(1,true)==std::array<int,3>{40,180,50},"Rigid billboard collapsed or reversed winding");
      f->glDisable(GL_CULL_FACE);
      for(int i=0;i<4;++i){vertices[i].position=positions[i];vertices[i].normal={0,0,1};}
      f->glBindVertexArray(vao);
      uploadMesh();
      f->glDeleteVertexArrays(1,&worldVao);
      f->glDeleteProgram(program);
      program=single;
      f->glUseProgram(program);
    }
    // Exercise the real fragment shader with world lighting disabled and dimmed.
    // Unlit Retail materials must not black out, while legacy behavior is unchanged.
    f->glUniform1i(uniform("blend_mode"),0);
    auto lightCase=[&](bool retail,bool unlit,float ambient) {
      lighting[4]=lighting[5]=lighting[6]=ambient;
      // A nonzero direction keeps the lit control well-defined even with diffuse=0.
      lighting[12]=1.f;
      f->glBindBuffer(GL_UNIFORM_BUFFER,lightingBuffer);
      f->glBufferData(GL_UNIFORM_BUFFER,sizeof(lighting),lighting.data(),GL_DYNAMIC_DRAW);
      f->glUniform1i(uniform("unlit"),unlit);
      draw(retail,4,1);
      std::array<unsigned char,16> pixels{};
      f->glReadPixels(0,0,4,1,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
      return std::array<unsigned char,3>{pixels[0],pixels[1],pixels[2]};
    };
    for(float ambient:{0.f,.25f}) {
      auto retail=lightCase(true,true,ambient);
      require(retail==std::array<unsigned char,3>{40,180,50},"Retail unlit color depends on world ambient");
      auto legacy=lightCase(false,true,ambient);
      for(int channel=0;channel<3;++channel)
        require(std::abs(int(legacy[channel])-int(std::lround(rgba[0][channel]*ambient)))<=1,"Legacy unlit lighting changed");
    }
    require(lightCase(true,false,0.f)==std::array<unsigned char,3>{0,0,0},"Lit Retail material bypasses world lighting");
    require(lightCase(true,false,.25f)[1]>0 && lightCase(true,false,.25f)[1]<180,"Lit Retail material ignores dim ambient");
    // Keep clip coordinates fixed while varying the actual camera distance.
    auto fogGreen = [&](float distance, float start) {
      glm::mat4 view(1.f), projection(1.f);
      // Move the non-instanced sky plane with the camera. Its world-space
      // altitude is sampled independently of its distance from the eye.
      glm::mat4 world(1.f);
      world[3].y = lighting[43];
      view[3].y = -world[3].y;
      f->glUniformMatrix4fv(uniform("transform"),1,GL_FALSE,glm::value_ptr(world));
      view[3].z = -distance;
      projection[3].z = distance;
      matrices(view,projection);
      lighting[3]=start;
      lighting[7]=500.f;
      lighting[11]=lighting[15]=1.f;
      return int(lightCase(true,true,0.f)[1]);
    };
    f->glUniform1i(uniform("unfogged"),0);
    require(fogGreen(25,50)==180 && std::abs(fogGreen(275,50)-90)<=1 && fogGreen(501,50)==0,
            "Fog distances must use absolute world units");
    require(fogGreen(499,500)==180 && fogGreen(501,550)==0,"Invalid fog range");
    // At full haze a ONE, ONE_MINUS_SRC_ALPHA layer must preserve the fog background.
    f->glUniform1i(uniform("blend_mode"),7);
    lighting[9]=1.f;
    require(std::abs(fogGreen(501,50)-127)<=1, "BlendAdd absorbed the background haze twice");
    lighting[9]=0.f;
    f->glUniform1i(uniform("blend_mode"),0);
    lighting[32]=2.f; lighting[39]=1.f; lighting[55]=1.f; lighting[71]=20.f;
    require(fogGreen(10,0)==180 && std::abs(fogGreen(1020,0)-66)<=1,"Retail density or legacy fog cutoff");
    lighting[33]=4.f; lighting[35]=1.f;
    require(std::abs(fogGreen(1020,0)-66)<=1,"Upper fog added at ground level");
    lighting[43]=100.f;
    require(std::abs(fogGreen(1020,0)-24)<=1,"Height density ignored");
    lighting[43]=.5f;
    require(std::abs(fogGreen(1020,0)-30)<=1,"Cubic height transition");
    lighting[53]=1.f; lighting[55]=0.f;
    require(std::abs(fogGreen(1020,0)-45)<=1,"LightData height curve coefficient order");
    lighting[43]=0.f;
    lighting[37]=300.f;
    int const beyond = fogGreen(301,0);
    require(beyond > 0 && beyond < fogGreen(290,0) && beyond < 140,"Fog ramp cut off distant geometry");
    lighting[38]=1000.f; lighting[41]=1.f; lighting[68]=520.f;
    require(std::abs(fogGreen(1020,0)-86)<=1,"End color ignored its distance or start offset");
    lighting[41]=0.f; lighting[57]=1.f; lighting[61]=1.f; lighting[75]=1.f;
    require(std::abs(fogGreen(150,0)-90)<=1 && fogGreen(301,0)==0,"Authored distance curve ignored");
    std::fill(lighting.begin()+32,lighting.end(),0.f);
    f->glUniform1i(uniform("unfogged"),1);
    require(fogGreen(600,50)==180,"Unfogged material faded");
    matrices(identity,identity);
    lighting.fill(0.f);
    // MCNR's lighting basis stores a world normal as (-z,y,-x). Compare model
    // lighting against the terrain dot product, including the editor's
    // no-directional-light vector (0,-1,0) and a direction with distinct axes.
    for (glm::vec3 direction : {glm::vec3(0,-1,0), glm::normalize(glm::vec3(-2,-3,1))})
    {
      for (glm::vec3 normal : {glm::vec3(0,1,0), glm::vec3(0,-1,0),
                              glm::normalize(glm::vec3(2,1,-3))})
      {
        for (auto& vertex : vertices) vertex.normal=normal;
        uploadMesh();
        lighting.fill(0.f);
        lighting[0]=lighting[1]=lighting[2]=.6f;
        lighting[4]=lighting[5]=lighting[6]=.1f;
        lighting[12]=direction.x;lighting[13]=direction.y;lighting[14]=direction.z;
        f->glBindBuffer(GL_UNIFORM_BUFFER,lightingBuffer);
        f->glBufferData(GL_UNIFORM_BUFFER,sizeof(lighting),lighting.data(),GL_DYNAMIC_DRAW);
        f->glUniform1i(uniform("unlit"),0);
        for (bool retail : {true,false})
        {
          draw(retail,4,1);
          std::array<unsigned char,16> pixels{};
          f->glReadPixels(0,0,4,1,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
          auto const light = retail ? direction : glm::vec3(-direction.x,direction.z,-direction.y);
          auto const lightingNormal = retail ? glm::vec3(-normal.z,normal.y,-normal.x) : normal;
          float const nDotL=std::max(glm::dot(lightingNormal,-light),0.f);
          float const expectedLight=.1f*(.9f+.2f*nDotL)+.6f*nDotL;
          for (unsigned channel=0;channel<3;++channel)
            require(std::abs(int(pixels[channel])-int(std::lround(rgba[0][channel]*expectedLight)))<=1,
                retail ? "Retail M2 world light direction differs from terrain" : "Legacy M2 light direction changed");
        }
      }
    }
    for (auto& vertex : vertices) vertex.normal={0,0,1};
    uploadMesh();
    lighting.fill(0.f);
    lightCase(true,true,1.f);
    f->glUniform1i(uniform("blend_mode"),1);
    auto validStages=[](std::uint16_t combo,unsigned count,std::vector<std::uint16_t> const& lookup,
        std::vector<int> const& special,std::size_t textures) {
      return Noggit::Rendering::validRetailM2Textures(combo,count,lookup,special,textures,[](std::size_t type){return type==7;});
    };
    require(validStages(0,3,{0,1,2},{-1,-1,7},2),"Valid third-stage replacement rejected");
    require(!validStages(0,3,{0,1,2},{-1,-1,8},2),"Missing replacement can reuse stale binding");
    require(!validStages(0,3,{0,1,3},{-1,-1,7},3),"Bad third-stage lookup accepted");
    require(!validStages(0,3,{0,1,2},{-1,-1,-1},2),"Missing third-stage texture accepted");
    require(!validStages(1,3,{0,1,2},{-1,-1,-1},3),"Truncated stage combo accepted");
    require(!validStages(65535,2,std::vector<std::uint16_t>(65537,0),{-1},1),"Stage combo uint16 overflow accepted");
    // The production mapper selects authored shader IDs, all three UV stages,
    // and edge fade. Feed those contracts directly into the production shaders.
    for(auto id:{20,25,29,31,36,256})
      require(!Noggit::Rendering::retailM2Shader(0x8000|id),"Unsupported Retail shader silently mapped");
    require(!Noggit::Rendering::retailM2Shader(0x14),"Legacy shader entered Retail table");
    // ShaderMapper's Opaque_Mod_Add_Wgt uses Diffuse_T1_Env, not T1_T1.
    auto weighted = Noggit::Rendering::retailM2Shader(0x8010);
    require(weighted && weighted->uv == std::array<int,3>{1,0,3},
        "Weighted Retail material lost its environment coordinate stage");
    GLuint second=0,third=0;f->glGenTextures(1,&second);f->glGenTextures(1,&third);
    auto stageTexture=[&](int unit,GLuint handle,int width,unsigned char const* pixels) {
      f->glActiveTexture(GL_TEXTURE0+unit);f->glBindTexture(GL_TEXTURE_2D_ARRAY,handle);
      f->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
      f->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
      f->glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MAX_LEVEL,0);
      f->glTexImage3D(GL_TEXTURE_2D_ARRAY,0,GL_RGBA8,width,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
    };
    std::array<unsigned char,4> a{64,96,128,64}, b{128,64,32,128}, c{32,16,64,192};
    stageTexture(0,texture,1,a.data());stageTexture(1,second,1,b.data());stageTexture(3,third,1,c.data());
    f->glUniform1i(uniform("tex2"),1);f->glUniform1i(uniform("tex3"),3);
    f->glUniform1i(uniform("tex3_index"),0);
    f->glUniformMatrix4fv(uniform("tex_matrix_3"),1,GL_FALSE,glm::value_ptr(identity));
    auto material=[&](int id,bool fade=false) {
      auto mapped=Noggit::Rendering::retailM2Shader(0x8000|id);require(bool(mapped),"Expected Retail shader unavailable");
      f->glUniform1i(uniform("pixel_shader"),mapped->pixel);
      for(unsigned i=0;i<3;++i){auto name=QByteArray("tex_unit_lookup_")+QByteArray::number(i+1);f->glUniform1i(uniform(name.constData()),mapped->uv[i]);}
      f->glUniform1i(uniform("retail_edge_fade"),fade&&mapped->edgeFade);
      draw(true,4,1);
      std::array<unsigned char,16> result{};f->glReadPixels(0,0,4,1,GL_RGBA,GL_UNSIGNED_BYTE,result.data());
      return std::array<unsigned char,4>{result[0],result[1],result[2],result[3]};
    };
    auto expect=[&](int id, std::array<float,3> expected) {
      auto actual=material(id);
      for(unsigned channel=0;channel<3;++channel)
        require(std::abs(int(actual[channel])-int(std::lround(std::clamp(expected[channel],0.f,1.f)*255)))<=2,"Retail combiner RGB mismatch");
    };
    auto A=[&](int i){return a[i]/255.f;};auto B=[&](int i){return b[i]/255.f;};auto C=[&](int i){return c[i]/255.f;};
    f->glUniform1i(uniform("blend_mode"),0);
    {
      auto const masked = Noggit::Rendering::retailM2Shader(0x4014,3);
      require(masked && masked->textures == 3 && masked->uv == std::array<int,3>{1,2,1}
          && !Noggit::Rendering::retailM2Shader(0x4014,2), "Packed SKIN stage count confused");
      f->glUniform1i(uniform("pixel_shader"),masked->pixel);
      f->glUniform1i(uniform("tex_unit_lookup_3"),1);
      std::array<unsigned char,8> mask{0,0,0,0,255,255,255,255};
      stageTexture(3,third,2,mask.data());
      require(draw(true,4,1)==2, "Third-stage mask did not clip the animated pair");
      std::array<unsigned char,16> pixels{};
      f->glReadPixels(0,0,4,1,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
      for(int channel=0;channel<4;++channel)
        require(pixels[channel]==0
             && std::abs(int(pixels[channel+12])-int(std::lround(510*A(channel)*B(channel))))<=1,
                "Masked Mod/Mod2x lost color or opacity");
      stageTexture(3,third,1,c.data());
    }
    for(int id:{0,1,2,3,9,12,17,23,24,33}) {
      std::array<float,3> expected{};
      for(int i=0;i<3;++i){float base=A(i)*B(i)*2*(1-A(3))+A(i)*A(3);
        switch(id){
          case 0: expected[i]=base;break;
          case 1: expected[i]=A(i)+B(i)*B(3);break;
          case 2: expected[i]=A(i)+B(i)*B(3)*(1-A(3));break;
          case 3: expected[i]=base+C(i)*C(3);break;
          case 9: expected[i]=A(i)*B(i)*2*(1-C(3))+C(i)*C(3);break;
          case 12: expected[i]=A(i)*B(i)*(1-A(3))+A(i)*A(3);break;
          case 17: case 24: expected[i]=base*(1-C(3))+C(i)*C(3);break;
          case 23: expected[i]=A(i)*(1-B(3))+B(i)*B(3);break;
          case 33: expected[i]=A(i)*B(i)*2;break;
        }
      }expect(id,expected);
    }
    require(validStages(0,4,{0,1,2,3},{-1,-1,-1,-1},4),"Fourth-stage mask rejected");
    require(!validStages(0,4,{0,1,2,4},{-1,-1,-1,-1},4),"Invalid fourth texture accepted");
    f->glUniform1i(uniform("tex4"),1);
    f->glUniformMatrix4fv(uniform("tex_matrix_4"),1,GL_FALSE,glm::value_ptr(identity));
    f->glUniform3f(uniform("crossfade"),1,0,0);
    expect(18,{A(0),A(1),A(2)});
    f->glUniform3f(uniform("crossfade"),0,1,0);
    expect(18,{B(0),B(1),B(2)});
    f->glUniform3f(uniform("crossfade"),0,.5f,.5f);
    expect(18,{(B(0)+C(0))*.5f,(B(1)+C(1))*.5f,(B(2)+C(2))*.5f});
    f->glUniform3f(uniform("crossfade"),0,0,1);
    expect(22,{C(0),C(1),C(2)});
    expect(19,{A(0),A(1),A(2)});
    expect(35,{A(0)*B(0),A(1)*B(1),A(2)*B(2)});
    f->glUniform1i(uniform("blend_mode"),2);
    require(std::abs(int(material(22)[3])-96)<=2,"Fourth stage must mask the crossfade");
    f->glUniform1i(uniform("blend_mode"),0);
    // A glow stage stays visible without external lighting.
    lighting[4]=lighting[5]=lighting[6]=0;
    f->glBindBuffer(GL_UNIFORM_BUFFER,lightingBuffer);f->glBufferData(GL_UNIFORM_BUFFER,sizeof(lighting),lighting.data(),GL_DYNAMIC_DRAW);
    f->glUniform1i(uniform("unlit"),0);
    expect(3,{C(0)*C(3),C(1)*C(3),C(2)*C(3)});
    lightCase(true,true,1.f);
    // Two stages both use UV1 but only stage 2 is animated: it must select green.
    std::array<unsigned char,8> redGreen{255,0,0,255,0,255,0,255};stageTexture(1,second,2,redGreen.data());
    for(auto& v:vertices){v.texcoords[0]={.25f,.5f};v.texcoords[1]={.75f,.5f};}uploadMesh();
    // Same column-major translation that TextureAnim::calc uploads with GL_FALSE.
    glm::mat4 translated(1.f);translated[3][0]=.5f;
    f->glUniformMatrix4fv(uniform("tex_matrix_2"),1,GL_FALSE,glm::value_ptr(translated));
    auto animated=material(23);require(animated[0]==0&&animated[1]==255&&animated[2]==0,"Texture animation is attached to UV set instead of stage");
    f->glUniformMatrix4fv(uniform("tex_matrix_2"),1,GL_FALSE,glm::value_ptr(identity));
    auto stationary=material(23);require(stationary[0]==255&&stationary[1]==0,"Authored UV1 routing was replaced by UV2");
    // Third stage on authored ID24 selects UV2, not stage one's UV1.
    stageTexture(3,third,2,redGreen.data());a[3]=0;stageTexture(0,texture,1,a.data());
    auto thirdUV=material(24);require(thirdUV[0]==0&&thirdUV[1]==255&&thirdUV[2]==0,"Third material stage does not use authored UV2");
    // At a grazing view a real edge-fade shader removes coverage; without it the
    // same geometry remains covered. Normals/positions are deliberately orthogonal.
    f->glUniform1i(uniform("blend_mode"),2);stageTexture(1,second,1,b.data());stageTexture(0,texture,1,a.data());
    auto noFade=material(33,false),edgeFade=material(33,true);
    require(noFade[3]==0,"Zero authored alpha changed");
    a[3]=255;stageTexture(0,texture,1,a.data());
    noFade=material(33,false);edgeFade=material(33,true);
    require(noFade[3]>0&&edgeFade[3]==0,"Retail view-dependent edge fade not applied");
    if(argc==4){
      require(QByteArray(argv[2])=="--skin","Expected --skin fixture option");
      auto skin=read(QString::fromLocal8Bit(argv[3]));auto view=value<ModelView>(skin,0);
      require(std::memcmp(view.id,"SKIN",4)==0,"Not an actual SKIN fixture");
      auto batches=array<ModelTexUnit>(skin,view.ofs_texture_unit,view.n_texture_unit);
      unsigned authored=0;
      for(auto const& batch:batches)if(batch.shader_id&0x8000){
        auto mapped=Noggit::Rendering::retailM2Shader(batch.shader_id);
        require(bool(mapped)&&mapped->textures<=batch.texture_count&&batch.texture_count<=4,"Actual high-bit batch unsupported or wrong stage count");
        ++authored;
      }
      require(authored>0,"Expected actual authored high-bit batches");
    }
    require(f->glGetError()==GL_NO_ERROR,"OpenGL error in M2 alpha-key regression");
    // Exercise the same quad in all particle modes with the BC3 mask
    // corner value from the waterfall and a separate ordinary RGBA tint.
    program=f->glCreateProgram();
    f->glAttachShader(program,compile(GL_VERTEX_SHADER,read(shaders.filePath("particle_vert.glsl"))));
    f->glAttachShader(program,compile(GL_FRAGMENT_SHADER,read(shaders.filePath("particle_frag.glsl"))));
    f->glLinkProgram(program);
    f->glGetProgramiv(program,GL_LINK_STATUS,&linked);
    require(linked,"Production particle shader link failed");
    f->glUniformBlockBinding(program,f->glGetUniformBlockIndex(program,"lighting"),1);
    f->glUseProgram(program);
    f->glGenVertexArrays(1,&vao);
    f->glBindVertexArray(vao);
    for(int i=0;i<4;++i) vertices[i].position=positions[i];
    uploadMesh();
    attrib("position",3,offsetof(ModelVertex,position));
    context.functions()->glVertexAttrib4f(f->glGetAttribLocation(program,"color"),1,1,1,1);
    context.functions()->glVertexAttrib2f(f->glGetAttribLocation(program,"uv"),.25f,.25f);
    f->glUniformMatrix4fv(uniform("model_view_projection"),1,GL_FALSE,glm::value_ptr(identity));
    f->glUniform2f(uniform("atlas"),2,2);
    f->glUniform1i(uniform("tex"),0);
    f->glUniform1i(uniform("detail1"),1);
    f->glUniform1i(uniform("detail2"),1);
    stageTexture(1,second,1,b.data());
    auto particle=[&](int mode, std::array<unsigned char,4> sample) {
      stageTexture(0,texture,1,sample.data());
      f->glUniform1i(uniform("particle_mode"),mode);
      f->glClear(GL_COLOR_BUFFER_BIT);
      f->glDrawElements(GL_TRIANGLES,6,GL_UNSIGNED_SHORT,nullptr);
      std::array<unsigned char,4> pixel{};
      f->glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel.data());
      return pixel;
    };
    require(particle(0,a)==a,"Ordinary RGBA particle changed");
    f->glUniform1f(uniform("alpha_test"),1.f/255.f);
    auto edge=particle(1,{0,252,248,255});
    require(!edge[0] && !edge[1] && !edge[2] && !edge[3],"Additive ripple contributes cyan at its edge");
    auto mist=particle(2,{255,255,255,0});
    require(mist[0]==128 && std::abs(int(mist[3])-64)<=1,"Packed mist lost detail alpha");
    // Brazier 6404171 has a white RGB atlas (6024796) with a varying alpha.
    // Clear texels must not expose the repeated detail textures.
    f->glUniform1i(uniform("fx_blend"),2);
    auto flameEdge=particle(2,{255,255,255,0});
    require(flameEdge==std::array<unsigned char,4>{},"Alpha flame exposes the quad outside its silhouette");
    auto flameCore=particle(2,{255,255,255,128});
    require(flameCore[0]==128 && std::abs(int(flameCore[3])-32)<=1,"Alpha flame lost the atlas or detail alpha");
    // BlendAdd must leave the background unchanged even with bright,
    // repeating detail under a transparent texel of the primary atlas.
    f->glUniform1f(uniform("alpha_test"),-1.f);
    f->glUniform1i(uniform("fx_blend"),7);
    f->glEnable(GL_BLEND);
    f->glBlendFunc(GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
    f->glClearColor(.2f,.4f,.6f,1.f);
    std::array<unsigned char,4> const background{51,102,153,255};
    require(particle(2,{0,0,0,0})==background,"Packed BlendAdd leaks detail at the edge");
    require(particle(0,{255,255,255,0})==background,"Transparent BlendAdd leaks RGB");
    auto core=particle(2,{255,255,255,255});
    require(core[0]>120 && core[2]<150,"Packed BlendAdd lost emission or absorption");
    // Independent emission from the RGB ramp of portal 197007. With two
    // identical details the source contributes (64,64,48) and absorbs 32/255.
    context.functions()->glVertexAttrib4f(f->glGetAttribLocation(program,"color"),.25f,.5f,.75f,.25f);
    require(particle(3,{0,0,0,0})==background,"Portal detail leaks beyond the silhouette");
    auto portal=particle(3,{255,255,255,255});
    require(std::abs(int(portal[0])-109)<=1 && std::abs(int(portal[1])-153)<=1 &&
            std::abs(int(portal[2])-182)<=1,"Portal emission faded twice or lost absorption");
    context.functions()->glVertexAttrib4f(f->glGetAttribLocation(program,"color"),1,1,1,1);
    lighting.fill(0.f);
    lighting[9]=lighting[11]=lighting[39]=1.f;
    // Camera 1000 yards along Z. Use the same lower-layer cubic as the M2
    // fog fixture above. A zero height curve selects the empty upper layer.
    lighting[32]=2.f; lighting[51]=1000.f; lighting[55]=1.f;
    f->glBindBuffer(GL_UNIFORM_BUFFER,lightingBuffer);
    f->glBufferData(GL_UNIFORM_BUFFER,sizeof(lighting),lighting.data(),GL_DYNAMIC_DRAW);
    require(particle(2,{0,0,0,0})==background,"Fog exposed the BlendAdd quad");
    auto fogCore=particle(2,{255,255,255,255});
    require(fogCore[0]<core[0] && fogCore[1]>core[1],"BlendAdd fog failed to attenuate emission");
    f->glUniform1i(uniform("fx_blend"),4);
    f->glBlendFunc(GL_SRC_ALPHA,GL_ONE);
    require(particle(0,{0,0,0,255})==background,"Fog added light to an additive particle");
    f->glUniform1i(uniform("fx_blend"),7);
    f->glBlendFunc(GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
    context.functions()->glVertexAttrib4f(f->glGetAttribLocation(program,"color"),1,1,1,0);
    require(particle(2,{255,255,255,255})==background,"Expired particle still contributes");
    require(f->glGetError()==GL_NO_ERROR,"Particle GL regression");
    std::cout<<"PASS: production M2 alpha-key cutoff and opacity, unlit lighting, Retail 1-4 stage combiners, emission, per-stage UV animation, third UV, edge fade and unsupported IDs; "
             <<reinterpret_cast<char const*>(f->glGetString(GL_RENDERER))<<'\n';return 0;
  }catch(std::exception const& e){std::cerr<<e.what()<<'\n';return 1;}
}
