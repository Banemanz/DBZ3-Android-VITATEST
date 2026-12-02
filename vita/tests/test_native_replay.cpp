#include "vita_recomp/native_replay.hpp"
#include "vita_recomp/d3d_blocker.hpp"
#include "vita_recomp/d3d_kickoff.hpp"
#include <iostream>
#include <fstream>
#include <stdexcept>
#include <atomic>
#include <cfenv>
using namespace vita_recomp;
using namespace vita_recomp::render;
namespace {
unsigned count=0;
void check(bool b,const char* why){++count;if(!b)throw std::runtime_error(why);}
void blocker(){
    constexpr uint32_t dev=0x20000000, a=dev+0x4000, pcr=dev+0x5000, thread=dev+0x6000, completion=dev+0x7000;
    GuestMemory m(65536);check(m.commit(dev,0x8000),"memory");
    auto put=[&](uint32_t addr,uint32_t val){m.store<uint32_t>(addr,val);};
    put(a,dev);put(dev+11024,completion);put(pcr+256,thread);
    put(completion,11);put(thread+88,100);put(thread+332,9);put(dev+11016,8);
    check(fast_d3d_blocker(m,a,pcr,50)==1,"new tag");
    check(m.load<uint32_t>(a+8)==11&&m.load<uint32_t>(a+12)==100,"new tag resets time");
    put(thread+88,149);check(fast_d3d_blocker(m,a,pcr,50)==1,"pending");
    check(m.load<uint32_t>(a+12)==100,"stationary clock");
    put(thread+88,150);check(!fast_d3d_blocker(m,a,pcr,50),"timeout falls back");
    check(m.load<uint32_t>(a+12)==100,"fallback unmodified");
    put(dev+11016,9);put(dev+11148,1);
    check(fast_d3d_blocker(m,a,pcr,50)==1&&m.load<uint32_t>(a+12)==150,"owner refresh");
    put(dev+11148,0);put(a+12,0xfffffff0);put(thread+88,0x10);
    check(fast_d3d_blocker(m,a,pcr,33)==1&&!fast_d3d_blocker(m,a,pcr,32),"unsigned wrap");
    auto s=read_d3d_blocker(m,a);
    put(completion+4,7);check(!(s==read_d3d_blocker(m,a)),"segment event");
    s=read_d3d_blocker(m,a);put(completion+60,12);check(!(s==read_d3d_blocker(m,a)),"ring event");
    s=read_d3d_blocker(m,a);put(a+20,10);check(!(s==read_d3d_blocker(m,a)),"started event");
    m.store<uint8_t>(dev+11069,2);check(fast_d3d_blocker(m,a,0,50)==0,"disabled needs no thread");
    m.store<uint8_t>(dev+11069,0);
    bool fault=false;try{fast_d3d_blocker(m,a,0xffffff00,50);}catch(const Fault&){fault=true;}
    check(fault,"wrapped PCR rejected");
}
void kickoff(){
    constexpr uint32_t d=0x30000000,ctx=d+0x10000,ring=d+0x20000,command=d+0x30000;
    GuestMemory m(512*1024);check(m.commit(d,0x40000),"kickoff memory");
    auto put=[&](uint32_t a,uint32_t v){m.store<uint32_t>(a,v);};
    auto get=[&](uint32_t a){return m.load<uint32_t>(a);};
    m.store<uint8_t>(d+11068,0x80);m.store<uint8_t>(d+11069,0);
    put(d+13920,ctx);put(ctx+152,0);put(d+13940,ring);put(d+13944,ring+0x1000);
    for(unsigned n=0;n<256;++n){
        uint32_t start=command+(n%32)*32u, words=1+n%56u,end=start+words*4u, aligned=(end+31u)&~31u;
        put(d+48,end-4);put(d+56,command+0x1000);put(d+15332,start);put(d+13940,ring);
        auto result=fast_d3d_kickoff(m,d);
        uint32_t addr=(start&0x1fffffffu)+(((start>>20)+512u)&0x1000u);
        check(result==aligned-4&&get(d+48)==aligned-4&&get(d+15332)==aligned&&
              get(ring)==(0x81000000u|words)&&get(ring+4)==addr&&get(d+13940)==ring+8,"recording kickoff writes");
    }
    put(d+48,command+31*4);put(d+15332,command);put(d+56,command+32);
    check(!fast_d3d_kickoff(m,d)&&get(d+48)==command+31*4&&get(d+15332)==command,"rollover fallback unchanged");
    put(d+56,command+0x1000);put(d+13940,ring+0xffc);
    check(!fast_d3d_kickoff(m,d)&&get(d+13940)==ring+0xffc&&get(d+15332)==command,"packet capacity fallback unchanged");
    m.store<uint8_t>(d+11069,0x20);check(fast_d3d_kickoff(m,d)==command+124&&get(d+13940)==ring+0xffc,"disabled recording advances frontier without packet");
    m.store<uint8_t>(d+11068,0);check(!fast_d3d_kickoff(m,d),"unsupported mode");
    for(unsigned mask=0;mask<16;++mask){
        m.store<uint8_t>(d+11068,(mask&1)?0x80:0);
        put(d+13600,(mask&2)?1:0);
        m.store<uint64_t>(d+12248,(mask&4)?0:0xffffffffull);
        m.store<uint8_t>(d+11070,(mask&8)?4:0);
        put(d+12256,0);
        auto expected=(mask&1)?KickoffPrelude::recording:(mask&2)?KickoffPrelude::frontier:
            (mask&12)?KickoffPrelude::dirty:KickoffPrelude::clean;
        check(kickoff_prelude(m,d)==expected,"ordinary kickoff predicate parity");
    }
    m.store<uint8_t>(d+11068,0);put(d+13600,0);m.store<uint64_t>(d+12248,0xffffffffull);m.store<uint8_t>(d+11070,0);
    put(d+12256,1);check(kickoff_prelude(m,d)==KickoffPrelude::dirty,"dirty configuration preserved");put(d+12256,0);
    struct Reg{union {uint64_t u64=0;uint32_t u32;};};
    struct Context{Reg r1,r3,r4,r5,r6,r7,r8,r9,r12,r30,r31;uint64_t lr=0;};
    struct Fixture {
        GuestMemory& memory;unsigned submits=0,waits=0,configs=0,allocs=0,packets=0;
        bool lookup(uint32_t a){return a==0x822321B0u||a==0x82231110u||a==0x82231850u||a==0x82231328u||a==0x82231FB0u;}
        void call(uint32_t a,Context& c){
            if(a==0x822321B0u){
                check(c.lr==0x82232588u&&c.r1.u32==d+0x3f000-112&&c.r31.u32==d&&c.r3.u32==d,"guest-compatible submit frame");
                ++submits;memory.store<uint32_t>(d+48,0xabcdef00);
            }else if(a==0x82231850u){
                check(c.lr==0x82232540u&&c.r4.u32==c.r1.u32+84&&c.r5.u32==c.r1.u32+80,"configuration helper ABI");
                memory.store<uint32_t>(c.r4.u32,0x12340000);memory.store<uint32_t>(c.r5.u32,6);++configs;
            }else if(a==0x82231328u){
                check(c.lr==0x8223255Cu&&c.r4.u32==4&&c.r5.u32==4,"allocation ABI");c.r3.u64=command;++allocs;
            }else if(a==0x82231FB0u){
                check(c.lr==0x82232580u&&c.r3.u32==d&&c.r4.u32==command&&c.r5.u32==0x12340000&&c.r6.u32==6&&c.r7.u32==0&&c.r8.u32==d+13760&&c.r9.u32==0,"configuration packet submit ABI");++packets;
            }else{
                check(c.lr==0x822325CCu&&c.r4.u32==42&&c.r5.u64==0&&c.r6.u64==0&&c.r7.u64==0,"optional fence args");
                ++waits;
            }
        }
    } fixture{m};
    check(m.commit(0x8251d000,4096),"SDK control page");
    put(d+15332,0); // force the original submit helper in this ABI fixture
    for(unsigned test=0;test<4;++test){
        put(d+13600,(test&1)?1:0);m.store<uint8_t>(d+11069,0);put(0x8251dd88,(test&2)?1:0);put(d+11036,44);
        Context c;c.r1.u64=d+0x3f000;c.r3.u64=d;c.r30.u64=0x1111222233334444ull;c.r31.u64=0xaaaabbbbccccddddull;c.lr=0x12345678;
        check(native_clean_kickoff(fixture,c),"native ordinary kickoff admitted");
        check(c.r1.u64==d+0x3f000&&c.r30.u64==0x1111222233334444ull&&c.r31.u64==0xaaaabbbbccccddddull&&
            c.lr==0x12345678&&c.r3.u32==0xabcdef00,"guest caller frame restored");
        check(bool(m.load<uint8_t>(d+11069)&2)==bool(test&2),"wait state");
    }
    check(fixture.submits==4&&fixture.waits==2,"real submit and wait callback counts");
    put(d+13600,0);put(d+12256,1);put(0x8251dd88,0);
    Context dirty;dirty.r1.u64=d+0x3f000;dirty.r3.u64=d;dirty.r30.u64=0x11223344;dirty.lr=0x65432100;
    check(native_clean_kickoff(fixture,dirty)&&fixture.configs==1&&fixture.allocs==1&&fixture.packets==1&&fixture.submits==5,"dirty kickoff real helpers");
    check(dirty.r1.u64==d+0x3f000&&dirty.lr==0x65432100&&dirty.r30.u64==0x11223344&&dirty.r3.u32==0xabcdef00,"dirty caller frame restored");
    put(d+13600,1);
    for(unsigned state:{0u,0x20u})for(unsigned words=0;words<256;++words){
        m.store<uint8_t>(d+11069,state);put(d+15332,command);put(d+48,command+words*4-4);put(d+56,command+0x1000);
        put(d+13772,ring);put(d+13776,ring+0x1000);put(ring,0xdeadbeef);put(ring+4,0xcafebabe);
        check(fast_d3d_frontier_submit(m,d),"native deferred recording frontier");
        auto end=(command+words*4+31)&~31u;
        check(get(d+15332)==end&&get(d+48)==end-4,"exact aligned frontier");
        bool emit=words&&!(state&0x20);
        check(get(d+13772)==ring+(emit?8:0)&&get(ring)==(emit?(0x81000000u|words):0xdeadbeef)&&
            get(ring+4)==(emit?((command&0x1fffffffu)+(((command>>20)+512u)&0x1000u)):0xcafebabe),"exact indirect packet");
    }
    put(d+15332,command);put(d+48,command+124);put(d+13772,ring+0xffc);m.store<uint8_t>(d+11069,0);
    check(!fast_d3d_frontier_submit(m,d)&&get(d+13772)==ring+0xffc&&get(d+48)==command+124,"native frontier overflow untouched");
}
void scaled_color(){
    auto src=std::make_shared<const Texture>(3,2,RenderPixels{0xff010203,0x04050607,0x08090a0b,0x0c0d0e0f,0x10111213,0x14151617});
    for(unsigned f:{2u,4u,8u}){
        auto a=point_scaled_texture(src,3*f,2*f),b=point_scaled_texture(src,3*f,2*f);
        NativePassKey ka,kb;ka.texture(a);kb.texture(b);
        check(ka==kb&&!a->cpu_resident()&&!b->cpu_resident(),"lazy scaled exact replay key");
        auto bind=point_scale_binding(b,Filter::point,Address::clamp,Address::clamp);
        check(bind.root==src&&bind.factor==f&&bind.swizzle==0x688,"native point view root");
        auto view=channel_texture_view(b,0x60a);
        bind=point_scale_binding(view,Filter::point,Address::clamp,Address::clamp);
        check(bind.root==src&&bind.factor==f&&bind.swizzle==0x60a,"channel view survives integer scale");
        check(!point_scale_binding(view,Filter::linear,Address::clamp,Address::clamp).root&&
              !point_scale_binding(view,Filter::point,Address::repeat,Address::clamp).root,
              "reject noncertified sampler use");
        for(unsigned i=0;i<4096;++i){
            const uint64_t u=i*101u%4096;
            check((u*(3*f)/4096)/f==u*3/4096,"normalized point coordinate composition");
        }
        // Every final arbitrary extent matches a fused scanout from the root.
        for(unsigned w=1;w<=31;++w)for(unsigned h=1;h<=23;++h){
            RenderPixels left(w*h),right(w*h);
            scanout_point(*a,left.data(),w,h,w);scanout_point(*src,right.data(),w,h,w);
            check(left==right,"integer scale composition");
        }
        check(integer_point_scale(*a,*src),"integer scale admission");
        auto c=point_scaled_texture(src,3*f+1,2*f);NativePassKey kc;kc.texture(c);
        check(!integer_point_scale(*c,*src)&&!(ka==kc),"noninteger scale not fused or aliased");
        check(a->pixels().size()==size_t(3*f)*2*f,"deferred extent");
    }
}
void immutable_copy_and_seed(){
    RenderPixels pixels(64*48);
    for(size_t i=0;i<pixels.size();++i)pixels[i]=0xff000000u|uint32_t(i*0x010f0du);
    auto src=std::make_shared<const Texture>(64,48,pixels);
    for(unsigned fx:{1u,2u,4u})for(unsigned fy:{1u,2u,4u}){
        auto f=texture_frame(src);f.draws[0].filter=Filter::point;
        auto out=native_full_color_copy(f,64*fx,48*fy);
        check(bool(out),"whole plane copy admitted");
        ReferenceSurface ref;reference_submit(f,ref,64*fx,48*fy,false);
        check(out->pixels()==ref.color.rgba,"whole plane lease pixel parity");
    }
    auto f=texture_frame(src);
    auto reject=[&](auto change){auto g=f;change(g);check(!native_full_color_copy(g,64,48),"unsafe copy rejected");};
    reject([](auto& g){g.draws[0].filter=Filter::linear;});
    reject([](auto& g){g.draws[0].depth_write=true;});
    reject([](auto& g){g.draws[0].color_mask=7;});
    reject([](auto& g){g.draws[0].tinted=true;});
    reject([](auto& g){g.draws[0].scissor=Scissor{0,0,32,48};});
    reject([](auto& g){g.vertices[0].u=.25f;});
    reject([](auto& g){g.vertices[0].w=2;});
    auto part=f;part.draws[0].scissor=Scissor{0,0,32,48};
    CpuPassInterner interner;NativePassHistory history;std::optional<NativePassKey> cached;
    unsigned submits=0,hits=0;
    for(unsigned i=0;i<1024;++i){
        // Fresh wrappers and byte buffers; exact restored input content
        // stays unchanged, so the compound pass should settle.
        auto seed=std::make_shared<const Texture>(64,48,pixels);
        auto k=fixed_replay_key(part,64,48,{},seed,&interner);
        check(bool(k),"immutable restored color key");
        if(cached&&*cached==*k)++hits;
        else{++submits;if(history.observe(*k))cached=std::move(k);}
    }
    check(submits==2&&hits==1022&&interner.hits()>=1022,"1024 exact restored draws collapse to two");
    auto changed=pixels;changed[changed.size()/2]^=1;auto diff=std::make_shared<const Texture>(64,48,std::move(changed));
    check(cached&&*cached!=*fixed_replay_key(part,64,48,{},diff,&interner),"interior pixel mutation invalidates restored pass");
    auto view=point_scaled_texture(src,128,96);
    check(interner.canonical(view)==view&&!view->cpu_resident(),"never materialize GPU/deferred input");
    check(!fixed_replay_key(part,64,48,0xff000000,src,&interner),"ambiguous seed rejected");
    auto depth=part;depth.draws[0].depth_write=true;
    check(!fixed_replay_key(depth,64,48,{},src,&interner),"depth writes never elided");
    interner.clear();check(interner.bytes()==0,"bounded canonical storage release");
    std::cout<<"M74 exact restored-pass replay: "<<submits<<" submits / "<<hits<<" reuses across 1024 immutable identical inputs\n";
}
void replay(const char* path){
    auto t=std::make_shared<const Texture>(2,2,RenderPixels{0xff2040b0,0xff10b060,0xffc0b040,0xffd04080});
    NativeGraphPacket p;p.width=128;p.height=128;p.vs={1,2};p.ps={3,4};p.constants={0.f,1.f};
    p.reads.push_back({t,Filter::linear,Address::clamp,Address::clamp});
    auto key=graph_replay_key(p);
    check(key==graph_replay_key(p),"same graph");
    auto changed=[&](auto modify){auto q=p;modify(q);check(!(key==graph_replay_key(q)),"graph mutation");};
    changed([](auto& q){q.ps[0]++;});changed([](auto& q){q.constants[0]=-0.f;});
    changed([](auto& q){q.vertices[0].uv[0]=1;});changed([](auto& q){q.viewport.xo=1;});
    changed([](auto& q){q.reads[0].filter=Filter::point;});changed([](auto& q){q.reads[0].v=Address::repeat;});
    changed([](auto& q){q.reads[0].texture=std::make_shared<const Texture>(*q.reads[0].texture);});
    changed([](auto& q){q.width++;});changed([](auto& q){q.perspective=true;});
    // Identity is based on immutable source and exact transform rather
    // than the transient wrapper address. Never observe deferred pixels.
    {
        auto a=channel_texture_view(t,0x60a),b=channel_texture_view(t,0x60a);
        auto q=p,r=p;q.reads[0].texture=a;r.reads[0].texture=b;
        check(a!=b&&graph_replay_key(q)==graph_replay_key(r)&&!a->cpu_resident()&&!b->cpu_resident(),"canonical channel view");
        r.reads[0].texture=channel_texture_view(t,0xa88);
        check(!(graph_replay_key(q)==graph_replay_key(r)),"channel mapping changes key");
        q.reads[0].source=t;r=q;r.reads[0].texture=b;
        q.reads[0].shader_swizzle=r.reads[0].shader_swizzle=0x60a;
        check(graph_replay_key(q)==graph_replay_key(r),"actual native binding and shader swizzle");
        r.reads[0].shader_swizzle=0xa88;
        check(!(graph_replay_key(q)==graph_replay_key(r)),"actual native swizzle changes key");
        auto grid=[&](PhysicalColorView map){
            auto image=std::make_shared<Texture>();image->width=image->height=1;
            image->deferred=std::make_shared<DeferredTexturePixels>(1,[t]{return RenderPixels{t->pixels()[0]};},t,0x688,map);
            return std::shared_ptr<const Texture>(image);
        };
        q.reads[0].source.reset();r.reads[0].source.reset();
        q.reads[0].shader_swizzle=r.reads[0].shader_swizzle=0x688;
        q.reads[0].texture=grid({0,0,1,1,false});r.reads[0].texture=grid({0,0,1,1,false});
        check(graph_replay_key(q)==graph_replay_key(r)&&!q.reads[0].texture->cpu_resident(),"canonical grid view");
        r.reads[0].texture=grid({0,0,0,1,false});
        check(!(graph_replay_key(q)==graph_replay_key(r)),"grid mapping changes key");
        NativePassHistory history;
        check(!history.observe(graph_replay_key(q)),"first encounter not pinned");
        check(!history.observe(graph_replay_key(r)),"distinct encounter not pinned");
        check(history.observe(graph_replay_key(q))&&history.observe(graph_replay_key(r)),"alternating exact pass admission");
        for(unsigned i=0;i<5;++i){auto changed=q;changed.width+=i+1;check(!history.observe(graph_replay_key(changed)),"bounded candidate history");}
        check(!history.observe(graph_replay_key(q)),"old candidate evicted");
        history.clear();check(!history.observe(graph_replay_key(r)),"pressure clears admission history");
    }
    // Recreate the problematic trace's 480-frame phase at the cache
    // boundary. Distinct wrappers over the same generation must settle
    // after two real submissions; distinct generations must never hit.
    {
        NativePassHistory history;std::optional<NativePassKey> resident;
        unsigned static_submits=0,static_hits=0,dynamic_submits=0,dynamic_admits=0;
        auto q=p;
        for(unsigned i=0;i<480;++i){
            q.reads[0].texture=channel_texture_view(t,0x60a);
            auto k=graph_replay_key(q);
            if(resident&&*resident==k)++static_hits;
            else{++static_submits;if(history.observe(k))resident=std::move(k);}
            check(!q.reads[0].texture->cpu_resident(),"no readback in static admission");
        }
        check(static_submits==2&&static_hits==478,"steady title-like exact replay");
        history.clear();resident.reset();
        for(unsigned i=0;i<480;++i){
            auto generation=std::make_shared<const Texture>(2,2,RenderPixels{0xff000000u|i,0xff203040,0xff506070,0xff8090a0});
            q.reads[0].texture=channel_texture_view(generation,0x60a);
            auto k=graph_replay_key(q);
            check(!resident||!(*resident==k),"novel generation cannot replay");
            ++dynamic_submits;
            if(history.observe(k)){++dynamic_admits;resident=std::move(k);}
        }
        check(dynamic_submits==480&&dynamic_admits==0,"dynamic movie no speculative pins");
        std::cout<<"M69 pass replay model: 480 stable wrappers, "<<static_submits<<" submits, "<<static_hits<<" hits; "<<dynamic_submits<<" changing generations, "<<dynamic_admits<<" admissions\n";
    }
    auto f=texture_frame(t);f.draws[0].depth_write=false;f.draws[0].depth=Depth::always;
    auto a=fixed_replay_key(f,128,128,{});
    check(bool(a),"opaque full overwrite");
    check(a==fixed_replay_key(f,128,128,{}),"fixed identical");
    auto padded=f;
    padded.vertices.insert(padded.vertices.begin(),Vertex{});
    for(auto& i:padded.indices)++i;
    padded.indices.insert(padded.indices.begin(),0);
    padded.draws[0].first++;
    check(a==fixed_replay_key(padded,128,128,{}),"unreferenced geometry and absolute offset independent");
    auto prefix=f;auto depth=prefix.draws[0];depth.color_mask=0;depth.depth_write=true;
    prefix.draws.insert(prefix.draws.begin(),depth);
    check(native_color_independent(prefix,128,128),"colorless prefix before overwrite");
    check(detach_unconditional_depth(prefix),"unconditional depth journal");
    auto strip=prefix;strip.draws.erase(strip.draws.begin());
    ReferenceSurface orig,detached;
    reference_submit(prefix,orig,128,128,false);
    reference_submit(strip,detached,128,128,false);
    check(orig.color.rgba==detached.color.rgba,"detached color parity");
    prefix.draws[1].depth=Depth::less;
    check(!detach_unconditional_depth(prefix)&&!native_color_independent(prefix,128,128),"dependent depth rejects");
    prefix.draws[1].depth=Depth::always;prefix.draws[1].scissor=Scissor{0,0,64,128};
    check(!native_color_independent(prefix,128,128),"partial overwrite rejects");
    auto g=f;g.draws[0].filter=Filter::linear;
    check(a!=fixed_replay_key(g,128,128,{}),"fixed sampler");
    g=f;g.vertices[0].rgba^=0xff;check(a!=fixed_replay_key(g,128,128,{}),"fixed geometry");
    g=f;g.draws[0].scissor=Scissor{0,0,64,128};
    check(!fixed_replay_key(g,128,128,{}),"unknown partial color prohibited");
    auto b=fixed_replay_key(g,128,128,0xff000000);
    check(bool(b)&&b!=fixed_replay_key(g,128,128,0xff101010),"known uniform seed");
    g.draws[0].depth_write=true;check(!fixed_replay_key(g,128,128,0xff000000),"depth write prohibited");
    g=f;g.draws[0].texture_slot=0;check(!fixed_replay_key(g,128,128,{}),"inline texture prohibited");
    // Render independent CPU references for a synthetic same-key replay and changed sampler.
    ReferenceSurface before,after;
    reference_submit(f,before,128,128,false);
    g=f;g.draws[0].filter=Filter::linear;
    reference_submit(g,after,128,128,false);
    check(before.color.rgba!=after.color.rgba,"sampler change changes reference image");
    if(path){
        std::ofstream out(path,std::ios::binary);
        out<<"P6\n384 128\n255\n";
        for(unsigned y=0;y<128;++y)for(unsigned col=0;col<3;++col)for(unsigned x=0;x<128;++x){
            auto c=(col==2?after:before).color.rgba[y*128+x];
            const char rgb[]={char(c),char(c>>8),char(c>>16)};out.write(rgb,3);
        }
    }
    f={};g={};padded={};prefix={};strip={};p.reads.clear();t.reset();
    check(!(key==key),"expired graph texture never hits");
    check(!(a==a),"expired fixed texture never hits");
}
}
void parallel_ranges(){
    for(size_t n:{size_t(0),size_t(1),size_t(2),size_t(3),size_t(127),size_t(1031)}){
        std::vector<std::atomic<unsigned>> seen(n);
        native_parallel_ranges(n,3,[&](size_t first,size_t last){for(size_t i=first;i<last;++i)++seen[i];});
        for(auto& x:seen)check(x==1,"range ownership exactly once");
    }
    int saved=std::fegetround();std::fesetround(FE_DOWNWARD);
    std::atomic<bool> match{true};
    native_parallel_ranges(99,3,[&](size_t,size_t){if(std::fegetround()!=FE_DOWNWARD)match=false;});
    std::fesetround(saved);check(match,"worker fenv parity");
    bool caught=false;try{native_parallel_ranges(99,3,[](size_t,size_t){throw std::runtime_error("worker");});}catch(const std::runtime_error&){caught=true;}
    check(caught,"all workers joined exception");
    constexpr unsigned sw=321,sh=241,sp=324,w=959,h=543,pitch=964;
    std::vector<uint32_t> source(sp*sh),dst(pitch*h,0xdeadbeefu);
    for(size_t i=0;i<source.size();++i)source[i]=uint32_t(i*0xabc723u);
    scanout_point_words(source.data(),sw,sh,sp,dst.data(),w,h,pitch);
    bool exact=true;
    for(unsigned y=0;y<h;++y)for(unsigned x=0;x<pitch;++x){
        const auto expected=x>=w?0xdeadbeefu:source[((2*y+1)*sh/(2*h))*sp+(2*x+1)*sw/(2*w)];
        exact&=dst[y*pitch+x]==expected;
    }
    check(exact,"odd-sized parallel scanout and padding parity");
}
void draw_runs(){
    // Same ordered triangles with overlapping alpha layers, independent
    // reference rendering before and after coalescing.
    constexpr unsigned w=96,h=64;
    Frame f=clear_frame(0xff375178);
    for(unsigned i=0;i<64;++i){
        auto layer=clear_frame(0x40312416u+i*0x00030102u);
        for(auto& v:layer.vertices){v.x=v.x*.58f+float(i%7)*.05f;v.y=v.y*.48f+float(i%5)*.05f;}
        auto d=layer.draws.front();d.first=f.indices.size();d.blend=Blend::alpha;
        for(auto index:layer.indices)f.indices.push_back(uint16_t(index+f.vertices.size()));
        f.vertices.insert(f.vertices.end(),layer.vertices.begin(),layer.vertices.end());f.draws.push_back(d);
    }
    auto runs=native_draw_runs(f,true);
    check(runs.size()==2&&runs[1].count==384,"64 ordered draw calls -> one run");
    Frame merged=f;merged.draws.clear();
    for(const auto& run:runs){auto d=f.draws[run.draw];d.count=run.count;merged.draws.push_back(d);}
    ReferenceSurface before,after;reference_submit(f,before,w,h,false);reference_submit(merged,after,w,h,false);
    check(before.color.rgba==after.color.rgba,"draw-run overlapping color exactness");
    check(native_draw_runs(f,false).size()==f.draws.size(),"disabled GPU gate no merging");
    const auto base=f.draws[1];
    auto reject=[&](Draw d){check(!native_mergeable_draws(base,d),"incompatible draw state rejected");};
    auto d=base;d.depth_write=true;reject(d);d=base;d.depth=Depth::less;reject(d);
    d=base;d.color_mask=7;reject(d);d=base;d.filter=Filter::linear;reject(d);
    d=base;d.texture_slot=1;reject(d);d=base;d.transform[1]=-0.f;reject(d);
    d=base;d.blend=Blend::opaque;reject(d);d=base;d.scissor=Scissor{0,0,w,h};reject(d);
    d=base;d.stencil_front.reference=1;reject(d);d=base;d.viewport=default_viewport(w,h);reject(d);
    d=base;d.texture_poly[3][1]=.5f;reject(d);d=base;d.alpha_test=Depth::greater;reject(d);
    d=base;d.programmable=std::make_shared<ProgrammableDraw>();reject(d);
    Frame long_run;long_run.indices.resize(65538);d=base;d.first=0;d.count=65532;
    long_run.draws.push_back(d);d.first=d.count;d.count=6;long_run.draws.push_back(d);
    check(native_draw_runs(long_run,true).size()==2,"bounded SDK call count");
    long_run.indices.resize(24);d=base;d.first=0;d.count=6;long_run.draws={d};d.first=12;
    long_run.draws.push_back(d);check(native_draw_runs(long_run,true).size()==2,"no merge across disjoint ranges");
    std::cout<<"M76 FIXED DRAW RUNS: 64 adjacent overlapping alpha draws -> 1 run, exact reference pixels and state/range rejection passed\n";
}
int main(int argc,char** argv){blocker();kickoff();scaled_color();immutable_copy_and_seed();parallel_ranges();draw_runs();replay(argc>1?argv[1]:nullptr);std::cout<<count<<" native replay/blocker checks passed\n";}
