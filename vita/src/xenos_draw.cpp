#include "vita_recomp/xenos_draw.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <utility>
namespace vita_recomp::render {
namespace {
uint32_t mandatory(const GpuRing& r,uint32_t n){
    uint32_t v;
    if(!r.read_register(n,v))throw std::invalid_argument("missing draw register");
    return v;
}
float as_float(uint32_t value){
    float f;std::memcpy(&f,&value,4);return f;
}
bool same_texture(const TextureFetch& a,const TextureFetch& b){
    return a.physical==b.physical&&a.width==b.width&&a.height==b.height&&a.pitch==b.pitch&&
        a.endian==b.endian&&a.swizzle==b.swizzle&&a.format==b.format&&a.tiled==b.tiled;
}
template<class T>void grow(std::vector<T>& v,size_t n,size_t max){
    if(n>max-v.size())throw std::invalid_argument("frame budget");
    size_t needed=v.size()+n;
    if(needed>v.capacity())v.reserve(std::min(max,std::max(needed,v.capacity()*2)));
}
Draw state(const GpuRing& ring){
    Draw d{0,0,Material::color,Blend::opaque,false};
    // A single externally bound color/depth target, complete viewport,
    // no stencil/alpha test/restart/tessellation/scissor subrect support.
    if(mandatory(ring,0x2208)!=4||mandatory(ring,0x2104)!=15||
       mandatory(ring,0x2202)!=0||mandatory(ring,0x2206)!=0x3f||
       as_float(mandatory(ring,0x210f))!=width*.5f||as_float(mandatory(ring,0x2110))!=width*.5f||
       as_float(mandatory(ring,0x2111))!=-height*.5f||as_float(mandatory(ring,0x2112))!=height*.5f||
       as_float(mandatory(ring,0x2113))!=1||as_float(mandatory(ring,0x2114))!=0||
       mandatory(ring,0x2081)!=0x80000000u||mandatory(ring,0x2082)!=(width|(height<<16)))
        throw std::invalid_argument("unsupported target state");
    uint32_t mode=mandatory(ring,0x2205),z=mandatory(ring,0x2200),blend=mandatory(ring,0x2201);
    if((mode&~7u)||(mode&3)==3||(z&~0x76u))throw std::invalid_argument("unsupported raster state");
    if(mode&3){
        bool clockwise=(mode&4)!=0;
        if(mode&2)clockwise=!clockwise;
        d.cull=clockwise?Cull::clockwise:Cull::counterclockwise;
    }
    d.depth=z&2?Depth((z>>4)&7):Depth::always;
    d.depth_write=(z&6)==6;
    if(blend==0x00010001)d.blend=Blend::opaque;
    else if(blend==0x07060706)d.blend=Blend::alpha;
    else if(blend==0x01060106)d.blend=Blend::additive;
    else throw std::invalid_argument("unsupported blend factors");
    return d;
}
}
void XenosDrawBridge::begin(uint32_t clear){
    if(recording_||in_flight_)throw std::logic_error("GPU frame still active");
    frame_={};frame_bytes_=0;recording_=true;
    frame_.vertices={{-1,1,1,clear,0,0},{1,1,1,clear,0,0},{1,-1,1,clear,0,0},{-1,-1,1,clear,0,0}};
    frame_.indices={0,1,2,0,2,3};
    Draw d{0,6,Material::color,Blend::opaque,false};d.depth=Depth::always;frame_.draws.push_back(d);
}
std::shared_ptr<const Texture> XenosDrawBridge::cached_texture(const GpuRing& r,const TextureFetch& desc){
    auto extent=texture_extent(desc);
    auto bytes=r.physical_read(desc.physical,extent);
    for(auto it=textures_.begin();it!=textures_.end();++it){
        if(same_texture(it->desc,desc)&&it->bytes.size()==extent&&!std::memcmp(bytes,it->bytes.data(),extent)){
            auto hit=std::move(*it);textures_.erase(it);textures_.push_back(std::move(hit));
            return textures_.back().texture;
        }
    }
    auto tex=std::make_shared<const Texture>(read_texture(r,desc));++decodes_;
    size_t add=extent+texture_storage(*tex);
    constexpr size_t cache_budget=12*1024*1024;
    if(add>cache_budget)throw std::invalid_argument("texture cache budget");
    while(!textures_.empty()&&(texture_bytes_+add>cache_budget||textures_.size()>=16)){
        texture_bytes_-=textures_.front().bytes.size()+texture_storage(*textures_.front().texture);
        textures_.erase(textures_.begin());
    }
    textures_.push_back({desc,std::vector<uint8_t>(bytes,bytes+extent),tex});texture_bytes_+=add;
    return tex;
}
const std::optional<NativeShaderPlan>& XenosDrawBridge::cached_plan(const GpuRing::Shader& vs,const GpuRing::Shader& ps){
    auto same=[](const auto& a,const auto& b){return a==b||(a&&b&&*a==*b);};
    for(auto it=plans_.begin();it!=plans_.end();++it){
        if(same(it->vs,vs)&&same(it->ps,ps)){
            auto entry=std::move(*it);plans_.erase(it);plans_.push_back(std::move(entry));
            return plans_.back().plan;
        }
    }
    auto plan=specialize_shader(vs,ps);++translations_;
    if(plans_.size()>=32)plans_.erase(plans_.begin());
    plans_.push_back({vs,ps,std::move(plan)});
    return plans_.back().plan;
}
bool XenosDrawBridge::draw(const GpuRing& ring,const GpuRing::DrawPacket& packet){
    if(!recording_||packet.count<3||packet.count>max_indices||
       (packet.primitive!=4&&packet.primitive!=5&&packet.primitive!=6)||
       (packet.primitive==4&&packet.count%3))return false;
    try{
        auto vs=ring.shader(0),ps=ring.shader(1);
        const auto& plan=cached_plan(vs,ps);
        if(!plan)return false;
        const auto& p=*plan;
        Draw d=state(ring);
        if(p.matrix)for(unsigned i=0;i<4;++i)for(unsigned j=0;j<4;++j)
            d.transform[j*4+i]=as_float(mandatory(ring,0x4000+4*p.matrix_constants[i]+j));
        auto pos=vertex_fetch(ring,p.position.slot),var=vertex_fetch(ring,p.varying.slot);
        auto pos_bytes=ring.physical_read(pos.physical,pos.bytes);
        auto var_bytes=ring.physical_read(var.physical,var.bytes);
        auto indices=ring.indices(packet);
        auto limits=std::minmax_element(indices.begin(),indices.end());
        uint32_t lo=*limits.first,hi=*limits.second;
        if(hi-lo>=max_vertices)return false;
        std::vector<int32_t> remap(hi-lo+1,-1);
        std::vector<Vertex> verts;verts.reserve(std::min<size_t>(indices.size(),remap.size()));
        for(auto& index:indices){
            auto& id=remap[index-lo];
            if(id==-1){
                auto xyz=read_vertex_fetch_bytes(pos_bytes,pos,index,p.position.stride,p.position.offset,p.position.format,p.position.swizzle);
                auto a=read_vertex_fetch_bytes(var_bytes,var,index,p.varying.stride,p.varying.offset,p.varying.format,p.varying.swizzle);
                for(float n:{xyz[0],xyz[1],xyz[2],a[0],a[1]})if(!std::isfinite(n)||std::abs(n)>1e6f)return false;
                Vertex v{xyz[0],xyz[1],xyz[2],0xffffffff,0,0};
                if(p.textured){v.u=a[0];v.v=a[1];}
                else {v.rgba=0;for(unsigned c=0;c<4;++c)v.rgba|=uint32_t(std::lround(a[c]*255))<<(8*c);}
                id=int32_t(verts.size());verts.push_back(v);
            }
            index=uint32_t(id)+frame_.vertices.size();
        }
        uint32_t index_count=packet.primitive==4?packet.count:3*(packet.count-2);
        if(verts.size()>max_vertices-frame_.vertices.size()||index_count>max_indices-frame_.indices.size()||frame_.draws.size()>=max_draws)return false;
        std::shared_ptr<const Texture> tex;bool add_texture=false;size_t bytes=0;
        if(p.textured){
            auto desc=texture_fetch(ring,p.texture_slot);
            tex=cached_texture(ring,desc);
            auto it=std::find(frame_.textures.begin(),frame_.textures.end(),tex);
            d.material=Material::texture;d.tinted=p.tinted;
            if(p.tinted)for(unsigned c=0;c<4;++c)d.tint[c]=as_float(mandatory(ring,0x4400+4*p.tint_constant+c));
            d.texture_slot=uint16_t(it-frame_.textures.begin()+1);
            d.filter=desc.filter;d.address_u=desc.address_u;d.address_v=desc.address_v;
            add_texture=it==frame_.textures.end();bytes=texture_storage(*tex);
            if(add_texture&&(frame_.textures.size()>=max_frame_textures||frame_bytes_+bytes>max_texture_bytes))return false;
        }
        d.first=frame_.indices.size();d.count=index_count;
        validate_draw(d);
        grow(frame_.vertices,verts.size(),max_vertices);
        grow(frame_.indices,index_count,max_indices);
        grow(frame_.draws,1,max_draws);
        if(add_texture)grow(frame_.textures,1,max_frame_textures);
        frame_.vertices.insert(frame_.vertices.end(),verts.begin(),verts.end());
        auto emit=[&](uint32_t i){frame_.indices.push_back(uint16_t(indices[i]));};
        if(packet.primitive==4)for(uint32_t i=0;i<packet.count;++i)emit(i);
        else for(uint32_t i=0;i<packet.count-2;++i){
            if(packet.primitive==5){emit(0);emit(i+1);emit(i+2);}
            else if(i&1){emit(i+1);emit(i);emit(i+2);}
            else {emit(i);emit(i+1);emit(i+2);}
        }
        if(add_texture){frame_.textures.push_back(std::move(tex));frame_bytes_+=bytes;}
        frame_.draws.push_back(d);return true;
    }catch(const std::invalid_argument&){return false;}
}
Frame XenosDrawBridge::finish(){
    if(!recording_)throw std::logic_error("GPU no frame to finish");
    validate(frame_);
    recording_=false;in_flight_=true;
    return std::exchange(frame_,{});
}
}

namespace vita_recomp::render {
namespace {
uint32_t bits(float f){uint32_t v;std::memcpy(&v,&f,4);return v;}
uint32_t header(uint32_t op,uint32_t count){return 0xc0000000u|((count-1)<<16)|(op<<8);}
void packet(std::vector<uint32_t>& out,uint32_t op,std::initializer_list<uint32_t> values){
    out.push_back(header(op,values.size()));out.insert(out.end(),values);
}
void registers(std::vector<uint32_t>& out,uint32_t reg,std::initializer_list<uint32_t> values){
    out.push_back((uint32_t(values.size()-1)<<16)|reg);out.insert(out.end(),values);
}
void append(std::vector<uint32_t>& out,const std::array<uint32_t,3>& ins){out.insert(out.end(),ins.begin(),ins.end());}
std::array<uint32_t,3> fetch(unsigned dst,unsigned slot,unsigned format,unsigned swiz,unsigned stride){
    return {dst<<12|1u<<19|(slot/3)<<20|(slot%3)<<25,swiz|format<<16,stride};
}
std::array<uint32_t,3> export_max(unsigned dst,unsigned src){
    return {dst|1u<<15|15u<<16|50u<<26,0,src<<16|src<<8|2u<<24|3u<<30};
}
std::array<uint32_t,3> dp4(unsigned component,unsigned temp,unsigned constant){
    return {3u|1u<<(16+component)|50u<<26,0,temp<<16|constant<<8|15u<<24|1u<<31};
}
std::vector<uint32_t> vertex_code(){
    // Two packed 48-bit EXEC instructions: six then two, the second ends.
    uint32_t first=1|(6u<<12)|(5u<<16),second=7|(2u<<12);
    std::vector<uint32_t> out{first,(1u<<12)|(second<<16),(second>>16)|(2u<<28)};
    append(out,fetch(1,0,57,0xa88,3));
    append(out,fetch(2,1,31,0x688,1));
    for(unsigned c=0;c<4;++c)append(out,dp4(c,1,c));
    append(out,export_max(62,3));
    append(out,export_max(0,2));
    return out;
}
std::vector<uint32_t> pixel_code(bool tint=false){
    // EXEC_END with two instructions: texture fetch, then color export.
    std::vector<uint32_t> out{1|((tint?3u:2u)<<12)|(1u<<16),2u<<12,0};
    append(out,{1u|(1u<<12)|(1u<<19)|(1u<<20)|(4u<<26),0x688u|(15u<<12)|(2u<<16),1u<<14});
    if(tint){
        // Temporary r2 = sampled r1 * fragment c3, then MAX alias export.
        append(out,{2u|15u<<16|50u<<26,0,1u<<16|3u<<8|1u<<24|1u<<31});
        append(out,export_max(0,2));
    }else append(out,export_max(0,1));
    return out;
}
}
Pm4Fixture::Pm4Fixture():memory_(256*1024),physical_(memory_),ring_(memory_,physical_){
    virt_=physical_.allocate(0x10000,4,0,0xffffffff,4096);
    if(!virt_)throw std::runtime_error("PM4 fixture allocation");
    base_=physical_.physical_address(virt_);
    ring_.initialize(base_,9); // 4096 bytes / 1024 dwords
    ring_.enable_writeback(base_+0x1000,2);ring_.set_draw_sink(&bridge_);
    // Two independent vertex fetch streams, one BE U16 DMA stream.
    float xyz[4][3]={{-1,1,0},{1,1,0},{-1,-1,0},{1,-1,0}};
    uint16_t uv[4][2]={{0,0},{0x4000,0},{0,0x4000},{0x4000,0x4000}};
    for(unsigned i=0;i<4;++i){
        for(unsigned j=0;j<3;++j)memory_.store<uint32_t>(virt_+0x2000+i*12+j*4,bits(xyz[i][j]));
        memory_.store<uint32_t>(virt_+0x2100+i*4,uint32_t(uv[i][0])|(uint32_t(uv[i][1])<<16));
        memory_.store<uint16_t>(virt_+0x2200+i*2,uint16_t(i));
    }
    // 64x64 tiled texture. A deliberately asymmetric RGBA pattern lets the
    // host reference detect wrong bank/pipe, lane endian or orientation.
    for(unsigned y=0;y<64;++y)for(unsigned x=0;x<64;++x){
        uint32_t rgba=(((x/8)^(y/8))&1)?0xffe58430u:0xff28685du;
        if(x<5||y<5)rgba=0xffe7d5a0;
        memory_.store<uint32_t>(virt_+0x4000+xenos_tiled_offset(x,y,64,4),rgba);
    }
    auto vs=vertex_code(),ps=pixel_code();
    // Upload VS via physical IM_LOAD and PS via IM_LOAD_IMMEDIATE.
    for(size_t i=0;i<vs.size();++i)memory_.store<uint32_t>(virt_+0x3000+i*4,vs[i]);
    packet(commands_,0x27,{base_+0x3000,uint32_t(vs.size())});
    commands_.push_back(header(0x2b,uint32_t(ps.size()+2)));commands_.push_back(1);commands_.push_back(ps.size());
    commands_.insert(commands_.end(),ps.begin(),ps.end());
    packet(commands_,0x2d,{1u<<16,(base_+0x2000)|3u,(12u<<2)|2u,(base_+0x2100)|3u,(4u<<2)|2u});
    packet(commands_,0x2d,{(1u<<16)|6u,2u|(2u<<22)|(1u<<31),((base_+0x4000)&0xfffff000u)|6u|(2u<<6),
        63u|(63u<<13),0x688u<<1|1u<<19|1u<<21,0,1u<<9});
    registers(commands_,0x2200,{0x36,0x00010001,0});
    registers(commands_,0x2205,{0,0x3f});
    registers(commands_,0x2208,{4});
    registers(commands_,0x2100,{0xffffff,0,0});
    registers(commands_,0x2104,{15});
    registers(commands_,0x2081,{0x80000000u,width|(height<<16)});
    registers(commands_,0x210f,{bits(width*.5f),bits(width*.5f),bits(-height*.5f),bits(height*.5f),bits(1),bits(0)});
    // Submit init once; the same shader/fetch state persists across frames.
    for(auto v:commands_){memory_.store<uint32_t>(virt_+4*wptr_,v);wptr_=(wptr_+1)%1024;}
    ring_.submit(wptr_);
    if(ring_.pump().state!=GpuRing::State::idle)throw std::runtime_error("PM4 fixture setup rejected");
    commands_.clear();
}
Frame Pm4Fixture::frame(float phase){
    bridge_.begin();
    commands_.clear();
    auto matrix=[&](float x,float wave,float z){
        // Four c registers are the four column vectors read by DP4.
        float row[16]={.49f,0,0,x,0,.74f,0,0,0,0,0,z,wave,0,0,1};
        commands_.push_back(header(0x2d,17));commands_.push_back(0);
        for(float v:row)commands_.push_back(bits(v));
    };
    auto upload=[&](bool tint){
        auto code=pixel_code(tint);
        commands_.push_back(header(0x2b,uint32_t(code.size()+2)));
        commands_.push_back(1);commands_.push_back(code.size());
        commands_.insert(commands_.end(),code.begin(),code.end());
    };
    upload(false);
    matrix(-.43f,.20f*std::sin(phase),.55f);
    packet(commands_,0x22,{0,(4u<<16)|6u,base_+0x2200,4u|(1u<<30)});
    upload(true);
    packet(commands_,0x2d,{1024+3*4,bits(1.f),bits(.5f),bits(.25f),bits(1.f)});
    matrix(.43f,-.20f*std::sin(phase),.25f);
    packet(commands_,0x36,{(4u<<16)|6u|(2u<<6)});
    for(auto v:commands_){memory_.store<uint32_t>(virt_+4*wptr_,v);wptr_=(wptr_+1)%1024;}
    ring_.submit(wptr_);
    auto result=ring_.pump();
    if(result.state!=GpuRing::State::idle)throw std::runtime_error("PM4 fixture draw rejected at "+std::to_string(result.header));
    return bridge_.finish();
}
}
