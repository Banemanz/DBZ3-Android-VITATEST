#include "vita_recomp/kernel_format.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace vita_recomp {
namespace {
constexpr size_t max_format=4096,max_output=65536,max_field=8192,max_args=256;
struct InvalidFormat {};
void require(bool b){if(!b)throw InvalidFormat{};}
uint32_t checked(uint32_t p,uint64_t off,unsigned bytes){
    if(uint64_t(p)+off+bytes>GuestMemory::address_limit)throw Fault(FaultCode::range,p,bytes);
    return p+uint32_t(off);
}
std::u16string read_text(const GuestMemory& m,uint32_t p,bool wide,size_t n,bool require_nul){
    if(!p)return u"(null)";
    std::u16string s;
    for(size_t i=0;i<n;++i){
        auto a=checked(p,i*(wide?2:1),wide?2:1);
        auto c=wide?m.load<uint16_t>(a):m.load<uint8_t>(a);
        if(!c)return s;
        s.push_back(char16_t(c));
    }
    require(!require_nul);return s;
}
struct Args {
    const GuestMemory& m;
    const std::array<uint64_t,8>& registers;
    uint32_t sp,va;
    size_t index;
    bool array;
    uint64_t next(){
        require(index<max_args);
        auto i=index++;
        if(array){require(va!=0);return m.load<uint64_t>(checked(va,i*8,8));}
        if(i<registers.size())return registers[i];
        // PPC64 parameter save slots: the right-justified 32-bit ninth
        // argument is at SP+0x54. The entire 64-bit slot starts at 0x50.
        return m.load<uint64_t>(checked(sp,0x50+(i-8)*8,8));
    }
};
bool in(char16_t c,const char* s){return c&&c<128&&std::strchr(s,char(c));}
bool digit(char16_t c){return c>=u'0'&&c<=u'9';}
enum class Size {normal,h,hh,l,ll,w};
struct Spec {
    bool left=false,plus=false,space=false,zero=false,alternate=false;
    int width=0,precision=-1;
    Size size=Size::normal;
    char16_t conversion=0;
    std::string pattern(char c,bool integer=false)const{
        std::string s="%";
        if(left)s+='-';
        if(plus)s+='+';
        if(space)s+=' ';
        if(zero)s+='0';
        if(alternate)s+='#';
        if(width)s+=std::to_string(width);
        if(precision>=0)s+='.'+std::to_string(precision);
        if(integer)s+="ll";
        return s+c;
    }
};
Spec parse(const std::u16string& fmt,size_t& i,Args& args){
    Spec s;
    while(i<fmt.size()&&in(fmt[i],"-+ 0#")){
        switch(fmt[i++]){case u'-':s.left=true;break;case u'+':s.plus=true;break;
            case u' ':s.space=true;break;case u'0':s.zero=true;break;case u'#':s.alternate=true;break;}
    }
    auto number=[&](){
        int value=0;
        while(i<fmt.size()&&digit(fmt[i])){value=value*10+(fmt[i++]-u'0');require(value<=int(max_field));}
        return value;
    };
    if(i<fmt.size()&&fmt[i]==u'*'){
        ++i;int64_t w=int32_t(args.next());
        if(w<0){s.left=true;w=-w;}
        require(w<=int64_t(max_field));s.width=int(w);
    }else s.width=number();
    if(i<fmt.size()&&fmt[i]==u'.'){
        ++i;
        if(i<fmt.size()&&fmt[i]==u'*'){++i;s.precision=int32_t(args.next());if(s.precision<0)s.precision=-1;}
        else s.precision=number();
        require(s.precision<=int(max_field));
    }
    if(i<fmt.size()){
        switch(fmt[i]){
        case u'h':++i;s.size=Size::h;if(i<fmt.size()&&fmt[i]==u'h'){++i;s.size=Size::hh;}break;
        case u'l':++i;s.size=Size::l;if(i<fmt.size()&&fmt[i]==u'l'){++i;s.size=Size::ll;}break;
        case u'w':++i;s.size=Size::w;break;
        case u'I':
            ++i;
            if(fmt.compare(i,2,u"64")==0){i+=2;s.size=Size::ll;}
            else if(fmt.compare(i,2,u"32")==0){i+=2;s.size=Size::l;}
            else s.size=Size::l; // guest pointer width
            break;
        case u'z':case u't':++i;s.size=Size::l;break;
        default:break;
        }
    }
    require(i<fmt.size());s.conversion=fmt[i++];return s;
}
template<class T> std::u16string numeric(const Spec& s,char conversion,T value,bool integer=false){
    auto pattern=s.pattern(conversion,integer);
    // Only normalized, typed directives reach snprintf. No %n or guest
    // pointer is ever forwarded to the host variadic ABI.
    auto n=std::snprintf(nullptr,0,pattern.c_str(),value);
    require(n>=0&&n<=int(max_output));
    std::vector<char> bytes(size_t(n)+1);
    require(std::snprintf(bytes.data(),bytes.size(),pattern.c_str(),value)==n);
    std::u16string out;out.reserve(size_t(n));
    for(int i=0;i<n;++i)out.push_back(uint8_t(bytes[size_t(i)]));
    return out;
}
std::u16string format(const GuestMemory& m,uint32_t address,bool wide,Args& args){
    require(address!=0);
    auto fmt=read_text(m,address,wide,max_format,true);
    std::u16string result;
    auto append=[&](const std::u16string& s){
        require(s.size()<=max_output-result.size());
        if(!wide)for(auto c:s)require(c<=255);
        result+=s;
    };
    for(size_t i=0;i<fmt.size();){
        auto c=fmt[i++];
        if(c!=u'%'){append({c});continue;}
        if(i<fmt.size()&&fmt[i]==u'%'){++i;append(u"%");continue;}
        auto s=parse(fmt,i,args);
        c=s.conversion;
        std::u16string text;
        if(in(c,"sScC")){
            bool w=s.size==Size::l||s.size==Size::w?true:
                   s.size==Size::h||s.size==Size::hh?false:wide^(c==u'S'||c==u'C');
            require(s.size!=Size::ll);
            auto value=uint32_t(args.next());
            if(c==u's'||c==u'S'){
                const auto max=s.precision<0?max_output:size_t(s.precision);
                text=read_text(m,value,w,max,s.precision<0);
                if(text.size()>max)text.resize(max);
            }else text.push_back(w?char16_t(value):char16_t(uint8_t(value)));
            auto padding=size_t(s.width)>text.size()?size_t(s.width)-text.size():0;
            if(!s.left)append(std::u16string(padding,u' '));
            append(text);if(s.left)append(std::u16string(padding,u' '));
        }else if(in(c,"diuoxX")){
            auto v=args.next();bool sign=c==u'd'||c==u'i';
            if(sign){
                auto n=s.size==Size::ll?int64_t(v):s.size==Size::hh?int64_t(int8_t(v)):
                       s.size==Size::h?int64_t(int16_t(v)):int64_t(int32_t(v));
                append(numeric(s,char(c),static_cast<long long>(n),true));
            }else{
                auto n=s.size==Size::ll?v:s.size==Size::hh?uint64_t(uint8_t(v)):
                       s.size==Size::h?uint64_t(uint16_t(v)):uint64_t(uint32_t(v));
                append(numeric(s,char(c),static_cast<unsigned long long>(n),true));
            }
        }else if(in(c,"fFeEgGaA")){
            require(s.size==Size::normal||s.size==Size::l);
            auto bits=args.next();double v;std::memcpy(&v,&bits,sizeof(v));
            append(numeric(s,char(c),v));
        }else if(c==u'p'){
            // Xbox pointers are 32 bit, MS-style uppercase hex.
            auto v=uint32_t(args.next());
            if(s.precision<0)s.precision=8;
            s.plus=s.space=false;
            append(numeric(s,'X',static_cast<unsigned long long>(v),true));
        }else throw InvalidFormat{}; // including %n, positional or unknown
    }
    return result;
}
void write_text(GuestMemory& m,uint32_t p,const std::u16string& s,size_t count,bool nul,bool wide){
    require(p!=0);
    const size_t bytes=(count+size_t(nul))*(wide?2:1);
    if(!bytes)return;
    checked(p,0,unsigned(bytes));
    std::vector<uint8_t> out(bytes);
    for(size_t i=0;i<count;++i)if(wide){
        out[i*2]=uint8_t(s[i]>>8);out[i*2+1]=uint8_t(s[i]);
    }else out[i]=uint8_t(s[i]);
    m.write(p,out.data(),out.size());
}
}
bool KernelFormat::supports(uint16_t id) noexcept {
    switch(id){case 0x3:case 0x13a:case 0x13b:case 0x14d:case 0x14e:case 0x14f:case 0x150:case 0x151:return true;default:return false;}
}
uint32_t KernelFormat::invoke(uint16_t id,const std::array<uint64_t,8>& r,uint32_t sp){
    const bool debug=id==3,count_only=id==0x14f,wide=count_only||id==0x150||id==0x151;
    const bool bounded=id==0x13a||id==0x14d||id==0x150;
    const bool array=id>=0x14d;
    const uint32_t dest=debug||count_only?0:uint32_t(r[0]);
    const uint32_t fmt=uint32_t(r[debug||count_only?0:bounded?2:1]);
    const int32_t capacity=bounded?int32_t(r[1]):int32_t(max_output+1);
    const uint32_t va=array?uint32_t(r[count_only?1:bounded?3:2]):0;
    Args args{memory_,r,sp,va, array?0u:debug?1u:bounded?3u:2u,array};
    try{
        require(debug||count_only||(dest&&capacity>0));
        if(debug&&!fmt)return 0;
        auto result=format(memory_,fmt,wide,args);
        if(debug){
            std::string text;for(auto c:result)text.push_back(char(c));
            if(!text.empty())std::fwrite(text.data(),1,text.size(),stderr);
            return 0;
        }
        if(count_only)return uint32_t(result.size());
        const size_t count=std::min(result.size(),size_t(capacity));
        const bool nul=result.size()<size_t(capacity);
        write_text(memory_,dest,result,count,nul,wide);
        if(bounded&&result.size()>size_t(capacity)&&id==0x13a)return UINT32_MAX;
        return uint32_t(result.size());
    }catch(const InvalidFormat&){
        if(dest&&capacity>0)write_text(memory_,dest,u"",0,true,wide);
        return debug?0xc000000d:UINT32_MAX;
    }
}
}
