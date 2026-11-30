#include "vita_recomp/edram.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <chrono>
#include <stdexcept>
namespace vita_recomp::render {
namespace {
uint32_t need(const GpuRing& r,uint32_t n){
    uint32_t value;if(!r.read_register(n,value))throw std::invalid_argument("missing EDRAM register");return value;
}
struct Rect {uint32_t x0,y0,x1,y1;};
using RenderClock=std::chrono::steady_clock;
uint64_t elapsed_us(RenderClock::time_point start){
    return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(RenderClock::now()-start).count());
}
struct RenderTimer {
    uint64_t& total;
    RenderClock::time_point start=RenderClock::now();
    ~RenderTimer(){total+=elapsed_us(start);}
};
bool same_sample_layout(const TargetSpec& a,const TargetSpec& b){
    return a.color_base==b.color_base&&a.depth_base==b.depth_base&&
        (a.pitch<<(a.samples_log2==2))==(b.pitch<<(b.samples_log2==2))&&
        (a.width<<(a.samples_log2==2))==(b.width<<(b.samples_log2==2))&&
        (a.height<<(a.samples_log2!=0))==(b.height<<(b.samples_log2!=0));
}
uint32_t surface_pitch(const GpuRing& r){
    auto surface=need(r,0x2000);
    // HiZ pitch is an optimization hint, not the color/depth row pitch.
    // Guest 2x/4x layout is retained for tile accounting, but native
    // rasterization is single-sample to reduce Vita memory and fill cost.
    if((surface&0xc000u)||((surface>>16)&3)==3||!(surface&0x3fffu)||
       (surface&0x3fffu)>max_surface_dimension)throw std::invalid_argument("unsupported EDRAM MSAA/pitch");
    return surface&0x3fff;
}
TargetSpec target(const GpuRing& r,uint32_t resolve_bottom=0){
    uint32_t pitch=surface_pitch(r),color=need(r,0x2001),depth=need(r,0x2002),br=need(r,0x200f);
    // Bit 11 wraps the physical 2048-tile EDRAM address.
    if((color&~0xfffu)||(depth&~0xfffu)||(br&0x80008000u))
        throw std::invalid_argument("unsupported EDRAM target format");
    uint8_t aa=(need(r,0x2000)>>16)&3;
    uint32_t rw=br&0x7fff,rh=(br>>16)&0x7fff;
    if((rw&0x4000)||(rh&0x4000))throw std::invalid_argument("negative screen extent");
    // D3D9 resets screen scissor to 8192x8192. Use real surface pitch,
    // the window bounds and viewport, not that reset value as allocation.
    auto sc=xenos_scissor(r,pitch,8192);
    uint32_t w=std::min(pitch,rw),h=rh;
    if(!w)throw std::invalid_argument("zero EDRAM width");
    if(rh>max_surface_dimension){
        h=resolve_bottom?resolve_bottom:sc.bottom;
        if(!resolve_bottom){
            uint32_t vte=0,clip=0;bool known=r.read_register(0x2206,vte);
            bool disabled=r.read_register(0x2204,clip)&&(clip&0x10000u);
            // A clipping-disabled draw can address the full surface even
            // with a tiny enabled viewport. Treat finite window bounds as
            // authoritative and reset bounds as the bounded tile capacity.
            if((disabled||(known&&!(vte&0xcu)))&&sc.bottom>max_surface_dimension){
                h=std::min({max_surface_dimension,max_surface_pixels/((w+7)&~7u),
                    target_max_nonaliased_height(pitch,aa,color&0x7ff,depth&0x7ff)});
            }else if(!disabled&&(!known||(vte&0xcu))){
                uint32_t sy=0,oy=0;
                bool has_scale=!known||(vte&4),has_offset=!known||(vte&8);
                if((!has_scale||r.read_register(0x2111,sy))&&(!has_offset||r.read_register(0x2112,oy))){
                    float scale=1,offset=0;
                    if(has_scale)std::memcpy(&scale,&sy,4);
                    if(has_offset)std::memcpy(&offset,&oy,4);
                    const float bottom=std::abs(scale)+offset;
                    if(std::isfinite(bottom)&&bottom>0&&bottom<=max_surface_dimension)
                        h=std::min(sc.bottom,uint32_t(std::ceil(bottom)));
                }
            }

        }
    }
    TargetSpec t{color&0x7ffu,depth&0x7ffu,pitch,w,h,aa};
    validate_target(t);return t;
}
Rect resolve_rect(const GpuRing& r,const GpuRing::DrawPacket& packet,uint32_t pitch){
    if(packet.primitive!=8||packet.count!=3||packet.source!=2||
       r.indices(packet)!=std::vector<uint32_t>{0,1,2})
        throw std::invalid_argument("unsupported resolve rectangle draw");
    auto vf=vertex_fetch(r,0);
    if(vf.bytes!=24)throw std::invalid_argument("resolve vertex fetch");
    auto raw=r.physical_read(vf.physical,vf.bytes);
    float adjust=(need(r,0x2302)&1)?0.f:.5f;
    // Xenos top-left rasterization at 16.8 fixed point; retain signed
    // coordinates until after the scissor and window offset are applied.
    std::array<int32_t,3> x{},y{};
    auto fixed=[](float value){
        if(!std::isfinite(value)||std::abs(value)>16384)throw std::invalid_argument("resolve coordinate range");
        return int32_t(std::floor(double(value)*256.0+0.5));
    };
    for(unsigned n=0;n<3;++n){
        auto v=read_vertex_fetch_bytes(raw,vf,n,8,0,37,0x688);
        x[n]=fixed(v[0]+adjust);y[n]=fixed(v[1]+adjust);
    }
    auto xx=std::minmax_element(x.begin(),x.end()),yy=std::minmax_element(y.begin(),y.end());
    int32_t x0=*xx.first,x1=*xx.second,y0=*yy.first,y1=*yy.second;
    unsigned corners=0;
    for(unsigned n=0;n<3;++n){
        if((x[n]!=x0&&x[n]!=x1)||(y[n]!=y0&&y[n]!=y1))
            throw std::invalid_argument("nonrectangle resolve");
        unsigned bit=1u<<((x[n]==x1?1:0)|(y[n]==y1?2:0));
        if(corners&bit)throw std::invalid_argument("duplicate resolve corner");
        corners|=bit;
    }
    auto pixel=[](int32_t v){return int32_t(std::floor((double(v)+127.0)/256.0));};
    x0=pixel(x0);x1=pixel(x1);y0=pixel(y0);y1=pixel(y1);
    uint32_t mode=0,offset=0;
    if(r.read_register(0x2205,mode)&&(mode&0x10000)){
        offset=need(r,0x2080);
        auto s15=[](uint32_t v){v&=0x7fff;return int32_t(v)-(v&0x4000?0x8000:0);};
        x0+=s15(offset);x1+=s15(offset);y0+=s15(offset>>16);y1+=s15(offset>>16);
    }
    auto sc=xenos_scissor(r,16384,16384);
    x0=std::clamp(x0,int32_t(sc.left),int32_t(sc.right));
    x1=std::clamp(x1,int32_t(sc.left),int32_t(sc.right));
    y0=std::clamp(y0,int32_t(sc.top),int32_t(sc.bottom));
    y1=std::clamp(y1,int32_t(sc.top),int32_t(sc.bottom));
    if(x0==x1||y0==y1)return {};
    // D3D9 resolves operate on 8x8 blocks and may use a viewport/window
    // smaller than the source surface. Clamp to the aligned surface pitch.
    uint32_t left=std::min(uint32_t(x0)&~7u,pitch&~7u),right=std::min((uint32_t(x1)+7)&~7u,pitch&~7u);
    return {left,uint32_t(y0)&~7u,right,(uint32_t(y1)+7)&~7u};
}
}
namespace {
constexpr uint32_t initial_color=0xff000000u,initial_depth=0xffffff00u;
struct PhysicalPlane {
    uint32_t base,pitch_tiles,x_log,y_log;
    bool depth;
    PhysicalPlane(const TargetSpec& t,bool d):base(d?t.depth_base:t.color_base),
        pitch_tiles(((t.pitch<<(t.samples_log2==2))+79)/80),x_log(t.samples_log2==2),y_log(t.samples_log2!=0),depth(d){}
    size_t address(uint32_t x,uint32_t y,unsigned sample)const noexcept{
        uint32_t sx=(x<<x_log)+(x_log?(sample>>1):0);
        uint32_t sy=(y<<y_log)+(y_log?(sample&1):0);
        uint32_t local_x=sx%80;
        // Depth EDRAM swaps the two 40x16 sample halves in each tile.
        if(depth)local_x=(local_x+40)%80;
        return (size_t(base)+(sy/16)*pitch_tiles+sx/80)*EdramBacking::tile_words+(sy%16)*80+local_x;
    }
};
uint32_t expand_color_mask(uint16_t writes){
    if((writes&15u)==15u)return 0xffffffffu;
    uint32_t mask=0;for(unsigned c=0;c<4;++c)if(writes&(1u<<c))mask|=255u<<(8*c);return mask;
}
uint32_t depth_word(float z,uint8_t stencil){
    return (uint32_t(std::lround(double(std::clamp(z,0.f,1.f))*16777215.0))<<8)|stencil;
}
uint32_t depth_mask(uint16_t writes){return (writes&16u?0xffffff00u:0u)|(writes>>8);}
float unpack_depth(uint32_t packed){return float(packed>>8)/16777215.f;}
}
size_t edram_sample_address(const TargetSpec& t,bool depth,uint32_t x,uint32_t y,unsigned sample){
    validate_target(t);
    if(x>=t.width||y>=t.height||sample>=(1u<<t.samples_log2))throw std::invalid_argument("EDRAM sample coordinate");
    return PhysicalPlane(t,depth).address(x,y,sample);
}
uint32_t EdramBacking::read(size_t address,uint32_t initial)const noexcept{
    if(address>=tile_count*tile_words)return initial;
    const auto& tile=tiles_[address/tile_words];auto word=address%tile_words;
    return tile&&tile->valid[word]?tile->words[word]:initial;
}
void EdramBacking::write(size_t address,uint32_t value,uint32_t mask,uint32_t initial){
    if(!mask)return;
    if(address>=tile_count*tile_words)throw std::invalid_argument("EDRAM backing write extent");
    auto& tile=tiles_[address/tile_words];auto word=address%tile_words;
    if(!tile){tile=std::make_unique<Tile>();++allocated_;}
    if(mask==0xffffffffu)tile->words[word]=value;
    else{auto prior=tile->valid[word]?tile->words[word]:initial;tile->words[word]=(prior&~mask)|(value&mask);}tile->valid.set(word);
}
ReferenceTargetRenderer::Entry& ReferenceTargetRenderer::open_target(const TargetSpec& t){
    validate_target(t);
    if(targets_.size()>=max_targets)throw std::invalid_argument("new target budget");
    for(const auto& e:targets_)if(targets_overlap(t,e.spec))throw std::invalid_argument("reference target alias");
    Entry e{t,{}};
    auto& s=e.surface;const size_t n=size_t(t.width)*t.height;
    s.color={t.width,t.height,std::vector<uint32_t>(n,initial_color)};
    s.depth.assign(n,1.f);s.stencil.assign(n,0);
    if(backing_){
        s.writes.assign(n,0);
        if(backing_->bytes()){
            const PhysicalPlane color(t,false),depth(t,true);
            for(uint32_t y=0;y<t.height;++y)for(uint32_t x=0;x<t.width;++x){
                size_t i=size_t(y)*t.width+x;
                s.color.rgba[i]=backing_->read(color.address(x,y,0),initial_color);
                auto z=backing_->read(depth.address(x,y,0),initial_depth);
                s.stencil[i]=uint8_t(z);s.depth[i]=unpack_depth(z);
            }
        }
    }
    targets_.push_back(std::move(e));return targets_.back();
}
void ReferenceTargetRenderer::restore_edram_target(const TargetSpec& t){
    if(!backing_)throw std::invalid_argument("EDRAM transfer disabled");
    (void)open_target(t);
}
void ReferenceTargetRenderer::archive(Entry& e){
    if(!backing_)return;
    const auto& t=e.spec;const auto& s=e.surface;
    if(s.writes.size()!=s.color.rgba.size())throw std::logic_error("EDRAM write mask invariant");
    const PhysicalPlane color(t,false),depth(t,true);const unsigned samples=1u<<t.samples_log2;
    for(uint32_t y=0;y<t.height;++y)for(uint32_t x=0;x<t.width;++x){
        size_t i=size_t(y)*t.width+x;auto dirty=s.writes[i];if(!dirty)continue;
        uint32_t cm=expand_color_mask(dirty),dm=depth_mask(dirty);
        uint32_t c=s.color.rgba[i],z=dm?depth_word(s.depth[i],s.stencil[i]):0;
        for(unsigned sample=0;sample<samples;++sample){
            if(cm)backing_->write(color.address(x,y,sample),c,cm,initial_color);
            if(dm)backing_->write(depth.address(x,y,sample),z,dm,initial_depth);
        }
    }
}
void ReferenceTargetRenderer::submit(const TargetSpec& t,const Frame& f,bool preserve){
    validate_target(t);
    auto it=std::find_if(targets_.begin(),targets_.end(),[&](const auto& e){return e.spec==t;});
    if(it==targets_.end()){
        if(preserve)throw std::invalid_argument("new target preservation");
        // A new binding starts with raw tile contents, not an implicit
        // clearing of any archived physical sample. Native-only remains
        // the old deterministic initial surface.
        auto& entry=open_target(t);
        reference_submit(f,entry.surface,t.width,t.height,true,bool(backing_));++submissions_;return;
    }
    reference_submit(f,it->surface,t.width,t.height,preserve,bool(backing_));++submissions_;
}
void ReferenceTargetRenderer::prepare_native(const TargetSpec& t,bool preserve){
    auto it=std::find_if(targets_.begin(),targets_.end(),[&](const auto& e){return e.spec==t;});
    if(it==targets_.end()){
        if(preserve)throw std::invalid_argument("new hybrid target preservation");
        (void)open_target(t);return;
    }
    if(!preserve){
        auto& s=it->surface;
        std::fill(s.color.rgba.begin(),s.color.rgba.end(),initial_color);
        std::fill(s.depth.begin(),s.depth.end(),1.f);std::fill(s.stencil.begin(),s.stencil.end(),0);
        if(backing_)std::fill(s.writes.begin(),s.writes.end(),0xff1fu);
    }
}
void ReferenceTargetRenderer::adopt_native_color(const TargetSpec& t,Texture image){
    if(image.width!=t.width||image.height!=t.height||
       image.rgba.size()!=size_t(t.width)*t.height||image.depth24)
        throw std::invalid_argument("invalid native color handoff");
    for(auto& e:targets_)if(e.spec==t){
        e.surface.color=std::move(image);
        // For one physical sample per pixel, every lane equals the
        // authoritative native plane, including preserved old pixels.
        if(backing_&&!t.samples_log2)for(auto& dirty:e.surface.writes)dirty|=15u;
        return;
    }
    throw std::invalid_argument("unknown native color target");
}
std::optional<std::pair<float,uint8_t>> ReferenceTargetRenderer::uniform_depth(const TargetSpec& t) const{
    for(const auto& e:targets_)if(e.spec==t){
        const auto& s=e.surface;
        const auto z=s.depth.front();const auto st=s.stencil.front();
        if(std::all_of(s.depth.begin(),s.depth.end(),[&](float v){return v==z;})&&
           std::all_of(s.stencil.begin(),s.stencil.end(),[&](uint8_t v){return v==st;}))return std::make_pair(z,st);
        return {};
    }
    throw std::invalid_argument("unknown native depth target");
}
bool ReferenceTargetRenderer::all_color_samples_written(const TargetSpec& t) const{
    for(const auto& e:targets_)if(e.spec==t){
        if(!t.samples_log2||!backing_)return true;
        return std::all_of(e.surface.writes.begin(),e.surface.writes.end(),[](uint16_t v){return (v&15)==15;});
    }
    throw std::invalid_argument("unknown native color target");
}
void ReferenceTargetRenderer::update_metadata(const TargetSpec& t,const Frame& f){
    for(auto& e:targets_)if(e.spec==t){
        reference_submit(f,e.surface,t.width,t.height,true,bool(backing_),true,t.samples_log2!=0);return;
    }
    throw std::invalid_argument("unknown native metadata target");
}
void ReferenceTargetRenderer::clear_region(const TargetSpec& t,Scissor r,std::optional<uint32_t> color,
                                          std::optional<std::pair<float,uint8_t>> depth){
    if(r.left>r.right||r.top>r.bottom||r.right>t.width||r.bottom>t.height)
        throw std::invalid_argument("target clear bounds");
    for(auto& entry:targets_)if(entry.spec==t){
        auto& s=entry.surface;
        for(uint32_t y=r.top;y<r.bottom;++y){
            size_t i=size_t(y)*t.width+r.left,n=r.right-r.left;
            if(color)std::fill_n(s.color.rgba.begin()+i,n,*color);
            if(depth){std::fill_n(s.depth.begin()+i,n,depth->first);std::fill_n(s.stencil.begin()+i,n,depth->second);}
            if(backing_){
                uint16_t mask=(color?15u:0u)|(depth?0xff10u:0u);
                for(size_t j=0;j<n;++j)s.writes[i+j]|=mask;
            }
        }
        ++submissions_;return;
    }
    throw std::invalid_argument("unknown reference clear target");
}
void ReferenceTargetRenderer::clear_depth(const TargetSpec& t,float depth,uint8_t stencil){
    clear_region(t,{0,0,t.width,t.height},{},std::make_pair(depth,stencil));
}
void ReferenceTargetRenderer::discard(const TargetSpec& t){
    auto it=std::find_if(targets_.begin(),targets_.end(),[&](const auto& e){return e.spec==t;});
    if(it==targets_.end())throw std::invalid_argument("unknown reference discard");
    archive(*it);targets_.erase(it);
}
std::shared_ptr<const Texture> ReferenceTargetRenderer::resolve_samples(const TargetSpec& t,uint8_t select,bool is_depth){
    auto it=std::find_if(targets_.begin(),targets_.end(),[&](const auto& e){return e.spec==t;});
    if(it==targets_.end())throw std::invalid_argument("unknown reference resolve source");
    if(!is_depth&&(!backing_||!t.samples_log2))return capture(t);
    const auto& s=it->surface;
    // Xenos sample selection is sanitized to the actual sample count.
    unsigned first=0,count=1;
    if(t.samples_log2==1){
        if(select<4)first=select&1;
        else count=is_depth?1:2;
    }else if(t.samples_log2==2){
        if(select<4)first=select;
        else {first=select==5?2:0;count=is_depth?1:(select==6?4:2);}
    }
    // The representative raster surface starts from sample zero and all
    // writes update it. Its color is already the exact sample-zero image.
    if(!is_depth&&first==0&&count==1)return capture(t);
    auto out=std::make_shared<Texture>(Texture{t.width,t.height,std::vector<uint32_t>(size_t(t.width)*t.height)});
    const PhysicalPlane plane(t,is_depth);
    for(uint32_t y=0;y<t.height;++y)for(uint32_t x=0;x<t.width;++x){
        size_t i=size_t(y)*t.width+x;
        auto dirty=backing_?s.writes[i]:uint16_t(0xff1f);
        uint32_t value=is_depth?depth_word(s.depth[i],s.stencil[i]):s.color.rgba[i];
        uint32_t mask=is_depth?depth_mask(dirty):expand_color_mask(dirty);
        if(!backing_||mask==0xffffffffu){out->rgba[i]=value;continue;}
        unsigned channels[4]{};
        for(unsigned n=0;n<count;++n){
            uint32_t raw=backing_?backing_->read(plane.address(x,y,first+n),is_depth?initial_depth:initial_color):value;
            raw=(raw&~mask)|(value&mask);
            if(count==1){out->rgba[i]=raw;break;}
            for(unsigned c=0;c<4;++c)channels[c]+=(raw>>(8*c))&255;
        }
        if(count>1)for(unsigned c=0;c<4;++c)out->rgba[i]|=((channels[c]+count/2)/count)<<(8*c);
    }
    return out;
}
bool EdramBridge::tiles_used(const TargetSpec& spec) const{
    auto count=target_tiles(spec);
    for(auto base:{spec.color_base,spec.depth_base})
        for(uint32_t i=0;i<count;++i)if(used_tiles_[base+i])return true;
    return false;
}
void EdramBridge::mark_tiles(const TargetSpec& spec){
    auto count=target_tiles(spec);
    for(auto base:{spec.color_base,spec.depth_base})
        for(uint32_t i=0;i<count;++i)used_tiles_.set(base+i);
}
Texture ReferenceTargetRenderer::snapshot(const TargetSpec& t){
    for(const auto& entry:targets_)if(entry.spec==t)return entry.surface.color;
    throw std::invalid_argument("unknown reference target");
}
EdramBridge::Entry* EdramBridge::find(const TargetSpec& spec){
    for(auto& t:targets_)if(t.spec==spec)return &t;
    return nullptr;
}
EdramBridge::Entry* EdramBridge::bind_transfer(const TargetSpec& spec,bool restore){
    // Caller has already retired old commands and validated the new
    // draw/resolve. Eviction archives dirty sample words before a new
    // logical target can observe them. Unrelated planes survive.
    auto evict=[&](std::vector<Entry>::iterator it){
        backend_.discard(it->spec);
        if(active_&&*active_==it->spec)active_.reset();
        return targets_.erase(it);
    };
    for(auto it=targets_.begin();it!=targets_.end();)
        if(targets_overlap(spec,it->spec))it=evict(it);else ++it;
    if(targets_.size()>=max_targets){
        auto oldest=std::min_element(targets_.begin(),targets_.end(),[](const auto& a,const auto& b){return a.age<b.age;});
        evict(oldest);
    }
    if(restore)backend_.restore_edram_target(spec);
    targets_.push_back({spec,restore,{},++age_});mark_tiles(spec);
    return &targets_.back();
}
bool EdramBridge::synchronize(){
    if(pending_.complete())return true;
    if(!active_)throw std::logic_error("EDRAM work without target");
    auto entry=find(*active_);
    if(!entry)throw std::logic_error("EDRAM work without mapping");
    RenderTimer timer{submit_us_};
    Frame frame;
    try{frame=pending_.finish();}
    catch(const std::exception& e){throw std::runtime_error(std::string("retirement frame: ")+e.what());}
    // submit must actually retire. Backend failure is fatal, not an
    // unsupported packet or green-screen substitute.
    try{backend_.submit(entry->spec,frame,entry->initialized);}
    catch(const std::exception& e){throw std::runtime_error(std::string("target submission: ")+e.what());}
    entry->initialized=true;entry->age=++age_;entry->clear=uniform_plane_clear(frame,entry->clear);++submissions_;
    pending_.retire();pending_.begin(0,entry->spec.width,entry->spec.height,false);
    return true;
}
bool EdramBridge::present(const GpuRing& r,uint32_t physical,uint32_t w,uint32_t h){
    const auto start=RenderClock::now();
    std::shared_ptr<const Texture> image;
    try{image=pending_.scanout(r,scanout_fetch(r,physical,w,h));}
    catch(const std::invalid_argument&){return false;}
    catch(const Fault&){return false;}
    // GPU submission has already been synchronized by the ordered swap
    // packet. Native presentation errors propagate, never advance the cursor.
    // Sparse scanout samples distinguish a uniform guest frontbuffer
    // from a bad native upload without a costly full-frame GPU readback.
    uint32_t center=image->rgba[size_t(h/2)*w+w/2],different=0;
    if(log_)for(unsigned y=0;y<8;++y)for(unsigned x=0;x<8;++x)
        different+=image->rgba[size_t((uint64_t(y)*h)/8)*w+(uint64_t(x)*w)/8]!=center;
    const auto& scale=r.scaler();
    if(scale.active()){
        // Scaler coordinates are in guest frontbuffer/display units. A
        // textured quad performs the transform natively; no CPU resizing
        // or extra 544p texture allocation on Vita.
        const auto lo=[](uint32_t v){return float(v&0xffffu);};
        const auto hi=[](uint32_t v){return float(v>>16);};
        auto f=texture_frame(std::move(image));
        for(auto& v:f.vertices){
            const float u=v.u, vv=v.v;
            v.x=2.f*(lo(scale.output_xy)+u*lo(scale.output_wh))/width-1.f;
            v.y=1.f-2.f*(hi(scale.output_xy)+vv*hi(scale.output_wh))/height;
            v.u=(lo(scale.source_xy)+u*lo(scale.source_wh))/lo(scale.front_wh);
            v.v=(hi(scale.source_xy)+vv*hi(scale.source_wh))/hi(scale.front_wh);
        }
        f.draws[0].filter=Filter::linear;
        if(!backend_.present_frame(f))return false;
    }else if(!backend_.present(std::move(image)))return false;
    ++presents_;present_us_+=elapsed_us(start);++timed_frames_;
    if(log_&&(presents_<=5||presents_%30==0)){
        std::fprintf(log_,"GPU FRAME %u %ux%u center=%08x sample_diff=%u/64 avg_us draw=%u submit=%u resolve=%u scanout=%u decodes=%u resolve_hits=%u\n",
            unsigned(presents_),w,h,center,different,unsigned(draw_us_/timed_frames_),unsigned(submit_us_/timed_frames_),
            unsigned(resolve_us_/timed_frames_),unsigned(present_us_/timed_frames_),unsigned(texture_decodes()),unsigned(resolved_texture_hits()));
        std::fflush(log_);draw_us_=submit_us_=resolve_us_=present_us_=0;timed_frames_=0;
    }
    return true;
}
bool EdramBridge::draw(const GpuRing& r,const GpuRing::DrawPacket& packet){
    RenderTimer timer{draw_us_};
    error_="EDRAM mode/target";
    try{
        auto mode=need(r,0x2208);
        if(mode==6){error_="resolve descriptor/clear/destination";return resolve(r,packet);}
        if(mode==0)return shader_no_memory_export(r.shader(0));
        if(mode!=4&&mode!=5)return false;
        // GPU warm-up commonly issues point draws with all color, depth
        // and stencil writes masked. With no occlusion query or memory
        // export, these have no observable raster effects. Prove both
        // shaders memory-export-free before eliding, never skip visible draws.
        uint32_t mask=0,z=0,query=0;
        if((mode==5||(r.read_register(0x2104,mask)&&!mask))&&r.read_register(0x2200,z)&&!(z&3u)&&
           r.read_register(0x2293,query)&&!query&&
           shader_no_memory_export(r.shader(0))&&(mode==5||shader_no_memory_export(r.shader(1))))
            return true;
        auto spec=target(r);
        for(const auto& existing:targets_)if(existing.spec.color_base==spec.color_base&&
            existing.spec.depth_base==spec.depth_base&&existing.spec.pitch==spec.pitch&&existing.spec.samples_log2==spec.samples_log2&&
            spec.width<=existing.spec.width&&spec.height<=existing.spec.height){
            spec=existing.spec;break;
        }
        auto entry=find(spec);
        // Xenos binds address ranges, not independent framebuffer objects.
        // GXM needs explicit objects. For previously used tiles, only
        // replace the mapping after proving all represented planes are
        // overwritten; otherwise a real EDRAM ownership transfer is needed.
        const bool replacement=!entry&&tiles_used(spec);
        size_t overlaps=0;
        if(!entry){
            for(const auto& old:targets_)if(targets_overlap(spec,old.spec))++overlaps;
            if(!backend_.edram_transfers()&&targets_.size()-overlaps>=max_targets){error_="EDRAM native target budget";return false;}
        }
        if(!active_||!(*active_==spec)){
            synchronize();
            pending_.begin(0,spec.width,spec.height,false);active_=spec;
        }
        if(!pending_.draw(r,packet)){
            // The Xbox ring can contain more draws/resources than one
            // bounded Vita scene. Retry once after retiring the old batch,
            // without consuming the guest packet or dropping its target.
            if(!entry||!pending_.needs_retire()||!synchronize()||!pending_.draw(r,packet)){
                error_=pending_.failure_detail();return false;
            }
        }
        if(!entry&&backend_.edram_transfers()){
            bind_transfer(spec,replacement);
            if(replacement)++replacements_;
            return true;
        }
        if(!entry){
            std::optional<PlaneClear> seed;
            if(replacement&&!pending_.can_replace_target()){
                // The D3D clear may be followed by a bind of the same
                // physical sample grid as a larger single-sample target.
                // Transfer a proven constant color/depth/stencil using
                // native clears, not per-pixel GPU readback or swizzling.
                for(const auto& old:targets_)
                    if(old.clear&&same_sample_layout(old.spec,spec))seed=old.clear;
                if(!seed){pending_.cancel();active_.reset();error_="EDRAM alias requires preserved planes";return false;}
            }
            if(replacement){
                // Prior work was retired before recording the new mapping.
                // Immutable captured textures survive through shared storage.
                for(auto it=targets_.begin();it!=targets_.end();){
                    if(targets_overlap(spec,it->spec)){
                        try{backend_.discard(it->spec);}
                        catch(const std::exception& e){throw std::runtime_error(std::string("target discard: ")+e.what());}
                        it=targets_.erase(it);
                    }
                    else ++it;
                }
                ++replacements_;
            }
            if(seed){
                try{
                    backend_.submit(spec,clear_frame(seed->rgba),false);++submissions_;
                    if(seed->depth!=1.f||seed->stencil){
                        backend_.clear_depth(spec,seed->depth,seed->stencil);++submissions_;
                    }
                }catch(const std::exception& e){throw std::runtime_error(std::string("target carry: ")+e.what());}
            }
            targets_.push_back({spec,bool(seed),seed});mark_tiles(spec);
        }
        return true;
    }catch(const std::invalid_argument& e){error_=e.what();return false;}
}
bool EdramBridge::resolve(const GpuRing& r,const GpuRing::DrawPacket& packet){
    RenderTimer timer{resolve_us_};
    uint32_t control=need(r,0x2318),base=need(r,0x2319);
    // The D3D driver uses command 3 (null) in a no-destination copy
    // sequence. Only the proven no-copy/no-clear form is accepted:
    // honor ordering without reading or modifying EDRAM or guest RAM.
    if(control==0x00300000u&&base==0&&packet.primitive==8&&packet.count==3&&packet.source==2){
        synchronize();return true;
    }
    const unsigned source=control&7u;
    const bool depth_resolve=source==4;
    // D24S8 is copied as raw packed words, not an RGBA conversion.
    if((control&~0x100377u)||(source!=0&&!depth_resolve)||((control>>4)&7)==7||
       (depth_resolve&&!backend_.edram_transfers()))return false;
    uint32_t dimensions=need(r,0x231a),info=need(r,0x231b);
    const unsigned format=(info>>7)&63,number=(info>>13)&7;
    if((info&~0x0100ff87u)||(!depth_resolve&&(format!=6||number))||
       (depth_resolve&&((format!=6&&format!=22)||(number!=0&&number!=2)))||
       (info&7)>3||(base&4095)||(dimensions&0xc000c000u))return false;
    auto rect=resolve_rect(r,packet,surface_pitch(r));
    if(rect.x0==rect.x1||rect.y0==rect.y1){synchronize();return true;}
    auto spec=target(r,rect.y1);
    // Reuse the established surface when screen clipping changes.
    for(const auto& existing:targets_)if(existing.spec.color_base==spec.color_base&&
        existing.spec.depth_base==spec.depth_base&&existing.spec.pitch==spec.pitch&&existing.spec.samples_log2==spec.samples_log2&&
        rect.x1<=existing.spec.width&&rect.y1<=existing.spec.height){
        spec=existing.spec;break;
    }
    if(rect.x1>spec.width||rect.y1>spec.height)throw std::invalid_argument("resolve outside target");
    auto entry=find(spec);
    const bool alias=!entry&&tiles_used(spec);
    if(alias&&!backend_.edram_transfers())
        throw std::invalid_argument("resolve aliases previously used EDRAM");
    const auto flags=control&0x300u;
    const bool partial=rect.x0||rect.y0||rect.x1!=spec.width||rect.y1!=spec.height;
    uint32_t clear=0;float clear_depth=1.f;uint8_t clear_stencil=0;
    if(flags){
        if(!entry&&targets_.size()>=max_targets&&!backend_.edram_transfers())return false;
        if(partial&&!backend_.edram_transfers())return false;
        if(flags&0x200){
            auto value=need(r,0x231d);
            clear_stencil=uint8_t(value);
            clear_depth=float(value>>8)/16777215.f;
        }
        if(flags&0x100){
            clear=need(r,0x231e);
            if(need(r,0x231f)!=clear)return false;
        }
    }
    uint32_t pitch=dimensions&0x3fff,h=dimensions>>16;
    if(!pitch||pitch<rect.x1||h<rect.y1||!bounded_surface(pitch,h))return false;
    const auto tiled_pitch=(pitch+31u)&~31u;
    TextureFetch dest{};dest.physical=base;dest.width=pitch;dest.height=h;dest.pitch=pitch;
    dest.tiled=true;dest.swizzle=0x688;dest.endian=info&7;
    auto span=texture_extent(dest);
    // Validate the entire writable backing before retiring or modifying it.
    auto out=r.physical_write(base,span);
    synchronize();
    if(!entry&&backend_.edram_transfers()&&
       (alias||(flags&&(partial||targets_.size()>=max_targets)))){
        entry=bind_transfer(spec,true);
        if(alias)++replacements_;
    }
    if(entry)entry->age=++age_;
    const bool rb_swap=!depth_resolve&&(info&(1u<<24))!=0;
    const bool identity=!depth_resolve&&!rb_swap&&!rect.x0&&!rect.y0&&rect.x1==spec.width&&rect.y1==spec.height&&
                        pitch==spec.width&&h==spec.height;
    std::shared_ptr<const Texture> captured;
    Texture fallback;
    try{
        if(!entry){
            // The initial contents of EDRAM are undefined on hardware.
            // Model never-written, non-aliased tiles as initial opaque black, without
            // wasting a Vita GPU surface or pretending to present a frame.
            fallback={spec.width,spec.height,std::vector<uint32_t>(size_t(spec.width)*spec.height,
                depth_resolve?initial_depth:initial_color)};
            if(identity)captured=std::make_shared<const Texture>(std::move(fallback));
        }else if(backend_.edram_transfers())captured=backend_.resolve_samples(spec,(control>>4)&7,depth_resolve);
        else if(identity)captured=backend_.capture(spec);
        else fallback=backend_.snapshot(spec);
    }
    catch(const std::exception& e){throw std::runtime_error(std::string("target readback: ")+e.what());}
    if(identity&&!captured)throw std::logic_error("missing captured image");
    const auto& image=captured?*captured:fallback;
    if(image.width!=spec.width||image.height!=spec.height||image.rgba.size()!=size_t(spec.width)*spec.height)
        throw std::runtime_error("invalid resolved target snapshot");
    // 8-pixel resolve alignment guarantees four-pixel contiguous segments.
    // One tiled-address calculation per 16 bytes; common 8-in-32 mode
    // becomes four word byte swaps, with no per-byte scattered stores.
    const bool unchanged=identity&&pending_.unchanged_resolve(dest,out,span,image);
    if(!unchanged)for(uint32_t y=rect.y0;y<rect.y1;++y)for(uint32_t x=rect.x0;x<rect.x1;x+=4){
        uint32_t at=xenos_tiled_offset(x,y,tiled_pitch,4);
        if(at>span-16)throw std::logic_error("resolve tile extent invariant");
        const auto src=image.rgba.data()+size_t(y)*spec.width+x;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        if(!rb_swap&&!dest.endian){std::memcpy(out+at,src,16);continue;}
        uint32_t packed[4];
        for(unsigned i=0;i<4;++i){
            uint32_t rgba=src[i];
            if(rb_swap)rgba=(rgba&0xff00ff00u)|((rgba&255)<<16)|((rgba>>16)&255);
            switch(dest.endian){
                case 1:rgba=((rgba&0x00ff00ffu)<<8)|((rgba&0xff00ff00u)>>8);break;
                case 2:rgba=__builtin_bswap32(rgba);break;
                case 3:rgba=(rgba<<16)|(rgba>>16);break;
            }
            packed[i]=rgba;
        }
        std::memcpy(out+at,packed,16);
#else
        constexpr uint32_t lanes[]={0,1,3,2};
        for(unsigned i=0;i<4;++i){
            uint32_t rgba=src[i];
            if(rb_swap)rgba=(rgba&0xff00ff00u)|((rgba&255)<<16)|((rgba>>16)&255);
            for(unsigned c=0;c<4;++c)out[(at+i*4+c)^lanes[dest.endian]]=uint8_t(rgba>>(8*c));
        }
#endif
    }
    if(identity)pending_.remember_resolve(dest,out,span,std::move(captured));
    ++resolves_;
    if(flags){
        try{
            if(partial){
                if(!entry)throw std::logic_error("partial clear target missing");
                std::optional<uint32_t> color;
                std::optional<std::pair<float,uint8_t>> depth;
                if(flags&0x100)color=clear;
                if(flags&0x200)depth=std::make_pair(clear_depth,clear_stencil);
                backend_.clear_region(spec,{rect.x0,rect.y0,rect.x1,rect.y1},color,depth);++submissions_;
            }else if(!entry){
                backend_.submit(spec,clear_frame((flags&0x100)?clear:0xff000000u),false);++submissions_;
                if((flags&0x200)&&(clear_depth!=1.f||clear_stencil)){backend_.clear_depth(spec,clear_depth,clear_stencil);++submissions_;}
                targets_.push_back({spec,true});mark_tiles(spec);
                entry=find(spec);
            }else if(flags==0x300&&clear_depth==1.f&&!clear_stencil){backend_.submit(spec,clear_frame(clear),false);++submissions_;}
            else{
                if(flags&0x100){backend_.submit(spec,clear_frame(clear),true);++submissions_;}
                if(flags&0x200){backend_.clear_depth(spec,clear_depth,clear_stencil);++submissions_;}
            }
        }
        catch(const std::exception& e){throw std::runtime_error(std::string("target clear: ")+e.what());}
        if(flags==0x300&&!partial)entry->clear=PlaneClear{clear,clear_depth,clear_stencil};
        else entry->clear.reset();
    }
    return true;
}
}
