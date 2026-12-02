#include "vita_recomp/native_lower.hpp"
#include "vita_recomp/xenos_fetch.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <cstring>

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
    if(a.kind!=Kind::invalid&&a.kind==b.kind&&a.reg==b.reg&&a.component==b.component){
        a.scale+=b.scale;a.bias+=b.bias;
        if(!std::isfinite(a.scale)||!std::isfinite(a.bias))return {};
        return a.scale==0?number(a.bias):a;
    }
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
struct AlphaKill {Lane alpha;Depth pass;float cut;};
struct PixelPlan {
    Vec color{};
    bool always_discard=false;
    std::optional<AlphaKill> kill;
    uint8_t mask=0;
    int sampler=-1;
    Lane u,v;
    Filter filter=Filter::point;
    std::shared_ptr<const Texture> baked;
};
// Symbolic execution follows the same paired ALU / fetch semantics as
// execute_program, but represents only provably affine channels. An
// unsupported operation is harmless only on a dead destination.
std::optional<PixelPlan> pixel_plan(const ProgrammableDraw& p){
    PixelPlan out;
    if(!p.pixel){out.color.fill(number(1));out.mask=15;return out;}
    const auto& ps=*p.pixel;
    if(!(ps.input_read_mask&p.varying_mask)&&!ps.texture_mask){
        auto r=execute_program(ps,ShaderBindings{&p.uniforms});
        if(r.discarded){out.always_discard=true;return out;}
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
    auto kill=[&](Lane a,Depth pass,float cut){
        if(a.kind!=Kind::sample||a.scale<0||a.bias!=0||!unit(a.scale)||!std::isfinite(cut))return false;
        if(out.kill&&!(out.kill->alpha==a))return false;
        if(!out.kill||cut>out.kill->cut||(cut==out.kill->cut&&pass==Depth::greater))
            out.kill=AlphaKill{a,pass,cut};
        return true;
    };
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
            if((vop>=20&&vop<=23)||vop==29||(sop>=23&&sop<=24)||(sop>=27&&sop<=34))return {};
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
            // Recognize only provable discard predicates. The kill
            // comparison must ultimately address exactly the exported alpha
            // expression; no substitution with an unrelated sampled lane.
            bool vector_kill=vop>=24&&vop<=27;
            if(vector_kill)for(unsigned j=0;j<4;++j){
                auto a=src(0,j),b=src(1,j);
                if(a.kind==Kind::constant&&b.kind==Kind::constant){
                    bool discard=vop==24?a.bias==b.bias:vop==25?a.bias>b.bias:vop==26?a.bias>=b.bias:a.bias!=b.bias;
                    if(discard){out.always_discard=true;return out;}
                }else if((vop==25||vop==26)&&a.kind==Kind::constant){
                    if(!kill(b,vop==25?Depth::greater_equal:Depth::greater,a.bias))return {};
                }else if(vop==24&&((a.kind==Kind::constant&&a.bias==0)||(b.kind==Kind::constant&&b.bias==0))){
                    if(!kill(a.kind==Kind::constant?b:a,Depth::greater,0))return {};
                }else return {};
            }
            Vec vec{};
            if(vector_kill)vec.fill(number(0)); // surviving fragments have kill result zero
            else if(mv)for(unsigned j=0;j<4;++j){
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
            else if(sop>=35&&sop<=39){
                auto a=src(2,3);
                if(a.kind==Kind::constant){
                    float x=a.bias;bool discard=sop==35?x==0:sop==36?x>0:sop==37?x>=0:sop==38?x!=0:x==1;
                    if(discard){out.always_discard=true;return out;}
                }else if(sop==35){if(!kill(a,Depth::greater,0))return {};}
                else return {};
                scalar=number(0);
            }else if(sop<42){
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
// Recover affine expressions from the compact live-value graph. Unlike
// the small symbolic microcode interpreter this handles dead complicated
// operations, scalar previous, constant folds and a final saturate. Only
// the final output clamp may be removed, never an intermediate one.
std::optional<PixelPlan> compiled_affine_plan(const ProgrammableDraw& p,NativeTextureViews* views){
    if(!p.pixel)return {};
    auto graph=prepare_draw_fragment(p);
    if(!graph||graph->may_discard||graph->fetches.size()>9)return {};
    if(std::any_of(graph->fetches.begin(),graph->fetches.end(),[](const auto& f){return f.guard!=UINT16_MAX;}))return {};
    using Op=FragmentPlan::Op;
    PixelPlan out;out.mask=graph->color_mask;
    std::vector<Lane> lanes(graph->nodes.size());
    std::vector<std::optional<uint32_t>> uniform_samples(graph->nodes.size());
    uint16_t live_sample=UINT16_MAX;
    for(size_t j=0;j<lanes.size();++j){
        auto& v=lanes[j];const auto& n=graph->nodes[j];
        switch(n.op){
        case Op::literal:v=number(n.value);break;
        case Op::input:{
            auto r=n.a/4,k=n.a%4;
            if(!(p.varying_mask&(1u<<r))){v=number(0);break;}
            auto a=p.vertices.front().varying[r][k];
            v=std::all_of(p.vertices.begin(),p.vertices.end(),[&](const auto& x){return x.varying[r][k]==a;})?
                number(a):Lane{Kind::varying,uint8_t(r),uint8_t(k),1,0};break;
        }
        case Op::sample:{
            const auto& fetch=graph->fetches[n.c];const auto& sampler=p.samplers[fetch.slot];
            if(!sampler.texture||sampler.texture->depth24||sampler.u>Address::mirror_once||sampler.v>Address::mirror_once)return {};
            auto u=affine(lanes[n.a],fetch.unnormalized?1.f/sampler.texture->width:1.f,fetch.ox/sampler.texture->width);
            auto vv=affine(lanes[n.b],fetch.unnormalized?1.f/sampler.texture->height:1.f,fetch.oy/sampler.texture->height);
            if(u.kind==Kind::invalid||vv.kind==Kind::invalid||u.kind==Kind::sample||vv.kind==Kind::sample)return {};
            for(const auto& vertex:p.vertices)
                if(!std::isfinite(value(u,vertex))||!std::isfinite(value(vv,vertex))||
                   std::abs(value(u,vertex))>1e6f||std::abs(value(vv,vertex))>1e6f)return {};
            if(views)uniform_samples[j]=views->constant_color(sampler.texture);
            if(uniform_samples[j])break;
            if(live_sample!=UINT16_MAX)return {};
            live_sample=uint16_t(j);out.u=u;out.v=vv;out.sampler=fetch.slot;
            auto mag=fetch.mag==3?sampler.filter:Filter(fetch.mag),min=fetch.min==3?sampler.min_filter.value_or(sampler.filter):Filter(fetch.min);
            out.filter=mag==Filter::linear||min==Filter::linear?Filter::linear:Filter::point;
            break;
        }
        case Op::sample_lane:
            if(uniform_samples[n.a])v=number(float((*uniform_samples[n.a]>>(8*n.b))&255)/255.f);
            else v={Kind::sample,0,uint8_t(n.b),1,0};
            break;
        case Op::flush:v=lanes[n.a];break;
        case Op::neg:v=affine(lanes[n.a],-1,0);break;
        case Op::add:v=add(lanes[n.a],lanes[n.b]);break;
        case Op::sub:v=add(lanes[n.a],affine(lanes[n.b],-1,0));break;
        case Op::mul:v=mul(lanes[n.a],lanes[n.b]);break;
        case Op::sat:v=clamp(lanes[n.a]);break;
        case Op::abs:{
            auto a=lanes[n.a];
            if(a.kind==Kind::constant)v=number(std::abs(a.bias));
            else if(a.kind==Kind::sample&&a.bias>=0&&a.bias+a.scale>=0)v=a;
            else if(a.kind==Kind::sample&&a.bias<=0&&a.bias+a.scale<=0)v=affine(a,-1,0);
            break;
        }
        default:break;
        }
    }
    for(unsigned k=0;k<4;++k){
        auto id=graph->color[k];
        // The render output always clamps to [0,1]. Removing a final sat
        // is equivalent; earlier sat nodes were kept fail-closed above.
        while(graph->nodes[id].op==Op::flush||graph->nodes[id].op==Op::sat)id=graph->nodes[id].a;
        out.color[k]=lanes[id];
    }
    return out;
}
// Transfer a wider class of shaders to ordinary GXM point sampling without
// inventing an approximate program: prove output depends on one texel
// only, and bake that exact pixel expression into an immutable view.
// Linear filtering would not commute with nonlinear arithmetic, and
// pre-quantization would not commute with blending or alpha testing.
std::optional<PixelPlan> point_bake_plan(const ProgrammableDraw& p,const Draw& d,NativeTextureViews* views){
    if(!views||!p.pixel||d.alpha_test||effective_blend_word(d)!=0x00010001)return {};
    auto compiled=prepare_draw_fragment(p,false);
    if(!compiled||compiled->may_discard||compiled->fetches.size()!=1)return {};
    const auto& f=compiled->fetches[0];if(f.guard!=UINT16_MAX)return {};const auto& s=p.samplers[f.slot];
    if(!s.texture||s.texture->depth24||s.u>Address::mirror_once||s.v>Address::mirror_once||
       uint64_t(s.texture->width)*s.texture->height>65536)return {};
    const auto mag=f.mag==3?s.filter:Filter(f.mag),min=f.min==3?s.min_filter.value_or(s.filter):Filter(f.min);
    if(mag!=Filter::point||min!=Filter::point)return {};
    using Op=FragmentPlan::Op;
    std::vector<Lane> coords(compiled->nodes.size());
    std::vector<bool> raw_input(compiled->nodes.size());
    PixelPlan out;out.sampler=f.slot;out.filter=Filter::point;out.mask=compiled->color_mask;
    for(size_t j=0;j<compiled->nodes.size();++j){
        const auto& n=compiled->nodes[j];auto& x=coords[j];
        switch(n.op){
            case Op::literal:x=number(n.value);break;
            case Op::input:{
                unsigned reg=n.a/4,k=n.a%4;
                if(!(p.varying_mask&(1u<<reg))){x=number(0);break;}
                const float v=p.vertices.front().varying[reg][k];
                if(std::all_of(p.vertices.begin(),p.vertices.end(),[&](const auto& a){return a.varying[reg][k]==v;}))x=number(v);
                else{x={Kind::varying,uint8_t(reg),uint8_t(k),1,0};raw_input[j]=true;}
                // Even uniform raw interpolators must not enter the baked
                // expression: the evaluator below receives no draw inputs.
                raw_input[j]=true;
                break;
            }
            case Op::sample:
                out.u=coords[n.a];out.v=coords[n.b];
                // Coordinates may use only affine expressions over vertex inputs.
                if(out.u.kind==Kind::invalid||out.v.kind==Kind::invalid)return {};
                out.u=affine(out.u,f.unnormalized?1.f/s.texture->width:1.f,f.ox/s.texture->width);
                out.v=affine(out.v,f.unnormalized?1.f/s.texture->height:1.f,f.oy/s.texture->height);
                break;
            case Op::sample_lane:break;
            default:{
                // All non-input values live in a topologically sorted DAG.
                raw_input[j]=raw_input[n.a];
                switch(n.op){
                    case Op::abs:case Op::neg:case Op::flush:case Op::fract:case Op::trunc:case Op::floor:case Op::sat:case Op::exp2:case Op::log2:case Op::log_clamp:
                    case Op::reciprocal:case Op::reciprocal_clamp:case Op::reciprocal_zero:case Op::rsqrt:case Op::rsqrt_clamp:case Op::rsqrt_zero:case Op::sqrt:case Op::sin:case Op::cos:break;
                    case Op::select_eq:case Op::select_ge:case Op::select_gt:case Op::mul_prev_guard:raw_input[j]=raw_input[j]||raw_input[n.c];[[fallthrough]];
                    default:raw_input[j]=raw_input[j]||raw_input[n.b];break;
                }
                switch(n.op){
                    case Op::flush:x=coords[n.a];break;
                    case Op::neg:x=affine(coords[n.a],-1,0);break;
                    case Op::add:x=add(coords[n.a],coords[n.b]);break;
                    case Op::sub:x=add(coords[n.a],affine(coords[n.b],-1,0));break;
                    case Op::mul:x=mul(coords[n.a],coords[n.b]);break;
                    default:break;
                }
                break;
            }
        }
    }
    for(unsigned j=0;j<4;++j){
        if(raw_input[compiled->color[j]])return {};
        out.color[j]={Kind::sample,0,uint8_t(j),1,0};
    }
    out.baked=views->bake_point(s.texture,*compiled);
    if(!out.baked)return {};
    return out;
}

}
bool native_writes_depth(const Draw& d) noexcept{
    auto writes=[](const StencilFace& s){return s.write_mask&&
        (s.fail!=StencilOp::keep||s.pass!=StencilOp::keep||s.depth_fail!=StencilOp::keep);};
    return d.depth_write||writes(d.stencil_front)||writes(d.stencil_back);
}
bool native_reads_depth(const Draw& d) noexcept{
    auto reads=[](Depth v){return v!=Depth::always&&v!=Depth::never;};
    return reads(d.depth)||reads(d.stencil_front.test)||reads(d.stencil_back.test);
}
bool native_needs_depth(const Draw& d) noexcept{
    return native_writes_depth(d)||d.depth!=Depth::always||
           d.stencil_front.test!=Depth::always||d.stencil_back.test!=Depth::always;
}
bool native_mergeable_draws(const Draw& a,const Draw& b) noexcept{
    if(a.programmable||b.programmable||native_needs_depth(a)||native_needs_depth(b)||
       a.scissor||b.scissor||a.viewport.has_value()!=b.viewport.has_value())return false;
    auto exact=[](const auto& x,const auto& y){return std::memcmp(&x,&y,sizeof(x))==0;};
    if(a.viewport){
        const auto& x=*a.viewport;const auto& y=*b.viewport;
        if(!exact(x.xs,y.xs)||!exact(x.xo,y.xo)||!exact(x.ys,y.ys)||!exact(x.yo,y.yo)||
           !exact(x.zs,y.zs)||!exact(x.zo,y.zo))return false;
    }
    return a.material==b.material&&a.blend==b.blend&&a.depth_write==b.depth_write&&
        a.texture_slot==b.texture_slot&&a.depth==b.depth&&a.cull==b.cull&&a.filter==b.filter&&
        a.address_u==b.address_u&&a.address_v==b.address_v&&exact(a.tint,b.tint)&&
        a.tinted==b.tinted&&exact(a.transform,b.transform)&&a.blend_word==b.blend_word&&
        a.stencil_front==b.stencil_front&&a.stencil_back==b.stencil_back&&a.color_mask==b.color_mask&&
        a.alpha_test==b.alpha_test&&exact(a.alpha_ref,b.alpha_ref)&&a.clip_position==b.clip_position&&
        exact(a.texture_bias,b.texture_bias)&&a.affine_texture==b.affine_texture&&
        a.float_color==b.float_color&&a.depth_clamp==b.depth_clamp&&a.texture_combine==b.texture_combine&&
        a.second_texture_slot==b.second_texture_slot&&a.second_filter==b.second_filter&&
        a.second_u==b.second_u&&a.second_v==b.second_v&&a.third_texture_slot==b.third_texture_slot&&
        a.third_filter==b.third_filter&&a.third_u==b.third_u&&a.third_v==b.third_v&&exact(a.texture_poly,b.texture_poly);
}
std::vector<NativeDrawRun> native_draw_runs(const Frame& f,bool enabled){
    std::vector<NativeDrawRun> runs;runs.reserve(f.draws.size());
    for(size_t i=0;i<f.draws.size();++i){
        const auto& d=f.draws[i];
        if(enabled&&!runs.empty()&&d.count&&d.count%3==0){
            auto& last=runs.back();
            const auto& base=f.draws[last.draw];
            // No wrap, noncontiguous draw, primitive splitting, oversized
            // SDK request or different shader/material/texture binding.
            if(last.count&&last.count%3==0&&uint64_t(base.first)+last.count==d.first&&
                uint64_t(last.count)+d.count<=65532&&uint64_t(d.first)+d.count<=f.indices.size()&&
                native_mergeable_draws(base,d)){
                last.count+=d.count;continue;
            }
        }
        runs.push_back({i,d.count});
    }
    return runs;
}
bool native_point_lattice(const Frame& f,Draw& d,uint32_t width,uint32_t height) noexcept {
    if(!width||!height||d.programmable||d.texture_combine==TextureCombine::none||
       !d.clip_position||d.transform!=identity||d.count%3||!d.count||
       uint64_t(d.first)+d.count>f.indices.size())return false;
    auto tex=[&](uint16_t slot)->const Texture* {
        if(!slot)return &f.texture;
        return slot<=f.textures.size()?f.textures[slot-1].get():nullptr;
    };
    const auto vp=d.viewport.value_or(Viewport{width*.5f,width*.5f,-float(height)*.5f,height*.5f,1,0});
    if(vp.xs<=0||vp.ys>=0)return false;
    auto aligned=[&](unsigned channel,uint16_t slot){
        const auto* t=tex(slot);
        if(!t||!t->width||!t->height||t->depth24)return false;
        float common_w=0;
        for(unsigned i=d.first;i<d.first+d.count;i+=3){
            double x[3],y[3],u[3],v[3];
            for(unsigned j=0;j<3;++j){
                if(f.indices[i+j]>=f.vertices.size())return false;
                const auto& p=f.vertices[f.indices[i+j]];
                if(!(p.w>=1e-5f)||p.x<-p.w||p.x>p.w||p.y<-p.w||p.y>p.w||
                   p.z<0||p.z>p.w)return false;
                if(!common_w)common_w=p.w;
                if(p.w!=common_w)return false;
                const float iw=1.f/p.w;
                x[j]=p.x*iw*vp.xs+vp.xo;y[j]=p.y*iw*vp.ys+vp.yo;
                if(std::abs(x[j])>4096||std::abs(y[j])>4096||
                   x[j]*2!=std::round(x[j]*2)||y[j]*2!=std::round(y[j]*2))return false;
                const float a=channel==0?p.u:channel==1?p.float_rgba[2]:p.aux_uv[0];
                const float b=channel==0?p.v:channel==1?p.float_rgba[3]:p.aux_uv[1];
                if(!std::isfinite(a)||!std::isfinite(b)||std::abs(a)>2||std::abs(b)>2)return false;
                u[j]=double(a)*t->width;v[j]=double(b)*t->height;
            }
            const double dx1=x[1]-x[0],dx2=x[2]-x[0],dy1=y[1]-y[0],dy2=y[2]-y[0];
            const double det=dx1*dy2-dx2*dy1;
            if(std::abs(det)<1)return false;
            auto lattice=[&](const double* q){
                const double sx=((q[1]-q[0])*dy2-(q[2]-q[0])*dy1)/det;
                const double sy=(dx1*(q[2]-q[0])-dx2*(q[1]-q[0]))/det;
                const double base=q[0]+sx*(.5-x[0])+sy*(.5-y[0]);
                // Bound accumulated drift across the entire target. At a
                // center, linear and point footprints differ by at most
                // this sub-texel rounding error, not by a whole sample.
                return std::abs(base-.5-std::round(base-.5))+
                    std::abs(sx-std::round(sx))*width+
                    std::abs(sy-std::round(sy))*height<=1e-4;
            };
            if(!lattice(u)||!lattice(v))return false;
        }
        return true;
    };
    // The native point profile is only proved for a single common W.
    if(d.filter==Filter::linear&&!aligned(0,d.texture_slot))return false;
    if(d.second_filter==Filter::linear&&!aligned(1,d.second_texture_slot))return false;
    if(d.texture_combine==TextureCombine::triple_poly&&d.third_filter==Filter::linear&&!aligned(2,d.third_texture_slot))return false;
    d.filter=d.second_filter=Filter::point;
    if(d.texture_combine==TextureCombine::triple_poly)d.third_filter=Filter::point;
    return true;
}
std::shared_ptr<const Texture> native_full_color_copy(const Frame& f,uint32_t w,uint32_t h,bool single_sample){
    if(f.draws.size()!=1||!w||!h||!fully_overwrites_target(f,w,h))return {};
    const auto& d=f.draws.front();
    if(d.programmable||native_needs_depth(d)||d.alpha_test||d.cull!=Cull::none||
       d.material!=Material::texture||d.texture_combine!=TextureCombine::none||d.tinted||d.affine_texture||d.float_color||d.depth_clamp||
       d.filter!=Filter::point||d.address_u!=Address::clamp||d.address_v!=Address::clamp||
       d.transform!=identity||!d.texture_slot||d.texture_slot>f.textures.size()||
       d.color_mask!=15||effective_blend_word(d)!=0x00010001||d.count!=6)return {};
    const auto& t=f.textures[d.texture_slot-1];
    if(!t||t->depth24||!t->width||!t->height||uint64_t(t->width)*t->height!=t->pixel_count())return {};
    const auto vp=d.viewport.value_or(default_viewport(w,h));
    if(!(vp.xs>0&&vp.ys<0))return {};
    // All indexed vertices must have a common homogeneous W and form one
    // axis-aligned position/UV rectangle. The coverage proof checks the
    // actual two triangles and the scissor, not just a bounding box.
    float x[6],y[6],u[6],v[6],l=INFINITY,r=-INFINITY,top=INFINITY,bottom=-INFINITY,common=0;
    for(unsigned i=0;i<6;++i){
        const auto& a=f.vertices[f.indices[d.first+i]];
        const float q=d.clip_position?a.w:1.f;
        if(!(q>=1e-5f)||(!d.clip_position&&a.w!=1.f)||(i&&q!=common)||!std::isfinite(a.u)||!std::isfinite(a.v))return {};
        common=q;x[i]=a.x/q*vp.xs+vp.xo;y[i]=a.y/q*vp.ys+vp.yo;u[i]=a.u;v[i]=a.v;
        l=std::min(l,x[i]);r=std::max(r,x[i]);top=std::min(top,y[i]);bottom=std::max(bottom,y[i]);
    }
    if(!(l<r&&top<bottom))return {};
    float ul=0,ur=0,vt=0,vb=0;bool seen[4]{};
    for(unsigned i=0;i<6;++i){
        if((x[i]!=l&&x[i]!=r)||(y[i]!=top&&y[i]!=bottom))return {};
        auto same=[&](unsigned k,float& edge,float value){if(seen[k])return edge==value;seen[k]=true;edge=value;return true;};
        if(!(x[i]==l?same(0,ul,u[i]):same(1,ur,u[i]))||!(y[i]==top?same(2,vt,v[i]):same(3,vb,v[i])))return {};
    }
    auto same_axis=[](float lo,float hi,float uv0,float uv1,unsigned n){
        // Project the first/last texel centers. Affinity implies every
        // intervening center lies within the same strict quarter-texel
        // error margin, away from point-sampler rounding boundaries.
        auto error=[&](double x){return (double(uv0)+(double(uv1)-uv0)*(x-lo)/(hi-lo))*n-x;};
        return std::abs(error(.5))<=.25&&std::abs(error(n-.5))<=.25;
    };
    if(single_sample&&w==t->width&&h==t->height&&same_axis(l,r,ul,ur,w)&&same_axis(top,bottom,vt,vb,h))return t;
    if(w%t->width||h%t->height||w<t->width||h<t->height||
       l!=0||r!=float(w)||top!=0||bottom!=float(h)||ul!=0||ur!=1||vt!=0||vb!=1)return {};
    return point_scaled_texture(t,w,h);
}
std::optional<Frame> fixed_color_preview(const Frame& source,uint32_t w,uint32_t h,
        unsigned factor,uint32_t& rw,uint32_t& rh){
    // A complete small fixed scene (not individual triangles in a mesh).
    // Keep thin, alpha-cut, stencil, depth and perspective geometry on the
    // original route. Only full-size video / multisample color blends are
    // worth reducing; avoid destabilizing normal UI and gameplay geometry.
    if((factor!=2&&factor!=4)||w<320||h<240||w%factor||h%factor||
       source.draws.empty()||source.draws.size()>4||!source.texture.rgba.empty())return {};
    bool video=false;
    for(const auto& d:source.draws){
        if(d.programmable||native_needs_depth(d)||d.alpha_test||d.cull!=Cull::none||
           d.depth_clamp||d.color_mask!=15||d.count!=6||d.material!=Material::texture||
           uint64_t(d.first)+d.count>source.indices.size()||d.transform!=identity)return {};
        video|=d.texture_combine==TextureCombine::triple_poly;
        auto vp=d.viewport.value_or(default_viewport(w,h));
        if(!(vp.xs>0&&vp.ys<0)||!std::isfinite(vp.xo)||!std::isfinite(vp.yo)||
           !std::isfinite(vp.xs)||!std::isfinite(vp.ys))return {};
        float xs[6],ys[6],l=INFINITY,r=-INFINITY,t=INFINITY,b=-INFINITY,common=0;
        for(unsigned i=0;i<6;++i){
            auto index=source.indices[d.first+i];if(index>=source.vertices.size())return {};
            const auto& v=source.vertices[index];const float q=d.clip_position?v.w:1.f;
            if(!std::isfinite(q)||q<1e-5f||(i&&q!=common)||(!d.clip_position&&v.w!=1.f)||
               !std::isfinite(v.z)||v.z<0||v.z>q)return {};
            common=q;xs[i]=v.x/q*vp.xs+vp.xo;ys[i]=v.y/q*vp.ys+vp.yo;
            if(!std::isfinite(xs[i])||!std::isfinite(ys[i])||std::abs(xs[i])>4096||std::abs(ys[i])>4096)return {};
            l=std::min(l,xs[i]);r=std::max(r,xs[i]);t=std::min(t,ys[i]);b=std::max(b,ys[i]);
        }
        if(r-l<factor*16||b-t<factor*16)return {};
        unsigned masks[2]{};
        for(unsigned i=0;i<6;++i){
            if((xs[i]!=l&&xs[i]!=r)||(ys[i]!=t&&ys[i]!=b))return {};
            unsigned bit=1u<<((xs[i]==r?1:0)|(ys[i]==b?2:0));
            if(masks[i/3]&bit)return {};
            masks[i/3]|=bit;
        }
        auto shared=masks[0]&masks[1];
        if((masks[0]|masks[1])!=15||(shared!=6&&shared!=9))return {};
        if(d.scissor&&(d.scissor->left%factor||d.scissor->right%factor||
                      d.scissor->top%factor||d.scissor->bottom%factor||
                      d.scissor->left>d.scissor->right||d.scissor->top>d.scissor->bottom||
                      d.scissor->right>w||d.scissor->bottom>h))return {};
    }
    if(!video)return {}; // only movie-like three-plane producer, not generic UI
    Frame out=source;
    for(auto& d:out.draws){
        if(d.viewport){auto& vp=*d.viewport;vp.xs/=factor;vp.xo/=factor;vp.ys/=factor;vp.yo/=factor;}
        if(d.scissor){auto& sc=*d.scissor;sc.left/=factor;sc.right/=factor;sc.top/=factor;sc.bottom/=factor;}
    }
    rw=w/factor;rh=h/factor;
    return out;
}
namespace {
bool postprocess_coverage(const Frame& source,const Draw& d,uint32_t w,uint32_t h,Frame& coverage){
    if(!d.programmable||!d.programmable->pixel||
       d.programmable->pixel->may_discard||d.alpha_test||d.count!=6||d.color_mask!=15||
       native_needs_depth(d)||d.cull!=Cull::none||
       effective_blend_word(d)!=0x00010001||!w||!h||
       uint64_t(d.first)+d.count>source.indices.size())return false;
    const auto& p=*d.programmable;
    // Prove the real guest positions cover the full target. Never rely on
    // a bounding box or on a shader signature. No depth/coverage effects.
    Draw c=d;c.programmable.reset();c.material=Material::color;c.transform=identity;
    c.first=0;c.texture_slot=0;c.depth_clamp=false;c.clip_position=false;c.float_color=false;
    coverage.draws.push_back(c);
    for(unsigned i=0;i<6;++i){
        auto ix=source.indices[d.first+i];
        if(ix<p.first_vertex||size_t(ix-p.first_vertex)>=p.vertices.size())return false;
        const auto& q=p.vertices[ix-p.first_vertex].position;
        if(!(q[3]>=1e-5f)||q[2]<0||q[2]>q[3])return false;
        coverage.indices.push_back(uint16_t(coverage.vertices.size()));
        coverage.vertices.push_back(Vertex{q[0]/q[3],q[1]/q[3],q[2]/q[3],0xffffffff,0,0,1});
    }
    if(!fully_overwrites_target(coverage,w,h))return false;
    return true;
}
}
std::optional<Frame> postprocess_preview(const Frame& source,const Draw& d,uint32_t w,uint32_t h,
                                         unsigned factor,uint32_t& rw,uint32_t& rh){
    if((factor!=2&&factor!=4&&factor!=8)||w<factor||h<factor)return {};
    Frame coverage;
    if(!postprocess_coverage(source,d,w,h,coverage))return {};
    auto graph=prepare_draw_fragment(*d.programmable,false);
    if(!graph||graph->may_discard||graph->color_mask!=15||graph->fetches.empty())return {};
    uint32_t a=(w+factor-1)/factor,b=(h+factor-1)/factor;
    Frame result=source;result.draws={d};auto& out=result.draws.front();
    // Reduced preview deliberately uses its own full viewport; coverage
    // was proved at the real dimensions above. Preserve depth range.
    if(out.viewport){const auto vp=*out.viewport;out.viewport=Viewport{a*.5f,a*.5f,-float(b)*.5f,b*.5f,vp.zs,vp.zo};}
    out.scissor=Scissor{0,0,a,b};
    coverage.draws.front().viewport=out.viewport;coverage.draws.front().scissor=out.scissor;
    if(!fully_overwrites_target(coverage,a,b))return {};
    rw=a;rh=b;return result;
}
std::shared_ptr<const Texture> postprocess_turbo_source(const Frame& frame,const Draw& d,uint32_t w,uint32_t h){
    // No coordinate equivalence claim: a dependent screen effect is removed
    // completely. It must still be a full overwrite, not overlay/mesh/mask.
    if(w<160||h<120)return {};
    Frame coverage;
    if(!postprocess_coverage(frame,d,w,h,coverage))return {};
    const auto& p=*d.programmable;
    auto graph=prepare_draw_fragment(p,false);
    if(!graph||graph->may_discard||graph->color_mask!=15||graph->fetches.size()<4||graph->nodes.size()>4096)return {};
    std::shared_ptr<const Texture> source;
    for(const auto& fetch:graph->fetches){
        if(fetch.slot>=p.samplers.size())return {};
        const auto& t=p.samplers[fetch.slot].texture;
        if(!t||t->depth24||!t->width||!t->height||t->pixel_count()!=size_t(t->width)*t->height||
            (source&&source!=t))return {};
        source=t;
    }
    // Screen-size texture only (same size or integer-scaled full extent).
    // Excludes lookup/noise textures and narrow channel intermediates.
    if(!source||source->width<80||source->height<60||w%source->width||h%source->height||
       w/source->width!=h/source->height||w/source->width>8)return {};
    // Require sampled data to drive all three exported RGB lanes. Traverse
    // the typed DAG, including conditional values and dependent fetches,
    // rather than relying on a title-specific shader hash.
    using O=FragmentPlan::Op;
    std::vector<bool> sampled(graph->nodes.size());
    for(size_t i=0;i<graph->nodes.size();++i){
        const auto& n=graph->nodes[i];
        auto live=[&](uint16_t k){return k<i&&sampled[k];};
        switch(n.op){
        case O::sample:sampled[i]=true;break;
        case O::literal:case O::input:break;
        case O::sample_lane:case O::abs:case O::neg:case O::flush:case O::fract:case O::trunc:
        case O::floor:case O::sat:case O::exp2:case O::log2:case O::log_clamp:case O::reciprocal:
        case O::reciprocal_clamp:case O::reciprocal_zero:case O::rsqrt:case O::rsqrt_clamp:
        case O::rsqrt_zero:case O::sqrt:case O::sin:case O::cos:
            sampled[i]=live(n.a);break;
        case O::add:case O::mul:case O::max:case O::min:case O::eq:case O::gt:case O::ge:case O::ne:case O::sub:
            sampled[i]=live(n.a)||live(n.b);break;
        case O::select_eq:case O::select_ge:case O::select_gt:case O::mul_prev_guard:
            sampled[i]=live(n.a)||live(n.b)||live(n.c);break;
        case O::kill_if:return {};
        }
    }
    for(unsigned k=0;k<3;++k)if(graph->color[k]>=sampled.size()||!sampled[graph->color[k]])return {};
    // Preserve explicit constant alpha; otherwise forward source alpha.
    const auto& alpha=graph->nodes.at(graph->color[3]);
    if(alpha.op==O::literal&&(alpha.value==0||alpha.value==1)){
        const uint16_t swizzle=uint16_t(0x088|((alpha.value==1?5:4)<<9));
        // Scale first, then channel view, so native root binding and
        // scanout can resolve the operation without allocating texels.
        source=point_scaled_texture(std::move(source),w,h);
        return channel_texture_view(source,swizzle);
    }
    return point_scaled_texture(std::move(source),w,h);
}
std::optional<Frame> turbo_color_batch(const Frame& source,uint32_t w,uint32_t h,
                                       unsigned factor,uint32_t& rw,uint32_t& rh){
    if((factor!=2&&factor!=4)||w<160||h<120||w%factor||h%factor||source.draws.empty())return {};
    if(!detach_unconditional_depth(source))return {};
    // The original depth/stencil packet is preserved elsewhere; the
    // small packet cannot read or write either of those planes.
    for(const auto& d:source.draws){
        if(d.programmable||native_needs_depth(d)||!d.color_mask||d.depth_clamp)return {};
        const auto vp=d.viewport.value_or(default_viewport(w,h));
        if(!std::isfinite(vp.xs)||!std::isfinite(vp.ys)||!std::isfinite(vp.xo)||!std::isfinite(vp.yo))return {};
        if(d.scissor&&(d.scissor->left>d.scissor->right||d.scissor->top>d.scissor->bottom||
                       d.scissor->right>w||d.scissor->bottom>h))return {};
    }
    Frame out=source;rw=w/factor;rh=h/factor;
    for(auto& d:out.draws){
        if(d.viewport){auto& vp=*d.viewport;vp.xs/=factor;vp.xo/=factor;vp.ys/=factor;vp.yo/=factor;}
        // Intentional coarse coverage. Round outwards, not to an empty
        // rectangle: thin UI clips remain visible at reduced resolution.
        if(d.scissor){auto& sc=*d.scissor;
            if(sc.left==sc.right||sc.top==sc.bottom){sc={0,0,0,0};continue;}
            sc.left/=factor;sc.right=(sc.right+factor-1)/factor;
            sc.top/=factor;sc.bottom=(sc.bottom+factor-1)/factor;}
    }
    return out;
}
std::shared_ptr<const Texture> postprocess_speed_source(const Frame& frame,const Draw& draw,uint32_t w,uint32_t h){
    using Op=FragmentPlan::Op;
    // Reuse the complete two-triangle coverage and no-depth/no-discard
    // contract of the existing preview. No title shader ID or content hash.
    uint32_t rw=0,rh=0;
    if(w<320||h<240||!postprocess_preview(frame,draw,w,h,8,rw,rh))return {};
    const auto& p=*draw.programmable;
    auto graph=prepare_draw_fragment(p,false);
    if(!graph||graph->fetches.size()<4||graph->fetches.size()>16||graph->nodes.size()>2048)return {};
    std::array<const ShaderVertex*,6> verts{};
    const auto vp=draw.viewport.value_or(default_viewport(w,h));
    for(unsigned j=0;j<6;++j){
        verts[j]=&p.vertices[frame.indices[draw.first+j]-p.first_vertex];
        const auto& q=verts[j]->position;
        if(!std::isfinite(q[3])||q[3]<=0||(j&&q[3]!=verts[0]->position[3]))return {};
    }
    // A sample coordinate must be an affine function of the interpolated
    // inputs with a bounded deviation (e.g. flooring a texel coordinate).
    // Never bypass screen distortion, dependent/sample-driven coordinates,
    // a different resource, a mask, or a picture-in-picture texture.
    struct Coordinate {bool valid=false,constant=false;std::array<double,6> at{};double error=0;};
    std::vector<Coordinate> coords(graph->nodes.size());
    auto literal=[](double x){Coordinate r;if(std::isfinite(x)){r.valid=r.constant=true;r.at.fill(x);}return r;};
    auto scale=[](Coordinate a,double k){if(!std::isfinite(k))return Coordinate{};for(auto& x:a.at)x*=k;a.error*=std::abs(k);return a;};
    auto add_coords=[](Coordinate a,const Coordinate& b){if(!a.valid||!b.valid)return Coordinate{};for(unsigned j=0;j<6;++j)a.at[j]+=b.at[j];a.error+=b.error;a.constant&=b.constant;return a;};
    std::shared_ptr<const Texture> source;
    unsigned samples=0;
    for(size_t i=0;i<graph->nodes.size();++i){
        const auto& n=graph->nodes[i];auto& c=coords[i];
        auto get=[&](uint16_t a){return a<i?coords[a]:Coordinate{};};
        switch(n.op){
        case Op::literal:c=literal(n.value);break;
        case Op::input:
            if(n.a>=64)return {};
            c.valid=true;
            for(unsigned j=0;j<6;++j)c.at[j]=(p.varying_mask&(1u<<(n.a/4)))?verts[j]->varying[n.a/4][n.a%4]:0;
            c.constant=std::all_of(c.at.begin(),c.at.end(),[&](double v){return v==c.at[0];});break;
        case Op::flush:c=get(n.a);break;
        case Op::neg:c=scale(get(n.a),-1);break;
        case Op::add:c=add_coords(get(n.a),get(n.b));break;
        case Op::sub:c=add_coords(get(n.a),scale(get(n.b),-1));break;
        case Op::mul:{auto a=get(n.a),b=get(n.b);
            if(a.valid&&a.constant&&!a.error)c=scale(b,a.at[0]);
            else if(b.valid&&b.constant&&!b.error)c=scale(a,b.at[0]);
            break;}
        case Op::floor:case Op::trunc:c=get(n.a);if(c.valid){c.error+=1;c.constant=false;}break;
        case Op::sat:{
            c=get(n.a);if(c.valid){
                double deviation=0;for(double x:c.at)deviation=std::max(deviation,std::abs(x-std::clamp(x,0.0,1.0)));
                c.error+=deviation;c.constant=false;
            }break;}
        case Op::min:case Op::max:{
            auto a=get(n.a),b=get(n.b);
            if(a.valid&&a.constant&&!a.error)std::swap(a,b);
            if(a.valid&&b.valid&&b.constant&&!b.error){
                c=a;double deviation=0;
                for(double x:a.at)deviation=std::max(deviation,std::abs(x-(n.op==Op::min?std::min(x,b.at[0]):std::max(x,b.at[0]))));
                c.error+=deviation;
            }break;}

        case Op::sample:{
            if(n.c>=graph->fetches.size())return {};
            const auto& f=graph->fetches[n.c];
            if(f.slot>=p.samplers.size()||f.guard!=UINT16_MAX)return {};
            const auto& sampler=p.samplers[f.slot];const auto& t=sampler.texture;
            if(!t||t->depth24||!t->width||!t->height||t->pixel_count()!=size_t(t->width)*t->height||
               sampler.u!=Address::clamp||sampler.v!=Address::clamp||f.mag>3||f.min>3||f.mag==2||f.min==2||
               (source&&t!=source))return {};
            // Forward exact dimensions or an integer point-expansion. A
            // new arbitrary resample is not a lease and may cost another scene.
            if(w%t->width||h%t->height)return {};
            auto u=get(n.a),v=get(n.b);if(!u.valid||!v.valid)return {};
            constexpr double radius=8.0;
            for(unsigned j=0;j<6;++j){
                auto q=verts[j]->position;
                auto x=(double(q[0])/q[3]*vp.xs+vp.xo)*t->width/w;
                auto y=(double(q[1])/q[3]*vp.ys+vp.yo)*t->height/h;
                auto ue=(f.unnormalized?u.at[j]:u.at[j]*t->width)+f.ox;
                auto ve=(f.unnormalized?v.at[j]:v.at[j]*t->height)+f.oy;
                auto du=std::abs(ue-x)+u.error*(f.unnormalized?1:t->width);
                auto dv=std::abs(ve-y)+v.error*(f.unnormalized?1:t->height);
                if(!std::isfinite(du)||!std::isfinite(dv)||du>radius||dv>radius)return {};
            }
            source=t;++samples;break;}
        default:break; // may be part of the omitted color effect, never a coordinate
        }
        if(c.valid&&(!std::isfinite(c.error)||std::any_of(c.at.begin(),c.at.end(),[](double x){return !std::isfinite(x)||std::abs(x)>1e9;})))c={};
    }
    if(!source||samples<4)return {};
    // At least one same-channel sample must actually contribute to each
    // RGB output. Exclude constant fills, masks and channel-only buffers.
    // Speed tier intentionally removes all neighborhood color math
    // (blur, sharpen, tonemapping, etc.), not just the texture reads.
    struct Dependencies {uint8_t lanes=0;bool supported=false;};
    std::vector<Dependencies> live(graph->nodes.size());
    for(size_t i=0;i<graph->nodes.size();++i){
        const auto& n=graph->nodes[i];auto& r=live[i];
        auto get=[&](uint16_t k){return k<i?live[k]:Dependencies{};};
        auto merge=[](Dependencies a,Dependencies b){return Dependencies{uint8_t(a.lanes|b.lanes),a.supported&&b.supported};};
        switch(n.op){
        case Op::literal:r={0,true};break;
        case Op::sample_lane:if(n.b<4&&n.a<i&&graph->nodes[n.a].op==Op::sample)r={uint8_t(1u<<n.b),true};break;
        case Op::abs:case Op::neg:case Op::flush:case Op::sat:case Op::fract:case Op::trunc:case Op::floor:
        case Op::exp2:case Op::log2:case Op::log_clamp:case Op::reciprocal:case Op::reciprocal_clamp:case Op::reciprocal_zero:
        case Op::rsqrt:case Op::rsqrt_clamp:case Op::rsqrt_zero:case Op::sqrt:case Op::sin:case Op::cos:r=get(n.a);break;
        case Op::add:case Op::sub:case Op::mul:case Op::min:case Op::max:
            r=merge(get(n.a),get(n.b));break;
        default:break; // reject input gradients, conditional masks, etc.
        }
    }
    for(unsigned lane=0;lane<3;++lane){
        auto k=graph->color[lane];if(k>=live.size()||!live[k].supported||!(live[k].lanes&(1u<<lane)))return {};
    }
    // Preserve alpha convention: same-source alpha or explicit opaque/
    // transparent literal. No arbitrary alpha compositing is bypassed.
    auto ak=graph->color[3];if(ak>=live.size()||!live[ak].supported)return {};
    const auto& an=graph->nodes[ak];
    uint16_t swizzle=0x688;
    if(an.op==Op::literal&&(an.value==0||an.value==1))swizzle=uint16_t((swizzle&0x1ff)|((an.value==1?5:4)<<9));
    else if(live[ak].lanes!=8)return {};
    if(swizzle!=0x688)source=channel_texture_view(source,swizzle);
    return source->width==w&&source->height==h?source:point_scaled_texture(source,w,h);
}
std::optional<uint32_t> NativeTextureViews::constant_color(const std::shared_ptr<const Texture>& src){
    if(!src||src->depth24||!src->cpu_resident()||!src->pixel_count())return {};
    for(auto it=uniform_textures_.begin();it!=uniform_textures_.end();){
        if(it->source.expired()){it=uniform_textures_.erase(it);continue;}
        if(it->source.lock()==src)return it->color;
        ++it;
    }
    const auto first=src->pixels().front();
    const std::optional<uint32_t> color=std::all_of(src->pixels().begin(),src->pixels().end(),[&](uint32_t c){return c==first;})?
        std::optional<uint32_t>(first):std::nullopt;
    if(uniform_textures_.size()>=64)uniform_textures_.erase(uniform_textures_.begin());
    uniform_textures_.push_back({src,color});return color;
}
std::shared_ptr<const Texture> NativeTextureViews::get(const std::shared_ptr<const Texture>& src,uint16_t channels){
    if(!src||src->depth24)return {};
    if(channels==0x688)return src;
    for(auto it=entries_.begin();it!=entries_.end();){
        if(it->source.expired()){
            bytes_-=texture_storage(*it->view);it=entries_.erase(it);
        }else if(it->channels==channels&&it->source.lock()==src){
            auto entry=std::move(*it);entries_.erase(it);entries_.push_back(std::move(entry));return entries_.back().view;
        }else ++it;
    }
    constexpr size_t budget=4*1024*1024;
    const auto bytes=texture_storage(*src);if(bytes>budget)return {};
    for(unsigned j=0;j<4;++j)if(((channels>>(3*j))&7)>5)return {};
    while(!entries_.empty()&&(entries_.size()>=16||bytes_+bytes>budget)){
        bytes_-=texture_storage(*entries_.front().view);entries_.erase(entries_.begin());
    }
    // A component view of a compact source can be rebound as another
    // certified GXM descriptor without expanding or copying its bytes.
    if(compact_texture(*src)){
        auto image=channel_texture_view(src,channels);
        entries_.push_back({src,channels,image});bytes_+=bytes;return image;
    }
    auto image=std::make_shared<Texture>();image->width=src->width;image->height=src->height;image->rgba.resize(src->pixel_count());
    for(size_t i=0;i<image->rgba.size();++i){
        uint32_t pixel=0,c=src->pixels()[i];
        for(unsigned j=0;j<4;++j){unsigned k=(channels>>(3*j))&7;
            pixel|=(k<4?((c>>(8*k))&255u):k==5?255u:0u)<<(8*j);}
        image->rgba[i]=pixel;
    }
    entries_.push_back({src,channels,image});bytes_+=bytes;return image;
}
std::shared_ptr<const Texture> NativeTextureViews::bake_point(const std::shared_ptr<const Texture>& src,const FragmentPlan& plan){
    if(!src||src->depth24||!src->cpu_resident()||src->pixel_count()>65536||plan.may_discard||plan.fetches.size()!=1||plan.possible_color_mask!=plan.color_mask)return {};
    auto same_plan=[](const FragmentPlan& a,const FragmentPlan& b){
        if(a.color!=b.color||a.color_mask!=b.color_mask||a.nodes.size()!=b.nodes.size())return false;
        // Fetch coordinates are not used by the baked evaluation; matching
        // the complete node graph is conservative, with exact float bits.
        for(size_t i=0;i<a.nodes.size();++i){const auto& x=a.nodes[i];const auto& y=b.nodes[i];
            if(x.op!=y.op||x.a!=y.a||x.b!=y.b||x.c!=y.c||std::memcmp(&x.value,&y.value,4))return false;
        }return true;
    };
    auto bytes=[](const Baked& e){return texture_storage(*e.view)+e.plan.nodes.size()*sizeof(FragmentPlan::Node);};
    for(auto it=baked_.begin();it!=baked_.end();){
        if(it->source.expired()){baked_bytes_-=bytes(*it);it=baked_.erase(it);}
        else if(it->source.lock()==src&&same_plan(it->plan,plan)){
            auto hit=std::move(*it);baked_.erase(it);baked_.push_back(std::move(hit));++bake_hits_;return baked_.back().view;
        }else ++it;
    }
    auto image=std::make_shared<Texture>();image->width=src->width;image->height=src->height;image->rgba.resize(src->pixel_count());
    ShaderVaryings input{};std::vector<float> scratch;
    uint32_t word=0;
    ShaderBindings b{nullptr,&word,nullptr,[](const void* ctx,unsigned,float,float,int,int,bool,float,float){
        const uint32_t c=*static_cast<const uint32_t*>(ctx);
        return ShaderVec{float(c&255)/255,float((c>>8)&255)/255,float((c>>16)&255)/255,float(c>>24)/255};
    }};
    for(size_t i=0;i<src->pixel_count();++i){
        word=src->pixels()[i];auto c=plan.evaluate(b,input,scratch);
        for(auto& x:c)if(std::isnan(x))x=0;
        image->rgba[i]=color_word(c);
    }
    const size_t add=texture_storage(*image)+plan.nodes.size()*sizeof(FragmentPlan::Node);
    while(!baked_.empty()&&(baked_bytes_+add>2*1024*1024||baked_.size()>=16)){
        baked_bytes_-=bytes(baked_.front());baked_.erase(baked_.begin());
    }
    if(add>2*1024*1024)return {};
    baked_.push_back({src,plan,image});baked_bytes_+=add;return image;
}
// Recognize actual output dataflow, not shader hashes. The bounded DAG
// proves both inputs are normalized independent samples, so FTZ/saturate
// wrappers around their nonnegative product/min/max are redundant. No
// dependent sampling, predicate, kill, bias or quantization is guessed.
static NativeLower lower_dual_sample(const Frame& source,const Draw& d,Frame& destination,Draw& lowered,
                                    NativeCapabilities caps,NativeTextureViews* views){
    if(!d.programmable||!d.programmable->pixel||!(caps.texture_combine_mask|caps.texture_combine_flat_mask)||d.alpha_test)return NativeLower::unsupported;
    const auto& p=*d.programmable;
    auto graph=prepare_draw_fragment(p);
    if(!graph||graph->may_discard||graph->fetches.empty()||graph->fetches.size()>2||graph->color_mask!=15)return NativeLower::unsupported;
    if(std::any_of(graph->fetches.begin(),graph->fetches.end(),[](const auto& f){return f.guard!=UINT16_MAX;}))return NativeLower::unsupported;
    using Op=FragmentPlan::Op;
    auto unwrap=[&](uint16_t id,bool sat){
        while(graph->nodes[id].op==Op::flush||(sat&&graph->nodes[id].op==Op::sat))id=graph->nodes[id].a;
        return id;
    };
    std::vector<Lane> lanes(graph->nodes.size());
    for(size_t j=0;j<lanes.size();++j){
        const auto& n=graph->nodes[j];auto& a=lanes[j];
        switch(n.op){
        case Op::literal:a=number(n.value);break;
        case Op::input:
            if(p.varying_mask&(1u<<(n.a/4)))a={Kind::varying,uint8_t(n.a/4),uint8_t(n.a%4),1,0};
            else a=number(0);
            break;
        case Op::flush:a=lanes[n.a];break;
        case Op::neg:a=affine(lanes[n.a],-1,0);break;
        case Op::add:a=add(lanes[n.a],lanes[n.b]);break;
        case Op::sub:a=add(lanes[n.a],affine(lanes[n.b],-1,0));break;
        case Op::mul:a=mul(lanes[n.a],lanes[n.b]);break;
        default:break;
        }
    }
    struct Input {
        uint16_t sample=UINT16_MAX,channels=0;
        Lane u,v;
        Filter filter=Filter::point;
        Address au=Address::clamp,av=Address::clamp;
        std::shared_ptr<const Texture> texture;
    };
    std::array<Input,2> inputs{};
    TextureCombine combine=TextureCombine::none;
    for(unsigned k=0;k<4;++k){
        auto n=graph->nodes[unwrap(graph->color[k],true)];
        TextureCombine op=n.op==Op::mul?TextureCombine::multiply:n.op==Op::min?TextureCombine::minimum:
                          n.op==Op::max?TextureCombine::maximum:TextureCombine::none;
        if(op==TextureCombine::none||(k&&combine!=op))return NativeLower::unsupported;
        combine=op;
        auto a=graph->nodes[unwrap(n.a,false)],b=graph->nodes[unwrap(n.b,false)];
        if(a.op!=Op::sample_lane||b.op!=Op::sample_lane||a.b>3||b.b>3)return NativeLower::unsupported;
        if(a.a>b.a)std::swap(a,b); // all supported operations commute
        const FragmentPlan::Node nodes[]={a,b};
        for(unsigned t=0;t<2;++t){
            auto& in=inputs[t];const auto& lane=nodes[t];
            if(k&&in.sample!=lane.a)return NativeLower::unsupported;
            in.sample=lane.a;in.channels|=uint16_t(lane.b<<(k*3));
        }
    }
    const auto common_w=std::all_of(p.vertices.begin(),p.vertices.end(),[&](const auto& v){return v.position[3]==p.vertices.front().position[3];});
    if(!((caps.texture_combine_mask|(common_w?caps.texture_combine_flat_mask:0))&(1u<<unsigned(combine))))return NativeLower::unsupported;
    for(auto& in:inputs){
        const auto& n=graph->nodes[in.sample];
        if(n.op!=Op::sample)return NativeLower::unsupported;
        const auto& fetch=graph->fetches[n.c];const auto& sampler=p.samplers[fetch.slot];
        if(!sampler.texture||sampler.texture->depth24||sampler.u>Address::mirror_once||sampler.v>Address::mirror_once)return NativeLower::unsupported;
        in.u=affine(lanes[n.a],fetch.unnormalized?1.f/sampler.texture->width:1.f,fetch.ox/sampler.texture->width);
        in.v=affine(lanes[n.b],fetch.unnormalized?1.f/sampler.texture->height:1.f,fetch.oy/sampler.texture->height);
        if(in.u.kind==Kind::invalid||in.v.kind==Kind::invalid)return NativeLower::unsupported;
        auto mag=fetch.mag==3?sampler.filter:Filter(fetch.mag),min=fetch.min==3?sampler.min_filter.value_or(sampler.filter):Filter(fetch.min);
        in.filter=(mag==Filter::linear||min==Filter::linear)?Filter::linear:Filter::point;
        in.au=sampler.u;in.av=sampler.v;
        in.texture=sampler.texture;
        if(in.channels!=0x688){if(!views)return NativeLower::unsupported;in.texture=views->get(in.texture,in.channels);}
        if(!in.texture)return NativeLower::unsupported;
    }
    // Do not silently eliminate an additional live sample operation.
    if(graph->fetches.size()==2&&inputs[0].sample==inputs[1].sample)return NativeLower::unsupported;
    if(d.viewport){auto vp=*d.viewport;if(vp.xs<=0||vp.ys>=0||vp.zs<0||vp.zo<0||vp.zs+vp.zo>1)return NativeLower::unsupported;}
    std::vector<Vertex> vertices;vertices.reserve(p.vertices.size());
    for(const auto& v:p.vertices){
        const auto& q=v.position;
        if(!(q[3]>=1e-5f)||!std::isfinite(q[3])||(d.depth_clamp&&(q[2]<0||q[2]>q[3])))return NativeLower::unsupported;
        Vertex out{q[0],q[1],q[2],0xffffffff,value(inputs[0].u,v),value(inputs[0].v,v),q[3]};
        out.float_rgba={out.u,out.v,value(inputs[1].u,v),value(inputs[1].v,v)};
        for(float x:out.float_rgba)if(!std::isfinite(x)||std::abs(x)>1e6f)return NativeLower::unsupported;
        vertices.push_back(out);
    }
    if(uint64_t(p.first_vertex)+vertices.size()>destination.vertices.size()||
       uint64_t(p.first_vertex)+vertices.size()>source.vertices.size())return NativeLower::unsupported;
    // Stage texture list first, so a budget rejection leaves the frame
    // and the source draw untouched.
    auto textures=destination.textures;
    size_t bytes=destination.texture.rgba.empty()?0:texture_storage(destination.texture);
    for(const auto& t:textures)bytes+=texture_storage(*t);
    uint16_t slots[2]{};
    for(unsigned t=0;t<2;++t){
        auto it=std::find(textures.begin(),textures.end(),inputs[t].texture);
        if(it==textures.end()){
            bytes+=texture_storage(*inputs[t].texture);
            if(textures.size()>=max_frame_textures||bytes>max_texture_bytes)return NativeLower::unsupported;
            textures.push_back(inputs[t].texture);slots[t]=uint16_t(textures.size());
        }else slots[t]=uint16_t(it-textures.begin()+1);
    }
    lowered=d;lowered.programmable.reset();lowered.transform=identity;lowered.material=Material::texture;
    lowered.clip_position=true;lowered.depth_clamp=false;lowered.tinted=false;
    lowered.texture_combine=combine;lowered.texture_slot=slots[0];lowered.second_texture_slot=slots[1];
    lowered.filter=inputs[0].filter;lowered.address_u=inputs[0].au;lowered.address_v=inputs[0].av;
    lowered.second_filter=inputs[1].filter;lowered.second_u=inputs[1].au;lowered.second_v=inputs[1].av;
    destination.textures=std::move(textures);
    std::copy(vertices.begin(),vertices.end(),destination.vertices.begin()+p.first_vertex);
    return NativeLower::supported;
}
// Recognize bounded opaque quadratic combinations of three independent
// texture fetches, with a single source channel per sample/output lane.
// The GPU uses a generic polynomial profile; no guest bytecode or title
// signature is embedded. Reject nonlinear control, dependent coordinates,
// mixed channels and unbounded/cancellation-heavy intermediates.
namespace {
struct Polynomial {
    bool valid=false;
    std::array<int,3> channel{-1,-1,-1};
    std::array<float,10> coeff{};
};
Polynomial poly_constant(float c){
    Polynomial a;a.valid=std::isfinite(c)&&std::abs(c)<=16.f;a.coeff[0]=c;return a;
}
bool poly_check(Polynomial& a){
    float n=0;for(float v:a.coeff)n+=std::abs(v);
    return a.valid=a.valid&&std::isfinite(n)&&n<=16.f;
}
bool poly_channels(Polynomial& a,const Polynomial& b){
    if(!a.valid||!b.valid)return false;
    for(unsigned i=0;i<3;++i){
        if(a.channel[i]>=0&&b.channel[i]>=0&&a.channel[i]!=b.channel[i])return false;
        if(a.channel[i]<0)a.channel[i]=b.channel[i];
    }
    return true;
}
Polynomial poly_add(Polynomial a,const Polynomial& b,float sign=1.f){
    if(!poly_channels(a,b))return {};
    for(unsigned i=0;i<10;++i)a.coeff[i]+=sign*b.coeff[i];
    poly_check(a);return a;
}
Polynomial poly_scale(Polynomial a,float k){
    for(auto& x:a.coeff)x*=k;
    poly_check(a);return a;
}
bool poly_constant_only(const Polynomial& a){
    return a.valid&&std::all_of(a.coeff.begin()+1,a.coeff.end(),[](float x){return x==0;});
}
Polynomial poly_mul(Polynomial a,const Polynomial& b){
    if(!a.valid||!b.valid)return {};
    if(poly_constant_only(a))return poly_scale(b,a.coeff[0]);
    if(poly_constant_only(b))return poly_scale(a,b.coeff[0]);
    if(!std::all_of(a.coeff.begin()+4,a.coeff.end(),[](float x){return x==0;})||
       !std::all_of(b.coeff.begin()+4,b.coeff.end(),[](float x){return x==0;})||!poly_channels(a,b))return {};
    auto x=a.coeff;a.coeff.fill(0);
    a.coeff[0]=x[0]*b.coeff[0];
    for(unsigned j=0;j<3;++j)a.coeff[1+j]=x[0]*b.coeff[1+j]+x[1+j]*b.coeff[0];
    constexpr unsigned pair[3][3]={{4,5,6},{5,7,8},{6,8,9}};
    for(unsigned j=0;j<3;++j)for(unsigned k=0;k<3;++k)a.coeff[pair[j][k]]+=x[1+j]*b.coeff[1+k];
    poly_check(a);return a;
}
std::pair<float,float> poly_range(const Polynomial& a){
    float lo=a.coeff[0],hi=lo;
    for(unsigned i=1;i<10;++i){lo+=std::min(0.f,a.coeff[i]);hi+=std::max(0.f,a.coeff[i]);}
    return {lo,hi};
}
}
static NativeLower lower_triple_sample(const Frame& source,const Draw& d,Frame& destination,Draw& lowered,
                                      NativeCapabilities caps,NativeTextureViews* views){
    if(!d.programmable||!d.programmable->pixel||d.alpha_test||effective_blend_word(d)!=0x00010001)
        return NativeLower::unsupported;
    const auto& p=*d.programmable;
    if(p.vertices.empty())return NativeLower::unsupported;
    const bool common_w=std::all_of(p.vertices.begin(),p.vertices.end(),[&](const auto& v){return v.position[3]==p.vertices.front().position[3];});
    if(!((caps.texture_combine_mask|(common_w?caps.texture_combine_flat_mask:0))&16))return NativeLower::unsupported;
    auto graph=prepare_draw_fragment(p,false);
    if(!graph||graph->may_discard||graph->fetches.size()!=3||graph->color_mask!=15||
       std::any_of(graph->fetches.begin(),graph->fetches.end(),[](const auto& f){return f.guard!=UINT16_MAX;}))return NativeLower::unsupported;
    using Op=FragmentPlan::Op;
    struct Input {
        Lane u,v;Filter filter;Address au,av;uint16_t remap=0;
        std::shared_ptr<const Texture> texture;
    };
    std::array<Input,3> in{};
    std::vector<Lane> coords(graph->nodes.size());
    std::vector<Polynomial> poly(graph->nodes.size());
    std::vector<int> samples(graph->nodes.size(),-1);
    unsigned sampled=0;
    for(size_t j=0;j<graph->nodes.size();++j){
        const auto& n=graph->nodes[j];auto& c=coords[j];auto& r=poly[j];
        switch(n.op){
            case Op::literal:c=number(n.value);r=poly_constant(n.value);break;
            case Op::input:c={Kind::varying,uint8_t(n.a/4),uint8_t(n.a%4),1,0};break;
            case Op::sample:{
                if(sampled>=3)return NativeLower::unsupported;
                const auto& f=graph->fetches[n.c];const auto& s=p.samplers[f.slot];
                if(!s.texture||s.texture->depth24||s.u>Address::mirror_once||s.v>Address::mirror_once)return NativeLower::unsupported;
                auto& a=in[sampled];
                a.u=affine(coords[n.a],f.unnormalized?1.f/s.texture->width:1.f,f.ox/s.texture->width);
                a.v=affine(coords[n.b],f.unnormalized?1.f/s.texture->height:1.f,f.oy/s.texture->height);
                if(a.u.kind==Kind::invalid||a.v.kind==Kind::invalid||a.u.kind==Kind::sample||a.v.kind==Kind::sample)return NativeLower::unsupported;
                a.texture=s.texture;a.au=s.u;a.av=s.v;
                auto mag=f.mag==3?s.filter:Filter(f.mag),min=f.min==3?s.min_filter.value_or(s.filter):Filter(f.min);
                a.filter=mag==Filter::linear||min==Filter::linear?Filter::linear:Filter::point;
                samples[j]=int(sampled++);break;
            }
            case Op::sample_lane:{
                const int sample=samples[n.a];if(sample<0)return NativeLower::unsupported;
                r=poly_constant(0);r.channel[sample]=n.b;r.coeff[1+sample]=1;break;
            }
            case Op::flush:c=coords[n.a];r=poly[n.a];break;
            case Op::neg:c=affine(coords[n.a],-1,0);r=poly_scale(poly[n.a],-1);break;
            case Op::add:c=add(coords[n.a],coords[n.b]);r=poly_add(poly[n.a],poly[n.b]);break;
            case Op::sub:c=add(coords[n.a],affine(coords[n.b],-1,0));r=poly_add(poly[n.a],poly[n.b],-1);break;
            case Op::mul:c=mul(coords[n.a],coords[n.b]);r=poly_mul(poly[n.a],poly[n.b]);break;
            case Op::abs:
                if(poly[n.a].valid){auto q=poly_range(poly[n.a]);if(q.first>=0)r=poly[n.a];else if(q.second<=0)r=poly_scale(poly[n.a],-1);}
                break;
            case Op::sat:
                if(poly[n.a].valid){auto q=poly_range(poly[n.a]);if(q.first>=0&&q.second<=1)r=poly[n.a];else if(q.second<=0)r=poly_constant(0);else if(q.first>=1)r=poly_constant(1);}
                break;
            case Op::max:case Op::min:
                if(poly[n.a].valid&&poly[n.b].valid){
                    auto a=poly_range(poly[n.a]),b=poly_range(poly[n.b]);
                    if(a.first>=b.second)r=n.op==Op::max?poly[n.a]:poly[n.b];
                    else if(b.first>=a.second)r=n.op==Op::max?poly[n.b]:poly[n.a];
                }break;
            default:break;
        }
    }
    if(sampled!=3)return NativeLower::unsupported;
    Draw output=d;output.texture_poly={};
    for(unsigned k=0;k<4;++k){
        auto id=graph->color[k];
        while(graph->nodes[id].op==Op::flush||graph->nodes[id].op==Op::sat)id=graph->nodes[id].a;
        const auto& r=poly[id];if(!r.valid)return NativeLower::unsupported;
        for(unsigned j=0;j<10;++j)output.texture_poly[j][k]=r.coeff[j];
        for(unsigned j=0;j<3;++j)in[j].remap|=uint16_t((r.channel[j]<0?k:unsigned(r.channel[j]))<<(3*k));
    }
    if(d.viewport){const auto vp=*d.viewport;if(vp.xs<=0||vp.ys>=0||vp.zs<0||vp.zo<0||vp.zo+vp.zs>1)return NativeLower::unsupported;}
    std::vector<Vertex> vertices;vertices.reserve(p.vertices.size());
    for(const auto& v:p.vertices){
        const auto& q=v.position;
        if(!(q[3]>=1e-5f)||!std::isfinite(q[3])||(d.depth_clamp&&(q[2]<0||q[2]>q[3])))return NativeLower::unsupported;
        Vertex o{q[0],q[1],q[2],0xffffffff,value(in[0].u,v),value(in[0].v,v),q[3]};
        o.float_rgba={o.u,o.v,value(in[1].u,v),value(in[1].v,v)};
        o.aux_uv={value(in[2].u,v),value(in[2].v,v),0,0};
        for(auto a:{o.float_rgba,o.aux_uv})for(float x:a)if(!std::isfinite(x)||std::abs(x)>1e6f)return NativeLower::unsupported;
        vertices.push_back(o);
    }
    if(uint64_t(p.first_vertex)+vertices.size()>destination.vertices.size()||uint64_t(p.first_vertex)+vertices.size()>source.vertices.size())return NativeLower::unsupported;
    auto textures=destination.textures;size_t bytes=destination.texture.rgba.empty()?0:texture_storage(destination.texture);
    for(const auto& t:textures)bytes+=texture_storage(*t);
    uint16_t slots[3]{};
    for(unsigned j=0;j<3;++j){
        auto& a=in[j];
        if(a.remap!=0x688){if(!views)return NativeLower::unsupported;a.texture=views->get(a.texture,a.remap);if(!a.texture)return NativeLower::unsupported;}
        auto it=std::find(textures.begin(),textures.end(),a.texture);
        if(it==textures.end()){
            bytes+=texture_storage(*a.texture);if(bytes>max_texture_bytes||textures.size()>=max_frame_textures)return NativeLower::unsupported;
            textures.push_back(a.texture);slots[j]=uint16_t(textures.size());
        }else slots[j]=uint16_t(it-textures.begin()+1);
    }
    output.programmable.reset();output.transform=identity;output.material=Material::texture;
    output.clip_position=true;output.depth_clamp=false;output.texture_combine=TextureCombine::triple_poly;
    output.texture_slot=slots[0];output.second_texture_slot=slots[1];output.third_texture_slot=slots[2];
    output.filter=in[0].filter;output.address_u=in[0].au;output.address_v=in[0].av;
    output.second_filter=in[1].filter;output.second_u=in[1].au;output.second_v=in[1].av;
    output.third_filter=in[2].filter;output.third_u=in[2].au;output.third_v=in[2].av;
    destination.textures=std::move(textures);std::copy(vertices.begin(),vertices.end(),destination.vertices.begin()+p.first_vertex);
    lowered=std::move(output);return NativeLower::supported;
}
static NativeLower lower_native_draw_impl(const Frame& source,const Draw& d,Frame& destination,Draw& lowered,
                             NativeCapabilities caps,NativeTextureViews* views,bool baked){
    lowered=d;
    if(!d.programmable)return NativeLower::supported;
    const auto& p=*d.programmable;
    if(p.vertices.empty())return NativeLower::unsupported;
    // A depth/stencil-only draw with no alpha test or kill does not observe
    // the pixel shader color, texture or varying. Reuse the same projected
    // position profile and coverage restrictions as ordinary color draws.
    if(!d.color_mask&&!d.alpha_test&&(!p.pixel||!p.pixel->may_discard)){
        if(d.viewport){auto v=*d.viewport;if(v.xs<=0||v.ys>=0||v.zs<0||v.zo<0||v.zs+v.zo>1)return NativeLower::unsupported;}
        if(uint64_t(p.first_vertex)+p.vertices.size()>destination.vertices.size()||
           uint64_t(p.first_vertex)+p.vertices.size()>source.vertices.size())return NativeLower::unsupported;
        std::vector<Vertex> vertices;vertices.reserve(p.vertices.size());
        for(const auto& v:p.vertices){
            const auto& q=v.position;
            if(!(q[3]>=1e-5f)||!std::isfinite(q[3]))return NativeLower::unsupported;
            const float x=q[0]/q[3],y=q[1]/q[3],z=q[2]/q[3];
            if(!std::isfinite(x)||!std::isfinite(y)||!std::isfinite(z)||
               std::abs(x)>1e6f||std::abs(y)>1e6f||std::abs(z)>1e6f||
               (d.depth_clamp&&(z<0||z>1)))return NativeLower::unsupported;
            vertices.push_back({x,y,z,0xffffffff,0,0});
        }
        std::copy(vertices.begin(),vertices.end(),destination.vertices.begin()+p.first_vertex);
        lowered.programmable.reset();lowered.transform=identity;lowered.material=Material::color;
        lowered.clip_position=false;lowered.float_color=false;lowered.depth_clamp=false;
        lowered.tinted=false;lowered.texture_slot=0;lowered.affine_texture=false;
        lowered.texture_combine=TextureCombine::none;
        return NativeLower::supported;
    }
    auto plan=baked?point_bake_plan(p,d,views):pixel_plan(p);
    if(!baked&&(!plan||std::any_of(plan->color.begin(),plan->color.end(),[](const Lane& a){return a.kind==Kind::invalid;})))
        if(auto graph=compiled_affine_plan(p,views))plan=std::move(graph);
    if(!plan)return NativeLower::unsupported;
    if(plan->always_discard)return NativeLower::invisible;
    if((plan->mask&d.color_mask)!=d.color_mask||((d.alpha_test||plan->kill)&&!(plan->mask&8)))return NativeLower::unsupported;
    unsigned needed=d.color_mask|((d.alpha_test||plan->kill)?8u:0u);
    // The blend equation observes only the enabled channel, plus source
    // alpha when an enabled RGB channel uses an alpha-dependent factor.
    // MIN/MAX ignore factors. Disabled color lanes need not be exported.
    const auto blend=effective_blend_word(d);
    auto alpha_factor=[](unsigned f){return f==6||f==7||f==16;};
    if((d.color_mask&7)&&((blend>>5)&7)!=2&&((blend>>5)&7)!=3&&
       (alpha_factor(blend&31)||alpha_factor((blend>>8)&31)))needed|=8;
    if((plan->mask&needed)!=needed)return NativeLower::unsupported;
    // Stock shaders use float3 position + a matrix. With one common W,
    // dividing every position preserves both raster and interpolator math.
    // Textured varying-W geometry can use the homogeneous UV profile.
    float w=p.vertices.front().position[3];
    if(!(w>=1e-5f)||!std::isfinite(w))return NativeLower::unsupported;
    bool common_w=std::all_of(p.vertices.begin(),p.vertices.end(),[&](const auto& v){return v.position[3]==w;});
    if(d.viewport){auto v=*d.viewport;if(v.xs<=0||v.ys>=0||v.zs<0||v.zo<0||v.zs+v.zo>1)return NativeLower::unsupported;}
    bool textured=false;
    for(unsigned j=0;j<4;++j){
        auto a=plan->color[j];
        if(!(needed&(1u<<j))&&!(d.alpha_test&&j==3))continue;
        if(a.kind==Kind::invalid)return NativeLower::unsupported;
        textured|=a.kind==Kind::sample;
    }
    // Constant alpha comparisons require no fragment kill. The generated
    // alpha shader implements discard when sampled * tinted alpha < cut.
    bool alpha_cut=false;
    std::optional<Depth> compare=d.alpha_test;float cutoff=d.alpha_ref;
    if(plan->kill){
        if(!(plan->kill->alpha==plan->color[3]))return NativeLower::unsupported;
        if(compare&&*compare!=Depth::always&&*compare!=Depth::greater&&*compare!=Depth::greater_equal){
            if(*compare==Depth::never)return NativeLower::invisible;
            return NativeLower::unsupported;
        }
        if(!compare||*compare==Depth::always||plan->kill->cut>cutoff||
           (plan->kill->cut==cutoff&&plan->kill->pass==Depth::greater)){
            compare=plan->kill->pass;cutoff=plan->kill->cut;
        }
    }
    if(compare){
        const auto a=plan->color[3];
        if(a.kind==Kind::constant){
            if(!alpha_pass(*compare,std::clamp(a.bias,0.f,1.f),cutoff))return NativeLower::invisible;
        }else if(*compare==Depth::always){}
        else if(*compare==Depth::never)return NativeLower::invisible;
        else if(a.kind==Kind::sample&&(*compare==Depth::greater_equal||*compare==Depth::greater)){
            if(cutoff>1||(*compare==Depth::greater&&cutoff>=1))return NativeLower::invisible;
            if(cutoff<0||(*compare==Depth::greater_equal&&cutoff==0)){}
            else{
                if(!(common_w?caps.alpha_cut:caps.clip_alpha_cut))return NativeLower::unsupported;
                alpha_cut=true;
            }
        }else return NativeLower::unsupported;
    }
    bool float_color=false;
    if(!textured){
        // Preserve interpolated colors at full precision, and W whenever
        // perspective-correct COLOR is required. Keep the proven packed
        // path for draws that fit it exactly.
        for(unsigned j=0;j<4;++j)if((needed&(1u<<j))&&plan->color[j].kind==Kind::varying){
            if(!common_w)float_color=true;
            for(const auto& v:p.vertices){
                float c=value(plan->color[j],v);
                if(!unit(c))return NativeLower::unsupported;
                if(std::abs(c*255.f-std::round(c*255.f))>1e-4f)float_color=true;
            }
        }
        if(effective_blend_word(d)!=0x00010001)
            for(unsigned j=0;j<4;++j)if((needed&(1u<<j))&&plan->color[j].kind==Kind::constant){
                const float c=std::clamp(plan->color[j].bias,0.f,1.f);
                if(std::abs(c*255.f-std::round(c*255.f))>1e-4f)float_color=true;
            }
        if(float_color&&!caps.float_color)return NativeLower::unsupported;
    }
    const bool clip=(textured&&!common_w)||float_color;
    if(clip&&!float_color&&!caps.clip_uv)return NativeLower::unsupported;
    std::shared_ptr<const Texture> texture;
    ShaderVec tint{1,1,1,1},bias{};uint16_t channels=0;bool affine_texture=false;
    if(textured){
        if(plan->sampler<0)return NativeLower::unsupported;
        const auto& s=p.samplers[plan->sampler];
        texture=plan->baked?plan->baked:s.texture;
        for(unsigned j=0;j<4;++j){
            auto a=plan->color[j];unsigned component=j;
            if(needed&(1u<<j)){
                if(a.kind==Kind::constant){
                    component=5;tint[j]=std::clamp(a.bias,0.f,1.f);
                    if(a.bias==0){component=j;tint[j]=0;}
                }else if(a.kind==Kind::sample&&((unit(a.bias)&&unit(a.bias+a.scale))||
                    (!compare&&!alpha_cut&&effective_blend_word(d)==0x00010001&&
                     (clip?caps.clip_affine_wide:caps.affine_wide)&&std::isfinite(a.bias)&&std::isfinite(a.scale)&&
                     std::abs(a.bias)<=8&&std::abs(a.scale)<=8))){
                    component=a.component;tint[j]=a.scale;bias[j]=a.bias;
                    affine_texture|=a.bias!=0||a.scale<0||a.scale>1;
                }else return NativeLower::unsupported;
            }
            channels|=uint16_t(component<<(3*j));
        }
        if(affine_texture&&(alpha_cut||!(clip?caps.clip_affine_texture:caps.affine_texture)))
            return NativeLower::unsupported;
        if(channels!=0x688){
            if(!views)return NativeLower::unsupported;
            texture=views->get(texture,channels);
            if(!texture)return NativeLower::unsupported;
        }
        lowered.material=Material::texture;
        lowered.filter=plan->filter;lowered.address_u=s.u;lowered.address_v=s.v;
        lowered.tint=tint;lowered.texture_bias=bias;lowered.affine_texture=affine_texture;
        lowered.tinted=tint!=ShaderVec{1,1,1,1}||alpha_cut||affine_texture;
    }else{lowered.material=Material::color;lowered.texture_slot=0;lowered.tinted=false;}
    // Keep lowered vertices transactional: a rejected draw must never
    // alter vertices used by any other draw or fallback.
    std::vector<Vertex> vertices;vertices.reserve(p.vertices.size());
    for(const auto& v:p.vertices){
        const auto& pos=v.position;
        if(!(pos[3]>=1e-5f)||!std::isfinite(pos[3]))return NativeLower::unsupported;
        float x=pos[0]/pos[3],y=pos[1]/pos[3],z=pos[2]/pos[3];
        // Clipping-disabled depth is only representable when all vertex
        // depths are in range; then clipping and clamp give same result.
        if(d.depth_clamp&&(z<0||z>1))return NativeLower::unsupported;
        if(!std::isfinite(x)||!std::isfinite(y)||!std::isfinite(z)||
           std::abs(x)>1e6f||std::abs(y)>1e6f||std::abs(z)>1e6f)return NativeLower::unsupported;
        Vertex out{clip?pos[0]:x,clip?pos[1]:y,clip?pos[2]:z,0xffffffff,0,0,clip?pos[3]:1.f};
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
                if(!float_color&&a.kind==Kind::varying&&std::abs(c[j]*255.f-std::round(c[j]*255.f))>1e-4f)
                    return NativeLower::unsupported;
            }
            out.rgba=color_word(c);out.float_rgba=c;
        }
        vertices.push_back(out);
    }
    if(uint64_t(p.first_vertex)+vertices.size()>destination.vertices.size()||
       uint64_t(p.first_vertex)+vertices.size()>source.vertices.size())return NativeLower::unsupported;
    if(textured){
        auto it=std::find(destination.textures.begin(),destination.textures.end(),texture);
        if(it==destination.textures.end()){
            if(destination.textures.size()>=max_frame_textures)return NativeLower::unsupported;
            size_t bytes=texture_storage(*texture);
            if(!destination.texture.rgba.empty())bytes+=texture_storage(destination.texture);
            for(const auto& item:destination.textures)bytes+=texture_storage(*item);
            if(bytes>max_texture_bytes)return NativeLower::unsupported;
            destination.textures.push_back(texture);lowered.texture_slot=uint16_t(destination.textures.size());
        }else lowered.texture_slot=uint16_t(it-destination.textures.begin()+1);
    }
    std::copy(vertices.begin(),vertices.end(),destination.vertices.begin()+p.first_vertex);
    lowered.programmable.reset();lowered.alpha_test=alpha_cut?compare:std::nullopt;lowered.alpha_ref=cutoff;
    lowered.clip_position=clip;lowered.float_color=float_color;lowered.depth_clamp=false;
    lowered.transform=identity;
    return NativeLower::supported;
}
NativeLower lower_native_draw(const Frame& source,const Draw& d,Frame& destination,Draw& lowered,
                             NativeCapabilities caps,NativeTextureViews* views){
    auto result=lower_native_draw_impl(source,d,destination,lowered,caps,views,false);
    if(result==NativeLower::unsupported&&d.programmable)
        result=lower_dual_sample(source,d,destination,lowered,caps,views);
    if(result==NativeLower::unsupported&&d.programmable)
        result=lower_triple_sample(source,d,destination,lowered,caps,views);
    if(result==NativeLower::unsupported&&d.programmable&&views)
        return lower_native_draw_impl(source,d,destination,lowered,caps,views,true);
    return result;
}

}
