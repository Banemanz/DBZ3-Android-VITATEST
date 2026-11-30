#include "vita_recomp/gpu_ring.hpp"
#include <algorithm>
#include <stdexcept>

namespace vita_recomp {
namespace {
uint32_t bswap(uint32_t v){return (v>>24)|((v>>8)&0xff00)|((v<<8)&0xff0000)|(v<<24);}
uint32_t gpu_swap(uint32_t v,uint32_t mode){
    switch(mode){case 1:return ((v&0x00ff00ff)<<8)|((v&0xff00ff00)>>8);
        case 2:return bswap(v);case 3:return v<<16|v>>16;default:return v;}
}
bool compare(uint32_t op,uint32_t value,uint32_t ref){
    switch(op){case 0:return false;case 1:return value<ref;case 2:return value<=ref;
        case 3:return value==ref;case 4:return value!=ref;case 5:return value>=ref;
        case 6:return value>ref;default:return true;}
}
}
uint32_t GpuRing::mapped(uint32_t p,uint32_t bytes,bool writable)const{
    if(!bytes||(p&3)||uint64_t(p)+bytes>0x20000000||physical_.physical_address(0xa0000000+p)!=p)
        throw std::invalid_argument("GPU physical range");
    uint32_t address=0xa0000000+p;
    if(writable)(void)memory_.raw_write(address,bytes,4);
    else (void)memory_.raw_read(address,bytes,4);
    return address;
}
void GpuRing::initialize(uint32_t physical,uint32_t log2){
    if(log2<3||log2>17)throw std::invalid_argument("GPU ring size");
    uint32_t bytes=1u<<(log2+3);
    uint32_t address=mapped(physical,bytes,false);
    if(pending())throw std::runtime_error("GPU ring reinitialize with pending work");
    auto regs=std::make_unique<Registers>();
    auto init=[&](uint32_t i,uint32_t v){regs->value[i]=v;regs->valid[i]=true;};
    init(reg_base,physical);init(reg_control,log2);init(reg_read,0);init(reg_write,0);init(reg_readback,0);
    regs_=std::move(regs);address_=address;capacity_=bytes/4;read_=write_=writeback_=frequency_=since_writeback_=0;
    indirect_.clear();
}
void GpuRing::enable_writeback(uint32_t physical,uint32_t block){
    if(!active()||block<2||block>19)throw std::invalid_argument("GPU read pointer writeback");
    if(physical){
        auto address=mapped(physical,4,true);
        if(address>=address_&&address<address_+capacity_*4)throw std::invalid_argument("GPU writeback overlaps ring");
        for(const auto& s:indirect_)if(address>=s.address&&uint64_t(address)<uint64_t(s.address)+s.words*4)
            throw std::invalid_argument("GPU writeback overlaps indirect buffer");
        memory_.store<uint32_t>(address,read_);
    }
    writeback_=physical;frequency_=1u<<(block-2);since_writeback_=0;store_register(reg_readback,physical);
}
void GpuRing::submit(uint32_t wptr){
    if(!active()||wptr>=capacity_)throw std::invalid_argument("GPU ring write pointer");
    uint32_t old=(write_+capacity_-read_)%capacity_;
    uint32_t add=(wptr+capacity_-write_)%capacity_;
    if(add>capacity_-1-old)throw std::invalid_argument("GPU ring producer overrun");
    write_=wptr;store_register(reg_write,wptr);
}
bool GpuRing::valid_shadow(uint32_t i){
    // Writes to ring control require the explicit transport APIs.
    return i<register_count&&!(i>=reg_base&&i<=0x1c7);
}
void GpuRing::store_register(uint32_t i,uint32_t v){regs_->value[i]=v;regs_->valid[i]=true;}
bool GpuRing::read_register(uint32_t i,uint32_t& v)const{
    if(!active()||i>=register_count||!regs_->valid[i])return false;
    v=regs_->value[i];return true;
}
bool GpuRing::write_register(uint32_t i,uint32_t v){
    if(!active())return false;
    if(i==reg_write){submit(v);return true;}
    if(!valid_shadow(i))return false;
    store_register(i,v);return true;
}
uint32_t GpuRing::available()const{
    return indirect_.empty()?(write_+capacity_-read_)%capacity_:indirect_.back().words-indirect_.back().cursor;
}
uint32_t GpuRing::word(uint32_t i)const{
    if(i>=available())throw std::logic_error("GPU packet bounds");
    if(indirect_.empty())return memory_.load<uint32_t>(address_+((read_+i)%capacity_)*4);
    const auto& s=indirect_.back();return memory_.load<uint32_t>(s.address+(s.cursor+i)*4);
}
void GpuRing::advance(uint32_t n){
    if(indirect_.empty()){
        read_=(read_+n)%capacity_;store_register(reg_read,read_);
        since_writeback_+=n;
    }else indirect_.back().cursor+=n;
}
void GpuRing::writeback(bool force){
    if(writeback_&&(force||since_writeback_>=frequency_)){
        memory_.store<uint32_t>(mapped(writeback_,4,true),read_);
        since_writeback_=0;
    }
}
GpuRing::Progress GpuRing::pump(uint32_t budget){
    if(!active())return {State::idle,0,0};
    if(!budget||budget>262144)throw std::invalid_argument("GPU pump budget");
    // Validate the entire registered primary/indirect span and writeback,
    // including physical backing lifetime, before the serialized pump.
    (void)mapped(address_-0xa0000000,capacity_*4,false);
    if(writeback_)(void)mapped(writeback_,4,true);
    for(const auto& s:indirect_)(void)mapped(s.address-0xa0000000,s.words*4,false);
    uint32_t consumed=0;
    while(true){
        // Parent indirect packet remains unacknowledged until child finishes.
        while(!indirect_.empty()&&!available()){indirect_.pop_back();advance(3);writeback(false);}
        if(!available()){writeback(true);return {State::idle,consumed,0};}
        auto header=word(0),type=header>>30;
        uint32_t count=type==1?2:type==2?0:((header>>16)&0x3fff)+1,total=count+1;
        if(total>available()){
            if(!indirect_.empty())throw std::invalid_argument("truncated GPU indirect packet");
            writeback(false);return {State::incomplete,consumed,header};
        }
        if(total>budget-consumed){writeback(false);return {State::budget,consumed,header};}
        auto unsupported=[&]{writeback(false);return Progress{State::unsupported,consumed,header};};
        if(type==0){
            uint32_t first=header&0x7fff;bool same=(header&0x8000)!=0;
            for(uint32_t i=0;i<count;++i)if(!valid_shadow(first+(same?0:i)))return unsupported();
            for(uint32_t i=0;i<count;++i)store_register(first+(same?0:i),word(i+1));
        }else if(type==1){
            uint32_t a=header&0x7ff,b=(header>>11)&0x7ff;
            if(!valid_shadow(a)||!valid_shadow(b))return unsupported();
            store_register(a,word(1));store_register(b,word(2));
        }else if(type==3){
            // Bin predication is not implemented; do not consume a command
            // whose behavior depends on missing hardware state.
            if(header&1)return unsupported();
            uint32_t op=(header>>8)&0x7f;
            if(op==0x10){ /* documented NOP payload */ }
            else if(op==0x3f||op==0x37){
                if(count!=2||indirect_.size()>=8)return unsupported();
                uint32_t p=word(1),n=word(2);
                if(!n||n>65536)return unsupported();
                // Guest GPU-address aliases use the low 29 physical bits.
                if(p>=0xa0000000)p=physical_.physical_address(p);
                uint32_t address=mapped(p,n*4,false);
                auto overlaps=[](uint32_t a,uint32_t an,uint32_t b,uint32_t bn){
                    return uint64_t(a)<uint64_t(b)+bn&&uint64_t(b)<uint64_t(a)+an;
                };
                if(overlaps(address,n*4,address_,capacity_*4)||(writeback_&&overlaps(address,n*4,0xa0000000+writeback_,4)))return unsupported();
                for(auto& s:indirect_)if(overlaps(address,n*4,s.address,s.words*4))return unsupported();
                indirect_.push_back({address,n,0});consumed+=total;continue;
            }else if(op==0x21){ // REG_RMW
                if(count!=3)return unsupported();
                uint32_t info=word(1),a=word(2),o=word(3),n=info&0x1fff,v=0;
                if(!valid_shadow(n)||!read_register(n,v))return unsupported();
                if((info>>31)&&!read_register(a&0x1fff,a))return unsupported();
                if((info&(1u<<30))&&!read_register(o&0x1fff,o))return unsupported();
                store_register(n,(v&a)|o);
            }else if(op==0x3c){ // WAIT_REG_MEM: scheduler yields rather than spinning
                if(count!=5)return unsupported();
                uint32_t info=word(1),p=word(2),ref=word(3),mask=word(4),v=0;
                if(info&~0x17u)return unsupported();
                if(info&16)v=gpu_swap(bswap(memory_.load<uint32_t>(mapped(p&~3u,4,false))),p&3);
                else if(!read_register(p,v))return unsupported();
                if(!compare(info&7,v&mask,ref)){writeback(false);return {State::blocked,consumed,header};}
            }else if(op==0x3e||op==0x3d){ // REG_TO_MEM / MEM_WRITE
                uint32_t p=0,n=0,v=0;
                if(op==0x3e){
                    if(count!=2||!read_register(word(1),v))return unsupported();
                    p=word(2);n=1;
                }else{
                    if(count<2)return unsupported();
                    p=word(1);n=count-1;
                }
                uint32_t dst=mapped(p&~3u,n*4,true);
                // Do not let a packet overwrite its command stream or RPTR.
                auto overlaps=[&](uint32_t a,uint32_t bytes){return uint64_t(dst)<uint64_t(a)+bytes&&uint64_t(a)<uint64_t(dst)+n*4;};
                if(overlaps(address_,capacity_*4)||(writeback_&&overlaps(0xa0000000+writeback_,4)))return unsupported();
                for(auto& s:indirect_)if(overlaps(s.address,s.words*4))return unsupported();
                for(uint32_t i=0;i<n;++i){
                    uint32_t data=op==0x3e?v:word(i+2);
                    memory_.store<uint32_t>(dst+4*i,bswap(gpu_swap(data,p&3)));
                }
            }else return unsupported();
        }
        advance(total);consumed+=total;writeback(false);
    }
}
bool GpuRing::mm_read(void* p,uint32_t addr,unsigned size,uint64_t& value){
    if(size!=4||addr<mmio_base||addr>=mmio_base+0x10000||(addr&3))return false;
    uint32_t v=0;if(!static_cast<GpuRing*>(p)->read_register((addr-mmio_base)/4,v))return false;
    value=v;return true;
}
bool GpuRing::mm_write(void* p,uint32_t addr,unsigned size,uint64_t value){
    if(size!=4||addr<mmio_base||addr>=mmio_base+0x10000||(addr&3))return false;
    auto& ring=*static_cast<GpuRing*>(p);
    auto reg=(addr-mmio_base)/4;
    if(!ring.write_register(reg,uint32_t(value)))return false;
    if(reg==reg_write){
        auto r=ring.pump();if(r.state==State::unsupported)throw std::runtime_error("unsupported GPU packet "+std::to_string(r.header));
    }
    return true;
}
void GpuRing::install_mmio(){
    if(!active())throw std::logic_error("GPU transport not initialized");
    memory_.set_mmio({this,mm_read,mm_write});installed_=true;
}
}
