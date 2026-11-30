#include "vita_recomp/native_lower.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace vita_recomp::render {
namespace {
enum class Kind:uint8_t { invalid,constant,varying,sample };
struct Lane {
    Kind kind=Kind::invalid;
    uint8_t reg=0,component=0;
    float scale=1,bias=0;
    bool operator==(const Lane& b)const noexcept{
        return kind==b.kind&&reg==b.reg&&component==b.component&&scale==b.scale&&bias==b.bias;
    }
};
using Vec=std::array<Lane,4>;
Lane number(float f){
    return std::isfinite(f)?Lane{Kind::constant,0,0,0,std::fpclassify(f)==FP_SUBNORMAL?0.f:f}:Lane{};
}
Lane affine(Lane a,float s,float b){
    if(a.kind==Kind::invalid)return {};
    a.scale*=s;a.bias=a.bias*s+b;
    if(!std::isfinite(a.scale)||!std::isfinite(a.bias))return {};
    if(a.kind==Kind::constant||!a.scale)return number(a.bias);
    return a;
}
Lane add(Lane a,Lane b){
    if(a.kind==Kind::constant)return affine(b,1,a.bias);
    if(b.kind==Kind::constant)return affine(a,1,b.bias);
    return {};
}
Lane mul(Lane a,Lane b){
    if(a.kind==Kind::constant)return affine(b,a.bias,0);
    if(b.kind==Kind::constant)return affine(a,b.bias,0);
    return {};
}
Lane clamp(Lane a){
    if(a.kind==Kind::constant)return number(std::clamp(a.bias,0.f,1.f));
    if(a.kind==Kind::sample&&std::min(a.bias,a.scale+a.bias)>=0&&
       std::max(a.bias,a.scale+a.bias)<=1)return a;
    return {};
}
float value(const Lane& a,const ShaderVertex& v){
    if(a.kind==Kind::constant)return a.bias;
    return a.scale*v.varying[a.reg][a.component]+a.bias;
}
bool unit(float f){return std::isfinite(f)&&f>=0&&f<=1;}
uint32_t color_word(const ShaderVec& v){
    uint32_t word=0;
    for(unsigned i=0;i<4;++i)word|=uint32_t(std::clamp(v[i],0.f,1.f)*255.f+.5f)<<(8*i);
    return word;
}
bool alpha_pass(Depth d,float a,float b){
    switch(d){case Depth::never:return false;case Depth::less:return a<b;case Depth::equal:return a==b;
        case Depth::less_equal:return a<=b;case Depth::greater:return a>b;case Depth::not_equal:return a!=b;
        case Depth::greater_equal:return a>=b;case Depth::always:return true;}
    return false;
}
struct PixelPlan {
    Vec color{};
    uint8_t mask=0;
    int sampler=-1;
    Lane u,v;
    Filter filter=Filter::point;
};
// Symbolic execution follows the same paired ALU / fetch semantics as
// execute_program, but represents only provably affine channels. An
// unsupported operation is harmless only on a dead destination.
std::optional<PixelPlan> pixel_plan(const ProgrammableDraw& p){
    PixelPlan out;
    if(!p.pixel){out.color.fill(number(1));out.mask=15;return out;}
    const auto& ps=*p.pixel;
    if(ps.may_discard)return {};
    if(!(ps.input_read_mask&p.varying_mask)&&!ps.texture_mask){
        auto r=execute_program(ps,ShaderBindings{&p.uniforms});
        if(r.discarded)return {};
        for(unsigned j=0;j<4;++j)out.color[j]=number(r.color[j]);
        out.mask=r.color_mask;return out;
    }
    std::array<Vec,64> r;
    for(auto& v:r)v.fill(number(0));
    for(unsigned j=0;j<16;++j)if(p.varying_mask&(1u<<j))
        for(unsigned k=0;k<4;++k){
            const float n=p.vertices.front().varying[j][k];
            bool uniform=std::all_of(p.vertices.begin(),p.vertices.end(),[&](const auto& v){return v.varying[j][k]==n;});
            r[j][k]=uniform?number(n):Lane{Kind::varying,uint8_t(j),uint8_t(k),1,0};
        }
    Lane previous=number(0);
    for(const auto& clause:ps.clauses){
        unsigned kind=clause.kind&3;bool cond=(clause.kind&4)!=0;
        if(kind==2)return {};
        if(kind==1&&bool((p.uniforms.booleans[clause.condition>>5]>>(clause.condition&31))&1)!=cond)continue;
        for(unsigned ni=0;ni<clause.count;++ni){
            const auto& i=ps.ops[clause.first+ni];
            if(i.fetch){
                if((i.a&31)!=1||i.b>>31||out.sampler>=0)return {};
                out.sampler=(i.a>>20)&31;const auto& s=p.samplers[out.sampler];
                if(!s.texture||s.texture->depth24||s.u>Address::mirror_once||s.v>Address::mirror_once)return {};
                auto mf=(i.b>>12)&3,nf=(i.b>>14)&3;
                if(mf==2||nf==2)return {};
                const auto mag=mf==3?s.filter:Filter(mf),min=nf==3?s.min_filter.value_or(s.filter):Filter(nf);
                // Same base-level approximation as the reference sampler.
                out.filter=(mag==Filter::linear||min==Filter::linear)?Filter::linear:Filter::point;
                const auto& c=r[(i.a>>5)&63];
                out.u=c[(i.a>>26)&3];out.v=c[(i.a>>28)&3];
                if(out.u.kind==Kind::sample||out.v.kind==Kind::sample||
                   out.u.kind==Kind::invalid||out.v.kind==Kind::invalid)return {};
                auto offset=[](uint32_t a){int x=int(a&31);return float(x-(x&16?32:0))*.5f;};
                const bool unnormalized=i.a&(1u<<25);
                out.u=affine(out.u,unnormalized?1.f/s.texture->width:1.f,offset(i.c>>16)/s.texture->width);
                out.v=affine(out.v,unnormalized?1.f/s.texture->height:1.f,offset(i.c>>21)/s.texture->height);
                auto& dst=r[(i.a>>12)&63];
                for(unsigned j=0;j<4;++j){
                    unsigned sw=(i.b>>(3*j))&7;
                    if(sw<4)dst[j]={Kind::sample,0,uint8_t(sw),1,0};
                    else if(sw<6)dst[j]=number(float(sw-4));
                    else if(sw!=7)return {};
                }
                continue;
            }
            if(i.b&(1u<<28))return {};
            unsigned vop=(i.c>>24)&31,sop=i.a>>26,vm=(i.a>>16)&15,sm=(i.a>>20)&15;
            // These operations mutate predicate or relative address;
            // never reason over unknown control flow or side effects.
            if((vop>=20&&vop<=27)||vop==29||(sop>=23&&sop<=24)||(sop>=27&&sop<=39))return {};
            bool ex=i.a&0x8000;
            unsigned mv=ex?vm&~sm:vm,ms=ex?sm&~vm:sm;
            auto src=[&](unsigned n,unsigned lane)->Lane{
                unsigned raw=(i.c>>(16-8*n))&255,sw=(i.b>>(16-8*n))&255;
                unsigned k=(lane+(sw>>(2*lane)))&3;
                bool temp=(i.c>>(31-n))&1;
                Lane a=temp?r[raw&63][k]:number(p.uniforms.values[raw][k]);
                // No address-writing instruction has been accepted, so
                // relative constants have zero address offset.
                if(temp?(raw&128):(i.a&128)){
                    if(a.kind==Kind::constant)a=number(std::abs(a.bias));
                    else if(a.kind!=Kind::sample||a.scale<0||a.bias<0)a={};
                }
                return (i.b&(1u<<(26-n)))?affine(a,-1,0):a;
            };
            Vec vec{};
            if(mv)for(unsigned j=0;j<4;++j){
                auto a=src(0,j),b=src(1,j),c=src(2,j);
                switch(vop){
                    case 0:vec[j]=add(a,b);break;
                    case 1:vec[j]=mul(a,b);break;
                    case 2:case 3:
                        if(a==b)vec[j]=a;
                        else if(a.kind==Kind::constant&&b.kind==Kind::constant)
                            vec[j]=number(vop==2?std::max(a.bias,b.bias):std::min(a.bias,b.bias));
                        break;
                    case 11:vec[j]=add(mul(a,b),c);break;
                    default:break;
                }
                if(i.a&(1u<<24))vec[j]=clamp(vec[j]);
            }
            // Scalar results not used by output may be opaque, but retain
            // accurately when the scalar unit participates in common ALU.
            Lane scalar{};
            if(sop==50)scalar=previous;
            else if(sop<42){
                auto a=src(2,3),b=src(2,0);
                switch(sop){case 0:scalar=add(a,b);break;case 1:scalar=add(a,previous);break;
                    case 2:scalar=mul(a,b);break;case 3:scalar=mul(a,previous);break;
                    case 5:case 6:
                        if(a==b)scalar=a;
                        else if(a.kind==Kind::constant&&b.kind==Kind::constant)
                            scalar=number(sop==5?std::max(a.bias,b.bias):std::min(a.bias,b.bias));
                        break;
                    case 25:scalar=add(a,affine(b,-1,0));break;case 26:scalar=add(a,affine(previous,-1,0));break;
                    default:break;}
            }
            previous=scalar;
            if(i.a&(1u<<25))scalar=clamp(scalar);
            if(ex){
                if((i.a&63)!=0)return {};
                unsigned zero=(i.a&0x4000)?15u&~(vm|sm):0,one=vm&sm;
                out.mask|=uint8_t(mv|ms|zero|one);
                for(unsigned j=0;j<4;++j){
                    unsigned bit=1u<<j;
                    if(mv&bit)out.color[j]=vec[j];else if(ms&bit)out.color[j]=scalar;
                    else if(one&bit)out.color[j]=number(1);else if(zero&bit)out.color[j]=number(0);
                }
            }else for(unsigned j=0;j<4;++j){
                if(mv&(1u<<j))r[i.a&63][j]=vec[j];
                if(ms&(1u<<j))r[(i.a>>8)&63][j]=scalar;
            }
        }
        if(clause.end)break;
    }
    return out;
}
}
bool native_writes_depth(const Draw& d) noexcept{
    auto writes=[](const StencilFace& s){return s.write_mask&&
        (s.fail!=StencilOp::keep||s.pass!=StencilOp::keep||s.depth_fail!=StencilOp::keep);};
    return d.depth_write||writes(d.stencil_front)||writes(d.stencil_back);
}
bool native_needs_depth(const Draw& d) noexcept{
    return native_writes_depth(d)||d.depth!=Depth::always||
           d.stencil_front.test!=Depth::always||d.stencil_back.test!=Depth::always;
}
NativeLower lower_native_draw(const Frame& source,const Draw& d,Frame& destination,Draw& lowered){
    lowered=d;
    if(!d.programmable)return NativeLower::supported;
    const auto& p=*d.programmable;
    auto plan=pixel_plan(p);
    if(!plan||(plan->mask&d.color_mask)!=d.color_mask||(d.alpha_test&&!(plan->mask&8)))return NativeLower::unsupported;
    const unsigned needed=d.color_mask&&effective_blend_word(d)!=0x00010001?15u:d.color_mask;
    if((plan->mask&needed)!=needed)return NativeLower::unsupported;
    // Stock shaders use float3 position + a matrix. With one common W,
    // dividing every position preserves both raster and interpolator math.
    // Varying-W geometry remains on the reference path for now.
    float w=p.vertices.front().position[3];
    if(!(w>0)||!std::isfinite(w))return NativeLower::unsupported;
    if(d.viewport){auto v=*d.viewport;if(v.xs<=0||v.ys>=0||v.zs<0||v.zo<0||v.zs+v.zo>1)return NativeLower::unsupported;}
    bool textured=false;
    for(unsigned j=0;j<4;++j){
        auto a=plan->color[j];
        if(!(needed&(1u<<j))&&!(d.alpha_test&&j==3))continue;
        if(a.kind==Kind::invalid)return NativeLower::unsupported;
        textured|=a.kind==Kind::sample;
    }
    // Alpha-test emulation is safe only when output alpha is uniform.
    if(d.alpha_test){
        const auto a=plan->color[3];
        if(a.kind!=Kind::constant)return NativeLower::unsupported;
        if(!alpha_pass(*d.alpha_test,std::clamp(a.bias,0.f,1.f),d.alpha_ref))return NativeLower::invisible;
    }
    std::shared_ptr<const Texture> texture;
    ShaderVec tint{1,1,1,1};
    if(textured){
        if(plan->sampler<0)return NativeLower::unsupported;
        const auto& s=p.samplers[plan->sampler];
        texture=s.texture;
        for(unsigned j=0;j<4;++j){
            if(!(needed&(1u<<j)))continue;
            auto a=plan->color[j];
            // Native texture shader preserves its four channels. Uniform
            // multiplication is implemented with the stock tint shader.
            if(a.kind==Kind::constant&&a.bias==0){tint[j]=0;continue;}
            if(a.kind!=Kind::sample||a.component!=j||a.bias!=0||!unit(a.scale))
                return NativeLower::unsupported;
            tint[j]=a.scale;
        }
        auto it=std::find(destination.textures.begin(),destination.textures.end(),texture);
        if(it==destination.textures.end())return NativeLower::unsupported;
        lowered.material=Material::texture;lowered.texture_slot=uint16_t(it-destination.textures.begin()+1);
        lowered.filter=plan->filter;lowered.address_u=s.u;lowered.address_v=s.v;
        lowered.tint=tint;lowered.tinted=tint!=ShaderVec{1,1,1,1};
    }else{lowered.material=Material::color;lowered.texture_slot=0;lowered.tinted=false;}
    // Keep lowered vertices transactional: a rejected draw must never
    // alter vertices used by any other draw or fallback.
    std::vector<Vertex> vertices;vertices.reserve(p.vertices.size());
    for(const auto& v:p.vertices){
        const auto& pos=v.position;
        if(pos[3]!=w)return NativeLower::unsupported;
        float x=pos[0]/w,y=pos[1]/w,z=pos[2]/w;
        // Clipping-disabled depth is only representable when all vertex
        // depths are in range; then clipping and clamp give same result.
        if(d.depth_clamp&&(z<0||z>1))return NativeLower::unsupported;
        if(!std::isfinite(x)||!std::isfinite(y)||!std::isfinite(z)||
           std::abs(x)>1e6f||std::abs(y)>1e6f||std::abs(z)>1e6f)return NativeLower::unsupported;
        Vertex out{x,y,z,0xffffffff,0,0};
        if(textured){out.u=value(plan->u,v);out.v=value(plan->v,v);
            if(!std::isfinite(out.u)||!std::isfinite(out.v)||std::abs(out.u)>1e6f||std::abs(out.v)>1e6f)
                return NativeLower::unsupported;
        }else{
            ShaderVec c{};
            for(unsigned j=0;j<4;++j)if(needed&(1u<<j)){
                auto a=plan->color[j];if(a.kind!=Kind::constant&&a.kind!=Kind::varying)return NativeLower::unsupported;
                c[j]=a.kind==Kind::constant?std::clamp(a.bias,0.f,1.f):value(a,v);
                // Vertex quantization before interpolation is only allowed
                // for U8-exact varying values (constant output may round).
                if(!unit(c[j]))return NativeLower::unsupported;
                if(a.kind==Kind::varying&&std::abs(c[j]*255.f-std::round(c[j]*255.f))>1e-4f)
                    return NativeLower::unsupported;
            }
            out.rgba=color_word(c);
        }
        vertices.push_back(out);
    }
    if(uint64_t(p.first_vertex)+vertices.size()>destination.vertices.size()||
       uint64_t(p.first_vertex)+vertices.size()>source.vertices.size())return NativeLower::unsupported;
    std::copy(vertices.begin(),vertices.end(),destination.vertices.begin()+p.first_vertex);
    lowered.programmable.reset();lowered.alpha_test.reset();lowered.depth_clamp=false;
    lowered.transform=identity;
    return NativeLower::supported;
}
}
