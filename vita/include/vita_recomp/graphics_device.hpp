#pragma once
#include "render_core.hpp"
#include "guest_memory.hpp"
#include <map>
#include <tuple>

namespace vita_recomp::render {
// Adapter boundary for a future graphics API front end. All addresses are
// guest tokens. Resource handles are private to this device, not Xbox ABI.
enum class BufferKind:uint8_t {vertex,index};
enum class TextureFormat:uint8_t {rgba8,bgra8,argb8,rgb565_be,r8,rg8,rgba1555,rgba4444,rgb10a2,bc1,bc2,bc3,d24s8};
constexpr uint32_t texture_unit(TextureFormat f){
    switch(f){
        case TextureFormat::r8:return 1;
        case TextureFormat::rg8:case TextureFormat::rgba1555:case TextureFormat::rgba4444:
        case TextureFormat::rgb565_be:return 2;
        case TextureFormat::bc1:return 8;
        case TextureFormat::bc2:case TextureFormat::bc3:return 16;
        default:return 4;
    }
}
enum class IndexFormat:uint8_t {u16_be,u32_be};
enum class Primitive:uint8_t {triangles,triangle_strip,triangle_fan};
enum class ColorFormat:uint8_t {rgba_bytes,argb_bytes};
struct Layout {
    uint16_t stride=24,position=0,color=12,uv=16;
    ColorFormat color_format=ColorFormat::rgba_bytes;
    static constexpr uint16_t absent=0xffff;
};
struct IndexedDraw {
    uint32_t vertex_buffer=0,index_buffer=0,texture=0,vertex_offset=0,index_offset=0,count=0;
    int32_t base_vertex=0;
    Layout layout{};
    IndexFormat index_format=IndexFormat::u16_be;
    Primitive primitive=Primitive::triangles;
    Draw state{0,0,Material::color,Blend::opaque,true};
};
Texture decode_texture_linear(const uint8_t* data,size_t bytes,uint32_t width,uint32_t height,
                              TextureFormat,uint32_t row_pitch=0);
Texture decode_texture(const GuestMemory&,uint32_t address,uint32_t width,uint32_t height,
                       TextureFormat,uint32_t row_pitch=0);
class GraphicsDevice {
public:
    static constexpr size_t default_budget=24*1024*1024,max_resources=1024;
    explicit GraphicsDevice(GuestMemory& m,size_t budget=default_budget):memory_(m),budget_(budget){}
    uint32_t create_buffer(BufferKind,uint32_t bytes);
    void upload_buffer(uint32_t handle,uint32_t offset,uint32_t address,uint32_t bytes);
    uint32_t create_texture(uint32_t w,uint32_t h,TextureFormat,uint32_t address,uint32_t row_pitch=0);
    void upload_texture(uint32_t handle,TextureFormat,uint32_t address,uint32_t row_pitch=0);
    void release(uint32_t handle);
    void begin(uint32_t clear_rgba=0xff000000);
    void draw_indexed(const IndexedDraw&);
    Frame finish();
    void discard() noexcept;
    size_t resource_bytes() const noexcept{return used_;}
    size_t resource_count() const noexcept{return buffers_.size()+textures_.size();}
private:
    struct Buffer {BufferKind kind;uint64_t revision;std::vector<uint8_t> bytes;};
    using Key=std::tuple<uint32_t,uint64_t,uint32_t,uint32_t,uint32_t,uint16_t,uint16_t,uint16_t,uint16_t,ColorFormat>;
    GuestMemory& memory_;
    size_t budget_,used_=0,frame_texture_bytes_=0;
    uint32_t next_=1;
    std::map<uint32_t,Buffer> buffers_;
    std::map<uint32_t,std::shared_ptr<const Texture>> textures_;
    std::map<Key,uint16_t> geometry_;
    Frame frame_;
    bool recording_=false;
    uint32_t handle() const;
    Buffer& buffer(uint32_t,BufferKind);
    void require_budget(size_t add)const;
};
// Original synthetic workload uses only the real resource/draw interface.
class GraphicsFixture {
public:
    GraphicsFixture();
    Frame frame(float phase);
private:
    GuestMemory memory_;
    GraphicsDevice device_;
    uint32_t vb_=0,ib_=0,tex_a_=0,tex_b_=0;
};
}
