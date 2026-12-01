// Independent eager vs deferred guest byte projection, all physical aliases.
// No game data, proprietary shader programs, or Vita SDK required.
#include "vita_recomp/bridge.hpp"
#include "vita_recomp/edram.hpp"
#include "vita_recomp/native_residency.hpp"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
using namespace vita_recomp;
using namespace vita_recomp::render;
namespace {
unsigned checks=0;
void check(bool b,const char* why){++checks;if(!b)throw std::runtime_error(why);}
void writer(uint8_t* out,size_t span,const void* ptr,uint64_t key){
    const auto& t=*static_cast<const Texture*>(ptr);
    pack_resolve_rgba8(out,span,t,t.width,{0,0,t.width,t.height},unsigned(key>>1)&3,bool(key&1));
}
std::shared_ptr<const Texture> pattern(uint32_t w,uint32_t h,unsigned salt){
    RenderPixels pixels(size_t(w)*h);
    for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x)
        pixels[size_t(y)*w+x]=0xff000000u|(((x*3+salt)&255u)<<16)|(((y*7+salt)&255u)<<8)|((x^y^salt)&255u);
    return std::make_shared<const Texture>(w,h,std::move(pixels));
}
TextureFetch fetch(uint32_t p,uint32_t w,uint32_t h,unsigned endian,bool rb){
    TextureFetch f{};f.physical=p;f.width=w;f.height=h;f.pitch=w;f.endian=endian;f.tiled=true;f.swizzle=rb?0x60a:0x688;return f;
}
void aliases(){
    constexpr size_t span=64*64*4;
    GuestMemory mem(2*1024*1024);PhysicalArena arena(mem);GpuRing ring(mem,arena);
    auto guest=arena.allocate(span,0x20000004,0,0x1fffffff,4096);
    check(guest!=0,"allocate physical backing");const auto p=arena.physical_address(guest);
    const std::array<uint32_t,3> v={0xa0000000u+p,0xc0000000u+p,0xe0000000u+p-4096};
    auto a=pattern(64,64,3),b=pattern(64,64,17);
    XenosDrawBridge bridge;
    for(unsigned endian=0;endian<4;++endian)for(bool rb:{false,true}){
        auto f=fetch(p,64,64,endian,rb);auto key=resolve_projection_key(f);
        check(key&&texture_extent(f)==span,"full-tile descriptor");auto stats=ring.deferred_stats();
        check(ring.can_defer_physical_write(p,span),"validate all aliases");
        check(ring.defer_physical_write(p,span,key,a,writer),"publish projection");
        check(!mem.commit(v[0],span),"trapped pages stay allocated");
        check(bridge.scanout(ring,f)==a,"matching texture view without packing");
        check(ring.deferred_stats().materialized==stats.materialized,"no hidden materialization");
        check(ring.defer_physical_write(p,span,key,b,writer),"overwrite unobserved bytes");
        check(bridge.scanout(ring,f)==b,"latest immutable image");
        check(ring.deferred_stats().replaced==stats.replaced+1,"old bytes never packed");
        std::array<uint8_t,span> eager{};writer(eager.data(),span,b.get(),key);
        // Scalar template fast path from any A/C/E view must fault into
        // the ordinary checked access, not observe stale prior bytes.
        uint32_t be;std::memcpy(&be,eager.data()+12,4);
        check(mem.load<uint32_t>(v[(endian+unsigned(rb))%3]+12)==__builtin_bswap32(be),"scalar alias read");
        for(auto addr:v)check(!std::memcmp(mem.raw_read(addr,span),eager.data(),span),"equal full physical byte view");
        check(ring.deferred_stats().materialized==stats.materialized+1,"exactly one materialization");
        check(read_texture(ring,f).rgba==b->rgba,"decode matches original RGBA across endianness/RB");
    }
    auto f=fetch(p,64,64,2,false);auto key=resolve_projection_key(f);
    check(ring.defer_physical_write(p,span,key,a,writer),"install for byte write");
    mem.store<uint16_t>(v[2]+4095,0x1234);
    check(mem.load<uint16_t>(v[0]+4095)==0x1234&&mem.load<uint16_t>(v[1]+4095)==0x1234,"cross-page write all aliases");
    check(!ring.deferred_physical(p,span,key),"write invalidates projection");
    check(ring.defer_physical_write(p,span,key,b,writer),"install for alternate swizzle");
    auto other=f;other.swizzle=0x60a;
    check(bridge.scanout(ring,other)->rgba==read_texture(ring,other).rgba,"incompatible view uses packed bytes");
    check(!ring.deferred_physical(p,span,key),"incompatible view materializes");
    check(ring.defer_physical_write(p,span,key,a,writer),"install for partial overwrite");
    check(!ring.can_defer_physical_write(p+4096,span-4096),"reject partial overlap");
    auto ptr=ring.physical_write(p+4,4);std::memset(ptr,0x2f,4);
    check(mem.load<uint32_t>(v[1]+4)==0x2f2f2f2fu,"raw write observes old projection and new bytes");
    check(ring.defer_physical_write(p,span,key,b,writer),"install for extra alias");
    constexpr uint32_t extra=0x40000000u;
    check(mem.alias(extra,v[0],4096),"alias trapped source");
    check(!ring.can_defer_physical_write(p,span),"extra alias disqualifies entire backing");
    check(mem.load<uint32_t>(extra)==mem.load<uint32_t>(v[1]),"extra alias sees materialized data");
    check(mem.unmap(extra,4096),"release extra alias");
    check(ring.defer_physical_write(p,span,key,b,writer),"install for protection");
    check(mem.protect(v[1],4096,false),"protect trapped view");
    check(!ring.can_defer_physical_write(p,span),"read-only alias disqualifies projection");
    check(mem.protect(v[1],4096,true),"restore protection");
    check(ring.defer_physical_write(p,span,key,a,writer),"install for release");
    check(arena.release(guest)&&ring.deferred_stats().pending==0,"physical release materializes before map destruction");
    check(!ring.can_defer_physical_write(p,span),"unmapped physical interval rejected");
}
void native_generation(){
    using S=ColorSlot;
    std::array<S,native_color_slots> slots{S::pinned,S::pinned,S::pinned,S::vacant,S::vacant};
    check(choose_resident_color_slot(slots,0,true,true)==3,"healthy CDRAM allows stable spill generation");
    check(choose_resident_color_slot(slots,0,true,false)==1,"pressure uses bounded primary copy-on-write");
    slots[3]=S::pinned;
    check(choose_resident_color_slot(slots,3,true,true)==4,"four live generations can use fifth slot");
    slots[4]=S::reusable;
    check(choose_resident_color_slot(slots,3,true,false)==4,"retired spill slot reused even under pressure");
    check(choose_resident_color_slot(slots,4,false,false)==4,"reusable current generation preferred");

    constexpr unsigned w=64,h=64;
    auto original=pattern(w,h,99);
    auto lease=std::make_shared<unsigned>(0);std::weak_ptr<unsigned> weak=lease;
    auto counter=std::make_shared<unsigned>(0);
    auto texture=std::make_shared<Texture>();texture->width=w;texture->height=h;
    texture->deferred=std::make_shared<DeferredTexturePixels>(w*h,[original,lease,counter]{
        ++*counter;return RenderPixels(original->rgba);
    });
    lease.reset();
    check(texture_storage(*texture)==w*h*4&&!texture->cpu_resident()&&!weak.expired(),"native resource logical extent without observation");
    check(texture->rgba.empty()&&*counter==0,"no initial CPU copy");
    auto clone=*texture;
    Frame f=texture_frame(texture);
    validate(f);
    check(*counter==0,"draw validation does not observe native source");
    GuestMemory mem(2*1024*1024);PhysicalArena arena(mem);GpuRing ring(mem,arena);
    auto front=arena.allocate(w*h*4,0x20000004,0,0x1fffffff,4096);
    auto commands=arena.allocate(4096,4,0,0x1fffffff,4096);
    check(front&&commands,"frontbuffer and ring allocation");
    ring.initialize(arena.physical_address(commands),9);
    auto fb=fetch(arena.physical_address(front),w,h,2,false);
    check(ring.defer_physical_write(fb.physical,w*h*4,resolve_projection_key(fb),texture,writer),"publish native generation");
    std::array<uint32_t,6> fetch_words{2u|(2u<<22)|(1u<<31),front|6u|(2u<<6),63u|(63u<<13),0x688u<<1,0,1u<<9};
    auto swap=ring.swap_commands(fetch_words,front,6,0,w,h);
    check(swap[9]==fb.physical&&ring.deferred_stats().materialized==0&&*counter==0,"swap descriptor validates without readback");
    XenosDrawBridge bridge;
    check(bridge.scanout(ring,fb)==texture&&*counter==0,"GPU fetch retains untouched native generation");
    check(mem.mapped_readable(front,w*h*4)&&!mem.mapped_readable(0x10000,4),"metadata-only validation preserves trapped pages");
    auto read=read_texture(ring,fb);
    check(read.rgba==original->rgba&&*counter==1&&texture->cpu_resident()&&weak.expired(),"CPU read observes exact bytes once and releases native source");
    check(clone.pixels()==original->rgba&&*counter==1,"descriptor copies share one transaction");
    auto expected=reference_draw(texture_frame(original),w,h);
    check(reference_draw(f,w,h)==expected,"CPU fallback samples lazy source correctly");
    RenderPixels out(w*h),padded((w+8)*h);
    for(unsigned y=0;y<h;++y)std::copy_n(original->rgba.data()+y*w,w,padded.data()+y*(w+8));
    scanout_point_words(padded.data(),w,h,w+8,out.data(),w,h,w);
    check(out==original->rgba,"strided native scanout exact");
    auto retry=std::make_shared<DeferredTexturePixels>(1,[count=0u]() mutable -> RenderPixels {
        if(!count++)throw std::bad_alloc();
        return RenderPixels{0xff123456};
    });
    bool threw=false;try{(void)retry->pixels();}catch(const std::bad_alloc&){threw=true;}
    check(threw&&!retry->ready()&&retry->pixels()[0]==0xff123456,"materialization failure leaves retryable source");
}
void bounds(){
    GuestMemory m(2*1024*1024);PhysicalArena arena(m);GpuRing r(m,arena);
    auto a=pattern(64,64,3);
    std::array<uint32_t,6> guest{};
    for(unsigned i=0;i<guest.size();++i){
        guest[i]=arena.allocate(64*64*4,4,0,0x1fffffff,4096);
        check(guest[i]!=0,"allocate bounded projection");auto p=arena.physical_address(guest[i]);
        auto f=fetch(p,64,64,0,false);
        check(r.defer_physical_write(p,texture_extent(f),resolve_projection_key(f),a,writer),"bounded insert");
    }
    auto stats=r.deferred_stats();check(stats.pending==4&&stats.materialized==2,"four-entry bound");
    r.flush_deferred_physical();check(r.deferred_stats().pending==0&&r.deferred_stats().materialized==6,"explicit flush");
    for(auto address:guest)check(arena.release(address),"release after flush");
}
void depth_journal(){
    const TargetSpec spec{0,128,64,64,64,0};
    ReferenceTargetRenderer eager(true),defer(true);
    const auto seed=clear_frame(0xff254311);eager.submit(spec,seed,false);defer.submit(spec,seed,false);
    auto f=clear_frame(0xff998811);auto& d=f.draws[0];d.color_mask=0;d.depth_write=true;
    for(auto& v:f.vertices){v.x*=.5f;v.y*=.5f;v.z=.25f;}
    check(defer.try_defer_depth_only(spec,f),"compact partial depth journal");
    eager.submit(spec,f,true);
    check(defer.deferred_metadata_count()==1,"journal remains deferred");
    check(defer.capture(spec)->rgba==eager.capture(spec)->rgba,"color unmodified");
    check(defer.deferred_metadata_count()==1,"color read does not raster depth");
    check(defer.resolve_samples(spec,0,true)->rgba==eager.resolve_samples(spec,0,true)->rgba,"actual depth resolve materializes exact deltas");
    f.draws[0].alpha_test=Depth::greater;check(!defer.try_defer_depth_only(spec,f),"alpha-dependent depth stays native");
    f.draws[0].alpha_test.reset();f.draws[0].depth=Depth::less;
    check(!defer.try_defer_depth_only(spec,f),"depth-tested geometry stays native");
}
void bench(const char* screenshot){
    constexpr unsigned w=640,h=480,n=160;
    const uint32_t span=w*h*4;
    GuestMemory mem(4*1024*1024);PhysicalArena arena(mem);GpuRing ring(mem,arena);
    auto guest=arena.allocate(span,0x20000004,0,0x1fffffff,4096);check(guest!=0,"benchmark buffer");
    const auto p=arena.physical_address(guest);
    auto f=fetch(p,w,h,2,false);const auto key=resolve_projection_key(f);
    auto a=pattern(w,h,3),b=pattern(w,h,43);
    using Clock=std::chrono::steady_clock;
    auto start=Clock::now();
    for(unsigned i=0;i<n;++i){auto tex=i%2?a:b;writer(ring.physical_write(p,span),span,tex.get(),key);}
    auto eager=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
    start=Clock::now();XenosDrawBridge bridge;
    for(unsigned i=0;i<n;++i){auto tex=i%2?a:b;
        check(ring.can_defer_physical_write(p,span)&&ring.defer_physical_write(p,span,key,tex,writer),"benchmark defer");
        check(bridge.scanout(ring,f)==tex,"benchmark compatible texture view");
    }
    auto lazy=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
    check(ring.deferred_stats().materialized==0,"no byte projection during GPU-only workload");
    auto decoded=read_texture(ring,f);
    check(decoded.rgba==a->rgba,"final materialization exact");
    std::cout<<"640x480 "<<n<<" changing full-tile resolves: eager_pack_us="<<eager
             <<" lazy_publish_fetch_us="<<lazy<<" deferred_replacements="<<ring.deferred_stats().replaced
             <<" saved_eager_bytes="<<uint64_t(n-1)*span<<" final_decode=exact\n";
    if(screenshot){
        std::ofstream out(screenshot,std::ios::binary);out<<"P6\n"<<w*2<<" "<<h<<"\n255\n";
        for(unsigned y=0;y<h;++y)for(unsigned panel=0;panel<2;++panel)for(unsigned x=0;x<w;++x){
            const auto px=(panel?decoded:*a).rgba[size_t(y)*w+x];
            const char rgb[]={char(px),char(px>>8),char(px>>16)};out.write(rgb,3);
        }
    }
}
}
int main(int argc,char** argv){aliases();native_generation();bounds();depth_journal();bench(argc>1?argv[1]:nullptr);std::cout<<checks<<" deferred physical/EDRAM checks passed\n";}
