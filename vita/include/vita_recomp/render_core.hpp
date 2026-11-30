#pragma once
#include <cstdint>
#include <vector>
#include <memory>
namespace vita_recomp::render {
constexpr uint32_t width=960,height=544,display_pitch=1024;
constexpr uint32_t max_vertices=65535,max_indices=196608;
struct Vertex {float x,y,z;uint32_t rgba;float u,v;};
static_assert(sizeof(Vertex)==24);
enum class Material:uint8_t {color,texture};
enum class Blend:uint8_t {opaque,alpha};
struct Draw {uint32_t first,count;Material material;Blend blend;bool depth_write;};
struct Texture {uint32_t width=0,height=0;std::vector<uint32_t> rgba;};
struct Frame {
    std::vector<Vertex> vertices;
    std::vector<uint16_t> indices;
    std::vector<Draw> draws;
    Texture texture;
};
// Canonical clip-space packet (z in [0,1], top-left texture origin).
// Strict input validation rather than trusting a guest GPU address.
void validate(const Frame&);
// Original procedural geometry with depth, indexed texture and alpha passes.
Frame test_scene(float phase=0);
// Present software-generated status pixels through the same native GPU path.
Frame status_frame(const uint32_t* pixels,uint32_t pitch);
// Reference implementation used to verify packet semantics on Linux.
// It is NOT a Xenos shader emulator or the Vita renderer.
std::vector<uint32_t> reference_draw(const Frame&,uint32_t w=width,uint32_t h=height);
#ifdef __vita__
// Reusable native backend for a future graphics API translator. The setup
// screen must be valid borrowed display storage restored before CDRAM release.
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
