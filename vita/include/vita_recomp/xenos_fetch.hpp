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
TextureFetch texture_fetch(const GpuRing&,unsigned slot,bool allow_null=false);
TextureFetch scanout_fetch(const GpuRing&,uint32_t physical,uint32_t w,uint32_t h);
uint32_t xenos_tiled_offset(uint32_t x,uint32_t y,uint32_t pitch_blocks,uint32_t block_bytes);
uint32_t texture_extent(const TextureFetch&);
Texture read_texture(const GpuRing&,const TextureFetch&);
std::array<float,4> read_vertex_fetch_bytes(const uint8_t* data,const VertexFetch&,uint32_t index,
                                           uint32_t stride,int32_t offset,uint32_t format,uint32_t swizzle,
                                           uint8_t conversion=0,int8_t exponent=0);
std::array<float,4> read_vertex_fetch(const GpuRing&,const VertexFetch&,uint32_t index,
                                     uint32_t stride,int32_t offset,uint32_t format,uint32_t swizzle,
                                           uint8_t conversion=0,int8_t exponent=0);
}
