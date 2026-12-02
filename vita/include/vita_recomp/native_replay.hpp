#pragma once
#include "native_graph.hpp"
#include "native_lower.hpp"
#include <cstring>
#include <algorithm>
#include <type_traits>
#include <functional>
namespace vita_recomp::render {
// A small bounded CPU-only content interner. Re-created RGBA snapshots
// can describe identical immutable inputs; compare every byte before
// canonicalizing. Never read a deferred/GPU-only image or rely on a hash.
// The renderer excludes compact/driver-backed source representations.
class CpuPassInterner {
    using Image=std::shared_ptr<const Texture>;
    std::vector<Image> entries_;
    size_t bytes_=0;
    size_t hits_=0;
    std::function<bool(const Image&)> eligible_;
    static constexpr size_t budget=2u*1024*1024,limit=4;
public:
    explicit CpuPassInterner(std::function<bool(const Image&)> eligible={}):eligible_(std::move(eligible)){}
    Image canonical(const Image& t){
        if(!t||t->deferred||t->depth24||!t->width||!t->height||
           uint64_t(t->width)*t->height!=t->rgba.size()||t->rgba.size()>budget/4||
           (eligible_&&!eligible_(t)))return t;
        const size_t bytes=t->rgba.size()*4;
        auto it=std::find_if(entries_.begin(),entries_.end(),[&](const Image& a){
            return a==t||(a->width==t->width&&a->height==t->height&&a->depth_swizzle==t->depth_swizzle&&
                a->rgba.size()==t->rgba.size()&&a->rgba.front()==t->rgba.front()&&a->rgba.back()==t->rgba.back()&&
                std::memcmp(a->rgba.data(),t->rgba.data(),bytes)==0);
        });
        if(it!=entries_.end()){
            auto hit=*it;if(hit!=t)++hits_;
            if(it+1!=entries_.end())std::rotate(it,it+1,entries_.end());
            return hit;
        }
        while(!entries_.empty()&&(entries_.size()>=limit||bytes_+bytes>budget)){
            bytes_-=entries_.front()->rgba.size()*4;entries_.erase(entries_.begin());
        }
        entries_.push_back(t);bytes_+=bytes;return t;
    }
    size_t hits()const noexcept{return hits_;}
    size_t bytes()const noexcept{return bytes_;}
    void clear()noexcept{entries_.clear();bytes_=0;}
};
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
    // A view is an exact deterministic transform of an immutable source.
    // Distinct wrappers may describe the same physical grid or channel map.
    // Keep the root weak, and encode every mapping/dimension explicitly;
    // never hash/sparsely inspect pixels or equate unrelated generations.
    void texture(const std::shared_ptr<const Texture>& t,unsigned depth=0,CpuPassInterner* interner=nullptr){
        if(!t){append(uint8_t(0));textures.emplace_back(t);return;}
        append(t->width);append(t->height);append(t->depth24);append(t->depth_swizzle);
        if(depth<8&&!t->depth24&&t->deferred){
            auto src=t->deferred->view_source();
            const auto& view=t->deferred->physical_view();
            const auto sw=t->deferred->view_swizzle();
            bool valid=bool(src)&&!src->depth24&&src!=t;
            if(valid&&view){
                valid=view->source_x<=1&&view->source_y<=1&&view->dest_x<=1&&view->dest_y<=1&&
                    (uint64_t(t->width)<<view->dest_x)<=(uint64_t(src->width)<<view->source_x)&&
                    (uint64_t(t->height)<<view->dest_y)<=(uint64_t(src->height)<<view->source_y)&&sw==0x688;
                if(valid){
                    append(uint8_t(2));append(view->source_x);append(view->source_y);append(view->dest_x);
                    append(view->dest_y);append(view->all_samples);texture(src,depth+1,interner);return;
                }
            }
            if(valid&&t->deferred->point_scale()&&!view&&sw==0x688){
                append(uint8_t(4));texture(src,depth+1,interner);return;
            }
            if(valid&&!view&&src->width==t->width&&src->height==t->height&&sw!=0x688){
                for(unsigned i=0;i<4;++i)valid&=((sw>>(3*i))&7)<=5;
                if(valid){append(uint8_t(3));append(sw);texture(src,depth+1,interner);return;}
            }
        }
        append(uint8_t(1));textures.emplace_back(interner?interner->canonical(t):t);
    }
    bool operator==(const NativePassKey& b)const{
        if(bytes!=b.bytes||textures.size()!=b.textures.size())return false;
        for(size_t i=0;i<textures.size();++i){
            auto a=textures[i].lock(),c=b.textures[i].lock();
            if(!a||a!=c)return false;
        }
        return true;
    }
};
// Admission remembers descriptors without pinning color storage. A single
// transient movie input must not trigger copy-on-write of the next frame.
// Bound the history to four exact live candidates (including alternating).
class NativePassHistory {
    std::vector<NativePassKey> recent_;
public:
    bool observe(const NativePassKey& key){
        auto i=std::find(recent_.begin(),recent_.end(),key);
        if(i!=recent_.end()){
            if(i+1!=recent_.end())std::rotate(i,i+1,recent_.end());
            return true;
        }
        if(recent_.size()==4)recent_.erase(recent_.begin());
        recent_.push_back(key);return false;
    }
    void clear()noexcept{recent_.clear();}
};
inline NativePassKey graph_replay_key(const NativeGraphPacket& p,CpuPassInterner* interner=nullptr){
    NativePassKey key;
    key.append(p.width);key.append(p.height);key.append(p.varying_pairs);
    key.append(p.perspective);key.append(p.temp_pairs);key.append(p.uniform_reads);key.append(p.dependent_reads);
    key.vector(p.vs);key.vector(p.ps);key.vector(p.constants);
    for(const auto& v:p.vertices){key.append(v.position);key.append(v.uv);}
    key.append(p.viewport.xs);key.append(p.viewport.xo);key.append(p.viewport.ys);
    key.append(p.viewport.yo);key.append(p.viewport.zs);key.append(p.viewport.zo);
    key.append(p.reads.size());
    for(const auto& r:p.reads){key.texture(r.binding(),0,interner);key.append(r.shader_swizzle);key.append(r.filter);key.append(r.u);key.append(r.v);}
    return key;
}
// Fixed material pass may depend on a known uniform seed, but never on an
// unknown prior color or on depth/stencil. Compact indexed geometry only.
inline std::optional<NativePassKey> fixed_replay_key(const Frame& f,uint32_t w,uint32_t h,
        std::optional<uint32_t> uniform_seed,std::shared_ptr<const Texture> restore_seed={},CpuPassInterner* interner=nullptr){
    if(f.draws.empty()||f.draws.size()>8||
       (!uniform_seed&&!restore_seed&&!native_color_independent(f,w,h))||
       (restore_seed&&(uniform_seed||restore_seed->depth24||restore_seed->width!=w||restore_seed->height!=h)))return {};
    size_t referenced=0;
    for(const auto& d:f.draws){
        if(uint64_t(d.first)+d.count>f.indices.size()||d.count>192-referenced)return {};
        referenced+=d.count;
    }
    NativePassKey k;
    k.append(w);k.append(h);k.append(bool(uniform_seed));k.append(uniform_seed.value_or(0));
    k.append(bool(restore_seed));if(restore_seed)k.texture(restore_seed,0,interner);
    k.append(f.draws.size());
    auto stencil=[&](const StencilFace& s){
        k.append(s.test);k.append(s.fail);k.append(s.depth_fail);k.append(s.pass);
        k.append(s.reference);k.append(s.compare_mask);k.append(s.write_mask);
    };
    auto texture=[&](uint16_t slot){
        if(!slot||slot>f.textures.size()||!f.textures[slot-1])return false;
        k.texture(f.textures[slot-1],0,interner);return true;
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
