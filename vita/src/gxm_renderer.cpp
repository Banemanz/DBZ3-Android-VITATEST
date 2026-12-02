#include "vita_recomp/scanout_mailbox.hpp"
#include "vita_recomp/repeat_cadence.hpp"
#include "vita_recomp/render_core.hpp"
#include "vita_recomp/graphics_device.hpp"
#include "vita_recomp/xenos_draw.hpp"
#include "vita_recomp/edram.hpp"
#include "vita_recomp/native_lower.hpp"
#include "vita_recomp/native_graph.hpp"
#include "vita_recomp/completion_fence.hpp"
#include "vita_recomp/fixed_flight.hpp"
#include "vita_recomp/native_replay.hpp"
#include "vita_recomp/native_residency.hpp"
#include "vita_recomp/native_shaders_generated.hpp"
#include <algorithm>
#include <cmath>
#include <chrono>
#include <psp2/gxm.h>
#include <psp2/display.h>
#include <psp2/ctrl.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <array>
#include <atomic>
#include <limits>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>
extern "C" {
extern const SceGxmProgram color_v_gxp_start,color_f_gxp_start;
extern const SceGxmProgram texture_v_gxp_start,texture_f_gxp_start,texture_tint_f_gxp_start;
}
namespace vita_recomp::render {
namespace {
using PerfClock=std::chrono::steady_clock;
struct PerfTimer {
    uint64_t& accum;
    PerfClock::time_point begin=PerfClock::now();
    ~PerfTimer(){accum+=uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(PerfClock::now()-begin).count());}
};
void check(int code,const char* operation){
    if(code<0){char msg[128];std::snprintf(msg,sizeof(msg),"%s failed: %08x",operation,unsigned(code));throw std::runtime_error(msg);}
}
enum class Map {data,vertex,fragment,cpu};
struct NativeReadbackUnavailable:std::runtime_error{using std::runtime_error::runtime_error;};
struct Block {
    SceUID uid=-1;void* data=nullptr;uint32_t bytes=0,offset=0;Map map=Map::data;bool mapped=false,in_cdram=false;
    Block(uint32_t requested,SceKernelMemBlockType type,Map m,SceGxmMemoryAttribFlags attr,
          bool prefer_cdram=false):map(m){
        // Prefer dedicated GPU RAM for large render surfaces. CDRAM
        // comes in 256 KiB blocks; avoid that overhead for small surfaces.
        // Keep room for scanout and driver work and fall back to uncached
        // user RAM if CDRAM is unavailable or fragmented.
        constexpr uint32_t cdram_align=256*1024,reserve=8*1024*1024;
        if(prefer_cdram&&(m==Map::data||m==Map::cpu)&&requested>=cdram_align){
            SceKernelFreeMemorySizeInfo info{};info.size=sizeof(info);
            const uint32_t rounded=(requested+cdram_align-1)&~(cdram_align-1);
            if(sceKernelGetFreeMemorySize(&info)>=0&&info.size_cdram>0&&
               uint64_t(info.size_cdram)>=uint64_t(rounded)+reserve){
                uid=sceKernelAllocMemBlock("VitaRecompGxm",SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,rounded,nullptr);
                if(uid>=0){bytes=rounded;in_cdram=true;}
            }
        }
        if(uid<0){
            uint32_t align=type==SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW?cdram_align:4096;
            bytes=(requested+align-1)&~(align-1);
            in_cdram=type==SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW;
            uid=sceKernelAllocMemBlock("VitaRecompGxm",type,bytes,nullptr);
        }
        check(uid,"gpu allocation");
        try{
            check(sceKernelGetMemBlockBase(uid,&data),"gpu memory base");
            if(m==Map::cpu)return; // display-only, never a GXM surface/texture
            check(m==Map::data?sceGxmMapMemory(data,bytes,attr):m==Map::vertex?
                sceGxmMapVertexUsseMemory(data,bytes,&offset):sceGxmMapFragmentUsseMemory(data,bytes,&offset),"gpu map");
            mapped=true;
        }catch(...){sceKernelFreeMemBlock(uid);throw;}
    }
    ~Block(){
        if(mapped){
            if(map==Map::data)sceGxmUnmapMemory(data);
            else if(map==Map::vertex)sceGxmUnmapVertexUsseMemory(data);
            else sceGxmUnmapFragmentUsseMemory(data);
        }
        if(uid>=0)sceKernelFreeMemBlock(uid);
    }
};
void* patch_alloc(void*,unsigned n){return std::malloc(n);}
void patch_free(void*,void* p){std::free(p);}
struct DisplayData {void* pixels;std::atomic<int>* result;};
int enqueue_display(void* p){
    SceDisplayFrameBuf fb{};fb.size=sizeof(fb);fb.base=p;fb.pitch=display_pitch;
    fb.width=width;fb.height=height;fb.pixelformat=SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    return sceDisplaySetFrameBuf(&fb,SCE_DISPLAY_SETBUF_NEXTFRAME);
}
int set_display(void* p){
    const int rc=enqueue_display(p);
    return rc<0?rc:sceDisplayWaitVblankStart();
}
void display_callback(const void* data){
    auto& d=*static_cast<const DisplayData*>(data);
    d.result->store(set_display(d.pixels),std::memory_order_release);
}
void present_display(void* p){check(set_display(p),"display framebuffer/vblank");}

struct Pipeline {
    SceGxmShaderPatcherId v_id=nullptr,f_id=nullptr;bool owns_f=false;
    SceGxmVertexProgram* vertex=nullptr;SceGxmFragmentProgram* opaque=nullptr,*alpha=nullptr,*additive=nullptr;
    const SceGxmProgramParameter* matrix=nullptr,*tint=nullptr,*cut=nullptr,*bias=nullptr,*poly=nullptr;
    const SceGxmProgram* vertex_source=nullptr;
    struct Variant {uint32_t word;uint8_t mask;SceGxmFragmentProgram* program;};
    std::vector<Variant> variants;
};
// Ping-pong color surfaces make previous contents explicit on scene
// resume, without relying on undocumented color-load behavior. Depth is
// stored and reloaded directly by GXM.
struct NativeTarget {
    TargetSpec spec;
    uint32_t pitch=0;
    SceGxmRenderTarget* rt=nullptr;
    std::array<std::shared_ptr<Block>,native_color_slots> storage;
    std::array<SceGxmColorSurface,native_color_slots> color{};
    std::array<SceGxmTexture,native_color_slots> image{};
    std::array<bool,native_color_slots> gpu_written{},readback_primed{},readback_transfer{};
    std::array<SceGxmSyncObject*,native_color_slots> color_sync{};
    std::unique_ptr<Block> d,s;
    SceGxmDepthStencilSurface depth{};
    unsigned current=0;
    bool valid=false,compact_producer=false;
    explicit NativeTarget(TargetSpec t):spec(t){}
    ~NativeTarget(){if(rt)sceGxmDestroyRenderTarget(rt);for(auto* sync:color_sync)if(sync)sceGxmSyncObjectDestroy(sync);}
    void allocate_color(unsigned i){
        // Construct the new descriptor before dropping the prior storage;
        // exported immutable images may still own that backing.
        auto block=std::make_shared<Block>(pitch*spec.height*4,SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,Map::data,SCE_GXM_MEMORY_ATTRIB_RW,true);
        SceGxmColorSurface output{};SceGxmTexture texture{};
        check(sceGxmColorSurfaceInit(&output,SCE_GXM_COLOR_FORMAT_A8B8G8R8,SCE_GXM_COLOR_SURFACE_LINEAR,
            SCE_GXM_COLOR_SURFACE_SCALE_NONE,SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT,spec.width,spec.height,pitch,block->data),"offscreen color");
        check(sceGxmTextureInitLinear(&texture,block->data,SCE_GXM_TEXTURE_FORMAT_A8B8G8R8,spec.width,spec.height,0),"offscreen texture");
        check(sceGxmTextureSetMinFilter(&texture,SCE_GXM_TEXTURE_FILTER_POINT),"offscreen min");
        check(sceGxmTextureSetMagFilter(&texture,SCE_GXM_TEXTURE_FILTER_POINT),"offscreen mag");
        check(sceGxmTextureSetUAddrMode(&texture,SCE_GXM_TEXTURE_ADDR_CLAMP),"offscreen U");
        check(sceGxmTextureSetVAddrMode(&texture,SCE_GXM_TEXTURE_ADDR_CLAMP),"offscreen V");
        if(!color_sync[i])check(sceGxmSyncObjectCreate(&color_sync[i]),"native color sync object");
        storage[i]=std::move(block);color[i]=output;image[i]=texture;gpu_written[i]=false;readback_primed[i]=false;readback_transfer[i]=false;
    }
    size_t bytes()const noexcept{
        size_t n=(d?d->bytes:0)+(s?s->bytes:0);
        for(const auto& x:storage)if(x)n+=x->bytes;
        return n;
    }
    void init(){
        validate_target(spec);
        pitch=texture_pitch(spec.width);
        allocate_color(0);
        SceGxmRenderTargetParams p{};p.width=spec.width;p.height=spec.height;p.scenesPerFrame=4;
        p.multisampleMode=SCE_GXM_MULTISAMPLE_NONE;p.driverMemBlock=-1;
        check(sceGxmCreateRenderTarget(&p,&rt),"offscreen render target");
    }
    // Color-only graphs and video producers never allocate dense depth/
    // stencil until a true depth observer arrives. Publish the descriptor
    // only once both memblocks and initialization succeed.
    size_t ensure_depth(){
        if(d&&s)return 0;
        uint32_t dw=(spec.width+SCE_GXM_TILE_SIZEX-1)&~(SCE_GXM_TILE_SIZEX-1);
        uint32_t dh=(spec.height+SCE_GXM_TILE_SIZEY-1)&~(SCE_GXM_TILE_SIZEY-1);
        auto next_d=std::make_unique<Block>(dw*dh*4,SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,Map::data,SCE_GXM_MEMORY_ATTRIB_RW,true);
        auto next_s=std::make_unique<Block>(dw*dh*4,SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,Map::data,SCE_GXM_MEMORY_ATTRIB_RW,true);
        SceGxmDepthStencilSurface ds{};
        check(sceGxmDepthStencilSurfaceInit(&ds,SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24,
            SCE_GXM_DEPTH_STENCIL_SURFACE_TILED,dw,next_d->data,next_s->data),"offscreen depth");
        sceGxmDepthStencilSurfaceSetBackgroundDepth(&ds,1.f);
        sceGxmDepthStencilSurfaceSetBackgroundStencil(&ds,0);
        sceGxmDepthStencilSurfaceSetForceStoreMode(&ds,SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
        d=std::move(next_d);s=std::move(next_s);depth=ds;
        return d->bytes+s->bytes;
    }
};
class Renderer {
    std::vector<std::unique_ptr<Block>> blocks;
    std::vector<std::unique_ptr<NativeTarget>> targets;
    // Physical GXM allocations survive logical EDRAM ownership changes.
    // Only retired targets are eligible; immutable aliases pin their slots.
    std::vector<std::unique_ptr<NativeTarget>> idle_targets,compact_targets;
    // At most one submitted scene. Retain its target until the actual
    // context fence, even after the logical EDRAM binding goes away.
    std::array<std::unique_ptr<NativeTarget>,max_targets> pending_discards{};
    // Bounded queue: graph vertex streams and all sampled owners remain
    // immutable until a context-wide fence. Fixed scenes use separately
    // certified bounded flight streams.
    static constexpr unsigned flight_limit=3;
    struct GenerationFence {bool complete=false;};
    struct Flight {
        SceGxmRenderTarget* rt=nullptr;
        void* color=nullptr;
        std::shared_ptr<GenerationFence> generation;
        bool graph=false;
        std::vector<std::shared_ptr<const Texture>> textures;
        std::vector<std::shared_ptr<Block>> native;
        std::vector<std::shared_ptr<const CompactTexture>> compact;
    };
    std::array<Flight,flight_limit> flights{};
    unsigned flight_count=0,flight_peak=0;
    CompletionFence<flight_limit> completion;
    bool notification_certified=false,notification_trial=false;
    bool depth_seed_certified=false;
    size_t notification_retired=0,notification_fallbacks=0,notification_issued=0,notification_scoped=0,scanout_scoped=0;
    bool notification_poll_enabled=false;
    CompletionPollPolicy notification_poll;
    size_t notification_poll_tries=0,notification_poll_hits=0;
    bool graph_queue_enabled=false,graph_flight=false;
    bool turbo_color=false;
    // Independent fixed->graph admission is NOT a texture-feedback certificate.
    uint8_t fixed_graph_queue_mask=0;
    size_t fixed_graph_queued=0;
    bool fixed_queue_enabled=false,fixed_queue_preserve_enabled=false,detached_depth_certified=false;
    bool draw_runs_certified=false;
    size_t draw_runs_saved=0;
    bool cross_target_replay_certified=false,graph_detach_certified=false,graph_detach_trial=false;
    size_t cross_target_replays=0,graph_detached=0,graph_admission_bypass=0,graph_key_hits=0;
    size_t fixed_queued=0,fixed_queue_oversize=0,fixed_queue_alloc_fail=0;
    // Two optional extra streams; slot zero reuses the existing serial
    // stream. Cap each extra slot at 1 MiB (rounded vertex/index storage).
    struct FixedStream {std::unique_ptr<Block> v,i;};
    std::array<FixedStream,flight_limit-1> fixed_streams{};
    // Consumer profiles (point/linear, independent/dependent), separately
    // certified for fixed and graph producers and direct/swizzle edges.
    std::array<uint8_t,8> feedback_masks{};
    size_t feedback_edges=0;
    uint16_t physical_grid_mask=0;
    size_t grid_restore_bindings=0,grid_restore_bytes=0,shader_view_bindings=0,shader_view_bytes=0;
    size_t graph_queued=0,graph_hazard_waits=0,graph_saved_replay_waits=0;
    size_t parked_targets=0,unrelated_discards=0,scoped_reads=0,full_waits=0;
    size_t target_allocations=0,target_reuses=0,compact_allocations=0,compact_reuses=0,compact_evictions=0;
    static constexpr size_t compact_target_budget=4*1024*1024;
    static constexpr size_t idle_target_budget=12*1024*1024;
    SceGxmContext* ctx=nullptr;SceGxmRenderTarget* target=nullptr;SceGxmShaderPatcher* patcher=nullptr;
    std::array<SceGxmColorSurface,2> colors{};
    std::array<SceGxmSyncObject*,2> sync{};
    std::array<void*,2> framebuffers{};
    SceGxmDepthStencilSurface depth{};
    Pipeline color,tex,tinted,clip_tex,clip_tinted,alpha_tex,clip_alpha_tex,float_color,affine_tex,clip_affine_tex;
    std::array<Pipeline,4> dual{};
    NativeCapabilities caps{};
    FILE* probe_log=nullptr;
    Block *vertices=nullptr,*indices=nullptr,*texels=nullptr;
    std::array<Block*,flight_limit> graph_streams{};
    Block *graph_indices=nullptr;
    struct GraphPipeline {
        std::vector<uint8_t> vs,ps;
        std::vector<uint32_t> profile;
        SceGxmShaderPatcherId vid=nullptr,fid=nullptr;
        SceGxmVertexProgram* vertex=nullptr;
        SceGxmFragmentProgram* fragment=nullptr;
        const SceGxmProgramParameter* constants=nullptr;
        bool verified=false,rejected=false;unsigned uses=0,failures=0,retry_at=0,challenge_attempts=0;
    };
    std::vector<std::unique_ptr<GraphPipeline>> graph_cache;
    void release_graph(GraphPipeline& p){
        if(p.fragment)sceGxmShaderPatcherReleaseFragmentProgram(patcher,p.fragment);
        if(p.vertex)sceGxmShaderPatcherReleaseVertexProgram(patcher,p.vertex);
        if(p.fid)sceGxmShaderPatcherUnregisterProgram(patcher,p.fid);
        if(p.vid)sceGxmShaderPatcherUnregisterProgram(patcher,p.vid);
        p.fid=p.vid=nullptr;p.fragment=nullptr;p.vertex=nullptr;
    }
    GraphPipeline& graph_pipeline(const NativeGraphPacket& packet){
        std::vector<uint32_t> profile{packet.width,packet.height,unsigned(packet.perspective)};
        for(const auto& r:packet.reads){profile.push_back(r.texture->width);profile.push_back(r.texture->height);
            profile.push_back(unsigned(r.filter)|(unsigned(r.u)<<4)|(unsigned(r.v)<<8));}
        for(auto& p:graph_cache)if(p->vs==packet.vs&&p->ps==packet.ps&&p->profile==profile)return *p;
        // Programs are immutable while registered with the patcher. Never
        // evict a program while a GXM scene is in flight.
        finish_pending();
        if(graph_cache.size()>=12){release_graph(*graph_cache.front());graph_cache.erase(graph_cache.begin());}
        auto p=std::make_unique<GraphPipeline>();p->vs=packet.vs;p->ps=packet.ps;p->profile=std::move(profile);
        auto& v=*reinterpret_cast<const SceGxmProgram*>(p->vs.data());
        auto& f=*reinterpret_cast<const SceGxmProgram*>(p->ps.data());
        try{
            check(sceGxmProgramCheck(&v),"graph VS check");check(sceGxmProgramCheck(&f),"graph FS check");
            check(sceGxmShaderPatcherRegisterProgram(patcher,&v,&p->vid),"graph VS register");
            check(sceGxmShaderPatcherRegisterProgram(patcher,&f,&p->fid),"graph FS register");
            std::array<SceGxmVertexAttribute,native_graph_max_reads+1> attrs{};
            for(unsigned i=0;i<=packet.varying_pairs;++i){
                std::string name=i?"graphUV"+std::to_string(i-1):"graphPosition";
                auto* parameter=sceGxmProgramFindParameterByName(&v,name.c_str());
                if(!parameter)throw std::runtime_error("graph vertex reflection");
                auto& a=attrs[i];a.streamIndex=0;a.offset=i?offsetof(NativeGraphVertex,uv)+8*(i-1):0;
                a.format=SCE_GXM_ATTRIBUTE_FORMAT_F32;a.componentCount=i?2:4;
                a.regIndex=sceGxmProgramParameterGetResourceIndex(parameter);
            }
            SceGxmVertexStream stream{};stream.stride=sizeof(NativeGraphVertex);stream.indexSource=SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
            check(sceGxmShaderPatcherCreateVertexProgram(patcher,p->vid,attrs.data(),unsigned(packet.varying_pairs+1),&stream,1,&p->vertex),"graph VS patch");
            check(sceGxmShaderPatcherCreateFragmentProgram(patcher,p->fid,SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
                SCE_GXM_MULTISAMPLE_NONE,nullptr,&v,&p->fragment),"graph FS patch");
            p->constants=sceGxmProgramFindParameterByName(&f,"graphConstants");
            if(!p->constants)throw std::runtime_error("graph constant reflection");
            if(probe_log)std::fprintf(probe_log,"GPU GRAPH PATCH reads=%u dependent=%u varying_pairs=%u vs=%u ps=%u constants=%u temp_pairs=%u\n",
                unsigned(packet.reads.size()),packet.dependent_reads,packet.varying_pairs,unsigned(packet.vs.size()),unsigned(packet.ps.size()),unsigned(packet.constants.size()),packet.temp_pairs);
        }catch(const std::exception& e){
            release_graph(*p);p->rejected=true;
            if(probe_log)std::fprintf(probe_log,"GPU GRAPH PATCH REJECT %s\n",e.what());
        }
        graph_cache.push_back(std::move(p));return *graph_cache.back();
    }
    struct CachedTexture {
        std::weak_ptr<const Texture> source;
        std::unique_ptr<Block> storage;
        SceGxmTexture texture{};
        uint64_t touched=0;
        size_t charge=0;
    };
    struct NativeAlias {
        std::weak_ptr<const Texture> source;
        std::shared_ptr<Block> storage;
        SceGxmTexture texture;
    };
    // Alias lifetime stays entirely inside this renderer/context. A CPU
    // Texture can outlive it and always remains usable by the upload path.
    std::vector<NativeAlias> aliases;
    // Alternating physical render targets formerly evicted each other's
    // exact pass result on every miss. Keep a small associative cache,
    // bounded independently of the texture/cache/EDRAM budgets.
    struct PassReplay {
        NativePassKey key;
        std::shared_ptr<Block> storage;
        std::shared_ptr<const Texture> captured;
        uint64_t last=0;
        uint32_t width=0,height=0,pitch=0;
        SceGxmColorSurface color{};SceGxmTexture image{};
        bool direct=false;
    };
    using PassCache=std::vector<PassReplay>;
    PassCache graph_replay,fixed_replay;
    NativePassHistory graph_history,preview_history,fixed_restore_history;
    CpuPassInterner cpu_pass_inputs{[this](const auto& t){return !find_alias(t)&&!compact_texture(*t);}};
    size_t seeded_replays=0,seeded_keys=0;
    unsigned preview_scale_mask=0,preview_virtual_mask=0;
    size_t virtual_leases=0,virtual_bindings=0,virtual_misses=0,virtual_avoided_bytes=0;
    size_t preview_scale_draws=0,preview_scale_replays=0,preview_scanout_fused=0;
    uint64_t pass_clock=0;
    size_t graph_replays=0,fixed_replays=0,pass_captures=0;
    size_t graph_validation_draws=0,graph_flat_validations=0,graph_challenges=0,graph_challenge_passes=0;
    static constexpr size_t pass_limit=2*1024*1024,pass_budget=6*1024*1024;
    size_t pass_bytes()const noexcept{
        size_t bytes=0;for(auto* c:{&graph_replay,&fixed_replay})for(auto& p:*c)bytes+=p.storage->bytes;
        return bytes;
    }
    PassReplay* find_pass(PassCache& cache,const std::optional<NativePassKey>& key){
        if(!key)return nullptr;
        auto i=std::find_if(cache.begin(),cache.end(),[&](const auto& p){return p.key==*key;});
        if(i==cache.end())return nullptr;
        i->last=++pass_clock;return &*i;
    }
    bool replay_color(NativeTarget& t,const PassReplay* pass,bool trial=false){
        if(!pass)return false;
        for(unsigned i=0;i<t.storage.size();++i)if(t.storage[i]==pass->storage&&t.gpu_written[i]&&t.readback_primed[i]){
            t.current=i;t.valid=true;return true;
        }
        // Retired immutable color storage can be adopted by a different
        // logical render target. Do not transplant native sync ownership
        // or mutate an active scene; future draws remain copy-on-write.
        if(!(cross_target_replay_certified||trial)||!pass->direct||
           pass->width!=t.spec.width||pass->height!=t.spec.height||pass->pitch!=t.pitch||
           producing(pass->storage->data)||target_in_flight(t.rt))return false;
        const auto i=target_color_slot(t,false);
        if(!t.color_sync[i]&&sceGxmSyncObjectCreate(&t.color_sync[i])<0)return false;
        t.storage[i]=pass->storage;t.color[i]=pass->color;t.image[i]=pass->image;
        t.gpu_written[i]=t.readback_primed[i]=true;t.readback_transfer[i]=false;
        t.current=i;t.valid=true;++cross_target_replays;return true;
    }
    void store_pass(PassCache& cache,NativePassKey key,NativeTarget& t){
        auto storage=t.storage[t.current];
        if(!storage||storage->bytes>pass_limit)return;
        // Pressure disables the optional extra retention before it can
        // compete with render targets. No speculative pixel allocations.
        SceKernelFreeMemorySizeInfo info{};info.size=sizeof(info);
        if(sceKernelGetFreeMemorySize(&info)>=0&&info.size_cdram<16*1024*1024){clear_passes();return;}
        cache.erase(std::remove_if(cache.begin(),cache.end(),[&](const auto& p){return p.key==key;}),cache.end());
        while(cache.size()>=3||pass_bytes()+storage->bytes>pass_budget){
            PassCache* oldest=&cache;
            auto lru=[](PassCache& c){return std::min_element(c.begin(),c.end(),[](auto& a,auto& b){return a.last<b.last;});};
            if(cache.size()<3){
                auto* other=(&cache==&graph_replay)?&fixed_replay:&graph_replay;
                if(!other->empty()&&(oldest->empty()||lru(*other)->last<lru(*oldest)->last))oldest=other;
            }
            if(oldest->empty())break;
            oldest->erase(lru(*oldest));
        }
        try{cache.push_back({std::move(key),std::move(storage),{},++pass_clock,t.spec.width,t.spec.height,t.pitch,t.color[t.current],t.image[t.current],t.readback_primed[t.current]&&!t.readback_transfer[t.current]});}
        catch(const std::bad_alloc&){} // optional
    }
    void clear_passes()noexcept{graph_replay.clear();fixed_replay.clear();graph_history.clear();preview_history.clear();fixed_restore_history.clear();cpu_pass_inputs.clear();}
    size_t alias_bytes=0,alias_samples=0;
    size_t exported_generations=0,exported_bytes=0;
    struct GenerationCopyStats {size_t copies=0,bytes=0;};
    std::shared_ptr<GenerationCopyStats> generation_copy_stats=std::make_shared<GenerationCopyStats>();
    size_t native_scanout=0,native_export_pending=0,scanout_views=0;
    uint64_t scanout_view_bytes=0;
    unsigned native_scanout_count[2]{},native_scanout_black[2]{};
    uint64_t scanout_hash[2]{};unsigned scanout_hash_frames=0,scanout_alternating=0,scanout_same=0,scanout_changed=0;
    Flight* producing(void* address)noexcept{
        for(unsigned i=0;i<flight_count;++i)if(flights[i].color==address)return &flights[i];
        return nullptr;
    }
    bool observe_completed(Flight& f)noexcept{
        if(!notification_certified||!completion.completed_slot(unsigned(&f-flights.data())))return false;
        // Observation does not release any streams, patcher storage, or
        // other flights. Only the named immutable generation becomes visible.
        if(f.generation)f.generation->complete=true;
        ++notification_scoped;return true;
    }
    bool target_in_flight(SceGxmRenderTarget* rt)const noexcept{
        for(unsigned i=0;i<flight_count;++i)if(flights[i].rt==rt)return true;
        return false;
    }
    static constexpr size_t alias_budget=8*1024*1024;
    void forget_alias(size_t i){
        // Optional native association may be evicted only after the
        // immutable resource has a durable CPU representation. Expired
        // owners are free; never read back a superseded generation.
        if(auto image=aliases[i].source.lock();image&&!image->cpu_resident())(void)image->pixels();
        alias_bytes-=aliases[i].storage->bytes;
        aliases.erase(aliases.begin()+i);
    }
    void prune_aliases(){
        for(size_t i=0;i<aliases.size();){
            if(aliases[i].source.expired())forget_alias(i);else ++i;
        }
    }
    NativeAlias* find_alias(const std::shared_ptr<const Texture>& image){
        for(auto& a:aliases)if(a.source.lock()==image)return &a;
        return nullptr;
    }
    static constexpr std::array<uint16_t,3> view_swizzles{0x60a,0xa88,0xa0a};
    static constexpr std::array<SceGxmTextureFormat,3> view_formats{
        SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ARGB,SCE_GXM_TEXTURE_FORMAT_X8U8U8U8_1BGR,SCE_GXM_TEXTURE_FORMAT_X8U8U8U8_1RGB};
    unsigned view_mask=0;size_t native_view_bindings=0,native_view_bytes=0;
    std::vector<CachedTexture> cache;
    void* mapped_pool=nullptr;
    bool pool_map_attempted=false,pool_probe_active=false,pool_direct_enabled=false;
    size_t pool_direct_bindings=0,pool_saved_bytes=0;
    std::vector<std::shared_ptr<const Texture>> scene_texture_leases;
    std::vector<std::shared_ptr<Block>> scene_native_leases;
    std::vector<std::shared_ptr<const CompactTexture>> scene_compact_leases;
    void clear_scene_leases()noexcept{scene_texture_leases.clear();scene_native_leases.clear();scene_compact_leases.clear();}
    bool pooled_texture(const std::shared_ptr<const Texture>& image,SceGxmTexture& out){
        if((!pool_probe_active&&!pool_direct_enabled)||image->depth24||image->width!=texture_pitch(image->width)||!image->cpu_resident())return false;
        void* base=nullptr;size_t capacity=0;
        if(!render_storage_range(image->pixels().data(),image->pixel_count()*4,base,capacity))return false;
        if(!pool_map_attempted){
            pool_map_attempted=true;
            if(sceGxmMapMemory(base,capacity,SCE_GXM_MEMORY_ATTRIB_READ)>=0)mapped_pool=base;
            if(probe_log){std::fprintf(probe_log,"GPU RENDER POOL MAP bytes=%u direct=%u\n",unsigned(capacity),unsigned(mapped_pool!=nullptr));std::fflush(probe_log);}
        }
        if(mapped_pool!=base)return false;
        if(sceGxmTextureInitLinear(&out,image->pixels().data(),SCE_GXM_TEXTURE_FORMAT_A8B8G8R8,image->width,image->height,0)<0)return false;
        // Keep underlying pixels alive across asynchronous submission.
        scene_texture_leases.push_back(image);++pool_direct_bindings;pool_saved_bytes+=image->pixel_count()*4;return true;
    }
    static constexpr std::array<SceGxmTextureFormat,unsigned(CompactProfile::count)> compact_formats{
        SCE_GXM_TEXTURE_FORMAT_U8_000R,SCE_GXM_TEXTURE_FORMAT_U8_111R,SCE_GXM_TEXTURE_FORMAT_U8_RRRR,
        SCE_GXM_TEXTURE_FORMAT_U8_0RRR,SCE_GXM_TEXTURE_FORMAT_U8_1RRR,SCE_GXM_TEXTURE_FORMAT_U8_R000,
        SCE_GXM_TEXTURE_FORMAT_U8_R111,
        SCE_GXM_TEXTURE_FORMAT_U8U8_00GR,SCE_GXM_TEXTURE_FORMAT_U8U8_GRRR,SCE_GXM_TEXTURE_FORMAT_U8U8_RGGG,
        SCE_GXM_TEXTURE_FORMAT_U8U8_GRGR,SCE_GXM_TEXTURE_FORMAT_U8U8_00RG,SCE_GXM_TEXTURE_FORMAT_U8U8_GR,
        SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR,SCE_GXM_TEXTURE_FORMAT_UBC1_1BGR,
        SCE_GXM_TEXTURE_FORMAT_UBC2_ABGR,SCE_GXM_TEXTURE_FORMAT_UBC2_1BGR,
        SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR,SCE_GXM_TEXTURE_FORMAT_UBC3_1BGR
    };
    uint32_t compact_bind_mask=0,compact_linear_mask=0;
    size_t compact_bindings=0,compact_misses=0;
    uint64_t compact_uploaded_bytes=0,compact_rgba_avoided=0;
    bool bind_compact(const std::shared_ptr<const Texture>& image,SceGxmTexture& out,bool point_clamp){
        auto p=compact_texture(*image);
        std::optional<CompactProfile> profile;
        if(p)profile=p->profile;
        else if(!image->cpu_resident()&&image->deferred&&!image->deferred->physical_view()){
            auto source=image->deferred->view_source();
            if(source&&source->width==image->width&&source->height==image->height)p=compact_texture(*source);
            if(p){
                TextureFetch f{};f.width=p->width;f.height=p->height;f.format=p->format;
                const auto sw=image->deferred->view_swizzle();
                for(unsigned c=0;c<4;++c){
                    auto lane=(sw>>(3*c))&7u;
                    if(lane<4){
                        lane=(p->swizzle>>(3*lane))&7u;
                        if(lane==3&&p->force_alpha)lane=5;
                    }
                    f.swizzle|=lane<<(3*c);
                }
                profile=compact_profile(f);
            }
        }
        const uint32_t mask=point_clamp?compact_bind_mask:compact_linear_mask;
        if(!p||!profile||!(mask&(1u<<unsigned(*profile))))return false;
        void* base=nullptr;size_t capacity=0;
        if(!render_storage_range(p->bytes.data(),p->bytes.size(),base,capacity)||base!=mapped_pool){
            ++compact_misses;return false;
        }
        if(sceGxmTextureInitLinear(&out,p->bytes.data(),compact_formats[unsigned(*profile)],
                                   p->width,p->height,0)<0){++compact_misses;return false;}
        // CPU observation can release the deferred callback's payload
        // even while this scene is in flight. Pin the byte storage itself.
        scene_texture_leases.push_back(image);scene_compact_leases.push_back(p);
        ++compact_bindings;compact_uploaded_bytes+=p->bytes.size();
        if(image->pixel_count()*4>p->bytes.size())compact_rgba_avoided+=image->pixel_count()*4-p->bytes.size();
        return true;
    }
    size_t cache_bytes=0,cache_charge=0,cache_uploads=0,cache_reuses=0;
    uint64_t frame_number=0;
    // Page rounding and at most 64 images must both fit the cache budget.
    static constexpr size_t cache_budget=max_texture_bytes+max_frame_textures*4096;
    // Charge logical page-rounded images to the established cache limit.
    // Allow a bounded amount of additional CDRAM-only rounding (never
    // increase the USER allocation budget).
    static constexpr size_t cdram_cache_slack=2*1024*1024;
    static size_t allocation_size(const Texture& image){return (texture_storage(image)+4095)&~size_t(4095);}
    static void upload_texture(Block& b,SceGxmTexture& t,const Texture& image){
        auto pitch=texture_pitch(image.width);
        if(texture_storage(image)>b.bytes)throw std::runtime_error("GPU texture allocation too small");
        auto dst=static_cast<uint32_t*>(b.data);
        const auto* src=image.pixels().data();
        if(pitch==image.width){
            std::memcpy(dst,src,size_t(image.width)*image.height*sizeof(uint32_t));
        }else for(uint32_t y=0;y<image.height;++y){
            auto row=dst+size_t(y)*pitch;
            std::memcpy(row,src+size_t(y)*image.width,image.width*sizeof(uint32_t));
            std::fill(row+image.width,row+pitch,0);
        }
        check(sceGxmTextureInitLinear(&t,b.data,SCE_GXM_TEXTURE_FORMAT_A8B8G8R8,image.width,image.height,0),"texture init");
    }
    // All uses of a slot must be point/clamp. A shared slot used by
    // even one linear consumer retains the old full-image semantics.
    static std::vector<bool> point_slots(const Frame& f){
        std::vector<bool> good(f.textures.size(),true),seen(f.textures.size(),false);
        auto use=[&](unsigned slot,Filter filter,Address u,Address v){
            if(!slot||slot>good.size())return;
            seen[slot-1]=true;
            good[slot-1]=good[slot-1]&&filter==Filter::point&&u==Address::clamp&&v==Address::clamp;
        };
        for(const auto& d:f.draws)if(d.material==Material::texture){
            use(d.texture_slot,d.filter,d.address_u,d.address_v);
            if(d.texture_combine!=TextureCombine::none)use(d.second_texture_slot,d.second_filter,d.second_u,d.second_v);
            if(d.texture_combine==TextureCombine::triple_poly)use(d.third_texture_slot,d.third_filter,d.third_u,d.third_v);
        }
        for(unsigned i=0;i<good.size();++i)good[i]=good[i]&&seen[i];
        return good;
    }
    bool can_virtual_preview(const TargetSpec& out,const std::shared_ptr<const Texture>& image){
        if(!image||!image->width||!image->height||out.width%image->width||out.height%image->height||!find_alias(image))return false;
        unsigned f=out.width/image->width;
        // Fail back to the certified native scaler if most consumers
        // need full-size textures. Counters are per runtime, not title.
        return f==out.height/image->height&&(preview_virtual_mask&f)&&
               (virtual_leases<12||virtual_misses*2<virtual_leases);
    }
    void prepare_textures(const Frame& frame,std::vector<SceGxmTexture>& descriptors,
                          const std::shared_ptr<const Texture>& restore={},int feedback_profile=-1,
                          const std::vector<bool>* graph_point=nullptr){
        const auto point=graph_point?*graph_point:point_slots(frame);
        const size_t count=frame.textures.size()+bool(restore);
        ++frame_number;prune_aliases();clear_scene_leases();
        descriptors.resize(count+1);
        if(!frame.texture.rgba.empty())upload_texture(*texels,descriptors[0],frame.texture);
        // Mark every image used in this scene before evicting any old cache
        // entry. The preceding scene is fully retired before this function.
        for(auto& item:cache){
            auto current=item.source.lock();
            if(current&&(current==restore||std::find(frame.textures.begin(),frame.textures.end(),current)!=frame.textures.end()))item.touched=frame_number;
        }
        for(size_t i=0;i<count;++i){
            auto image=i<frame.textures.size()?frame.textures[i]:restore;
            auto scale=point_scale_binding(image,Filter::point,Address::clamp,Address::clamp);
            if(scale.root&&(preview_virtual_mask&scale.factor)){
                // The original logical descriptor remains the cache key;
                // only the certified point/clamp sampler sees the small root.
                const bool point_ok=turbo_color||i>=frame.textures.size()||(i<point.size()&&point[i]);
                if(point_ok)if(auto* native=find_alias(scale.root)){
                    int profile=-1;
                    if(scale.swizzle!=0x688)for(unsigned j=0;j<view_swizzles.size();++j)
                        if((view_mask&(1u<<j))&&scale.swizzle==view_swizzles[j])profile=int(j);
                    if(scale.swizzle==0x688||profile>=0){
                        if(auto* producer=producing(native->storage->data)){
                            if(!observe_completed(*producer)){++graph_hazard_waits;finish_pending();}
                        }
                        bool ok=true;
                        if(profile<0)descriptors[i+1]=native->texture;
                        else ok=sceGxmTextureInitLinear(&descriptors[i+1],native->storage->data,
                            view_formats[unsigned(profile)],scale.root->width,scale.root->height,0)>=0;
                        if(ok){
                            scene_texture_leases.push_back(image);scene_native_leases.push_back(native->storage);
                            ++virtual_bindings;virtual_avoided_bytes+=(image->pixel_count()-scale.root->pixel_count())*4;
                            continue;
                        }
                    }
                }
                if(turbo_color&&scale.root->cpu_resident()){
                    // Normal native texture upload of a compact CPU producer;
                    // do not inflate a logical guest-sized RGBA texture.
                    virtual_avoided_bytes+=(image->pixel_count()-scale.root->pixel_count())*4;
                    ++virtual_bindings;
                    image=scale.swizzle==0x688?scale.root:channel_texture_view(scale.root,scale.swizzle);
                }else ++virtual_misses;
            }
            bool bound_view=false;
            if(image->deferred){
                const auto swizzle=image->deferred->view_swizzle();
                for(unsigned j=0;j<view_swizzles.size();++j)if((view_mask&(1u<<j))&&swizzle==view_swizzles[j]){
                    auto source=image->deferred->view_source();
                    if(source&&source->width==image->width&&source->height==image->height){
                        if(auto* native=find_alias(source)){
                            if(auto* producer=producing(native->storage->data)){
                                if(observe_completed(*producer)){}
                                else if(feedback_profile>=0&&(feedback_masks[feedback_profile+(producer->graph?0:4)]&(2u<<j)))++feedback_edges;
                                else{++graph_hazard_waits;finish_pending();}
                            }
                            if(sceGxmTextureInitLinear(&descriptors[i+1],native->storage->data,view_formats[j],
                                    image->width,image->height,0)>=0){
                                scene_texture_leases.push_back(image);scene_native_leases.push_back(native->storage);
                                ++native_view_bindings;native_view_bytes+=image->pixel_count()*4;bound_view=true;
                                break;
                            }
                        }
                    }
                }
                if(bound_view)continue;
            }
            if(auto native=find_alias(image)){
                // Producer/consumer hazards require visibility, even when
                // the render targets are distinct. Do not assume emulator
                // surface caches obey cross-scene texture dependencies.
                if(auto* producer=producing(native->storage->data)){
                    if(observe_completed(*producer)){}
                    else if(feedback_profile>=0&&(feedback_masks[feedback_profile+(producer->graph?0:4)]&1u))++feedback_edges;
                    else{++graph_hazard_waits;finish_pending();}
                }
                descriptors[i+1]=native->texture;scene_texture_leases.push_back(image);
                scene_native_leases.push_back(native->storage);++alias_samples;continue;
            }
            const bool point_clamp=i>=frame.textures.size()||(i<point.size()&&point[i]);
            if(bind_compact(image,descriptors[i+1],point_clamp)||pooled_texture(image,descriptors[i+1]))continue;
            auto found=std::find_if(cache.begin(),cache.end(),[&](const auto& t){return t.source.lock()==image;});
            if(found!=cache.end()){found->touched=frame_number;descriptors[i+1]=found->texture;scene_texture_leases.push_back(image);continue;}
            size_t bytes=allocation_size(*image);
            // Uploads own immutable mapped storage. The prior scene has
            // completed, so expired weak owners can safely reuse allocations
            // of the same charge instead of issuing alloc/map/unmap every
            // frame for streaming video and dynamic textures.
            auto reusable=std::find_if(cache.begin(),cache.end(),[&](const auto& item){
                return item.source.expired()&&item.charge==bytes&&item.touched!=frame_number;
            });
            if(reusable!=cache.end()){
                upload_texture(*reusable->storage,reusable->texture,*image);
                reusable->source=image;reusable->touched=frame_number;
                descriptors[i+1]=reusable->texture;scene_texture_leases.push_back(image);++cache_reuses;++cache_uploads;continue;
            }
            while(cache.size()>=max_frame_textures||cache_charge+bytes>cache_budget){
                auto old=std::min_element(cache.begin(),cache.end(),[](auto& a,auto& b){return a.touched<b.touched;});
                if(old==cache.end()||old->touched==frame_number)throw std::runtime_error("GPU texture cache budget");
                // Never free a descriptor's backing until all recorded
                // consumers have completed. Current-scene entries are marked.
                finish_pending();
                cache_bytes-=old->storage->bytes;cache_charge-=old->charge;cache.erase(old);
            }
            CachedTexture entry;
            entry.source=image;entry.touched=frame_number;entry.charge=bytes;
            const size_t cdram_bytes=(bytes+256*1024-1)&~size_t(256*1024-1);
            const bool prefer_cdram=bytes>=256*1024&&cache_bytes-cache_charge+cdram_bytes-bytes<=cdram_cache_slack;
            entry.storage=std::make_unique<Block>(uint32_t(bytes),SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,Map::data,SCE_GXM_MEMORY_ATTRIB_READ,prefer_cdram);
            upload_texture(*entry.storage,entry.texture,*image);
            descriptors[i+1]=entry.texture;scene_texture_leases.push_back(image);
            cache_bytes+=entry.storage->bytes;cache_charge+=bytes;cache.push_back(std::move(entry));++cache_uploads;

        }
    }
    static SceGxmTextureAddrMode addr(Address a){
        switch(a){case Address::repeat:return SCE_GXM_TEXTURE_ADDR_REPEAT;case Address::mirror:return SCE_GXM_TEXTURE_ADDR_MIRROR;case Address::mirror_once:return SCE_GXM_TEXTURE_ADDR_MIRROR_CLAMP;default:return SCE_GXM_TEXTURE_ADDR_CLAMP;}
    }
    static SceGxmDepthFunc depth_func(Depth d){
        constexpr SceGxmDepthFunc modes[]={SCE_GXM_DEPTH_FUNC_NEVER,SCE_GXM_DEPTH_FUNC_LESS,SCE_GXM_DEPTH_FUNC_EQUAL,
         SCE_GXM_DEPTH_FUNC_LESS_EQUAL,SCE_GXM_DEPTH_FUNC_GREATER,SCE_GXM_DEPTH_FUNC_NOT_EQUAL,SCE_GXM_DEPTH_FUNC_GREATER_EQUAL,SCE_GXM_DEPTH_FUNC_ALWAYS};
        return modes[unsigned(d)];
    }
    void set_stencil(const StencilFace& front,const StencilFace& back){
        // GXM stencil comparison fields encode the same 0..7 order.
        // Enable separate state only when the two faces differ.
        sceGxmSetTwoSidedEnable(ctx,front==back?SCE_GXM_TWO_SIDED_DISABLED:SCE_GXM_TWO_SIDED_ENABLED);
        auto func=[](Depth d){return SceGxmStencilFunc(uint32_t(d)<<25);};
        auto op=[](StencilOp o){return SceGxmStencilOp(uint32_t(o));};
        sceGxmSetFrontStencilFunc(ctx,func(front.test),op(front.fail),op(front.depth_fail),op(front.pass),front.compare_mask,front.write_mask);
        sceGxmSetFrontStencilRef(ctx,front.reference);
        sceGxmSetBackStencilFunc(ctx,func(back.test),op(back.fail),op(back.depth_fail),op(back.pass),back.compare_mask,back.write_mask);
        sceGxmSetBackStencilRef(ctx,back.reference);
    }
    std::vector<uint8_t> host_context;
    bool initialized=false,in_scene=false,pending_scene=false;unsigned back=0,front=1;
    std::atomic<int> display_status{0};
    Block& block(uint32_t n,SceKernelMemBlockType type=SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                 Map m=Map::data,SceGxmMemoryAttribFlags attr=SCE_GXM_MEMORY_ATTRIB_RW,bool prefer_cdram=false){
        blocks.push_back(std::make_unique<Block>(n,type,m,attr,prefer_cdram));return *blocks.back();
    }
    static SceGxmBlendFactor gxm_factor(uint32_t f){
        switch(f){
            case 0:return SCE_GXM_BLEND_FACTOR_ZERO;case 1:return SCE_GXM_BLEND_FACTOR_ONE;
            case 4:return SCE_GXM_BLEND_FACTOR_SRC_COLOR;case 5:return SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
            case 6:return SCE_GXM_BLEND_FACTOR_SRC_ALPHA;case 7:return SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            case 8:return SCE_GXM_BLEND_FACTOR_DST_COLOR;case 9:return SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
            case 10:return SCE_GXM_BLEND_FACTOR_DST_ALPHA;case 11:return SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
            case 16:return SCE_GXM_BLEND_FACTOR_SRC_ALPHA_SATURATE;
            default:throw std::invalid_argument("GXM blend factor");
        }
    }
    static SceGxmBlendFunc gxm_op(uint32_t op){
        constexpr SceGxmBlendFunc ops[]={SCE_GXM_BLEND_FUNC_ADD,SCE_GXM_BLEND_FUNC_SUBTRACT,SCE_GXM_BLEND_FUNC_MIN,
            SCE_GXM_BLEND_FUNC_MAX,SCE_GXM_BLEND_FUNC_REVERSE_SUBTRACT};
        return ops[op];
    }
    Pipeline& pipeline(const Draw& d){
        if(d.texture_combine!=TextureCombine::none)return dual.at(unsigned(d.texture_combine)-1);
        if(d.float_color)return float_color;
        if(d.material!=Material::texture)return color;
        if(d.affine_texture)return d.clip_position?clip_affine_tex:affine_tex;
        if(d.alpha_test)return d.clip_position?clip_alpha_tex:alpha_tex;
        if(d.clip_position)return d.tinted?clip_tinted:clip_tex;
        return d.tinted?tinted:tex;
    }
    SceGxmFragmentProgram* fragment(Pipeline& p,const Draw& d){
        const auto word=effective_blend_word(d);
        if(d.color_mask==15){
            if(word==0x00010001)return p.opaque;
            if(word==0x07060706)return p.alpha;
            if(word==0x01060106)return p.additive;
        }
        for(const auto& v:p.variants)if(v.word==word&&v.mask==d.color_mask)return v.program;
        if(p.variants.size()>=48)throw std::runtime_error("GXM blend variant scene budget");
        // No patcher mutation while an earlier scene owns programs.
        finish_pending();
        SceGxmBlendInfo b{};
        b.colorFunc=gxm_op((word>>5)&7);b.alphaFunc=gxm_op((word>>21)&7);
        b.colorSrc=gxm_factor(word&31);b.colorDst=gxm_factor((word>>8)&31);
        b.alphaSrc=gxm_factor((word>>16)&31);b.alphaDst=gxm_factor((word>>24)&31);
        // Min/max compare unweighted components on Xenos.
        if(((word>>5)&7)==2||((word>>5)&7)==3)b.colorSrc=b.colorDst=SCE_GXM_BLEND_FACTOR_ONE;
        if(((word>>21)&7)==2||((word>>21)&7)==3)b.alphaSrc=b.alphaDst=SCE_GXM_BLEND_FACTOR_ONE;
        // Xenos and GXM mask lane numbering differs.
        b.colorMask=uint8_t(((d.color_mask&7u)<<1)|(d.color_mask>>3));
        SceGxmFragmentProgram* program=nullptr;
        check(sceGxmShaderPatcherCreateFragmentProgram(patcher,p.f_id,SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
             SCE_GXM_MULTISAMPLE_NONE,&b,p.vertex_source,&program),"patch guest blend variant");
        p.variants.push_back({word,d.color_mask,program});return program;
    }
    void clear_variants(Pipeline& p){
        for(auto& v:p.variants)sceGxmShaderPatcherReleaseFragmentProgram(patcher,v.program);
        p.variants.clear();
    }
    void make_pipeline(Pipeline& p,const SceGxmProgram& v,const SceGxmProgram& f,bool textured,const Pipeline* shared=nullptr,bool clip=false,bool cut=false,const Pipeline* fragment_shared=nullptr,bool affine=false,bool dual_uv=false,bool triple_uv=false){
        p.vertex_source=&v;p.variants.reserve(48);
        check(sceGxmProgramCheck(&v),"vertex shader");check(sceGxmProgramCheck(&f),"fragment shader");
        if(!shared)check(sceGxmShaderPatcherRegisterProgram(patcher,&v,&p.v_id),"register VS");
        if(fragment_shared)p.f_id=fragment_shared->f_id;
        else{check(sceGxmShaderPatcherRegisterProgram(patcher,&f,&p.f_id),"register FS");p.owns_f=true;}
        auto pos=sceGxmProgramFindParameterByName(&v,clip?"clipPosition":"aPosition");
        auto data=sceGxmProgramFindParameterByName(&v,clip?(dual_uv?"dualUV":textured?"clipUV":"clipColor"):textured?"aTexcoord":"aColor");
        if(!clip)p.matrix=sceGxmProgramFindParameterByName(&v,"wvp");
        if(triple_uv){
            p.poly=sceGxmProgramFindParameterByName(&f,"poly");
            if(!p.poly)throw std::runtime_error("unexpected triple polynomial shader ABI");
        }else if(affine){
            p.tint=sceGxmProgramFindParameterByName(&f,"affineScale");
            p.bias=sceGxmProgramFindParameterByName(&f,"affineBias");
            if(!p.tint||!p.bias)throw std::runtime_error("unexpected affine shader ABI");
        }else if(cut){
            p.tint=sceGxmProgramFindParameterByName(&f,"alphaTint");
            p.cut=sceGxmProgramFindParameterByName(&f,"alphaCut");
            if(!p.tint||!p.cut)throw std::runtime_error("unexpected alpha shader ABI");
        }else if(shared&&!dual_uv){p.tint=sceGxmProgramFindParameterByName(&f,"uTintColor");if(!p.tint)throw std::runtime_error("unexpected tint shader ABI");}
        if(!pos||!data||(!clip&&!p.matrix))throw std::runtime_error("unexpected shader ABI");
        SceGxmVertexAttribute attrs[3]{};
        attrs[0].streamIndex=0;attrs[0].offset=0;attrs[0].format=SCE_GXM_ATTRIBUTE_FORMAT_F32;
        attrs[0].componentCount=clip?4:3;attrs[0].regIndex=sceGxmProgramParameterGetResourceIndex(pos);
        attrs[1].streamIndex=0;attrs[1].offset=dual_uv?offsetof(Vertex,float_rgba):textured?offsetof(Vertex,u):clip?offsetof(Vertex,float_rgba):offsetof(Vertex,rgba);
        attrs[1].format=textured||clip?SCE_GXM_ATTRIBUTE_FORMAT_F32:SCE_GXM_ATTRIBUTE_FORMAT_U8N;
        attrs[1].componentCount=textured&&!dual_uv?2:4;attrs[1].regIndex=sceGxmProgramParameterGetResourceIndex(data);
        if(triple_uv){
            auto third=sceGxmProgramFindParameterByName(&v,"thirdUV");
            if(!third)throw std::runtime_error("missing third UV input");
            attrs[2].streamIndex=0;attrs[2].offset=offsetof(Vertex,aux_uv);attrs[2].format=SCE_GXM_ATTRIBUTE_FORMAT_F32;
            attrs[2].componentCount=4;attrs[2].regIndex=sceGxmProgramParameterGetResourceIndex(third);
        }
        SceGxmVertexStream stream{};stream.stride=sizeof(Vertex);stream.indexSource=SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
        if(shared)p.vertex=shared->vertex;
        else check(sceGxmShaderPatcherCreateVertexProgram(patcher,p.v_id,attrs,triple_uv?3:2,&stream,1,&p.vertex),"patch VS");
        check(sceGxmShaderPatcherCreateFragmentProgram(patcher,p.f_id,SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
            SCE_GXM_MULTISAMPLE_NONE,nullptr,&v,&p.opaque),"patch opaque FS");
        SceGxmBlendInfo b{};b.colorFunc=SCE_GXM_BLEND_FUNC_ADD;b.alphaFunc=SCE_GXM_BLEND_FUNC_ADD;
        b.colorSrc=SCE_GXM_BLEND_FACTOR_SRC_ALPHA;b.colorDst=SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        b.alphaSrc=b.colorSrc;b.alphaDst=b.colorDst;b.colorMask=SCE_GXM_COLOR_MASK_ALL;
        check(sceGxmShaderPatcherCreateFragmentProgram(patcher,p.f_id,SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
            SCE_GXM_MULTISAMPLE_NONE,&b,&v,&p.alpha),"patch alpha FS");
        b.colorDst=SCE_GXM_BLEND_FACTOR_ONE;b.alphaDst=SCE_GXM_BLEND_FACTOR_ONE;
        check(sceGxmShaderPatcherCreateFragmentProgram(patcher,p.f_id,SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
            SCE_GXM_MULTISAMPLE_NONE,&b,&v,&p.additive),"patch additive FS");
    }
    void release_pipeline(Pipeline& p){
        clear_variants(p);
        if(p.additive)sceGxmShaderPatcherReleaseFragmentProgram(patcher,p.additive);
        if(p.alpha)sceGxmShaderPatcherReleaseFragmentProgram(patcher,p.alpha);
        if(p.opaque)sceGxmShaderPatcherReleaseFragmentProgram(patcher,p.opaque);
        if(p.vertex&&p.v_id)sceGxmShaderPatcherReleaseVertexProgram(patcher,p.vertex);
        if(p.f_id&&p.owns_f)sceGxmShaderPatcherUnregisterProgram(patcher,p.f_id);
        if(p.v_id)sceGxmShaderPatcherUnregisterProgram(patcher,p.v_id);
        p={};
    }
public:
    void enable_turbo_color(bool enabled) noexcept {turbo_color=enabled;}
    NativeCapabilities capabilities()const noexcept{return caps;}
    ~Renderer(){
        if(ctx){if(in_scene)sceGxmEndScene(ctx,nullptr,nullptr);finish_display();}
        if(patcher){
            for(auto& p:graph_cache)release_graph(*p);
            for(auto& p:dual)release_pipeline(p);
            for(auto* p:{&clip_affine_tex,&affine_tex,&float_color,&clip_alpha_tex,&alpha_tex,&clip_tinted,&clip_tex,&tinted,&tex,&color})
                release_pipeline(*p);
            sceGxmShaderPatcherDestroy(patcher);
        }
        for(auto s:sync)if(s)sceGxmSyncObjectDestroy(s);
        clear_passes();aliases.clear();targets.clear();idle_targets.clear();compact_targets.clear();
        if(target)sceGxmDestroyRenderTarget(target);
        if(ctx)sceGxmDestroyContext(ctx);
        cache.clear();
        for(auto& stream:fixed_streams){stream.v.reset();stream.i.reset();}
        blocks.clear();
        for(auto& b:direct_buffers)b.reset();
        readback_buffer.reset();clear_scene_leases();
        if(mapped_pool)sceGxmUnmapMemory(mapped_pool);
        if(initialized)sceGxmTerminate();
    }
    bool idle()const noexcept{return !pending_scene;}
    void retire_scene()noexcept{
        pending_scene=false;graph_flight=false;
        for(unsigned i=0;i<flight_count;++i){
            auto& f=flights[i];if(f.generation)f.generation->complete=true;
            f=Flight{};
        }
        flight_count=0;completion.retire();
        for(auto& retired:pending_discards)if(retired){
            try{cache_retired(std::move(retired));}
            catch(...){retired.reset();} // optional cache only
        }
    }
    void finish_pending(){
        if(!pending_scene)return;
        // Nonblocking fast path only after direct surface and distinct
        // generation certification. Never wait indefinitely on a stamp.
        // Keep all scene leases until every active slot has completed.
        if(notification_certified&&completion.completed(flight_count)){
            ++notification_retired;retire_scene();return;
        }
        // A certified stamp is sufficient to retire exactly the same
        // immutable resources. A short adaptive sleep (not a spin) can
        // observe GPU completion without entering the heavier context
        // finish path. Back off aggressively on backend misses.
        if(notification_certified&&notification_poll_enabled&&notification_poll.admit()){
            ++notification_poll_tries;
            for(unsigned i=0;i<CompletionPollPolicy::attempts;++i){
                sceKernelDelayThread(CompletionPollPolicy::delay_us);
                if(completion.completed(flight_count)){
                    notification_poll.record(true);++notification_poll_hits;++notification_retired;retire_scene();return;
                }
            }
            notification_poll.record(false);
        }
        if(notification_certified)++notification_fallbacks;
        ++full_waits;sceGxmFinish(ctx);retire_scene();
    }
    void end_native_scene(const char* label){
        SceGxmNotification stamp{};
        if((notification_certified||notification_trial)&&completion.available()){
            stamp.value=completion.issue(flight_count);
            stamp.address=completion.address(flight_count);
            ++notification_issued;
        }
        check(sceGxmEndScene(ctx,nullptr,stamp.value?&stamp:nullptr),label);
        in_scene=false;
    }
    void finish_display(){drain_direct_scanout();if(ctx){++full_waits;sceGxmFinish(ctx);retire_scene();}}
    void finish_for_color(const Block& b){
        // Native CPU observation only depends on its producer. If the
        // current scene writes another color backing, it cannot mutate b.
        if(auto* producer=producing(b.data)){if(!observe_completed(*producer))finish_pending();}
        else if(pending_scene)++scoped_reads;
    }
    void mark_pending(SceGxmRenderTarget* rt,SceGxmColorSurface* output,bool graph=false){
        // Callers select the stream AFTER all potential fences.
        auto& f=flights[flight_count++];
        f.rt=rt;f.graph=graph;f.color=output?sceGxmColorSurfaceGetData(output):nullptr;
        f.textures.swap(scene_texture_leases);f.native.swap(scene_native_leases);f.compact.swap(scene_compact_leases);
        if(graph&&flight_count>1&&!graph_flight)++fixed_graph_queued;
        if(!graph&&flight_count>1&&!graph_flight)++fixed_queued;
        pending_scene=true;graph_flight=graph;flight_peak=std::max(flight_peak,flight_count);
        graph_queued+=graph&&flight_count>1;
    }
    void init(FILE* log=nullptr,bool movie_only=false){
        probe_log=log;
        SceGxmInitializeParams ip{};ip.displayQueueMaxPendingCount=1;ip.displayQueueCallback=display_callback;
        ip.displayQueueCallbackDataSize=sizeof(DisplayData);ip.parameterBufferSize=4*1024*1024;
        check(sceGxmInitialize(&ip),"GXM initialize");initialized=true;
        // Reserve CPU-only scanout addresses before any offscreen probe or
        // render target can publish a cached Vulkan surface at those addresses.
        // Never map these as GPU color surfaces or textures.
        try{
            for(unsigned i=0;i<2;++i)direct_buffers[i]=std::make_unique<Block>(display_pitch*height*4,
                SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,Map::cpu,SCE_GXM_MEMORY_ATTRIB_RW,true);
        }catch(const std::exception& e){
            for(auto& b:direct_buffers)b.reset();
            if(probe_log)std::fprintf(probe_log,"GPU DIRECT SCANOUT RESERVE %s\n",e.what());
        }
        auto& vdm=block(SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE);
        auto& vr=block(SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE);
        auto& fr=block(SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE);
        auto& fu=block(SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE,SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,Map::fragment);
        host_context.resize(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE);
        SceGxmContextParams cp{};cp.hostMem=host_context.data();cp.hostMemSize=host_context.size();
        cp.vdmRingBufferMem=vdm.data;cp.vdmRingBufferMemSize=vdm.bytes;
        cp.vertexRingBufferMem=vr.data;cp.vertexRingBufferMemSize=vr.bytes;
        cp.fragmentRingBufferMem=fr.data;cp.fragmentRingBufferMemSize=fr.bytes;
        cp.fragmentUsseRingBufferMem=fu.data;cp.fragmentUsseRingBufferMemSize=fu.bytes;cp.fragmentUsseRingBufferOffset=fu.offset;
        check(sceGxmCreateContext(&cp,&ctx),"GXM context");
        SceGxmRenderTargetParams rt{};rt.width=width;rt.height=height;rt.scenesPerFrame=1;
        rt.multisampleMode=SCE_GXM_MULTISAMPLE_NONE;rt.driverMemBlock=-1;
        check(sceGxmCreateRenderTarget(&rt,&target),"render target");
        for(unsigned i=0;i<2;++i){
            auto& b=block(display_pitch*height*4,SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW);
            framebuffers[i]=b.data;std::memset(b.data,0,b.bytes);
            check(sceGxmColorSurfaceInit(&colors[i],SCE_GXM_COLOR_FORMAT_A8B8G8R8,SCE_GXM_COLOR_SURFACE_LINEAR,
              SCE_GXM_COLOR_SURFACE_SCALE_NONE,SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT,width,height,display_pitch,b.data),"color surface");
            check(sceGxmSyncObjectCreate(&sync[i]),"frame sync");
        }
        uint32_t dw=(width+SCE_GXM_TILE_SIZEX-1)&~(SCE_GXM_TILE_SIZEX-1);
        uint32_t dh=(height+SCE_GXM_TILE_SIZEY-1)&~(SCE_GXM_TILE_SIZEY-1);
        auto& d=block(dw*dh*4,SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,Map::data,SCE_GXM_MEMORY_ATTRIB_RW,true);
        auto& s=block(dw*dh*4,SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,Map::data,SCE_GXM_MEMORY_ATTRIB_RW,true);
        check(sceGxmDepthStencilSurfaceInit(&depth,SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24,SCE_GXM_DEPTH_STENCIL_SURFACE_TILED,dw,d.data,s.data),"depth surface");
        sceGxmDepthStencilSurfaceSetBackgroundDepth(&depth,1.f);
        sceGxmDepthStencilSurfaceSetForceLoadMode(&depth,SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
        auto& pb=block(256*1024);auto& pv=block(64*1024,SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,Map::vertex);
        auto& pf=block(256*1024,SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,Map::fragment);
        SceGxmShaderPatcherParams sp{};sp.hostAllocCallback=patch_alloc;sp.hostFreeCallback=patch_free;
        sp.bufferMem=pb.data;sp.bufferMemSize=pb.bytes;sp.vertexUsseMem=pv.data;sp.vertexUsseMemSize=pv.bytes;sp.vertexUsseOffset=pv.offset;
        sp.fragmentUsseMem=pf.data;sp.fragmentUsseMemSize=pf.bytes;sp.fragmentUsseOffset=pf.offset;
        check(sceGxmShaderPatcherCreate(&sp,&patcher),"shader patcher");
        make_pipeline(color,color_v_gxp_start,color_f_gxp_start,false);
        make_pipeline(tex,texture_v_gxp_start,texture_f_gxp_start,true);
        // Cinematic presentation never executes guest shaders, targets or
        // readback. Do not run the complete graphics capability suite.
        if(movie_only){
            vertices=&block(4*sizeof(Vertex));indices=&block(6*sizeof(uint16_t));
            if(log)std::fprintf(log,"GPU MOVIE MINIMAL INIT\n");
            return;
        }
        make_pipeline(tinted,texture_v_gxp_start,texture_tint_f_gxp_start,true,&tex);
        // Optional generic GXP profiles. Registration and patching on the
        // actual GXM implementation are prerequisites, not assumptions.
        auto& clip_program=*reinterpret_cast<const SceGxmProgram*>(clip_uv_gxp);
        auto& alpha_program=*reinterpret_cast<const SceGxmProgram*>(alpha_tint_gxp);
        try{
            make_pipeline(clip_tex,clip_program,texture_f_gxp_start,true,nullptr,true,false,&tex);
            make_pipeline(clip_tinted,clip_program,texture_tint_f_gxp_start,true,&clip_tex,true,false,&tinted);
            caps.clip_uv=true;
        }catch(const std::exception& e){
            release_pipeline(clip_tinted);release_pipeline(clip_tex);
            if(log)std::fprintf(log,"GPU OPTIONAL CLIP GXP REJECT %s\n",e.what());
        }
        try{
            make_pipeline(alpha_tex,texture_v_gxp_start,alpha_program,true,&tex,false,true);
            caps.alpha_cut=true;
        }catch(const std::exception& e){
            release_pipeline(alpha_tex);
            if(log)std::fprintf(log,"GPU OPTIONAL ALPHA GXP REJECT %s\n",e.what());
        }
        if(caps.clip_uv&&caps.alpha_cut)try{
            make_pipeline(clip_alpha_tex,clip_program,alpha_program,true,&clip_tex,true,true,&alpha_tex);
            caps.clip_alpha_cut=true;
        }catch(const std::exception& e){
            release_pipeline(clip_alpha_tex);
            if(log)std::fprintf(log,"GPU OPTIONAL CLIP ALPHA GXP REJECT %s\n",e.what());
        }
        try{
            make_pipeline(float_color,*reinterpret_cast<const SceGxmProgram*>(clip_color_gxp),
                *reinterpret_cast<const SceGxmProgram*>(float_color_f_gxp),false,nullptr,true);
            caps.float_color=true;
        }catch(const std::exception& e){
            release_pipeline(float_color);
            if(log)std::fprintf(log,"GPU OPTIONAL CLIP COLOR GXP REJECT %s\n",e.what());
        }
        auto& affine_program=*reinterpret_cast<const SceGxmProgram*>(affine_texture_gxp);
        try{
            make_pipeline(affine_tex,texture_v_gxp_start,affine_program,true,&tex,false,false,nullptr,true);
            caps.affine_texture=true;
        }catch(const std::exception& e){
            release_pipeline(affine_tex);
            if(log)std::fprintf(log,"GPU OPTIONAL AFFINE GXP REJECT %s\n",e.what());
        }
        if(caps.clip_uv&&caps.affine_texture)try{
            make_pipeline(clip_affine_tex,clip_program,affine_program,true,&clip_tex,true,false,&affine_tex,true);
            caps.clip_affine_texture=true;
        }catch(const std::exception& e){
            release_pipeline(clip_affine_tex);
            if(log)std::fprintf(log,"GPU OPTIONAL CLIP AFFINE GXP REJECT %s\n",e.what());
        }
        const unsigned char* const fs[]={dual_mul_gxp,dual_min_gxp,dual_max_gxp,triple_poly_gxp};
        for(unsigned i=0;i<dual.size();++i)try{
            make_pipeline(dual[i],*reinterpret_cast<const SceGxmProgram*>(i==3?triple_uv_gxp:dual_uv_gxp),
                *reinterpret_cast<const SceGxmProgram*>(fs[i]),true,nullptr,true,false,nullptr,false,true,i==3);
            caps.texture_combine_mask|=uint8_t(1u<<(i+1));
        }catch(const std::exception& e){
            release_pipeline(dual[i]);
            if(log)std::fprintf(log,"GPU OPTIONAL DUAL GXP %u REJECT %s\n",i+1,e.what());
        }
        vertices=&block((max_vertices+4)*sizeof(Vertex));indices=&block((max_indices+6)*sizeof(uint16_t));
        texels=&block(1024*1024*4);
        certify_readback();
        probe_native_views();
        probe_physical_grids();
        // A profile accepted by the patcher may still have an incompatible
        // interpolator or output layout. Exercise real GXM on a tiny
        // independently authored texture before enabling title draws.
        if(caps.clip_uv){
            caps.clip_uv=probe_profile(true,false,false)&&probe_profile(true,false,true);
            if(!caps.clip_uv)caps.clip_alpha_cut=false;
        }
        if(caps.alpha_cut){
            caps.alpha_cut=probe_profile(false,true,true);
            if(!caps.alpha_cut)caps.clip_alpha_cut=false;
        }
        if(caps.clip_alpha_cut)caps.clip_alpha_cut=probe_profile(true,true,true);
        if(caps.float_color)caps.float_color=probe_float_color();
        if(caps.affine_texture)caps.affine_texture=probe_profile(false,false,true,true);
        if(caps.clip_affine_texture)caps.clip_affine_texture=caps.clip_uv&&caps.affine_texture&&probe_profile(true,false,true,true);
        caps.affine_wide=caps.affine_texture&&probe_profile(false,false,true,true,true);
        caps.clip_affine_wide=caps.clip_affine_texture&&caps.affine_wide&&probe_profile(true,false,true,true,true);
        for(unsigned i=1;i<=dual.size();++i)if(caps.texture_combine_mask&(1u<<i)){
            if(probe_dual(TextureCombine(i),false,Filter::point,log))caps.texture_combine_point_flat_mask|=uint8_t(1u<<i);
            if(probe_dual(TextureCombine(i),true,Filter::point,log))caps.texture_combine_point_mask|=uint8_t(1u<<i);
            if(probe_dual(TextureCombine(i),false,Filter::linear,log))caps.texture_combine_flat_mask|=uint8_t(1u<<i);
            if(!probe_dual(TextureCombine(i),true,Filter::linear,log))caps.texture_combine_mask&=uint8_t(~(1u<<i));
            const unsigned all=i==unsigned(TextureCombine::triple_poly)?7:3;
            for(unsigned pattern=1;pattern<all;++pattern){
                if(probe_dual(TextureCombine(i),false,Filter::linear,log,pattern))caps.mixed_flat[i-1]|=uint8_t(1u<<pattern);
                if(probe_dual(TextureCombine(i),true,Filter::linear,log,pattern))caps.mixed_perspective[i-1]|=uint8_t(1u<<pattern);
            }
            if(log)std::fprintf(log,"GPU MIXED PROFILES op=%u flat=%02x perspective=%02x\n",i,caps.mixed_flat[i-1],caps.mixed_perspective[i-1]);
        }
        probe_graph_abi(false,Filter::point,false,32,32,nullptr,true);
        probe_graph_abi(true,Filter::point);
        probe_graph_abi(false,Filter::linear);
        probe_graph_abi(true,Filter::linear);
        probe_graph_abi(true,Filter::point,true);
        probe_graph_abi(true,Filter::linear,true);
        // Self-test programs aren't title pipeline entries and must not
        // occupy the bounded live graph cache.
        finish_pending();
        for(auto& p:graph_cache)release_graph(*p);
        graph_cache.clear();
        pool_direct_enabled=probe_pooled_textures();
        probe_compact_textures();
        certify_layer_restore();
        certify_depth_seed();
        certify_notifications();
        certify_fixed_queue();
        certify_fixed_preserve_queue();
        certify_draw_runs();
        certify_detached_depth();
        certify_cross_target_replay();
        certify_preview_scale();
        certify_preview_virtual();
        if(detached_depth_certified){
            graph_detach_trial=true;
            const bool independent=probe_graph_abi(false,Filter::point,false,32,32,nullptr,false,true);
            const bool dependent=probe_graph_abi(true,Filter::linear,true,64,64,nullptr,false,true);
            graph_detach_trial=false;graph_detach_certified=independent&&dependent;
            if(log)std::fprintf(log,"GPU GRAPH DETACHED PROBE pass=%u independent=%u dependent=%u\n",unsigned(graph_detach_certified),unsigned(independent),unsigned(dependent));
            finish_pending();clear_passes();
            for(auto& p:graph_cache)release_graph(*p);
            graph_cache.clear();
        }
        notification_poll_enabled=notification_certified;
        if(log){std::fprintf(log,"GPU POOLED TEXTURE PROBE pass=%u\n",unsigned(pool_direct_enabled));std::fflush(log);}
        if(log){std::fprintf(log,"GPU NATIVE PROFILES clip_uv=%u alpha_cut=%u clip_alpha_cut=%u float_color=%u affine=%u clip_affine=%u dual_mask=%u affine_wide=%u clip_affine_wide=%u dual_flat_mask=%u combine_point=%u combine_point_flat=%u\n",
            unsigned(caps.clip_uv),unsigned(caps.alpha_cut),unsigned(caps.clip_alpha_cut),unsigned(caps.float_color),unsigned(caps.affine_texture),unsigned(caps.clip_affine_texture),unsigned(caps.texture_combine_mask),unsigned(caps.affine_wide),unsigned(caps.clip_affine_wide),unsigned(caps.texture_combine_flat_mask),unsigned(caps.texture_combine_point_mask),unsigned(caps.texture_combine_point_flat_mask));std::fflush(log);}
    }
    void probe_native_views(){
        if(!readback_certified)return;
        const TargetSpec a{0,8,32,32,32,0},b{16,24,32,32,32,0};
        for(unsigned j=0;j<view_swizzles.size();++j){
            bool passed=false;
            try{
                Texture input{32,32,RenderPixels(1024)};
                for(unsigned i=0;i<input.rgba.size();++i)
                    input.rgba[i]=uint32_t(i*19&255)|uint32_t(i*31&255)<<8|uint32_t(i*47&255)<<16|uint32_t(i*13&255)<<24;
                submit(a,texture_frame(input),false);auto original=capture(a,true);
                const auto sw=view_swizzles[j];
                auto transform=[sw](uint32_t word){
                    uint32_t out=0;
                    for(unsigned k=0;k<4;++k){auto lane=(sw>>(3*k))&7;
                        out|=(lane<4?((word>>(8*lane))&255):lane==5?255u:0u)<<(8*k);}
                    return out;
                };
                auto image=std::make_shared<Texture>();image->width=32;image->height=32;
                image->deferred=std::make_shared<DeferredTexturePixels>(1024,[original,transform]{
                    RenderPixels out;out.reserve(1024);for(auto word:original->pixels())out.push_back(transform(word));return out;
                },original,sw);
                view_mask|=1u<<j;
                const auto before=native_view_bindings;
                submit(b,texture_frame(image),false);auto got=snapshot(b);
                for(auto& x:input.rgba)x=transform(x);
                passed=got.rgba==input.rgba&&native_view_bindings==before+1&&!image->cpu_resident();
            }catch(const std::exception&){if(in_scene)throw;}
            finish_pending();if(find(b))discard(b);if(find(a))discard(a);
            if(!passed)view_mask&=~(1u<<j);
            if(probe_log)std::fprintf(probe_log,"GPU NATIVE VIEW PROBE swizzle=%03x pass=%u\n",view_swizzles[j],unsigned(passed));
        }
    }
    static TargetSpec grid_spec(unsigned aa,unsigned w,unsigned h){
        const unsigned sx=aa==2,sy=aa!=0;
        return {0,1024,w>>sx,w>>sx,h>>sy,uint8_t(aa)};
    }
    // Use an independently generated nonuniform producer, and verify the
    // exact point-sampled physical grid against CPU address arithmetic.
    // The producer remains an immutable native generation.
    bool grid_trial(unsigned src_aa,unsigned dst_aa,unsigned w,unsigned h,bool native,
                    uint64_t* elapsed=nullptr,uint64_t* wait=nullptr,bool fine=true){
        const auto a=grid_spec(src_aa,w,h),b=grid_spec(dst_aa,w,h);
        const unsigned sx=src_aa==2,sy=src_aa!=0,dx=dst_aa==2,dy=dst_aa!=0;
        Texture pattern{a.width,a.height,RenderPixels(size_t(a.width)*a.height)};
        for(unsigned y=0;y<a.height;++y)for(unsigned x=0;x<a.width;++x){
            const auto px=fine?x:x/8,py=fine?y:y/8;
            pattern.rgba[size_t(y)*a.width+x]=0xff000000u|((px*19+py*31)&255u)|(((px*7+py*17)&255u)<<8)|(((px*11+py*23)&255u)<<16);
        }
        auto overlay=clear_frame(0);
        overlay.draws[0].color_mask=0;overlay.draws[0].depth_write=false;overlay.draws[0].depth=Depth::always;
        auto begin=PerfClock::now();
        submit(a,texture_frame(pattern),false,{},true);
        const auto producer_pixels=snapshot(a);
        unsigned producer_mismatch=0;
        for(size_t n=0;n<pattern.rgba.size();++n)producer_mismatch+=producer_pixels.rgba[n]!=pattern.rgba[n];
        auto original=capture(a,true);
        EdramBacking backing;
        if(!backing.publish_color(a,original))throw std::runtime_error("grid producer publish");
        discard(a);
        bool all=false;
        auto logical=backing.prepare_color(b,&all);
        if(!logical||!logical->deferred||!logical->deferred->physical_view())throw std::runtime_error("grid view missing");
        const auto before=grid_restore_bindings;
        if(!native){
            // True old path: reconstruct the physical EDRAM grid, not
            // merely the new view's cheaper CPU remap.
            backing.materialize_range(a.color_base,target_tiles(a));
            RenderPixels pixels(size_t(b.width)*b.height);
            for(unsigned y=0;y<b.height;++y)for(unsigned x=0;x<b.width;++x)
                pixels[size_t(y)*b.width+x]=backing.read(edram_sample_address(b,false,x,y),0xff000000u);
            logical=std::make_shared<const Texture>(b.width,b.height,std::move(pixels));
        }
        submit(b,overlay,false,{},true,{},logical);
        auto recorded=PerfClock::now();finish_pending();auto done=PerfClock::now();
        if(elapsed)*elapsed=std::chrono::duration_cast<std::chrono::microseconds>(done-begin).count();
        if(wait)*wait=std::chrono::duration_cast<std::chrono::microseconds>(done-recorded).count();
        bool pass=!native||(grid_restore_bindings==before+1&&!logical->cpu_resident()&&!original->cpu_resident());
        const auto got=snapshot(b);
        unsigned mismatches=0;
        for(unsigned y=0;y<b.height;++y)for(unsigned x=0;x<b.width;++x){
            auto expected=producer_pixels.rgba[size_t((y<<dy)>>sy)*a.width+((x<<dx)>>sx)];
            auto actual=got.rgba[size_t(y)*b.width+x];
            if(actual!=expected){
                if(!mismatches&&probe_log)std::fprintf(probe_log,"GPU GRID PIXEL src=%u dst=%u xy=%u,%u actual=%08x expected=%08x\n",src_aa,dst_aa,x,y,actual,expected);
                ++mismatches;
            }
        }
        if(probe_log&&native)std::fprintf(probe_log,"GPU GRID PARITY src=%u dst=%u producer_mismatch=%u mismatch=%u native_bind=%u\n",
            src_aa,dst_aa,producer_mismatch,mismatches,unsigned(grid_restore_bindings==before+1));
        discard(b);return pass&&!producer_mismatch&&!mismatches;
    }
    void probe_physical_grids(){
        if(!readback_certified)return;
        for(unsigned a=0;a<3;++a)for(unsigned b=0;b<3;++b)if(a!=b){
            const unsigned x=unsigned(int(b==2)-int(a==2)+1),y=unsigned(int(b!=0)-int(a!=0)+1);
            const unsigned bit=1u<<(x+3*y);
            bool pass=false;physical_grid_mask|=bit;
            try{const bool coarse=grid_trial(a,b,80,32,true,nullptr,nullptr,false);
                const bool fine=grid_trial(a,b,80,32,true);pass=coarse&&fine;}
            catch(const std::exception& e){
                if(in_scene)throw;
                if(probe_log)std::fprintf(probe_log,"GPU GRID REJECT %s\n",e.what());
            }
            finish_pending();
            for(auto spec:{grid_spec(a,80,32),grid_spec(b,80,32)})if(find(spec))discard(spec);
            if(!pass)physical_grid_mask&=~bit;
            if(probe_log)std::fprintf(probe_log,"GPU GRID PROBE src=%u dst=%u pass=%u\n",a,b,unsigned(pass));
        }
    }
#if !defined(VITA_RECOMP_LOCAL_AOT)
    // Streaming source, Xenos tile/endian ingestion, real native upload,
    // draw and finish. No game assets, host-only timing or fake FPS.
    void benchmark_compact_ingestion(FILE* out){
        constexpr unsigned w=640,h=480;
        const TargetSpec spec{0,1024,320,320,240,0};
        GuestMemory mem(8*1024*1024);PhysicalArena arena(mem);GpuRing ring(mem,arena);
        const auto address=arena.allocate(2*1024*1024,0x20000004,0,0x1fffffff,4096);
        if(!address)throw std::runtime_error("compact bench arena");
        const uint32_t physical=arena.physical_address(address);
        const auto saved=certified_compact_profiles();
        struct Reset {uint32_t mask;~Reset(){certify_compact_profiles(mask);}} reset{saved};
        for(auto fmt:{TextureFormat::r8,TextureFormat::rg8,TextureFormat::bc1,TextureFormat::bc2,TextureFormat::bc3}){
            TextureFetch f{};f.physical=physical;f.width=w;f.height=h;f.pitch=w;f.tiled=true;f.endian=2;f.format=fmt;
            f.swizzle=fmt==TextureFormat::rg8?0x908u:0x688u;
            auto profile=compact_profile(f);if(!profile)continue;
            auto span=texture_extent(f);
            auto* raw=ring.physical_write(physical,span);
            for(unsigned n=0;n<span;++n)raw[n]=uint8_t(n*11+(n/31)*17);
            RenderPixels baseline;
            for(bool compact:{false,true}){
                if(compact&&!(saved&(1u<<unsigned(*profile)))){
                    std::fprintf(out,"ingest_%u_native,320,240,0,0,0,0,0,0,0,UNAVAILABLE\n",unsigned(fmt));continue;
                }
                certify_compact_profiles(compact?saved:0);
                std::array<uint64_t,7> total{},ingest{},waits{};
                bool exact=true;auto before=full_waits;auto binds=compact_bindings;
                for(unsigned n=0;n<total.size();++n){
                    raw=ring.physical_write(physical,span);
                    raw[0]=uint8_t(19*n); // fresh immutable generation
                    const auto begin=PerfClock::now();
                    auto image=read_texture_for_gpu(ring,f);
                    const auto decoded=PerfClock::now();
                    submit(spec,texture_frame(image),false);
                    const auto recorded=PerfClock::now();finish_pending();
                    const auto done=PerfClock::now();
                    total[n]=std::chrono::duration_cast<std::chrono::microseconds>(done-begin).count();
                    ingest[n]=std::chrono::duration_cast<std::chrono::microseconds>(decoded-begin).count();
                    waits[n]=std::chrono::duration_cast<std::chrono::microseconds>(done-recorded).count();
                    if(n==total.size()-1){
                        auto got=snapshot(spec).rgba;
                        if(!compact)baseline=std::move(got);else exact=got==baseline&&!image->cpu_resident();
                    }
                    discard(spec);
                }
                if(compact)exact&=compact_bindings>=binds+total.size();
                std::sort(total.begin(),total.end());std::sort(ingest.begin(),ingest.end());std::sort(waits.begin(),waits.end());
                std::fprintf(out,"ingest_%u_%s,320,240,7,1,%llu,%llu,%llu,%u,0,%s\n",unsigned(fmt),compact?"native":"cpu",
                    (unsigned long long)total[3],(unsigned long long)total[6],(unsigned long long)waits[3],unsigned(full_waits-before),exact?"PASS":"FAIL");
                if(probe_log)std::fprintf(probe_log,"BENCH COMPACT fmt=%u native=%u ingest_median_us=%llu packed_binds=%u total_median_us=%llu\n",
                    unsigned(fmt),unsigned(compact),(unsigned long long)ingest[3],unsigned(compact_bindings-binds),(unsigned long long)total[3]);
            }
            std::fflush(out);
        }
    }
#endif
    void benchmark_physical_grids(FILE* out){
        for(auto direction:{std::pair{2u,0u},std::pair{0u,2u}}){
            const auto [a,b]=direction;
            const auto target=grid_spec(b,640,480);
            const unsigned x=unsigned(int(b==2)-int(a==2)+1),y=unsigned(int(b!=0)-int(a!=0)+1);
            for(bool native:{false,true}){
                if(native&&!(physical_grid_mask&(1u<<(x+3*y)))){
                    std::fprintf(out,"grid_%u_to_%u_gpu,%u,%u,0,0,0,0,0,0,0,UNAVAILABLE\n",a,b,target.width,target.height);continue;
                }
                std::array<uint64_t,7> times{},waits{};bool pass=true;
                auto before=full_waits;
                for(unsigned i=0;i<times.size();++i)
                    pass&=grid_trial(a,b,640,480,native,&times[i],&waits[i]);
                std::sort(times.begin(),times.end());std::sort(waits.begin(),waits.end());
                std::fprintf(out,"grid_%u_to_%u_%s,%u,%u,7,2,%llu,%llu,%llu,%u,0,%s\n",a,b,native?"gpu":"cpu",target.width,target.height,
                    (unsigned long long)times[3],(unsigned long long)times[6],(unsigned long long)waits[3],
                    unsigned(full_waits-before),pass?"PASS":"FAIL");
                if(probe_log){
                    SceKernelFreeMemorySizeInfo mem{};mem.size=sizeof(mem);
                    const int rc=sceKernelGetFreeMemorySize(&mem);
                    std::fprintf(probe_log,"BENCH GRID MEMORY src=%u dst=%u native=%u rc=%08x user=%u cdram=%u\n",a,b,unsigned(native),unsigned(rc),unsigned(mem.size_user),unsigned(mem.size_cdram));
                }
                std::fflush(out);
            }
        }
    }
    // GPU format verification, not merely descriptor construction. A
    // failed profile remains on the exact ordinary decode/upload path.
    void probe_compact_textures(){
        certify_compact_profiles(0);compact_bind_mask=compact_linear_mask=0;
        if(!pool_direct_enabled||!readback_certified)return;
        const TargetSpec spec{0,8,32,32,32,0};
        auto lanes=[](unsigned r,unsigned g,unsigned b,unsigned a){return uint16_t(r|(g<<3)|(b<<6)|(a<<9));};
        const uint16_t components[]={lanes(0,4,4,4),lanes(0,5,5,5),lanes(0,0,0,0),
            lanes(0,0,0,4),lanes(0,0,0,5),lanes(4,4,4,0),lanes(5,5,5,0),
            lanes(0,1,4,4),lanes(0,0,0,1),lanes(1,1,1,0),lanes(0,1,0,1),lanes(1,0,4,4),lanes(0,1,4,5)};
        for(unsigned i=0;i<unsigned(CompactProfile::count);++i){
            bool pass=false,linear_pass=false;unsigned mismatches=0,linear_mismatches=0;
            try{
                auto p=std::make_shared<CompactTexture>();p->profile=CompactProfile(i);
                p->width=32;p->height=32;p->force_alpha=false;
                // Small test textures previously used the ordinary heap
                // (<64 KiB), so all compact binds missed before sampling.
                // Charge real mapped storage without changing logical pitch.
                p->bytes.reserve(64*1024);
                if(i<unsigned(CompactProfile::bc1)){
                    p->format=i<unsigned(CompactProfile::rg00)?TextureFormat::r8:TextureFormat::rg8;
                    auto unit=texture_unit(p->format);p->pitch=32*unit;p->swizzle=components[i];
                    p->bytes.resize(32*p->pitch);
                    for(unsigned y=0;y<32;++y)for(unsigned x=0;x<32;++x){
                        auto* q=p->bytes.data()+y*p->pitch+x*unit;
                        q[0]=uint8_t((x/8)*53+(y/8)*17+13);
                        if(unit==2)q[1]=uint8_t((x/8)*11+(y/8)*47+91);
                    }
                }else{
                    unsigned n=i-unsigned(CompactProfile::bc1);
                    p->format=TextureFormat(unsigned(TextureFormat::bc1)+n/2);
                    p->swizzle=0x688;p->force_alpha=bool(n&1);
                    auto unit=texture_unit(p->format);p->pitch=8*unit;p->bytes.resize(8*p->pitch);
                    for(unsigned y=0;y<8;++y)for(unsigned x=0;x<8;++x){
                        auto* block=p->bytes.data()+y*p->pitch+x*unit;
                        // Distinct 565 endpoints, interpolation codes, alpha
                        // selectors and transparent BC1 mode, all constant
                        // across adjacent 8x8 cells for reduced-scale devices.
                        const unsigned cell=x/2+4*(y/2);
                        if(p->format==TextureFormat::bc2)std::fill_n(block,8,uint8_t((cell&15)*17));
                        if(p->format==TextureFormat::bc3){
                            block[0]=cell&1?21:211;block[1]=cell&1?231:17;
                            uint64_t codes=0;for(unsigned a=0;a<16;++a)codes|=uint64_t(cell%8)<<(a*3);
                            for(unsigned a=0;a<6;++a)block[a+2]=uint8_t(codes>>(8*a));
                        }
                        auto* c=block+(p->format==TextureFormat::bc1?0:8);
                        uint16_t first=cell&1?0x18a3:0xf761,second=cell&1?0xd495:0x055c;
                        c[0]=uint8_t(first);c[1]=uint8_t(first>>8);c[2]=uint8_t(second);c[3]=uint8_t(second>>8);
                        std::fill_n(c+4,4,uint8_t((cell%4)*85));
                    }
                }
                auto expected=decode_texture_linear(p->bytes.data(),p->bytes.size(),p->width,p->height,p->format,p->pitch);
                for(auto& value:expected.rgba){
                    if(p->force_alpha)value|=0xff000000u;
                    value=swizzle_rgba8(value,p->swizzle);
                }
                auto image=make_compact_texture(p);
                compact_bind_mask|=1u<<i;
                auto count=compact_bindings;
                submit(spec,texture_frame(image),false);
                auto got=snapshot(spec);
                if(compact_bindings==count&&probe_log)std::fprintf(probe_log,"GPU COMPACT UNEXERCISED profile=%u mapped=%u\n",i,unsigned(!image->cpu_resident()));
                for(size_t n=0;n<got.rgba.size();++n)if(got.rgba[n]!=expected.rgba[n]){
                    if(mismatches<1&&probe_log)std::fprintf(probe_log,"GPU COMPACT PIXEL profile=%u index=%u actual=%08x expected=%08x\n",i,unsigned(n),got.rgba[n],expected.rgba[n]);
                    ++mismatches;
                }
                pass=!mismatches&&compact_bindings>count&&!image->cpu_resident();
                if(pass){
                    pass=false; // Challenge must complete successfully.
                    auto challenge=std::make_shared<CompactTexture>(*p);
                    challenge->bytes.reserve(64*1024);
                    for(unsigned n=0;n<challenge->bytes.size();++n)
                        challenge->bytes[n]=uint8_t((n*137u+n/11u*29u)^0x93u);
                    auto reference=std::make_shared<const Texture>(make_compact_texture(challenge)->cpu_copy());
                    auto sampled=[&](std::shared_ptr<const Texture> t,bool linear){
                        auto frame=texture_frame(std::move(t));frame.draws[0].filter=linear?Filter::linear:Filter::point;
                        for(auto& vertex:frame.vertices){vertex.u+=.25f/32;vertex.v+=.25f/32;}
                        submit(spec,frame,false);return snapshot(spec).rgba;
                    };
                    auto actual=make_compact_texture(challenge);
                    auto want=sampled(reference,false);
                    auto before=compact_bindings;auto got=sampled(actual,false);
                    for(size_t n=0;n<got.size();++n)mismatches+=got[n]!=want[n];
                    pass=!mismatches&&compact_bindings>before&&!actual->cpu_resident();
                    if(pass){
                        // Sampling interpolation may differ for compact
                        // formats. A failed linear challenge must not
                        // disable separately certified exact point fetches.
                        compact_linear_mask|=1u<<i;
                        actual=make_compact_texture(challenge);
                        want=sampled(reference,true);
                        before=compact_bindings;got=sampled(actual,true);
                        for(size_t n=0;n<got.size();++n)linear_mismatches+=got[n]!=want[n];
                        linear_pass=!linear_mismatches&&compact_bindings>before&&!actual->cpu_resident();
                    }
                }
            }catch(const std::exception& e){
                if(in_scene)throw;
                if(probe_log)std::fprintf(probe_log,"GPU COMPACT REJECT profile=%u %s\n",i,e.what());
            }
            finish_pending();if(find(spec))discard(spec);
            if(!pass)compact_bind_mask&=~(1u<<i);
            if(!pass||!linear_pass)compact_linear_mask&=~(1u<<i);
            if(probe_log)std::fprintf(probe_log,"GPU COMPACT PROBE profile=%u point=%u linear=%u point_mismatch=%u linear_mismatch=%u\n",
                i,unsigned(pass),unsigned(pass&&linear_pass),mismatches,linear_mismatches);
        }
        certify_compact_profiles(compact_bind_mask);
        if(probe_log){std::fprintf(probe_log,"GPU COMPACT MASK point=%05x linear=%05x\n",compact_bind_mask,compact_linear_mask);std::fflush(probe_log);}
    }
    bool probe_pooled_textures(){
        // Device gate: two distinct, nonuniform CPU-authored pool textures
        // must agree with the independent reference sampling, not merely
        // pass descriptor initialization. Mapping or parity failure leaves
        // the exact existing upload route enabled.
        const TargetSpec spec{0,8,32,32,32,0};
        pool_probe_active=true;bool passed=true;
        try{
            for(unsigned phase=0;phase<2;++phase){
                Texture tex{128,128,RenderPixels(128*128)};
                for(unsigned y=0;y<128;++y)for(unsigned x=0;x<128;++x)
                    tex.rgba[y*128+x]=0xff000000u|(((x/16)*37+(y/16)*19+phase*47)&255)|
                        ((((x/16)*11+(y/16)*43+phase*53)&255)<<8)|((((x/16)*29+(y/16)*17+phase*31)&255)<<16);
                auto f=texture_frame(std::make_shared<const Texture>(std::move(tex)));
                // Low-frequency cells keep interior parity meaningful at reduced
                // emulator rendering resolution. Samples below avoid cell edges.
                const auto binds=pool_direct_bindings;
                submit(spec,f,false);
                const auto got=snapshot(spec).rgba,want=reference_draw(f,32,32);
                passed&=pool_direct_bindings>binds;
                unsigned mismatches=0;
                for(unsigned y=2;y<30;y+=4)for(unsigned x=2;x<30;x+=4){
                    if(got[y*32+x]!=want[y*32+x]){
                        if(probe_log&&mismatches<3)std::fprintf(probe_log,"GPU POOL PIXEL xy=%u,%u actual=%08x expected=%08x\n",x,y,got[y*32+x],want[y*32+x]);
                        ++mismatches;
                    }
                }
                passed&=mismatches==0;
                if(probe_log)std::fprintf(probe_log,"GPU POOL PARITY generation=%u mismatches=%u direct=%u\n",
                    phase,mismatches,unsigned(pool_direct_bindings>binds));
            }
        }catch(const std::exception& e){
            if(in_scene)throw;
            passed=false;if(probe_log)std::fprintf(probe_log,"GPU POOL PROBE REJECT %s\n",e.what());
        }
        if(find(spec))discard(spec);
        pool_probe_active=false;return passed;
    }
    bool probe_dual(TextureCombine combine,bool perspective,Filter filter,FILE* log,unsigned mixed=0){
        const TargetSpec spec{0,8,32,32,32,0};
        try{
            Frame f=texture_frame(Texture{2,2,{0xff2040ff,0x80f02080,0x4060c080,0xffe0c050}});
            f.textures.push_back(std::make_shared<const Texture>(Texture{2,2,{0x4080e0f0,0x80c08020,0xff3060e0,0x40ff4080}}));
            auto& d=f.draws[0];d.clip_position=true;d.texture_combine=combine;d.second_texture_slot=1;
            d.filter=mixed?((mixed&1)?Filter::linear:Filter::point):filter;
            d.second_filter=mixed?((mixed&2)?Filter::linear:Filter::point):filter;
            d.second_u=Address::repeat;
            for(auto& v:f.vertices){
                // Offset point queries away from exact texel boundaries.
                if(filter==Filter::point||mixed){v.u=v.u*.83f+.07f;v.v=v.v*.83f+.09f;}
                v.float_rgba={v.u,v.v,1.25f-v.u,v.v*.5f+.25f};
                v.aux_uv={v.v*.7f+.11f,1-v.u,0,0};
            }
            if(combine==TextureCombine::triple_poly){
                f.textures.push_back(std::make_shared<const Texture>(Texture{2,2,{0xff1090e0,0xef20e070,0x7040f010,0xffa01040}}));
                d.third_texture_slot=2;d.third_filter=mixed?((mixed&4)?Filter::linear:Filter::point):filter;
                d.texture_poly[0]={.03f,.05f,.07f,.11f};
                d.texture_poly[1]={.15f,.2f,.25f,.3f};
                d.texture_poly[2]={.35f,.25f,.15f,.2f};
                d.texture_poly[3]={.3f,.4f,.25f,.1f};
                d.texture_poly[4]={.05f,.07f,.1f,.05f};
                d.texture_poly[5]={.12f,.05f,.15f,.08f};
                d.texture_poly[6]={.07f,.04f,.05f,.03f};
                d.texture_poly[7]={.01f,.02f,.03f,.01f};
                d.texture_poly[8]={.02f,.03f,.04f,.05f};
                d.texture_poly[9]={.02f,.01f,.02f,.01f};
            }
            if(perspective){auto& v=f.vertices[2];v.x*=2;v.y*=2;v.z*=2;v.w=2;}
            submit(spec,f,false);
            auto got=snapshot(spec).rgba,want=reference_draw(f,32,32);discard(spec);
            unsigned compared=0;
            for(unsigned y=3;y<29;y+=4)for(unsigned x=3;x<29;x+=4){
                auto i=y*32+x;
                for(unsigned lane=0;lane<4;++lane)
                    if(std::abs(int((got[i]>>(lane*8))&255)-int((want[i]>>(lane*8))&255))>3){
                        if(log)std::fprintf(log,"GPU PROBE COMBINE op=%u perspective=%u filter=%u mixed=%u xy=%u,%u actual=%08x expected=%08x\n",unsigned(combine),unsigned(perspective),unsigned(filter),mixed,x,y,got[i],want[i]);
                        return false;
                    }
                ++compared;
            }
            return compared>=12;
        }catch(const std::exception&){
            if(in_scene)throw;
            if(find(spec))discard(spec);
            return false;
        }
    }
    bool probe_float_color(){
        const TargetSpec spec{0,8,32,32,32,0};
        try{
            auto frame=clear_frame(0xff171717);auto& d=frame.draws[0];d.clip_position=d.float_color=true;
            const ShaderVec colors[]={{.13f,.81f,.29f,1.f},{.93f,.19f,.4f,.74f},{.31f,.46f,.89f,.61f},{.22f,.67f,.39f,.84f}};
            for(unsigned i=0;i<4;++i)frame.vertices[i].float_rgba=colors[i];
            auto& v=frame.vertices[2];v.x*=2;v.y*=2;v.z*=2;v.w=2;
            submit(spec,frame,false);
            auto got=snapshot(spec).rgba,want=reference_draw(frame,32,32);discard(spec);
            for(unsigned y=3;y<29;y+=4)for(unsigned x=3;x<29;x+=4)
                for(unsigned lane=0;lane<4;++lane)
                    if(std::abs(int((got[y*32+x]>>(lane*8))&255)-int((want[y*32+x]>>(lane*8))&255))>3)return false;
            return true;
        }catch(const std::exception&){
            if(in_scene)throw;
            if(find(spec))discard(spec);
            return false;
        }
    }
    bool probe_profile(bool clip,bool alpha,bool tint,bool affine=false,bool wide=false){
        const TargetSpec spec{0,8,32,32,32,0};
        try{
            Frame frame=clear_frame(0xff171717);
            auto quad=texture_frame(Texture{2,2,{0xff2030f0,0x0020d040,0xffe04030,0x20b040d0}});
            frame.texture=std::move(quad.texture);
            auto& d=quad.draws.front();d.first=uint32_t(frame.indices.size());
            d.clip_position=clip;d.tinted=tint;d.tint=tint?ShaderVec{.5f,1,1,1}:ShaderVec{1,1,1,1};
            if(affine){d.affine_texture=true;d.tint={-.5f,.5f,.25f,.75f};d.texture_bias={.75f,.25f,.5f,.125f};}
            if(wide){d.tint={2.f,-2.f,1.5f,.75f};d.texture_bias={-.25f,1.5f,-.125f,.125f};}
            if(alpha){d.alpha_test=Depth::greater_equal;d.alpha_ref=.5f;}
            if(clip){
                auto& v=quad.vertices[2];v.x*=2;v.y*=2;v.z*=2;v.w=2;
            }
            uint16_t base=uint16_t(frame.vertices.size());
            for(auto i:quad.indices)frame.indices.push_back(base+i);
            frame.vertices.insert(frame.vertices.end(),quad.vertices.begin(),quad.vertices.end());
            frame.draws.push_back(d);
            submit(spec,frame,false);
            auto got=snapshot(spec);auto want=reference_draw(frame,32,32);discard(spec);
            size_t compared=0;
            for(unsigned y=3;y<29;y+=4)for(unsigned x=3;x<29;x+=4){
                size_t i=y*32+x;auto p=want[i];
                // Exclude point-filter transition pixels (subpixel
                // raster precision can differ at exact texel boundaries).
                if(want[i-1]!=p||want[i+1]!=p||want[i-32]!=p||want[i+32]!=p)continue;
                ++compared;
                for(unsigned lane=0;lane<4;++lane)
                    if(std::abs(int((p>>(lane*8))&255)-int((got.rgba[i]>>(lane*8))&255))>2){
                        if(probe_log)std::fprintf(probe_log,"GPU PROBE PROFILE clip=%u alpha=%u tint=%u affine=%u wide=%u xy=%u,%u actual=%08x expected=%08x\n",unsigned(clip),unsigned(alpha),unsigned(tint),unsigned(affine),unsigned(wide),x,y,got.rgba[i],p);
                        return false;
                    }
            }
            return compared>=12;
        }catch(const std::exception&){
            if(in_scene)throw; // do not reuse a broken command stream
            if(find(spec))discard(spec);
            return false;
        }
    }
    // Additional fixed scenes may overlap only after independent scene
    // certification. Each recorded scene owns immutable geometry until
    // retirement; legacy texture storage and same-target dependencies
    // retain the serial path.
    void scene(const Frame* frame,SceGxmRenderTarget* rt,SceGxmColorSurface* output,
               SceGxmDepthStencilSurface* ds,SceGxmSyncObject* object,uint32_t w,uint32_t h,
               bool seed,const SceGxmTexture* previous,bool defer=false,uint32_t clear_color=0xff000000,
               const std::shared_ptr<const Texture>& restore={},bool queue_fixed=false,
               const std::optional<Viewport>& movie_view={}){
        if(!queue_fixed||graph_flight||flight_count==flight_limit||target_in_flight(rt))finish_pending();
        std::shared_ptr<const Texture> restore_binding=restore;
        std::optional<std::array<float,4>> restore_uv;
        if(seed&&restore&&restore->deferred&&restore->deferred->physical_view()){
            const auto grid=*restore->deferred->physical_view();
            const unsigned x=unsigned(int(grid.dest_x)-int(grid.source_x)+1);
            const unsigned y=unsigned(int(grid.dest_y)-int(grid.source_y)+1);
            // A nine-way profile (up/equal/down independently per axis).
            if(x<3&&y<3&&(physical_grid_mask&(1u<<(x+3*y)))){
                auto source=restore->deferred->view_source();
                if(source&&find_alias(source)){
                    auto u=physical_grid_uv(restore->width,source->width,grid.dest_x,grid.source_x);
                    auto v=physical_grid_uv(restore->height,source->height,grid.dest_y,grid.source_y);
                    restore_uv=std::array<float,4>{u[0],v[0],u[1],v[1]};
                    restore_binding=std::move(source);++grid_restore_bindings;grid_restore_bytes+=restore->pixel_count()*4;
                }
            }
        }
        std::vector<SceGxmTexture> descriptors;
        std::optional<Frame> clipped;
        if(frame&&std::any_of(frame->draws.begin(),frame->draws.end(),[&](const Draw& d){return d.scissor&&(d.scissor->left||d.scissor->top||d.scissor->right!=w||d.scissor->bottom!=h);})){
            clipped=clip_scissors(*frame,w,h);
            if(clipped->draws.empty()){frame=nullptr;seed=true;}
            else frame=&*clipped;
        }
        std::vector<SceGxmFragmentProgram*> fragments;
        std::vector<NativeDrawRun> runs;
        if(frame){
            validate(*frame);
            for(auto p:{&color,&tex,&tinted,&clip_tex,&clip_tinted,&alpha_tex,&clip_alpha_tex,&float_color,&affine_tex,&clip_affine_tex})if(p->variants.size()>32){finish_pending();clear_variants(*p);}
            for(auto& p:dual)if(p.variants.size()>32){finish_pending();clear_variants(p);}
            if(draw_runs_certified&&frame->draws.size()>1){
                runs=native_draw_runs(*frame,true);
                draw_runs_saved+=frame->draws.size()-runs.size();
            }
            const size_t run_count=runs.empty()?frame->draws.size():runs.size();
            fragments.reserve(run_count);
            for(size_t i=0;i<run_count;++i){
                const auto& d=frame->draws[runs.empty()?i:runs[i].draw];
                fragments.push_back(fragment(pipeline(d),d));
            }
            if(!frame->texture.rgba.empty())finish_pending();
            prepare_textures(*frame,descriptors,restore_binding);
            if(restore){
                auto& desc=descriptors.back();
                check(sceGxmTextureSetMinFilter(&desc,SCE_GXM_TEXTURE_FILTER_POINT),"restore min");
                check(sceGxmTextureSetMagFilter(&desc,SCE_GXM_TEXTURE_FILTER_POINT),"restore mag");
                check(sceGxmTextureSetUAddrMode(&desc,SCE_GXM_TEXTURE_ADDR_CLAMP),"restore U");
                check(sceGxmTextureSetVAddrMode(&desc,SCE_GXM_TEXTURE_ADDR_CLAMP),"restore V");
                previous=&desc;
            }
        }
        if(!frame&&restore){
            Frame empty;prepare_textures(empty,descriptors,restore_binding);
            auto& desc=descriptors.back();
            check(sceGxmTextureSetMinFilter(&desc,SCE_GXM_TEXTURE_FILTER_POINT),"restore min");
            check(sceGxmTextureSetMagFilter(&desc,SCE_GXM_TEXTURE_FILTER_POINT),"restore mag");
            check(sceGxmTextureSetUAddrMode(&desc,SCE_GXM_TEXTURE_ADDR_CLAMP),"restore U");
            check(sceGxmTextureSetVAddrMode(&desc,SCE_GXM_TEXTURE_ADDR_CLAMP),"restore V");
            previous=&desc;
        }
        // Texture hazards and patcher operations may have drained older
        // scenes. Select the stream only after all those possible fences.
        const size_t nv=frame?frame->vertices.size():0,ni=frame?frame->indices.size():0;
        Block* vertex_buffer=vertices;Block* index_buffer=indices;
        if(flight_count){
            const auto sizes=fixed_flight_sizes(nv,ni,sizeof(Vertex));
            auto& slot=fixed_streams[flight_count-1];
            // Retained allocations must also fit the cap, not merely the
            // current request. Shrink the other buffer if necessary.
            if(!sizes){++fixed_queue_oversize;finish_pending();}
            else try{
                if(fixed_flight_rebuild(*sizes,slot.v?slot.v->bytes:0u,slot.i?slot.i->bytes:0u)){slot.v.reset();slot.i.reset();}
                if(!slot.v||slot.v->bytes<sizes->vertex)slot.v=std::make_unique<Block>(sizes->vertex,SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,Map::data,SCE_GXM_MEMORY_ATTRIB_READ);
                if(!slot.i||slot.i->bytes<sizes->index)slot.i=std::make_unique<Block>(sizes->index,SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,Map::data,SCE_GXM_MEMORY_ATTRIB_READ);
                vertex_buffer=slot.v.get();index_buffer=slot.i.get();
            }catch(const std::exception&){++fixed_queue_alloc_fail;finish_pending();}
        }
        if(frame){
            std::memcpy(vertex_buffer->data,frame->vertices.data(),nv*sizeof(Vertex));
            std::memcpy(index_buffer->data,frame->indices.data(),ni*sizeof(uint16_t));
        }
        // Restore quad has independent vertex base and indices.
        auto quad_v=static_cast<Vertex*>(vertex_buffer->data)+nv;
        auto quad_i=static_cast<uint16_t*>(index_buffer->data)+ni;
        if(seed){
            const Vertex quad[]={{-1,1,1,clear_color,0,0},{1,1,1,clear_color,1,0},
                {1,-1,1,clear_color,1,1},{-1,-1,1,clear_color,0,1}};
            constexpr uint16_t order[]={0,1,2,0,2,3};
            std::copy(std::begin(quad),std::end(quad),quad_v);
            if(restore_uv)for(unsigned i=0;i<4;++i){
                quad_v[i].u=(*restore_uv)[quad_v[i].u?2:0];
                quad_v[i].v=(*restore_uv)[quad_v[i].v?3:1];
            }
            std::copy(std::begin(order),std::end(order),quad_i);
        }
        check(sceGxmBeginScene(ctx,0,rt,nullptr,nullptr,object,output,ds),"begin scene");in_scene=true;
        sceGxmSetViewport(ctx,w*.5f,w*.5f,h*.5f,-float(h)*.5f,0.f,1.f);
        set_stencil({},{});
        if(seed){
            auto& p=previous?tex:color;
            sceGxmSetVertexProgram(ctx,p.vertex);sceGxmSetFragmentProgram(ctx,p.opaque);
            check(sceGxmSetVertexStream(ctx,0,quad_v),"restore stream");
            sceGxmSetFrontDepthFunc(ctx,SCE_GXM_DEPTH_FUNC_ALWAYS);sceGxmSetBackDepthFunc(ctx,SCE_GXM_DEPTH_FUNC_ALWAYS);
            sceGxmSetFrontDepthWriteEnable(ctx,SCE_GXM_DEPTH_WRITE_DISABLED);sceGxmSetBackDepthWriteEnable(ctx,SCE_GXM_DEPTH_WRITE_DISABLED);
            sceGxmSetCullMode(ctx,SCE_GXM_CULL_NONE);
            void* uniforms=nullptr;check(sceGxmReserveVertexDefaultUniformBuffer(ctx,&uniforms),"restore uniforms");
            check(sceGxmSetUniformDataF(uniforms,p.matrix,0,16,identity.data()),"restore transform");
            if(movie_view&&previous){
                // Clear letterbox/pillarbox regions before sampling the
                // movie. Same scene, same immutable quad, no CPU surface.
                sceGxmSetVertexProgram(ctx,color.vertex);sceGxmSetFragmentProgram(ctx,color.opaque);
                check(sceGxmReserveVertexDefaultUniformBuffer(ctx,&uniforms),"movie clear uniforms");
                check(sceGxmSetUniformDataF(uniforms,color.matrix,0,16,identity.data()),"movie clear transform");
                check(sceGxmDraw(ctx,SCE_GXM_PRIMITIVE_TRIANGLES,SCE_GXM_INDEX_FORMAT_U16,quad_i,6),"movie clear quad");
                const auto& v=*movie_view;sceGxmSetViewport(ctx,v.xo,v.xs,v.yo,v.ys,v.zo,v.zs);
                sceGxmSetVertexProgram(ctx,p.vertex);sceGxmSetFragmentProgram(ctx,p.opaque);
                check(sceGxmReserveVertexDefaultUniformBuffer(ctx,&uniforms),"movie texture uniforms");
                check(sceGxmSetUniformDataF(uniforms,p.matrix,0,16,identity.data()),"movie texture transform");
            }
            if(previous)check(sceGxmSetFragmentTexture(ctx,0,previous),"restore texture");
            check(sceGxmDraw(ctx,SCE_GXM_PRIMITIVE_TRIANGLES,SCE_GXM_INDEX_FORMAT_U16,quad_i,6),"restore quad");
        }
        SceGxmVertexProgram* last_vertex=nullptr;SceGxmFragmentProgram* last_fragment=nullptr;
        int last_depth=-1,last_write=-1,last_cull=-1;
        StencilFace last_front{},last_back{};
        auto last_viewport=default_viewport(w,h);
        size_t draw_index=0;
        if(frame)for(size_t i=0,n=runs.empty()?frame->draws.size():runs.size();i<n;++i){
            const auto& call=frame->draws[runs.empty()?i:runs[i].draw];
            const auto run_count=runs.empty()?call.count:runs[i].count;
            auto vp=call.viewport.value_or(default_viewport(w,h));
            if(!(vp==last_viewport)){
                sceGxmSetViewport(ctx,vp.xo,vp.xs,vp.yo,vp.ys,vp.zo,vp.zs);
                last_viewport=vp;
            }
            auto& p=pipeline(call);
            auto fragment=fragments.at(draw_index++);
            if(last_vertex!=p.vertex){
                sceGxmSetVertexProgram(ctx,p.vertex);last_vertex=p.vertex;
                check(sceGxmSetVertexStream(ctx,0,vertex_buffer->data),"vertex stream");
            }
            if(last_fragment!=fragment){sceGxmSetFragmentProgram(ctx,fragment);last_fragment=fragment;}
            if(last_depth!=int(call.depth)){
                auto func=depth_func(call.depth);sceGxmSetFrontDepthFunc(ctx,func);sceGxmSetBackDepthFunc(ctx,func);last_depth=int(call.depth);
            }
            if(last_write!=int(call.depth_write)){
                auto value=call.depth_write?SCE_GXM_DEPTH_WRITE_ENABLED:SCE_GXM_DEPTH_WRITE_DISABLED;
                sceGxmSetFrontDepthWriteEnable(ctx,value);sceGxmSetBackDepthWriteEnable(ctx,value);last_write=int(call.depth_write);
            }
            if(!(last_front==call.stencil_front)||!(last_back==call.stencil_back)){
                set_stencil(call.stencil_front,call.stencil_back);
                last_front=call.stencil_front;last_back=call.stencil_back;
            }
            if(last_cull!=int(call.cull)){
                sceGxmSetCullMode(ctx,call.cull==Cull::none?SCE_GXM_CULL_NONE:call.cull==Cull::clockwise?SCE_GXM_CULL_CW:SCE_GXM_CULL_CCW);
                last_cull=int(call.cull);
            }
            if(p.matrix){
                void* uniforms=nullptr;check(sceGxmReserveVertexDefaultUniformBuffer(ctx,&uniforms),"reserve uniforms");
                check(sceGxmSetUniformDataF(uniforms,p.matrix,0,16,call.transform.data()),"matrix uniform");
            }
            if(p.poly){
                void* uniforms=nullptr;
                check(sceGxmReserveFragmentDefaultUniformBuffer(ctx,&uniforms),"reserve polynomial uniform");
                check(sceGxmSetUniformDataF(uniforms,p.poly,0,40,call.texture_poly[0].data()),"polynomial uniform");
            }
            if(call.tinted||p.cut){
                void* fragment_uniforms=nullptr;
                check(sceGxmReserveFragmentDefaultUniformBuffer(ctx,&fragment_uniforms),"reserve tint uniform");
                check(sceGxmSetUniformDataF(fragment_uniforms,p.tint,0,4,call.tint.data()),"tint uniform");
                if(p.bias)check(sceGxmSetUniformDataF(fragment_uniforms,p.bias,0,4,call.texture_bias.data()),"texture bias uniform");
                if(p.cut){
                    float cut=*call.alpha_test==Depth::greater?
                        std::nextafter(call.alpha_ref,std::numeric_limits<float>::infinity()):call.alpha_ref;
                    // USSE may flush denormals; a strictly positive
                    // comparison against zero needs a normal cutoff.
                    if(cut>0&&cut<std::numeric_limits<float>::min())cut=std::numeric_limits<float>::min();
                    check(sceGxmSetUniformDataF(fragment_uniforms,p.cut,0,1,&cut),"alpha cut uniform");
                }
            }
            if(call.material==Material::texture){
                auto bind=[&](unsigned unit,uint16_t slot,Filter f,Address u,Address v){
                    auto descriptor=descriptors.at(slot);
                    auto filter=f==Filter::point?SCE_GXM_TEXTURE_FILTER_POINT:SCE_GXM_TEXTURE_FILTER_LINEAR;
                    check(sceGxmTextureSetMinFilter(&descriptor,filter),"texture min filter");
                    check(sceGxmTextureSetMagFilter(&descriptor,filter),"texture mag filter");
                    check(sceGxmTextureSetUAddrMode(&descriptor,addr(u)),"texture U address mode");
                    check(sceGxmTextureSetVAddrMode(&descriptor,addr(v)),"texture V address mode");
                    check(sceGxmSetFragmentTexture(ctx,unit,&descriptor),"bind texture");
                };
                bind(0,call.texture_slot,call.filter,call.address_u,call.address_v);
                if(call.texture_combine!=TextureCombine::none)
                    bind(1,call.second_texture_slot,call.second_filter,call.second_u,call.second_v);
                if(call.texture_combine==TextureCombine::triple_poly)
                    bind(2,call.third_texture_slot,call.third_filter,call.third_u,call.third_v);
            }
            check(sceGxmDraw(ctx,SCE_GXM_PRIMITIVE_TRIANGLES,SCE_GXM_INDEX_FORMAT_U16,
                static_cast<uint16_t*>(index_buffer->data)+call.first,run_count),"indexed draw");
        }
        end_native_scene("end scene");
        mark_pending(rt,output);
        if(!defer)finish_pending();
    }
    unsigned scanout_count=0,scanout_timed=0;
    uint64_t scanout_scene_us=0,scanout_wait_us=0;
    uint64_t scanout_blit_us=0;unsigned scanout_direct=0,scanout_repeat=0,scanout_repeat_elapsed=0;
    RepeatCadence repeat_cadence;
    std::array<std::unique_ptr<Block>,3> direct_buffers{};
    ScanoutMailbox scanout_mailbox;
    bool scanout_async_failed=false;
    unsigned scanout_queued=0,scanout_latched=0,scanout_backpressure=0,scanout_fallback=0;
    std::weak_ptr<const Texture> last_presented;
    std::optional<NativePassKey> last_scanout_key;
    std::unique_ptr<Block> readback_buffer;
    bool explicit_readback=true,prime_readback=false,readback_certified=false;
    uint64_t readback_us=0;unsigned transfer_reads=0,transfer_recoveries=0,primed_slots=0,slot_failures=0,slot_transfer_fallbacks=0;
    // A CPU consumer must register interest before the producer scene, not
    // discover a first-use framebuffer after EndScene. On mapped-memory
    // emulators this permits the ordinary scene fence to copy the surface.
    // On hardware the warm-up simply fences a disposable generation.
    void prime_color_slot(NativeTarget& t,unsigned slot){
        if(!prime_readback||t.readback_primed[slot])return;
        scene(nullptr,t.rt,&t.color[slot],nullptr,t.color_sync[slot],
            t.spec.width,t.spec.height,true,nullptr,false,0x7f19e3a5);
        // A volatile CPU read is intentional. Never make the warm-up
        // marker authoritative or infer synchronization from its value.
        [[maybe_unused]] auto marker=*static_cast<volatile const uint32_t*>(t.storage[slot]->data);
        // The small boot probe does not prove visibility for a real-size
        // render surface. A second known GPU generation certifies every
        // new large backing before it is allowed to become authoritative.
        if(readback_certified&&t.spec.width>=64&&t.spec.height>=64){
            constexpr uint32_t expected=0xff3e8dc2u;
            scene(nullptr,t.rt,&t.color[slot],nullptr,t.color_sync[slot],
                t.spec.width,t.spec.height,true,nullptr,false,expected);
            auto matches=[&](const uint32_t* pixels){
                for(unsigned y:{1u,3u,5u,7u})for(unsigned x:{1u,3u,5u,7u})
                    if(pixels[size_t(uint64_t(y)*t.spec.height/8)*t.pitch+uint64_t(x)*t.spec.width/8]!=expected)return false;
                return true;
            };
            bool direct=!explicit_readback&&matches(static_cast<const uint32_t*>(t.storage[slot]->data));
            bool transfer=false;
            if(!direct)transfer=matches(transfer_readback(t,slot));
            if(probe_log)std::fprintf(probe_log,"GPU COLOR SLOT size=%ux%u slot=%u direct=%u transfer=%u\n",t.spec.width,t.spec.height,slot,unsigned(direct),unsigned(transfer));
            if(!direct&&!transfer){++slot_failures;throw NativeReadbackUnavailable("native surface visibility failed");}
            t.readback_transfer[slot]=transfer;if(transfer)++slot_transfer_fallbacks;
        }
        t.readback_primed[slot]=true;++primed_slots;
    }
    void certify_readback(){
        const TargetSpec spec{0,8,32,32,32,0};
        bool direct=true,transfer=true;
        prime_readback=true;
        try{
            auto& t=ensure(spec,false);
            for(unsigned phase=0;phase<2;++phase){
                // Two distinct generations of the SAME allocation;
                // nonuniform interior cells catch stale/zero readback.
                const unsigned slot=0;
                prime_color_slot(t,slot);
                auto f=clear_frame(phase?0xff4268a9u:0xffcf213bu);
                auto inset=clear_frame(phase?0xffc28d13u:0xff325ad6u);
                for(auto& v:inset.vertices){v.x*=.5f;v.y*=.5f;}
                auto d=inset.draws.front();d.first=uint32_t(f.indices.size());
                for(auto i:inset.indices)f.indices.push_back(uint16_t(i+f.vertices.size()));
                f.vertices.insert(f.vertices.end(),inset.vertices.begin(),inset.vertices.end());f.draws.push_back(d);
                scene(&f,t.rt,&t.color[slot],nullptr,t.color_sync[slot],spec.width,spec.height,false,nullptr);
                const auto want=reference_draw(f,spec.width,spec.height);
                auto compare=[&](const uint32_t* pixels,const char* mode){
                    unsigned errors=0;
                    for(unsigned y:{3u,12u,20u,28u})for(unsigned x:{3u,12u,20u,28u})errors+=pixels[y*t.pitch+x]!=want[y*32+x];
                    if(probe_log)std::fprintf(probe_log,"GPU READBACK CERT generation=%u mode=%s errors=%u actual=%08x expected=%08x\n",phase,mode,errors,pixels[12*t.pitch+12],want[12*32+12]);
                    return errors==0;
                };
                direct &= compare(static_cast<const uint32_t*>(t.storage[slot]->data),"direct");
                transfer &= compare(transfer_readback(t,slot),"transfer");
            }
        }catch(const std::exception& e){
            if(in_scene)throw;
            direct=transfer=false;
            if(probe_log)std::fprintf(probe_log,"GPU READBACK CERT REJECT %s\n",e.what());
        }
        if(find(spec))discard(spec);
        readback_certified=direct||transfer;
        prime_readback=readback_certified;explicit_readback=!direct;
        if(probe_log){std::fprintf(probe_log,"GPU READBACK CONTRACT certified=%u primed=%u direct=%u transfer=%u\n",unsigned(readback_certified),unsigned(prime_readback),unsigned(direct),unsigned(transfer));std::fflush(probe_log);}
    }
    // UI layers are frequently separate scenes with partial color writes.
    // This oracle detects lost destination color, alpha, and mask lanes
    // independently of title textures or a particular UI shader.
    void certify_layer_restore(){
        if(!readback_certified)return;
        unsigned errors=0,untouched=0,checked=0;bool pass=true;
        constexpr uint32_t w=65,h=49;
        TargetSpec spec{0,0,w,w,h,0};spec.depth_base=target_tiles(spec);
        try{
            auto base=clear_frame(0x50304060);ReferenceSurface oracle;
            reference_submit(base,oracle,w,h,false);submit(spec,base,false);
            for(auto mask:{15u,7u,8u,5u}){
                auto overlay=clear_frame(0x80c08040);
                auto& d=overlay.draws.front();d.color_mask=uint8_t(mask);
                d.blend=Blend::alpha;d.scissor=Scissor{7,5,w-9,h-11};
                const auto before=oracle.color.pixels();
                reference_submit(overlay,oracle,w,h,true);submit(spec,overlay,true);
                auto actual=snapshot(spec);const auto& got=actual.pixels();const auto& want=oracle.color.pixels();
                for(size_t i=0;i<want.size();++i){
                    const uint32_t x=uint32_t(i%w),y=uint32_t(i/w);
                    const bool covered=x>=7&&x<w-9&&y>=5&&y<h-11;
                    for(unsigned k=0;k<4;++k){
                        const unsigned a=(got[i]>>(8*k))&255,b=(want[i]>>(8*k))&255;
                        if(!covered||!(mask&(1u<<k)))untouched+=a!=((before[i]>>(8*k))&255);
                        else errors+=std::abs(int(a)-int(b))>1;
                    }
                }
                ++checked;
            }
        }catch(const std::exception& e){if(in_scene)throw;pass=false;
            if(probe_log)std::fprintf(probe_log,"GPU LAYER RESTORE REJECT %s\n",e.what());}
        if(find(spec))discard(spec);
        if(probe_log)std::fprintf(probe_log,"GPU LAYER RESTORE PROBE pass=%u checked=%u blend_mismatch=%u untouched_mismatch=%u\n",
                unsigned(pass&&checked==4&&!errors&&!untouched),checked,errors,untouched);
    }
    bool can_seed_depth()const noexcept{return depth_seed_certified;}
    void certify_depth_seed(){
        // Seed geometry must pass both masked color preservation and
        // depth/stencil force-load on the actual GXM implementation.
        if(!readback_certified)return;
        bool pass=true;unsigned tested=0,errors=0;
        for(auto [w,h]:{std::pair{64u,64u},std::pair{129u,91u}}){
            TargetSpec spec{0,0,w,w,h,0};spec.depth_base=target_tiles(spec);
            try{
                ReferenceSurface oracle;
                reference_submit(clear_frame(0xff000000),oracle,w,h,false);
                for(uint32_t y=0;y<h;++y)for(uint32_t x=0;x<w;++x){
                    const auto at=size_t(y)*w+x;
                    oracle.depth[at]=x<w/3?.25f:x<2*w/3?.75f:.5f;
                    oracle.stencil[at]=uint8_t(y<h/2?3:9);
                }
                auto seed=make_native_depth_seed(oracle,w,h);
                if(!seed){pass=false;break;}
                auto display=clear_frame(0xff71452a);
                display.draws.front().scissor=Scissor{0,0,w,h/2};
                // Initial native seed plus a normal depth/stencil compare
                // in the same scene. Background pixels must remain intact.
                auto overlay=clear_frame(0xff42b9e1);auto d=overlay.draws.front();
                for(auto& v:overlay.vertices)v.z=.625f;
                d.depth=Depth::less;d.stencil_front.test=Depth::equal;d.stencil_front.reference=3;d.stencil_back=d.stencil_front;
                d.first=uint32_t(display.indices.size());for(auto i:overlay.indices)display.indices.push_back(uint16_t(i+display.vertices.size()));
                display.vertices.insert(display.vertices.end(),overlay.vertices.begin(),overlay.vertices.end());display.draws.push_back(d);
                reference_submit(display,oracle,w,h,true);
                submit(spec,display,false,seed->background,false,{}, {},&*seed);
                auto compare=[&](){auto actual=snapshot(spec);const auto& want=oracle.color.pixels();
                    const auto& got=actual.pixels();for(size_t i=0;i<want.size();++i)errors+=got[i]!=want[i];++tested;};
                compare();
                // Second scene explicitly force-loads prior nonuniform
                // depth/stencil. Changing the tests catches stale clear.
                auto next=clear_frame(0xffcc8833);for(auto& v:next.vertices)v.z=.375f;
                auto& q=next.draws.front();q.depth=Depth::greater;q.stencil_front.test=Depth::equal;q.stencil_front.reference=9;q.stencil_back=q.stencil_front;
                reference_submit(next,oracle,w,h,true);submit(spec,next,true);compare();
            }catch(const std::exception& e){if(in_scene)throw;pass=false;if(probe_log)std::fprintf(probe_log,"GPU DEPTH SEED REJECT %s\n",e.what());}
            if(find(spec))discard(spec);
            if(!pass)break;
        }
        depth_seed_certified=pass&&tested==4&&!errors;
        if(probe_log)std::fprintf(probe_log,"GPU DEPTH SEED PROBE pass=%u checked=%u mismatch=%u\n",unsigned(depth_seed_certified),tested,errors);
    }
    void certify_notifications(){
        // Firmware notifications are intended to retire fragment resources,
        // but emulator backends may signal early or never signal. Exercise
        // distinct nonuniform generations at small and title-size extents.
        // Oracle observes the RAW mapped surface *before* any finish call.
        if(!readback_certified||explicit_readback)return;
        completion.attach(sceGxmGetNotificationRegion());
        if(!completion.available())return;
        bool pass=true;unsigned checked=0,timeout=0,mismatch=0;
        for(const auto& dims:{std::pair{64u,64u},std::pair{640u,480u}}){
            const auto [w,h]=dims;
            TargetSpec spec{0,0,w,w,h,0};spec.depth_base=target_tiles(spec);
            try{
                auto& t=ensure(spec,false);prime_color_slot(t,0);
                if(t.readback_transfer[0])pass=false;
                for(unsigned generation=0;generation<4&&pass;++generation){
                    auto outer=0xff123456u^(generation*0x00294117u);
                    auto inner=0xffcda981u^(generation*0x00152339u);
                    auto frame=clear_frame(outer);auto inset=clear_frame(inner);
                    for(auto& v:inset.vertices){v.x*=.5f;v.y*=.5f;}
                    auto d=inset.draws.front();d.first=uint32_t(frame.indices.size());
                    for(auto i:inset.indices)frame.indices.push_back(uint16_t(i+frame.vertices.size()));
                    frame.vertices.insert(frame.vertices.end(),inset.vertices.begin(),inset.vertices.end());frame.draws.push_back(d);
                    notification_trial=true;
                    scene(&frame,t.rt,&t.color[0],nullptr,t.color_sync[0],w,h,false,nullptr,true);
                    notification_trial=false;
                    // Bound probe time in both clock and iterations, since
                    // emulator time need not match host wall clock.
                    for(unsigned i=0;i<100&&!completion.completed(flight_count);++i)sceKernelDelayThread(500);
                    if(!completion.completed(flight_count)){++timeout;pass=false;}
                    else{
                        auto* actual=static_cast<const volatile uint32_t*>(t.storage[0]->data);
                        unsigned errors=0;
                        for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x){
                            const bool inside=x>=w/4&&x<3*w/4&&y>=h/4&&y<3*h/4;
                            errors+=actual[size_t(y)*t.pitch+x]!=(inside?inner:outer);
                        }
                        mismatch+=errors;++checked;pass&=errors==0;
                    }
                    // The certification itself NEVER relies on notifications
                    // to release resources, even if every pixel matched.
                    finish_pending();
                }
            }catch(...){notification_trial=false;if(in_scene)throw;pass=false;}
            finish_pending();if(find(spec))discard(spec);
            if(!pass)break;
        }
        notification_certified=pass&&checked==8;
        if(probe_log)std::fprintf(probe_log,"GPU FRAGMENT NOTIFICATION PROBE pass=%u checked=%u timeout=%u mismatches=%u\n",
            unsigned(notification_certified),checked,timeout,mismatch);
    }
    void certify_fixed_queue(){
        if(!readback_certified||explicit_readback)return;
        bool pass=true;unsigned checked=0,queued=0;
        for(auto [w,h]:{std::pair{64u,64u},std::pair{128u,96u}}){
            TargetSpec a{0,0,w,w,h,0};const auto n=target_tiles(a);
            std::array<TargetSpec,3> specs{};
            for(unsigned i=0;i<3;++i)specs[i]={2*i*n,(2*i+1)*n,w,w,h,0};
            try{
                // Prime slots first so the certification measures queue
                // admission rather than a necessary cold-surface fence.
                for(auto& spec:specs){auto& t=ensure(spec,false);prime_color_slot(t,0);prime_color_slot(t,1);}
                for(unsigned generation=0;generation<2;++generation){
                    std::array<Frame,3> frames;
                    std::array<Texture,3> expected;
                    for(unsigned i=0;i<3;++i){
                        auto image=std::make_shared<Texture>(Texture{w,h,RenderPixels(size_t(w)*h)});
                        for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x)
                            image->rgba[size_t(y)*w+x]=0xff000000u|((x*3+y*11+i*67+generation*37)&255u)|
                                (((x*7+y*5+i*31+generation*61)&255u)<<8)|(((x*13+y*3+i*47+generation*23)&255u)<<16);
                        frames[i]=texture_frame(image);
                        // Distinct geometry, color and depth state test
                        // both the copied stream and GXM uniform lifetime.
                        auto inset=clear_frame(0xff31457du^(i*0x002a170bu)^(generation*0x001b290du));
                        for(auto& v:inset.vertices){v.x=v.x*(.35f+.1f*i)+.08f*i;v.y*=.42f;v.z=.25f;}
                        auto& f=frames[i];auto d=inset.draws.front();d.first=uint32_t(f.indices.size());d.depth=Depth::less;d.depth_write=true;
                        for(auto j:inset.indices)f.indices.push_back(uint16_t(j+f.vertices.size()));
                        f.vertices.insert(f.vertices.end(),inset.vertices.begin(),inset.vertices.end());f.draws.push_back(d);
                    }
                    fixed_queue_enabled=false;
                    for(unsigned i=0;i<3;++i){clear_passes();submit(specs[i],frames[i],false,{},true);finish_pending();expected[i]=snapshot(specs[i]);}
                    pass&=expected[0].rgba!=expected[1].rgba&&expected[1].rgba!=expected[2].rgba&&expected[0].rgba!=expected[2].rgba;
                    fixed_queue_enabled=true;const auto before=fixed_queued;
                    for(unsigned i=0;i<3;++i){clear_passes();submit(specs[i],frames[i],false,{},true);}
                    pass&=flight_count==3&&fixed_queued-before==2;queued+=unsigned(fixed_queued-before);
                    finish_pending();
                    for(unsigned i=0;i<3;++i){pass&=snapshot(specs[i]).rgba==expected[i].rgba;++checked;}
                }
            }catch(const std::exception& e){if(in_scene)throw;pass=false;if(probe_log)std::fprintf(probe_log,"GPU FIXED QUEUE REJECT %s\n",e.what());}
            finish_pending();clear_passes();
            for(auto& spec:specs)if(find(spec))discard(spec);
            if(!pass)break;
        }
        fixed_queue_enabled=pass&&checked==12&&queued==8;
        if(!fixed_queue_enabled)for(auto& stream:fixed_streams){stream.v.reset();stream.i.reset();}
        if(probe_log)std::fprintf(probe_log,"GPU FIXED QUEUE PROBE pass=%u checked=%u queued=%u\n",unsigned(fixed_queue_enabled),checked,queued);
    }
    void certify_fixed_preserve_queue(){
        if(!fixed_queue_enabled)return;
        constexpr unsigned w=65,h=49;
        TargetSpec a{0,0,w,w,h,0};const auto n=target_tiles(a);
        std::array<TargetSpec,3> specs{};
        for(unsigned i=0;i<3;++i)specs[i]={2*i*n,(2*i+1)*n,w,w,h,0};
        std::array<Frame,3> base,overlay;std::array<Texture,3> expected;
        unsigned checked=0,queued=0;bool pass=true;
        try{
            for(unsigned i=0;i<3;++i){
                auto& t=ensure(specs[i],false);prime_color_slot(t,0);prime_color_slot(t,1);
                base[i]=clear_frame(0x60503010u+i*0x00102b31u);
                for(auto& v:base[i].vertices)v.z=.25f+.2f*i;
                base[i].draws.front().depth_write=true;
                overlay[i]=clear_frame(0x80d0a030u-i*0x000d1907u);
                for(auto& v:overlay[i].vertices)v.z=.35f;
                auto& d=overlay[i].draws.front();d.depth=Depth::less;d.depth_write=true;
                d.scissor=Scissor{7+i,5,w-9,h-11-i};d.blend=Blend::alpha;d.color_mask=uint8_t(i?7:15);
            }
            for(unsigned mode=0;mode<2;++mode){
                fixed_queue_preserve_enabled=false;
                for(unsigned i=0;i<3;++i){clear_passes();submit(specs[i],base[i],false);}
                fixed_queue_preserve_enabled=mode!=0;const auto before=fixed_queued;
                for(unsigned i=0;i<3;++i){clear_passes();submit(specs[i],overlay[i],true,{},true);}
                if(mode){queued=unsigned(fixed_queued-before);pass&=flight_count==3&&queued==2;}
                finish_pending();
                for(unsigned i=0;i<3;++i){
                    auto actual=snapshot(specs[i]);
                    if(!mode)expected[i]=std::move(actual);
                    else{pass&=actual.rgba==expected[i].rgba;++checked;}
                }
            }
            // The preserved depth test must produce a genuinely rejected
            // first overlay and a changed later target, not flat images.
            pass&=expected[0].rgba!=expected[1].rgba&&expected[1].rgba!=expected[2].rgba;
            pass&=expected[0].rgba[size_t(h/2)*w+w/2]==0x60503010u;
            pass&=expected[2].rgba[size_t(h/2)*w+w/2]!=0x60503010u+2*0x00102b31u;
        }catch(const std::exception& e){if(in_scene)throw;pass=false;if(probe_log)std::fprintf(probe_log,"GPU FIXED PRESERVE QUEUE REJECT %s\n",e.what());}
        finish_pending();clear_passes();
        for(auto& spec:specs)if(find(spec))discard(spec);
        fixed_queue_preserve_enabled=pass&&checked==3&&queued==2;
        if(probe_log)std::fprintf(probe_log,"GPU FIXED PRESERVE QUEUE PROBE pass=%u checked=%u queued=%u\n",unsigned(fixed_queue_preserve_enabled),checked,queued);
    }
    void certify_draw_runs(){
        if(!readback_certified)return;
        bool pass=true;unsigned checked=0;const auto saved=draw_runs_saved;
        for(unsigned mode=0;mode<4;++mode){
            const unsigned w=mode&1?65:32,h=mode&1?49:32;
            const TargetSpec spec{0,target_tiles(TargetSpec{0,0,w,w,h,0}),w,w,h,0};
            try{
                // Overlapping, distinct triangles exercise deterministic
                // draw order. Two share state; the final differently
                // masked draw must never join the run.
                Frame f=clear_frame(0xff304060);
                Frame a=clear_frame(0xa0b040d0),b=clear_frame(0x7070d020);
                if(mode&2){
                    auto image=std::make_shared<const Texture>(Texture{2,2,{0x903030f0,0xc0f02040,0x508040d0,0x60a0c030}});
                    a=texture_frame(image);b=texture_frame(image);f.textures=a.textures;
                }
                auto append=[&](Frame& part,float shift,bool last){
                    auto d=part.draws.front();d.first=uint32_t(f.indices.size());
                    d.blend=mode&1?Blend::alpha:Blend::opaque;d.depth=Depth::always;d.depth_write=false;
                    if(last)d.color_mask=7;
                    for(auto& v:part.vertices){v.x=v.x*.65f+shift;v.y*=.65f;if(shift>0)v.u=1-v.u;}
                    for(auto index:part.indices)f.indices.push_back(uint16_t(index+f.vertices.size()));
                    f.vertices.insert(f.vertices.end(),part.vertices.begin(),part.vertices.end());f.draws.push_back(d);
                };
                append(a,-.18f,false);append(b,.18f,false);append(a,0.f,true);
                draw_runs_certified=false;clear_passes();submit(spec,f,false);auto expected=snapshot(spec);
                // Reject flat/no-output probes and require a real merged
                // submission. No relaxed pixel tolerance.
                pass&=std::any_of(expected.rgba.begin(),expected.rgba.end(),[&](auto v){return v!=expected.rgba.front();});
                const auto before=draw_runs_saved;
                draw_runs_certified=true;clear_passes();submit(spec,f,false);auto actual=snapshot(spec);
                pass&=draw_runs_saved>before&&expected.rgba==actual.rgba;++checked;
            }catch(const std::exception& e){
                if(in_scene)throw;
                pass=false;
                if(probe_log)std::fprintf(probe_log,"GPU DRAW RUN REJECT %s\n",e.what());
            }
            finish_pending();clear_passes();if(find(spec))discard(spec);
            if(!pass)break;
        }
        draw_runs_certified=pass&&checked==4;draw_runs_saved=saved;
        if(probe_log)std::fprintf(probe_log,"GPU DRAW RUN PROBE pass=%u checked=%u\n",unsigned(draw_runs_certified),checked);
    }
    bool can_detach_depth()const noexcept{return detached_depth_certified;}
    void certify_detached_depth(){
        if(!readback_certified)return;
        unsigned checked=0,mismatch=0;bool pass=true;
        for(auto [w,h]:{std::pair{64u,64u},std::pair{320u,240u}}){
            TargetSpec spec{0,0,w,w,h,0};spec.depth_base=target_tiles(spec);
            try{
                auto base=clear_frame(0xff174983);
                auto overlay=clear_frame(0xffb35e19);
                overlay.draws[0].scissor=Scissor{w/4,h/4,3*w/4,3*h/4};
                overlay.draws[0].blend=Blend::alpha;
                for(auto& v:overlay.vertices)v.rgba=0x80b35e19u;
                for(auto* f:{&base,&overlay})for(auto& d:f->draws){d.depth=Depth::always;d.depth_write=false;}
                ReferenceSurface oracle;reference_submit(base,oracle,w,h,false);
                reference_submit(overlay,oracle,w,h,true);
                for(unsigned mode=0;mode<2;++mode){
                    clear_passes();submit(spec,base,false,{},false,{}, {},nullptr,bool(mode));
                    submit(spec,overlay,true,{},false,{}, {},nullptr,bool(mode));
                    const auto actual=snapshot(spec);
                    for(size_t i=0;i<actual.rgba.size();++i)for(unsigned c=0;c<4;++c)
                        mismatch+=std::abs(int((actual.rgba[i]>>(c*8))&255)-int((oracle.color.rgba[i]>>(c*8))&255))>2;
                    ++checked;discard(spec);
                }
            }catch(const std::exception& e){if(in_scene)throw;pass=false;if(probe_log)std::fprintf(probe_log,"GPU DETACHED DEPTH REJECT %s\n",e.what());}
            finish_pending();clear_passes();if(find(spec))discard(spec);
        }
        detached_depth_certified=pass&&checked==4&&!mismatch;
        if(probe_log)std::fprintf(probe_log,"GPU DETACHED DEPTH PROBE pass=%u checked=%u mismatch=%u\n",unsigned(detached_depth_certified),checked,mismatch);
    }
    void certify_cross_target_replay(){
        if(!readback_certified||explicit_readback)return;
        unsigned checked=0;bool pass=true;
        for(auto [w,h]:{std::pair{64u,64u},std::pair{320u,240u}}){
            TargetSpec a{0,0,w,w,h,0};const auto n=target_tiles(a);a.depth_base=n;
            TargetSpec b{2*n,3*n,w,w,h,0};
            try{
                auto input=std::make_shared<Texture>(w,h,RenderPixels(size_t(w)*h));
                for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x)
                    input->rgba[size_t(y)*w+x]=0xff000000u|((x*7+y*3)&255)|(((x*3+y*5)&255)<<8)|(((x+11*y)&255)<<16);
                auto f=texture_frame(input);f.draws[0].depth_write=false;f.draws[0].depth=Depth::always;
                submit(a,f,false,{},false);auto baseline=snapshot(a);
                NativePassKey key;key.append(w);key.append(h);key.texture(input);
                store_pass(fixed_replay,key,*find(a));
                auto& target=ensure(b,false);
                auto* record=find_pass(fixed_replay,key);
                const bool adopted=record&&replay_color(target,record,true);
                if(!adopted)pass=false;
                else{
                    const auto actual=snapshot(b);
                    pass&=actual.rgba==baseline.rgba&&baseline.rgba==input->rgba;
                    auto changed=clear_frame(0xff312879u);changed.draws[0].depth_write=false;
                    submit(b,changed,false,{},false);
                    auto second=snapshot(b);
                    pass&=std::all_of(second.rgba.begin(),second.rgba.end(),[](auto p){return p==0xff312879u;});
                    pass&=snapshot(a).rgba==baseline.rgba;++checked;
                }
            }catch(const std::exception& e){if(in_scene)throw;pass=false;if(probe_log)std::fprintf(probe_log,"GPU PASS ADOPTION REJECT %s\n",e.what());}
            finish_pending();clear_passes();if(find(a))discard(a);if(find(b))discard(b);
        }
        cross_target_replay_certified=pass&&checked==2;
        if(probe_log)std::fprintf(probe_log,"GPU PASS ADOPTION PROBE pass=%u checked=%u\n",unsigned(cross_target_replay_certified),checked);
    }
    unsigned direct_front=0;bool direct_active=false;
    bool poll_scanout(){
        if(scanout_mailbox.pending()==ScanoutMailbox::none)return true;
        const int count=sceDisplayGetVcount();
        SceDisplayFrameBuf current{};current.size=sizeof(current);
        if(count<0||sceDisplayGetFrameBuf(&current,SCE_DISPLAY_SETBUF_IMMEDIATE)<0)return false;
        int slot=ScanoutMailbox::none;
        for(unsigned i=0;i<direct_buffers.size();++i)
            if(direct_buffers[i]&&current.base==direct_buffers[i]->data)slot=int(i);
        if(scanout_mailbox.observe(uint32_t(count),slot)){++scanout_latched;return true;}
        return false;
    }
    void drain_direct_scanout(){
        if(poll_scanout())return;
        ++scanout_backpressure;
        if(sceDisplayWaitVblankStart()>=0&&poll_scanout())return;
        // Unsupported/misreported vblank or frontbuffer query: explicitly
        // restore the queued framebuffer using the proven synchronous path.
        // Do not free or rewrite either reserved surface before this fence.
        const auto slot=scanout_mailbox.pending();
        if(slot!=ScanoutMailbox::none){
            present_display(direct_buffers[slot]->data);
            scanout_mailbox.synchronous(slot);
        }
        scanout_async_failed=true;++scanout_fallback;
    }
    unsigned writable_scanout(){
        if(turbo_color&&!scanout_async_failed){
            (void)poll_scanout();
            return unsigned(scanout_mailbox.writable());
        }
        drain_direct_scanout();return direct_front==0?1:0;
    }
    void publish_scanout(unsigned slot){
        if(turbo_color&&!scanout_async_failed){
            // One pending NEXTFRAME at a time; no dropped guest presents.
            // The third surface can be filled while the former one latches.
            drain_direct_scanout();
            const int count=sceDisplayGetVcount();
            if(!scanout_async_failed&&count>=0&&enqueue_display(direct_buffers[slot]->data)>=0){
                if(!scanout_mailbox.enqueue(int(slot),uint32_t(count)))throw std::logic_error("scanout slot ownership");
                ++scanout_queued;return;
            }
            scanout_async_failed=true;++scanout_fallback;
        }
        present_display(direct_buffers[slot]->data);scanout_mailbox.synchronous(int(slot));
    }
    void flip(){
        ++scanout_count;
        if(probe_log&&(scanout_count<=5||scanout_count%30==0)){
            auto* pixels=static_cast<const uint32_t*>(framebuffers[back]);
            auto center=pixels[size_t(height/2)*display_pitch+width/2];unsigned nonblack=0,diverse=0;
            for(unsigned y=0;y<8;++y)for(unsigned x=0;x<8;++x){auto px=pixels[size_t((2*y+1)*height/16)*display_pitch+(2*x+1)*width/16];nonblack+=bool(px&0x00ffffffu);diverse+=px!=center;}
            std::fprintf(probe_log,"GPU SCANOUT %u center=%08x nonblack=%u/64 diverse=%u/64\n",scanout_count,center,nonblack,diverse);std::fflush(probe_log);
        }
        // scene() has already completed via sceGxmFinish. Direct scanout
        // avoids a second queue drain waiting on an emulated callback thread.
        // Wait for the display handoff before reusing the former front buffer.
        {PerfTimer timer{scanout_wait_us};present_display(framebuffers[back]);}
        front=back;back^=1;++scanout_timed;
        if(probe_log&&(scanout_count<=5||scanout_count%30==0)){
            std::fprintf(probe_log,"GPU SCANOUT PHASE %u avg_scene_us=%llu avg_display_wait_us=%llu direct=%u repeated=%u blit_us=%llu\n",
                scanout_count,(unsigned long long)(scanout_scene_us/scanout_timed),
                (unsigned long long)(scanout_wait_us/scanout_timed),scanout_direct,scanout_repeat,(unsigned long long)scanout_blit_us);
            std::fflush(probe_log);scanout_scene_us=scanout_wait_us=0;scanout_timed=0;
        }
    }
    // A normal present already owns the fully resolved immutable CPU
    // image. Do not upload it, render a fullscreen quad, synchronously
    // download it and then scan out. Keep separate display allocations
    // so Vulkan surface caches cannot mistake CPU writes for GXM output.
    void present_movie(const void* data,unsigned w,unsigned h,bool rgba){
        if(!data||!w||!h||w>1920||h>1088||(!rgba&&((w&31u)||(h&1u))))
            throw std::invalid_argument("unexpected native movie frame extent");
        SceGxmTexture image{};
        const auto format=rgba?SCE_GXM_TEXTURE_FORMAT_A8B8G8R8:SCE_GXM_TEXTURE_FORMAT_YUV420P2_CSC1;
        check(sceGxmTextureInitLinear(&image,data,format,w,h,0),"movie texture");
        check(sceGxmTextureSetMinFilter(&image,SCE_GXM_TEXTURE_FILTER_LINEAR),"movie min filter");
        check(sceGxmTextureSetMagFilter(&image,SCE_GXM_TEXTURE_FILTER_LINEAR),"movie mag filter");
        check(sceGxmTextureSetUAddrMode(&image,SCE_GXM_TEXTURE_ADDR_CLAMP),"movie U");
        check(sceGxmTextureSetVAddrMode(&image,SCE_GXM_TEXTURE_ADDR_CLAMP),"movie V");
        const float scale=std::min(float(width)/w,float(height)/h);
        const Viewport vp{w*scale*.5f,width*.5f,-float(h)*scale*.5f,height*.5f,1.f,0.f};
        drain_direct_scanout();direct_active=false;last_presented.reset();
        {PerfTimer timer{scanout_scene_us};scene(nullptr,target,&colors[back],&depth,sync[back],width,height,true,&image,
            false,0xff000000,{},false,vp);}
        flip();
    }
    bool present_image(const std::shared_ptr<const Texture>& image){
        if(!image||image->depth24)return false;
        // CPU-resident and already-retired scanout sources need no global
        // drain. Deferred pixel callbacks still enforce their producer
        // fence, and direct native aliases are checked immediately below.
        if(pending_scene)++scanout_scoped;
        std::optional<NativePassKey> key;
        try{key.emplace();key->texture(image,0,&cpu_pass_inputs);}catch(const std::bad_alloc&){key.reset();}
        if(direct_active&&(last_presented.lock()==image||(key&&last_scanout_key&&*key==*last_scanout_key))){
            PerfTimer timer{scanout_wait_us};
            const auto now=uint64_t(sceKernelGetSystemTimeWide());
            drain_direct_scanout();
            if(repeat_cadence.needs_wait(now)){
                check(sceDisplayWaitVblankStart(),"repeat scanout");
                repeat_cadence.completed(uint64_t(sceKernelGetSystemTimeWide()));
            }else{++scanout_repeat_elapsed;repeat_cadence.completed(now);}
            ++scanout_repeat;++scanout_timed;++scanout_count;
        }else{
            try{
                unsigned next=writable_scanout();
                if(!direct_buffers[next])direct_buffers[next]=std::make_unique<Block>(
                    display_pitch*height*4,SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,Map::cpu,SCE_GXM_MEMORY_ATTRIB_RW,true);
                {PerfTimer timer{scanout_blit_us};
                    // Certified retired native color can feed the
                    // existing nearest-neighbor CPU scanout directly.
                    // No intermediate GPU upload or RenderPixels copy.
                    auto source=image;
                    uint16_t swizzle=0x688;
                    // A derived channel view is a logical alias, not a new
                    // image. Sample its immutable backing and transform only
                    // pixels actually sent to the display.
                    if(auto scale=point_scale_binding(image,Filter::point,Address::clamp,Address::clamp);scale.root){
                        source=std::move(scale.root);swizzle=scale.swizzle;++preview_scanout_fused;
                    }else if(!image->cpu_resident()&&image->deferred&&!image->deferred->physical_view()&&!image->deferred->point_scale()){
                        auto original=image->deferred->view_source();
                        if(original&&original->width==image->width&&original->height==image->height){
                            source=std::move(original);swizzle=image->deferred->view_swizzle();
                            ++scanout_views;scanout_view_bytes+=image->pixel_count()*4;
                        }
                    }
                    auto* dst=static_cast<uint32_t*>(direct_buffers[next]->data);
                    if(auto* alias=find_alias(source);!source->cpu_resident()&&alias){
                        finish_for_color(*alias->storage);
                        scanout_point_swizzled(static_cast<const uint32_t*>(alias->storage->data),
                            source->width,source->height,texture_pitch(source->width),dst,width,height,display_pitch,swizzle);
                        ++native_scanout;
                    }else scanout_point_swizzled(source->pixels().data(),source->width,source->height,source->width,
                            dst,width,height,display_pitch,swizzle);
                }
                if(probe_log){
                    auto* pixels=static_cast<const uint32_t*>(direct_buffers[next]->data);
                    auto center=pixels[(height/2)*display_pitch+width/2];bool black=true;
                    uint64_t hash=0xcbf29ce484222325ull;
                    for(unsigned y=0;y<8;++y)for(unsigned x=0;x<8;++x){
                        const auto rgb=pixels[size_t((2*y+1)*height/16)*display_pitch+(2*x+1)*width/16]&0xffffffu;
                        black&=!rgb;hash=(hash^rgb)*0x100000001b3ull;
                    }
                    if(scanout_hash_frames){
                        scanout_same+=hash==scanout_hash[0];scanout_changed+=hash!=scanout_hash[0];
                        scanout_alternating+=scanout_hash_frames>=2&&hash==scanout_hash[1]&&hash!=scanout_hash[0];
                    }
                    scanout_hash[1]=scanout_hash[0];scanout_hash[0]=hash;++scanout_hash_frames;
                    unsigned parity=scanout_count&1u;++native_scanout_count[parity];native_scanout_black[parity]+=black;
                    if(scanout_count<8||scanout_count%30==29){
                        std::fprintf(probe_log,"GPU SCANOUT DISPLAY frame=%u center=%08x even_black=%u/%u odd_black=%u/%u\n",scanout_count+1,center,
                            native_scanout_black[0],native_scanout_count[0],native_scanout_black[1],native_scanout_count[1]);
                        std::fprintf(probe_log,"GPU SCANOUT CADENCE frame=%u hash=%016llx consecutive_same=%u changed=%u alternating_ab=%u\n",
                            scanout_count+1,(unsigned long long)hash,scanout_same,scanout_changed,scanout_alternating);
                        native_scanout_count[0]=native_scanout_count[1]=native_scanout_black[0]=native_scanout_black[1]=0;
                        scanout_same=scanout_changed=scanout_alternating=0;
                    }
                }
                {PerfTimer timer{scanout_wait_us};publish_scanout(next);}
                repeat_cadence.completed(uint64_t(sceKernelGetSystemTimeWide()));
                direct_front=next;direct_active=true;last_presented=image;last_scanout_key=std::move(key);++scanout_direct;++scanout_count;++scanout_timed;
            }catch(const std::exception& e){
                if(probe_log){std::fprintf(probe_log,"GPU DIRECT SCANOUT FALLBACK %s\n",e.what());std::fflush(probe_log);}
                return false;
            }
        }
        if(probe_log&&(scanout_count<=5||scanout_count%30==0)){
            std::fprintf(probe_log,"GPU SCANOUT MAILBOX queued=%u latched=%u backpressure=%u fallback=%u\n",scanout_queued,scanout_latched,scanout_backpressure,scanout_fallback);
            std::fprintf(probe_log,"GPU SCANOUT DIRECT %u presented=%u repeated=%u avg_blit_us=%llu avg_wait_us=%llu elapsed_repeats=%u\n",
                scanout_count,scanout_direct,scanout_repeat,(unsigned long long)(scanout_blit_us/scanout_timed),
                (unsigned long long)(scanout_wait_us/scanout_timed),scanout_repeat_elapsed);std::fflush(probe_log);
            scanout_blit_us=scanout_wait_us=scanout_scene_us=0;scanout_timed=0;
        }
        return true;
    }
    void draw(const Frame& f,bool clear=false){
        drain_direct_scanout();direct_active=false;last_presented.reset();
        {PerfTimer timer{scanout_scene_us};scene(&f,target,&colors[back],&depth,sync[back],width,height,clear,nullptr);}flip();
    }
    NativeTarget* find(const TargetSpec& spec){
        for(auto& t:targets)if(t->spec==spec)return t.get();
        return nullptr;
    }
    size_t idle_bytes()const noexcept{size_t n=0;for(auto& t:idle_targets)n+=t->bytes();return n;}
    size_t compact_bytes()const noexcept{size_t n=0;for(auto& t:compact_targets)n+=t->bytes();return n;}
    void trim_idle()noexcept{clear_passes();idle_targets.clear();compact_targets.clear();}
    NativeTarget& ensure(const TargetSpec& spec,bool preserve,const Block* preferred=nullptr,bool compact=false){
        validate_target(spec);
        if(auto t=find(spec))return *t;
        if(preserve||targets.size()>=max_targets)throw std::invalid_argument("native target budget/preservation");
        for(const auto& old:targets)if(targets_overlap(spec,old->spec))throw std::invalid_argument("native target alias");
        auto fits=[&](const auto& t){return t->spec.width==spec.width&&t->spec.height==spec.height;};
        auto& pool=compact?compact_targets:idle_targets;
        auto idle=pool.end();
        if(preferred)idle=std::find_if(pool.begin(),pool.end(),[&](const auto& t){
            return fits(t)&&std::any_of(t->storage.begin(),t->storage.end(),[&](const auto& p){return p.get()==preferred;});
        });
        if(idle==pool.end())idle=std::find_if(pool.begin(),pool.end(),fits);
        if(idle!=pool.end()){
            auto t=std::move(*idle);pool.erase(idle);
            t->spec=spec;t->valid=false;
            auto* ptr=t.get();targets.push_back(std::move(t));++target_reuses;compact_reuses+=compact;return *ptr;
        }
        auto t=std::make_unique<NativeTarget>(spec);
        try{t->init();}
        catch(...){if(idle_targets.empty()&&compact_targets.empty())throw;trim_idle();t=std::make_unique<NativeTarget>(spec);t->init();}
        t->compact_producer=compact;
        auto ptr=t.get();targets.push_back(std::move(t));++target_allocations;compact_allocations+=compact;return *ptr;
    }
    void cache_retired(std::unique_ptr<NativeTarget> retired){
        const auto spec=retired->spec;
        // Compact producers are private color-only shapes, including sub-64
        // dimensions. Their RT, sync, and certified slot warmups survive
        // guest target churn; exported storage stays pinned independently.
        if(retired->compact_producer){
            if(retired->bytes()>compact_target_budget)return;
            while(!compact_targets.empty()&&(compact_targets.size()>=8||compact_bytes()+retired->bytes()>compact_target_budget)){
                compact_targets.erase(compact_targets.begin());++compact_evictions;
            }
            compact_targets.push_back(std::move(retired));return;
        }
        // Keep at most two actual target shapes inside a bounded CDRAM
        // budget. Small boot probes remain independent allocations.
        if(spec.width>=64&&spec.height>=64&&retired->bytes()<=idle_target_budget){
            while(!idle_targets.empty()&&(idle_targets.size()>=3||idle_bytes()+retired->bytes()>idle_target_budget))
                idle_targets.erase(idle_targets.begin());
            idle_targets.push_back(std::move(retired));
        }
    }
    void discard(const TargetSpec& spec){
        auto it=std::find_if(targets.begin(),targets.end(),[&](const auto& p){return p->spec==spec;});
        if(it==targets.end())throw std::invalid_argument("unknown native discard");
        if(in_scene)throw std::logic_error("discard during GXM scene");
        auto retired=std::move(*it);targets.erase(it);prune_aliases();
        retired->valid=false;
        if(pending_scene){
            // Park both the producer and any unrelated target until the
            // only outstanding scene retires. Native alias texture reads
            // may still refer to their storage; never destroy driver
            // render-target state or recycle sync objects mid-scene.
            auto slot=std::find_if(pending_discards.begin(),pending_discards.end(),[](const auto& p){return !p;});
            if(slot==pending_discards.end()){
                // Native allocation requires finish_pending(), so this is
                // unreachable with max_targets live bindings. Fail safe.
                finish_pending();cache_retired(std::move(retired));return;
            }
            unrelated_discards+=!target_in_flight(retired->rt);
            *slot=std::move(retired);++parked_targets;
        }else{
            try{cache_retired(std::move(retired));}
            catch(const std::bad_alloc&){} // optional cache
        }
    }
    unsigned target_color_slot(const NativeTarget& t,bool restore)const{
        std::array<ColorSlot,native_color_slots> slots{};
        for(unsigned i=0;i<slots.size();++i)
            slots[i]=!t.storage[i]?ColorSlot::vacant:t.storage[i].use_count()==1?ColorSlot::reusable:ColorSlot::pinned;
        auto next=choose_resident_color_slot(slots,t.current,restore,false);
        if(slots[next]==ColorSlot::pinned){
            SceKernelFreeMemorySizeInfo info{};info.size=sizeof(info);
            const uint64_t bytes=(uint64_t(t.pitch)*t.spec.height*4+262143)&~uint64_t(262143);
            if(sceKernelGetFreeMemorySize(&info)>=0&&info.size_cdram>0&&
               uint64_t(info.size_cdram)>=bytes+16*1024*1024)
                next=choose_resident_color_slot(slots,t.current,restore,true);
        }
        return next;
    }
    void submit(const TargetSpec& spec,const Frame& f,bool preserve,
                std::optional<std::pair<float,uint8_t>> reset_depth={},bool defer=false,std::optional<uint32_t> uniform_seed={},std::shared_ptr<const Texture> cpu_seed={},const NativeDepthSeed* depth_seed=nullptr,bool color_only=false,bool repeated_only=false,bool compact_seed=false){
        if(color_only&&(!detach_unconditional_depth(f)||depth_seed||reset_depth||
                         std::any_of(f.draws.begin(),f.draws.end(),native_writes_depth)))
            throw std::invalid_argument("detached depth contract");
        prune_aliases();
        // Only hybrid deferred draws can reuse a native color result.
        // Reset of a real, valid depth plane is never elided. Cold
        // depth-free draws leave depth logically invalid as before.
        std::optional<NativePassKey> key;
        if(defer&&!compact_seed&&!depth_seed&&(!reset_depth||!preserve)&&spec.width>=64&&spec.height>=64){
            try{key=fixed_replay_key(f,spec.width,spec.height,uniform_seed?uniform_seed:
                (!preserve&&!cpu_seed?std::optional<uint32_t>(0xff000000u):std::nullopt),cpu_seed,&cpu_pass_inputs);
                seeded_keys+=bool(cpu_seed&&key);}
            catch(const std::bad_alloc&){}
        }
        auto* match=find_pass(fixed_replay,key);
        if(match)if(auto* existing=find(spec);existing&&replay_color(*existing,match)){
            graph_saved_replay_waits+=pending_scene;++fixed_replays;seeded_replays+=bool(cpu_seed);return;
        }
        // Independent resident color/depth preservation has its own
        // certificate. CPU/dense seeds and legacy uploads stay serial.
        const bool queue_fixed=fixed_flight_admit(fixed_queue_enabled,fixed_queue_preserve_enabled,defer,preserve&&!(color_only&&native_color_independent(f,spec.width,spec.height)),
            bool(reset_depth),bool(cpu_seed),bool(depth_seed),!f.texture.rgba.empty());
        if(!queue_fixed||graph_flight||flight_count==flight_limit)finish_pending();
        auto pinned=match?match->storage:std::shared_ptr<Block>{};
        auto& t=ensure(spec,preserve,pinned.get(),compact_seed&&turbo_color);
        if(target_in_flight(t.rt)){++graph_hazard_waits;finish_pending();}
        if(preserve&&!t.valid&&!uniform_seed&&!cpu_seed)throw std::logic_error("native target has no prior contents");
        if(replay_color(t,find_pass(fixed_replay,key))){++fixed_replays;seeded_replays+=bool(cpu_seed);return;}
        // If the first draw is proven full coverage and opaque, no color
        // reload or ping-pong is necessary. Depth preservation is independent.
        bool seed=!native_color_independent(f,spec.width,spec.height);
        const bool restore=seed&&(preserve||cpu_seed)&&!uniform_seed;
        if(cpu_seed&&((!compact_seed&&(cpu_seed->width!=spec.width||cpu_seed->height!=spec.height))||cpu_seed->depth24))
            throw std::invalid_argument("native restore dimensions");
        unsigned next=target_color_slot(t,restore&&!cpu_seed);
        if(!t.storage[next]||t.storage[next].use_count()!=1)t.allocate_color(next);
        prime_color_slot(t,next);
        const bool fresh_depth=!color_only&&t.ensure_depth()!=0;
        if(!color_only&&(reset_depth||!preserve||fresh_depth)){const auto seed=reset_depth.value_or(std::make_pair(1.f,uint8_t(0)));
            sceGxmDepthStencilSurfaceSetBackgroundDepth(&t.depth,seed.first);
            sceGxmDepthStencilSurfaceSetBackgroundStencil(&t.depth,seed.second);}
        if(!color_only)sceGxmDepthStencilSurfaceSetForceLoadMode(&t.depth,preserve&&!reset_depth&&!fresh_depth?SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED:SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
        std::optional<Frame> combined;
        if(depth_seed){
            combined=f;
            if(!prepend_native_depth_seed(*combined,*depth_seed))throw std::logic_error("depth seed batch bounds");
        }
        scene(combined?&*combined:&f,t.rt,&t.color[next],color_only?nullptr:&t.depth,t.color_sync[next],spec.width,spec.height,seed,restore&&!cpu_seed?&t.image[t.current]:nullptr,defer,uniform_seed.value_or(0xff000000),restore?cpu_seed:nullptr,queue_fixed);
        t.current=next;t.valid=true;t.gpu_written[next]=true;
        if(key){
            bool retain=!repeated_only&&!cpu_seed;
            if(repeated_only||cpu_seed)try{retain=(cpu_seed?fixed_restore_history:preview_history).observe(*key);}catch(const std::bad_alloc&){}
            if(retain)store_pass(fixed_replay,std::move(*key),t);
        }
    }
    bool submit_graph(const TargetSpec& spec,const NativeGraphPacket& packet,bool depth_valid,
                      const Frame& source,const Draw& draw,const std::vector<NativeGraphOracle>* probe_oracle=nullptr,bool no_replay=false){
        prune_aliases();
        auto& p=graph_pipeline(packet);
        if(p.rejected)return false;
        ++p.uses;
        // An isolated failed sample must not permanently blacklist a
        // program across all subsequent texture/constant generations.
        if(p.uses<p.retry_at)return false;
        std::optional<NativePassKey> key;
        if(!no_replay&&!probe_oracle&&spec.width>=64&&spec.height>=64){
            try{key=graph_replay_key(packet,&cpu_pass_inputs);}
            catch(const std::bad_alloc&){}
        }
        auto* match=find_pass(graph_replay,key);
        graph_key_hits+=bool(match);
        bool retain=false;
        if(key)try{retain=graph_history.observe(*key);}catch(const std::bad_alloc&){}
        const bool had_target=find(spec)!=nullptr;
        // Existing successful exact-input result is eligible even when
        // the graph oracle was flat. New inputs still need parity; every
        // 120th use forces a real GPU submission and numerical check.
        if(match&&!p.failures&&p.uses%120!=0){
            if(auto* existing=find(spec);existing&&replay_color(*existing,match)){
                graph_saved_replay_waits+=pending_scene;++graph_replays;return true;
            }
            finish_pending();
            auto pinned=match->storage;
            auto& t=ensure(spec,false,pinned.get());
            if(replay_color(t,find_pass(graph_replay,key))){++graph_replays;return true;}
        }

        const bool validate=probe_oracle||!p.verified||p.uses%120==0;
        const bool linear=std::any_of(packet.reads.begin(),packet.reads.end(),[](const NativeGraphRead& r){return r.filter==Filter::linear;});
        const unsigned rgb_tolerance=linear?5:2,alpha_tolerance=2;
        auto oracle=validate?(probe_oracle?*probe_oracle:native_graph_oracle(source,draw,spec.width,spec.height)):std::vector<NativeGraphOracle>{};
        if(validate&&oracle.size()<16){if(!had_target&&find(spec))discard(spec);return false;}
        const unsigned profile=(packet.dependent_reads?2u:0u)+(linear?1u:0u);
        const bool mixed=linear&&std::any_of(packet.reads.begin(),packet.reads.end(),[](const auto& r){return r.filter==Filter::point;});
        // A fixed producer need not be sampled at all. Separate admission
        // from the actual alias hazard checks in prepare_textures().
        const bool independent_fixed=(fixed_graph_queue_mask&(1u<<profile))!=0;
        if(pending_scene&&(!graph_queue_enabled||(!graph_flight&&(mixed||(!feedback_masks[profile+4]&&!independent_fixed)))||validate||flight_count==flight_limit))
            finish_pending();
        if(!graph_indices){graph_indices=&block(6*sizeof(uint16_t));
            constexpr uint16_t order[]={0,1,2,3,4,5};std::memcpy(graph_indices->data,order,sizeof(order));}
        Frame resources;std::vector<bool> graph_point;std::array<unsigned,native_graph_max_reads> slots{};
        for(unsigned i=0;i<packet.reads.size();++i){
            const auto& read=packet.reads[i];
            if(read.source){++shader_view_bindings;shader_view_bytes+=read.texture->pixel_count()*4;}
            auto& tex=read.binding();auto f=std::find(resources.textures.begin(),resources.textures.end(),tex);
            bool point=read.filter==Filter::point&&read.u==Address::clamp&&read.v==Address::clamp;
            if(f==resources.textures.end()){resources.textures.push_back(tex);graph_point.push_back(point);slots[i]=unsigned(resources.textures.size());}
            else {slots[i]=unsigned(f-resources.textures.begin()+1);graph_point[slots[i]-1]=graph_point[slots[i]-1]&&point;}
        }
        auto& t=ensure(spec,false);
        if(target_in_flight(t.rt)){++graph_hazard_waits;finish_pending();}
        // Unverified shader validation must never overwrite the
        // authoritative current generation.
        unsigned next=target_color_slot(t,t.valid&&validate);
        if(!t.storage[next]||t.storage[next].use_count()!=1)t.allocate_color(next);
        prime_color_slot(t,next);
        std::vector<SceGxmTexture> descriptors;
        prepare_textures(resources,descriptors,{},!validate&&!mixed&&graph_queue_enabled?int(profile):-1,&graph_point);
        // Priming, a dependency, or cache eviction may have drained the
        // earlier scenes. Choose the stream only after these operations.
        auto*& graph_vertices=graph_streams[flight_count];
        if(!graph_vertices)graph_vertices=&block(sizeof(packet.vertices));
        std::memcpy(graph_vertices->data,packet.vertices.data(),sizeof(packet.vertices));
        const bool detached=graph_detach_certified||graph_detach_trial;
        const bool fresh_depth=!detached&&t.ensure_depth()!=0;
        if(!detached)sceGxmDepthStencilSurfaceSetForceLoadMode(&t.depth,depth_valid&&!fresh_depth?SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED:SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
        graph_detached+=detached;
        constexpr uint32_t sentinel=0x7f19e3a5,gpu_sentinel=0xb16a29c4;
        // Never CPU-write into a previously GPU-authored candidate solely
        // for diagnostics: on mapped-memory emulators this sets dirty and
        // need_surface_sync before rendering even begins.
        if(validate&&!t.readback_primed[next]&&!t.gpu_written[next]&&(!t.valid||next!=t.current)){
            auto* pixels=static_cast<uint32_t*>(t.storage[next]->data);
            for(const auto& sample:oracle)pixels[size_t(sample.y)*t.pitch+sample.x]=sentinel;
        }
        check(sceGxmBeginScene(ctx,0,t.rt,nullptr,nullptr,t.color_sync[next],&t.color[next],detached?nullptr:&t.depth),"graph begin scene");in_scene=true;
        set_stencil({},{});sceGxmSetCullMode(ctx,SCE_GXM_CULL_NONE);
        sceGxmSetFrontDepthFunc(ctx,SCE_GXM_DEPTH_FUNC_ALWAYS);sceGxmSetBackDepthFunc(ctx,SCE_GXM_DEPTH_FUNC_ALWAYS);
        sceGxmSetFrontDepthWriteEnable(ctx,SCE_GXM_DEPTH_WRITE_DISABLED);sceGxmSetBackDepthWriteEnable(ctx,SCE_GXM_DEPTH_WRITE_DISABLED);
        if(validate){
            // Clear via a known-good fixed shader in the *same* candidate
            // scene. Distinguish a missing generated draw (GPU sentinel)
            // from stale surface sync (CPU sentinel) and actual zero color.
            auto* quad_v=static_cast<Vertex*>(vertices->data)+max_vertices;
            auto* quad_i=static_cast<uint16_t*>(indices->data)+max_indices;
            const Vertex quad[]={{-1,1,1,gpu_sentinel,0,0},{1,1,1,gpu_sentinel,1,0},
                {1,-1,1,gpu_sentinel,1,1},{-1,-1,1,gpu_sentinel,0,1}};
            constexpr uint16_t order[]={0,1,2,0,2,3};
            std::copy(std::begin(quad),std::end(quad),quad_v);std::copy(std::begin(order),std::end(order),quad_i);
            sceGxmSetViewport(ctx,spec.width*.5f,spec.width*.5f,spec.height*.5f,-float(spec.height)*.5f,0.f,1.f);
            sceGxmSetVertexProgram(ctx,color.vertex);sceGxmSetFragmentProgram(ctx,color.opaque);
            check(sceGxmSetVertexStream(ctx,0,quad_v),"graph validation clear stream");
            void* vu=nullptr;check(sceGxmReserveVertexDefaultUniformBuffer(ctx,&vu),"graph validation clear uniform");
            check(sceGxmSetUniformDataF(vu,color.matrix,0,16,identity.data()),"graph validation clear matrix");
            check(sceGxmDraw(ctx,SCE_GXM_PRIMITIVE_TRIANGLES,SCE_GXM_INDEX_FORMAT_U16,quad_i,6),"graph validation clear");
        }
        const auto vp=packet.viewport;sceGxmSetViewport(ctx,vp.xo,vp.xs,vp.yo,vp.ys,vp.zo,vp.zs);
        sceGxmSetVertexProgram(ctx,p.vertex);sceGxmSetFragmentProgram(ctx,p.fragment);
        check(sceGxmSetVertexStream(ctx,0,graph_vertices->data),"graph vertex stream");
        void* uniforms=nullptr;check(sceGxmReserveFragmentDefaultUniformBuffer(ctx,&uniforms),"graph uniform reserve");
        check(sceGxmSetUniformDataF(uniforms,p.constants,0,unsigned(packet.constants.size()),packet.constants.data()),"graph uniform update");
        for(unsigned i=0;i<packet.reads.size();++i){
            auto desc=descriptors.at(slots[i]);auto& r=packet.reads[i];
            auto filter=r.filter==Filter::linear?SCE_GXM_TEXTURE_FILTER_LINEAR:SCE_GXM_TEXTURE_FILTER_POINT;
            check(sceGxmTextureSetMinFilter(&desc,filter),"graph min");check(sceGxmTextureSetMagFilter(&desc,filter),"graph mag");
            check(sceGxmTextureSetUAddrMode(&desc,addr(r.u)),"graph U");check(sceGxmTextureSetVAddrMode(&desc,addr(r.v)),"graph V");
            check(sceGxmSetFragmentTexture(ctx,i,&desc),"graph bind query");
        }
        check(sceGxmDraw(ctx,SCE_GXM_PRIMITIVE_TRIANGLES,SCE_GXM_INDEX_FORMAT_U16,static_cast<const uint16_t*>(graph_indices->data),6),"graph draw");
        end_native_scene("graph end scene");mark_pending(t.rt,&t.color[next],true);t.gpu_written[next]=true;
        bool flat_match=false;
        if(validate){
            ++graph_validation_draws;
            finish_pending();
            const uint32_t* pixels=nullptr;
            auto has_sentinel=[&](const uint32_t* data){return std::any_of(oracle.begin(),oracle.end(),[&](const auto& x){
                return data[size_t(x.y)*t.pitch+x.x]==sentinel&&x.rgba!=sentinel;
            });};
            if(explicit_readback||t.readback_transfer[next]){
                // Do NOT touch the source pages before submitting the
                // transfer. In Vita3K a CPU load can set need_surface_sync
                // after EndScene, causing check_for_surface to assume a
                // copy was already queued. The staging copy must be first.
                pixels=transfer_readback(t,next);
            }else{
                pixels=static_cast<const uint32_t*>(t.storage[next]->data);
                if(has_sentinel(pixels)){
                    pixels=transfer_readback(t,next);
                    const bool recovered=!has_sentinel(pixels);
                    transfer_recoveries+=recovered;
                    if(probe_log){std::fprintf(probe_log,"GPU TRANSFER RECOVERY recovered=%u target=%ux%u\n",unsigned(recovered),spec.width,spec.height);std::fflush(probe_log);}
                }
            }
            unsigned max_error=0,mismatches=0,sentinels=0,gpu_sentinels=0;std::array<unsigned,4> lane_error{};bool diverse=false,gpu_diverse=false;uint32_t first=oracle.front().rgba,first_gpu=pixels[size_t(oracle.front().y)*t.pitch+oracle.front().x];
            for(auto& sample:oracle){
                diverse|=sample.rgba!=first;uint32_t got=pixels[size_t(sample.y)*t.pitch+sample.x];
                gpu_diverse|=got!=first_gpu;sentinels+=got==sentinel&&sample.rgba!=sentinel;gpu_sentinels+=got==gpu_sentinel&&sample.rgba!=gpu_sentinel;unsigned sample_error=0;bool mismatch=false;
                for(unsigned k=0;k<4;++k){
                    unsigned e=unsigned(std::abs(int((got>>(8*k))&255)-int((sample.rgba>>(8*k))&255)));
                    lane_error[k]=std::max(lane_error[k],e);sample_error=std::max(sample_error,e);mismatch|=e>(k==3?alpha_tolerance:rgb_tolerance);
                }
                max_error=std::max(max_error,sample_error);
                if(mismatch){
                    if(probe_log&&mismatches<4)std::fprintf(probe_log,"GPU GRAPH PIXEL xy=%u,%u actual=%08x expected=%08x error=%u\n",sample.x,sample.y,got,sample.rgba,sample_error);
                    ++mismatches;
                }
            }
            if(probe_log){std::fprintf(probe_log,"GPU GRAPH PARITY reads=%u uniform=%u samples=%u error=%u diverse=%u gpu_diverse=%u mismatches=%u rgba_error=%u,%u,%u,%u cpu_sentinel=%u gpu_sentinel=%u rgb_tol=%u retry=%u\n",
                unsigned(packet.reads.size()),packet.uniform_reads,unsigned(oracle.size()),max_error,unsigned(diverse),unsigned(gpu_diverse),mismatches,lane_error[0],lane_error[1],lane_error[2],lane_error[3],sentinels,gpu_sentinels,rgb_tolerance,p.failures);std::fflush(probe_log);}
            if(mismatches||sentinels||gpu_sentinels||(diverse&&!gpu_diverse)){
                graph_replay.clear();graph_history.clear();p.verified=false;++p.failures;
                // Back off but continue testing later immutable resource
                // generations. Flat output never certifies a pipeline.
                p.retry_at=p.uses+std::min(30u,1u<<std::min(5u,p.failures-1));
                if(!had_target)discard(spec);
                return false;
            }
            p.failures=0;p.retry_at=0;
            // A flat match can maintain an already certified shader but
            // cannot certify a new pipeline. A diverse challenger below
            // tests the same exact native program and reference interpreter.
            flat_match=!diverse;if(flat_match)++graph_flat_validations;
            p.verified=p.verified||diverse;
        }
        t.current=next;t.valid=true;t.gpu_written[next]=true;
        if(flat_match&&!p.verified&&!probe_oracle&&spec.width>=64&&spec.height>=64&&p.challenge_attempts<2){
            const unsigned attempt=p.challenge_attempts++;
            try{
                if(auto challenge=native_graph_challenge(source,draw,packet,attempt)){
                    ++graph_challenges;
                    // Validation always excludes the production color slot.
                    // The challenge has no depth/stencil writes. Restore
                    // the real output even when the challenge fails.
                    const bool passed=submit_graph(spec,challenge->packet,depth_valid,source,draw,&challenge->oracle);
                    t.current=next;t.valid=true;
                    if(passed&&p.verified)++graph_challenge_passes;
                    else{p.verified=false;p.failures=0;p.retry_at=0;} // keep the real flat validation policy
                    if(probe_log)std::fprintf(probe_log,"GPU GRAPH CHALLENGE attempt=%u passed=%u certified=%u\n",attempt,unsigned(passed),unsigned(p.verified));
                }
            }catch(const std::exception& e){
                if(in_scene)throw;
                finish_pending();t.current=next;t.valid=true;p.verified=false;p.failures=0;p.retry_at=0;
                if(probe_log)std::fprintf(probe_log,"GPU GRAPH CHALLENGE unavailable: %s\n",e.what());
            }
        }
        if(key&&retain&&p.verified)store_pass(graph_replay,std::move(*key),t);
        else if(key)++graph_admission_bypass;
        return true;
    }
    // Actual GXM device/emulator ABI probes, independent of title data.
    // The dependent case exercises a non-affine query, two raw float2
    // interpolators, SA constants, VTST, low TEMP, SMP/WDF and PA export.
    // It locates failures before expensive title shaders are encountered.
    void benchmark_graph_packet(const TargetSpec& a,const NativeGraphPacket& packet,
        const Frame& source,const Draw& draw,FILE* bench,bool gate){
        // Two independent render targets, different immutable samplers and
        // distinct per-flight geometry. Compare the complete output against
        // the individually fenced baseline; never certify on a flat image.
        const auto n=target_tiles(a);
        TargetSpec b{n*2,n*3,a.pitch,a.width,a.height,0};
        auto other=packet;
        for(auto& vertex:other.vertices)for(unsigned j=0;j<2*packet.varying_pairs;++j)
            vertex.uv[j]=.11f+.73f*vertex.uv[j];
        for(auto& read:other.reads){
            auto image=read.texture->cpu_copy();
            for(auto& px:image.rgba)px^=0x005aa53cu;
            read.texture=std::make_shared<const Texture>(std::move(image));
        }
        auto submit_one=[&](const TargetSpec& t,const NativeGraphPacket& p){
            if(!submit_graph(t,p,false,source,draw,nullptr,true))
                throw std::runtime_error("benchmark graph rejected");
        };
        const bool previous=graph_queue_enabled;
        graph_queue_enabled=false;
        bool ok=false;
        try{
            // Periodic title oracle expects the original bindings; this
            // short fixture avoids the periodic phase and uses full output
            // parity from the same certified program instead.
            submit_one(a,packet);finish_pending();submit_one(b,other);finish_pending();
            auto expected_a=snapshot(a),expected_b=snapshot(b);
            const bool distinct=expected_a.rgba!=expected_b.rgba;
            graph_queue_enabled=gate||previous;
            const auto before=graph_queued;
            submit_one(a,packet);submit_one(b,other);finish_pending();
            ok=distinct&&snapshot(a).rgba==expected_a.rgba&&snapshot(b).rgba==expected_b.rgba&&graph_queued>before;
            if(gate&&probe_log)std::fprintf(probe_log,"GPU GRAPH QUEUE PROBE pass=%u distinct=%u enqueued=%u\n",
                unsigned(ok),unsigned(distinct),unsigned(graph_queued-before));
            if(bench){
                for(unsigned mode=0;mode<2;++mode){
                    if(mode&&!ok)continue;
                    graph_queue_enabled=mode!=0;
                    std::array<uint64_t,7> total{},submit_time{},wait_time{};
                    const auto waits_before=full_waits,queued_before=graph_queued;
                    for(unsigned i=0;i<total.size();++i){
                        const auto start=PerfClock::now();
                        submit_one(a,packet);
                        if(!mode)finish_pending();
                        submit_one(b,other);
                        const auto recorded=PerfClock::now();
                        finish_pending();
                        const auto done=PerfClock::now();
                        total[i]=std::chrono::duration_cast<std::chrono::microseconds>(done-start).count();
                        submit_time[i]=std::chrono::duration_cast<std::chrono::microseconds>(recorded-start).count();
                        wait_time[i]=std::chrono::duration_cast<std::chrono::microseconds>(done-recorded).count();
                    }
                    std::sort(total.begin(),total.end());std::sort(submit_time.begin(),submit_time.end());std::sort(wait_time.begin(),wait_time.end());
                    const bool parity=snapshot(a).rgba==expected_a.rgba&&snapshot(b).rgba==expected_b.rgba;
                    std::fprintf(bench,"graph_%u_%s,%u,%u,7,2,%llu,%llu,%llu,%u,%u,%s\n",
                        unsigned(packet.reads.size()+packet.dependent_reads),mode?"queue":"serial",a.width,a.height,
                        (unsigned long long)total[3],(unsigned long long)total[6],(unsigned long long)wait_time[3],
                        unsigned(full_waits-waits_before),unsigned(graph_queued-queued_before),parity?"PASS":"FAIL");
                    std::fflush(bench);
                }
            }
        }catch(...){
            if(in_scene)throw;
            if(bench)std::fprintf(bench,"graph_queue_error,%u,%u,0,0,0,0,0,0,0,FAIL\n",a.width,a.height);
            ok=false;
        }
        finish_pending();
        if(find(b))discard(b);
        graph_queue_enabled=gate?ok:previous;
    }
    // Validate independent mixed producer types separately from the
    // feedback tests. Serial output is the oracle; require distinct full
    // images and actual simultaneous leases for both input generations.
    void probe_independent_fixed_graph(const TargetSpec& a,const NativeGraphPacket& packet,
                                       const Frame& source,const Draw& draw){
        if(!graph_queue_enabled||!readback_certified||explicit_readback||packet.reads.empty())return;
        const bool linear=packet.reads.front().filter==Filter::linear;
        if(std::any_of(packet.reads.begin(),packet.reads.end(),[&](const auto& r){
            return (r.filter==Filter::linear)!=linear;
        }))return;
        const unsigned profile=(packet.dependent_reads?2u:0u)+(linear?1u:0u);
        const uint8_t bit=uint8_t(1u<<profile);
        const auto n=target_tiles(a);TargetSpec b{n*2,n*3,a.pitch,a.width,a.height,0};
        fixed_graph_queue_mask&=uint8_t(~bit);
        bool pass=false;
        try{
            std::array<Texture,2> fixed_expected,graph_expected;
            bool queued=true;
            for(unsigned mode=0;mode<2;++mode){
                if(mode)fixed_graph_queue_mask|=bit;
                for(unsigned v=0;v<2;++v){
                    finish_pending();clear_passes();
                    auto image=std::make_shared<Texture>(Texture{a.width,a.height,RenderPixels(size_t(a.width)*a.height)});
                    for(unsigned y=0;y<a.height;++y)for(unsigned x=0;x<a.width;++x)
                        image->rgba[size_t(y)*a.width+x]=
                            (((x*13+y*7+v*81)&255u)<<24)|(((x*3+y*19+v*57)&255u)<<16)|
                            (((x*11+y*5+v*39)&255u)<<8)|((x*7+y*3+v*103)&255u);
                    auto consumer=packet;
                    if(v)for(auto& r:consumer.reads){
                        auto changed=r.texture->cpu_copy();
                        for(auto& px:changed.rgba)px^=0x005aa53cu;
                        r.texture=std::make_shared<const Texture>(std::move(changed));
                    }
                    submit(a,texture_frame(image),false,{},true);
                    if(!mode)finish_pending();
                    const auto before=fixed_graph_queued;
                    if(!submit_graph(b,consumer,false,source,draw,nullptr,true))
                        throw std::runtime_error("independent fixed graph consumer");
                    if(mode)queued&=flight_count>=2&&fixed_graph_queued>before;
                    finish_pending();
                    auto fixed_image=snapshot(a),graph_image=snapshot(b);
                    queued&=fixed_image.rgba==image->rgba;
                    if(!mode){fixed_expected[v]=std::move(fixed_image);graph_expected[v]=std::move(graph_image);}
                    else queued&=fixed_image.rgba==fixed_expected[v].rgba&&graph_image.rgba==graph_expected[v].rgba;
                }
            }
            pass=queued&&fixed_expected[0].rgba!=fixed_expected[1].rgba&&graph_expected[0].rgba!=graph_expected[1].rgba;
        }catch(...){if(in_scene)throw;pass=false;}
        finish_pending();clear_passes();
        if(find(b))discard(b);
        if(!pass)fixed_graph_queue_mask&=uint8_t(~bit);
        if(probe_log)std::fprintf(probe_log,"GPU INDEPENDENT FIXED GRAPH PROBE profile=%u pass=%u\n",profile,unsigned(pass));
    }
    // A GPU-authored generation is a scene-feedback edge, not a CPU
    // texture upload. Certify the precise producer/consumer profile against
    // serial GPU output for two different source generations. On any
    // mismatch, missing native view or unexpected fence, preserve the
    // original synchronous path. No device-name or emulator heuristic.
    void probe_feedback_queue(const TargetSpec& a,const NativeGraphPacket& packet,
                              const Frame& source,const Draw& draw){
        if(!graph_queue_enabled||!readback_certified||explicit_readback)return;
        const bool linear=packet.reads.front().filter==Filter::linear;
        const unsigned consumer_profile=(packet.dependent_reads?2u:0u)+(linear?1u:0u);
        const auto n=target_tiles(a);TargetSpec b{n*2,n*3,a.pitch,a.width,a.height,0};
        auto make_view=[&](const std::shared_ptr<const Texture>& original,unsigned edge)->std::shared_ptr<const Texture>{
            if(!edge)return original;
            const auto sw=view_swizzles[edge-1];
            auto image=std::make_shared<Texture>();image->width=original->width;image->height=original->height;
            image->deferred=std::make_shared<DeferredTexturePixels>(original->pixel_count(),[original,sw]{
                RenderPixels result;result.reserve(original->pixel_count());
                for(auto word:original->pixels()){
                    uint32_t transformed=0;
                    for(unsigned k=0;k<4;++k){auto lane=(sw>>(3*k))&7;
                        transformed|=(lane<4?((word>>(8*lane))&255):lane==5?255u:0u)<<(8*k);}
                    result.push_back(transformed);
                }
                return result;
            },original,sw);
            return image;
        };
        for(unsigned producer_kind=0;producer_kind<2;++producer_kind){
        const unsigned profile=consumer_profile+producer_kind*4;
        if(feedback_masks[profile])continue;
        for(unsigned edge=0;edge<=view_swizzles.size();++edge){
            if(edge&&!(view_mask&(1u<<(edge-1))))continue;
            bool pass=false;
            try{
                auto producer=packet;
                std::array<Texture,2> expected;
                bool enqueued=true;
                for(unsigned mode=0;mode<2;++mode){
                    for(unsigned v=0;v<2;++v){
                        producer=packet;
                        // Vary actual input texels, not just a viewport.
                        if(v)for(auto& r:producer.reads){
                            auto image=r.texture->cpu_copy();for(auto& px:image.rgba)px^=0x005aa53cu;
                            r.texture=std::make_shared<const Texture>(std::move(image));
                        }
                        finish_pending();prune_aliases();
                        if(producer_kind)submit(a,texture_frame(producer.reads.front().texture),false,{},true);
                        else if(!submit_graph(a,producer,false,source,draw,nullptr,true))throw std::runtime_error("feedback producer");
                        if(!mode)finish_pending();
                        auto original=capture(a,true);
                        auto view=make_view(original,edge);
                        auto consumer=packet;
                        for(auto& r:consumer.reads)r.texture=view;
                        const auto before=feedback_edges;
                        if(mode)feedback_masks[profile]|=1u<<edge;
                        else feedback_masks[profile]&=~(1u<<edge);
                        if(!submit_graph(b,consumer,false,source,draw,nullptr,true))throw std::runtime_error("feedback consumer");
                        if(mode)enqueued&=feedback_edges>before&&flight_count>=2&&!original->cpu_resident()&&!view->cpu_resident();
                        finish_pending();auto got=snapshot(b);
                        if(!mode)expected[v]=std::move(got);
                        else enqueued&=got.rgba==expected[v].rgba;
                    }
                }
                pass=enqueued&&expected[0].rgba!=expected[1].rgba;
            }catch(...){if(in_scene)throw;pass=false;}
            finish_pending();prune_aliases();
            if(pass)feedback_masks[profile]|=1u<<edge;
            else feedback_masks[profile]&=~(1u<<edge);
            if(probe_log)std::fprintf(probe_log,"GPU FEEDBACK PROBE profile=%u edge=%u pass=%u\n",profile,edge,unsigned(pass));
        }
        }
        finish_pending();if(find(b))discard(b);
    }
    // Real native timings: no vblank, no host reference raster in timed
    // loops; all timed submissions terminate in an actual GXM fence.
    void benchmark_native(FILE* out){
        std::fprintf(out,"case,width,height,samples,scenes_per_sample,median_us,p95_us,terminal_wait_median_us,context_waits,queued,parity\n");
        benchmark_physical_grids(out);
#if !defined(VITA_RECOMP_LOCAL_AOT)
        benchmark_compact_ingestion(out);
#endif
        // Independent comparison on fresh varying generations. A failed
        // boot notification gate runs only the authoritative finish tier.
        const bool notification_gate=notification_certified;
        for(bool use_notification:{false,true}){
            if(use_notification&&!notification_gate)continue;
            notification_certified=use_notification;
            TargetSpec spec{0,0,640,640,480,0};spec.depth_base=target_tiles(spec);
            std::array<uint64_t,7> total{},wait{};
            const auto before=full_waits,retired=notification_retired;bool parity=true;
            for(unsigned i=0;i<total.size();++i){
                const uint32_t color=0xff13579bu^(i*0x0031475cu);
                auto frame=clear_frame(color);
                const auto start=PerfClock::now();submit(spec,frame,false,{},true);
                const auto recorded=PerfClock::now();finish_pending();const auto done=PerfClock::now();
                auto actual=snapshot(spec);
                parity&=std::all_of(actual.rgba.begin(),actual.rgba.end(),[&](uint32_t v){return v==color;});
                total[i]=uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(done-start).count());
                wait[i]=uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(done-recorded).count());
            }
            finish_pending();discard(spec);std::sort(total.begin(),total.end());std::sort(wait.begin(),wait.end());
            std::fprintf(out,"fragment_%s,640,480,7,1,%llu,%llu,%llu,%u,%u,%s\n",
                use_notification?"notification":"finish",(unsigned long long)total[3],
                (unsigned long long)total[6],(unsigned long long)wait[3],unsigned(full_waits-before),
                unsigned(notification_retired-retired),parity?"PASS":"FAIL");
            std::fflush(out);
        }
        notification_certified=notification_gate;
        for(const auto& shape:{std::pair{480u,272u},std::pair{640u,480u},std::pair{960u,544u}}){
            const auto [w,h]=shape;
            for(bool stress:{false,true})
                probe_graph_abi(stress,Filter::linear,stress,w,h,out);
            TargetSpec t{0,0,w,w,h,0};t.depth_base=target_tiles(t);
            auto image=std::make_shared<Texture>(Texture{w,h,RenderPixels(size_t(w)*h)});
            for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x)
                image->rgba[size_t(y)*w+x]=0xff000000u|((x*7+y*3)&255u)|(((x*3+y*11)&255u)<<8)|(((x+y*5)&255u)<<16);
            Frame f=texture_frame(image);
            for(unsigned layers:{1u,8u,32u}){
                f.draws.resize(layers,f.draws.front());
                submit(t,f,false);auto baseline=snapshot(t);
                std::array<uint64_t,7> total{},wait{};
                const auto before=full_waits;
                for(unsigned i=0;i<total.size();++i){
                    auto start=PerfClock::now();submit(t,f,false,{},true,{},image);auto recorded=PerfClock::now();
                    finish_pending();auto done=PerfClock::now();
                    total[i]=std::chrono::duration_cast<std::chrono::microseconds>(done-start).count();
                    wait[i]=std::chrono::duration_cast<std::chrono::microseconds>(done-recorded).count();
                }
                std::sort(total.begin(),total.end());std::sort(wait.begin(),wait.end());
                bool parity=snapshot(t).rgba==baseline.rgba&&baseline.rgba==image->rgba;
                std::fprintf(out,"fixed_%u,%u,%u,7,1,%llu,%llu,%llu,%u,0,%s\n",layers,w,h,
                    (unsigned long long)total[3],(unsigned long long)total[6],(unsigned long long)wait[3],
                    unsigned(full_waits-before),parity?"PASS":"FAIL");
                std::fflush(out);
            }
            discard(t);
        }
        if(probe_log)report_texture_cache(probe_log);
    }
    bool probe_graph_abi(bool dependent,Filter filter,bool stress=false,unsigned w=32,unsigned h=32,FILE* bench=nullptr,bool queue_probe=false,bool detached_only=false){
        TargetSpec spec{0,0,w,w,h,0};spec.depth_base=target_tiles(spec);bool passed=false;
        std::string why;
        try{
            Frame frame;auto p=std::make_shared<ProgrammableDraw>();
            p->pixel=std::make_shared<ShaderProgram>();p->varying_mask=1;
            Texture tex{4,4,{}};
            for(unsigned y=0;y<4;++y)for(unsigned x=0;x<4;++x)
                tex.rgba.push_back((24+53*x)|(uint32_t(17+59*y)<<8)|(uint32_t(31+21*x+27*y)<<16)|(uint32_t(181+13*x+9*y)<<24));
            p->samplers[0].texture=std::make_shared<const Texture>(std::move(tex));
            p->samplers[0].filter=filter;p->samplers[0].u=p->samplers[0].v=Address::clamp;
            for(unsigned j=0;j<4;++j){
                const float x=float(j&1),y=float(j>>1);
                ShaderVertex v{{2*x-1,1-2*y,.5f,1},{}};
                v.varying[0]={.07f+.83f*x,.09f+.81f*y,.21f+.37f*x,.17f+.43f*y};
                p->vertices.push_back(v);frame.vertices.emplace_back();
            }
            frame.indices={0,1,2,2,1,3};
            Draw d{0,6,Material::color,Blend::opaque,false};d.depth=Depth::always;d.programmable=p;
            frame.draws={d};
            using O=FragmentPlan::Op;FragmentPlan g;g.color_mask=g.possible_color_mask=15;
            auto node=[&](O op,uint16_t a=0,uint16_t b=0,uint16_t c=0,float val=0){
                g.nodes.push_back({op,a,b,c,val});return uint16_t(g.nodes.size()-1);
            };
            auto u=node(O::input,0),v=node(O::input,1);
            auto c=node(O::literal,0,0,0,.75f),bias=node(O::literal,0,0,0,.125f);
            g.fetches.push_back({0,uint8_t(filter),uint8_t(filter),false,0,0});
            auto first=node(O::sample,u,v,0),s=first;
            if(dependent){
                auto u2=node(O::input,2),v2=node(O::input,3);
                auto r=node(O::sample_lane,first,0);
                g.fetches.push_back({0,uint8_t(filter),uint8_t(filter),false,0,0});
                s=node(O::sample,node(O::mul,r,u2),v2,1);
            }
            for(unsigned i=0;i<4;++i)g.color[i]=node(O::sample_lane,s,uint16_t(i));
            if(stress){
                // Nine dependent reads, a larger SA buffer, and delayed
                // accumulation reproduce the register pressure family
                // of complex post-processing, without title code/assets.
                std::array<std::array<uint16_t,4>,7> extra{};
                uint16_t prev=s;
                for(unsigned i=0;i<7;++i){
                    auto gain=node(O::literal,0,0,0,.55f+.025f*i);
                    auto bx=node(O::literal,0,0,0,.015f+.017f*i);
                    auto su=node(O::add,node(O::mul,node(O::sample_lane,prev,0),gain),bx);
                    auto sv=node(O::add,node(O::mul,node(O::sample_lane,prev,1),gain),bx);
                    g.fetches.push_back({0,uint8_t(filter),uint8_t(filter),false,0,0});
                    prev=node(O::sample,su,sv,uint16_t(g.fetches.size()-1));
                    for(unsigned k=0;k<4;++k)extra[i][k]=node(O::sample_lane,prev,uint16_t(k));
                }
                auto eighth=node(O::literal,0,0,0,.125f);
                for(unsigned k=0;k<4;++k){
                    for(unsigned i=0;i<7;++i)g.color[k]=node(O::add,g.color[k],extra[i][k]);
                    g.color[k]=node(O::mul,g.color[k],eighth);
                }
            }
            g.color[0]=node(O::add,node(O::mul,g.color[0],c),bias);
            if(dependent)g.color[2]=node(O::select_gt,node(O::sub,g.color[0],g.color[1]),g.color[2],g.color[1]);
            auto packet=compile_native_graph_plan(frame,d,g,w,h,&why);
            if(packet&&bool(packet->dependent_reads)==dependent&&(!dependent||packet->varying_pairs==2)){
                ShaderBindings b{};b.context=p.get();
                b.texture_fetch=[](const void* ctx,unsigned slot,float u,float v,int mag,int min,bool unnorm,float ox,float oy){
                    FragmentPlan::Fetch f{uint8_t(slot),uint8_t(mag),uint8_t(min),unnorm,ox,oy};
                    return native_graph_uniform_sample(*static_cast<const ProgrammableDraw*>(ctx),f,u,v);
                };
                std::vector<NativeGraphOracle> oracle;std::vector<float> scratch;
                for(unsigned iy=1;iy<=7;++iy)for(unsigned ix=1;ix<=7;++ix){
                    unsigned x=(ix*w)/8-1,y=(iy*h)/8-1;
                    float u=(x+.5f)/w,v=(y+.5f)/h;
                    ShaderVaryings in{};in[0]={.07f+.83f*u,.09f+.81f*v,.21f+.37f*u,.17f+.43f*v};
                    auto rgba=g.evaluate(b,in,scratch);uint32_t pixel=0;
                    for(unsigned lane=0;lane<4;++lane)pixel|=uint32_t(std::clamp(rgba[lane],0.f,1.f)*255.f+.5f)<<(8*lane);
                    oracle.push_back({x,y,pixel});
                }
                passed=submit_graph(spec,*packet,false,frame,d,&oracle);
                if(!passed&&packet->packed_temps){
                    auto legacy=compile_native_graph_plan(frame,d,g,w,h,&why,true,false);
                    if(legacy&&submit_graph(spec,*legacy,false,frame,d,&oracle)){packet=std::move(legacy);passed=true;}
                }
                if(passed&&detached_only){
                    // Full image parity between detached and attached
                    // shader execution, not just the sampled graph oracle.
                    auto detached_image=snapshot(spec);
                    graph_detach_trial=false;
                    try{
                        passed=submit_graph(spec,*packet,false,frame,d,&oracle)&&snapshot(spec).rgba==detached_image.rgba;
                    }catch(...){graph_detach_trial=true;throw;}
                    graph_detach_trial=true;
                    if(!passed)why="full detached/attached image parity";
                }
                if(!passed&&why.empty())why="patch/parity";
                if(passed){
                    if(queue_probe||bench)benchmark_graph_packet(spec,*packet,frame,d,bench,queue_probe);
                    if(!detached_only&&!stress&&!bench){
                        probe_independent_fixed_graph(spec,*packet,frame,d);
                        probe_feedback_queue(spec,*packet,frame,d);
                    }
                }
            }else if(packet)why="unexpected shader tier/iterator count";
        }catch(const std::exception& e){if(in_scene)throw;why=e.what();}
        finish_pending();if(find(spec))discard(spec);
        if(bench&&!passed)std::fprintf(bench,"graph_%u,%u,%u,0,0,0,0,0,0,0,FAIL\n",stress?9u:dependent?2u:1u,w,h);
        if(probe_log){std::fprintf(probe_log,"GPU GRAPH ABI PROBE tier=%s filter=%u pass=%u reason=%s stress=%u\n",dependent?"dependent":"independent",unsigned(filter),unsigned(passed),passed?"ok":why.c_str(),unsigned(stress));std::fflush(probe_log);}
        return passed;
    }
    bool try_graph(const TargetSpec& spec,const NativeGraphPacket& packet,bool depth_valid,const Frame& source,const Draw& draw){
        bool had_target=find(spec)!=nullptr;
        try{return submit_graph(spec,packet,depth_valid,source,draw);}
        catch(const std::exception& e){
            if(in_scene)throw; // a partially recorded scene is not recoverable
            if(!had_target&&find(spec))discard(spec);
            if(probe_log){std::fprintf(probe_log,"GPU GRAPH SUBMIT REJECT %s\n",e.what());std::fflush(probe_log);}
            return false;
        }
    }
    bool virtual_preview_available(const TargetSpec& output,const std::shared_ptr<const Texture>& image){return can_virtual_preview(output,image);}
    void note_virtual_lease(){++virtual_leases;}
    bool try_preview_scale(const TargetSpec& output,const std::shared_ptr<const Texture>& image){
        if(!image||!detached_depth_certified||!readback_certified||
           !image->width||!image->height||output.width%image->width||output.height%image->height||
           output.width/image->width!=output.height/image->height||!find_alias(image))return false;
        const unsigned factor=output.width/image->width;
        if((factor!=2&&factor!=4&&factor!=8)||!(preview_scale_mask&factor))return false;
        const bool existed=find(output)!=nullptr;
        try{
            auto f=texture_frame(image);f.draws.front().filter=Filter::point;
            const auto before=fixed_replays;
            submit(output,f,existed,{},true,{},{},nullptr,true,true);
            ++preview_scale_draws;preview_scale_replays+=fixed_replays!=before;
            return true;
        }catch(const std::exception& e){
            if(in_scene)throw;
            if(!existed&&find(output))discard(output);
            if(probe_log)std::fprintf(probe_log,"GPU PREVIEW SCALE REJECT %s\n",e.what());
            return false;
        }
    }
    void certify_preview_scale(){
        if(!detached_depth_certified||!readback_certified)return;
        // Diverse nonuniform channels, exact entire output comparison.
        // Use a real GXM producer and its immutable native texture, not
        // host-only scalar parity or a flat initialization color.
        for(unsigned factor:{2u,4u,8u}){
            const unsigned w=40,h=24;
            TargetSpec a{0,0,w,w,h,0};a.depth_base=target_tiles(a);
            TargetSpec b{1024,0,w*factor,w*factor,h*factor,0};b.depth_base=b.color_base+target_tiles(b);
            bool passed=false;size_t errors=0;
            try{
                Texture pattern{w,h,RenderPixels(size_t(w)*h)};
                for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x)
                    pattern.rgba[size_t(y)*w+x]=((x*13+y*7)&255u)|(((x*23+y*31)&255u)<<8)|
                        (((x*37+y*11)&255u)<<16)|(((x*41+y*17)&255u)<<24);
                auto expected=pattern.rgba;
                auto f=texture_frame(std::move(pattern));
                submit(a,f,false,{},true);
                auto produced=snapshot(a);
                auto source=capture(a,true);
                preview_scale_mask|=factor;
                if(produced.rgba==expected&&try_preview_scale(b,source)){
                    const auto got=snapshot(b);
                    for(unsigned y=0;y<b.height;++y)for(unsigned x=0;x<b.width;++x)
                        errors+=got.rgba[size_t(y)*b.width+x]!=expected[size_t(y/factor)*w+x/factor];
                    passed=errors==0;
                }
            }catch(const std::exception& e){
                if(in_scene)throw;
                if(probe_log)std::fprintf(probe_log,"GPU PREVIEW SCALE PROBE REJECT %s\n",e.what());
            }
            finish_pending();if(find(a))discard(a);if(find(b))discard(b);clear_passes();
            if(!passed)preview_scale_mask&=~factor;
            if(probe_log)std::fprintf(probe_log,"GPU PREVIEW SCALE PROBE factor=%u pass=%u mismatch=%u\n",
                factor,unsigned(passed),unsigned(errors));
        }
        preview_scale_draws=preview_scale_replays=0;
    }
    void certify_preview_virtual(){
        if(!preview_scale_mask)return;
        for(unsigned f:{2u,4u,8u})if(preview_scale_mask&f){
            // Independent GPU producer, then compare true full expansion
            // with a small-root binding under nontrivial clamped UVs.
            constexpr unsigned w=40,h=24,dw=93,dh=57;
            TargetSpec a{0,0,w,w,h,0};a.depth_base=target_tiles(a);
            TargetSpec b{1024,0,dw,dw,dh,0};b.depth_base=b.color_base+target_tiles(b);
            bool ok=false;size_t mismatches=0;
            try{
                Texture pattern{w,h,RenderPixels(size_t(w)*h)};
                for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x)
                    pattern.rgba[size_t(y)*w+x]=(x*13+y*7)%256|((x*23+y*31)%256)<<8|
                        ((x*37+y*11)%256)<<16|((x*41+y*17)%256)<<24;
                submit(a,texture_frame(std::move(pattern)),false,{},true);
                auto root=capture(a,true);
                auto expanded=point_scaled_texture(root,w*f,h*f);
                auto oracle=texture_frame(expanded->cpu_copy());
                for(auto& v:oracle.vertices){v.u=v.u*1.31f-.13f;v.v=v.v*.83f+.09f;}
                submit(b,oracle,false,{},true);auto expected=snapshot(b);
                auto test=texture_frame(expanded);
                // CPU copy above must not materialize the actual trial.
                auto view=point_scaled_texture(root,w*f,h*f);
                test.textures[0]=std::move(view);
                test.vertices=oracle.vertices;
                preview_virtual_mask|=f;
                const auto n=virtual_bindings;
                submit(b,test,false,{},true);auto actual=snapshot(b);
                for(size_t i=0;i<actual.rgba.size();++i)mismatches+=actual.rgba[i]!=expected.rgba[i];
                ok=!mismatches&&virtual_bindings>n;
            }catch(const std::exception& e){
                if(in_scene)throw;
                if(probe_log)std::fprintf(probe_log,"GPU PREVIEW VIRTUAL PROBE REJECT %s\n",e.what());
            }
            finish_pending();if(find(a))discard(a);if(find(b))discard(b);clear_passes();
            if(!ok)preview_virtual_mask&=~f;
            if(probe_log)std::fprintf(probe_log,"GPU PREVIEW VIRTUAL PROBE factor=%u pass=%u mismatch=%u\n",f,unsigned(ok),unsigned(mismatches));
        }
        virtual_bindings=virtual_misses=virtual_avoided_bytes=0;
    }
    bool cached_graph_result(const NativeGraphPacket& packet){
        try{return bool(find_pass(graph_replay,graph_replay_key(packet,&cpu_pass_inputs)));}
        catch(const std::bad_alloc&){return false;}
    }
    // Approximate preview ONLY: independently compile and certify the smaller render target.
    // A reduced pipeline has a distinct width/height certification key.
    // Scratch is a private, nonoverlapping native target, never a guest
    // EDRAM owner. Return its immutable sampled lease, not a CPU copy.
    std::optional<TargetSpec> preview_scratch(const TargetSpec& output,uint32_t w,uint32_t h){
        if(targets.size()>=max_targets)return {};
        TargetSpec scratch{0,0,w,w,h,0};
        const auto tiles=target_tiles(scratch);
        if(!tiles||tiles>1024)return {};
        for(int base=int(2048-2*tiles);base>=0;--base){
            scratch.color_base=uint32_t(base);scratch.depth_base=uint32_t(base)+tiles;
            if(targets_overlap(scratch,output))continue;
            if(std::none_of(targets.begin(),targets.end(),[&](const auto& t){return targets_overlap(scratch,t->spec);}))
                return scratch;
        }
        return {};
    }
    bool direct_preview_seed(const std::shared_ptr<const Texture>& image){
        if(!image)return false;
        if(find_alias(image))return true;
        auto scale=point_scale_binding(image,Filter::point,Address::clamp,Address::clamp);
        if(turbo_color&&scale.root&&(preview_virtual_mask&scale.factor)&&scale.root->cpu_resident())return true;
        if(scale.root&&(preview_virtual_mask&scale.factor)&&find_alias(scale.root)){
            if(scale.swizzle==0x688)return true;
            if(turbo_color)for(unsigned j=0;j<view_swizzles.size();++j)
                if((view_mask&(1u<<j))&&view_swizzles[j]==scale.swizzle)return true;
        }
        if(turbo_color&&image->deferred&&!image->deferred->point_scale()&&!image->deferred->physical_view()){
            auto root=image->deferred->view_source();
            if(root&&root->width==image->width&&root->height==image->height&&find_alias(root))
                for(unsigned j=0;j<view_swizzles.size();++j)
                    if((view_mask&(1u<<j))&&view_swizzles[j]==image->deferred->view_swizzle())return true;
        }
        if(image->deferred&&image->deferred->physical_view()){
            const auto grid=*image->deferred->physical_view();
            const unsigned x=unsigned(int(grid.dest_x)-int(grid.source_x)+1);
            const unsigned y=unsigned(int(grid.dest_y)-int(grid.source_y)+1);
            auto root=image->deferred->view_source();
            return root&&x<3&&y<3&&(physical_grid_mask&(1u<<(x+3*y)))&&find_alias(root);
        }
        return false;
    }
    std::shared_ptr<const Texture> try_preview_fixed(const TargetSpec& output,const Frame& reduced,
            unsigned factor,std::optional<uint32_t> uniform,const std::shared_ptr<const Texture>& seed){
        if(!detached_depth_certified||!readback_certified||explicit_readback||
           !(preview_virtual_mask&factor)||output.width%factor||output.height%factor||
           (seed&&!direct_preview_seed(seed))||
           (virtual_leases>=12&&virtual_misses*2>=virtual_leases))return {};
        auto scratch=preview_scratch(output,output.width/factor,output.height/factor);
        if(!scratch)return {};
        try{
            // Restore the old logical color directly from its certified
            // GPU view onto the small surface. No full-plane expansion.
            submit(*scratch,reduced,false,{},true,uniform,seed,nullptr,true,false,true);
            auto image=capture(*scratch,true);
            discard(*scratch);
            if(can_virtual_preview(output,image))return image;
        }catch(const std::exception& e){
            if(in_scene)throw;
            if(find(*scratch))discard(*scratch);
            if(probe_log)std::fprintf(probe_log,"GPU COMPACT FIXED REJECT %s\n",e.what());
        }
        return {};
    }
    std::shared_ptr<const Texture> try_preview_graph(const TargetSpec& output,
            const NativeGraphPacket& packet,const Frame& reduced){
        auto scratch=preview_scratch(output,packet.width,packet.height);
        if(!scratch||!try_graph(*scratch,packet,false,reduced,reduced.draws.front()))return {};
        try{
            auto image=capture(*scratch,true);
            discard(*scratch);
            return image;
        }catch(...){if(find(*scratch)&&!in_scene)discard(*scratch);throw;}
    }
    void clear_depth(const TargetSpec& spec,float depth_value,uint8_t stencil){
        finish_pending();prune_aliases();
        auto& t=ensure(spec,true);
        if(!t.valid||!std::isfinite(depth_value)||depth_value<0||depth_value>1)throw std::invalid_argument("invalid depth clear");
        auto next=target_color_slot(t,true);
        if(!t.storage[next]||t.storage[next].use_count()!=1)t.allocate_color(next);
        prime_color_slot(t,next);
        t.ensure_depth();
        sceGxmDepthStencilSurfaceSetBackgroundDepth(&t.depth,depth_value);
        sceGxmDepthStencilSurfaceSetBackgroundStencil(&t.depth,stencil);
        sceGxmDepthStencilSurfaceSetForceLoadMode(&t.depth,SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
        scene(nullptr,t.rt,&t.color[next],&t.depth,t.color_sync[next],spec.width,spec.height,true,&t.image[t.current]);
        t.current=next;t.gpu_written[next]=true;
    }
    const uint32_t* transfer_readback(NativeTarget& t,unsigned slot){
        finish_pending();
        PerfTimer timer{readback_us};
        const auto bytes=t.pitch*t.spec.height*4;
        if(!readback_buffer||readback_buffer->bytes<bytes)
            readback_buffer=std::make_unique<Block>(bytes,SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,Map::data,SCE_GXM_MEMORY_ATTRIB_RW,true);
        constexpr auto format=SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR;
        check(sceGxmTransferCopy(t.spec.width,t.spec.height,0,0,SCE_GXM_TRANSFER_COLORKEY_NONE,
            format,SCE_GXM_TRANSFER_LINEAR,t.storage[slot]->data,0,0,t.pitch*4,
            format,SCE_GXM_TRANSFER_LINEAR,readback_buffer->data,0,0,t.pitch*4,t.color_sync[slot],SCE_GXM_TRANSFER_FRAGMENT_SYNC,nullptr),"native color transfer");
        check(sceGxmTransferFinish(),"native color transfer fence");
        ++transfer_reads;
        return static_cast<const uint32_t*>(readback_buffer->data);
    }
    Texture snapshot(const TargetSpec& spec){
        auto t=find(spec);
        if(!t||!t->valid)throw std::invalid_argument("unknown native target");
        if(!readback_certified||explicit_readback||t->readback_transfer[t->current])finish_pending();
        else finish_for_color(*t->storage[t->current]);
        Texture result{spec.width,spec.height,RenderPixels(size_t(spec.width)*spec.height)};
        auto src=(explicit_readback||t->readback_transfer[t->current])&&t->gpu_written[t->current]?transfer_readback(*t,t->current):
            static_cast<const uint32_t*>(t->storage[t->current]->data);
        for(uint32_t y=0;y<spec.height;++y)
            std::copy_n(src+size_t(y)*t->pitch,spec.width,result.rgba.data()+size_t(y)*spec.width);
        return result;
    }
    std::shared_ptr<const Texture> capture(const TargetSpec& spec,bool defer_cpu=false){
        auto* target=find(spec);
        if(!target||!target->valid)throw std::invalid_argument("unknown native capture");
        auto& t=*target;auto& storage=t.storage[t.current];
        if(!defer_cpu){
            if(!readback_certified||explicit_readback||t.readback_transfer[t.current])finish_pending();
            else finish_for_color(*storage);
        }
        prune_aliases();
        // A pinned color block is immutable until its aliases expire.
        // Repeated resolves of the same generation reuse the CPU image
        // and GXM descriptor, without another framebuffer copy.
        PassReplay* retained=nullptr;
        for(auto* cache:{&graph_replay,&fixed_replay})for(auto& pass:*cache)if(pass.storage==storage){
            retained=&pass;
            if(retained->captured){++pass_captures;if(!defer_cpu)(void)retained->captured->pixels();return retained->captured;}
        }
        for(auto& alias:aliases)if(alias.storage==storage)if(auto hit=alias.source.lock()){
            if(retained)retained->captured=hit;
            if(!defer_cpu)(void)hit->pixels();
            return hit;
        }
        const bool lazy=defer_cpu&&readback_certified&&t.readback_primed[t.current]&&
            !explicit_readback&&!t.readback_transfer[t.current]&&storage->bytes<=alias_budget;
        // Make room before exporting a new generation, so bounded eviction
        // cannot leave an untracked native backing on allocation failure.
        if(storage->bytes<=alias_budget)
            while(aliases.size()>=max_frame_textures||alias_bytes+storage->bytes>alias_budget)forget_alias(0);
        std::shared_ptr<const Texture> result;
        if(lazy){
            auto image=std::make_shared<Texture>();image->width=spec.width;image->height=spec.height;
            auto* producer=producing(storage->data);
            if(producer&&!producer->generation)producer->generation=std::make_shared<GenerationFence>();
            auto fence=producer?producer->generation:std::shared_ptr<GenerationFence>{};
            auto pixels=size_t(spec.width)*spec.height;
            image->deferred=std::make_shared<DeferredTexturePixels>(pixels,
                [this,storage,fence,stats=generation_copy_stats,w=spec.width,h=spec.height,pitch=t.pitch,pixels]{
                    if(fence&&!fence->complete)finish_for_color(*storage);
                    RenderPixels result(pixels);
                    auto src=static_cast<const uint32_t*>(storage->data);
                    for(uint32_t y=0;y<h;++y)std::copy_n(src+size_t(y)*pitch,w,result.data()+size_t(y)*w);
                    ++stats->copies;stats->bytes+=pixels*4;
                    return result;
                });
            result=std::move(image);++exported_generations;exported_bytes+=pixels*4;
            native_export_pending+=bool(fence);
        }else result=std::make_shared<const Texture>(snapshot(spec));
        if(retained)retained->captured=result;
        if(storage->bytes<=alias_budget){
            aliases.push_back({result,storage,t.image[t.current]});
            alias_bytes+=storage->bytes;
        }
        return result;
    }
    size_t native_resolve_samples()const noexcept{return alias_samples;}
    void report_texture_cache(FILE* log)const{
        size_t user=0,cdram=0,expired=0;
        for(const auto& t:cache){
            (t.storage->in_cdram?cdram:user)+=t.storage->bytes;
            if(t.source.expired())expired+=t.storage->bytes;
        }
        std::fprintf(log,"GPU SCENE OWNERSHIP waits=%u parked=%u unrelated_discards=%u scoped_reads=%u pending=%u\n",
            unsigned(full_waits),unsigned(parked_targets),unsigned(unrelated_discards),unsigned(scoped_reads),unsigned(pending_scene));
        std::fprintf(log,"GPU FRAGMENT NOTIFY enabled=%u issued=%u retired=%u fallback=%u scoped=%u scanout_scoped=%u\n",
            unsigned(notification_certified),unsigned(notification_issued),unsigned(notification_retired),unsigned(notification_fallbacks),unsigned(notification_scoped),unsigned(scanout_scoped));
        std::fprintf(log,"GPU NOTIFY POLL tries=%u hits=%u cooldown=%u\n",unsigned(notification_poll_tries),unsigned(notification_poll_hits),notification_poll.cooldown());
        std::fprintf(log,"GPU PREVIEW SCALE mask=%x native=%u replay=%u scanout_fused=%u\n",preview_scale_mask,
            unsigned(preview_scale_draws),unsigned(preview_scale_replays),unsigned(preview_scanout_fused));
        std::fprintf(log,"GPU PREVIEW VIRTUAL mask=%x leases=%u bindings=%u misses=%u avoided_bytes=%llu\n",preview_virtual_mask,
            unsigned(virtual_leases),unsigned(virtual_bindings),unsigned(virtual_misses),(unsigned long long)virtual_avoided_bytes);
        std::fprintf(log,"GPU NATIVE GRID mask=%03x restores=%u bytes=%llu shader_views=%u shader_view_bytes=%llu\n",
            physical_grid_mask,unsigned(grid_restore_bindings),(unsigned long long)grid_restore_bytes,
            unsigned(shader_view_bindings),(unsigned long long)shader_view_bytes);
        std::fprintf(log,"GPU NATIVE VIEWS mask=%x bindings=%u avoided_bytes=%llu\n",view_mask,unsigned(native_view_bindings),(unsigned long long)native_view_bytes);
        std::fprintf(log,"GPU GRAPH QUEUE enabled=%u peak=%u queued=%u hazard_waits=%u replay_waits_avoided=%u\n",
            unsigned(graph_queue_enabled),flight_peak,unsigned(graph_queued),unsigned(graph_hazard_waits),unsigned(graph_saved_replay_waits));
        std::fprintf(log,"GPU INDEPENDENT FIXED GRAPH mask=%x queued=%u\n",unsigned(fixed_graph_queue_mask),unsigned(fixed_graph_queued));
        std::fprintf(log,"GPU DRAW RUNS enabled=%u saved=%u\n",unsigned(draw_runs_certified),unsigned(draw_runs_saved));
        std::fprintf(log,"GPU FIXED QUEUE enabled=%u preserve=%u queued=%u oversize=%u alloc_fail=%u\n",unsigned(fixed_queue_enabled),unsigned(fixed_queue_preserve_enabled),unsigned(fixed_queued),unsigned(fixed_queue_oversize),unsigned(fixed_queue_alloc_fail));
        std::fprintf(log,"GPU FEEDBACK QUEUE graph=%x,%x,%x,%x fixed=%x,%x,%x,%x edges=%u\n",
            feedback_masks[0],feedback_masks[1],feedback_masks[2],feedback_masks[3],
            feedback_masks[4],feedback_masks[5],feedback_masks[6],feedback_masks[7],unsigned(feedback_edges));
        std::fprintf(log,"GPU GRAPH CERTIFICATION validations=%u flat=%u challenges=%u challenge_passes=%u\n",
            unsigned(graph_validation_draws),unsigned(graph_flat_validations),unsigned(graph_challenges),unsigned(graph_challenge_passes));
        std::fprintf(log,"GPU NATIVE GENERATIONS exported=%u pending_exports=%u bytes=%llu cpu_copies=%u cpu_bytes=%llu direct_scanout=%u aliases=%u\n",
            unsigned(exported_generations),unsigned(native_export_pending),(unsigned long long)exported_bytes,unsigned(generation_copy_stats->copies),(unsigned long long)generation_copy_stats->bytes,unsigned(native_scanout),unsigned(aliases.size()));
        std::fprintf(log,"GPU SCANOUT VIEWS count=%u avoided_bytes=%llu\n",unsigned(scanout_views),(unsigned long long)scanout_view_bytes);
        std::fprintf(log,"GPU PASS REPLAY graph=%u fixed=%u captures=%u pinned=%u\n",
            unsigned(graph_replays),unsigned(fixed_replays),unsigned(pass_captures),
            unsigned(pass_bytes()));
        std::fprintf(log,"GPU EXACT SEED REPLAY keys=%u hits=%u cpu_content_hits=%u cpu_content_bytes=%u\n",unsigned(seeded_keys),unsigned(seeded_replays),unsigned(cpu_pass_inputs.hits()),unsigned(cpu_pass_inputs.bytes()));
        std::fprintf(log,"GPU REPLAY ADMISSION graph_keys=%u transient_bypass=%u adopted=%u graph_detached=%u gates=%u/%u\n",unsigned(graph_key_hits),unsigned(graph_admission_bypass),unsigned(cross_target_replays),unsigned(graph_detached),unsigned(cross_target_replay_certified),unsigned(graph_detach_certified));
        std::fprintf(log,"GPU COMPACT INGEST mask=%05x linear=%05x binds=%u misses=%u bytes=%llu rgba_avoided=%llu\n",compact_bind_mask,compact_linear_mask,unsigned(compact_bindings),unsigned(compact_misses),(unsigned long long)compact_uploaded_bytes,(unsigned long long)compact_rgba_avoided);
        std::fprintf(log,"GPU POOL DIRECT bindings=%u saved_upload_bytes=%llu\n",unsigned(pool_direct_bindings),(unsigned long long)pool_saved_bytes);
        std::fprintf(log,"GPU READBACK transfer_mode=%u transfers=%u recovered=%u time_us=%llu certified=%u primed_slots=%u slot_failures=%u slot_transfer=%u\n",unsigned(explicit_readback),transfer_reads,transfer_recoveries,(unsigned long long)readback_us,unsigned(readback_certified),primed_slots,slot_failures,slot_transfer_fallbacks);
        std::fprintf(log,"GPU TARGET RESIDENCY alloc=%u reuse=%u idle=%u bytes=%u\n",unsigned(target_allocations),unsigned(target_reuses),unsigned(idle_targets.size()),unsigned(idle_bytes()));
        std::fprintf(log,"GPU COMPACT ARENA alloc=%u reuse=%u evict=%u idle=%u bytes=%u\n",
            unsigned(compact_allocations),unsigned(compact_reuses),unsigned(compact_evictions),unsigned(compact_targets.size()),unsigned(compact_bytes()));
        size_t live_depth=0,live_color=0,depthless=0;
        auto account=[&](const NativeTarget& t){
            const auto z=(t.d?t.d->bytes:0)+(t.s?t.s->bytes:0);
            live_depth+=z;live_color+=t.bytes()-z;depthless+=!z;
        };
        for(const auto& t:targets)account(*t);
        for(const auto& t:idle_targets)account(*t);
        for(const auto& t:pending_discards)if(t)account(*t);
        std::fprintf(log,"GPU TARGET PLANES color_bytes=%u depth_bytes=%u depthless=%u\n",
            unsigned(live_color),unsigned(live_depth),unsigned(depthless));
        std::fprintf(log,"GPU NATIVE CACHE user=%u cdram=%u expired=%u logical=%u uploads=%u reused=%u\n",
            unsigned(user),unsigned(cdram),unsigned(expired),unsigned(cache_charge),unsigned(cache_uploads),unsigned(cache_reuses));
    }
    void present_target(const TargetSpec& spec){
        direct_active=false;last_presented.reset();
        auto t=find(spec);
        if(!t||!t->valid)throw std::invalid_argument("unknown present target");
        {PerfTimer timer{scanout_scene_us};scene(nullptr,target,&colors[back],&depth,sync[back],width,height,true,&t->image[t->current]);}flip();
    }
};
}
struct GxmBackend::Impl {
    Renderer renderer;
    void* restore=nullptr;
    ReferenceTargetRenderer shadow{true};
    struct NativeState : HybridValidity {TargetSpec spec;};
    NativeTextureViews texture_views;
    std::vector<NativeState> native_targets;
    size_t unsupported_draws=0,profile_rejects=0,depth_rejects=0,avoided_reads=0,lattice_draws=0,depth_write_only=0;
    uint64_t lower_us=0,cpu_us=0,native_us=0,preview_us=0;
    unsigned preview_factor=GxmBackend::configured_preview_factor();
    size_t forwarded_copies=0,forwarded_bytes=0;
    size_t preview_draws=0,preview_gpu_attempts=0,preview_gpu_draws=0,preview_expands=0,preview_early=0,preview_native_scales=0;
    size_t detached_batches=0,detached_draws=0,restore_elisions=0;
    size_t compact_fixed_attempts=0,compact_fixed_draws=0,compact_fixed_seeds=0;
    size_t speed_source_attempts=0,speed_source_forwards=0,compact_msaa_forwards=0;
    size_t turbo_attempts=0,turbo_forwards=0,turbo_compact_batches=0,turbo_compact_rejects=0,turbo_sample_planes=0;
    size_t cpu_compact_attempts=0,cpu_compact_batches=0,cpu_compact_rejects=0,cpu_compact_pixels=0,uniform_depth_specializations=0;
    uint64_t cpu_compact_us=0;
    bool cpu_compact_enabled=true;
    uint64_t compact_fixed_pixels=0;
    size_t depth_seed_passes=0,depth_seed_rectangles=0,depth_seed_rejects=0;
    size_t native_draws=0,cpu_draws=0,transfers=0,uniform_seeds=0,frames=0,dual_draws=0,triple_draws=0,cpu_lowered=0,fast_clears=0,clip_draws=0,alpha_draws=0,msaa_draws=0;
    NativeGraphCache material_cache;
    size_t graph_attempts=0,graph_compiled=0,graph_draws=0,graph_dep_compiled=0,graph_dep_draws=0,depth_only_elided=0,depth_only_journaled=0;uint64_t graph_us=0;
    std::vector<std::string> graph_rejections;
    std::vector<uint64_t> reported_shapes;
    void describe_fallback(FILE* log,const TargetSpec& spec,const Draw& d,unsigned reason,const Draw* native=nullptr){
        if(!log||!d.programmable||reported_shapes.size()>=32)return;
        const auto& p=*d.programmable;
        if(!p.pixel){
            uint64_t id=0x8000000000000000ull|uint64_t(d.count)<<16|uint64_t(d.depth)|uint64_t(reason)<<40;
            if(std::find(reported_shapes.begin(),reported_shapes.end(),id)==reported_shapes.end()){
                reported_shapes.push_back(id);
                std::fprintf(log,"GPU FALLBACK DEPTH reason=%u target=%ux%u indices=%u vertices=%u test=%u write=%u clamp=%u\n",
                    reason,spec.width,spec.height,d.count,unsigned(p.vertices.size()),unsigned(d.depth),unsigned(d.depth_write),unsigned(d.depth_clamp));
                std::fflush(log);
            }
            return;
        }
        const auto& ps=*p.pixel;
        uint64_t sig=1469598103934665603ull;
        auto mix=[&](uint32_t w){sig=(sig^w)*1099511628211ull;};
        uint32_t vops=0,fetches=0,pred=0,clause_pred=0;uint64_t sops=0;
        for(const auto& i:ps.ops){
            mix(i.a);mix(i.b);mix(i.c);mix(i.fetch);
            if(i.fetch){++fetches;pred+=i.b>>31;}
            else {vops|=1u<<((i.c>>24)&31);sops|=uint64_t(1)<<(i.a>>26);pred+=bool(i.b&(1u<<28));}
        }
        for(const auto& c:ps.clauses){mix(c.kind);mix(c.condition);mix(c.count);mix(c.end);clause_pred+=(c.kind&3)==2;}
        const auto shader_id=sig;
        mix(reason);mix(d.count);mix(d.color_mask);mix(effective_blend_word(d));mix(unsigned(d.depth));mix(d.depth_write);mix(d.alpha_test?unsigned(*d.alpha_test)+1:0);
        if(std::find(reported_shapes.begin(),reported_shapes.end(),sig)!=reported_shapes.end())return;
        reported_shapes.push_back(sig);
        const auto graph=prepare_draw_fragment(p);
        const auto sc=effective_scissor(d,spec.width,spec.height);
        std::fprintf(log,"GPU FALLBACK SHAPE id=%016llx reason=%u target=%ux%u indices=%u vertices=%u ops=%u clauses=%u fetch=%u graph=%u nodes=%u pred=%u pred_clause=%u kill=%u inputs=%04x varying=%04x samplers=%08x vops=%08x sops=%016llx blend=%08x mask=%x depth=%u write=%u stencil=%u/%u alpha=%u cull=%u sc=%u,%u,%u,%u\n",
            (unsigned long long)shader_id,reason,spec.width,spec.height,d.count,unsigned(p.vertices.size()),unsigned(ps.ops.size()),unsigned(ps.clauses.size()),fetches,unsigned(bool(graph)),unsigned(graph?graph->nodes.size():0),pred,clause_pred,unsigned(ps.may_discard),
            unsigned(ps.input_read_mask),unsigned(p.varying_mask),ps.texture_mask,vops,(unsigned long long)sops,effective_blend_word(d),unsigned(d.color_mask),unsigned(d.depth),unsigned(d.depth_write),
            unsigned(d.stencil_front.test),unsigned(d.stencil_back.test),d.alpha_test?unsigned(*d.alpha_test)+1:0,unsigned(d.cull),sc.left,sc.top,sc.right,sc.bottom);
        if(native)std::fprintf(log,"GPU FALLBACK LOWERED id=%016llx material=%u clip=%u affine=%u float=%u combine=%u filter=%u/%u/%u reads_depth=%u writes_depth=%u\n",
            (unsigned long long)shader_id,unsigned(native->material),unsigned(native->clip_position),unsigned(native->affine_texture),
            unsigned(native->float_color),unsigned(native->texture_combine),unsigned(native->filter),unsigned(native->second_filter),unsigned(native->third_filter),
            unsigned(native_reads_depth(*native)),unsigned(native_writes_depth(*native)));
        for(unsigned j=0;j<32;++j)if(ps.texture_mask&(1u<<j)){
            const auto& a=p.samplers[j];if(a.texture)std::fprintf(log,"GPU FALLBACK SAMPLER id=%016llx slot=%u size=%ux%u filter=%u min=%u u=%u v=%u depth=%u\n",
                (unsigned long long)shader_id,j,a.texture->width,a.texture->height,unsigned(a.filter),unsigned(a.min_filter.value_or(a.filter)),unsigned(a.u),unsigned(a.v),unsigned(a.texture->depth24));
        }
        std::fflush(log);
    }

    auto find(const TargetSpec& spec){
        return std::find_if(native_targets.begin(),native_targets.end(),[&](const auto& t){return t.spec==spec;});
    }
    bool active(const TargetSpec& spec){auto it=find(spec);return it!=native_targets.end()&&it->native_color_valid;}
    void sync_color(const TargetSpec& spec){
        auto it=find(spec);if(it==native_targets.end()||!it->native_color_valid||it->shadow_color_valid)return;
        shadow.adopt_native_color(spec,*renderer.capture(spec));++transfers;it->shadow_color_valid=true;
    }
    void cpu_written(const TargetSpec& spec,bool color,bool depth){
        auto it=find(spec);if(it!=native_targets.end())it->cpu_written(color,depth);
    }
    void retire(const TargetSpec& spec){
        auto it=find(spec);
        if(it==native_targets.end()){shadow.discard(spec);return;}
        // Preserve a full physical color plane as the same immutable
        // GXM generation that resolves/fetches already use. No readback
        // or physical tile expansion unless the sample layout requires it.
        bool projected=false;
        if(it->native_color_valid&&!it->shadow_color_valid&&shadow.can_archive_native_color(spec))
            projected=shadow.discard_native_color(spec,renderer.capture(spec,true));
        if(!projected){sync_color(spec);shadow.discard(spec);}
        renderer.discard(spec);native_targets.erase(it);
    }
    void report(FILE* log){
        ++frames;
        if(log&&(frames<=3||frames%30==0)){
            std::fprintf(log,"GPU HYBRID frames=%u native_draws=%u cpu_draws=%u color_handoffs=%u uniform_seeds=%u cpu_lowered=%u fast_clears=%u clip=%u alpha=%u msaa=%u metadata_pending=%u replayed=%u dropped=%u baked_views=%u bake_hits=%u dual_draws=%u triple_draws=%u unsupported=%u profile_rejects=%u depth_rejects=%u avoided_reads=%u lower_us=%llu cpu_us=%llu native_us=%llu replay_hits=%u replay_misses=%u replay_bytes=%u lattice_draws=%u depth_write_only=%u preview_factor=%u preview_draws=%u preview_us=%llu\n",
                unsigned(frames),unsigned(native_draws),unsigned(cpu_draws),unsigned(transfers),unsigned(uniform_seeds),unsigned(cpu_lowered),
                unsigned(fast_clears),unsigned(clip_draws),unsigned(alpha_draws),unsigned(msaa_draws),
                unsigned(shadow.deferred_metadata_count()),unsigned(shadow.metadata_replayed()),unsigned(shadow.metadata_dropped()),unsigned(texture_views.bake_count()),unsigned(texture_views.bake_hits()),unsigned(dual_draws),unsigned(triple_draws),
                unsigned(unsupported_draws),unsigned(profile_rejects),unsigned(depth_rejects),unsigned(avoided_reads),
                (unsigned long long)lower_us,(unsigned long long)cpu_us,(unsigned long long)native_us,
                unsigned(shadow.replay_hits()),unsigned(shadow.replay_misses()),unsigned(shadow.replay_bytes()),unsigned(lattice_draws),unsigned(depth_write_only),preview_factor,unsigned(preview_draws),(unsigned long long)preview_us);
            std::fprintf(log,"GPU NATIVE COPY FORWARD count=%u logical_bytes=%llu\n",unsigned(forwarded_copies),(unsigned long long)forwarded_bytes);
            std::fprintf(log,"GPU PREVIEW LEASE native_scales=%u lazy=%u\n",unsigned(preview_native_scales),unsigned(preview_expands));
            std::fprintf(log,"GPU PREVIEW NATIVE attempts=%u passed=%u cpu_fallback=%u expands=%u early=%u\n",unsigned(preview_gpu_attempts),unsigned(preview_gpu_draws),unsigned(preview_draws-preview_gpu_draws),unsigned(preview_expands),unsigned(preview_early));
            const auto& mc=material_cache.stats();
            std::fprintf(log,"GPU MATERIAL CACHE hits=%llu misses=%llu stores=%llu evictions=%llu bypass=%llu\n",
                (unsigned long long)mc.hits,(unsigned long long)mc.misses,(unsigned long long)mc.stores,
                (unsigned long long)mc.evictions,(unsigned long long)mc.bypasses);
            std::fprintf(log,"GPU GRAPH attempts=%u compiled=%u draws=%u dependent_compiled=%u dependent_draws=%u us=%llu\n",unsigned(graph_attempts),unsigned(graph_compiled),unsigned(graph_draws),unsigned(graph_dep_compiled),unsigned(graph_dep_draws),(unsigned long long)graph_us);
            std::fprintf(log,"GPU NATIVE DEPTH SEED enabled=%u passes=%u rectangles=%u rejected=%u\n",
                unsigned(renderer.can_seed_depth()),unsigned(depth_seed_passes),unsigned(depth_seed_rectangles),unsigned(depth_seed_rejects));
            std::fprintf(log,"GPU UNIFORM DEPTH fast=%u resolves=%u elided_scenes=%u solid_tiles=%u dense_tiles=%u archive_bytes=%u\n",unsigned(shadow.uniform_depth_fast()),unsigned(shadow.uniform_depth_resolves()),unsigned(depth_only_elided),unsigned(shadow.backing_solid_tiles()),unsigned(shadow.backing_dense_tiles()),unsigned(shadow.backing_bytes()));
            std::fprintf(log,"GPU EDRAM PROJECTIONS count=%u bytes=%u hits=%u materialized=%u replaced=%u\n",
                unsigned(shadow.backing_projections()),unsigned(shadow.backing_projected_bytes()),unsigned(shadow.backing_projection_hits()),
                unsigned(shadow.backing_projection_materializations()),unsigned(shadow.backing_projection_replacements()));
            std::fprintf(log,"GPU EDRAM GRID hits=%u\n",unsigned(shadow.backing_projection_grid_hits()));
            std::fprintf(log,"GPU EDRAM TILES retired=%u expanded=%u color_restores=%u depth_restores=%u\n",
                unsigned(shadow.backing_projection_tiles_retired()),unsigned(shadow.backing_projection_tiles_materialized()),
                unsigned(shadow.backing_color_restores()),unsigned(shadow.backing_depth_restores()));
            std::fprintf(log,"GPU DEPTH JOURNAL elided=%u\n",unsigned(depth_only_journaled));
            std::fprintf(log,"GPU DETACHED DEPTH batches=%u draws=%u prefix_restore_elisions=%u\n",unsigned(detached_batches),unsigned(detached_draws),unsigned(restore_elisions));
            std::fprintf(log,"GPU SPEED SOURCE attempts=%u forwards=%u compact_msaa=%u\n",
                unsigned(speed_source_attempts),unsigned(speed_source_forwards),unsigned(compact_msaa_forwards));
            std::fprintf(log,"GPU TURBO source_attempts=%u source_forwards=%u compact_batches=%u compact_rejects=%u representative_msaa=%u\n",
                unsigned(turbo_attempts),unsigned(turbo_forwards),unsigned(turbo_compact_batches),unsigned(turbo_compact_rejects),unsigned(turbo_sample_planes));
            std::fprintf(log,"GPU COMPACT FIXED attempts=%u draws=%u seeds=%u pixels_avoided=%llu\n",
                unsigned(compact_fixed_attempts),unsigned(compact_fixed_draws),unsigned(compact_fixed_seeds),
                (unsigned long long)compact_fixed_pixels);
            std::fprintf(log,"GPU CPU COMPOSITOR attempts=%u batches=%u rejects=%u pixels=%u us=%llu uniform_depth=%u\n",
                unsigned(cpu_compact_attempts),unsigned(cpu_compact_batches),unsigned(cpu_compact_rejects),unsigned(cpu_compact_pixels),
                (unsigned long long)cpu_compact_us,unsigned(uniform_depth_specializations));
            renderer.report_texture_cache(log);std::fflush(log);
        }
    }
    explicit Impl(void* p,FILE* log,bool movie_only=false):restore(p){
        if(!p)throw std::invalid_argument("restore framebuffer required");
        // Explicit user-controlled test mode. An exact build defaults
        // to zero. A separately labeled private preview build may choose
        // a factor; the file can override it with 0 for exact quality.
        if(log&&preview_factor){std::fprintf(log,"GPU APPROXIMATE POSTFX PREVIEW factor=%u (8=omit neighborhood effects; 16=omit dependent single-source effects and compact detached color batches)\n",preview_factor);std::fflush(log);}
        renderer.init(log,movie_only);
        // Run exact device certification before allowing lossy Turbo bindings.
        renderer.enable_turbo_color(preview_factor==16);
        if(auto* f=std::fopen("ux0:data/vita-recomp-probe/turbo_cpu_compact.txt","r")){
            unsigned enabled=1;if(std::fscanf(f,"%u",&enabled)==1)cpu_compact_enabled=enabled!=0;
            std::fclose(f);
        }
    }
    ~Impl(){if(restore){try{renderer.finish_display();present_display(restore);}catch(...){}}}
};
unsigned GxmBackend::configured_preview_factor()noexcept{
#ifdef VITA_LOCAL_POSTFX_PREVIEW
    unsigned factor=VITA_LOCAL_POSTFX_PREVIEW;
#else
    unsigned factor=0;
#endif
    if(auto* file=std::fopen("ux0:data/vita-recomp-probe/fast_postfx.txt","r")){
        unsigned v=0;if(std::fscanf(file,"%u",&v)==1&&(v==0||v==2||v==4||v==8||v==16))factor=v;
        std::fclose(file);
    }
    return factor;
}
GxmBackend::GxmBackend(void* restore,bool programmable,FILE* log):restore_(restore),programmable_(programmable),log_(log){if(!restore)throw std::invalid_argument("restore framebuffer required");}
GxmBackend::Impl& GxmBackend::ensure(){
    if(!impl_)impl_=std::make_unique<Impl>(restore_,log_);
    return *impl_;
}
GxmBackend::~GxmBackend()=default;
void GxmBackend::draw(const Frame& frame){ensure().renderer.draw(frame);}
bool GxmBackend::scoped_presentation()const noexcept{return impl_&&impl_->preview_factor==16&&programmable_;}
bool GxmBackend::gpu_idle()const noexcept{return !impl_||impl_->renderer.idle();}
void GxmBackend::wait_gpu(){if(impl_)impl_->renderer.finish_pending();}
void GxmBackend::benchmark_native(FILE* out){
    if(!out)throw std::invalid_argument("benchmark output");
    ensure().renderer.benchmark_native(out);
    // End-to-end PM4 traffic (guest fetch, vertex/fragment translation,
    // waits, resolve and sampling). Use no present/vblank in timed loops.
    EdramFixture native(*this);
    ReferenceTargetRenderer reference;
    EdramFixture oracle(reference);
    const auto expected=oracle.frame(.25f);
    native.render(.25f);wait_gpu();
    std::array<uint64_t,7> durations{},wait{};
    for(unsigned i=0;i<durations.size();++i){
        auto start=PerfClock::now();native.render(.25f);auto submitted=PerfClock::now();wait_gpu();auto done=PerfClock::now();
        durations[i]=std::chrono::duration_cast<std::chrono::microseconds>(done-start).count();
        wait[i]=std::chrono::duration_cast<std::chrono::microseconds>(done-submitted).count();
    }
    auto actual=snapshot(EdramFixture::big_target);
    unsigned matched=0;
    for(unsigned j=0;j<8;++j)for(unsigned i=0;i<8;++i){
        const auto offset=size_t((2*j+1)*expected.height/16)*expected.width+(2*i+1)*expected.width/16;
        bool same=true;
        for(unsigned k=0;k<4;++k)same&=std::abs(int((expected.rgba[offset]>>(8*k))&255)-int((actual.rgba[offset]>>(8*k))&255))<=3;
        matched+=same;
    }
    std::sort(durations.begin(),durations.end());std::sort(wait.begin(),wait.end());
    std::fprintf(out,"pm4_resolve_composite,960,544,7,3,%llu,%llu,%llu,0,0,%s\n",
        (unsigned long long)durations[3],(unsigned long long)durations[6],(unsigned long long)wait[3],
        matched==64?"PASS":"FAIL");
    if(log_)std::fprintf(log_,"BENCHMARK PM4 parity=%u/64 submissions=%u resolves=%u\n",matched,
        unsigned(native.bridge().submissions()),unsigned(native.bridge().resolves()));
    std::fflush(out);
}
void GxmBackend::trim_optional_caches() noexcept{if(impl_){impl_->shadow.trim_optional_caches();impl_->texture_views.trim();impl_->renderer.trim_idle();}}
void GxmBackend::restore_edram_target(const TargetSpec& spec){
    if(!programmable_)throw std::logic_error("EDRAM transfer unavailable");
    ensure().shadow.restore_edram_target(spec);
}
void GxmBackend::clear_region(const TargetSpec& spec,Scissor rect,std::optional<uint32_t> color,
                              std::optional<std::pair<float,uint8_t>> depth){
    if(!programmable_)throw std::logic_error("partial clear unavailable");
    auto& b=ensure();
    bool full=rect.left==0&&rect.top==0&&rect.right==spec.width&&rect.bottom==spec.height;
    if(color&&!full)b.sync_color(spec);
    b.shadow.clear_region(spec,rect,color,depth);
    b.cpu_written(spec,bool(color),bool(depth));
}
std::shared_ptr<const Texture> GxmBackend::resolve_samples(const TargetSpec& spec,uint8_t sample,bool depth){
    auto& b=ensure();
    if(programmable_){
        if(depth||!b.active(spec))return b.shadow.resolve_samples(spec,sample,depth);
        bool sample_zero=!spec.samples_log2||(sample<4&&!(sample&((1u<<spec.samples_log2)-1)));
        if(!sample_zero&&!b.shadow.all_color_samples_written(spec)){
            b.sync_color(spec);return b.shadow.resolve_samples(spec,sample,depth);
        }
    }
    if(depth)throw std::logic_error("depth resolve unavailable");
    return b.renderer.capture(spec);
}
std::shared_ptr<const Texture> GxmBackend::project_samples(const TargetSpec& spec,uint8_t sample){
    auto& b=ensure();
    if(programmable_){
        if(!b.active(spec))return b.shadow.resolve_samples(spec,sample,false);
        const bool sample_zero=!spec.samples_log2||(sample<4&&!(sample&((1u<<spec.samples_log2)-1)));
        if(!sample_zero&&!b.shadow.all_color_samples_written(spec)){
            b.sync_color(spec);return b.shadow.resolve_samples(spec,sample,false);
        }
        return b.renderer.capture(spec,true);
    }
    return resolve_samples(spec,sample,false);
}
void GxmBackend::submit(const TargetSpec& spec,const Frame& frame,bool preserve){
    auto& b=ensure();
    if(!programmable_){b.renderer.submit(spec,frame,preserve);return;}
    validate(frame);
    if(!preserve)b.cpu_written(spec,true,true);
    b.shadow.prepare_native(spec,preserve);
    auto turbo_forward=[&](const Draw& draw){
        if(b.preview_factor!=16||!draw.programmable)return false;
        ++b.turbo_attempts;
        try{
            if(auto source=postprocess_turbo_source(frame,draw,spec.width,spec.height)){
                b.shadow.adopt_full_color_lease(spec,std::move(source));
                b.cpu_written(spec,true,false);
                ++b.turbo_forwards;
                if(log_&&b.turbo_forwards==1)std::fprintf(log_,"GPU TURBO FIRST DEPENDENT FORWARD target=%ux%u\n",spec.width,spec.height);
                return true;
            }
            if(log_&&b.turbo_attempts<=8&&draw.programmable->pixel){
                std::fprintf(log_,"GPU TURBO SOURCE REJECT target=%ux%u indices=%u resources=%08x",
                    spec.width,spec.height,draw.count,draw.programmable->pixel->texture_mask);
                for(unsigned i=0;i<32;++i)if(auto image=draw.programmable->samplers[i].texture)
                    std::fprintf(log_," slot%u=%ux%u",i,image->width,image->height);
                std::fputc('\n',log_);
            }
        }catch(const std::bad_alloc&){}
        return false;
    };
    if(frame.draws.size()==1&&turbo_forward(frame.draws.front()))return;
    // The common isolated screen graph needs neither the generic lowering
    // transaction nor a new scene in Speed8. Keep all ordinary geometry on
    // the existing route. No CPU pixel read is needed to select this path.
    if(b.preview_factor==8&&frame.draws.size()==1&&frame.draws.front().programmable){
        ++b.speed_source_attempts;
        try{
            if(auto source=postprocess_speed_source(frame,frame.draws.front(),spec.width,spec.height)){
                b.shadow.adopt_full_color_lease(spec,std::move(source));
                b.cpu_written(spec,true,false);
                ++b.speed_source_forwards;++b.preview_draws;return;
            }
        }catch(const std::bad_alloc&){}
    }
    // GXM rasterizes the same representative sample as the reference
    // path. MSAA dirty color lanes are tracked by the cheap metadata
    // raster, leaving untouched physical samples in EDRAM.
    Frame native;
    native.vertices=frame.vertices;native.indices=frame.indices;
    native.texture=frame.texture;native.textures=frame.textures;
    Frame cpu; // Allocate the CPU replay only when a native path fails.
    std::vector<Draw> lowered(frame.draws.size());
    std::vector<NativeLower> plans,executable;plans.reserve(frame.draws.size());executable.reserve(frame.draws.size());
    auto caps=b.renderer.capabilities();
    // Before any ordered depth write in this submitted packet, a uniform
    // single-sample depth plane may prove a small screen draw always passes.
    // Keep depth/stencil side effects; only simplify the redundant test.
    bool earlier_depth_write=false,depth_checked=false;
    std::optional<std::pair<float,uint8_t>> uniform_depth;
    {PerfTimer timer{b.lower_us};
    for(size_t i=0;i<frame.draws.size();++i){
        // Proven fixed-function equivalents remain valuable on the CPU
        // if a GXM profile is unavailable or preserved depth is nonuniform.
        auto plan=lower_native_draw(frame,frame.draws[i],native,lowered[i],{true,true,true,true,true,true,30,true,true,30},&b.texture_views);
        plans.push_back(plan);
        auto& d=lowered[i];
        if(b.preview_factor==16&&b.cpu_compact_enabled&&!spec.samples_log2&&!earlier_depth_write&&
           plan==NativeLower::supported&&d.depth!=Depth::always&&d.depth!=Depth::never&&d.count<=12&&
           d.stencil_front.test==Depth::always&&d.stencil_back.test==Depth::always){
            if(!depth_checked){uniform_depth=b.shadow.uniform_depth(spec);depth_checked=true;}
            if(uniform_depth&&native_uniform_depth_pass(native,d,uniform_depth->first)){
                d.depth=Depth::always;++b.uniform_depth_specializations;
            }
        }
        earlier_depth_write|=plan==NativeLower::unsupported|| (plan==NativeLower::supported&&native_writes_depth(d));
        bool wide=false;
        if(d.affine_texture)for(unsigned k=0;k<4;++k)
            wide|=d.texture_bias[k]<0||d.texture_bias[k]>1||d.texture_bias[k]+d.tint[k]<0||d.texture_bias[k]+d.tint[k]>1;
        uint8_t combine_mask=caps.texture_combine_mask;
        if(d.texture_combine!=TextureCombine::none){
            float w=native.vertices[native.indices[d.first]].w;
            bool same=true;for(uint32_t j=d.first;j<d.first+d.count;++j)same&=native.vertices[native.indices[j]].w==w;
            if(same)combine_mask|=caps.texture_combine_flat_mask;
            uint8_t point_mask=caps.texture_combine_point_mask;
            if(same)point_mask|=caps.texture_combine_point_flat_mask;
            const bool all_point=d.filter==Filter::point&&d.second_filter==Filter::point&&
                (d.texture_combine!=TextureCombine::triple_poly||d.third_filter==Filter::point);
            const bool all_linear=d.filter==Filter::linear&&d.second_filter==Filter::linear&&
                (d.texture_combine!=TextureCombine::triple_poly||d.third_filter==Filter::linear);
            if(all_point)combine_mask=point_mask;
            else if(!all_linear){
                const unsigned kind=unsigned(d.texture_combine)-1;
                const unsigned pattern=unsigned(d.filter==Filter::linear)|(unsigned(d.second_filter==Filter::linear)<<1)|
                    ((d.texture_combine==TextureCombine::triple_poly&&d.third_filter==Filter::linear)?4u:0u);
                const auto certified=caps.mixed_perspective[kind]|(same?caps.mixed_flat[kind]:0);
                combine_mask=(certified&(1u<<pattern))?uint8_t(1u<<unsigned(d.texture_combine)):0;
            }
            const auto bit=1u<<unsigned(d.texture_combine);
            if(!all_point&&!(combine_mask&bit)&&(point_mask&bit)&&same&&
               native_point_lattice(native,d,spec.width,spec.height)){
                combine_mask=point_mask;++b.lattice_draws;
            }

        }
        if(plan==NativeLower::supported&&((wide&&!(d.clip_position?caps.clip_affine_wide:caps.affine_wide))||(d.float_color&&!caps.float_color)||(d.affine_texture&&!(d.clip_position?caps.clip_affine_texture:caps.affine_texture))||(d.clip_position&&!d.float_color&&d.texture_combine==TextureCombine::none&&!caps.clip_uv)||
           (d.texture_combine!=TextureCombine::none&&!(combine_mask&(1u<<unsigned(d.texture_combine))))||
           (d.alpha_test&&!(d.clip_position?caps.clip_alpha_cut:caps.alpha_cut))))
            executable.push_back(NativeLower::unsupported);
        else executable.push_back(plan);
    }
    }

    // Pure full-plane solid clears are cheaper as the shadow's bulk fill
    // than a GPU scene + wait + readback. Never skip depth/stencil state.
    if(frame.draws.size()==1&&plans[0]==NativeLower::supported){
        const auto& d=lowered[0];
        native.draws={d};
        if(d.material==Material::color&&!d.float_color&&!native_writes_depth(d)&&fully_overwrites_target(native,spec.width,spec.height)){
            uint32_t color=native.vertices[native.indices[d.first]].rgba;bool uniform=true;
            for(uint32_t i=1;i<d.count;++i)uniform&=native.vertices[native.indices[d.first+i]].rgba==color;
            if(uniform){b.shadow.clear_region(spec,{0,0,spec.width,spec.height},color,{});b.cpu_written(spec,true,false);++b.fast_clears;return;}
        }
        // Exact transfer passes do not need a GXM scene at all. Preserve
        // the immutable owner and publish the identical logical color;
        // depth/stencil are untouched and no sampled pixel comparison.
        std::shared_ptr<const Texture> copy_image;
        try{copy_image=native_full_color_copy(native,spec.width,spec.height,!spec.samples_log2);}catch(const std::bad_alloc&){}
        if(auto image=std::move(copy_image)){
            b.shadow.adopt_full_color_lease(spec,std::move(image));
            b.cpu_written(spec,true,false);
            ++b.forwarded_copies;b.forwarded_bytes+=size_t(spec.width)*spec.height*4;
            return;
        }
        native.draws.clear();
    }
    // Preview is deliberately approximate and opt-in. Execute complex
    // native graphs at the requested reduced size BEFORE the exact shader
    // consumes the frame, then expand with the native row scaler. No second
    // GXM scene (or dependent feedback edge) is necessary for this tier.
    auto try_preview=[&](size_t idx,bool allow_cpu,unsigned minimum_dependent=0)->bool{
        uint32_t rw=0,rh=0;
        auto reduced=postprocess_preview(frame,frame.draws[idx],spec.width,spec.height,std::min(b.preview_factor,8u),rw,rh);
        if(!reduced)return false;
        PerfTimer timer{b.preview_us};
        std::shared_ptr<const Texture> preview_image;
        std::string reason;
        for(bool packed:{true,false}){
            if(auto packet=b.material_cache.compile(*reduced,reduced->draws.front(),rw,rh,&reason,true,packed)){
                if(packet->dependent_reads<minimum_dependent)continue;
                ++b.preview_gpu_attempts;
                try{preview_image=b.renderer.try_preview_graph(spec,*packet,*reduced);}
                catch(const NativeReadbackUnavailable&){}
                catch(const std::bad_alloc&){}
            }
            if(preview_image)break;
        }
        const bool gpu=bool(preview_image);
        if(!gpu){
            if(!allow_cpu)return false;
            ReferenceSurface small;
            reference_submit(*reduced,small,rw,rh,false);
            preview_image=std::make_shared<const Texture>(std::move(small.color));
        }
        // Keep the reduced producer on the GPU when its independently
        // certified exact point expansion can feed the full logical plane.
        // No software texture readback or full-size upload on this route.
        if(gpu&&b.renderer.virtual_preview_available(spec,preview_image)){
            auto expanded=point_scaled_texture(preview_image,spec.width,spec.height);
            b.shadow.adopt_full_color_lease(spec,std::move(expanded));
            b.cpu_written(spec,true,false);
            b.renderer.note_virtual_lease();
        }else if(gpu&&b.renderer.try_preview_scale(spec,preview_image)){
            auto state=b.find(spec);
            if(state==b.native_targets.end())b.native_targets.push_back({{false,true,false},spec});
            else state->native_written(false);
            b.shadow.mark_full_native_color(spec);
            ++b.preview_native_scales;
        }else{
            // Retain a small immutable producer and materialize only for
            // a real CPU/full-resolution texture observer. Depth is separate.
            auto expanded=point_scaled_texture(preview_image,spec.width,spec.height);
            b.shadow.adopt_full_color_lease(spec,std::move(expanded));
            b.cpu_written(spec,true,false);
            ++b.preview_expands;
        }
        ++b.preview_draws;b.preview_gpu_draws+=gpu;b.preview_early+=!allow_cpu;
        if(gpu)++b.native_draws;else ++b.cpu_draws;
        return true;
    };
    size_t first=0;
    while(first<plans.size()){
        if(plans[first]==NativeLower::invisible){++first;continue;}
        // General native fragment execution is distinct from the fixed
        // material lowering path. Only an isolated full-color/depth-free
        // draw can be tried transactionally in this first compiler tier.
        if(executable[first]==NativeLower::unsupported&&frame.draws[first].programmable){
            const auto& original=frame.draws[first];
            if(frame.draws.size()>1&&turbo_forward(original)){++first;continue;}
            ++b.graph_attempts;
            PerfTimer timer{b.graph_us};std::string reason;
            // Speed8 is an explicit opt-in removal of same-source screen
            // post-effects, not a shader fidelity shortcut in exact mode.
            if(b.preview_factor==8&&frame.draws.size()>1){
                ++b.speed_source_attempts;
                try{
                    if(auto source=postprocess_speed_source(frame,original,spec.width,spec.height)){
                        b.shadow.adopt_full_color_lease(spec,std::move(source));
                        b.cpu_written(spec,true,false);
                        ++b.speed_source_forwards;++b.preview_draws;++first;continue;
                    }
                }catch(const std::bad_alloc&){}
            }
            if(b.preview_factor&&try_preview(first,false,4)){
                ++b.graph_compiled;++b.graph_dep_compiled;++first;continue;
            }
            auto packet=b.material_cache.compile(frame,original,spec.width,spec.height,&reason);
            if(!packet)packet=b.material_cache.compile(frame,original,spec.width,spec.height,&reason,true,false);
            if(packet){
                ++b.graph_compiled;if(packet->dependent_reads)++b.graph_dep_compiled;auto state=b.find(spec);bool depth_valid=state!=b.native_targets.end()&&state->depth_valid;
                if(b.preview_factor&&packet->dependent_reads>=4&&!b.renderer.cached_graph_result(*packet)&&try_preview(first,false)){
                    ++first;continue;
                }
                bool accepted=b.renderer.try_graph(spec,*packet,depth_valid,frame,original);
                if(!accepted&&std::any_of(packet->reads.begin(),packet->reads.end(),[](const auto& r){return bool(r.source);})){
                    auto fallback=b.material_cache.compile(frame,original,spec.width,spec.height,&reason,false);
                    if(fallback&&b.renderer.try_graph(spec,*fallback,depth_valid,frame,original)){packet=std::move(fallback);accepted=true;}
                }
                if(!accepted&&packet->packed_temps){
                    for(bool fold:{true,false}){
                        auto legacy=b.material_cache.compile(frame,original,spec.width,spec.height,&reason,fold,false);
                        if(legacy&&b.renderer.try_graph(spec,*legacy,depth_valid,frame,original)){
                            packet=std::move(legacy);accepted=true;break;
                        }
                        if(!std::any_of(packet->reads.begin(),packet->reads.end(),[](const auto& r){return bool(r.source);}))break;
                    }
                }
                if(accepted){
                    // This pass never reads/writes depth; retain its existing
                    // validity independently of the new native color generation.
                    if(state==b.native_targets.end())b.native_targets.push_back({{false,true,false},spec});
                    else state->native_written(false);
                    b.shadow.mark_full_native_color(spec);++b.graph_draws;if(packet->dependent_reads)++b.graph_dep_draws;++b.native_draws;
                    if(spec.samples_log2)++b.msaa_draws;
                    ++first;continue;
                }
                reason="GXM patch/parity";
            }
            if(log_&&b.graph_rejections.size()<16&&std::find(b.graph_rejections.begin(),b.graph_rejections.end(),reason)==b.graph_rejections.end()){
                b.graph_rejections.push_back(reason);std::fprintf(log_,"GPU GRAPH FALLBACK %s\n",reason.c_str());std::fflush(log_);
            }
        }
        if(b.preview_factor&&executable[first]==NativeLower::unsupported&&try_preview(first,true)){++first;continue;}
        // Isolate exact depth-only operations before mixing with color
        // draws: a compact metadata operation must not create a fake
        // GXM color producer/readback. Complex depth work stays native.
        if(plans[first]==NativeLower::supported&&!lowered[first].color_mask){
            native.draws={lowered[first]};
            if(b.shadow.try_uniform_depth_only(spec,native)){
                b.cpu_written(spec,false,true);++b.depth_only_elided;++first;continue;
            }
            if(b.shadow.try_defer_depth_only(spec,native)){
                b.cpu_written(spec,false,true);++b.depth_only_journaled;++first;continue;
            }
        }
        bool gpu=executable[first]==NativeLower::supported;
        size_t end=first+1;
        while(end<plans.size()&&(plans[end]==NativeLower::invisible||
            ((executable[end]==NativeLower::supported)==gpu&&
             (!gpu||native_reads_depth(lowered[end])==native_reads_depth(lowered[first]))&&
             (gpu||!frame.draws[end].programmable||frame.draws[end].count!=6))))++end;
        std::optional<std::pair<float,uint8_t>> seed;
        std::optional<NativeDepthSeed> dense_seed;
        auto existing=b.find(spec);
        bool detached=false;
        if(gpu){
            native.draws.clear();
            bool needs_depth=false,writes_depth=false;
            for(size_t i=first;i<end;++i)if(plans[i]==NativeLower::supported){
                native.draws.push_back(lowered[i]);needs_depth|=native_reads_depth(lowered[i]);writes_depth|=native_writes_depth(lowered[i]);
            }
            if(b.shadow.try_uniform_depth_only(spec,native)){
                b.cpu_written(spec,false,true);++b.depth_only_elided;first=end;continue;
            }
            // The guest's physical depth journal is authoritative anyway.
            // When color cannot depend on depth, avoid any native attachment
            // load/store/seed. Keep original metadata for later consumers.
            detached=b.renderer.can_detach_depth()&&detach_unconditional_depth(native)&&
                (b.preview_factor==16||existing==b.native_targets.end()||!existing->depth_valid||writes_depth);
            if(!detached&&(existing==b.native_targets.end()||!existing->depth_valid)){
                if(needs_depth||writes_depth){
                    // The first native draw may replace depth AND stencil
                    // completely, even if a preceding CPU draw made both
                    // nonuniform. No readback or metadata replay needed.
                    seed=fully_overwrites_depth_stencil(native)?std::optional<std::pair<float,uint8_t>>{{1.f,0}}:
                        b.shadow.uniform_depth(spec);
                    if(!seed&&b.renderer.can_seed_depth()){
                        try{dense_seed=b.shadow.native_depth_seed(spec);}catch(const std::bad_alloc&){}
                        if(dense_seed&&(dense_seed->geometry.vertices.size()>max_vertices-native.vertices.size()||
                            dense_seed->geometry.indices.size()>max_indices-native.indices.size()||
                            dense_seed->geometry.draws.size()>max_draws-native.draws.size()))dense_seed.reset();
                        if(dense_seed)seed=dense_seed->background;
                        else ++b.depth_seed_rejects;
                    }
                    if(!seed)gpu=false; // retain exact reference fallback for unrepresentable depth
                    // Do not submit against unseeded native depth. M40
                    // entered this path during the now-black movie.
                    if(!needs_depth&&seed)++b.depth_write_only;
                }
            }
        }
        if(gpu){
            PerfTimer timer{b.native_us};
            // Trim unreferenced guest textures before GXM upload. Native
            // vertex/index ranges retain their original indices.
            Frame batch;
            batch.vertices=native.vertices;batch.indices=native.indices;
            batch.draws=native.draws;batch.texture=native.texture;
            if(detached){
                for(auto& d:batch.draws){d.depth_write=false;d.stencil_front.write_mask=0;d.stencil_back.write_mask=0;}
                // Colorless draws still execute in the depth journal, not
                // as redundant fragment work on the detached GPU surface.
                batch.draws.erase(std::remove_if(batch.draws.begin(),batch.draws.end(),
                    [](const Draw& d){return !d.color_mask;}),batch.draws.end());
                if(batch.draws.empty()){
                    b.shadow.defer_metadata(spec,native);b.cpu_written(spec,false,true);
                    ++b.detached_batches;b.detached_draws+=native.draws.size();first=end;continue;
                }
            }
            auto bind_slot=[&](uint16_t& slot){
                if(!slot)return;
                auto tex=native.textures.at(slot-1);
                auto it=std::find(batch.textures.begin(),batch.textures.end(),tex);
                if(it==batch.textures.end()){batch.textures.push_back(tex);slot=uint16_t(batch.textures.size());}
                else slot=uint16_t(it-batch.textures.begin()+1);
            };
            for(auto& d:batch.draws)if(d.material==Material::texture){
                bind_slot(d.texture_slot);
                if(d.texture_combine!=TextureCombine::none)bind_slot(d.second_texture_slot);
                if(d.texture_combine==TextureCombine::triple_poly)bind_slot(d.third_texture_slot);
            }
            bool cold=existing==b.native_targets.end();
            const bool overwrite=native_color_independent(batch,spec.width,spec.height);
            b.restore_elisions+=overwrite&&!fully_overwrites_target(native,spec.width,spec.height);
            const bool needs_seed=!overwrite&&(cold||!existing->native_color_valid);
            auto clear=needs_seed?b.shadow.uniform_color(spec):std::optional<uint32_t>{};
            std::shared_ptr<const Texture> cpu_seed;
            if(needs_seed&&!clear){cpu_seed=b.shadow.capture(spec);++b.transfers;}
            if(clear)++b.uniform_seeds;
            // Preview4 only: native cinematic/three-plane color producer
            // at half width/height, with an immutable logical point lease.
            // In Speed8 an opaque full-target replacement or a previously
            // authoritative equal-color MSAA plane may use the shared
            // all-samples approximation. Independent sample colors are
            // not reduced. Depth/stencil remain full-sized and journaled.
            const bool turbo=b.preview_factor==16;
            const bool compact_msaa=spec.samples_log2&&(turbo||(b.preview_factor==8&&
                ((overwrite&&fully_overwrites_target(batch,spec.width,spec.height))||
                    b.shadow.all_color_samples_written(spec))));
            if(b.preview_factor>=4&&detached&&(!spec.samples_log2||compact_msaa)){
                uint32_t rw=0,rh=0;
                unsigned compact_factor=b.preview_factor>=8?4:2;
                auto reduce=[&](unsigned factor){return turbo?turbo_color_batch(batch,spec.width,spec.height,factor,rw,rh):
                    fixed_color_preview(batch,spec.width,spec.height,factor,rw,rh);};
                auto compact=reduce(compact_factor);
                if(!compact&&compact_factor==4){compact_factor=2;compact=reduce(compact_factor);}
                if(compact){
                    ++b.compact_fixed_attempts;
                    auto restore=cpu_seed;
                    if(!overwrite&&!needs_seed)restore=b.renderer.capture(spec,true);
                    // A compact viewport may no longer satisfy the exact
                    // full-cover proof. Keep the original initial color or
                    // a real seed available before publishing the result.
                    if(overwrite&&!native_color_independent(*compact,rw,rh))compact.reset();
                    if(compact&&(overwrite||clear||restore)){
                        std::shared_ptr<const Texture> image;
                        bool cpu_color=false;
                        if(turbo&&b.cpu_compact_enabled){
                            ++b.cpu_compact_attempts;
                            {PerfTimer timer{b.cpu_compact_us};
                                try{image=compact_color_submit(*compact,rw,rh,clear,restore);}catch(const std::bad_alloc&){} catch(const std::invalid_argument&){} }
                            cpu_color=bool(image);
                            b.cpu_compact_batches+=cpu_color;b.cpu_compact_rejects+=!cpu_color;
                            if(cpu_color)b.cpu_compact_pixels+=size_t(rw)*rh;
                        }
                        if(!image)image=b.renderer.try_preview_fixed(spec,*compact,compact_factor,clear,restore);
                        if(image){
                            b.shadow.adopt_full_color_lease(spec,point_scaled_texture(image,spec.width,spec.height));
                            // Original full-resolution depth/stencil
                            // operations remain authoritative, as in the
                            // existing detached exact-color path.
                            if(std::any_of(native.draws.begin(),native.draws.end(),native_writes_depth))
                                b.shadow.defer_metadata(spec,native);
                            b.cpu_written(spec,true,true);
                            if(!cpu_color)b.renderer.note_virtual_lease();
                            ++b.compact_fixed_draws;b.turbo_compact_batches+=turbo;b.compact_fixed_seeds+=bool(restore);b.compact_msaa_forwards+=compact_msaa;
                            b.compact_fixed_pixels+=uint64_t(spec.width)*spec.height-uint64_t(rw)*rh;
                            b.native_draws+=batch.draws.size();b.detached_draws+=native.draws.size();++b.detached_batches;
                            for(const auto& draw:batch.draws){b.clip_draws+=draw.clip_position;b.triple_draws+=draw.texture_combine==TextureCombine::triple_poly;}
                            first=end;continue;
                        }
                    }
                    b.turbo_compact_rejects+=turbo;
                }
            }
            // Restore CPU color through an ordinary immutable sampled
            // texture, never CPU-write a GXM color-surface allocation.
            // Native depth validity is independent of color ownership.
            auto reset=detached?std::optional<std::pair<float,uint8_t>>{}:cold&&!seed?std::optional<std::pair<float,uint8_t>>{{1.f,0}}:seed;
            try{b.renderer.submit(spec,batch,!cold,reset,true,clear,std::move(cpu_seed),dense_seed?&*dense_seed:nullptr,detached);}
            catch(const NativeReadbackUnavailable& e){
                if(cold)b.renderer.discard(spec);
                gpu=false;
                if(log_)std::fprintf(log_,"GPU NATIVE READBACK REJECT %s\n",e.what());
            }
            if(gpu){
            if(dense_seed){++b.depth_seed_passes;b.depth_seed_rectangles+=dense_seed->geometry.indices.size()/6;}
            if(cold)b.native_targets.push_back({{bool(seed),true,false},spec});
            else existing->native_written(bool(seed));
            if(detached){
                ++b.detached_batches;b.detached_draws+=native.draws.size();
                auto now=b.find(spec);now->depth_valid=false;
            }
            // Turbo makes MSAA representative color authoritative for all
            // samples, including untouched samples of a partial draw. It
            // deliberately eliminates physical per-sample color coverage
            // replay; depth/stencil are still the unmodified journal.
            if(turbo&&spec.samples_log2){
                b.shadow.mark_full_native_color(spec);++b.turbo_sample_planes;
            }
            // Metadata raster never executes a guest fragment shader.
            if((!turbo&&spec.samples_log2)||std::any_of(native.draws.begin(),native.draws.end(),native_writes_depth))
                b.shadow.defer_metadata(spec,detached?native:batch);
            if(!b.native_draws&&log_){std::fprintf(log_,"AOT GRAPHICS HYBRID NATIVE GXM DRAW\n");std::fflush(log_);}
            b.native_draws+=batch.draws.size();
            if(spec.samples_log2)b.msaa_draws+=batch.draws.size();
            for(const auto& draw:batch.draws){b.clip_draws+=draw.clip_position;b.alpha_draws+=bool(draw.alpha_test);b.dual_draws+=draw.texture_combine!=TextureCombine::none&&draw.texture_combine!=TextureCombine::triple_poly;b.triple_draws+=draw.texture_combine==TextureCombine::triple_poly;}
            }
        }
        if(!gpu){
            PerfTimer timer{b.cpu_us};
            if(cpu.vertices.empty()){
                cpu.vertices=native.vertices;cpu.indices=native.indices;
                cpu.texture=native.texture;cpu.textures=native.textures;
            }
            cpu.draws.clear();
            for(size_t i=first;i<end;++i)if(plans[i]!=NativeLower::invisible){
                if(plans[i]==NativeLower::supported){
                    cpu.draws.push_back(lowered[i]);++b.cpu_lowered;
                    if(executable[i]==NativeLower::unsupported){++b.profile_rejects;b.describe_fallback(log_,spec,frame.draws[i],1,&lowered[i]);}
                    else{++b.depth_rejects;b.describe_fallback(log_,spec,frame.draws[i],2,&lowered[i]);}
                }else{cpu.draws.push_back(frame.draws[i]);++b.unsupported_draws;b.describe_fallback(log_,spec,frame.draws[i],0);}
            }
            if(!b.cpu_draws&&log_){std::fprintf(log_,"AOT GRAPHICS HYBRID REFERENCE DRAW\n");std::fflush(log_);}
            bool color=std::any_of(cpu.draws.begin(),cpu.draws.end(),[](const Draw& d){return d.color_mask!=0;});
            bool depth=std::any_of(cpu.draws.begin(),cpu.draws.end(),native_writes_depth);
            // A full-color replay proves coverage and independence from
            // old native color even for an arbitrary programmable shader.
            bool replayed=color&&b.active(spec)&&b.shadow.replay_full_color(spec,cpu);
            if(replayed)++b.avoided_reads;
            else{
                if(color){
                    if(!fully_overwrites_target(cpu,spec.width,spec.height))b.sync_color(spec);
                    else if(b.active(spec))++b.avoided_reads;
                }
                b.shadow.submit(spec,cpu,true);
            }
            b.cpu_draws+=cpu.draws.size();
            b.cpu_written(spec,color,depth);
        }
        first=end;
    }
}
void GxmBackend::discard(const TargetSpec& spec){
    auto& b=ensure();
    if(programmable_)b.retire(spec);
    else b.renderer.discard(spec);
}
void GxmBackend::clear_depth(const TargetSpec& spec,float value,uint8_t stencil){
    auto& b=ensure();
    if(programmable_){b.shadow.clear_depth(spec,value,stencil);
        b.cpu_written(spec,false,true);}
    else b.renderer.clear_depth(spec,value,stencil);
}
Texture GxmBackend::snapshot(const TargetSpec& spec){auto& b=ensure();return !programmable_||b.active(spec)?b.renderer.snapshot(spec):b.shadow.snapshot(spec);}
std::shared_ptr<const Texture> GxmBackend::capture(const TargetSpec& spec){auto& b=ensure();return !programmable_||b.active(spec)?b.renderer.capture(spec):b.shadow.capture(spec);}
bool GxmBackend::present(std::shared_ptr<const Texture> image){
    auto& b=ensure();if(!b.renderer.present_image(image))b.renderer.draw(texture_frame(std::move(image)));if(programmable_)b.report(log_);return true;
}
bool GxmBackend::present_frame(const Frame& frame){auto& b=ensure();b.renderer.draw(frame,true);if(programmable_)b.report(log_);return true;}
void GxmBackend::present_native_movie_color(std::shared_ptr<const Texture> image){
    auto& r=ensure().renderer;if(!r.present_image(image))r.draw(texture_frame(std::move(image)));
}
void GxmBackend::prepare_native_movie(){if(!impl_)impl_=std::make_unique<Impl>(restore_,log_,true);}
void GxmBackend::present_native_movie(const void* pixels,unsigned w,unsigned h){ensure().renderer.present_movie(pixels,w,h,false);}
void GxmBackend::present_native_movie_rgba(const void* pixels,unsigned w,unsigned h){ensure().renderer.present_movie(pixels,w,h,true);}
void GxmBackend::present_target(const TargetSpec& spec){auto& b=ensure();if(programmable_&&!b.active(spec))present(b.shadow.capture(spec));else{b.renderer.present_target(spec);if(programmable_)b.report(log_);}}
bool GxmBackend::software_mode()const noexcept{return impl_&&impl_->cpu_draws!=0;}
size_t GxmBackend::native_resolve_samples()const noexcept{return impl_?impl_->renderer.native_resolve_samples():0;}
GxmSceneStats show_gxm_scene(GxmBackend& backend){
    EdramFixture fixture(backend);
    const size_t initial=backend.native_resolve_samples();
    size_t frame=0;
    for(;;++frame){
        SceCtrlData pad{};sceCtrlPeekBufferPositive(0,&pad,1);
        if(pad.buttons&(SCE_CTRL_CIRCLE|SCE_CTRL_START))break;
        fixture.render(float(frame)*.035f,true);fixture.present();
    }
    auto& bridge=fixture.bridge();
    return {frame,bridge.submissions(),bridge.resolves(),bridge.resolved_texture_hits(),backend.native_resolve_samples()-initial,bridge.presents()};
}
GxmSceneStats show_gxm_scene(void* restore){
    GxmBackend backend(restore);
    return show_gxm_scene(backend);
}
}
