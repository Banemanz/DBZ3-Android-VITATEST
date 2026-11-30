#pragma once
#include <array>
#include <cstdint>
#include <vector>
#include <memory>
namespace vita_recomp::render {
constexpr uint32_t width=960,height=544,display_pitch=1024;
constexpr uint32_t max_vertices=65535,max_indices=196608,max_draws=1024;
constexpr uint32_t max_frame_textures=64,max_texture_bytes=8*1024*1024;
struct Vertex {float x,y,z;uint32_t rgba;float u,v;};
static_assert(sizeof(Vertex)==24);
using Matrix=std::array<float,16>;
constexpr Matrix identity={1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
enum class Material:uint8_t {color,texture};
enum class Blend:uint8_t {opaque,alpha,additive};
enum class Depth:uint8_t {never,less,equal,less_equal,greater,not_equal,greater_equal,always};
enum class Cull:uint8_t {none,clockwise,counterclockwise};
enum class Filter:uint8_t {point,linear};
enum class Address:uint8_t {clamp,repeat};
struct Draw {
    uint32_t first,count;
    Material material;Blend blend;bool depth_write;
    uint16_t texture_slot=0; // 0: legacy inline texture; 1+: immutable snapshots
    Depth depth=Depth::less_equal;Cull cull=Cull::none;Filter filter=Filter::point;
    Address address_u=Address::clamp,address_v=Address::clamp;
    std::array<float,4> tint{1,1,1,1};
    bool tinted=false;
    Matrix transform=identity; // row-vector: [x y z 1] * matrix, depth [0,w]
};
struct Texture {uint32_t width=0,height=0;std::vector<uint32_t> rgba;};
struct Frame {
    std::vector<Vertex> vertices;
    std::vector<uint16_t> indices;
    std::vector<Draw> draws;
    Texture texture;
    std::vector<std::shared_ptr<const Texture>> textures;
};
uint32_t texture_pitch(uint32_t width);
size_t texture_storage(const Texture&);
const Texture& texture_for(const Frame&,uint16_t slot);
void validate_draw(const Draw&);
void validate(const Frame&);
// A deterministic independently drawn reference; not an Xenos shader emulator.
Frame test_scene(float phase=0);
Frame status_frame(const uint32_t* pixels,uint32_t pitch);
std::vector<uint32_t> reference_draw(const Frame&,uint32_t w=width,uint32_t h=height);
#ifdef __vita__
class GxmBackend {
public:
    explicit GxmBackend(void* restore_framebuffer);
    ~GxmBackend();
    GxmBackend(const GxmBackend&)=delete;
    GxmBackend& operator=(const GxmBackend&)=delete;
    void draw(const Frame&);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
void show_gxm_scene(void* restore_framebuffer);
#endif
}
