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
    auto alternate=bridge.scanout(ring,other);
    check(!alternate->cpu_resident()&&ring.deferred_physical(p,span,key)==b,"alternate view does not pack guest bytes");
    check(bridge.scanout(ring,other)==alternate,"alternate view remains stable");
    check(alternate->pixels()==read_texture(ring,other).rgba,"alternate view matches independent eager bytes");
    check(!ring.deferred_physical(p,span,key),"explicit byte decoder materializes");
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
void alternate_views(){
    constexpr unsigned w=64,h=64;constexpr size_t span=w*h*4;
    GuestMemory mem(2*1024*1024);PhysicalArena arena(mem);GpuRing ring(mem,arena);
    const auto guest=arena.allocate(span,0x20000004,0,0x1fffffff,4096);
    check(guest!=0,"alternate view memory");const auto p=arena.physical_address(guest);
    auto a=pattern(w,h,18);XenosDrawBridge bridge;
    {
        auto first=pattern(w,h,7),next=pattern(w,h,9);
        auto dst=fetch(p,w,h,0,false);dst.swizzle=0x60a;
        auto src=fetch(p,w,h,0,false);auto key=resolve_projection_key(src);
        check(ring.defer_physical_write(p,span,key,first,writer),"M59 install old generation");
        auto view=bridge.scanout(ring,dst);std::weak_ptr<const Texture> lifetime=view;
        view.reset();
        check(ring.defer_physical_write(p,span,key,next,writer),"M59 install replacement generation");
        check(bridge.scanout(ring,src)==next&&lifetime.expired(),"M59 retire cache-only projected channel generation");
    }
    for(unsigned from=0;from<4;++from)for(bool rb:{false,true})
        for(unsigned to=0;to<4;++to)for(unsigned swizzle:{0x688u,0x60au,0xa20u,0x900u,0x053u}){
            auto src=fetch(p,w,h,from,rb),dst=fetch(p,w,h,to,false);dst.swizzle=swizzle;
            auto key=resolve_projection_key(src);
            check(ring.defer_physical_write(p,span,key,a,writer),"install view differential");
            auto before=ring.deferred_stats();
            mem.check_read(guest,span,4);mem.check_write(guest,span,4);
            auto view=bridge.scanout(ring,dst);
            check(ring.deferred_stats().materialized==before.materialized,"metadata checks and channel view do not pack");
            auto expected=read_texture(ring,dst);
            check(view->pixels()==expected.rgba,"composed channel/endian view parity");
            auto after=ring.deferred_stats();
            check(after.reads==before.reads+1&&after.materialized_bytes==before.materialized_bytes+span&&after.last_physical==p,"materialization attribution");
        }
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
std::shared_ptr<const Texture> lazy_pattern(unsigned w,unsigned h,unsigned phase,const std::shared_ptr<unsigned>& copies){
    auto source=pattern(w,h,phase);
    auto image=std::make_shared<Texture>();image->width=w;image->height=h;
    image->deferred=std::make_shared<DeferredTexturePixels>(size_t(w)*h,[source,copies]{
        ++*copies;return RenderPixels(source->rgba);
    });
    return image;
}
void physical_color_generations(){
    // Same layout across different depth bindings must retain the exact
    // immutable resource. Replacing an unobserved generation copies zero bytes.
    for(unsigned aa=0;aa<3;++aa){
        const TargetSpec spec{0,512,120,96,24,uint8_t(aa)};
        const size_t n=target_tiles(spec);
        EdramBacking backing;
        const uint32_t padding=0x12345678u;
        // Seed a physical padding word that the image does not cover.
        const auto pad=(n-1)*EdramBacking::tile_words+EdramBacking::tile_words-1;
        backing.write(pad,padding,0xffffffffu,0);
        auto copies=std::make_shared<unsigned>(0);
        auto gen=lazy_pattern(spec.width,spec.height,1,copies);
        check(backing.publish_color(spec,gen)&&*copies==0,"physical color publish does not observe GPU");
        auto same=spec;same.depth_base=768;
        check(backing.prepare_color(same)==gen&&*copies==0,"physical rebind retains immutable resource");
        auto second=lazy_pattern(spec.width,spec.height,2,copies);
        check(backing.publish_color(same,second)&&backing.projected_count()==1&&*copies==0,"same layout supersedes unobserved generation");
        check(backing.read(pad,0)==padding&&*copies==0,"projection leaves pitch padding untouched");
        check(!backing.uniform_tiles(0,n,0)&&backing.has_tiles(0,n),"projected tiles are not falsely uniform or virgin");
        auto expected=pattern(spec.width,spec.height,2);
        for(unsigned y:{0u,7u,23u})for(unsigned x:{0u,39u,79u,95u})for(unsigned sample=0;sample<(1u<<aa);++sample)
            check(backing.read(edram_sample_address(spec,false,x,y,sample),0)==expected->rgba[y*spec.width+x],"physical projected sample identity");
        check(*copies==1,"actual CPU physical read copies once");
        backing.materialize_range(0,n);
        check(backing.projected_count()==0&&backing.projection_materializations()==1&&*copies==1,"bulk tile materialization reuses CPU copy");
        for(unsigned y=0;y<spec.height;++y)for(unsigned x=0;x<spec.width;++x)for(unsigned sample=0;sample<(1u<<aa);++sample)
            if(backing.read(edram_sample_address(spec,false,x,y,sample),0)!=expected->rgba[y*spec.width+x])
                throw std::runtime_error("bulk projection physical differential");
        check(backing.read(pad,0)==padding,"materialization preserves padding");
    }
    const TargetSpec t{0,256,80,80,32,0};
    auto copies=std::make_shared<unsigned>(0);
    EdramBacking backing;
    auto old=lazy_pattern(t.width,t.height,3,copies);
    check(backing.publish_color(t,old),"native journal starts");
    auto other=t;other.color_base=512;other.depth_base=0;
    check(!backing.prepare_color(other)&&*copies==0&&backing.projected_count()==1,"color-to-depth binding does not observe data");
    backing.materialize_range(other.depth_base,target_tiles(other));
    check(*copies==1&&backing.projected_count()==0,"actual depth observation expands physical archive");
    auto expected=pattern(t.width,t.height,3);
    check(backing.read(0,0)==expected->rgba[0],"aliased depth can observe exact raw color word");
    auto fresh=lazy_pattern(t.width,t.height,4,copies);
    check(backing.publish_color(t,fresh),"reinstall color");
    const auto address=edram_sample_address(t,false,4,5);
    backing.write(address,0xab000000u,0xff000000u,0);
    auto fresh_expected=pattern(t.width,t.height,4);
    check(backing.read(address,0)==((fresh_expected->rgba[5*t.width+4]&0xffffffu)|0xab000000u)&&*copies==2,"masked physical overwrite materializes old channels");
    // Budget pressure evicts only the oldest generation.
    auto budget_copies=std::make_shared<unsigned>(0);
    EdramBacking bounded;
    for(unsigned i=0;i<5;++i){
        TargetSpec spec{16*i,1024,80,80,32,0};
        check(bounded.publish_color(spec,lazy_pattern(80,32,i,budget_copies)),"bounded color generation insert");
    }
    check(bounded.projected_count()==4&&*budget_copies==1,"bounded physical-color archive");
    EdramBacking retry;
    auto fail=std::make_shared<Texture>();fail->width=t.width;fail->height=t.height;
    fail->deferred=std::make_shared<DeferredTexturePixels>(size_t(t.width)*t.height,[attempt=0u,t]() mutable ->RenderPixels{
        if(!attempt++)throw std::bad_alloc();
        return RenderPixels(size_t(t.width)*t.height,0xff654321u);
    });
    check(retry.publish_color(t,fail),"retry fixture");
    bool threw=false;try{retry.materialize_range(0,target_tiles(t));}catch(const std::bad_alloc&){threw=true;}
    check(threw&&retry.projected_count()==1&&!fail->cpu_resident(),"failed archive retains generation");
    retry.materialize_range(0,target_tiles(t));check(retry.read(0,0)==0xff654321&&retry.projected_count()==0,"archive retry exact");
}
void masked_native_projection(){
    const TargetSpec t{0,512,80,80,16,2};
    EdramBacking backing;
    auto copies=std::make_shared<unsigned>(0);
    const auto pixel=uint32_t(12*t.width+9);
    for(unsigned sample=0;sample<4;++sample)
        backing.write(edram_sample_address(t,false,9,12,sample),0xff112200u+sample,~0u,0);
    std::vector<uint8_t> masks(size_t(t.width)*t.height,0);
    masks[pixel]=2; // update green only; old per-sample R stays distinct
    auto a=lazy_pattern(t.width,t.height,1,copies),b=lazy_pattern(t.width,t.height,2,copies);
    check(backing.publish_color(t,a,masks)&&*copies==0,"masked archive lazy");
    bool full=true;
    check(backing.prepare_color(t,&full)==a&&!full&&*copies==0,"partial sample-zero seed remains native");
    check(!backing.prepare_color(t),"partial is not all-sample seed");
    check(backing.publish_color(t,b,masks)&&*copies==0,"same mask replaces producer without reading old surface");
    auto want=pattern(t.width,t.height,2)->rgba[pixel];
    for(unsigned sample=0;sample<4;++sample)
        check(backing.read(edram_sample_address(t,false,9,12,sample),0)==
              (((0xff112200u+sample)&~0xff00u)|(want&0xff00u)),"masked read retains sample-specific channels");
    check(*copies==1,"one native observation for four samples");
    backing.materialize_range(t.color_base,target_tiles(t));
    for(unsigned sample=0;sample<4;++sample)
        check(backing.read(edram_sample_address(t,false,9,12,sample),0)==
              (((0xff112200u+sample)&~0xff00u)|(want&0xff00u)),"masked materialization parity");
    // A superseting full generation can erase a previously unobserved mask.
    auto c=lazy_pattern(t.width,t.height,3,copies);
    check(backing.publish_color(t,c,masks),"mask reinstall");
    auto d=lazy_pattern(t.width,t.height,4,copies);
    check(backing.publish_color(t,d)&&*copies==1,"full overwrite retires masked native source");
}
void tile_ownership(){
    const TargetSpec msaa{0,1024,80,80,32,2};
    // 4x 80x32 and 1x 160x64 cover identical physical words.
    const TargetSpec flat{0,1024,160,160,64,0};
    const TargetSpec half{0,1024,160,80,64,0};
    auto copies=std::make_shared<unsigned>(0);EdramBacking backing;
    auto old=lazy_pattern(msaa.width,msaa.height,31,copies);
    check(backing.publish_color(msaa,old),"tile ownership publish");
    auto replacement=lazy_pattern(flat.width,flat.height,32,copies);
    check(backing.publish_color(flat,replacement)&&*copies==0&&backing.projected_count()==1,
          "same physical lanes with different sample layout supersede without readback");
    auto next=lazy_pattern(half.width,half.height,33,copies);
    check(backing.publish_color(half,next)&&*copies==0&&backing.projected_count()==2,
          "partial plane replacement retains untouched tiles");
    auto eax=pattern(flat.width,flat.height,32),ebx=pattern(half.width,half.height,33);
    check(backing.read(edram_sample_address(flat,false,100,3),0)==eax->rgba[3*flat.width+100],"untouched tile remains old producer");
    check(backing.read(edram_sample_address(flat,false,20,3),0)==ebx->rgba[3*half.width+20],"superseded tile reads newest producer");
    check(*copies==2,"actual reads observe both retained images once");
    backing.fill_run(0,EdramBacking::tile_words,0xdeadbeef);
    check(backing.read(0,0)==0xdeadbeef&&backing.projected_count()==2,"uniform overwrite retires only individual tile");
    const TargetSpec edge{0,1024,160,60,64,0};
    auto ecx=pattern(edge.width,edge.height,34);
    check(backing.publish_color(edge,ecx),"partial edge installation");
    check(backing.read(edram_sample_address(flat,false,79,17),0)==ebx->rgba[17*half.width+79],"partial edge preserves old padding");
    check(backing.read(edram_sample_address(flat,false,59,17),0)==ecx->rgba[17*edge.width+59],"partial edge publishes new lane");
    // A bind and complete opaque clear on a changed sample grid must
    // avoid any observation of the previous nonuniform color generation.
    ReferenceTargetRenderer shadow(true);
    auto unobserved=std::make_shared<unsigned>(0);
    shadow.restore_edram_target(msaa);shadow.mark_full_native_color(msaa);
    check(shadow.discard_native_color(msaa,lazy_pattern(msaa.width,msaa.height,1,unobserved)),"lazy alias archive");
    shadow.restore_edram_target(flat);
    check(*unobserved==0&&shadow.backing_color_restores()==0,"mismatched bind lazy");
    shadow.clear_region(flat,{0,0,flat.width,flat.height},0xff112233,{});
    shadow.discard(flat);
    check(*unobserved==0&&shadow.backing_projections()==0&&shadow.backing_projection_tiles_retired()==target_tiles(flat),
          "complete color clear retires projected tiles without copying");
    shadow.restore_edram_target(flat);
    check(shadow.snapshot(flat).rgba==RenderPixels(flat.width*flat.height,0xff112233),"overwrite restored exactly");
    // Color->depth alias with full depth/stencil rewrite is equally lazy.
    ReferenceTargetRenderer depth(true);
    depth.restore_edram_target(flat);
    check(depth.discard_native_color(flat,lazy_pattern(flat.width,flat.height,1,unobserved)),"depth alias source");
    const TargetSpec alias{1024,0,160,160,64,0};
    depth.restore_edram_target(alias);
    depth.clear_depth(alias,.25f,19);depth.discard(alias);
    check(*unobserved==0&&depth.backing_depth_restores()==0&&depth.backing_projections()==0,"full depth clear retires prior aliased color tiles");
    depth.restore_edram_target(alias);
    check(depth.resolve_samples(alias,0,true)->pixels().front()==0x40000013,"aliased depth clear exact word");
}
void native_archive_roundtrip(){
    const TargetSpec spec{0,128,96,96,32,0},changed_depth{0,256,96,96,32,0};
    ReferenceTargetRenderer eager(true),native(true);
    auto clear=clear_frame(0xff02468a);
    eager.submit(spec,clear,false);native.submit(spec,clear,false);
    auto copies=std::make_shared<unsigned>(0);auto image=lazy_pattern(spec.width,spec.height,8,copies);
    auto original=pattern(spec.width,spec.height,8);
    eager.adopt_native_color(spec,*original);
    eager.discard(spec);
    check(native.discard_native_color(spec,image)&&*copies==0,"hybrid archive avoids handoff");
    // Rebind unchanged color but different depth tiles, then perform a
    // depth-only clear. Neither operation should transfer color.
    eager.restore_edram_target(changed_depth);native.restore_edram_target(changed_depth);
    check(native.capture(changed_depth)==image&&*copies==0,"native restore returns same immutable source");
    eager.clear_depth(changed_depth,.25f,7);native.clear_depth(changed_depth,.25f,7);
    check(native.capture(changed_depth)==image&&*copies==0,"depth-only clear retains lazy color");
    eager.discard(changed_depth);native.discard(changed_depth);
    check(native.backing_projections()==1&&*copies==0,"depth-only discard retains physical generation");
    eager.restore_edram_target(spec);native.restore_edram_target(spec);
    check(native.capture(spec)==image&&*copies==0,"second rebind still retains native source");
    // Partial CPU clear is a real observation and must preserve every
    // untouched pixel and old MSAA padding. Full color reset avoids it.
    eager.clear_region(spec,{2,3,18,19},0xffcc7722,{});
    native.clear_region(spec,{2,3,18,19},0xffcc7722,{});
    check(native.snapshot(spec).rgba==eager.snapshot(spec).rgba&&*copies==1,"partial CPU write restores prior pixels exactly");
    eager.discard(spec);native.discard(spec);
    eager.restore_edram_target(spec);native.restore_edram_target(spec);
    check(native.snapshot(spec).rgba==eager.snapshot(spec).rgba,"physical archive after partial mutation");
    // A projected image aliased as depth must use the Xenos half swap and
    // preserve all raw bytes. Compare the reference implementation.
    const TargetSpec alias{512,0,96,96,32,0};
    eager.discard(spec);native.discard(spec);
    eager.restore_edram_target(alias);native.restore_edram_target(alias);
    check(native.resolve_samples(alias,0,true)->rgba==eager.resolve_samples(alias,0,true)->rgba,"aliased depth resolve parity");
    // 4x partial targets now publish a masked physical projection.
    const TargetSpec msaa{0,512,80,80,16,2};
    ReferenceTargetRenderer samples(true);
    samples.restore_edram_target(msaa);
    check(samples.can_archive_native_color(msaa),"partial MSAA can publish masked projection");
    samples.mark_full_native_color(msaa);
    check(samples.can_archive_native_color(msaa),"full MSAA lane proof");
    auto ms=lazy_pattern(80,16,3,copies);
    check(samples.discard_native_color(msaa,ms),"MSAA full-plane archive");
    samples.restore_edram_target(msaa);
    check(samples.resolve_samples(msaa,3,false)==ms,"all physical sample lanes restored");
}
void bench_archive(){
    constexpr unsigned iterations=40,w=640,h=480;
    const TargetSpec a{0,256,w,w,h,0},b{0,1024,w,w,h,0};
    auto original=pattern(w,h,7);
    auto start=std::chrono::steady_clock::now();
    ReferenceTargetRenderer eager(true);
    for(unsigned i=0;i<iterations;++i){
        const auto spec=i&1?b:a;
        eager.restore_edram_target(spec);
        eager.adopt_native_color(spec,*original);
        eager.discard(spec);
    }
    auto eager_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
    auto copies=std::make_shared<unsigned>(0);
    ReferenceTargetRenderer native(true);
    start=std::chrono::steady_clock::now();
    for(unsigned i=0;i<iterations;++i){
        const auto spec=i&1?b:a;
        native.restore_edram_target(spec);
        auto image=std::make_shared<Texture>();image->width=w;image->height=h;
        image->deferred=std::make_shared<DeferredTexturePixels>(size_t(w)*h,[original,copies]{
            ++*copies;return RenderPixels(original->rgba);
        });
        check(native.discard_native_color(spec,image),"benchmark native archive");
    }
    auto native_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
    check(*copies==0&&native.backing_projection_replacements()==iterations-1,"archive benchmark avoided every color observation");
    eager.restore_edram_target(a);native.restore_edram_target(a);
    check(eager.snapshot(a).rgba==native.snapshot(a).rgba&&*copies==1,"archive benchmark final parity");
    std::cout<<"EDRAM archive/rebind "<<iterations<<" x "<<w<<"x"<<h
             <<": eager_us="<<eager_us<<" projected_us="<<native_us<<" bytes_not_copied="<<uint64_t(iterations)*w*h*4
             <<" replacements="<<native.backing_projection_replacements()<<" final_decode=exact\n";
}
void physical_grid_views(){
    auto spec=[](unsigned aa){return TargetSpec{0,1024,640u>>(aa==2),640u>>(aa==2),480u>>(aa!=0),uint8_t(aa)};};
    for(unsigned a=0;a<3;++a)for(unsigned b=0;b<3;++b)if(a!=b){
        const auto src=spec(a),dst=spec(b);
        EdramBacking backing;auto copies=std::make_shared<unsigned>(0);
        auto image=lazy_pattern(src.width,src.height,17,copies);
        check(backing.publish_color(src,image),"grid publish");
        bool full=false;auto view=backing.prepare_color(dst,&full);
        check(view&&view->deferred&&view->deferred->physical_view()&&!view->cpu_resident()&&*copies==0,"grid change is lazy");
        const auto g=*view->deferred->physical_view();
        check(full==(g.dest_x<=g.source_x&&g.dest_y<=g.source_y),"all sample classification");
        check(backing.projection_grid_hits()==1,"grid projection accounting");
        // Construct independent address -> pixel mapping from physical addresses.
        std::vector<uint32_t> physical(size_t(target_tiles(src))*EdramBacking::tile_words);
        auto expected=pattern(src.width,src.height,17);
        for(unsigned y=0;y<src.height;++y)for(unsigned x=0;x<src.width;++x)
            for(unsigned n=0;n<(1u<<a);++n)physical[edram_sample_address(src,false,x,y,n)]=expected->rgba[size_t(y)*src.width+x];
        auto u=physical_grid_uv(dst.width,src.width,g.dest_x,g.source_x);
        auto v=physical_grid_uv(dst.height,src.height,g.dest_y,g.source_y);
        const auto& actual=view->pixels();
        for(unsigned y=0;y<dst.height;++y)for(unsigned x=0;x<dst.width;++x){
            auto ux=unsigned(std::clamp((u[0]+(u[1]-u[0])*(x+.5f)/dst.width)*src.width,0.f,float(src.width-1)));
            auto vy=unsigned(std::clamp((v[0]+(v[1]-v[0])*(y+.5f)/dst.height)*src.height,0.f,float(src.height-1)));
            auto want=physical[edram_sample_address(dst,false,x,y)];
            if(actual[size_t(y)*dst.width+x]!=want||expected->rgba[size_t(vy)*src.width+ux]!=want)
                throw std::runtime_error("physical address/UV grid parity");
        }
        check(*copies==1,"CPU observation alone materializes grid");
        auto fresh=lazy_pattern(src.width,src.height,21,copies);
        check(backing.publish_color(src,fresh),"next native producer");
        auto unobserved=backing.prepare_color(dst,&full);
        check(unobserved&&*copies==1,"next grid remains lazy");
        check(backing.publish_color(dst,pattern(dst.width,dst.height,22))&&*copies==1,"replacement does not observe old grid");
        EdramBacking partial;
        check(partial.publish_color(src,expected,std::vector<uint8_t>(size_t(src.width)*src.height,2)),"masked source");
        check(!partial.prepare_color(dst,&full),"unsafe masked changed grid rejected");
        auto wrong=dst;wrong.color_base=1;check(!backing.prepare_color(wrong,&full),"different physical base rejected");
    }
    std::puts("M58 six physical-grid transitions: 640x480 footprint, exact independent address and point UV parity");
}
void bench_changed_grid(){
    constexpr unsigned iterations=80;
    const TargetSpec msaa{0,1500,320,320,240,2},flat{0,1500,640,640,480,0};
    auto small=pattern(msaa.width,msaa.height,5),large=pattern(flat.width,flat.height,6);
    auto run=[&](bool force_observation){
        EdramBacking backing;auto copies=std::make_shared<unsigned>(0);
        const auto start=std::chrono::steady_clock::now();
        for(unsigned i=0;i<iterations;++i){
            const auto spec=i&1?flat:msaa;auto original=i&1?large:small;
            auto image=std::make_shared<Texture>();image->width=spec.width;image->height=spec.height;
            image->deferred=std::make_shared<DeferredTexturePixels>(original->pixel_count(),[original,copies]{
                ++*copies;return RenderPixels(original->rgba);
            });
            if(force_observation)backing.materialize_range(0,target_tiles(flat));
            check(backing.publish_color(spec,image),"changed-grid benchmark publish");
        }
        const auto us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
        check(*copies==(force_observation?iterations-1:0),"changed-grid observed only explicitly");
        check(backing.read(edram_sample_address(flat,false,123,137),0)==large->rgba[137*flat.width+123],"changed-grid final lane");
        return std::pair{us,backing.projection_tiles_retired()};
    };
    auto eager=run(true),lazy=run(false);
    std::cout<<"EDRAM changing 4x320x240 / 1x640x480 grid "<<iterations
             <<": force_expand_us="<<eager.first<<" tile_supersede_us="<<lazy.first
             <<" retired_tiles="<<lazy.second<<" final_decode=exact\n";
}
void bench_ingest(const char* screenshot){
    constexpr unsigned w=640,h=480,n=40;
    GuestMemory mem(8*1024*1024);PhysicalArena arena(mem);GpuRing ring(mem,arena);
    auto address=arena.allocate(2*1024*1024,0x20000004,0,0x1fffffff,4096);
    check(address!=0,"M59 ingest arena");
    const auto physical=arena.physical_address(address);
    certify_compact_profiles((1u<<unsigned(CompactProfile::count))-1);
    for(auto fmt:{TextureFormat::r8,TextureFormat::rg8,TextureFormat::bc1,TextureFormat::bc2,TextureFormat::bc3}){
        TextureFetch f{};f.physical=physical;f.width=w;f.height=h;f.pitch=w;f.tiled=true;f.endian=2;f.format=fmt;
        f.swizzle=fmt==TextureFormat::rg8?0xb08u:0x688u;
        const auto span=texture_extent(f);auto* raw=ring.physical_write(physical,span);
        std::memset(raw,0,span);
        auto unit=texture_unit(fmt);auto bw=fmt>=TextureFormat::bc1?4u:1u;
        if(bw==1){
            for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x){
                auto at=xenos_tiled_offset(x,y,w,unit);
                unsigned color=(x*191/w+y*63/h+((x/32+y/32)%2)*19)&255;
                raw[at^3]=uint8_t(color);
                if(unit==2)raw[(at+1)^3]=uint8_t((y*191/h+x*63/w)&255);
            }
        }else for(unsigned k=0;k<span;++k)raw[k]=uint8_t(k*13+k/11*7);
        uint64_t slow=0,fast=0;size_t packed=0;
        std::shared_ptr<const Texture> lazy;
        Texture eager;
        for(unsigned i=0;i<n;++i){
            raw[0]=uint8_t(i*19);
            auto start=std::chrono::steady_clock::now();
            eager=read_texture(ring,f);
            auto stop=std::chrono::steady_clock::now();
            slow+=std::chrono::duration_cast<std::chrono::microseconds>(stop-start).count();
            start=std::chrono::steady_clock::now();
            lazy=read_texture_for_gpu(ring,f);auto payload=compact_texture(*lazy);
            stop=std::chrono::steady_clock::now();
            fast+=std::chrono::duration_cast<std::chrono::microseconds>(stop-start).count();
            check(payload&&!lazy->cpu_resident(),"M59 unexpanded GPU payload");
            packed=payload->bytes.size();
        }
        check(eager.rgba==lazy->pixels(),"M59 exact fallback from compact ingestion");
        std::cout<<"M59 INGEST fmt="<<unsigned(fmt)<<" "<<w<<"x"<<h<<" host_eager_total_us="<<slow
            <<" compact_total_us="<<fast<<" iterations="<<n<<" rgba_bytes="<<w*h*4<<" compact_bytes="<<packed<<" parity=exact\n";
        if(screenshot&&fmt==TextureFormat::rg8){
            auto file=std::string(screenshot)+".m59-ingest.ppm";
            std::ofstream out(file,std::ios::binary);out<<"P6\n"<<w*2<<" "<<h<<"\n255\n";
            for(unsigned y=0;y<h;++y)for(unsigned p=0;p<2;++p)for(unsigned x=0;x<w;++x){
                const auto c=(p?lazy->pixels():eager.rgba)[size_t(y)*w+x];
                const char rgb[]={char(c),char(c>>8),char(c>>16)};out.write(rgb,3);
            }
            check(bool(out),"M59 compact comparison image");
            constexpr unsigned dw=480,dh=272;
            RenderPixels expected(dw*dh),actual(dw*dh);
            auto view=channel_texture_view(lazy,0x60a);
            scanout_point(*view,expected.data(),dw,dh,dw);
            scanout_point_swizzled(eager.rgba.data(),w,h,w,actual.data(),dw,dh,dw,0x60a);
            check(expected==actual,"M59 fused scanout exact at 480x272");
            std::ofstream screen(std::string(screenshot)+".m59-scanout.ppm",std::ios::binary);
            screen<<"P6\n"<<dw*2<<" "<<dh<<"\n255\n";
            for(unsigned y=0;y<dh;++y)for(unsigned p=0;p<2;++p)for(unsigned x=0;x<dw;++x){
                const auto c=(p?actual:expected)[size_t(y)*dw+x];
                const char rgb[]={char(c),char(c>>8),char(c>>16)};screen.write(rgb,3);
            }
            check(bool(screen),"M59 scanout comparison image");
        }
    }
    certify_compact_profiles(0);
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
int main(int argc,char** argv){aliases();alternate_views();native_generation();bounds();depth_journal();physical_color_generations();masked_native_projection();tile_ownership();native_archive_roundtrip();bench_archive();physical_grid_views();bench_changed_grid();bench_ingest(argc>1?argv[1]:nullptr);bench(argc>1?argv[1]:nullptr);std::cout<<checks<<" deferred physical/EDRAM checks passed\n";}
