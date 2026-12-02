#pragma once
#include "native_graph.hpp"
#include "native_lower.hpp"
#include <cstring>
#include <type_traits>
namespace vita_recomp::render {
// A pass key is an exact immutable input descriptor, not a raster
// fingerprint or a sampled framebuffer comparison. Texture ownership is
// weak: expired or changed generations are misses, even with equal IDs.
struct NativePassKey {
    std::vector<uint8_t> bytes;
    std::vector<std::weak_ptr<const Texture>> textures;
    template<class T> void append(const T& value){
        static_assert(std::is_trivially_copyable_v<T>);
        auto p=reinterpret_cast<const uint8_t*>(&value);
        bytes.insert(bytes.end(),p,p+sizeof(T));
    }
    template<class T> void vector(const std::vector<T>& v){
        append(v.size());
        if(!v.empty()){
            static_assert(std::is_trivially_copyable_v<T>);
            auto p=reinterpret_cast<const uint8_t*>(v.data());
            bytes.insert(bytes.end(),p,p+v.size()*sizeof(T));
        }
    }
    void texture(const std::shared_ptr<const Texture>& t){textures.emplace_back(t);}
    bool operator==(const NativePassKey& b)const{
        if(bytes!=b.bytes||textures.size()!=b.textures.size())return false;
        for(size_t i=0;i<textures.size();++i){
            auto a=textures[i].lock(),c=b.textures[i].lock();
            if(!a||a!=c)return false;
        }
        return true;
    }
};
inline NativePassKey graph_replay_key(const NativeGraphPacket& p){
    NativePassKey key;
    key.append(p.width);key.append(p.height);key.append(p.varying_pairs);
    key.append(p.perspective);key.append(p.temp_pairs);key.append(p.uniform_reads);key.append(p.dependent_reads);
    key.vector(p.vs);key.vector(p.ps);key.vector(p.constants);
    for(const auto& v:p.vertices){key.append(v.position);key.append(v.uv);}
    key.append(p.viewport.xs);key.append(p.viewport.xo);key.append(p.viewport.ys);
    key.append(p.viewport.yo);key.append(p.viewport.zs);key.append(p.viewport.zo);
    key.append(p.reads.size());
    for(const auto& r:p.reads){key.texture(r.texture);key.append(r.filter);key.append(r.u);key.append(r.v);}
    return key;
}
// Fixed material pass may depend on a known uniform seed, but never on an
// unknown prior color or on depth/stencil. Compact indexed geometry only.
inline std::optional<NativePassKey> fixed_replay_key(const Frame& f,uint32_t w,uint32_t h,
        std::optional<uint32_t> uniform_seed){
    if(f.draws.empty()||f.draws.size()>8||
       (!uniform_seed&&!native_color_independent(f,w,h)))return {};
    size_t referenced=0;
    for(const auto& d:f.draws){
        if(uint64_t(d.first)+d.count>f.indices.size()||d.count>192-referenced)return {};
        referenced+=d.count;
    }
    NativePassKey k;
    k.append(w);k.append(h);k.append(bool(uniform_seed));k.append(uniform_seed.value_or(0));
    k.append(f.draws.size());
    auto stencil=[&](const StencilFace& s){
        k.append(s.test);k.append(s.fail);k.append(s.depth_fail);k.append(s.pass);
        k.append(s.reference);k.append(s.compare_mask);k.append(s.write_mask);
    };
    auto texture=[&](uint16_t slot){
        if(!slot||slot>f.textures.size()||!f.textures[slot-1])return false;
        k.texture(f.textures[slot-1]);return true;
    };
    for(const auto& d:f.draws){
        if(d.programmable||native_needs_depth(d))return {};
        // Unreferenced geometry and absolute index offsets are not inputs
        // to this pass. Key the ordered indexed vertex values instead.
        k.append(d.count);
        for(uint32_t i=0;i<d.count;++i){
            const auto vertex=f.indices[d.first+i];
            if(vertex>=f.vertices.size())return {};
            const auto& v=f.vertices[vertex];
            k.append(v.x);k.append(v.y);k.append(v.z);k.append(v.w);k.append(v.rgba);
            k.append(v.u);k.append(v.v);k.append(v.float_rgba);k.append(v.aux_uv);
        }
        k.append(d.material);k.append(d.blend);k.append(d.depth_write);
        k.append(d.depth);k.append(d.cull);k.append(d.filter);k.append(d.address_u);k.append(d.address_v);
        k.append(d.tint);k.append(d.tinted);k.append(d.transform);
        k.append(bool(d.viewport));
        if(d.viewport){const auto& v=*d.viewport;k.append(v.xs);k.append(v.xo);k.append(v.ys);k.append(v.yo);k.append(v.zs);k.append(v.zo);}
        k.append(bool(d.scissor));
        if(d.scissor){const auto& r=*d.scissor;k.append(r.left);k.append(r.top);k.append(r.right);k.append(r.bottom);}
        k.append(effective_blend_word(d));stencil(d.stencil_front);stencil(d.stencil_back);
        k.append(d.color_mask);k.append(bool(d.alpha_test));k.append(d.alpha_test.value_or(Depth::always));
        k.append(d.alpha_ref);k.append(d.clip_position);k.append(d.texture_bias);k.append(d.affine_texture);
        k.append(d.float_color);k.append(d.depth_clamp);k.append(d.texture_combine);
        k.append(d.second_filter);k.append(d.second_u);k.append(d.second_v);
        k.append(d.third_filter);k.append(d.third_u);k.append(d.third_v);k.append(d.texture_poly);
        if(d.material==Material::texture){
            if(!texture(d.texture_slot))return {};
            if(d.texture_combine!=TextureCombine::none&&!texture(d.second_texture_slot))return {};
            if(d.texture_combine==TextureCombine::triple_poly&&!texture(d.third_texture_slot))return {};
        }
    }
    return k;
}
}
