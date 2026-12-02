#include "vita_recomp/pm4_ingest.hpp"
#include <cassert>
#include <cstdio>
#include <random>
#include <vector>
using namespace vita_recomp::pm4_ingest;
int main(){
    std::mt19937 rng(0x66);
    unsigned cases=0;
    for(unsigned trial=0;trial<65536;++trial){
        unsigned n=1+rng()%257,bytes=trial&1?2:4,mode=(trial>>1)&3;
        std::vector<uint8_t> raw((n*bytes+3)&~3u);
        for(auto& b:raw)b=uint8_t(rng());
        uint32_t off=rng(),lo=rng()&0xffffff,hi=rng()&0xffffff;
        if(lo>hi)std::swap(lo,hi);
        std::vector<uint32_t> out(n+2,0xdeadbeef);
        for(bool automatic:{false,true}){
            indices(automatic?nullptr:raw.data(),out.data()+1,n,bytes,mode,off,lo,hi);
            constexpr unsigned x[]={0,1,3,2};
            for(unsigned i=0;i<n;++i){uint32_t v=0;
                if(automatic)v=i;else for(unsigned j=0;j<bytes;++j)v|=uint32_t(raw[(i*bytes+j)^x[mode]])<<(8*j);
                v&=0xffffff;assert(out[i+1]==std::clamp((v+off)&0xffffff,lo,hi));}
            assert(out.front()==0xdeadbeef&&out.back()==0xdeadbeef);++cases;
        }
    }
    for(unsigned cap=1;cap<=129;++cap){
        std::vector<uint8_t> raw(cap*4);for(auto& b:raw)b=uint8_t(rng());
        for(unsigned cursor=0;cursor<cap;++cursor){
            unsigned offset=rng()%cap,n=1+rng()%(cap-offset),calls=0;
            std::vector<uint32_t> out(n+2,0xdeadbeef);
            ring_words(cap,cursor,offset,n,out.data()+1,[&](uint32_t start,uint32_t count,uint32_t* dst){
                assert(start+count<=cap);++calls;be_words(raw.data()+start*4,dst,count);});
            assert(calls==1+unsigned((cursor+offset)%cap+n>cap));
            for(unsigned i=0;i<n;++i){auto p=raw.data()+4*((cursor+offset+i)%cap);
                assert(out[i+1]==(uint32_t(p[0])<<24|uint32_t(p[1])<<16|uint32_t(p[2])<<8|p[3]));}
            assert(out.front()==0xdeadbeef&&out.back()==0xdeadbeef);++cases;
        }
    }
    for(unsigned first=0;first<0x8000;++first)for(unsigned n:{0u,1u,2u,8u,192u,2048u}){
        bool expected=n!=0;
        // Every word must belong to one and the same certified bank.
        auto bank=[](unsigned i){return i>=0x4000&&i<0x4800?1:i>=0x4800&&i<0x48c0?2:i>=0x4900&&i<0x4928?3:0;};
        if(!bank(first))expected=false;
        for(unsigned i=0;expected&&i<n;++i)expected=bank(first+i)==bank(first);
        assert(shader_bank(first,n)==expected);++cases;
    }
    std::printf("%u PM4 ingest differential cases passed\n",cases);
}
