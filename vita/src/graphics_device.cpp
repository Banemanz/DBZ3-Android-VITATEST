#include "vita_recomp/graphics_device.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace vita_recomp::render {
namespace {
uint16_t be16(const uint8_t* p){return uint16_t(p[0])<<8|p[1];}
uint32_t be32(const uint8_t* p){return uint32_t(p[0])<<24|uint32_t(p[1])<<16|uint32_t(p[2])<<8|p[3];}
uint16_t le16(const uint8_t* p){return uint16_t(p[1])<<8|p[0];}
uint32_t le32(const uint8_t* p){return uint32_t(p[3])<<24|uint32_t(p[2])<<16|uint32_t(p[1])<<8|p[0];}
uint32_t pack(unsigned r,unsigned g,unsigned b,unsigned a=255){return r|(g<<8)|(b<<16)|(a<<24);}
uint32_t rgb565(uint16_t v){
    auto r=(v>>11)&31,g=(v>>5)&63,b=v&31;
    return pack((r<<3)|(r>>2),(g<<2)|(g>>4),(b<<3)|(b>>2));
}
uint32_t mix(uint32_t a,uint32_t b,unsigned na,unsigned nb,unsigned div){
    uint32_t c=0;for(unsigned i=0;i<4;++i)c|=(((a>>(8*i)&255)*na+(b>>(8*i)&255)*nb)/div)<<(8*i);return c;
}
void block_color(const uint8_t* src,bool force4,std::array<uint32_t,16>& out){
    auto a=le16(src),b=le16(src+2);
    uint32_t colors[4]={rgb565(a),rgb565(b),0,0};
    if(a>b||force4){colors[2]=mix(colors[0],colors[1],2,1,3);colors[3]=mix(colors[0],colors[1],1,2,3);}
    else {colors[2]=mix(colors[0],colors[1],1,1,2);colors[3]=0;}
    uint32_t codes=le32(src+4);
    for(unsigned i=0;i<16;++i)out[i]=colors[(codes>>(2*i))&3];
}
void block_decode(const uint8_t* p,TextureFormat format,std::array<uint32_t,16>& out){
    block_color(p+(format==TextureFormat::bc1?0:8),format!=TextureFormat::bc1,out);
    if(format==TextureFormat::bc2){
        for(unsigned i=0;i<16;++i){auto alpha=(p[i/2]>>(4*(i&1)))&15;out[i]=(out[i]&0xffffff)|(uint32_t(alpha*17)<<24);}
    }else if(format==TextureFormat::bc3){
        uint32_t alpha[8]={p[0],p[1],0,0,0,0,0,0};
        if(alpha[0]>alpha[1])for(unsigned i=1;i<=6;++i)alpha[i+1]=((7-i)*alpha[0]+i*alpha[1])/7;
        else {for(unsigned i=1;i<=4;++i)alpha[i+1]=((5-i)*alpha[0]+i*alpha[1])/5;alpha[6]=0;alpha[7]=255;}
        uint64_t codes=0;for(unsigned i=0;i<6;++i)codes|=uint64_t(p[i+2])<<(8*i);
        for(unsigned i=0;i<16;++i)out[i]=(out[i]&0xffffff)|(alpha[(codes>>(3*i))&7]<<24);
    }
}
float f32(const uint8_t* p){auto v=be32(p);float f;std::memcpy(&f,&v,4);return f;}
void validate_layout(const Layout& l){
    auto field=[&](uint16_t at,unsigned n){return at==Layout::absent||unsigned(at)+n<=l.stride;};
    if(l.stride<12||l.stride>256||l.position==Layout::absent||!field(l.position,12)||
       !field(l.color,4)||!field(l.uv,8)||l.color_format>ColorFormat::argb_bytes)
        throw std::invalid_argument("invalid vertex declaration");
}
Vertex read_vertex(const uint8_t* p,const Layout& l){
    auto pos=p+l.position;Vertex v{f32(pos),f32(pos+4),f32(pos+8),0xffffffff,0,0};
    if(l.color!=Layout::absent){auto c=p+l.color;
        v.rgba=l.color_format==ColorFormat::rgba_bytes?pack(c[0],c[1],c[2],c[3]):pack(c[1],c[2],c[3],c[0]);}
    if(l.uv!=Layout::absent){auto uv=p+l.uv;v.u=f32(uv);v.v=f32(uv+4);}
    for(float x:{v.x,v.y,v.z,v.u,v.v})if(!std::isfinite(x)||std::abs(x)>1e6f)throw std::invalid_argument("invalid guest vertex");
    return v;
}
}
namespace {
struct ImageLayout {uint32_t rows,unit,row,pitch;size_t span;bool compressed;};
ImageLayout image_layout(uint32_t w,uint32_t h,TextureFormat format,uint32_t pitch){
    (void)texture_pitch(w);
    if(!bounded_surface(w,h)||format>TextureFormat::bc3)throw std::invalid_argument("invalid texture upload");
    bool compressed=format>=TextureFormat::bc1;
    uint32_t rows=compressed?(h+3)/4:h;
    uint32_t unit=texture_unit(format);
    uint32_t row=(compressed?(w+3)/4:w)*unit;
    if(!pitch)pitch=row;
    uint64_t span=uint64_t(rows-1)*pitch+row;
    if(pitch<row||span>max_texture_bytes)throw std::invalid_argument("invalid texture source pitch/range");
    return {rows,unit,row,pitch,size_t(span),compressed};
}
}
Texture decode_texture_linear(const uint8_t* raw,size_t bytes,uint32_t w,uint32_t h,TextureFormat format,uint32_t pitch){
    auto layout=image_layout(w,h,format,pitch);
    if(!raw||bytes<layout.span)throw std::invalid_argument("short texture data");
    auto rows=layout.rows,unit=layout.unit;pitch=layout.pitch;
    bool compressed=layout.compressed;
    Texture out{w,h,std::vector<uint32_t>(size_t(w)*h)};
    for(uint32_t y=0;y<rows;++y){
        auto p=raw+size_t(y)*pitch;
        if(compressed){
            for(uint32_t x=0;x<(w+3)/4;++x){
                std::array<uint32_t,16> block{};
                block_decode(p+x*unit,format,block);
                for(unsigned j=0;j<4&&4*y+j<h;++j)for(unsigned i=0;i<4&&4*x+i<w;++i)
                    out.rgba[size_t(4*y+j)*w+4*x+i]=block[j*4+i];
            }
        }else for(uint32_t x=0;x<w;++x){
            auto s=p+x*unit;
            uint32_t value=0;
            switch(format){
                case TextureFormat::rgba8:value=pack(s[0],s[1],s[2],s[3]);break;
                case TextureFormat::bgra8:value=pack(s[2],s[1],s[0],s[3]);break;
                case TextureFormat::argb8:value=pack(s[1],s[2],s[3],s[0]);break;
                case TextureFormat::rgb565_be:value=rgb565(be16(s));break;
                case TextureFormat::r8:value=pack(s[0],s[0],s[0],s[0]);break;
                case TextureFormat::rg8:value=pack(s[0],s[1],s[1],s[1]);break;
                case TextureFormat::rgba1555:{
                    auto v=le16(s);auto expand=[](unsigned n){return (n<<3)|(n>>2);};
                    value=pack(expand(v&31),expand((v>>5)&31),expand((v>>10)&31),(v>>15)*255);break;
                }
                case TextureFormat::rgba4444:{
                    auto v=le16(s);value=pack((v&15)*17,((v>>4)&15)*17,((v>>8)&15)*17,(v>>12)*17);break;
                }
                case TextureFormat::rgb10a2:{
                    auto v=le32(s);auto expand=[](uint32_t n){return (n*255+511)/1023;};
                    value=pack(expand(v&1023),expand((v>>10)&1023),expand((v>>20)&1023),(v>>30)*85);break;
                }
                default:throw std::invalid_argument("invalid uncompressed format");
            }
            out.rgba[size_t(y)*w+x]=value;
        }
    }
    return out;
}
Texture decode_texture(const GuestMemory& mem,uint32_t src,uint32_t w,uint32_t h,TextureFormat format,uint32_t pitch){
    auto layout=image_layout(w,h,format,pitch);
    if(uint64_t(src)+layout.span>GuestMemory::address_limit)throw std::invalid_argument("texture source range");
    std::vector<uint8_t> raw(layout.span);mem.read(src,raw.data(),raw.size());
    return decode_texture_linear(raw.data(),raw.size(),w,h,format,pitch);
}
uint32_t GraphicsDevice::handle()const{
    if(resource_count()>=max_resources||next_==UINT32_MAX)throw std::runtime_error("GPU resource handle limit");
    return next_;
}
void GraphicsDevice::require_budget(size_t add)const{
    if(add>budget_||used_>budget_-add)throw std::runtime_error("GPU resource budget");
}
uint32_t GraphicsDevice::create_buffer(BufferKind kind,uint32_t bytes){
    if(!bytes||kind>BufferKind::index)throw std::invalid_argument("invalid GPU buffer");
    auto id=handle();require_budget(bytes);
    buffers_.emplace(id,Buffer{kind,1,std::vector<uint8_t>(bytes)});
    used_+=bytes;++next_;return id;
}
GraphicsDevice::Buffer& GraphicsDevice::buffer(uint32_t h,BufferKind kind){
    auto i=buffers_.find(h);if(i==buffers_.end()||i->second.kind!=kind)throw std::invalid_argument("invalid GPU buffer handle/kind");
    return i->second;
}
void GraphicsDevice::upload_buffer(uint32_t h,uint32_t offset,uint32_t src,uint32_t bytes){
    auto i=buffers_.find(h);
    if(i==buffers_.end()||!bytes||uint64_t(offset)+bytes>i->second.bytes.size()||i->second.revision==UINT64_MAX)
        throw std::invalid_argument("invalid GPU buffer upload");
    // GuestMemory validates the entire read before copying any bytes.
    memory_.read(src,i->second.bytes.data()+offset,bytes);
    ++i->second.revision;
}
uint32_t GraphicsDevice::create_texture(uint32_t w,uint32_t h,TextureFormat format,uint32_t src,uint32_t pitch){
    auto id=handle();(void)texture_pitch(w);if(!bounded_surface(w,h))throw std::invalid_argument("invalid texture height");
    size_t bytes=size_t(w)*h*4;require_budget(bytes);
    auto tex=std::make_shared<const Texture>(decode_texture(memory_,src,w,h,format,pitch));
    textures_.emplace(id,std::move(tex));used_+=bytes;++next_;return id;
}
void GraphicsDevice::upload_texture(uint32_t h,TextureFormat format,uint32_t src,uint32_t pitch){
    auto i=textures_.find(h);if(i==textures_.end())throw std::invalid_argument("invalid GPU texture handle");
    // Immutable content snapshots: already queued draws retain old pixels.
    auto& t=*i->second;i->second=std::make_shared<const Texture>(decode_texture(memory_,src,t.width,t.height,format,pitch));
}
void GraphicsDevice::release(uint32_t h){
    if(auto i=buffers_.find(h);i!=buffers_.end()){used_-=i->second.bytes.size();buffers_.erase(i);return;}
    if(auto i=textures_.find(h);i!=textures_.end()){used_-=i->second->rgba.size()*4;textures_.erase(i);return;}
    throw std::invalid_argument("invalid or stale GPU resource");
}
void GraphicsDevice::begin(uint32_t c){
    if(recording_)throw std::logic_error("GPU frame already recording");
    Frame f;f.vertices={{-1,1,1,c,0,0},{1,1,1,c,0,0},{1,-1,1,c,0,0},{-1,-1,1,c,0,0}};
    f.indices={0,1,2,0,2,3};
    Draw clear{0,6,Material::color,Blend::opaque,false};clear.depth=Depth::always;f.draws.push_back(clear);
    frame_=std::move(f);geometry_.clear();frame_texture_bytes_=0;recording_=true;
}
void GraphicsDevice::draw_indexed(const IndexedDraw& a){
    if(!recording_)throw std::logic_error("GPU frame not recording");
    if(a.index_format>IndexFormat::u32_be||a.primitive>Primitive::triangle_fan||a.count<3||a.count>max_indices||
       (a.primitive==Primitive::triangles&&a.count%3)||frame_.draws.size()>=max_draws)
        throw std::invalid_argument("invalid index count/topology");
    validate_layout(a.layout);
    auto& vb=buffer(a.vertex_buffer,BufferKind::vertex);auto& ib=buffer(a.index_buffer,BufferKind::index);
    uint32_t unit=a.index_format==IndexFormat::u16_be?2:4;
    if(uint64_t(a.index_offset)+uint64_t(a.count)*unit>ib.bytes.size()||a.index_offset%unit)
        throw std::invalid_argument("index buffer range/alignment");
    std::vector<uint32_t> idx(a.count);
    auto start=ib.bytes.data()+a.index_offset;
    uint32_t lo=UINT32_MAX,hi=0;
    for(uint32_t i=0;i<a.count;++i){
        auto p=start+size_t(i)*unit;
        int64_t n=int64_t(unit==2?be16(p):be32(p))+a.base_vertex;
        if(n<0||n>UINT32_MAX)throw std::invalid_argument("base vertex overflow");
        idx[i]=uint32_t(n);lo=std::min(lo,idx[i]);hi=std::max(hi,idx[i]);
    }
    uint64_t size=uint64_t(hi)-lo+1;
    if(size>max_vertices||uint64_t(a.vertex_offset)+(uint64_t(hi)+1)*a.layout.stride>vb.bytes.size())
        throw std::invalid_argument("vertex range outside buffer");
    uint64_t new_indices=a.primitive==Primitive::triangles?a.count:uint64_t(a.count-2)*3;
    if(new_indices>max_indices-frame_.indices.size())throw std::runtime_error("frame index budget");
    Draw state=a.state;state.first=uint32_t(frame_.indices.size());state.count=uint32_t(new_indices);
    state.material=a.texture?Material::texture:Material::color;state.texture_slot=0;validate_draw(state);
    std::shared_ptr<const Texture> tex;
    bool new_tex=false;size_t tex_bytes=0;
    if(a.texture){
        auto i=textures_.find(a.texture);if(i==textures_.end())throw std::invalid_argument("stale GPU texture");
        tex=i->second;
        auto t=std::find(frame_.textures.begin(),frame_.textures.end(),tex);
        state.texture_slot=uint16_t(t-frame_.textures.begin()+1);
        new_tex=t==frame_.textures.end();
        if(new_tex){
            tex_bytes=texture_storage(*tex);
            if(frame_.textures.size()>=max_frame_textures||frame_texture_bytes_+tex_bytes>max_texture_bytes)
                throw std::runtime_error("frame texture budget");
        }
    }
    Key key{a.vertex_buffer,vb.revision,a.vertex_offset,lo,hi,a.layout.stride,a.layout.position,a.layout.color,a.layout.uv,a.layout.color_format};
    auto cached=geometry_.find(key);bool new_geometry=cached==geometry_.end();
    uint16_t base=new_geometry?uint16_t(frame_.vertices.size()):cached->second;
    std::vector<Vertex> vertices;
    if(new_geometry){
        if(size>max_vertices-frame_.vertices.size())throw std::runtime_error("frame vertex budget");
        vertices.reserve(size);
        for(uint64_t i=lo;i<=hi;++i)vertices.push_back(read_vertex(vb.bytes.data()+a.vertex_offset+i*a.layout.stride,a.layout));
    }
    std::vector<uint16_t> indices;indices.reserve(new_indices);
    auto emit=[&](uint32_t i){indices.push_back(uint16_t(base+idx[i]-lo));};
    if(a.primitive==Primitive::triangles)for(uint32_t i=0;i<a.count;++i)emit(i);
    else for(uint32_t i=0;i<a.count-2;++i){
        if(a.primitive==Primitive::triangle_fan){emit(0);emit(i+1);emit(i+2);}
        else if(i&1){emit(i+1);emit(i);emit(i+2);}
        else {emit(i);emit(i+1);emit(i+2);}
    }
    // Pre-reserve all allocations before mutating the recorded frame.
    auto reserve=[](auto& v,size_t add,size_t cap){
        size_t needed=v.size()+add;
        if(needed>v.capacity())v.reserve(std::min(cap,std::max(needed,2*v.capacity())));
    };
    if(new_geometry)reserve(frame_.vertices,vertices.size(),max_vertices);
    reserve(frame_.indices,indices.size(),max_indices);
    reserve(frame_.draws,1,max_draws);
    if(new_tex)reserve(frame_.textures,1,max_frame_textures);
    if(new_geometry)geometry_.emplace(key,base);
    frame_.vertices.insert(frame_.vertices.end(),vertices.begin(),vertices.end());
    frame_.indices.insert(frame_.indices.end(),indices.begin(),indices.end());
    if(new_tex){frame_.textures.push_back(std::move(tex));frame_texture_bytes_+=tex_bytes;}
    frame_.draws.push_back(state);
}
Frame GraphicsDevice::finish(){
    if(!recording_)throw std::logic_error("GPU frame not recording");
    validate(frame_);recording_=false;geometry_.clear();frame_texture_bytes_=0;
    return std::move(frame_);
}
void GraphicsDevice::discard()noexcept{
    frame_={};geometry_.clear();frame_texture_bytes_=0;recording_=false;
}

GraphicsFixture::GraphicsFixture():memory_(128*1024),device_(memory_){
    constexpr uint32_t base=0x10000,vt=base,ix=base+0x1000,tex=base+0x2000;
    if(!memory_.commit(base,0x7000))throw std::runtime_error("graphics fixture backing");
    auto w=[&](uint32_t p,float v){uint32_t bits;std::memcpy(&bits,&v,4);memory_.store<uint32_t>(p,bits);};
    // Two differently textured planes, both share the same four vertices and
    // U32 indices. Upload as BE guest data, not direct host Vertex structs.
    const float v[4][5]={{-1,1,0,0,0},{1,1,0,2,0},{-1,-1,0,0,2},{1,-1,0,2,2}};
    for(unsigned i=0;i<4;++i){auto p=vt+i*24;for(unsigned j=0;j<3;++j)w(p+4*j,v[i][j]);
        memory_.store<uint32_t>(p+12,0xffffffff);w(p+16,v[i][3]);w(p+20,v[i][4]);}
    for(unsigned i=0;i<4;++i)memory_.store<uint32_t>(ix+4*i,i);
    vb_=device_.create_buffer(BufferKind::vertex,96);ib_=device_.create_buffer(BufferKind::index,16);
    device_.upload_buffer(vb_,0,vt,96);device_.upload_buffer(ib_,0,ix,16);
    // POT and NPOT textures with deliberately padded source rows.
    for(unsigned y=0;y<64;++y)for(unsigned x=0;x<64;++x){
        bool check=((x/8)^(y/8))&1;auto p=tex+y*256+x*4;
        memory_.store<uint32_t>(p,check?0xc47730ff:0x28465fff);
    }
    tex_a_=device_.create_texture(64,64,TextureFormat::rgba8,tex,256);
    for(unsigned y=0;y<47;++y)for(unsigned x=0;x<61;++x){
        bool chk=((x/6)^(y/6))&1;auto p=tex+y*256+x*4;
        memory_.store<uint32_t>(p,chk?0x2ac5c7cc:0x233b91cc);
    }
    tex_b_=device_.create_texture(61,47,TextureFormat::rgba8,tex,256);
}
Frame GraphicsFixture::frame(float phase){
    device_.begin(0xff16101a);
    IndexedDraw a;a.vertex_buffer=vb_;a.index_buffer=ib_;a.count=4;
    a.index_format=IndexFormat::u32_be;a.primitive=Primitive::triangle_strip;
    a.state.address_u=Address::repeat;a.state.address_v=Address::repeat;
    a.state.filter=Filter::linear;a.texture=tex_a_;
    a.state.transform=identity;
    a.state.transform[0]=.52f;a.state.transform[5]=.73f;a.state.transform[12]=-.35f;
    a.state.transform[14]=.48f;a.state.transform[3]=.19f*std::sin(phase);
    device_.draw_indexed(a);
    a.texture=tex_b_;a.state.address_u=Address::clamp;a.state.address_v=Address::clamp;a.state.blend=Blend::alpha;a.state.depth_write=false;
    a.state.transform[0]=.52f;a.state.transform[5]=.65f;a.state.transform[12]=.35f;
    a.state.transform[14]=.24f;a.state.transform[3]=-.22f*std::cos(phase);
    device_.draw_indexed(a);
    return device_.finish();
}
}
