#include "vita_recomp/render_core.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace vita_recomp::render {
namespace {
uint32_t rgba(unsigned r,unsigned g,unsigned b,unsigned a=255){return r|(g<<8)|(b<<16)|(a<<24);}
struct Pixel {float r,g,b,a;};
Pixel unpack(uint32_t c){return {float(c&255),float((c>>8)&255),float((c>>16)&255),float(c>>24)};}
uint32_t pack(Pixel p){
    auto cv=[](float x){return uint32_t(std::clamp(x,0.f,255.f)+.5f);};
    return rgba(cv(p.r),cv(p.g),cv(p.b),cv(p.a));
}
void quad(Frame& f,float x,float y,float w,float h,float z,uint32_t c,Material m,Blend b,bool depth){
    uint16_t v=uint16_t(f.vertices.size());uint32_t first=uint32_t(f.indices.size());
    f.vertices.insert(f.vertices.end(),{{x,y,z,c,0,0},{x+w,y,z,c,1,0},{x+w,y-h,z,c,1,1},{x,y-h,z,c,0,1}});
    for(unsigned i:{0,1,2,0,2,3})f.indices.push_back(uint16_t(v+i));
    f.draws.push_back({first,6,m,b,depth});
}
}
void validate(const Frame& f){
    if(f.vertices.empty()||f.vertices.size()>max_vertices||f.indices.empty()||
       f.indices.size()>max_indices||f.draws.empty()||f.draws.size()>1024)
        throw std::invalid_argument("invalid frame packet size");
    for(const auto& v:f.vertices){
        for(float a:{v.x,v.y,v.z,v.u,v.v})if(!std::isfinite(a))throw std::invalid_argument("nonfinite vertex");
        if(std::abs(v.x)>1||std::abs(v.y)>1||v.z<0||v.z>1||v.u<0||v.u>1||v.v<0||v.v>1)
            throw std::invalid_argument("vertex outside canonical packet");
    }
    for(auto i:f.indices)if(i>=f.vertices.size())throw std::invalid_argument("vertex index outside packet");
    bool texture=false;
    for(auto d:f.draws){
        if(!d.count||d.count%3||uint64_t(d.first)+d.count>f.indices.size()||
           (d.blend!=Blend::opaque&&d.blend!=Blend::alpha)||
           (d.material!=Material::color&&d.material!=Material::texture))
            throw std::invalid_argument("invalid draw range/state");
        texture|=d.material==Material::texture;
    }
    if((texture||f.texture.width||f.texture.height||!f.texture.rgba.empty())&&(!f.texture.width||!f.texture.height||f.texture.width>1024||f.texture.height>1024||
        uint64_t(f.texture.width)*f.texture.height!=f.texture.rgba.size()))
        throw std::invalid_argument("invalid texture extent");
}
Frame test_scene(float phase){
    Frame f;
    // Muted gradient background, procedural tiled texture, layered geometry.
    quad(f,-1,1,2,2,1,rgba(21,30,47),Material::color,Blend::opaque,false);
    f.vertices[2].rgba=rgba(7,10,18);f.vertices[3].rgba=rgba(7,10,18);
    f.texture={64,64,std::vector<uint32_t>(64*64)};
    for(unsigned y=0;y<64;++y)for(unsigned x=0;x<64;++x){
        bool a=((x/8)^(y/8))&1;
        f.texture.rgba[y*64+x]=a?rgba(56,111,134):rgba(26,53,75);
    }
    quad(f,-.84f,.62f,1.68f,1.24f,.7f,0xffffffff,Material::texture,Blend::opaque,true);
    // Tilted colored triangles drawn in intentionally reverse depth order.
    const float dx=.12f*std::sin(phase);
    auto triangle=[&](Vertex a,Vertex b,Vertex c){
        auto n=uint16_t(f.vertices.size());auto start=uint32_t(f.indices.size());
        f.vertices.insert(f.vertices.end(),{a,b,c});
        f.indices.insert(f.indices.end(),{n,uint16_t(n+1),uint16_t(n+2)});
        f.draws.push_back({start,3,Material::color,Blend::opaque,true});
    };
    triangle({-.55f+dx,-.28f,.23f,rgba(255,172,75),0,0},
             {.18f+dx,.55f,.23f,rgba(255,242,173),0,0},
             {.56f+dx,-.34f,.23f,rgba(222,84,56),0,0});
    triangle({-.65f-dx,.28f,.45f,rgba(16,201,190),0,0},
             {.65f-dx,.31f,.45f,rgba(34,119,234),0,0},
             {.02f-dx,-.55f,.45f,rgba(127,57,224),0,0});
    quad(f,-.74f,.03f,1.48f,.095f,.1f,rgba(220,244,255,85),Material::color,Blend::alpha,false);
    // Tiny color samples show GPU channel layout.
    for(unsigned i=0;i<3;++i)quad(f,-.84f+i*.10f,-.73f,.08f,.10f,.1f,
         i==0?rgba(255,40,35):i==1?rgba(43,255,91):rgba(48,105,255),Material::color,Blend::opaque,false);
    validate(f);return f;
}
Frame status_frame(const uint32_t* pixels,uint32_t pitch){
    if(!pixels||pitch<width||pitch>2048)throw std::invalid_argument("invalid status surface");
    Frame f;
    quad(f,-1,1,2,2,.5f,0xffffffff,Material::texture,Blend::opaque,false);
    f.texture={width,height,std::vector<uint32_t>(size_t(width)*height)};
    for(uint32_t y=0;y<height;++y)std::copy_n(pixels+size_t(y)*pitch,width,f.texture.rgba.data()+size_t(y)*width);
    return f;
}
std::vector<uint32_t> reference_draw(const Frame& f,uint32_t w,uint32_t h){
    validate(f);if(!w||!h||w>2048||h>2048)throw std::invalid_argument("invalid reference target");
    std::vector<uint32_t> pixels(size_t(w)*h,0xff000000);
    std::vector<float> depth(pixels.size(),1.f);
    struct P {float x,y,z,u,v;Pixel c;};
    auto convert=[&](Vertex v){return P{(v.x+1)*.5f*w,(1-v.y)*.5f*h,v.z,v.u,v.v,unpack(v.rgba)};};
    auto edge=[](const P& a,const P& b,float x,float y){return (x-a.x)*(b.y-a.y)-(y-a.y)*(b.x-a.x);};
    for(auto d:f.draws)for(uint32_t i=d.first;i<d.first+d.count;i+=3){
        P a=convert(f.vertices[f.indices[i]]),b=convert(f.vertices[f.indices[i+1]]),c=convert(f.vertices[f.indices[i+2]]);
        float area=edge(a,b,c.x,c.y);if(std::abs(area)<1e-6f)continue;
        // Top-left fill convention: orient all triangles alike.
        if(area<0){std::swap(b,c);area=-area;}
        auto top_left=[](const P& p,const P& q){return p.y<q.y||(p.y==q.y&&p.x>q.x);};
        auto inside=[&](float e,const P& p,const P& q){return e>0||(e==0&&top_left(p,q));};
        int minx=std::max(0,int(std::floor(std::min({a.x,b.x,c.x})))),maxx=std::min(int(w)-1,int(std::ceil(std::max({a.x,b.x,c.x}))));
        int miny=std::max(0,int(std::floor(std::min({a.y,b.y,c.y})))),maxy=std::min(int(h)-1,int(std::ceil(std::max({a.y,b.y,c.y}))));
        for(int y=miny;y<=maxy;++y)for(int x=minx;x<=maxx;++x){
            float aa=edge(b,c,x+.5f,y+.5f),bb=edge(c,a,x+.5f,y+.5f),cc=edge(a,b,x+.5f,y+.5f);
            if(!inside(aa,b,c)||!inside(bb,c,a)||!inside(cc,a,b))continue;
            aa/=area;bb/=area;cc/=area;
            float z=aa*a.z+bb*b.z+cc*c.z;size_t at=size_t(y)*w+x;
            if(z>depth[at]+.000001f)continue;
            Pixel src;
            if(d.material==Material::texture){
                float u=aa*a.u+bb*b.u+cc*c.u,v=aa*a.v+bb*b.v+cc*c.v;
                auto tx=std::min(f.texture.width-1,uint32_t(std::clamp(u,0.f,1.f)*f.texture.width));
                auto ty=std::min(f.texture.height-1,uint32_t(std::clamp(v,0.f,1.f)*f.texture.height));
                src=unpack(f.texture.rgba[ty*f.texture.width+tx]);
            }else src={aa*a.c.r+bb*b.c.r+cc*c.c.r,aa*a.c.g+bb*b.c.g+cc*c.c.g,
                       aa*a.c.b+bb*b.c.b+cc*c.c.b,aa*a.c.a+bb*b.c.a+cc*c.c.a};
            if(d.blend==Blend::alpha){
                auto dst=unpack(pixels[at]);float a=src.a/255.f,k=1-a;
                src={src.r*a+dst.r*k,src.g*a+dst.g*k,src.b*a+dst.b*k,src.a*a+dst.a*k};
            }
            pixels[at]=pack(src);if(d.depth_write)depth[at]=z;
        }
    }
    return pixels;
}
}
