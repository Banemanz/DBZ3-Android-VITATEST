#include "vita_recomp/render_core.hpp"
#include "vita_recomp/native_graph.hpp"
#include "vita_recomp/compact_color_read.hpp"
#include "vita_recomp/native_lower.hpp"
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
#include <cstring>
#include <atomic>
#ifdef __vita__
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/sysmem.h>
#endif

namespace vita_recomp::render {
namespace {
constexpr size_t render_pool_alignment=4096,render_pool_min=64*1024,render_pool_max=32*1024*1024;
struct BulkRenderPool {
    struct Span {size_t offset,size;};
    std::mutex mutex;
    // No allocator recursion; <=512 simultaneous >=64 KiB allocations.
    std::array<Span,1024> free{};
    size_t count=0,capacity=0,used=0,peak=0,allocations=0,fallback=0;
    uint8_t* base=nullptr;
    bool attempted=false;
    void init() noexcept{
        if(attempted)return;
        attempted=true;
#ifdef __vita__
        SceKernelFreeMemorySizeInfo info{};info.size=sizeof(info);
        if(sceKernelGetFreeMemorySize(&info)<0)return;
        // Dedicated graphics RAM, not guest USER backing. Preserve at
        // least 24 MiB for render targets, mapped driver buffers and display.
        for(size_t request=render_pool_max;request>=8*1024*1024;request-=8*1024*1024){
            if(info.size_cdram<0||size_t(info.size_cdram)<request+24*1024*1024)continue;
            auto uid=sceKernelAllocMemBlock("VitaRecompRenderPool",SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,request,nullptr);
            if(uid<0)continue;
            void* address=nullptr;
            if(sceKernelGetMemBlockBase(uid,&address)<0){sceKernelFreeMemBlock(uid);continue;}
            // Process-lifetime storage: vectors may survive a GXM context.
            base=static_cast<uint8_t*>(address);capacity=request;break;
        }
#else
        alignas(render_pool_alignment) static uint8_t host_memory[render_pool_max];
        base=host_memory;capacity=sizeof(host_memory);
#endif
        if(base){free[0]={0,capacity};count=1;}
    }
    bool contains(const void* ptr,size_t bytes) const noexcept{
        const auto p=reinterpret_cast<uintptr_t>(ptr),b=reinterpret_cast<uintptr_t>(base);
        return base&&p>=b&&p-b<capacity&&bytes<=capacity-(p-b);
    }
    static size_t rounded(size_t bytes) noexcept{return (bytes+render_pool_alignment-1)&~(render_pool_alignment-1);}
    void* alloc(size_t bytes) noexcept{
        init();
        if(bytes<=capacity){
            const auto n=rounded(bytes);
            for(size_t i=0;i<count;++i)if(free[i].size>=n){
                auto offset=free[i].offset;free[i].offset+=n;free[i].size-=n;
                if(!free[i].size){std::move(free.begin()+i+1,free.begin()+count,free.begin()+i);--count;}
                used+=n;peak=std::max(used,peak);++allocations;return base+offset;
            }
        }
        ++fallback;return nullptr;
    }
    void release(void* ptr,size_t bytes) noexcept{
        const size_t offset=static_cast<uint8_t*>(ptr)-base,n=rounded(bytes);
        size_t i=0;while(i<count&&free[i].offset<offset)++i;
        const bool left=i&&free[i-1].offset+free[i-1].size==offset;
        const bool right=i<count&&offset+n==free[i].offset;
        if(left&&right){
            free[i-1].size+=n+free[i].size;
            std::move(free.begin()+i+1,free.begin()+count,free.begin()+i);--count;
        }else if(left)free[i-1].size+=n;
        else if(right){free[i].offset=offset;free[i].size+=n;}
        else{
            // Metadata bound follows from minimum allocation size.
            if(count==free.size())std::terminate();
            std::move_backward(free.begin()+i,free.begin()+count,free.begin()+count+1);
            free[i]={offset,n};++count;
        }
        used-=n;
    }
};
BulkRenderPool& bulk_pool(){static BulkRenderPool pool;return pool;}
}
void* render_storage_alloc(size_t bytes){
    if(bytes>=render_pool_min&&bytes<=render_pool_max){
        auto& p=bulk_pool();std::lock_guard lock(p.mutex);
        if(auto* ptr=p.alloc(bytes))return ptr;
    }
    return ::operator new(bytes);
}
void render_storage_free(void* ptr,size_t bytes) noexcept{
    if(bytes>=render_pool_min&&bytes<=render_pool_max){
        auto& p=bulk_pool();std::lock_guard lock(p.mutex);
        if(p.contains(ptr,bytes)){p.release(ptr,bytes);return;}
    }
    ::operator delete(ptr);
}
RenderStorageStats render_storage_stats() noexcept{
    auto& p=bulk_pool();std::lock_guard lock(p.mutex);
    size_t largest=0;for(size_t i=0;i<p.count;++i)largest=std::max(largest,p.free[i].size);
    return {p.capacity,p.used,p.peak,largest,p.allocations,p.fallback};
}
bool render_storage_range(const void* ptr,size_t bytes,void*& base,size_t& capacity) noexcept{
    auto& p=bulk_pool();std::lock_guard lock(p.mutex);
    if(!p.contains(ptr,bytes)||!bytes)return false;
    base=p.base;capacity=p.capacity;return true;
}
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
    std::fenv_t environment_{};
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
            std::fenv_t previous{};
            std::fegetenv(&previous);
            try{std::fesetenv(&environment_);job_(band);}catch(...){error=std::current_exception();}
            std::fesetenv(&previous);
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
        {std::lock_guard<std::mutex> lock(mutex_);job_=job;error_=nullptr;std::fegetenv(&environment_);pending_=2;++generation_;}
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
void native_parallel_ranges_indexed(size_t count,size_t minimum,const std::function<void(unsigned,size_t,size_t)>& job){
    if(!count)return;
    if(count>=minimum&&count>=3)if(auto* pool=raster_pool()){
        pool->run([&](unsigned lane){
            const auto q=count/3,r=count%3;
            const auto first=q*lane+std::min<size_t>(lane,r);
            const auto last=first+q+(lane<r);
            job(lane,first,last);
        });
        return;
    }
    job(0,0,count);
}
void native_parallel_ranges(size_t count,size_t minimum,const std::function<void(size_t,size_t)>& job){
    native_parallel_ranges_indexed(count,minimum,[&](unsigned,size_t first,size_t last){job(first,last);});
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
std::optional<NativeDepthSeed> make_native_depth_seed(const ReferenceSurface& s,uint32_t w,uint32_t h,size_t limit){
    if(!bounded_surface(w,h)||s.depth.size()!=size_t(w)*h||s.stencil.size()!=s.depth.size()||
       limit>max_vertices/4||limit>max_indices/6)return {};
    // Choose the most frequent sampled pair as the clear value; this is
    // only a compression heuristic, never a correctness assumption.
    using Pair=std::pair<float,uint8_t>;
    auto at=[&](size_t i){return Pair{s.depth[i],s.stencil[i]};};
    std::array<Pair,64> sample{};
    for(unsigned i=0;i<sample.size();++i)
        sample[i]=at((size_t(i)*s.depth.size())/sample.size());
    Pair background=sample.front();unsigned best=0;
    for(const auto& v:sample){unsigned n=unsigned(std::count(sample.begin(),sample.end(),v));if(n>best){background=v;best=n;}}
    if(!std::isfinite(background.first)||background.first<0||background.first>1)return {};
    struct Rect {uint32_t x0,x1,y0,y1;Pair value;};
    std::vector<Rect> rects;std::vector<size_t> last,row;
    rects.reserve(std::min<size_t>(limit,256));
    for(uint32_t y=0;y<h;++y){
        row.clear();size_t prior=0;
        for(uint32_t x=0;x<w;){
            auto v=at(size_t(y)*w+x);
            if(!std::isfinite(v.first)||v.first<0||v.first>1)return {};
            uint32_t end=x+1;while(end<w&&at(size_t(y)*w+end)==v)++end;
            if(v!=background){
                while(prior<last.size()&&rects[last[prior]].x0<x)++prior;
                if(prior<last.size()&&rects[last[prior]].x0==x&&rects[last[prior]].x1==end&&rects[last[prior]].value==v){
                    rects[last[prior]].y1=y+1;row.push_back(last[prior++]);
                }else{
                    if(rects.size()>=limit)return {};
                    row.push_back(rects.size());rects.push_back({x,end,y,y+1,v});
                }
            }
            x=end;
        }
        last.swap(row);
    }
    NativeDepthSeed seed{background,{}};auto& f=seed.geometry;
    std::stable_sort(rects.begin(),rects.end(),[](const auto& a,const auto& b){return a.value.second<b.value.second;});
    for(const auto& r:rects){
        if(f.draws.empty()||f.draws.back().stencil_front.reference!=r.value.second){
            Draw d{uint32_t(f.indices.size()),0,Material::color,Blend::opaque,true};
            d.color_mask=0;d.depth=Depth::always;
            d.stencil_front.reference=r.value.second;d.stencil_front.write_mask=255;
            d.stencil_front.pass=StencilOp::replace;d.stencil_back=d.stencil_front;
            f.draws.push_back(d);
        }
        const auto v=uint16_t(f.vertices.size());
        auto px=[&](uint32_t x){return 2.f*float(x)/float(w)-1.f;};
        auto py=[&](uint32_t y){return 1.f-2.f*float(y)/float(h);};
        const auto z=r.value.first;
        f.vertices.insert(f.vertices.end(),{{px(r.x0),py(r.y0),z,0xffffffff,0,0},
            {px(r.x1),py(r.y0),z,0xffffffff,0,0},{px(r.x1),py(r.y1),z,0xffffffff,0,0},
            {px(r.x0),py(r.y1),z,0xffffffff,0,0}});
        for(unsigned i:{0,1,2,0,2,3})f.indices.push_back(uint16_t(v+i));
        f.draws.back().count+=6;
    }
    return seed;
}
bool prepend_native_depth_seed(Frame& f,const NativeDepthSeed& seed){
    const auto& g=seed.geometry;
    if(g.vertices.size()>max_vertices-f.vertices.size()||g.indices.size()>max_indices-f.indices.size()||
       g.draws.size()>max_draws-f.draws.size())return false;
    const auto base=f.vertices.size(),first=f.indices.size();
    f.vertices.insert(f.vertices.end(),g.vertices.begin(),g.vertices.end());
    for(auto i:g.indices)f.indices.push_back(uint16_t(base+i));
    auto draws=g.draws;
    for(auto& d:draws)d.first+=uint32_t(first);
    f.draws.insert(f.draws.begin(),draws.begin(),draws.end());
    return true;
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
void scanout_point(const Texture& t,uint32_t* dst,uint32_t w,uint32_t h,uint32_t pitch){
    if(t.depth24||uint64_t(t.width)*t.height!=t.pixel_count())throw std::invalid_argument("invalid scanout image");
    scanout_point_words(t.pixels().data(),t.width,t.height,t.width,dst,w,h,pitch);
}
namespace {
template<unsigned Swizzle>
void scanout_impl(const uint32_t* source,uint32_t sw,uint32_t sh,uint32_t stride,
                  uint32_t* dst,uint32_t w,uint32_t h,uint32_t pitch,uint16_t dynamic_swizzle){
    if(!source||!dst||!bounded_surface(sw,sh)||!bounded_surface(w,h)||stride<sw||pitch<w)
        throw std::invalid_argument("invalid scanout extent");
    std::array<uint32_t,max_surface_dimension> columns{};
    if(w!=sw)for(uint32_t x=0;x<w;++x)columns[x]=uint32_t((uint64_t(2*x+1)*sw)/(2*w));
    auto convert=[dynamic_swizzle](uint32_t v){
        if constexpr(Swizzle==0x688)return v;
        else if constexpr(Swizzle==0x60a)return (v&0xff00ff00u)|((v&0xffu)<<16)|((v>>16)&0xffu);
        else if constexpr(Swizzle==0xa88)return v|0xff000000u;
        else if constexpr(Swizzle==0xa0a)return 0xff000000u|(v&0xff00u)|((v&0xffu)<<16)|((v>>16)&0xffu);
        else return swizzle_rgba8(v,dynamic_swizzle);
    };
    auto band=[&](size_t first,size_t last){
    uint32_t prev=UINT32_MAX;
    for(uint32_t y=uint32_t(first);y<last;++y){
        auto row=uint32_t((uint64_t(2*y+1)*sh)/(2*h));
        auto* out=dst+size_t(y)*pitch;
        const auto* src=source+size_t(row)*stride;
        if(row==prev)std::copy_n(out-pitch,w,out);
        else if(w==sw){
            if constexpr(Swizzle==0x688)std::copy_n(src,w,out);
            else for(uint32_t x=0;x<w;++x)out[x]=convert(src[x]);
        }else for(uint32_t x=0;x<w;++x)out[x]=convert(src[columns[x]]);
        prev=row;
    }
    };
    // Small or same-width copies are cheaper on the calling core. The
    // two other user cores participate on full-size resampling only.
    if(uint64_t(w)*h>=256*1024&&(w!=sw||Swizzle!=0x688))
        native_parallel_ranges(h,96,band);
    else band(0,h);
}
}
void scanout_point_words(const uint32_t* source,uint32_t sw,uint32_t sh,uint32_t stride,
                         uint32_t* dst,uint32_t w,uint32_t h,uint32_t pitch){
    scanout_impl<0x688>(source,sw,sh,stride,dst,w,h,pitch,0x688);
}
void scanout_point_swizzled(const uint32_t* source,uint32_t sw,uint32_t sh,uint32_t stride,
                            uint32_t* dst,uint32_t w,uint32_t h,uint32_t pitch,uint16_t swizzle){
    for(unsigned c=0;c<4;++c)if(((swizzle>>(3*c))&7)>5)throw std::invalid_argument("invalid scanout swizzle");
    switch(swizzle){
        case 0x688:scanout_impl<0x688>(source,sw,sh,stride,dst,w,h,pitch,swizzle);break;
        case 0x60a:scanout_impl<0x60a>(source,sw,sh,stride,dst,w,h,pitch,swizzle);break;
        case 0xa88:scanout_impl<0xa88>(source,sw,sh,stride,dst,w,h,pitch,swizzle);break;
        case 0xa0a:scanout_impl<0xa0a>(source,sw,sh,stride,dst,w,h,pitch,swizzle);break;
        default:scanout_impl<0xffff>(source,sw,sh,stride,dst,w,h,pitch,swizzle);break;
    }
}
std::shared_ptr<const Texture> point_scaled_texture(std::shared_ptr<const Texture> source,uint32_t w,uint32_t h){
    if(!source||source->depth24||!bounded_surface(w,h)||
       !bounded_surface(source->width,source->height)||source->pixel_count()!=size_t(source->width)*source->height)
        throw std::invalid_argument("invalid scaled preview extent");
    if(source->width==w&&source->height==h)return source;
    // Exact composition of integer nearest-neighbor expansions. Avoid
    // retaining an unbounded chain of generations across ping-pong targets.
    while(source->deferred&&source->deferred->point_scale()&&!source->cpu_resident()&&
          w>=source->width&&h>=source->height&&w%source->width==0&&h%source->height==0){
        auto root=source->deferred->view_source();
        if(!root||!integer_point_scale(*source,*root))break;
        source=std::move(root);
    }
    auto image=std::make_shared<Texture>();image->width=w;image->height=h;
    image->deferred=std::make_shared<DeferredTexturePixels>(size_t(w)*h,[source,w,h]{
        RenderPixels out(size_t(w)*h);
        scanout_point_words(source->pixels().data(),source->width,source->height,source->width,out.data(),w,h,w);
        return out;
    },source,0x688,std::nullopt,true);
    return image;
}
uint32_t texture_pitch(uint32_t w){
    if(!w||w>max_surface_dimension)throw std::invalid_argument("invalid texture width");
    return (w+7u)&~7u;
}
size_t texture_storage(const Texture& t){
    if(!bounded_surface(t.width,t.height)||uint64_t(t.width)*t.height!=t.pixel_count())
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
    if(d.texture_combine>TextureCombine::triple_poly||
       (d.texture_combine!=TextureCombine::none&&
        (d.programmable||d.material!=Material::texture||!d.clip_position||d.tinted||
         d.affine_texture||d.alpha_test||!d.second_texture_slot||
         d.second_filter>Filter::linear||d.second_u>Address::mirror_once||d.second_v>Address::mirror_once)))
        throw std::invalid_argument("invalid dual-sample draw");
    if(d.texture_combine==TextureCombine::triple_poly){
        if(!d.third_texture_slot||d.third_filter>Filter::linear||d.third_u>Address::mirror_once||d.third_v>Address::mirror_once||
           effective_blend_word(d)!=0x00010001)throw std::invalid_argument("invalid triple-sample state");
        for(unsigned k=0;k<4;++k){
            float magnitude=0;
            for(const auto& v:d.texture_poly){if(!std::isfinite(v[k]))throw std::invalid_argument("nonfinite polynomial");magnitude+=std::abs(v[k]);}
            if(magnitude>16.f)throw std::invalid_argument("polynomial range");
        }
    }else if(d.third_texture_slot)throw std::invalid_argument("unexpected third texture");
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
        const bool wide=d.affine_texture&&effective_blend_word(d)==0x00010001;
        if(d.affine_texture&&(!std::isfinite(b)||(wide?std::abs(b)>8:
             std::min(b,b+s)<0||std::max(b,b+s)>1)))
            throw std::invalid_argument("invalid affine output range");
    }
    const float limit=d.affine_texture&&effective_blend_word(d)==0x00010001?8.f:1.f;
    for(float n:d.tint)if(!std::isfinite(n)||n<(d.affine_texture?-limit:0.f)||n>limit)throw std::invalid_argument("invalid tint");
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
            if(d.texture_combine!=TextureCombine::none){
                if(vertex.u!=vertex.float_rgba[0]||vertex.v!=vertex.float_rgba[1])
                    throw std::invalid_argument("dual texture coordinate mismatch");
                for(float uv:vertex.float_rgba)if(!std::isfinite(uv)||std::abs(uv)>1e6f)throw std::invalid_argument("invalid dual texture coordinate");
                if(d.texture_combine==TextureCombine::triple_poly)
                    for(float uv:vertex.aux_uv)if(!std::isfinite(uv)||std::abs(uv)>1e6f)throw std::invalid_argument("invalid triple texture coordinate");
            }
            float w=vertex.w;
            if(w<=0||(!d.clip_position&&w!=1.f))throw std::invalid_argument("invalid native vertex W");
        }
        if(d.texture_combine!=TextureCombine::none){
            const auto& a=texture_for(f,d.texture_slot);
            const auto& b=texture_for(f,d.second_texture_slot);
            if(a.depth24||b.depth24||
               (d.texture_combine==TextureCombine::triple_poly&&texture_for(f,d.third_texture_slot).depth24))
                throw std::invalid_argument("multi-sample depth texture");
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
            const auto live_textures=p.pixel?active_texture_mask(*p.pixel,p.uniforms):0u;
            if(p.pixel)for(unsigned j=0;j<32;++j)if(live_textures&(1u<<j)){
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
    f.texture={64,64,RenderPixels(64*64)};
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
    f.texture={width,height,RenderPixels(size_t(width)*height)};
    for(uint32_t y=0;y<height;++y)std::copy_n(pixels+size_t(y)*pitch,width,f.texture.rgba.data()+size_t(y)*width);
    return f;
}
namespace {
struct Clip {float x,y,z,w,u,v;Pixel c;ShaderVaryings varying{};float u2=0,v2=0,u3=0,v3=0;};
Clip transform(const Vertex& v,const Matrix& m,bool float_color=false){
    return {v.x*m[0]+v.y*m[4]+v.z*m[8]+v.w*m[12],
            v.x*m[1]+v.y*m[5]+v.z*m[9]+v.w*m[13],
            v.x*m[2]+v.y*m[6]+v.z*m[10]+v.w*m[14],
            v.x*m[3]+v.y*m[7]+v.z*m[11]+v.w*m[15],v.u,v.v,float_color?Pixel{v.float_rgba[0]*255.f,v.float_rgba[1]*255.f,v.float_rgba[2]*255.f,v.float_rgba[3]*255.f}:unpack(v.rgba),{},v.float_rgba[2],v.float_rgba[3],v.aux_uv[0],v.aux_uv[1]};
}
Clip lerp(const Clip& a,const Clip& b,float t,uint16_t mask=0){
    auto f=[&](float x,float y){return x+(y-x)*t;};
    Clip v{f(a.x,b.x),f(a.y,b.y),f(a.z,b.z),f(a.w,b.w),f(a.u,b.u),f(a.v,b.v),
        {f(a.c.r,b.c.r),f(a.c.g,b.c.g),f(a.c.b,b.c.b),f(a.c.a,b.c.a)}};
    for(unsigned j=0;j<16;++j)if(mask&(1u<<j))for(unsigned k=0;k<4;++k)v.varying[j][k]=f(a.varying[j][k],b.varying[j][k]);
    v.u2=f(a.u2,b.u2);v.v2=f(a.v2,b.v2);v.u3=f(a.u3,b.u3);v.v3=f(a.v3,b.v3);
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
Pixel sample(const Texture& t,float u,float v,Filter filter,Address address_u,Address address_v,uint32_t border=0,const CompactReadView* view=nullptr){
    const auto* pixels=view?nullptr:t.pixels().data();
    auto fetch=[&](unsigned x,unsigned y){return view?view->word(x,y):pixels[size_t(y)*t.width+x];};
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
            return unpack(fetch(wrapped(floor_i(x),int(t.width),address_u),wrapped(floor_i(y),int(t.height),address_v)));
        }
        x-=.5f;y-=.5f;const int a=floor_i(x),b=floor_i(y);
        float fx=x-a,fy=y-b;
        const int row0=wrapped(b,int(t.height),address_v),row1=wrapped(b+1,int(t.height),address_v);
        const int col0=wrapped(a,int(t.width),address_u),col1=wrapped(a+1,int(t.width),address_u);
        const uint32_t p0=fetch(col0,row0),q0=fetch(col1,row0),r0=fetch(col0,row1),s0=fetch(col1,row1);
        // A spatially constant footprint is exactly constant, including
        // the endpoints of fixed-point hardware interpolation.
        if(p0==q0&&p0==r0&&p0==s0)return unpack(p0);
        auto p=unpack(p0),q=unpack(q0),r=unpack(r0),s=unpack(s0);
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
        return depth_pixel(fetch(wrapped(a,int(t.width),address_u),wrapped(b,int(t.height),address_v)),false);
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
ShaderVec native_graph_uniform_sample(const ProgrammableDraw& p,const FragmentPlan::Fetch& f,float u,float v){
    return program_sample(&p,f.slot,u,v,f.mag,f.min,f.unnormalized,f.ox,f.oy);
}
std::vector<NativeGraphOracle> native_graph_oracle(const Frame& frame,const Draw& d,uint32_t w,uint32_t h){
    std::vector<NativeGraphOracle> result;
    if(!d.programmable||!d.programmable->pixel||!w||!h||d.count!=6||uint64_t(d.first)+6>frame.indices.size())return result;
    const auto& p=*d.programmable;const auto vp=d.viewport.value_or(default_viewport(w,h));
    struct V {float x,y,w;const ShaderVertex* data;};std::array<V,6> v{};
    for(unsigned i=0;i<6;++i){
        auto ix=frame.indices[d.first+i];if(ix<p.first_vertex||ix-p.first_vertex>=p.vertices.size())return {};
        const auto& a=p.vertices[ix-p.first_vertex];if(a.position[3]<=0)return {};
        v[i]={a.position[0]/a.position[3]*vp.xs+vp.xo,a.position[1]/a.position[3]*vp.ys+vp.yo,a.position[3],&a};
    }
    auto edge=[](const V& a,const V& b,float x,float y){return (b.x-a.x)*(y-a.y)-(b.y-a.y)*(x-a.x);};
    ShaderBindings bindings{&p.uniforms,&p,nullptr,program_sample};
    for(unsigned j=0;j<7;++j)for(unsigned i=0;i<7;++i){
        uint32_t x=std::min(w-1,uint32_t((2*i+1)*uint64_t(w)/14)),y=std::min(h-1,uint32_t((2*j+1)*uint64_t(h)/14));
        for(unsigned t=0;t<6;t+=3){
            const auto& a=v[t];const auto& b=v[t+1];const auto& c=v[t+2];
            float area=edge(a,b,c.x,c.y);if(area==0)continue;
            float wa=edge(b,c,x+.5f,y+.5f)/area,wb=edge(c,a,x+.5f,y+.5f)/area,wc=edge(a,b,x+.5f,y+.5f)/area;
            if(wa<0||wb<0||wc<0)continue;
            wa/=a.w;wb/=b.w;wc/=c.w;float denom=wa+wb+wc;wa/=denom;wb/=denom;wc/=denom;
            ShaderVaryings in{};
            for(unsigned k=0;k<16;++k)if(p.varying_mask&(1u<<k))for(unsigned lane=0;lane<4;++lane){
                float av=a.data->varying[k][lane],bv=b.data->varying[k][lane],cv=c.data->varying[k][lane];
                in[k][lane]=av==bv&&bv==cv?av:av*wa+bv*wb+cv*wc;
            }
            auto r=execute_program(*p.pixel,bindings,0,&in);
            if(r.discarded||r.color_mask!=15)return {};
            auto ch=[](float f){return std::isnan(f)?0.f:std::clamp(f,0.f,1.f)*255;};
            result.push_back({x,y,pack({ch(r.color[0]),ch(r.color[1]),ch(r.color[2]),ch(r.color[3])})});break;
        }
    }
    return result;
}
namespace {
std::atomic<uint32_t> validation_checked{},validation_scalar_rejects{},validation_simd_rejects{};
bool equivalent_fragment(const ShaderVec& a,const ShaderVec& b,uint8_t mask){
    for(unsigned k=0;k<4;++k)if(mask&(1u<<k)){
        if(a[k]==b[k]||(std::isnan(a[k])&&std::isnan(b[k])))continue;
        if(!std::isfinite(a[k])||!std::isfinite(b[k])||
            std::abs(a[k]-b[k])>2e-6f*std::max(1.f,std::max(std::abs(a[k]),std::abs(b[k]))))return false;
    }
    return true;
}
}
FragmentValidationStats fragment_validation_stats() noexcept{
    return {validation_checked.load(std::memory_order_relaxed),validation_scalar_rejects.load(std::memory_order_relaxed),validation_simd_rejects.load(std::memory_order_relaxed)};
}
FragmentValidation validate_draw_fragment(const ProgrammableDraw& p,const FragmentPlan& plan){
    if(!p.pixel||p.vertices.empty())return {};
    ++validation_checked;
    // Test real texture contents and uniforms at vertex, edge and interior
    // locations. The original interpreter receives all live interpolators,
    // not the compiler's liveness-pruned inputs. No guest/GPU mutation.
    std::vector<float> scalar_scratch;std::vector<ShaderVec> vector_scratch;
    ShaderBindings bindings{&p.uniforms,&p,nullptr,program_sample};
    bool scalar=true,simd=!plan.may_discard;
    try{
        for(unsigned batch=0;batch<3;++batch){
            std::array<ShaderVaryings,FragmentPlan::wide_lanes> in{};
            for(unsigned k=0;k<in.size();++k){
                const size_t i=(batch*in.size()+k)%p.vertices.size(),j=(i+1)%p.vertices.size(),l=(i+2)%p.vertices.size();
                for(unsigned r=0;r<16;++r)if(p.varying_mask&(1u<<r))for(unsigned c=0;c<4;++c){
                    const float a=p.vertices[i].varying[r][c],b=p.vertices[j].varying[r][c],d=p.vertices[l].varying[r][c];
                    in[k][r][c]=batch==0?a:a==b&&b==d?a:batch==1?(a+b)*.5f:a*.23f+b*.31f+d*.46f;
                }
            }
            std::array<ShaderVec,FragmentPlan::wide_lanes> vec{};std::array<uint8_t,FragmentPlan::wide_lanes> vec_mask{};
            if(simd)plan.evaluate16(bindings,in,vector_scratch,vec,vec_mask);
            for(unsigned k=0;k<in.size();++k){
                auto want=execute_program(*p.pixel,bindings,0,&in[k]);bool discarded=false;uint8_t mask=0;
                auto got=plan.evaluate(bindings,in[k],scalar_scratch,&discarded,&mask);
                if(discarded!=want.discarded||(!discarded&&(mask!=want.color_mask||!equivalent_fragment(got,want.color,mask))))scalar=false;
                if(simd&&(vec_mask[k]!=mask||!equivalent_fragment(vec[k],got,mask)))simd=false;
            }
        }
    }catch(const std::invalid_argument&){scalar=false;simd=false;}
    if(!scalar)++validation_scalar_rejects;
    if(!simd&&!plan.may_discard)++validation_simd_rejects;
    return {scalar,scalar&&simd};
}
std::optional<FragmentPlan> prepare_draw_fragment(const ProgrammableDraw& p,bool fold_solid_textures){
    if(!p.pixel||p.vertices.empty())return {};
    FragmentSpecialization spec;
    // Stream each vertex's contiguous varying bank once. The previous
    // lane-major pass revisited the entire model vertex array 64 times.
    // Compare float bits (signed zeros remain distinct), retain maxima
    // in original per-lane vertex order, and never inspect absent lanes.
    spec.constant_mask=UINT64_MAX;
    for(unsigned j=0;j<16;++j)if(p.varying_mask&(1u<<j))for(unsigned k=0;k<4;++k){
        const auto a=p.vertices.front().varying[j][k];
        spec.constants[j][k]=a;spec.input_bounds[j][k]=std::abs(a);
    }
    for(const auto& vertex:p.vertices){
        for(unsigned j=0;j<16;++j)if(p.varying_mask&(1u<<j)){
            for(unsigned k=0;k<4;++k){
                const auto b=vertex.varying[j][k],a=spec.constants[j][k];
                if(std::memcmp(&a,&b,sizeof(float))!=0)spec.constant_mask&=~(uint64_t(1)<<(j*4+k));
                spec.input_bounds[j][k]=std::max(spec.input_bounds[j][k],std::abs(b));
            }
        }
    }
    if(fold_solid_textures)for(unsigned j=0;j<32;++j)if(p.pixel->texture_mask&(1u<<j)){
        const auto& s=p.samplers[j];
        if(!s.texture||s.texture->depth24||!s.texture->cpu_resident()||!s.texture->pixel_count()||s.u>Address::mirror_once||s.v>Address::mirror_once)continue;
        const auto word=s.texture->pixels().front();
        if(std::all_of(s.texture->pixels().begin(),s.texture->pixels().end(),[&](uint32_t x){return x==word;})){
            ShaderVec color{};
            for(unsigned k=0;k<4;++k)color[k]=float((word>>(8*k))&255)/255.f;
            spec.solid_samplers[j]=color;
        }
    }
    return prepare_fragment(*p.pixel,p.uniforms,&spec);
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
// Exact rectangle coverage in projected pixel space. Accept the common
// D3D half-pixel viewport and full scissor while preserving top-left
// ownership. Do not infer coverage from an arbitrary bounding box.
static std::optional<Scissor> raster_rectangle(const Frame& f,const Draw& d,uint32_t w,uint32_t h) noexcept{
    if(d.programmable||d.alpha_test||d.count!=6||uint64_t(d.first)+6>f.indices.size()||
       d.cull!=Cull::none||d.depth!=Depth::always||
       d.stencil_front.test!=Depth::always||d.stencil_back.test!=Depth::always)return {};
    const auto vp=d.viewport.value_or(default_viewport(w,h));
    if(vp.xs<=0||vp.ys>=0)return {};
    float x[6],y[6];float l=INFINITY,t=INFINITY,r=-INFINITY,b=-INFINITY;
    for(unsigned j=0;j<6;++j){
        if(f.indices[d.first+j]>=f.vertices.size())return {};
        const auto p=transform(f.vertices[f.indices[d.first+j]],d.transform);
        if(!(p.w>=1e-5f)||p.x<-p.w||p.x>p.w||p.y<-p.w||p.y>p.w||p.z<0||p.z>p.w)return {};
        const float iw=1/p.w;
        x[j]=d.viewport?p.x*iw*vp.xs+vp.xo:(p.x*iw+1)*.5f*w;
        y[j]=d.viewport?p.y*iw*vp.ys+vp.yo:(1-p.y*iw)*.5f*h;
        if(!std::isfinite(x[j])||!std::isfinite(y[j])||std::abs(x[j])>4096.f||std::abs(y[j])>4096.f||
           x[j]*2!=std::trunc(x[j]*2)||y[j]*2!=std::trunc(y[j]*2))return {};
        l=std::min(l,x[j]);r=std::max(r,x[j]);t=std::min(t,y[j]);b=std::max(b,y[j]);
    }
    if(!(l<r&&t<b))return {};
    unsigned masks[2]{};
    for(unsigned j=0;j<6;++j){
        if((x[j]!=l&&x[j]!=r)||(y[j]!=t&&y[j]!=b))return {};
        unsigned bit=1u<<((x[j]==r?1:0)|(y[j]==b?2:0));
        if(masks[j/3]&bit)return {};
        masks[j/3]|=bit;
    }
    auto shared=masks[0]&masks[1];
    if((masks[0]|masks[1])!=15||(shared!=6&&shared!=9))return {};
    const auto sc=d.scissor.value_or(Scissor{0,0,w,h});
    auto bound=[](float v,uint32_t lo,uint32_t hi){
        return uint32_t(std::clamp(std::ceil(v-.5f),float(lo),float(hi)));
    };
    if(sc.left>sc.right||sc.top>sc.bottom||sc.right>w||sc.bottom>h)return {};
    return Scissor{bound(l,sc.left,sc.right),bound(t,sc.top,sc.bottom),
                   bound(r,sc.left,sc.right),bound(b,sc.top,sc.bottom)};
}
bool fully_overwrites_target(const Frame& f) noexcept{
    if(f.draws.empty())return false;
    const auto& d=f.draws.front();
    return d.color_mask==15&&effective_blend_word(d)==0x00010001&&full_quad(f,d);
}
bool fully_overwrites_target(const Frame& f,uint32_t w,uint32_t h) noexcept{
    if(fully_overwrites_target(f))return true;
    if(f.draws.empty())return false;
    const auto& d=f.draws.front();
    if(d.color_mask!=15||effective_blend_word(d)!=0x00010001)return false;
    auto r=raster_rectangle(f,d,w,h);
    return r&&r->left==0&&r->top==0&&r->right==w&&r->bottom==h;
}
bool detach_unconditional_depth(const Frame& f) noexcept{
    return !f.draws.empty()&&std::all_of(f.draws.begin(),f.draws.end(),[](const Draw& d){
        return !d.programmable&&d.depth==Depth::always&&
            d.stencil_front.test==Depth::always&&d.stencil_back.test==Depth::always;
    });
}
bool native_uniform_depth_pass(const Frame& f,const Draw& d,float old_z) noexcept{
    if(d.programmable||d.depth_clamp||d.count>12||!d.count||uint64_t(d.first)+d.count>f.indices.size()||
       !std::isfinite(old_z)||d.stencil_front.test!=Depth::always||d.stencil_back.test!=Depth::always)return false;
    if(d.depth==Depth::always)return true;
    float lo=INFINITY,hi=-INFINITY;
    for(unsigned j=0;j<d.count;++j){
        const auto index=f.indices[d.first+j];if(index>=f.vertices.size())return false;
        auto p=transform(f.vertices[index],d.transform);
        if(!std::isfinite(p.w)||p.w<1e-5f||!std::isfinite(p.z)||p.z<0||p.z>p.w)return false;
        float z=p.z/p.w;if(d.viewport)z=z*d.viewport->zs+d.viewport->zo;
        if(!std::isfinite(z)||z<0||z>1)return false;
        lo=std::min(lo,z);hi=std::max(hi,z);
    }
    // Strict separated bounds avoid barycentric rounding on an equal
    // depth boundary; equality/not-equal are intentionally not inferred.
    constexpr float guard=1e-4f;
    switch(d.depth){
        case Depth::less:case Depth::less_equal:return hi+guard<old_z;
        case Depth::greater:case Depth::greater_equal:return lo-guard>old_z;
        default:return false;
    }
}
bool native_color_independent(const Frame& f,uint32_t w,uint32_t h) noexcept{
    if(fully_overwrites_target(f,w,h))return true;
    // Colorless prefixes do not inspect or change destination color.
    // Require the first color writer to be a certified complete overwrite.
    for(const auto& d:f.draws){
        if(!d.color_mask){if(d.programmable)return false;continue;}
        if(d.color_mask!=15||effective_blend_word(d)!=0x00010001)return false;
        if(full_quad(f,d))return true;
        auto r=raster_rectangle(f,d,w,h);
        return r&&r->left==0&&r->top==0&&r->right==w&&r->bottom==h;
    }
    return false;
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
std::optional<UniformDepthWrite> uniform_metadata_depth(const Frame& f,uint32_t w,uint32_t h,
    std::optional<std::pair<float,uint8_t>> prior) noexcept{
    auto value=prior.value_or(std::pair<float,uint8_t>{});
    bool have_z=bool(prior),have_stencil=bool(prior);
    uint16_t mask=0;
    auto writes=[](const StencilFace& st){return st.write_mask&&
        (st.fail!=StencilOp::keep||st.pass!=StencilOp::keep||st.depth_fail!=StencilOp::keep);};
    for(const auto& d:f.draws){
        const bool stencil=writes(d.stencil_front)||writes(d.stencil_back);
        if(!d.depth_write&&!stencil)continue;
        auto rect=raster_rectangle(f,d,w,h);
        if(!rect||rect->left||rect->top||rect->right!=w||rect->bottom!=h)return {};
        if(d.depth_write){
            const auto p=transform(f.vertices[f.indices[d.first]],d.transform);
            float z=p.z/p.w;
            for(unsigned j=1;j<6;++j){const auto q=transform(f.vertices[f.indices[d.first+j]],d.transform);
                if(q.z/q.w!=z)return {};}
            if(d.viewport)z=z*d.viewport->zs+d.viewport->zo;
            if(!std::isfinite(z))return {};
            value.first=z;have_z=true;mask|=16;
        }
        if(stencil){
            const auto& front=d.stencil_front;const auto& back=d.stencil_back;
            if(front!=back||(front.pass!=StencilOp::zero&&front.pass!=StencilOp::replace))return {};
            if(!have_stencil&&front.write_mask!=255)return {};
            const auto replacement=front.pass==StencilOp::zero?uint8_t(0):front.reference;
            value.second=uint8_t((value.second&~front.write_mask)|(replacement&front.write_mask));
            have_stencil=true;mask|=uint16_t(front.write_mask)<<8;
        }
    }
    if(!mask||!have_z||!have_stencil)return {};
    return UniformDepthWrite{value,mask};
}
static void reference_submit_impl(const Frame& f,ReferenceSurface& surface,uint32_t w,uint32_t h,bool preserve,bool track_writes,bool metadata_only,bool track_color,bool compile_fragments,unsigned raster_workers,const CompactReads* compact){
    if(!compact)validate(f);
    if(!bounded_surface(w,h))throw std::invalid_argument("invalid reference target");
    // Materialize only CPU-consumed immutable resources on the owning
    // render thread before launching raster workers. A depth-only
    // metadata pass without alpha never consumes texture pixels.
    if(!compact)for(const auto& d:f.draws){
        if(metadata_only&&!d.alpha_test)continue;
        if(d.programmable&&d.programmable->pixel){
            const auto& p=*d.programmable;
            for(unsigned j=0;j<32;++j)if((p.pixel->texture_mask&(1u<<j))&&p.samplers[j].texture)
                (void)p.samplers[j].texture->pixels();
        }else if(d.material==Material::texture){
            (void)texture_for(f,d.texture_slot).pixels();
            if(d.texture_combine!=TextureCombine::none)(void)texture_for(f,d.second_texture_slot).pixels();
            if(d.texture_combine==TextureCombine::triple_poly)(void)texture_for(f,d.third_texture_slot).pixels();
        }
    }
    auto& pixels=surface.color.rgba;auto& depth=surface.depth;auto& stencil=surface.stencil;
    if(preserve){
        if(surface.color.width!=w||surface.color.height!=h||pixels.size()!=size_t(w)*h||depth.size()!=pixels.size()||stencil.size()!=pixels.size())
            throw std::invalid_argument("reference target preservation");
    }else{
        surface.color={w,h,RenderPixels(size_t(w)*h,0xff000000)};
        depth.assign(pixels.size(),1.f);
        stencil.assign(pixels.size(),0);
    }
    auto& writes=surface.writes;
    if(track_writes){
        if(!preserve)writes.assign(pixels.size(),0xff1fu); // explicit reset of all planes
        else if(writes.size()!=pixels.size())writes.assign(pixels.size(),0);
    }else writes.clear();
    struct P {float x,y,z,iw,u,v;Pixel c;ShaderVaryings varying{};float u2,v2,u3,v3;};
    auto convert=[&](const Clip& v,const std::optional<Viewport>& vp){float iw=1/v.w;
        if(!vp)return P{(v.x*iw+1)*.5f*w,(1-v.y*iw)*.5f*h,v.z*iw,iw,v.u,v.v,v.c,v.varying,v.u2,v.v2,v.u3,v.v3};
        return P{v.x*iw*vp->xs+vp->xo,v.y*iw*vp->ys+vp->yo,v.z*iw*vp->zs+vp->zo,iw,v.u,v.v,v.c,v.varying,v.u2,v.v2,v.u3,v.v3};};
    auto edge=[](const P& a,const P& b,float x,float y){return (x-a.x)*(b.y-a.y)-(y-a.y)*(b.x-a.x);};
    // Constant fragment output depends only on immutable per-draw bindings,
    // not screen position. It can be evaluated once, including discard.
    struct ConstantFragment {bool eligible=false,ready=false,discarded=false,simd=false;Pixel color{};ShaderVaryings input{};std::shared_ptr<const FragmentPlan> plan;std::vector<float> scratch;std::vector<ShaderVec> batch_scratch;};
    auto triangle=[&](P a,P b,P c,const Draw& d,const Texture* tex,const Texture* tex2,const Texture* tex3,ConstantFragment& constant,int top,int bottom){
        const auto* view1=compact?compact->find(tex):nullptr;
        const auto* view2=compact?compact->find(tex2):nullptr;
        const auto* view3=compact?compact->find(tex3):nullptr;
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
        uint64_t constant_lanes=0;
        if(d.programmable&&!constant.eligible){
            const auto reads=constant.plan?constant.plan->input_lanes:UINT64_MAX;
            for(unsigned j=0;j<16;++j)if(d.programmable->varying_mask&(1u<<j))
                for(unsigned k=0;k<4;++k)if(reads&(uint64_t(1)<<(4*j+k))){
                    const float x=a.varying[j][k],y=b.varying[j][k],z=c.varying[j][k];
                    if(x==y&&x==z&&std::signbit(x)==std::signbit(y)&&std::signbit(x)==std::signbit(z))
                        constant_lanes|=uint64_t(1)<<(4*j+k);
                }
        }
        // Only batch pixels where no early test can suppress a texture
        // read and no fragment may discard. The four lanes remain covered
        // by the same triangle and ordinary raster writes stay in order.
        const bool batch=constant.simd&&constant.plan&&!constant.eligible&&!constant.plan->may_discard&&
            constant.plan->nodes.size()>=32&&d.depth==Depth::always&&st.test==Depth::always&&!d.alpha_test;
        constexpr int lanes=FragmentPlan::wide_lanes;
        std::array<ShaderVec,lanes> batch_colors{};
        std::array<uint8_t,lanes> batch_masks{};
        int batch_x=-lanes,batch_y=-1,batch_count=0;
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
            if(!compact&&early&&!tests())continue;
            if((metadata_only||!d.color_mask)&&early){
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
                        auto interpolate=[&](ShaderVaryings& varying,float wa,float wb,float wc){
                            const auto reads=constant.plan?constant.plan->inputs:p.pixel->input_read_mask;
                            for(unsigned j=0;j<16;++j)if(reads&(1u<<j)){
                                if(p.varying_mask&(1u<<j))for(unsigned k=0;k<4;++k){
                                    if(constant.plan&&!(constant.plan->input_lanes&(uint64_t(1)<<(4*j+k))))continue;
                                    const float x=a.varying[j][k],y=b.varying[j][k],z=c.varying[j][k];
                                    varying[j][k]=(constant_lanes&(uint64_t(1)<<(4*j+k)))?
                                        x:wa*x+wb*y+wc*z;
                                }else varying[j]={};
                            }
                        };
                        ShaderBindings bindings{&p.uniforms,&p,nullptr,program_sample};
                        ShaderVec color;uint8_t color_mask;
                        if(batch&&batch_y==y&&x>=batch_x&&x<batch_x+batch_count){
                            color=batch_colors[x-batch_x];color_mask=batch_masks[x-batch_x];
                        }else{
                            bool covered=batch&&x+lanes-1<=maxx;
                            if(covered){
                                std::array<ShaderVaryings,lanes> inputs{};
                                interpolate(inputs[0],wa,wb,wc);
                                for(int k=1;k<lanes;++k){
                                    float ea=edge(b,c,x+k+.5f,y+.5f),eb=edge(c,a,x+k+.5f,y+.5f),ec=edge(a,b,x+k+.5f,y+.5f);
                                    if(!inside(ea,b,c)||!inside(eb,c,a)||!inside(ec,a,b)){covered=false;break;}
                                    ea/=area;eb/=area;ec/=area;
                                    ea*=a.iw;eb*=b.iw;ec*=c.iw;
                                    const float sum=ea+eb+ec;ea/=sum;eb/=sum;ec/=sum;
                                    interpolate(inputs[k],ea,eb,ec);
                                }
                                if(covered){
                                    constant.plan->evaluate16(bindings,inputs,constant.batch_scratch,batch_colors,batch_masks);
                                    batch_x=x;batch_y=y;batch_count=lanes;
                                    color=batch_colors[0];color_mask=batch_masks[0];
                                }
                            }
                            if(!covered){
                                ShaderVaryings varying{};
                                if(!constant.eligible)interpolate(varying,wa,wb,wc);
                                const auto& input=constant.eligible?constant.input:varying;
                                if(constant.plan){
                                    bool discarded=false;
                                    color=constant.plan->evaluate(bindings,input,constant.scratch,&discarded,&color_mask);
                                    if(discarded){
                                        if(constant.eligible){constant.ready=true;constant.discarded=true;}
                                        continue;
                                    }
                                }else{
                                    auto r=execute_program(*p.pixel,bindings,0,&input);
                                    if(r.discarded){
                                        if(constant.eligible){constant.ready=true;constant.discarded=true;}
                                        continue;
                                    }
                                    color=r.color;color_mask=r.color_mask;
                                }
                            }
                        }
                        if((color_mask&d.color_mask)!=d.color_mask)throw std::invalid_argument("fragment color export missing");
                        auto channel=[](float f){return std::isnan(f)?0.f:std::clamp(f,0.f,1.f)*255;};
                        src={channel(color[0]),channel(color[1]),channel(color[2]),channel(color[3])};
                        if(constant.eligible){constant.ready=true;constant.color=src;}
                    }
                }
            }else if(tex)src=sample(*tex,wa*a.u+wb*b.u+wc*c.u,wa*a.v+wb*b.v+wc*c.v,d.filter,d.address_u,d.address_v,0,view1);
            else src={wa*a.c.r+wb*b.c.r+wc*c.c.r,wa*a.c.g+wb*b.c.g+wc*c.c.g,
                      wa*a.c.b+wb*b.c.b+wc*c.c.b,wa*a.c.a+wb*b.c.a+wc*c.c.a};
            if(tex2){
                const auto rhs=sample(*tex2,wa*a.u2+wb*b.u2+wc*c.u2,wa*a.v2+wb*b.v2+wc*c.v2,d.second_filter,d.second_u,d.second_v,0,view2);
                if(tex3){
                    const auto third=sample(*tex3,wa*a.u3+wb*b.u3+wc*c.u3,wa*a.v3+wb*b.v3+wc*c.v3,d.third_filter,d.third_u,d.third_v,0,view3);
                    auto poly=[&](float x,float y,float z,unsigned k){
                        x/=255.f;y/=255.f;z/=255.f;
                        const auto& p=d.texture_poly;
                        return std::clamp(p[0][k]+p[1][k]*x+p[2][k]*y+p[3][k]*z+
                            p[4][k]*x*x+p[5][k]*x*y+p[6][k]*x*z+
                            p[7][k]*y*y+p[8][k]*y*z+p[9][k]*z*z,0.f,1.f)*255.f;
                    };
                    src={poly(src.r,rhs.r,third.r,0),poly(src.g,rhs.g,third.g,1),poly(src.b,rhs.b,third.b,2),poly(src.a,rhs.a,third.a,3)};
                }else{
                auto combine=[&](float x,float y){
                    switch(d.texture_combine){case TextureCombine::multiply:return (x/255.f)*(y/255.f)*255.f;
                        case TextureCombine::minimum:return std::min(x,y);case TextureCombine::maximum:return std::max(x,y);default:return x;}
                };
                src={combine(src.r,rhs.r),combine(src.g,rhs.g),combine(src.b,rhs.b),combine(src.a,rhs.a)};
                }
            }
            if(d.affine_texture){
                auto apply=[&](float c,unsigned k){return std::clamp(c/255.f*d.tint[k]+d.texture_bias[k],0.f,1.f)*255.f;};
                src={apply(src.r,0),apply(src.g,1),apply(src.b,2),apply(src.a,3)};
            }else if(d.tinted){src.r*=d.tint[0];src.g*=d.tint[1];src.b*=d.tint[2];src.a*=d.tint[3];}
            if(d.alpha_test&&!alpha_passes(*d.alpha_test,src.a/255.f,d.alpha_ref))continue;
            if(!compact&&!early&&!tests())continue;
            if(metadata_only||!d.color_mask){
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
            if(auto rect=raster_rectangle(f,d,w,h)){
                auto first=transform(f.vertices[f.indices[d.first]],d.transform);
                float z=first.z/first.w;bool uniform=true;
                for(unsigned j=1;j<6;++j){
                    auto next=transform(f.vertices[f.indices[d.first+j]],d.transform);uniform&=next.z/next.w==z;
                }
                const auto& front=d.stencil_front;const auto& back=d.stencil_back;
                bool no_stencil=!writes_stencil(front)&&!writes_stencil(back);
                bool uniform_stencil=front==back&&(front.pass==StencilOp::zero||front.pass==StencilOp::replace);
                if(d.viewport)z=z*d.viewport->zs+d.viewport->zo;
                if((!d.depth_write||uniform)&&(no_stencil||uniform_stencil)){
                    uint16_t dirty=(d.depth_write?16u:0u)|(track_color?d.color_mask:0u);
                    if(!no_stencil)dirty|=uint16_t(front.write_mask)<<8;
                    for(uint32_t y=rect->top;y<rect->bottom;++y){
                        const size_t off=size_t(y)*w+rect->left,n=rect->right-rect->left;
                        if(d.depth_write)std::fill_n(depth.begin()+off,n,z);
                        if(!no_stencil){
                            auto value=front.pass==StencilOp::zero?uint8_t(0):front.reference;
                            if(front.write_mask==255)std::fill_n(stencil.begin()+off,n,value);
                            else for(size_t i=off;i<off+n;++i)stencil[i]=uint8_t((stencil[i]&~front.write_mask)|(value&front.write_mask));
                        }
                        if(track_writes&&dirty)for(size_t i=off;i<off+n;++i)writes[i]|=dirty;
                    }
                    continue;
                }
            }
        }
        // Full-screen solid color fills are common in D3D clears and
        // resolve resets. Preserve depth/stencil and partial write masks.
        if(!metadata_only&&d.material==Material::color&&!d.float_color&&!d.tinted&&!d.depth_write&&d.color_mask==15&&
           d.stencil_front.pass==StencilOp::keep&&d.stencil_back.pass==StencilOp::keep&&
           effective_blend_word(d)==0x00010001&&d.count==6){
            auto rect=raster_rectangle(f,d,w,h);
            const uint32_t color=f.vertices[f.indices[d.first]].rgba;
            bool uniform=true;for(unsigned j=1;j<6;++j)uniform&=f.vertices[f.indices[d.first+j]].rgba==color;
            if(rect&&uniform){
                for(uint32_t y=rect->top;y<rect->bottom;++y){
                    const size_t off=size_t(y)*w+rect->left,n=rect->right-rect->left;
                    std::fill_n(pixels.begin()+off,n,color);
                    if(track_writes)for(size_t i=off;i<off+n;++i)writes[i]|=15u;
                }
                continue;
            }
        }
        ConstantFragment constant;
        if(d.programmable){
            const auto& p=*d.programmable;
            constant.eligible=true;
            if(compile_fragments&&p.pixel){
                auto plan=prepare_draw_fragment(p);
                if(plan){
                    auto checked=validate_draw_fragment(p,*plan);
                    // M40's newly compiled guarded/conditional export
                    // paths have not passed a real ARM pixel differential
                    // across a full frame. Keep their interpreter oracle
                    // as the default until a visible regression-free run.
                    const bool conditional=std::any_of(p.pixel->clauses.begin(),p.pixel->clauses.end(),
                        [](const auto& c){return (c.kind&3)==2;})||
                        std::any_of(p.pixel->ops.begin(),p.pixel->ops.end(),
                        [](const auto& op){return op.fetch?bool(op.b>>31):bool(op.b&(1u<<28));});
#ifdef __vita__
                    // A conditional source may have become a straight-line
                    // specialization via uniform predicates. Only allow those
                    // proven full exports with no residual guarded reads or
                    // kills; the genuinely dynamic branch oracle remains.
                    if(conditional&&(plan->may_discard||plan->color_mask!=15||
                       plan->possible_color_mask!=15||
                       std::any_of(plan->fetches.begin(),plan->fetches.end(),[](const auto& f){return f.guard!=UINT16_MAX;})))
                        checked={false,false};
#else
                    (void)conditional;
#endif
                    if(checked.scalar){
                        constant.plan=std::make_shared<const FragmentPlan>(std::move(*plan));
                        constant.simd=checked.simd;
                    }
                }
            }
            const auto mask=p.pixel?(p.varying_mask&(constant.plan?constant.plan->inputs:p.pixel->input_read_mask)):0;
            for(unsigned j=0;j<16;++j)if(mask&(1u<<j)){
                constant.input[j]=p.vertices.front().varying[j];
                for(const auto& v:p.vertices)if(v.varying[j]!=constant.input[j]){constant.eligible=false;break;}
            }
        }
        const auto& vp=d.viewport;
        const Texture* tex=d.material==Material::texture?&texture_for(f,d.texture_slot):nullptr;
        const Texture* tex2=d.texture_combine!=TextureCombine::none?&texture_for(f,d.second_texture_slot):nullptr;
        const Texture* tex3=d.texture_combine==TextureCombine::triple_poly?&texture_for(f,d.third_texture_slot):nullptr;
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
            for(size_t j=1;j+1<n;++j)triangle(p,convert(a[j],vp),convert(a[j+1],vp),d,tex,tex2,tex3,local,top,bottom);
        }
        };
        const auto sc=effective_scissor(d,w,h);
        bool dispatched=false;
        if(raster_workers>=3&&compile_fragments&&
           ((d.programmable&&d.programmable->pixel&&!constant.eligible)||
           (!d.programmable&&d.count<=192))){
            // Avoid waking workers for a small sprite in a large viewport.
            // Vertices behind the eye conservatively use the full scissor.
            const auto viewport=vp.value_or(default_viewport(w,h));
            float minx=float(sc.right),miny=float(sc.bottom),maxx=float(sc.left),maxy=float(sc.top);
            auto bounds=[&](float cx,float cy,float cw){
                if(cw<=1e-5f){minx=float(sc.left);miny=float(sc.top);maxx=float(sc.right);maxy=float(sc.bottom);return false;}
                float x=cx/cw*viewport.xs+viewport.xo,y=cy/cw*viewport.ys+viewport.yo;
                minx=std::min(minx,x);miny=std::min(miny,y);maxx=std::max(maxx,x);maxy=std::max(maxy,y);return true;
            };
            if(d.programmable){
                for(const auto& v:d.programmable->vertices)if(!bounds(v.position[0],v.position[1],v.position[3]))break;
            }else{
                for(uint32_t i=d.first;i<d.first+d.count;++i){
                    const auto v=transform(f.vertices[f.indices[i]],d.transform,d.float_color);
                    if(!bounds(v.x,v.y,v.w))break;
                }
            }
            minx=std::clamp(minx,float(sc.left),float(sc.right));maxx=std::clamp(maxx,float(sc.left),float(sc.right));
            miny=std::clamp(miny,float(sc.top),float(sc.bottom));maxy=std::clamp(maxy,float(sc.top),float(sc.bottom));
            // Preview4 has only 19,200 pixels at 640x480 yet can invoke a
            // long guest pixel program at every one. Use shaded work, not
            // output pixels alone, to decide whether native CPU cores help.
            const size_t cost=d.programmable&&d.programmable->pixel?
                (constant.plan?constant.plan->nodes.size():d.programmable->pixel->ops.size()*8):1;
            const float area=(maxx-minx)*(maxy-miny);
            if((area>=65536.f||(cost>=32&&area>=4096.f)||
                (compact&&area>=4096.f&&d.texture_combine!=TextureCombine::none)||
                (compact&&area>=16384.f))&&maxy-miny>=48.f){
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
void reference_submit(const Frame& f,ReferenceSurface& surface,uint32_t w,uint32_t h,bool preserve,bool track_writes,bool metadata_only,bool track_color,bool compile_fragments,unsigned raster_workers){
    reference_submit_impl(f,surface,w,h,preserve,track_writes,metadata_only,track_color,compile_fragments,raster_workers,nullptr);
}
std::shared_ptr<const Texture> compact_color_submit(const Frame& f,uint32_t w,uint32_t h,
        std::optional<uint32_t> clear,const std::shared_ptr<const Texture>& seed){
    if(!bounded_surface(w,h)||uint64_t(w)*h>32768||f.draws.empty()||f.draws.size()>16||
       !detach_unconditional_depth(f)||(!clear&&!seed&&!native_color_independent(f,w,h)))return {};
    validate(f);
    CompactReads reads;size_t indices=0;
    for(const auto& d:f.draws){
        indices+=d.count;
        if(indices>192||d.programmable||native_needs_depth(d)||native_writes_depth(d)||d.depth_clamp)return {};
        if(d.material==Material::texture){
            if(!reads.add(texture_for(f,d.texture_slot)))return {};
            if(d.texture_combine!=TextureCombine::none&&!reads.add(texture_for(f,d.second_texture_slot)))return {};
            if(d.texture_combine==TextureCombine::triple_poly&&!reads.add(texture_for(f,d.third_texture_slot)))return {};
        }
    }
    ReferenceSurface surface;
    surface.color={w,h,RenderPixels(size_t(w)*h,clear.value_or(0xff000000))};
    surface.depth.assign(size_t(w)*h,1.f);surface.stencil.assign(size_t(w)*h,0);
    if(seed&&!clear){
        CompactReadView view;if(!view.build(*seed))return {};
        for(unsigned y=0;y<h;++y){const auto sy=unsigned((uint64_t(2*y+1)*seed->height)/(2*h));
            for(unsigned x=0;x<w;++x){const auto sx=unsigned((uint64_t(2*x+1)*seed->width)/(2*w));
                surface.color.rgba[size_t(y)*w+x]=view.word(sx,sy);}}
    }
    reference_submit_impl(f,surface,w,h,true,false,false,false,true,3,&reads);
    return std::make_shared<const Texture>(std::move(surface.color));
}
namespace {
// Read all possibly indexed uniforms, including dead ALU operands. Dynamic
// relative addresses fall back to the complete uniform bank.
std::bitset<512> replay_uniforms(const ShaderProgram& p){
    std::bitset<512> read;
    for(const auto& i:p.ops)if(!i.fetch){
        unsigned v=(i.c>>24)&31,a=i.a>>26;
        if(v==29||a==23||a==24){read.set();return read;}
        for(unsigned n=0;n<3;++n)if(!((i.c>>(31-n))&1))
            read.set((i.c>>(16-8*n))&255);
        if(a>=42&&a<=47)read.set(i.c&255);
    }
    return read;
}
bool same_bits(const ShaderVec& a,const ShaderVec& b){
    return std::memcmp(a.data(),b.data(),sizeof(a))==0;
}
bool stencil_changes(const StencilFace& s){
    return s.write_mask&&(s.fail!=StencilOp::keep||s.pass!=StencilOp::keep||s.depth_fail!=StencilOp::keep);
}
struct ReplayKey {
    std::shared_ptr<const ShaderProgram> shader;
    ShaderUniforms uniforms;
    std::bitset<512> uniform_reads;
    struct Sampler {
        std::weak_ptr<const Texture> texture;
        Filter filter;Address u,v;std::optional<Filter> min_filter;
        uint32_t border;
    };
    std::array<Sampler,32> samplers{};
    std::vector<ShaderVertex> vertices;
    std::vector<uint16_t> indices;
    Draw state;
    uint16_t varying_mask=0;
    uint32_t w=0,h=0;
    int rounding=FE_TONEAREST;
    ReplayKey(const Frame& f,const Draw& d,uint32_t width,uint32_t height):
        shader(d.programmable->pixel),uniforms(d.programmable->uniforms),
        uniform_reads(shader?replay_uniforms(*shader):std::bitset<512>{}),vertices(d.programmable->vertices),state(d),
        varying_mask(d.programmable->varying_mask),w(width),h(height),rounding(std::fegetround()){
        state.programmable.reset(); // never retain guest texture ownership
        const auto& p=*d.programmable;
        for(uint32_t i=d.first;i<d.first+d.count;++i)indices.push_back(uint16_t(f.indices[i]-p.first_vertex));
        for(unsigned j=0;j<32;++j)if(shader&&(shader->texture_mask&(1u<<j))){
            const auto& a=p.samplers[j];samplers[j]={a.texture,a.filter,a.u,a.v,a.min_filter,a.border};
        }
    }
    bool matches(const Frame& f,const Draw& d,uint32_t width,uint32_t height)const{
        const auto& p=*d.programmable;
        if(w!=width||h!=height||rounding!=std::fegetround()||shader!=p.pixel||
           varying_mask!=p.varying_mask||vertices.size()!=p.vertices.size()||indices.size()!=d.count||
           state.depth!=d.depth||state.depth_write!=d.depth_write||state.cull!=d.cull||
           state.depth_clamp!=d.depth_clamp||state.color_mask!=d.color_mask||
           effective_blend_word(state)!=effective_blend_word(d)||state.alpha_test!=d.alpha_test||
           state.alpha_ref!=d.alpha_ref||!(state.stencil_front==d.stencil_front)||
           !(state.stencil_back==d.stencil_back)||!(state.viewport==d.viewport))return false;
        const auto a=effective_scissor(state,w,h),b=effective_scissor(d,w,h);
        if(a.left!=b.left||a.top!=b.top||a.right!=b.right||a.bottom!=b.bottom||
           uniforms.booleans!=p.uniforms.booleans)return false;
        for(uint32_t i=0;i<d.count;++i)if(indices[i]!=f.indices[d.first+i]-p.first_vertex)return false;
        for(unsigned j=0;j<512;++j)if(uniform_reads.test(j)&&!same_bits(uniforms.values[j],p.uniforms.values[j]))return false;
        for(size_t i=0;i<vertices.size();++i){
            if(!same_bits(vertices[i].position,p.vertices[i].position))return false;
            for(unsigned j=0;j<16;++j)if(shader&&((varying_mask&shader->input_read_mask)&(1u<<j)))
                if(!same_bits(vertices[i].varying[j],p.vertices[i].varying[j]))return false;
        }
        for(unsigned j=0;j<32;++j)if(shader&&(shader->texture_mask&(1u<<j))){
            const auto& a=samplers[j];const auto& b=p.samplers[j];
            if(a.texture.owner_before(b.texture)||b.texture.owner_before(a.texture)||a.texture.lock()!=b.texture||
               a.filter!=b.filter||a.u!=b.u||a.v!=b.v||
               a.min_filter!=b.min_filter||a.border!=b.border)return false;
        }
        return true;
    }
};
struct ReplayEntry {
    ReplayKey key;
    // Only destination-dependent fixed-function state is captured.
    RenderPixels input_color;
    std::vector<float> input_depth;
    std::vector<uint8_t> input_stencil;
    ReferenceSurface output;
    bool all_color=false,all_depth=false;
    uint64_t age=0;
    ReplayEntry(const Frame& f,const Draw& d,const ReferenceSurface& dst):key(f,d,dst.color.width,dst.color.height){}
    size_t bytes()const{
        return sizeof(*this)+key.vertices.capacity()*sizeof(ShaderVertex)+key.indices.capacity()*2+
            (input_color.capacity()+input_depth.capacity()+output.color.rgba.capacity()+output.depth.capacity())*4+
            input_stencil.capacity()+output.stencil.capacity()+output.writes.capacity()*2;
    }
    bool planes_match(const ReferenceSurface& s)const{
        return (input_color.empty()||input_color==s.color.rgba)&&
               (input_depth.empty()||input_depth==s.depth)&&
               (input_stencil.empty()||input_stencil==s.stencil);
    }
    void apply(ReferenceSurface& s,bool track)const{
        auto& wr=s.writes;const auto n=output.writes.size();
        if(track&&wr.size()!=n)wr.assign(n,0);
        if(!track)wr.clear();
        if(all_color)std::copy(output.color.rgba.begin(),output.color.rgba.end(),s.color.rgba.begin());
        if(all_depth)std::copy(output.depth.begin(),output.depth.end(),s.depth.begin());
        if(all_color&&all_depth&&output.stencil.empty()&&!track)return;
        for(size_t i=0;i<n;++i){
            const auto dirty=output.writes[i];
            if(!all_color&&(dirty&15)){
                uint32_t mask=0;for(unsigned k=0;k<4;++k)if(dirty&(1u<<k))mask|=255u<<(8*k);
                s.color.rgba[i]=(s.color.rgba[i]&~mask)|(output.color.rgba[i]&mask);
            }
            if(!all_depth&&(dirty&16))s.depth[i]=output.depth[i];
            if(dirty&0xff00)s.stencil[i]=output.stencil[i];
            if(track)wr[i]|=dirty;
        }
    }
};
}
struct ReferenceDrawCache::Impl {
    static constexpr size_t budget=8*1024*1024;
    std::vector<std::unique_ptr<ReplayEntry>> entries;
    uint64_t age=0;
    size_t hits=0,misses=0,bytes=0;
};
ReferenceDrawCache::ReferenceDrawCache()=default;
ReferenceDrawCache::~ReferenceDrawCache()=default;
size_t ReferenceDrawCache::hits()const noexcept{return impl_?impl_->hits:0;}
size_t ReferenceDrawCache::misses()const noexcept{return impl_?impl_->misses:0;}
size_t ReferenceDrawCache::bytes()const noexcept{return impl_?impl_->bytes:0;}
void ReferenceDrawCache::trim() noexcept{if(impl_){impl_->entries.clear();impl_->bytes=0;}}
bool ReferenceDrawCache::replay_full_color(const Frame& f,const Draw& d,ReferenceSurface& dst,bool track){
    if(!impl_||!d.programmable)return false;
    auto& c=*impl_;
    for(auto& e:c.entries)if(e->all_color&&e->input_color.empty()&&
       e->key.matches(f,d,dst.color.width,dst.color.height)&&e->planes_match(dst)){
        e->age=++c.age;++c.hits;e->apply(dst,track);return true;
    }
    return false;
}
bool ReferenceDrawCache::submit(const Frame& f,const Draw& d,ReferenceSurface& dst,bool track){
    const auto n=dst.color.rgba.size();
    // Small batches and large meshes are cheaper to render directly.
    if(!d.programmable||d.material!=Material::color||
       d.count>96||d.programmable->vertices.size()>32||n<32768||n>max_surface_pixels||
       dst.depth.size()!=n||dst.stencil.size()!=n)return false;
    const auto sc=effective_scissor(d,dst.color.width,dst.color.height);
    if(uint64_t(sc.right-sc.left)*(sc.bottom-sc.top)<32768)return false;
    const auto vp=d.viewport.value_or(default_viewport(dst.color.width,dst.color.height));
    float lx=float(sc.right),ly=float(sc.bottom),rx=float(sc.left),ry=float(sc.top);
    for(const auto& v:d.programmable->vertices){
        const auto& q=v.position;
        if(q[3]<=1e-5f){lx=float(sc.left);ly=float(sc.top);rx=float(sc.right);ry=float(sc.bottom);break;}
        float x=q[0]/q[3]*vp.xs+vp.xo,y=q[1]/q[3]*vp.ys+vp.yo;
        lx=std::min(lx,x);ly=std::min(ly,y);rx=std::max(rx,x);ry=std::max(ry,y);
    }
    lx=std::clamp(lx,float(sc.left),float(sc.right));rx=std::clamp(rx,float(sc.left),float(sc.right));
    ly=std::clamp(ly,float(sc.top),float(sc.bottom));ry=std::clamp(ry,float(sc.top),float(sc.bottom));
    if((rx-lx)*(ry-ly)<32768.f)return false;
    const bool read_color=d.color_mask&&effective_blend_word(d)!=0x00010001;
    const bool read_depth=d.depth!=Depth::always;
    const bool write_stencil=stencil_changes(d.stencil_front)||stencil_changes(d.stencil_back);
    const bool read_stencil=write_stencil||d.stencil_front.test!=Depth::always||d.stencil_back.test!=Depth::always;
    // Scratch raster needs all planes temporarily; budget cached bytes
    // and reserve headroom for one transient frame.
    const size_t estimate=sizeof(ReplayEntry)+d.programmable->vertices.size()*sizeof(ShaderVertex)+d.count*2+
        n*(2+(d.color_mask?4:0)+(d.depth_write?4:0)+(write_stencil?1:0)+(read_color?4:0)+(read_depth?4:0)+(read_stencil?1:0));
    if(estimate>Impl::budget)return false;
    try{
        if(!impl_)impl_=std::make_unique<Impl>();
        auto& c=*impl_;
        for(auto& e:c.entries)if(e->key.matches(f,d,dst.color.width,dst.color.height)&&e->planes_match(dst)){
            e->age=++c.age;++c.hits;e->apply(dst,track);return true;
        }
        ++c.misses;
        while(!c.entries.empty()&&(c.entries.size()>=4||c.bytes+estimate>Impl::budget)){
            auto old=std::min_element(c.entries.begin(),c.entries.end(),[](const auto& a,const auto& b){return a->age<b->age;});
            c.bytes-=(*old)->bytes();c.entries.erase(old);
        }
        auto e=std::make_unique<ReplayEntry>(f,d,dst);e->age=++c.age;
        if(read_color)e->input_color=dst.color.rgba;
        if(read_depth)e->input_depth=dst.depth;
        if(read_stencil)e->input_stencil=dst.stencil;
        auto& out=e->output;
        out.color={dst.color.width,dst.color.height,read_color?e->input_color:RenderPixels(n)};
        out.depth=read_depth?e->input_depth:std::vector<float>(n,1.f);
        out.stencil=read_stencil?e->input_stencil:std::vector<uint8_t>(n,0);
        out.writes.assign(n,0);
        Frame isolated;
        auto program=std::make_shared<ProgrammableDraw>(*d.programmable);
        program->first_vertex=0;isolated.vertices.resize(program->vertices.size());isolated.indices=e->key.indices;
        isolated.textures=f.textures;
        auto draw=d;draw.first=0;draw.programmable=std::move(program);isolated.draws.push_back(draw);
        reference_submit(isolated,out,dst.color.width,dst.color.height,true,true);
        e->all_color=d.color_mask==15&&std::all_of(out.writes.begin(),out.writes.end(),[](uint16_t v){return (v&15)==15;});
        e->all_depth=d.depth_write&&std::all_of(out.writes.begin(),out.writes.end(),[](uint16_t v){return v&16;});
        if(!d.color_mask)RenderPixels().swap(out.color.rgba);
        if(!d.depth_write)std::vector<float>().swap(out.depth);
        if(!write_stencil)std::vector<uint8_t>().swap(out.stencil);
        // Commit only after successful evaluation; cache allocation failure
        // can decline without modifying the target's authoritative planes.
        const auto bytes=e->bytes();
        if(bytes>Impl::budget-c.bytes){e->apply(dst,track);return true;}
        c.entries.push_back(std::move(e));c.bytes+=bytes;
        c.entries.back()->apply(dst,track);return true;
    }catch(const std::bad_alloc&){return false;}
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
                if(d.float_color||d.texture_combine!=TextureCombine::none)for(unsigned k=0;k<4;++k)p.float_rgba[k]=f(a.v.float_rgba[k],b.v.float_rgba[k]);
                if(d.texture_combine!=TextureCombine::none){p.float_rgba[0]=p.u;p.float_rgba[1]=p.v;}
                if(d.texture_combine==TextureCombine::triple_poly)for(unsigned k=0;k<4;++k)p.aux_uv[k]=f(a.v.aux_uv[k],b.v.aux_uv[k]);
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
RenderPixels reference_draw(const Frame& f,uint32_t w,uint32_t h){
    ReferenceSurface surface;
    reference_submit(f,surface,w,h,false);
    return std::move(surface.color.rgba);
}
}
