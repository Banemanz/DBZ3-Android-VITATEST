#include "vita_recomp/kernel_rtl.hpp"
#include <algorithm>
#include <limits>
namespace vita_recomp {
namespace {
constexpr uint32_t invalid=0xc000000d,no_memory=0xc0000017,overflow=0x80000005;
void bounds(uint32_t a,uint64_t size){
    if(uint64_t(a)+size>GuestMemory::address_limit)throw Fault(FaultCode::range,a,size_t(size));
}
uint8_t fold(uint8_t c){return c>='A'&&c<='Z'?uint8_t(c+32):c;}
void utf8(std::string& s,uint32_t c){
    if(c<0x80)s+=char(c);
    else if(c<0x800){s+=char(0xc0|(c>>6));s+=char(0x80|(c&63));}
    else if(c<0x10000){s+=char(0xe0|(c>>12));s+=char(0x80|((c>>6)&63));s+=char(0x80|(c&63));}
    else{s+=char(0xf0|(c>>18));s+=char(0x80|((c>>12)&63));s+=char(0x80|((c>>6)&63));s+=char(0x80|(c&63));}
}
// Gregorian dates. 1601-01-01 is Monday; all math is integral and independent
// of host timezone/32-bit time_t.
bool leap(uint32_t y){return y%4==0&&(y%100!=0||y%400==0);}
uint32_t month_days(uint32_t y,uint32_t m){
    constexpr uint32_t days[]={31,28,31,30,31,30,31,31,30,31,30,31};return days[m-1]+(m==2&&leap(y));
}
uint64_t year_days(uint32_t y){uint64_t v=y-1;return v*365+v/4-v/100+v/400;}
constexpr uint64_t ticks_day=864000000000ull;
uint32_t dos_error(uint32_t s){
    // Standard mappings for actual statuses emitted by this kernel.
    switch(s){
        case 0:return 0;case 0x102:return 1460;case 0x103:return 997;
        case 0x80000005:return 234;case 0x80000006:return 18;
        case 0xc0000001:return 31;case 0xc0000002:return 1;case 0xc0000003:case 0xc0000004:return 24;
        case 0xc0000005:return 998;case 0xc0000008:return 6;case 0xc000000d:return 87;
        case 0xc000000f:return 2;case 0xc0000011:return 38;case 0xc0000017:return 8;
        case 0xc0000022:return 5;case 0xc0000023:return 122;case 0xc0000024:return 6;
        case 0xc0000033:return 123;case 0xc0000034:return 2;case 0xc00000a0:return 487;
        case 0xc00000bb:return 50;case 0xc000012b:return 298;case 0xc0000185:return 1117;
        default:return 317; // no matching message-table entry
    }
}
}
bool KernelRtl::invoke(uint16_t id,const KernelArgs& a,KernelObjects::Result& r){
    r={};
    switch(id){
        case 0x11d:{
            auto length=[&](uint32_t p,uint32_t n){
                if(n!=65535)return n;
                uint32_t i=0;for(;i<65535;++i){bounds(p,uint64_t(i)+1);if(!memory_.load<uint8_t>(p+i))break;}return i;
            };
            uint32_t len=std::min(length(a[0],a[1]),length(a[2],a[3]));
            bounds(a[0],len);bounds(a[2],len);
            for(uint32_t i=0;i<len;++i){
                uint8_t x=memory_.load<uint8_t>(a[0]+i),y=memory_.load<uint8_t>(a[2]+i);
                if(a[4]){x=fold(x);y=fold(y);}
                if(x!=y){r.value=uint32_t(int32_t(x)-int32_t(y));break;}
                if(!x)break;
            }break;}
        case 0x133:{
            const uint32_t n=std::min(a[1]/2,a[4]);
            bounds(a[0],uint64_t(n)*2);bounds(a[3],n);
            if(a[2])memory_.check_write(a[2],4,4);
            for(uint32_t i=0;i<n;++i)memory_.store<uint16_t>(a[0]+2*i,memory_.load<uint8_t>(a[3]+i));
            if(a[2])memory_.store<uint32_t>(a[2],n*2);
            break;}
        case 0x142:{
            if(!a[0]||!a[1]){r.value=invalid;break;}
            memory_.check_write(a[0],8,4);
            uint32_t len=memory_.load<uint16_t>(a[1]),max=memory_.load<uint16_t>(a[1]+2),src=memory_.load<uint32_t>(a[1]+4);
            if((len&1)||len>max){r.value=invalid;break;}
            bounds(src,len);std::string result;
            for(uint32_t i=0;i<len;i+=2){
                uint32_t c=memory_.load<uint16_t>(src+i);
                if(c>=0xd800&&c<=0xdbff){
                    if(i+2>=len){r.value=invalid;return true;}
                    uint32_t low=memory_.load<uint16_t>(src+i+2);
                    if(low<0xdc00||low>0xdfff){r.value=invalid;return true;}
                    c=0x10000+((c-0xd800)<<10)+low-0xdc00;i+=2;
                }else if(c>=0xdc00&&c<=0xdfff){r.value=invalid;return true;}
                utf8(result,c);
            }
            if(result.size()>65534){r.value=invalid;break;}
            uint32_t cap=memory_.load<uint16_t>(a[0]+2),dst=memory_.load<uint32_t>(a[0]+4);
            if(a[2]){
                cap=uint32_t(result.size()+1);dst=pool_.allocate(cap,0x4172746c,true);
                if(!dst){r.value=no_memory;break;}strings_.insert(dst);
                memory_.store<uint16_t>(a[0]+2,uint16_t(cap));memory_.store<uint32_t>(a[0]+4,dst);
            }
            if(!cap){r.value=overflow;break;}
            size_t n=std::min<size_t>(result.size(),cap-1);
            bounds(dst,n+1);
            memory_.write(dst,result.data(),n);memory_.store<uint8_t>(dst+uint32_t(n),0);
            memory_.store<uint16_t>(a[0],uint16_t(n));if(n<result.size())r.value=overflow;
            break;}
        case 0x127:{
            memory_.check_write(a[0],8,4);auto pointer=memory_.load<uint32_t>(a[0]+4);
            if(pointer){
                if(!strings_.erase(pointer)||!pool_.release(pointer))throw std::runtime_error("invalid RTL string free");
            }
            memory_.store<uint64_t>(a[0],0);r.writes_r3=false;break;}
        case 0x135:r.value=dos_error(a[0]);break;
        case 0x13f:{
            uint32_t f[7];for(unsigned i=0;i<7;++i)f[i]=memory_.load<uint16_t>(a[0]+2*i);
            uint32_t y=f[0],m=f[1],d=f[2];
            if(y<1601||m<1||m>12||!d||d>month_days(y,m)||f[3]>23||f[4]>59||f[5]>59||f[6]>999)break;
            uint64_t days=year_days(y)-year_days(1601);
            for(uint32_t i=1;i<m;++i)days+=month_days(y,i);
            days+=d-1;uint64_t t=(((uint64_t(f[3])*60+f[4])*60+f[5])*1000+f[6])*10000;
            if(days>(uint64_t(INT64_MAX)-t)/ticks_day)break;
            memory_.store<uint64_t>(a[1],days*ticks_day+t);r.value=1;break;}
        case 0x140:{
            uint64_t t=memory_.load<uint64_t>(a[0]);
            if(t>INT64_MAX)throw std::runtime_error("invalid FILETIME");
            uint64_t d=t/ticks_day,absolute=d+year_days(1601),ms=(t%ticks_day)/10000;
            uint32_t lo=1601,hi=65536;
            while(lo+1<hi){auto mid=(lo+hi)/2;if(year_days(mid)<=absolute)lo=mid;else hi=mid;}
            uint32_t month=1,day=uint32_t(absolute-year_days(lo));
            while(month<=12&&day>=month_days(lo,month)){day-=month_days(lo,month);++month;}
            if(month>12)throw std::runtime_error("FILETIME year out of range");
            uint16_t fields[]={uint16_t(lo),uint16_t(month),uint16_t(day+1),uint16_t(ms/3600000),
                uint16_t(ms/60000%60),uint16_t(ms/1000%60),uint16_t(ms%1000),uint16_t((d+1)%7)};
            memory_.check_write(a[1],16,2);
            for(unsigned i=0;i<8;++i)memory_.store<uint16_t>(a[1]+2*i,fields[i]);
            r.writes_r3=false;break;}
        default:return false;
    }
    return true;
}
}
