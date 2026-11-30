#include "vita_recomp/xenos_program.hpp"
#include <algorithm>
#include <cmath>
#include <cfloat>
#include <cstring>
#include <stdexcept>

namespace vita_recomp::render {
namespace {
uint32_t reg_or(const GpuRing& ring,uint32_t n,uint32_t fallback=0){
    uint32_t v;return ring.read_register(n,v)?v:fallback;
}
unsigned comp(unsigned sw,unsigned lane){return ((sw>>(2*lane))+lane)&3;}
int sext(uint32_t val,unsigned bits){return int(val)-(val&(1u<<(bits-1))?int(1u<<bits):0);}
float mul(float a,float b){return a&&b?a*b:0.f;}
float saturate(float a){return std::isnan(a)?0.f:std::clamp(a,0.f,1.f);}
float maxf(float a,float b){return a>=b?a:b;}
float minf(float a,float b){return a<b?a:b;}
float flush(float x){return std::fpclassify(x)==FP_SUBNORMAL?std::copysign(0.f,x):x;}
bool vertex_format(unsigned f){switch(f){case 6:case 7:case 16:case 17:case 25:case 26:case 31:case 32:case 33:case 34:case 35:case 36:case 37:case 38:case 57:return true;default:return false;}}
bool validate_op(ShaderProgram& p,const ShaderProgram::Op& i,std::string& error,bool& have_full,bool audit_unpatched){
    auto fail=[&](const char* s){error=s;return false;};
    if(i.fetch){
        unsigned op=i.a&31;
        for(unsigned j=0;j<4;++j)if(((i.b>>(3*j))&7)==6)return fail("invalid fetch swizzle");
        if(op==0&&p.vertex){
            bool mini=(i.b>>30)&1;
            unsigned fmt=(i.b>>16)&63;
            bool placeholder=audit_unpatched&&!mini&&fmt==0&&(i.c&255)==0&&((i.a>>20)&31)==31&&((i.a>>25)&3)==2;
            if((i.b&0x00c00000u)||!(i.a&(1u<<19))||(!vertex_format(fmt)&&!placeholder))return fail("unsupported vertex fetch encoding");
            if(placeholder)p.requires_vertex_patch=true;
            if(mini){if(!have_full)return fail("mini fetch before full fetch");}
            else{
                unsigned selector=(i.a>>25)&3,slot=((i.a>>20)&31)*3+selector;
                if(selector==3||slot>=96)return fail("invalid full fetch stride/slot");
                p.vertex_slots.set(slot);have_full=true;
            }
            return true;
        }
        if(op==1&&!p.vertex){
            // Base-level 2D, explicit or descriptor point/linear filtering.
            // With one level, computed LOD and mip mode cannot select
            // another level. Support signed half-texel XY offsets and
            // unnormalized coordinates; reject register LOD/gradients.
            unsigned mag=(i.b>>12)&3,min=(i.b>>14)&3;
            unsigned aniso=(i.b>>18)&7;
            if(mag==2||min==2||(aniso!=0&&aniso!=7)||
               (i.b&0x60000000u)||(i.c&0x7c003ffdu)||((i.c>>14)&3)!=1)
                return fail("unsupported 2D texture sample state");
            p.texture_mask|=1u<<((i.a>>20)&31);return true;
        }
        return fail("unsupported shader fetch opcode");
    }
    unsigned vop=(i.c>>24)&31,sop=i.a>>26;
    bool ex=i.a&0x8000;
    if(vop>=30||sop==41||sop>50)return fail("unsupported ALU opcode");
    p.may_discard|=(vop>=24&&vop<=27)||(sop>=35&&sop<=39);
    // Relative addressing uses aL=0 without loops; a0 is supported for constants.
    if(ex){
        unsigned dest=i.a&63;
        if((p.vertex&&dest!=62&&dest>=16)||(!p.vertex&&dest!=0))return fail("unsupported shader export");
        if(p.vertex&&dest<16)p.varying_mask|=uint16_t(1u<<dest);
        if(i.a&0x40u)return fail("relative export destination");
    }
    if(p.vertex&&((vop>=24&&vop<=27)||(sop>=35&&sop<=39)))return fail("vertex pixel kill");
    return true;
}
void write_fetch(ShaderVec& dst,const ShaderVec& src,unsigned sw){
    for(unsigned j=0;j<4;++j){
        unsigned c=(sw>>(3*j))&7;
        if(c<4)dst[j]=src[c];else if(c<6)dst[j]=float(c-4);
    }
}
}
std::shared_ptr<const ShaderProgram> decode_program(const GpuRing::Shader& words,bool vertex,std::string& error,bool audit_unpatched){
    error.clear();
    if(!words||words->empty()||words->size()%3||words->size()>4096){error="invalid shader length";return {};}
    auto p=std::make_shared<ShaderProgram>();p->vertex=vertex;
    size_t groups=words->size()/3,first=groups;
    bool have_full=false,ended=false;
    for(size_t g=0;g<first&&!ended;++g){
        auto a=(*words)[3*g],b=(*words)[3*g+1],c=(*words)[3*g+2];
        for(unsigned h=0;h<2;++h){
            uint32_t lo=h?(b>>16)|(c<<16):a,hi=h?c>>16:b&0xffffu;
            unsigned op=hi>>12;
            if(op==0||op==15)continue;
            if(op==12){if(((hi>>9)&3)==3){error="shader memory export";return {};}continue;}
            if(!((op>=1&&op<=6)||op==13||op==14)){error="unsupported shader control flow "+std::to_string(op);return {};}
            unsigned addr=lo&4095,n=(lo>>12)&7,seq=(lo>>16)&4095;
            if(n>6||(n&&(addr<=g||addr+n>groups))||p->ops.size()+n>512){error="invalid shader clause bounds";return {};}
            if(n)first=std::min(first,size_t(addr));
            unsigned kind=op<=2?0:(op==5||op==6)?2:1;
            unsigned condition=kind==1?(hi>>2)&255:0;
            if(kind)condition|=((hi>>10)&1)<<8;
            const bool end=op==2||op==4||op==6||op==14;
            // End under a conditional may fall through to more clauses.
            p->clauses.push_back({uint16_t(p->ops.size()),uint8_t(n),uint8_t(condition&255),uint8_t(kind|((condition&256)?4:0)),end});
            for(unsigned j=0;j<n;++j){
                size_t k=3*(addr+j);ShaderProgram::Op i{(*words)[k],(*words)[k+1],(*words)[k+2],bool(seq&(1u<<(2*j)))};
                if(!validate_op(*p,i,error,have_full,audit_unpatched))return {};
                p->ops.push_back(i);
            }
            if(end&&!kind){ended=true;break;}
        }
    }
    if(!ended){error="shader lacks unconditional end";return {};}
    if(!vertex){
        // Track reads of the initial pixel register file. Conditional
        // clauses/instructions may skip writes, so only full, unconditional
        // overwrites kill a register's initial dependency. Both ALU units
        // read old registers before either writes. No guest-content patterns.
        uint16_t live=0xffff,read=0;
        auto source=[&](unsigned r){if(r<16)read|=live&uint16_t(1u<<r);};
        auto kill=[&](unsigned r){if(r<16)live&=uint16_t(~(1u<<r));};
        for(const auto& clause:p->clauses)for(unsigned k=0;k<clause.count;++k){
            const auto& i=p->ops[clause.first+k];
            const bool unconditional=(clause.kind&3)==0;
            if(i.fetch){
                source((i.a>>5)&63);
                bool all=true;
                for(unsigned j=0;j<4;++j)all&=((i.b>>(3*j))&7)!=7;
                if(unconditional&&!(i.b>>31)&&all)kill((i.a>>12)&63);
                continue;
            }
            unsigned vop=(i.c>>24)&31,sop=i.a>>26,vm=(i.a>>16)&15,sm=(i.a>>20)&15;
            bool ex=i.a&0x8000;
            unsigned mv=ex?vm&~sm:vm,ms=ex?sm&~vm:sm;
            auto src=[&](unsigned n){if((i.c>>(31-n))&1)source((i.c>>(16-8*n))&63);};
            if(mv||(vop>=20&&vop<=27)||vop==29){
                src(0);if(vop<=7||vop>=11)src(1);
                if((vop>=11&&vop<=14)||vop==17)src(2);
            }
            if(sop>=42&&sop<=47)source((sop&1)|((i.c>>28)&2)|(i.b&0x3c));
            else if(sop!=50&&sop!=33)src(2);
            if(!ex&&unconditional&&!(i.b&(1u<<28))){
                if(mv==15)kill(i.a&63);
                if(ms==15)kill((i.a>>8)&63);
            }
        }
        p->input_read_mask=read;
    }
    return p;
}
ShaderUniforms shader_uniforms(const GpuRing& r,bool vertex){
    ShaderUniforms u;
    const uint32_t defaults=(255u<<12)|(vertex?0u:256u);
    uint32_t info=reg_or(r,vertex?0x2307u:0x2308u,defaults);
    unsigned base=info&511,count=((info>>12)&511)+1;
    for(unsigned i=0;i<count&&base+i<512;++i)for(unsigned j=0;j<4;++j){
        auto bits=reg_or(r,0x4000+4*(base+i)+j);
        std::memcpy(&u.values[i][j],&bits,4);
    }
    for(unsigned i=0;i<8;++i)u.booleans[i]=reg_or(r,0x4900+i);
    return u;
}
ShaderResult execute_program(const ShaderProgram& p,const ShaderBindings& bindings,uint32_t vertex_index,const ShaderVaryings* in){
    if(p.requires_vertex_patch)throw std::invalid_argument("offline vertex shader needs runtime fetch patching");
    if(!bindings.uniforms)throw std::invalid_argument("shader uniforms missing");
    const auto& u=*bindings.uniforms;
    std::array<ShaderVec,64> r{};
    if(p.vertex)r[0][0]=float(vertex_index);
    else if(in)for(unsigned j=0;j<16;++j)if(p.input_read_mask&(1u<<j))r[j]=(*in)[j];
    ShaderResult result;
    bool predicate=false,have_full=false;
    int address=0;
    uint32_t last_index=0,last_slot=0,last_stride=0;
    float previous=0;
    auto constant=[&](int n,unsigned c){return n>=0&&n<512?u.values[unsigned(n)][c]:0.f;};
    for(const auto& clause:p.clauses){
        unsigned kind=clause.kind&3;bool cond=(clause.kind&4)!=0;
        if(kind==1&&bool((u.booleans[clause.condition>>5]>>(clause.condition&31))&1)!=cond)continue;
        if(kind==2&&predicate!=cond)continue;
        for(unsigned ni=0;ni<clause.count;++ni){
            const auto& i=p.ops[clause.first+ni];
            if(i.fetch){
                if((i.b>>31)&&predicate!=bool(i.c>>31))continue;
                ShaderVec val{};
                if((i.a&31)==0){
                    bool mini=(i.b>>30)&1;
                    if(!mini){
                        float idx=r[(i.a>>5)&63][i.a>>30];
                        idx=std::floor(idx+((i.b&(1u<<15))?.5f:0.f));
                        if(!std::isfinite(idx)||idx<0||idx>16777215)throw std::invalid_argument("vertex fetch index");
                        last_index=uint32_t(idx);last_stride=(i.c&255)*4;
                        last_slot=((i.a>>20)&31)*3+((i.a>>25)&3);have_full=true;
                    }
                    if(!have_full||!bindings.vertex_fetch)throw std::invalid_argument("missing vertex fetch resource");
                    // Callback returns unswizzled source lanes.
                    val=bindings.vertex_fetch(bindings.context,last_slot,last_index,last_stride,sext((i.c>>8)&0x7fffff,23)*4,(i.b>>16)&63,(i.b>>12)&7,int8_t(sext((i.b>>24)&63,6)));
                }else{
                    if(!bindings.texture_fetch)throw std::invalid_argument("missing texture resource");
                    const auto& coord=r[(i.a>>5)&63];
                    val=bindings.texture_fetch(bindings.context,(i.a>>20)&31,coord[(i.a>>26)&3],coord[(i.a>>28)&3],(i.b>>12)&3,(i.b>>14)&3,
                        bool(i.a&(1u<<25)),.5f*sext((i.c>>16)&31,5),.5f*sext((i.c>>21)&31,5));
                }
                write_fetch(r[(i.a>>12)&63],val,i.b&4095);continue;
            }
            if((i.b&(1u<<28))&&predicate!=bool((i.b>>27)&1))continue;
            unsigned vop=(i.c>>24)&31,sop=i.a>>26,vm=(i.a>>16)&15,sm=(i.a>>20)&15;
            bool ex=i.a&0x8000;unsigned maskv=ex?vm&~sm:vm,masks=ex?sm&~vm:sm;
            auto temp=[&](unsigned n){return bool((i.c>>(31-n))&1);};
            auto raw=[&](unsigned n){return (i.c>>(16-8*n))&255;};
            auto sw=[&](unsigned n){return (i.b>>(16-8*n))&255;};
            auto neg=[&](unsigned n){return bool((i.b>>(26-n))&1);};
            auto cidx=[&](unsigned n){
                unsigned preceding=0;
                for(unsigned j=0;j<n;++j)preceding+=!temp(j);
                bool rel=(i.b>>(preceding?30:31))&1;
                return int(raw(n))+((rel&&(i.b&(1u<<29)))?address:0);
            };
            auto src=[&](unsigned n,unsigned lane){
                unsigned k=comp(sw(n),lane);float v=temp(n)?r[raw(n)&63][k]:constant(cidx(n),k);
                if(temp(n)?(raw(n)&128):(i.a&128))v=std::abs(v);
                return neg(n)?-flush(v):flush(v);
            };
            ShaderVec vec{};
            bool new_pred=predicate;int new_address=address;
            if(maskv||(vop>=20&&vop<=27)||vop==29){
                ShaderVec a{},b{},c{};
                for(unsigned j=0;j<4;++j){a[j]=src(0,j);if(vop<=7||vop>=11)b[j]=src(1,j);if((vop>=11&&vop<=14)||vop==17)c[j]=src(2,j);}
                if(vop<=14)for(unsigned j=0;j<4;++j){
                    float x=a[j],y=b[j],z=c[j];
                    switch(vop){case 0:vec[j]=x+y;break;case 1:vec[j]=mul(x,y);break;case 2:vec[j]=maxf(x,y);break;case 3:vec[j]=minf(x,y);break;
                    case 4:vec[j]=float(x==y);break;case 5:vec[j]=float(x>y);break;case 6:vec[j]=float(x>=y);break;case 7:vec[j]=float(x!=y);break;
                    case 8:vec[j]=x-std::floor(x);break;case 9:vec[j]=std::trunc(x);break;case 10:vec[j]=std::floor(x);break;
                    case 11:vec[j]=mul(x,y)+z;break;case 12:vec[j]=x==0?y:z;break;case 13:vec[j]=x>=0?y:z;break;case 14:vec[j]=x>0?y:z;break;}
                }else if(vop<=17){
                    unsigned n=vop==15?4:vop==16?3:2;float d=0;
                    for(unsigned j=0;j<n;++j)d+=mul(a[j],b[j]);
                    if(vop==17)d+=c[0];
                    vec.fill(d);
                }else if(vop==18){
                    // Cube coordinate ALU is independent of cube sampling.
                    float x=a[2],y=a[3],z=a[0],ax=std::abs(x),ay=std::abs(y),az=std::abs(z);
                    if(az>=ax&&az>=ay)vec={-y,z<0?-x:x,2*z,z<0?5.f:4.f};
                    else if(ay>=ax)vec={y<0?-z:z,x,2*y,y<0?3.f:2.f};
                    else vec={-y,x<0?z:-z,2*x,x<0?1.f:0.f};
                }else if(vop==19){
                    float v=a[0]>=a[1]&&a[0]>=a[2]&&a[0]>=a[3]?a[0]:
                        a[1]>=a[2]&&a[1]>=a[3]?a[1]:a[2]>=a[3]?a[2]:a[3];
                    vec.fill(v);
                }
                else if(vop>=20&&vop<=23){
                    auto cmp=[&](float x){return vop==20?x==0:vop==21?x!=0:vop==22?x>0:x>=0;};
                    new_pred=a[3]==0&&cmp(b[3]);vec.fill(a[0]==0&&cmp(b[0])?0.f:a[0]+1);
                }else if(vop>=24&&vop<=27){
                    bool k=false;for(unsigned j=0;j<4;++j)k|=vop==24?a[j]==b[j]:vop==25?a[j]>b[j]:vop==26?a[j]>=b[j]:a[j]!=b[j];
                    if(k)result.discarded=true;
                    vec.fill(float(k));
                }else if(vop==28)vec={1,mul(a[1],b[1]),a[2],b[3]};
                else if(vop==29){new_address=int(std::floor(std::clamp(std::isnan(a[3])?0.f:a[3],-256.f,255.f)+.5f));for(unsigned j=0;j<4;++j)vec[j]=maxf(a[j],b[j]);}
                else throw std::invalid_argument("unsupported vector ALU");
            }
            float x=0,y=0,s=previous;
            if(sop>=42&&sop<=47){
                unsigned t=(sop&1)|((i.c>>28)&2)|(sw(2)&0x3c);
                x=constant(cidx(2),comp(sw(2),3));y=r[t][comp(sw(2),0)];
                if(i.a&128){x=std::abs(x);y=std::abs(y);}
                if(neg(2)){x=-x;y=-y;}
                x=flush(x);y=flush(y);
            }else if(sop!=50&&sop!=33){x=src(2,3);y=src(2,0);}
            switch(sop){
                case 0:case 44:case 45:s=x+y;break;case 1:s=x+previous;break;
                case 2:case 42:case 43:s=mul(x,y);break;case 3:s=mul(x,previous);break;
                case 4:s=previous==-FLT_MAX||!std::isfinite(previous)||!std::isfinite(y)||y<=0?-FLT_MAX:mul(x,previous);break;
                case 5:s=maxf(x,y);break;case 6:s=minf(x,y);break;
                case 7:s=float(x==0);break;case 8:s=float(x>0);break;case 9:s=float(x>=0);break;case 10:s=float(x!=0);break;
                case 11:s=x-std::floor(x);break;case 12:s=std::trunc(x);break;case 13:s=std::floor(x);break;case 14:s=std::exp2(x);break;
                case 15:s=std::log2(x);if(s==-INFINITY)s=-FLT_MAX;break;case 16:s=std::log2(x);break;
                case 17:case 18:case 19:case 20:case 21:case 22:
                    s=1.f/(sop>=20?std::sqrt(x):x);
                    if(std::isinf(s)){if(sop==17||sop==20)s=std::copysign(FLT_MAX,s);else if(sop==18||sop==21)s=std::copysign(0.f,s);}break;
                case 23:case 24:new_address=int(std::floor(std::clamp(std::isnan(x)?0.f:x,-256.f,255.f)+(sop==23?.5f:0.f)));s=maxf(x,y);break;
                case 25:case 46:case 47:s=x-y;break;case 26:s=x-previous;break;
                case 27:case 28:case 29:case 30:new_pred=sop==27?x==0:sop==28?x!=0:sop==29?x>0:x>=0;s=float(!new_pred);break;
                case 31:new_pred=x==1;s=new_pred?0.f:x==0?1.f:x;break;
                case 32:s=x-1;new_pred=s<=0;if(new_pred)s=0;break;case 33:new_pred=false;s=FLT_MAX;break;
                case 34:new_pred=x==0;s=new_pred?0.f:x;break;
                case 35:case 36:case 37:case 38:case 39:s=float(sop==35?x==0:sop==36?x>0:sop==37?x>=0:sop==38?x!=0:x==1);if(s)result.discarded=true;break;
                case 40:s=std::sqrt(x);break;case 48:s=std::sin(x);break;case 49:s=std::cos(x);break;case 50:break;
                default:throw std::invalid_argument("unsupported scalar ALU");
            }
            // Both units read the pre-instruction register file, then commit
            // vector writes followed by scalar writes. Scalar previous is
            // retained before clamp, even when no scalar destination is written.
            previous=s;predicate=new_pred;address=new_address;
            if(i.a&(1u<<24))for(auto& n:vec)n=saturate(n);
            if(i.a&(1u<<25))s=saturate(s);
            if(ex){
                unsigned dest=i.a&63;
                auto& out=p.vertex?(dest==62?result.vertex.position:result.vertex.varying[dest]):result.color;
                unsigned zero=(i.a&0x4000)?15u&~(vm|sm):0,one=vm&sm;
                unsigned mask=maskv|masks|zero|one;
                for(unsigned j=0;j<4;++j){unsigned bit=1u<<j;if(maskv&bit)out[j]=vec[j];else if(masks&bit)out[j]=s;else if(one&bit)out[j]=1;else if(zero&bit)out[j]=0;}
                if(p.vertex&&dest==62)result.position_mask|=uint8_t(mask);
                else if(!p.vertex)result.color_mask|=uint8_t(mask);
            }else{
                auto& v=r[i.a&63];auto& sd=r[(i.a>>8)&63];
                for(unsigned j=0;j<4;++j)if(maskv&(1u<<j))v[j]=vec[j];
                for(unsigned j=0;j<4;++j)if(masks&(1u<<j))sd[j]=s;
            }
            if(result.discarded)return result;
        }
        if(clause.end)break;
    }
    return result;
}
}
