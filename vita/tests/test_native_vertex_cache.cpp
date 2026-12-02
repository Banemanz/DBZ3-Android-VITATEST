#include "vita_recomp/native_vertex_cache.hpp"
#include "vita_recomp/movie_queue.hpp"
#include "vita_recomp/completion_fence.hpp"
#include <cassert>
#include <thread>
#include <cstdio>
using namespace vita_recomp;
using namespace vita_recomp::render;
int main(){
    NativeVertexCache c;
    auto program=std::make_shared<ShaderProgram>();program->vertex=true;program->ops.resize(16);
    ShaderUniforms u;std::vector<uint32_t> indices(64);
    std::vector<uint8_t> bytes(4096);
    std::vector<NativeVertexCache::Stream> resources{{0,{0x10000,4096,2},bytes.data()}};
    std::vector<ShaderVertex> vertices(64);
    NativeVertexCache::Key key{program,u,indices,resources,{},{}};
    assert(!c.lookup(key));c.remember(key,vertices);
    for(unsigned i=0;i<480;++i)assert(c.lookup(key));
    assert(c.vertices_avoided==480*64);
    bytes[4095]=1;assert(!c.lookup(key));bytes[4095]=0;
    u.values[511][3]=-0.f;assert(!c.lookup(key));u.values[511][3]=0.f;
    indices[63]=4;assert(!c.lookup(key));indices[63]=0;
    resources[0].desc.endian=0;assert(!c.lookup(key));resources[0].desc.endian=2;
    key.viewport[9]=1;assert(!c.lookup(key));key.viewport[9]=0;
    assert(c.lookup(key));c.clear();assert(!c.lookup(key));
    resources[0].desc.bytes=NativeVertexCache::max_input+1;assert(!c.admissible(key));assert(!c.lookup(key));
    resources[0].desc.bytes=4096;
    auto static_program=std::make_shared<ShaderProgram>(*program);
    static_program->static_uniform_dependencies=true;
    static_program->fragment_constants.set(17);
    static_program->fragment_booleans[1]=4;
    key.program=static_program;
    c.remember(key,vertices);
    u.values[511][3]=-0.f;u.values[18][0]=.5f;u.booleans[1]=8;
    assert(c.lookup(key));u.values[17][3]=-0.f;assert(!c.lookup(key));u.values[17][3]=0.f;
    u.booleans[1]|=4;assert(!c.lookup(key));
    static_program->static_uniform_dependencies=false;assert(!c.lookup(key));
    std::printf("VERTEX CACHE: 480 repeated meshes -> %zu vertex evaluations avoided; changed bytes, constants, indices, endian and viewport rejected\n",c.vertices_avoided);
    c.clear();key.program=program;u={};key.viewport={};
    std::vector<uint8_t> large(2*1024*1024,0x57);
    resources[0]={0,{0x20000,uint32_t(large.size()),0},large.data()};
    indices.resize(4);vertices.resize(4);
    assert(!c.admissible(key)&&c.witness_admissible(key));
    NativeVertexCache::Witness partial;
    partial.record(0,{64,8});partial.record(0,{68,12});
    partial.record(0,{1020,4});c.remember_witness(key,vertices,std::move(partial));
    assert(c.witness_entries==1&&c.witness_bytes==20&&c.lookup(key));
    large[500000]^=1;assert(c.lookup(key));
    for(unsigned i:{64u,65u,67u,68u,79u,1020u,1023u}){
        large[i]^=1;assert(!c.lookup(key));large[i]^=1;
    }
    u.values[511][3]=1;assert(!c.lookup(key));u.values[511][3]=0;
    resources[0].desc.physical+=4;assert(!c.lookup(key));resources[0].desc.physical-=4;
    c.clear();
    NativeVertexCache::Witness invalid;invalid.record(0,{uint32_t(large.size()),4});
    c.remember_witness(key,vertices,std::move(invalid));assert(!c.lookup(key));
    NativeVertexCache::Witness excessive;
    for(unsigned i=0;i<=NativeVertexCache::max_reads;++i)excessive.record(0,{64,4});
    assert(!excessive.valid);c.remember_witness(key,vertices,std::move(excessive));assert(!c.lookup(key));
    std::puts("VERTEX WITNESS: 20 exact merged bytes of a 2 MiB stream; referenced mutation, descriptor, uniform and overflow rejection PASS");
    MovieBufferQueue<3> q;std::array<unsigned,3> frame{};
    std::thread producer([&]{for(unsigned i=0;i<480;++i){auto slot=q.acquire();assert(slot);frame[*slot]=i;assert(q.publish(*slot));}q.finish();});
    std::optional<unsigned> displayed;unsigned n=0;
    while(!q.drained()){auto slot=q.take();if(!slot){std::this_thread::yield();continue;}assert(frame[*slot]==n++);if(displayed){assert(*displayed!=*slot);q.release(*displayed);}displayed=slot;}
    producer.join();assert(n==480);if(displayed)q.release(*displayed);
    MovieBufferQueue<2> stop;auto a=stop.acquire(),b=stop.acquire();assert(a&&b&&stop.publish(*a)&&stop.publish(*b));
    std::thread blocked([&]{assert(!stop.acquire());});stop.stop();blocked.join();
    CompletionPollPolicy p;
    for(unsigned i=0;i<3;++i){assert(p.admit());p.record(false);}
    for(unsigned i=0;i<120;++i)assert(!p.admit());
    assert(p.admit());p.record(true);assert(p.admit());p.record(false);assert(p.admit());p.record(true);
    std::puts("MOVIE FIFO: 480 ordered frames, front lease and blocked cancellation PASS; bounded completion polling backoff PASS");
}
