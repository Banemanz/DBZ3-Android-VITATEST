#pragma once
#include "gpu_ring.hpp"
#include "graphics_device.hpp"
namespace vita_recomp::render {
struct VertexFetch {
    uint32_t physical=0,bytes=0,endian=0;
};
VertexFetch vertex_fetch(const GpuRing&,unsigned slot);
struct TextureFetch {
    uint32_t physical=0,width=0,height=0,pitch=0,endian=0,swizzle=0;
    TextureFormat format=TextureFormat::rgba8;
    bool tiled=false;
    // Base level may be stored at a nonzero offset in the packed mip tail.
    bool packed=false,force_bc_alpha=false;
    bool unbound=false; // ReXGlue-compatible transparent null resource, never guest memory
    Address address_u=Address::clamp,address_v=Address::clamp;
    Filter filter=Filter::point;
    std::optional<Filter> min_filter{};
    uint32_t border=0;
};
// Exact image view of a full RGBA8 resolve. Only complete 32x32 macro
// tiles are eligible; padding, partial rectangles and other swizzles
// require the ordinary guest byte projection. Sampler state is separate.
inline uint64_t resolve_projection_shape(const TextureFetch& f)noexcept{
    if(f.unbound||!f.tiled||f.format!=TextureFormat::rgba8||!f.width||!f.height||
       f.width%32||f.height%32||f.pitch!=f.width||f.width>max_surface_dimension||
       f.height>max_surface_dimension||f.endian>3)return 0;
    return 0x52534c5600000000ull|(uint64_t(f.width)<<20)|(uint64_t(f.height)<<8);
}
inline uint64_t resolve_projection_key(const TextureFetch& f)noexcept{
    const auto shape=resolve_projection_shape(f);
    if(!shape||(f.swizzle!=0x688&&f.swizzle!=0x60a))return 0;
    return shape|(uint64_t(f.endian)<<1)|uint64_t(f.swizzle==0x60a);
}
// Four output lane selectors (0..3, constant zero, constant one).
// Compose inverse fetch byte order with resolve byte order and RB swap.
inline uint16_t resolve_projection_swizzle(uint64_t key,const TextureFetch& f)noexcept{
    constexpr unsigned lanes[]={0,1,3,2};
    unsigned endian=lanes[(key>>1)&3]^lanes[f.endian];
    uint16_t result=0;
    for(unsigned c=0;c<4;++c){
        unsigned lane=(f.swizzle>>(3*c))&7;
        if(lane<4){
            lane^=endian;
            if((key&1)&&!(lane&1))lane^=2;
        }
        result|=uint16_t(lane<<(3*c));
    }
    return result;
}
TextureFetch texture_fetch(const GpuRing&,unsigned slot,bool allow_null=false);
TextureFetch scanout_fetch(const GpuRing&,uint32_t physical,uint32_t w,uint32_t h);
uint32_t xenos_tiled_offset(uint32_t x,uint32_t y,uint32_t pitch_blocks,uint32_t block_bytes);
uint32_t texture_extent(const TextureFetch&);
// Compare only bytes actually sampled by this base-level layout; padding is not texture content.
bool texture_bytes_equal(const TextureFetch&,const uint8_t*,const uint8_t*,size_t extent);
// Linear RGBA8 representations can use the immutable decoded image itself
// as the exact cache key, eliminating the duplicate guest-byte snapshot.
bool linear_rgba_cacheable(const TextureFetch&) noexcept;
bool linear_rgba_matches(const TextureFetch&,const uint8_t*,size_t extent,const Texture&);
// R8/RG8 snapshots reuse either the packed immutable payload or its
// exact expanded pixels. Neither representation needs a second raw copy.
// The image MUST be an immutable result of decoding this same descriptor;
// representative output lanes are sufficient only under that provenance.
bool linear_plane_cacheable(const TextureFetch&) noexcept;
bool linear_plane_matches(const TextureFetch&,const uint8_t*,size_t extent,const Texture&);
// Texture ingestion profiles represent only exact, directly sampleable GXM
// layouts. A renderer certifies each profile independently before guest use.
enum class CompactProfile:uint8_t {
    r000,r111,rrrr,rrr0,rrr1,zero_r,one_r,
    rg00,rrrg,gggr,rgrg,gr00,rg01,
    bc1,bc1_opaque,bc2,bc2_opaque,bc3,bc3_opaque,count
};
struct CompactTexture {
    CompactProfile profile;
    TextureFormat format;
    uint32_t width,height,pitch;
    uint16_t swizzle;
    bool force_alpha;
    RenderBuffer<uint8_t> bytes;
};
std::optional<CompactProfile> compact_profile(const TextureFetch&) noexcept;
void certify_compact_profiles(uint32_t mask) noexcept;
uint32_t certified_compact_profiles() noexcept;
std::shared_ptr<const Texture> make_compact_texture(std::shared_ptr<const CompactTexture>);
std::shared_ptr<const CompactTexture> compact_texture(const Texture&) noexcept;
std::shared_ptr<const Texture> read_texture_for_gpu(const GpuRing&,const TextureFetch&);
Texture read_texture(const GpuRing&,const TextureFetch&);
struct VertexFetchSpan {uint32_t offset=0,bytes=0;};
std::array<float,4> read_vertex_fetch_bytes(const uint8_t* data,const VertexFetch&,uint32_t index,
                                           uint32_t stride,int32_t offset,uint32_t format,uint32_t swizzle,
                                           uint8_t conversion=0,int8_t exponent=0,VertexFetchSpan* observed=nullptr);
std::array<float,4> read_vertex_fetch(const GpuRing&,const VertexFetch&,uint32_t index,
                                     uint32_t stride,int32_t offset,uint32_t format,uint32_t swizzle,
                                           uint8_t conversion=0,int8_t exponent=0);
}
