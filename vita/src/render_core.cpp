#include "vita_recomp/render_core.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <thread>
#include <condition_variable>
#include <mutex>
#include <functional>
#include <exception>
#include <cfenv>
#ifdef __vita__
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/threadmgr.h>
#endif

namespace vita_recomp::render {
namespace {
// Persistent, bounded row workers for expensive reference fragments.
// The jobs never touch GXM, guest memory, kernel state or mutable shader
// resources. Draw order is serial; pixels owned by different bands are
// disjoint. A failed worker startup leaves the ordinary serial renderer.
class RasterWorkers {
    std::mutex mutex_,run_mutex_;
    std::condition_variable work_,done_;
    std::array<std::thread,2> threads_;
    std::function<void(unsigned)> job_;
    std::exception_ptr error_;
    bool stopping_=false;
    int rounding_=FE_TONEAREST;
    unsigned generation_=0,pending_=0;
    void stop(){
        {std::lock_guard<std::mutex> lock(mutex_);stopping_=true;}
        work_.notify_all();
        for(auto& worker:threads_)if(worker.joinable())worker.join();
    }
    void loop(unsigned band){
#ifdef __vita__
        sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(),SCE_KERNEL_CPU_MASK_USER_ALL);
#endif
        unsigned seen=0;
        std::unique_lock<std::mutex> lock(mutex_);
        for(;;){
            work_.wait(lock,[&]{return stopping_||generation_!=seen;});
            if(stopping_)return;
            seen=generation_;
            lock.unlock();
            std::exception_ptr error;
            try{std::fesetround(rounding_);job_(band);}catch(...){error=std::current_exception();}
            lock.lock();
            if(error&&!error_)error_=error;
            if(!--pending_)done_.notify_one();
        }
    }
public:
    RasterWorkers(){
        try{for(unsigned i=0;i<threads_.size();++i)threads_[i]=std::thread([this,i]{loop(i+1);});}
        catch(...){stop();throw;}
    }
    ~RasterWorkers(){stop();}
    void run(const std::function<void(unsigned)>& job){
        std::lock_guard<std::mutex> serialize(run_mutex_);
        {std::lock_guard<std::mutex> lock(mutex_);job_=job;error_=nullptr;rounding_=std::fegetround();pending_=2;++generation_;}
        work_.notify_all();
        std::exception_ptr error;
        try{job(0);}catch(...){error=std::current_exception();}
        std::unique_lock<std::mutex> lock(mutex_);
        done_.wait(lock,[&]{return !pending_;});
        if(!error)error=error_;
        job_={};
        lock.unlock();
        if(error)std::rethrow_exception(error);
    }
};
RasterWorkers* raster_pool(){
    static const auto pool=[]()->std::unique_ptr<RasterWorkers>{
        try{return std::make_unique<RasterWorkers>();}catch(...){return nullptr;}
    }();
    return pool.get();
}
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
unsigned choose_color_slot(const std::array<ColorSlot,3>& slots,unsigned current,bool restore){
    if(current>=slots.size()||slots[current]==ColorSlot::vacant)
        throw std::invalid_argument("current color slot");
    if(!restore&&slots[current]==ColorSlot::reusable)return current;
    for(auto state:{ColorSlot::reusable,ColorSlot::vacant})
        for(unsigned i=0;i<slots.size();++i)
            if((!restore||i!=current)&&slots[i]==state)return i;
    // Copy-on-write while retaining all previously captured backing.
    return (current+1)%slots.size();
}
uint32_t target_tiles(const TargetSpec& t){
    if(!bounded_surface(t.width,t.height)||t.pitch<t.width||t.pitch>max_surface_dimension||t.samples_log2>2)
        throw std::invalid_argument("invalid target dimensions");
    return (((t.pitch<<(t.samples_log2==2))+79)/80)*(((t.height<<(t.samples_log2!=0))+15)/16);
}
uint32_t target_max_nonaliased_height(uint32_t pitch,uint8_t aa,uint32_t color,uint32_t depth){
    if(!pitch||pitch>max_surface_dimension||aa>2||color>=2048||depth>=2048||color==depth)return 0;
    uint32_t rows_per_tile=((pitch<<(aa==2))+79)/80;
    uint32_t tiles=std::min(2048-std::max(color,depth),std::max(color,depth)-std::min(color,depth));
    return (tiles/rows_per_tile)*(16u>>(aa!=0));
}
void validate_target(const TargetSpec& t){
    auto n=target_tiles(t);
    if(t.color_base>=2048||t.depth_base>=2048||t.color_base+n>2048||t.depth_base+n>2048||
       (t.color_base<t.depth_base+n&&t.depth_base<t.color_base+n))
        throw std::invalid_argument("target EDRAM extent/alias");
}
bool targets_overlap(const TargetSpec& a,const TargetSpec& b){
    validate_target(a);validate_target(b);
    auto an=target_tiles(a),bn=target_tiles(b);
    for(auto x:{a.color_base,a.depth_base})for(auto y:{b.color_base,b.depth_base})
        if(x<y+bn&&y<x+an)return true;
    return false;
}
Frame clear_frame(uint32_t color){
    Frame f;
    quad(f,-1,1,2,2,1,color,Material::color,Blend::opaque,false);
    f.draws[0].depth=Depth::always;
    return f;
}
Frame texture_frame(Texture image){
    Frame f;f.texture=std::move(image);
    quad(f,-1,1,2,2,.5f,0xffffffff,Material::texture,Blend::opaque,false);
    f.draws[0].depth=Depth::always;
    validate(f);return f;
}
Frame texture_frame(std::shared_ptr<const Texture> image){
    if(!image)throw std::invalid_argument("missing presentation image");
    Frame f;f.textures.push_back(std::move(image));
    quad(f,-1,1,2,2,.5f,0xffffffff,Material::texture,Blend::opaque,false);
    f.draws[0].texture_slot=1;f.draws[0].depth=Depth::always;
    validate(f);return f;
}
uint32_t texture_pitch(uint32_t w){
    if(!w||w>max_surface_dimension)throw std::invalid_argument("invalid texture width");
    return (w+7u)&~7u;
}
size_t texture_storage(const Texture& t){
    if(!bounded_surface(t.width,t.height)||uint64_t(t.width)*t.height!=t.rgba.size())
        throw std::invalid_argument("invalid texture extent");
    return size_t(texture_pitch(t.width))*t.height*4;
}
const Texture& texture_for(const Frame& f,uint16_t slot){
    if(!slot)return f.texture;
    if(slot>f.textures.size()||!f.textures[slot-1])throw std::invalid_argument("invalid frame texture slot");
    return *f.textures[slot-1];
}
Viewport default_viewport(uint32_t w,uint32_t h){return {w*.5f,w*.5f,-float(h)*.5f,h*.5f,1,0};}
Scissor effective_scissor(const Draw& d,uint32_t w,uint32_t h){
    if(!d.scissor)return {0,0,w,h};
    auto s=*d.scissor;
    if(s.left>s.right||s.top>s.bottom||s.right>w||s.bottom>h)
        throw std::invalid_argument("scissor outside target");
    return s;
}
uint32_t effective_blend_word(const Draw& d) noexcept{
    if(d.blend_word)return *d.blend_word;
    switch(d.blend){case Blend::alpha:return 0x07060706;case Blend::additive:return 0x01060106;default:return 0x00010001;}
}
bool valid_blend_word(uint32_t word) noexcept{
    if(word&0xe000e000u)return false;
    auto factor=[](uint32_t f){return f<=1||(f>=4&&f<=11)||f==16;};
    for(unsigned shift:{0u,16u}){
        if(!factor((word>>shift)&31)||!factor((word>>(shift+8))&31)||((word>>(shift+5))&7)>4)return false;
    }
    return true;
}
void validate_draw(const Draw& d){
    for(const auto& st:{d.stencil_front,d.stencil_back})
        if(st.test>Depth::always||st.fail>StencilOp::decr_wrap||st.depth_fail>StencilOp::decr_wrap||st.pass>StencilOp::decr_wrap)
            throw std::invalid_argument("invalid stencil state");
    if(d.blend>Blend::additive||d.material>Material::texture||d.depth>Depth::always||
       d.cull>Cull::counterclockwise||d.filter>Filter::linear||d.address_u>Address::mirror_once||d.address_v>Address::mirror_once||
       d.color_mask>15||!valid_blend_word(effective_blend_word(d)))
        throw std::invalid_argument("invalid draw state");
    if(d.alpha_test&&((!d.programmable&&(d.material!=Material::texture||(*d.alpha_test!=Depth::greater_equal&&*d.alpha_test!=Depth::greater)))||*d.alpha_test>Depth::always||!std::isfinite(d.alpha_ref)))throw std::invalid_argument("invalid alpha test");
    if(d.clip_position&&(d.programmable||(d.material!=Material::texture&&!d.float_color)||d.transform!=identity))throw std::invalid_argument("invalid native clip draw");
    if(d.float_color&&(d.programmable||d.material!=Material::color||!d.clip_position))throw std::invalid_argument("invalid float color draw");
    if(d.depth_clamp&&!d.programmable)throw std::invalid_argument("depth clamp needs programmable path");
    if(d.viewport){
        auto v=*d.viewport;
        for(float n:{v.xs,v.xo,v.ys,v.yo,v.zs,v.zo})if(!std::isfinite(n)||std::abs(n)>(d.programmable?32768:16384))
            throw std::invalid_argument("invalid viewport");
        if(!d.programmable&&(v.xs<=0||v.ys>=0||v.zs<0||v.zo<0||v.zs+v.zo>1.f))
            throw std::invalid_argument("unsupported viewport orientation/depth");
    }
    if(d.scissor&&(d.scissor->left>d.scissor->right||d.scissor->top>d.scissor->bottom))
        throw std::invalid_argument("invalid scissor bounds");
    if(d.tinted&&d.material!=Material::texture)throw std::invalid_argument("tinted nontexture draw");
    if(d.affine_texture&&(d.programmable||!d.tinted||d.material!=Material::texture||d.alpha_test))
        throw std::invalid_argument("invalid affine texture draw");
    for(unsigned k=0;k<4;++k){
        float b=d.texture_bias[k],s=d.tint[k];
        if(d.affine_texture&&(!std::isfinite(b)||std::min(b,b+s)<0||std::max(b,b+s)>1))
            throw std::invalid_argument("invalid affine output range");
    }
    for(float n:d.tint)if(!std::isfinite(n)||n<(d.affine_texture?-1.f:0.f)||n>1)throw std::invalid_argument("invalid tint");
    for(float n:d.transform)if(!std::isfinite(n)||std::abs(n)>1e6f)throw std::invalid_argument("invalid draw matrix");
}
void validate(const Frame& f){
    if(f.vertices.empty()||f.vertices.size()>max_vertices||f.indices.empty()||
       f.indices.size()>max_indices||f.draws.empty()||f.draws.size()>max_draws||f.textures.size()>max_frame_textures)
        throw std::invalid_argument("invalid frame packet size");
    for(const auto& v:f.vertices)
        for(float a:{v.x,v.y,v.z,v.u,v.v,v.w})if(!std::isfinite(a)||std::abs(a)>1e6f)throw std::invalid_argument("invalid vertex");
    for(auto i:f.indices)if(i>=f.vertices.size())throw std::invalid_argument("vertex index outside packet");
    size_t total=0;
    if(f.texture.width||f.texture.height||!f.texture.rgba.empty())total=texture_storage(f.texture);
    for(const auto& t:f.textures){
        if(!t)throw std::invalid_argument("null texture snapshot");
        total+=texture_storage(*t);
        if(total>max_texture_bytes)throw std::invalid_argument("frame texture budget");
    }
    size_t program_bytes=0;
    for(const auto& d:f.draws){
        validate_draw(d);
        if(!d.count||d.count%3||uint64_t(d.first)+d.count>f.indices.size())
            throw std::invalid_argument("invalid draw range");
        if(!d.programmable)for(uint32_t i=d.first;i<d.first+d.count;++i){
            const auto& vertex=f.vertices[f.indices[i]];
            if(d.float_color)for(float c:vertex.float_rgba)if(!std::isfinite(c)||c<0||c>1)throw std::invalid_argument("invalid float varying color");
            float w=vertex.w;
            if(w<=0||(!d.clip_position&&w!=1.f))throw std::invalid_argument("invalid native vertex W");
        }
        if(d.programmable){
            const auto& p=*d.programmable;
            program_bytes+=sizeof(p)+p.vertices.size()*sizeof(ShaderVertex);
            if(program_bytes>max_program_bytes||p.vertices.empty()||uint64_t(p.first_vertex)+p.vertices.size()>f.vertices.size()||
               (p.pixel&&p.pixel->vertex)||(!p.pixel&&d.color_mask))throw std::invalid_argument("programmable frame bounds");
            for(uint32_t i=d.first;i<d.first+d.count;++i)
                if(f.indices[i]<p.first_vertex||f.indices[i]-p.first_vertex>=p.vertices.size())throw std::invalid_argument("programmable vertex index");
            for(const auto& v:p.vertices){
                for(float a:v.position)if(!std::isfinite(a)||std::abs(a)>1e6f)throw std::invalid_argument("invalid clip position");
                for(unsigned j=0;j<16;++j)if(p.varying_mask&(1u<<j))for(float a:v.varying[j])
                    if(!std::isfinite(a)||std::abs(a)>1e15f)throw std::invalid_argument("invalid shader varying");
            }
            if(p.pixel)for(unsigned j=0;j<32;++j)if(p.pixel->texture_mask&(1u<<j)){
                const auto& tex=p.samplers[j].texture;
                if(!tex||std::find(f.textures.begin(),f.textures.end(),tex)==f.textures.end())
                    throw std::invalid_argument("unbound programmable sampler");
            }
        }
        if(d.material==Material::texture){(void)texture_storage(texture_for(f,d.texture_slot));}
        else if(d.texture_slot)throw std::invalid_argument("color draw has a texture binding");
    }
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
namespace {
struct Clip {float x,y,z,w,u,v;Pixel c;ShaderVaryings varying{};};
Clip transform(const Vertex& v,const Matrix& m,bool float_color=false){
    return {v.x*m[0]+v.y*m[4]+v.z*m[8]+v.w*m[12],
            v.x*m[1]+v.y*m[5]+v.z*m[9]+v.w*m[13],
            v.x*m[2]+v.y*m[6]+v.z*m[10]+v.w*m[14],
            v.x*m[3]+v.y*m[7]+v.z*m[11]+v.w*m[15],v.u,v.v,float_color?Pixel{v.float_rgba[0]*255.f,v.float_rgba[1]*255.f,v.float_rgba[2]*255.f,v.float_rgba[3]*255.f}:unpack(v.rgba)};
}
Clip lerp(const Clip& a,const Clip& b,float t,uint16_t mask=0){
    auto f=[&](float x,float y){return x+(y-x)*t;};
    Clip v{f(a.x,b.x),f(a.y,b.y),f(a.z,b.z),f(a.w,b.w),f(a.u,b.u),f(a.v,b.v),
        {f(a.c.r,b.c.r),f(a.c.g,b.c.g),f(a.c.b,b.c.b),f(a.c.a,b.c.a)}};
    for(unsigned j=0;j<16;++j)if(mask&(1u<<j))for(unsigned k=0;k<4;++k)v.varying[j][k]=f(a.varying[j][k],b.varying[j][k]);
    return v;
}
float clip_dist(const Clip& v,unsigned plane){
    switch(plane){case 0:return v.w-1e-5f;case 1:return v.x+v.w;case 2:return v.w-v.x;
        case 3:return v.y+v.w;case 4:return v.w-v.y;case 5:return v.z;default:return v.w-v.z;}
}
bool passes(Depth f,float a,float b){
    constexpr float eps=1e-6f;
    switch(f){case Depth::never:return false;case Depth::less:return a<b-eps;
        case Depth::equal:return std::abs(a-b)<=eps;case Depth::less_equal:return a<=b+eps;
        case Depth::greater:return a>b+eps;case Depth::not_equal:return std::abs(a-b)>eps;
        case Depth::greater_equal:return a>=b-eps;default:return true;}
}
bool alpha_passes(Depth f,float a,float b){
    switch(f){case Depth::never:return false;case Depth::less:return a<b;case Depth::equal:return a==b;
        case Depth::less_equal:return a<=b;case Depth::greater:return a>b;case Depth::not_equal:return a!=b;
        case Depth::greater_equal:return a>=b;default:return true;}
}
int wrapped(int x,int n,Address mode){
    if(mode==Address::clamp)return std::clamp(x,0,n-1);
    if(mode==Address::mirror){int period=2*n;int q=(period&(period-1))==0?int(unsigned(x)&unsigned(period-1)):x%period;if(q<0)q+=period;return q<n?q:period-1-q;}
    if((n&(n-1))==0)return int(unsigned(x)&unsigned(n-1));
    int q=x%n;return q<0?q+n:q;
}
Pixel sample(const Texture& t,float u,float v,Filter filter,Address address_u,Address address_v,uint32_t border=0){
    // Xenos mirror-once modes reflect about zero, then apply the
    // non-mirrored edge rule. Halfway clamps texel centers at the
    // image boundary, allowing the edge tap to blend with border.
    auto prep=[](float value,Address& mode){
        switch(mode){
            case Address::mirror_once:mode=Address::clamp;return std::abs(value);
            case Address::mirror_halfway:mode=Address::halfway;return std::clamp(std::abs(value),0.f,1.f);
            case Address::mirror_border:mode=Address::border;return std::abs(value);
            case Address::halfway:return std::clamp(value,0.f,1.f);
            default:return value;
        }
    };
    u=prep(u,address_u);v=prep(v,address_v);
    float x=std::clamp(u,-1e6f,1e6f)*t.width,y=std::clamp(v,-1e6f,1e6f)*t.height;
    // Typical RGBA point/linear hardware texture states. Decode the
    // addressing once per axis rather than modulo/clamp for all four
    // taps. Extents and coordinates are bounded below INT32_MAX.
    auto floor_i=[](float q){auto n=int(q);return n-(q<float(n));};
    if(!t.depth24&&address_u<=Address::mirror&&address_v<=Address::mirror){
        if(filter==Filter::point){
            return unpack(t.rgba[size_t(wrapped(floor_i(y),int(t.height),address_v))*t.width+
                                  wrapped(floor_i(x),int(t.width),address_u)]);
        }
        x-=.5f;y-=.5f;const int a=floor_i(x),b=floor_i(y);
        float fx=x-a,fy=y-b;
        const size_t row0=size_t(wrapped(b,int(t.height),address_v))*t.width,
                     row1=size_t(wrapped(b+1,int(t.height),address_v))*t.width;
        const int col0=wrapped(a,int(t.width),address_u),col1=wrapped(a+1,int(t.width),address_u);
        auto p=unpack(t.rgba[row0+col0]),q=unpack(t.rgba[row0+col1]),
             r=unpack(t.rgba[row1+col0]),s=unpack(t.rgba[row1+col1]);
        auto mix=[&](float i,float j,float k,float l){return (i+(j-i)*fx)*(1-fy)+(k+(l-k)*fx)*fy;};
        return {mix(p.r,q.r,r.r,s.r),mix(p.g,q.g,r.g,s.g),mix(p.b,q.b,r.b,s.b),mix(p.a,q.a,r.a,s.a)};
    }
    auto border_axis=[](int p,int extent,Address mode){return mode>=Address::halfway&&(p<0||p>=extent);};
    auto depth_pixel=[&](uint32_t word,bool is_border){
        if(!t.depth24)return unpack(word);
        // Xenos depth sampling presents normalized depth in every
        // component before descriptor swizzle. Keep full D24 precision.
        float z=is_border?float(word&255):float(word>>8)*(255.f/16777215.f);
        float out[4];
        for(unsigned i=0;i<4;++i){
            unsigned c=(t.depth_swizzle>>(3*i))&7;
            out[i]=c<4?z:c==5?255.f:0.f;
        }
        return Pixel{out[0],out[1],out[2],out[3]};
    };
    auto tex=[&](int a,int b){
        if(border_axis(a,t.width,address_u)||border_axis(b,t.height,address_v))return depth_pixel(border,true);
        return depth_pixel(t.rgba[size_t(wrapped(b,int(t.height),address_v))*t.width+wrapped(a,int(t.width),address_u)],false);
    };
    if(filter==Filter::point){
        // At exactly the upper halfway boundary, nearest selects the
        // last texel (D3D convention); linear still uses a border tap.
        if(address_u==Address::halfway)x=std::min(x,float(t.width-1));
        if(address_v==Address::halfway)y=std::min(y,float(t.height-1));
        return tex(int(std::floor(x)),int(std::floor(y)));
    }
    x-=.5f;y-=.5f;int a=int(std::floor(x)),b=int(std::floor(y));float fx=x-a,fy=y-b;
    auto p=tex(a,b),q=tex(a+1,b),r=tex(a,b+1),s=tex(a+1,b+1);
    auto f=[&](float i,float j,float k,float l){return (i+(j-i)*fx)*(1-fy)+(k+(l-k)*fx)*fy;};
    return {f(p.r,q.r,r.r,s.r),f(p.g,q.g,r.g,s.g),f(p.b,q.b,r.b,s.b),f(p.a,q.a,r.a,s.a)};
}
ShaderVec program_sample(const void* context,unsigned slot,float u,float v,int mag,int min,bool unnormalized,float ox,float oy){
    const auto& p=*static_cast<const ProgrammableDraw*>(context);
    const auto& s=p.samplers.at(slot);
    if(!s.texture||!std::isfinite(u)||!std::isfinite(v))throw std::invalid_argument("invalid programmable sample");
    const auto mf=mag==3?s.filter:Filter(mag),nf=min==3?s.min_filter.value_or(s.filter):Filter(min);
    // Base-level approximation pending derivatives through dependent
    // reads: if min/mag differ, choose bilinear to avoid point aliasing.
    const auto filter=(mf==Filter::linear||nf==Filter::linear)?Filter::linear:Filter::point;
    if(unnormalized){u/=s.texture->width;v/=s.texture->height;}
    u+=ox/s.texture->width;v+=oy/s.texture->height;
    auto c=sample(*s.texture,u,v,filter,s.u,s.v,s.border);
    return {c.r/255,c.g/255,c.b/255,c.a/255};
}
}
static bool full_quad(const Frame& f,const Draw& d) noexcept{
    if(d.programmable||d.alpha_test||d.count!=6||uint64_t(d.first)+6>f.indices.size()||
       d.cull!=Cull::none||d.depth!=Depth::always||d.stencil_front.test!=Depth::always||d.stencil_back.test!=Depth::always||d.viewport||d.scissor)return false;
    unsigned masks[2]={};
    for(unsigned i=0;i<6;++i){
        auto index=f.indices[d.first+i];
        if(index>=f.vertices.size())return false;
        auto p=transform(f.vertices[index],d.transform);
        if(!std::isfinite(p.w)||p.w<=0||!std::isfinite(p.z)||p.z<0||p.z>p.w||
           (p.x!=p.w&&p.x!=-p.w)||(p.y!=p.w&&p.y!=-p.w))return false;
        unsigned bit=1u<<((p.x==p.w?1:0)|(p.y==p.w?2:0));
        if(masks[i/3]&bit)return false;
        masks[i/3]|=bit;
    }
    // Opposite corners of the NDC rectangle must form the shared edge.
    auto shared=masks[0]&masks[1];
    return (masks[0]|masks[1])==15&&(shared==6||shared==9);
}
bool fully_overwrites_target(const Frame& f) noexcept{
    if(f.draws.empty())return false;
    const auto& d=f.draws.front();
    return d.color_mask==15&&effective_blend_word(d)==0x00010001&&full_quad(f,d);
}
bool fully_overwrites_depth_stencil(const Frame& f) noexcept{
    if(f.draws.empty()||!full_quad(f,f.draws.front()))return false;
    const auto& d=f.draws.front();
    auto overwrite=[](const StencilFace& s){
        return s.write_mask==255&&(s.pass==StencilOp::zero||s.pass==StencilOp::replace);
    };
    return d.depth_write&&overwrite(d.stencil_front)&&overwrite(d.stencil_back);
}
bool fully_overwrites_planes(const Frame& f) noexcept{
    return fully_overwrites_target(f)&&fully_overwrites_depth_stencil(f);
}
std::optional<PlaneClear> uniform_plane_clear(const Frame& f,std::optional<PlaneClear> prior) noexcept{
    PlaneClear value=prior.value_or(PlaneClear{0,0,0});
    unsigned known=prior?7u:0u;
    for(const auto& d:f.draws){
        const bool writes_stencil=d.stencil_front.write_mask||d.stencil_back.write_mask;
        if(!d.color_mask&&!d.depth_write&&!writes_stencil)continue;
        if(!full_quad(f,d)){
            if(d.color_mask)known&=~1u;
            if(d.depth_write)known&=~2u;
            if(writes_stencil)known&=~4u;
            continue;
        }
        const auto& v=f.vertices[f.indices[d.first]];
        auto p=transform(v,d.transform);
        const float z=p.z/p.w;
        bool uniform_color=true,uniform_depth=true;
        for(unsigned i=1;i<6;++i){
            const auto& v2=f.vertices[f.indices[d.first+i]];auto p2=transform(v2,d.transform);
            uniform_color&=v2.rgba==v.rgba;uniform_depth&=p2.z/p2.w==z;
        }
        if(d.color_mask){
            if(d.color_mask==15&&effective_blend_word(d)==0x00010001&&d.material==Material::color&&!d.float_color&&uniform_color){value.rgba=v.rgba;known|=1u;}
            else known&=~1u;
        }
        if(d.depth_write){
            if(uniform_depth){value.depth=z;known|=2u;}else known&=~2u;
        }
        if(writes_stencil){
            auto replacement=[](const StencilFace& s)->std::optional<uint8_t>{
                if(s.write_mask!=255)return {};
                if(s.pass==StencilOp::zero)return uint8_t(0);
                if(s.pass==StencilOp::replace)return s.reference;
                return {};
            };
            auto a=replacement(d.stencil_front),b=replacement(d.stencil_back);
            if(a&&b&&a==b){value.stencil=*a;known|=4u;}else known&=~4u;
        }
    }
    if(known!=7u)return {};
    return value;
}
void reference_submit(const Frame& f,ReferenceSurface& surface,uint32_t w,uint32_t h,bool preserve,bool track_writes,bool metadata_only,bool track_color,bool compile_fragments,unsigned raster_workers){
    validate(f);if(!bounded_surface(w,h))throw std::invalid_argument("invalid reference target");
    auto& pixels=surface.color.rgba;auto& depth=surface.depth;auto& stencil=surface.stencil;
    if(preserve){
        if(surface.color.width!=w||surface.color.height!=h||pixels.size()!=size_t(w)*h||depth.size()!=pixels.size()||stencil.size()!=pixels.size())
            throw std::invalid_argument("reference target preservation");
    }else{
        surface.color={w,h,std::vector<uint32_t>(size_t(w)*h,0xff000000)};
        depth.assign(pixels.size(),1.f);
        stencil.assign(pixels.size(),0);
    }
    auto& writes=surface.writes;
    if(track_writes){
        if(!preserve)writes.assign(pixels.size(),0xff1fu); // explicit reset of all planes
        else if(writes.size()!=pixels.size())writes.assign(pixels.size(),0);
    }else writes.clear();
    struct P {float x,y,z,iw,u,v;Pixel c;ShaderVaryings varying;};
    auto convert=[&](const Clip& v,const std::optional<Viewport>& vp){float iw=1/v.w;
        if(!vp)return P{(v.x*iw+1)*.5f*w,(1-v.y*iw)*.5f*h,v.z*iw,iw,v.u,v.v,v.c,v.varying};
        return P{v.x*iw*vp->xs+vp->xo,v.y*iw*vp->ys+vp->yo,v.z*iw*vp->zs+vp->zo,iw,v.u,v.v,v.c,v.varying};};
    auto edge=[](const P& a,const P& b,float x,float y){return (x-a.x)*(b.y-a.y)-(y-a.y)*(b.x-a.x);};
    // Constant fragment output depends only on immutable per-draw bindings,
    // not screen position. It can be evaluated once, including discard.
    struct ConstantFragment {bool eligible=false,ready=false,discarded=false;Pixel color{};ShaderVaryings input{};std::shared_ptr<const FragmentPlan> plan;std::vector<float> scratch;};
    auto triangle=[&](P a,P b,P c,const Draw& d,const Texture* tex,ConstantFragment& constant,int top,int bottom){
        float area=edge(a,b,c.x,c.y);if(std::abs(area)<1e-6f)return;
        // Screen-space clockwise gives a negative edge area (Y down).
        if((d.cull==Cull::clockwise&&area<0)||(d.cull==Cull::counterclockwise&&area>0))return;
        const auto& st=area<0?d.stencil_back:d.stencil_front;
        const auto word=effective_blend_word(d);
        uint32_t mask=0;for(unsigned k=0;k<4;++k)if(d.color_mask&(1u<<k))mask|=255u<<(8*k);
        const bool stencil_keep=st.fail==StencilOp::keep&&st.depth_fail==StencilOp::keep&&st.pass==StencilOp::keep;
        if(area<0){std::swap(b,c);area=-area;}
        auto top_left=[](const P& p,const P& q){return p.y<q.y||(p.y==q.y&&p.x>q.x);};
        auto inside=[&](float e,const P& p,const P& q){return e>0||(e==0&&top_left(p,q));};
        auto sc=effective_scissor(d,w,h);
        // No shader depth exports are supported. When no instruction can
        // discard and alpha test is off, early tests are equivalent and
        // avoid expensive interpreted shading of occluded fragments.
        const bool early=!d.alpha_test&&(!d.programmable||!d.programmable->pixel||!d.programmable->pixel->may_discard);
        int minx=std::max(int(sc.left),int(std::floor(std::min({a.x,b.x,c.x})))),
            maxx=std::min(int(sc.right)-1,int(std::ceil(std::max({a.x,b.x,c.x}))));
        int miny=std::max(top,int(std::floor(std::min({a.y,b.y,c.y})))),
            maxy=std::min(bottom-1,int(std::ceil(std::max({a.y,b.y,c.y}))));
        for(int y=miny;y<=maxy;++y)for(int x=minx;x<=maxx;++x){
            float aa=edge(b,c,x+.5f,y+.5f),bb=edge(c,a,x+.5f,y+.5f),cc=edge(a,b,x+.5f,y+.5f);
            if(!inside(aa,b,c)||!inside(bb,c,a)||!inside(cc,a,b))continue;
            aa/=area;bb/=area;cc/=area;
            float z=aa*a.z+bb*b.z+cc*c.z;
            if(d.programmable)z=std::clamp(z,0.f,1.f);
            size_t at=size_t(y)*w+x;
            auto update_stencil=[&](StencilOp op){
                if(op==StencilOp::keep)return;
                uint8_t old=stencil[at],next=old;
                switch(op){case StencilOp::keep:break;case StencilOp::zero:next=0;break;
                    case StencilOp::replace:next=st.reference;break;
                    case StencilOp::incr:next=uint8_t(std::min(255,int(old)+1));break;
                    case StencilOp::decr:next=uint8_t(std::max(0,int(old)-1));break;
                    case StencilOp::invert:next=uint8_t(~old);break;
                    case StencilOp::incr_wrap:next=uint8_t(old+1);break;
                    case StencilOp::decr_wrap:next=uint8_t(old-1);break;
                }
                stencil[at]=uint8_t((old&~st.write_mask)|(next&st.write_mask));
                if(track_writes&&op!=StencilOp::keep)writes[at]|=uint16_t(st.write_mask)<<8;
            };
            auto tests=[&](){
                if(st.test!=Depth::always&&!passes(st.test,float(st.reference&st.compare_mask),float(stencil[at]&st.compare_mask))){if(!stencil_keep)update_stencil(st.fail);return false;}
                if(d.depth!=Depth::always&&!passes(d.depth,z,depth[at])){if(!stencil_keep)update_stencil(st.depth_fail);return false;}
                if(!stencil_keep)update_stencil(st.pass);
                return true;
            };
            if(early&&!tests())continue;
            if(metadata_only&&early){
                if(d.depth_write)depth[at]=z;
                if(track_writes)writes[at]|=(d.depth_write?16u:0u)|(track_color?d.color_mask:0u);
                continue;
            }
            // Attributes are perspective-correct; depth is post-divide linear.
            float wa=0,wb=0,wc=0;
            if(!constant.eligible){
                wa=aa*a.iw;wb=bb*b.iw;wc=cc*c.iw;
                const float sum=wa+wb+wc;wa/=sum;wb/=sum;wc/=sum;
            }
            Pixel src;
            if(d.programmable){
                const auto& p=*d.programmable;
                src={255,255,255,255};
                if(p.pixel){
                    if(constant.eligible&&constant.ready){
                        if(constant.discarded)continue;
                        src=constant.color;
                    }else{
                        ShaderVaryings varying;
                        const auto reads=constant.plan?constant.plan->inputs:p.pixel->input_read_mask;
                        if(!constant.eligible)for(unsigned j=0;j<16;++j)if(reads&(1u<<j)){
                            if(p.varying_mask&(1u<<j))for(unsigned k=0;k<4;++k)
                                varying[j][k]=wa*a.varying[j][k]+wb*b.varying[j][k]+wc*c.varying[j][k];
                            else varying[j]={};
                        }
                        ShaderBindings bindings{&p.uniforms,&p,nullptr,program_sample};
                        const auto& input=constant.eligible?constant.input:varying;
                        ShaderVec color;uint8_t color_mask;
                        if(constant.plan){
                            color=constant.plan->evaluate(bindings,input,constant.scratch);
                            color_mask=constant.plan->color_mask;
                        }else{
                            auto r=execute_program(*p.pixel,bindings,0,&input);
                            if(r.discarded){
                                if(constant.eligible){constant.ready=true;constant.discarded=true;}
                                continue;
                            }
                            color=r.color;color_mask=r.color_mask;
                        }
                        if((color_mask&d.color_mask)!=d.color_mask)throw std::invalid_argument("fragment color export missing");
                        auto channel=[](float f){return std::isnan(f)?0.f:std::clamp(f,0.f,1.f)*255;};
                        src={channel(color[0]),channel(color[1]),channel(color[2]),channel(color[3])};
                        if(constant.eligible){constant.ready=true;constant.color=src;}
                    }
                }
            }else if(tex)src=sample(*tex,wa*a.u+wb*b.u+wc*c.u,wa*a.v+wb*b.v+wc*c.v,d.filter,d.address_u,d.address_v);
            else src={wa*a.c.r+wb*b.c.r+wc*c.c.r,wa*a.c.g+wb*b.c.g+wc*c.c.g,
                      wa*a.c.b+wb*b.c.b+wc*c.c.b,wa*a.c.a+wb*b.c.a+wc*c.c.a};
            if(d.affine_texture){
                auto apply=[&](float c,unsigned k){return std::clamp(c/255.f*d.tint[k]+d.texture_bias[k],0.f,1.f)*255.f;};
                src={apply(src.r,0),apply(src.g,1),apply(src.b,2),apply(src.a,3)};
            }else if(d.tinted){src.r*=d.tint[0];src.g*=d.tint[1];src.b*=d.tint[2];src.a*=d.tint[3];}
            if(d.alpha_test&&!alpha_passes(*d.alpha_test,src.a/255.f,d.alpha_ref))continue;
            if(!early&&!tests())continue;
            if(metadata_only){
                if(d.depth_write)depth[at]=z;
                if(track_writes)writes[at]|=(d.depth_write?16u:0u)|(track_color?d.color_mask:0u);
                continue;
            }
            uint32_t color=pack(src);
            if(word!=0x00010001){
                auto dst=unpack(pixels[at]);const float sv[]={src.r,src.g,src.b,src.a},dv[]={dst.r,dst.g,dst.b,dst.a};
                float out[4];
                auto factor=[&](uint32_t f,unsigned c){
                    switch(f){case 0:return 0.f;case 1:return 1.f;case 4:return sv[c]/255.f;case 5:return 1-sv[c]/255.f;
                        case 6:return sv[3]/255.f;case 7:return 1-sv[3]/255.f;case 8:return dv[c]/255.f;case 9:return 1-dv[c]/255.f;
                        case 10:return dv[3]/255.f;case 11:return 1-dv[3]/255.f;default:return c==3?1.f:std::min(sv[3],255.f-dv[3])/255.f;}
                };
                for(unsigned c=0;c<4;++c){
                    const uint32_t b=word>>(c==3?16:0),op=(b>>5)&7;
                    const float a=sv[c]*factor(b&31,c),bval=dv[c]*factor((b>>8)&31,c);
                    switch(op){case 0:out[c]=a+bval;break;case 1:out[c]=a-bval;break;case 2:out[c]=std::min(sv[c],dv[c]);break;
                        case 3:out[c]=std::max(sv[c],dv[c]);break;default:out[c]=bval-a;break;}
                }
                color=pack({out[0],out[1],out[2],out[3]});
            }
            pixels[at]=(pixels[at]&~mask)|(color&mask);if(d.depth_write)depth[at]=z;
            if(track_writes)writes[at]|=d.color_mask|(d.depth_write?16u:0u);
        }
    };
    for(const auto& d:f.draws){
        if(metadata_only){
            const auto writes_stencil=[](const StencilFace& s){return s.write_mask&&
                (s.fail!=StencilOp::keep||s.pass!=StencilOp::keep||s.depth_fail!=StencilOp::keep);};
            if(!d.depth_write&&!writes_stencil(d.stencil_front)&&!writes_stencil(d.stencil_back)&&!(track_color&&d.color_mask))continue;
            if(d.programmable)throw std::invalid_argument("unlowered metadata draw");
            // Common full-plane clear/restore: no per-fragment coverage loop.
            if(full_quad(f,d)){
                auto first=transform(f.vertices[f.indices[d.first]],d.transform);
                float z=first.z/first.w;bool uniform=true;
                for(unsigned j=1;j<6;++j){
                    auto next=transform(f.vertices[f.indices[d.first+j]],d.transform);uniform&=next.z/next.w==z;
                }
                const auto& front=d.stencil_front;const auto& back=d.stencil_back;
                bool no_stencil=!writes_stencil(front)&&!writes_stencil(back);
                bool uniform_stencil=front==back&&(front.pass==StencilOp::zero||front.pass==StencilOp::replace);
                if((!d.depth_write||uniform)&&(no_stencil||uniform_stencil)){
                    if(d.depth_write)std::fill(depth.begin(),depth.end(),z);
                    uint16_t dirty=(d.depth_write?16u:0u)|(track_color?d.color_mask:0u);
                    if(!no_stencil){
                        auto value=front.pass==StencilOp::zero?uint8_t(0):front.reference;
                        if(front.write_mask==255)std::fill(stencil.begin(),stencil.end(),value);
                        else for(auto& old:stencil)old=uint8_t((old&~front.write_mask)|(value&front.write_mask));
                        dirty|=uint16_t(front.write_mask)<<8;
                    }
                    if(track_writes&&dirty)for(auto& mask:writes)mask|=dirty;
                    continue;
                }
            }
        }
        // Full-screen solid color fills are common in D3D clears and
        // resolve resets. Preserve depth/stencil and partial write masks.
        if(!metadata_only&&d.material==Material::color&&!d.float_color&&!d.tinted&&!d.depth_write&&d.color_mask==15&&
           d.stencil_front.pass==StencilOp::keep&&d.stencil_back.pass==StencilOp::keep&&
           effective_blend_word(d)==0x00010001&&full_quad(f,d)){
            const uint32_t color=f.vertices[f.indices[d.first]].rgba;
            bool uniform=true;for(unsigned j=1;j<6;++j)uniform&=f.vertices[f.indices[d.first+j]].rgba==color;
            if(uniform){
                std::fill(pixels.begin(),pixels.end(),color);
                if(track_writes)for(auto& dirty:writes)dirty|=15u;
                continue;
            }
        }
        ConstantFragment constant;
        if(d.programmable){
            const auto& p=*d.programmable;
            constant.eligible=true;
            if(compile_fragments&&p.pixel){auto plan=prepare_fragment(*p.pixel,p.uniforms);if(plan)constant.plan=std::make_shared<const FragmentPlan>(std::move(*plan));}
            const auto mask=p.pixel?(p.varying_mask&(constant.plan?constant.plan->inputs:p.pixel->input_read_mask)):0;
            for(unsigned j=0;j<16;++j)if(mask&(1u<<j)){
                constant.input[j]=p.vertices.front().varying[j];
                for(const auto& v:p.vertices)if(v.varying[j]!=constant.input[j]){constant.eligible=false;break;}
            }
        }
        const auto& vp=d.viewport;
        const Texture* tex=d.material==Material::texture?&texture_for(f,d.texture_slot):nullptr;
        auto raster_band=[&](int top,int bottom,ConstantFragment& local){
        for(uint32_t i=d.first;i<d.first+d.count;i+=3){
            std::array<Clip,16> a{},b{};size_t n=3;
            uint16_t mask=d.programmable?d.programmable->varying_mask:0;
            for(unsigned j=0;j<3;++j){
                auto idx=f.indices[i+j];
                if(d.programmable){
                    const auto& v=d.programmable->vertices[idx-d.programmable->first_vertex];
                    a[j]={v.position[0],v.position[1],v.position[2],v.position[3],0,0,{},v.varying};
                }else a[j]=transform(f.vertices[idx],d.transform,d.float_color);
            }
            // Sutherland-Hodgman in clip space, including positive w.
            for(unsigned plane=0;plane<(d.depth_clamp?5u:7u)&&n;++plane){
                size_t out=0;
                for(size_t j=0;j<n;++j){
                    const auto& p=a[j];const auto& q=a[(j+1)%n];
                    float dp=clip_dist(p,plane),dq=clip_dist(q,plane);
                    if(dp>=0)b[out++]=p;
                    if((dp>=0)!=(dq>=0))b[out++]=lerp(p,q,dp/(dp-dq),mask);
                }
                if(out>12)throw std::logic_error("clipping invariant");
                n=out;std::swap(a,b);
            }
            if(n<3)continue;
            auto p=convert(a[0],vp);
            for(size_t j=1;j+1<n;++j)triangle(p,convert(a[j],vp),convert(a[j+1],vp),d,tex,local,top,bottom);
        }
        };
        const auto sc=effective_scissor(d,w,h);
        bool dispatched=false;
        if(raster_workers>=3&&compile_fragments&&!metadata_only&&d.programmable&&d.programmable->pixel&&!constant.eligible){
            // Avoid waking workers for a small sprite in a large viewport.
            // Vertices behind the eye conservatively use the full scissor.
            const auto viewport=vp.value_or(default_viewport(w,h));
            float minx=float(sc.right),miny=float(sc.bottom),maxx=float(sc.left),maxy=float(sc.top);
            for(const auto& v:d.programmable->vertices){
                if(v.position[3]<=1e-5f){minx=float(sc.left);miny=float(sc.top);maxx=float(sc.right);maxy=float(sc.bottom);break;}
                float x=v.position[0]/v.position[3]*viewport.xs+viewport.xo;
                float y=v.position[1]/v.position[3]*viewport.ys+viewport.yo;
                minx=std::min(minx,x);miny=std::min(miny,y);maxx=std::max(maxx,x);maxy=std::max(maxy,y);
            }
            minx=std::clamp(minx,float(sc.left),float(sc.right));maxx=std::clamp(maxx,float(sc.left),float(sc.right));
            miny=std::clamp(miny,float(sc.top),float(sc.bottom));maxy=std::clamp(maxy,float(sc.top),float(sc.bottom));
            if((maxx-minx)*(maxy-miny)>=65536.f&&maxy-miny>=48.f){
                if(auto* pool=raster_pool()){
                    const int split1=int(miny+(maxy-miny)/3),split2=int(miny+(maxy-miny)*2/3);
                    const int rows[]={int(sc.top),split1,split2,int(sc.bottom)};
                    pool->run([&](unsigned band){
                        auto local=constant; // scratch is private, program and resources immutable
                        raster_band(rows[band],rows[band+1],local);
                    });
                    dispatched=true;
                }
            }
        }
        if(!dispatched)raster_band(int(sc.top),int(sc.bottom),constant);
    }
}
Frame clip_scissors(const Frame& frame,uint32_t w,uint32_t h){
    validate(frame);
    Frame out;out.vertices=frame.vertices;out.texture=frame.texture;out.textures=frame.textures;
    out.indices.reserve(frame.indices.size());out.draws.reserve(frame.draws.size());
    constexpr uint32_t generated=UINT32_MAX;
    struct Point {Vertex v;Clip transformed;uint32_t index;};
    auto emit=[&](const Point& p)->uint16_t{
        if(p.index!=generated)return uint16_t(p.index);
        if(out.vertices.size()>=max_vertices)throw std::runtime_error("scissor vertex budget");
        auto i=uint16_t(out.vertices.size());out.vertices.push_back(p.v);return i;
    };
    for(auto d:frame.draws){
        if(d.programmable)throw std::invalid_argument("native clipper cannot lower programmable draw");
        auto sc=effective_scissor(d,w,h);
        if(sc.left==sc.right||sc.top==sc.bottom)continue;
        uint32_t original=d.first,end=original+d.count;
        d.first=out.indices.size();d.scissor.reset();
        if(sc.left==0&&sc.top==0&&sc.right==w&&sc.bottom==h){
            if(out.indices.size()+d.count>max_indices)throw std::runtime_error("scissor index budget");
            out.indices.insert(out.indices.end(),frame.indices.begin()+original,frame.indices.begin()+end);
        }else{
            auto vp=d.viewport.value_or(default_viewport(w,h));
            auto distance=[&](const Clip& c,unsigned plane)->double{
                double x=double(c.x)*vp.xs+double(c.w)*vp.xo,y=double(c.y)*vp.ys+double(c.w)*vp.yo;
                switch(plane){case 0:return x-double(sc.left)*c.w;case 1:return double(sc.right)*c.w-x;
                case 2:return y-double(sc.top)*c.w;default:return double(sc.bottom)*c.w-y;}
            };
            auto intersect=[&](const Point& a,const Point& b,double da,double db){
                double t=std::clamp(da/(da-db),0.,1.);
                if(t==0)return a;
                if(t==1)return b;
                auto f=[&](float x,float y){return float(double(x)+(double(y)-x)*t);};
                auto v=lerp(a.transformed,b.transformed,float(t));
                Vertex p={f(a.v.x,b.v.x),f(a.v.y,b.v.y),f(a.v.z,b.v.z),pack(v.c),f(a.v.u,b.v.u),f(a.v.v,b.v.v),f(a.v.w,b.v.w)};
                if(d.float_color)for(unsigned k=0;k<4;++k)p.float_rgba[k]=f(a.v.float_rgba[k],b.v.float_rgba[k]);
                // Keep intermediate color in floating point across successive planes.
                return Point{p,v,generated};
            };
            for(uint32_t i=original;i<end;i+=3){
                std::array<Point,12> a{},b{};size_t n=3;
                for(unsigned j=0;j<3;++j){auto index=frame.indices[i+j];auto v=frame.vertices[index];a[j]={v,transform(v,d.transform,d.float_color),index};}
                for(unsigned plane=0;plane<4&&n;++plane){
                    size_t count=0;
                    for(size_t j=0;j<n;++j){
                        auto& p=a[j];auto& q=a[(j+1)%n];double dp=distance(p.transformed,plane),dq=distance(q.transformed,plane);
                        if(dp>=0)b[count++]=p;
                        if((dp>=0)!=(dq>=0))b[count++]=intersect(p,q,dp,dq);
                    }
                    n=count;std::swap(a,b);
                }
                if(n<3)continue;
                if(out.indices.size()+3*(n-2)>max_indices)throw std::runtime_error("scissor index budget");
                uint16_t indices[12];for(size_t j=0;j<n;++j)indices[j]=emit(a[j]);
                for(size_t j=1;j+1<n;++j)out.indices.insert(out.indices.end(),{indices[0],indices[j],indices[j+1]});
            }
        }
        d.count=out.indices.size()-d.first;
        if(d.count)out.draws.push_back(d);
    }
    if(!out.draws.empty())validate(out);
    return out;
}
std::vector<uint32_t> reference_draw(const Frame& f,uint32_t w,uint32_t h){
    ReferenceSurface surface;
    reference_submit(f,surface,w,h,false);
    return std::move(surface.color.rgba);
}
}
