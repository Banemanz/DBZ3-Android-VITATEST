#pragma once
#include "vita_recomp/render_core.hpp"
#include "vita_recomp/xenos_fetch.hpp"
namespace vita_recomp::render {
// CPU-readable immutable logical texture, without expanding projected
// colors or packed movie planes. Build coordinate tables once per input.
struct CompactReadView {
    const Texture* logical=nullptr;
    std::shared_ptr<const Texture> owner;
    std::shared_ptr<const CompactTexture> packed;
    const uint32_t* words=nullptr;
    uint32_t stride=0;
    uint16_t swizzle=0x688;
    std::vector<uint16_t> xs,ys;
    std::array<uint32_t,256> first{},second{};
    uint32_t constant=0;
    bool dual=false;
    uint32_t word(unsigned x,unsigned y)const noexcept {
        if(!xs.empty()){x=xs[x];y=ys[y];}
        if(packed){
            const auto* p=packed->bytes.data()+size_t(y)*packed->pitch+x*(dual?2:1);
            return first[p[0]]|(dual?second[p[1]]:0)|constant;
        }
        const auto v=words[size_t(y)*stride+x];
        return swizzle==0x688?v:swizzle_rgba8(v,swizzle);
    }
    bool build(const Texture& t){
        logical=&t;
        if(t.depth24||!bounded_surface(t.width,t.height)||t.pixel_count()!=size_t(t.width)*t.height)return false;
        const Texture* root=&t;
        auto maps=[&]{if(xs.empty()){xs.resize(t.width);ys.resize(t.height);
            for(unsigned i=0;i<t.width;++i)xs[i]=uint16_t(i);
            for(unsigned i=0;i<t.height;++i)ys[i]=uint16_t(i);}};
        auto compose=[&](uint16_t inner){
            uint16_t result=0;
            for(unsigned c=0;c<4;++c){unsigned k=(swizzle>>(3*c))&7;
                if(k<4)k=(inner>>(3*k))&7;
                if(k>5)return false;
                result|=uint16_t(k<<(3*c));}
            swizzle=result;return true;
        };
        for(unsigned level=0;!root->cpu_resident()&&level<24;++level){
            const auto& d=root->deferred;if(!d)return false;
            auto parent=d->view_source();if(!parent)break;
            if(parent->depth24||!bounded_surface(parent->width,parent->height)||parent->pixel_count()!=size_t(parent->width)*parent->height)return false;
            if(auto g=d->physical_view()){
                if(g->source_x>1||g->source_y>1||g->dest_x>1||g->dest_y>1||d->view_swizzle()!=0x688||
                   ((uint64_t(root->width-1)<<g->dest_x)>>g->source_x)>=parent->width||
                   ((uint64_t(root->height-1)<<g->dest_y)>>g->source_y)>=parent->height)return false;
                maps();for(auto& x:xs)x=uint16_t((unsigned(x)<<g->dest_x)>>g->source_x);
                for(auto& y:ys)y=uint16_t((unsigned(y)<<g->dest_y)>>g->source_y);
            }else if(d->point_scale()){
                if(d->view_swizzle()!=0x688)return false;
                maps();for(auto& x:xs)x=uint16_t((uint64_t(2*x+1)*parent->width)/(2*root->width));
                for(auto& y:ys)y=uint16_t((uint64_t(2*y+1)*parent->height)/(2*root->height));
            }else{
                if(parent->width!=root->width||parent->height!=root->height||!compose(d->view_swizzle()))return false;
            }
            owner=std::move(parent);root=owner.get();
        }
        stride=root->width;
        if(root->cpu_resident()){words=root->pixels().data();return words!=nullptr;}
        auto input=compact_texture(*root);
        if(!input)return false; // Unknown or GPU-authored: never trigger a fence.
        if((input->format==TextureFormat::r8||input->format==TextureFormat::rg8)&&!input->force_alpha){
            dual=input->format==TextureFormat::rg8;
            const size_t row=size_t(root->width)*(dual?2:1);
            if(input->width!=root->width||input->height!=root->height||input->pitch<row||
               uint64_t(input->pitch)*(root->height-1)+row>input->bytes.size()||!compose(input->swizzle))return false;
            for(unsigned c=0;c<4;++c){const unsigned lane=(swizzle>>(3*c))&7;
                if(lane==5)constant|=255u<<(8*c);
                else if(lane<4)for(unsigned n=0;n<256;++n)
                    (dual&&lane!=0?second:first)[n]|=n<<(8*c);
            }
            packed=std::move(input);return true;
        }
        // Known CPU-only compressed resource: bounded one-time decode.
        if(root->pixel_count()>256*256)return false;
        words=root->pixels().data();return words!=nullptr;
    }
};
struct CompactReads {
    std::vector<CompactReadView> views;
    const CompactReadView* find(const Texture* t)const noexcept{
        for(const auto& v:views)if(v.logical==t)return &v;
        return nullptr;
    }
    bool add(const Texture& t){if(find(&t))return true;CompactReadView v;
        if(!v.build(t))return false;
        views.push_back(std::move(v));return true;}
};
}
