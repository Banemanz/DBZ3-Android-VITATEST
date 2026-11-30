#include "vita_recomp/native_lower.hpp"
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
// Transfer a wider class of shaders to ordinary GXM point sampling without
// inventing an approximate program: prove output depends on one texel
// only, and bake that exact pixel expression into an immutable view.
// Linear filtering would not commute with nonlinear arithmetic, and
// pre-quantization would not commute with blending or alpha testing.
std::optional<PixelPlan> point_bake_plan(const ProgrammableDraw& p,const Draw& d,NativeTextureViews* views){
    if(!views||!p.pixel||d.alpha_test||effective_blend_word(d)!=0x00010001)return {};
    auto compiled=prepare_fragment(*p.pixel,p.uniforms);
    if(!compiled||compiled->fetches.size()!=1)return {};
    const auto& f=compiled->fetches[0];const auto& s=p.samplers[f.slot];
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
                    case Op::select_eq:case Op::select_ge:case Op::select_gt:raw_input[j]=raw_input[j]||raw_input[n.c];[[fallthrough]];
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
bool native_needs_depth(const Draw& d) noexcept{
    return native_writes_depth(d)||d.depth!=Depth::always||
           d.stencil_front.test!=Depth::always||d.stencil_back.test!=Depth::always;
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
    auto image=std::make_shared<Texture>();image->width=src->width;image->height=src->height;image->rgba.resize(src->rgba.size());
    for(size_t i=0;i<image->rgba.size();++i){
        uint32_t pixel=0,c=src->rgba[i];
        for(unsigned j=0;j<4;++j){unsigned k=(channels>>(3*j))&7;
            pixel|=(k<4?((c>>(8*k))&255u):k==5?255u:0u)<<(8*j);}
        image->rgba[i]=pixel;
    }
    entries_.push_back({src,channels,image});bytes_+=bytes;return image;
}
std::shared_ptr<const Texture> NativeTextureViews::bake_point(const std::shared_ptr<const Texture>& src,const FragmentPlan& plan){
    if(!src||src->depth24||src->rgba.size()>65536||plan.fetches.size()!=1)return {};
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
    auto image=std::make_shared<Texture>();image->width=src->width;image->height=src->height;image->rgba.resize(src->rgba.size());
    ShaderVaryings input{};std::vector<float> scratch;
    uint32_t word=0;
    ShaderBindings b{nullptr,&word,nullptr,[](const void* ctx,unsigned,float,float,int,int,bool,float,float){
        const uint32_t c=*static_cast<const uint32_t*>(ctx);
        return ShaderVec{float(c&255)/255,float((c>>8)&255)/255,float((c>>16)&255)/255,float(c>>24)/255};
    }};
    for(size_t i=0;i<src->rgba.size();++i){
        word=src->rgba[i];auto c=plan.evaluate(b,input,scratch);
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
static NativeLower lower_native_draw_impl(const Frame& source,const Draw& d,Frame& destination,Draw& lowered,
                             NativeCapabilities caps,NativeTextureViews* views,bool baked){
    lowered=d;
    if(!d.programmable)return NativeLower::supported;
    const auto& p=*d.programmable;
    auto plan=baked?point_bake_plan(p,d,views):pixel_plan(p);
    if(!plan)return NativeLower::unsupported;
    if(plan->always_discard)return NativeLower::invisible;
    if((plan->mask&d.color_mask)!=d.color_mask||((d.alpha_test||plan->kill)&&!(plan->mask&8)))return NativeLower::unsupported;
    const unsigned needed=(d.color_mask&&effective_blend_word(d)!=0x00010001?15u:d.color_mask)|((d.alpha_test||plan->kill)?8u:0u);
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
                }else if(a.kind==Kind::sample&&unit(a.bias)&&unit(a.bias+a.scale)){
                    component=a.component;tint[j]=a.scale;bias[j]=a.bias;
                    affine_texture|=a.bias!=0||a.scale<0;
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
    if(result==NativeLower::unsupported&&d.programmable&&views)
        return lower_native_draw_impl(source,d,destination,lowered,caps,views,true);
    return result;
}

}
