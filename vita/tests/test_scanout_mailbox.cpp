#include "vita_recomp/scanout_mailbox.hpp"
#include <cstdint>
#include <iostream>
#include <stdexcept>
using vita_recomp::render::ScanoutMailbox;
int main(){
    unsigned tests=0;
    auto require=[&](bool b){++tests;if(!b)throw std::runtime_error("scanout ownership regression");};
    ScanoutMailbox box;
    require(box.writable()==0&&box.enqueue(0,0xfffffffe));
    require(box.writable()==1&&!box.enqueue(1,0xfffffffe));
    require(!box.observe(0xfffffffe,0)&&!box.observe(0xffffffff,1));
    require(box.observe(0xffffffff,0)&&box.front()==0);
    require(box.enqueue(1,0xffffffff)&&box.writable()==2);
    require(box.observe(0,1)&&box.front()==1); // vblank counter wrap
    uint32_t count=0,random=0x23456789;
    for(unsigned frame=0;frame<100000;++frame){
        random=random*1664525u+1013904223u;
        int slot=box.writable();
        require(slot>=0&&slot<3&&slot!=box.front()&&slot!=box.pending());
        require(box.enqueue(slot,count));
        require(box.writable()!=slot&&box.writable()!=box.front());
        require(!box.observe(count,slot));
        require(!box.observe(count+1,(slot+1)%3));
        count+=1+(random%4);
        if(random%97==0)box.synchronous(slot); // synchronous fallback
        else require(box.observe(count,slot));
        require(box.front()==slot&&box.pending()==ScanoutMailbox::none);
    }
    std::cout<<tests<<" scanout ownership checks passed\n";
}
