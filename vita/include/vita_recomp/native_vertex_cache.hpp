#pragma once
#include "xenos_program.hpp"
#include "xenos_fetch.hpp"
#include <cfenv>
#include <cstring>

namespace vita_recomp::render {
// The guest holds its execution token while checking/copying the stream.
// No sampled hashes, mutable resource identities, or unlocked guest pointers
// authorize a hit. Store only a bounded snapshot of complete admitted inputs.
class NativeVertexCache {
public:
    struct Stream {unsigned slot;VertexFetch desc;const uint8_t* data;};
    struct Key {
        std::shared_ptr<const ShaderProgram> program;
        const ShaderUniforms& uniforms;
        const std::vector<uint32_t>& indices;
        const std::vector<Stream>& streams;
        std::array<uint32_t,10> viewport;
        std::fenv_t environment{};
    };
    static constexpr size_t max_input=128*1024,max_output=128*1024,capacity=3;
    bool admissible(const Key& k)const noexcept{
        if(!k.program||k.indices.empty()||k.indices.size()>max_output/sizeof(ShaderVertex)||
           (k.indices.size()<16&&k.program->ops.size()<8))return false;
        size_t bytes=0;
        for(const auto& s:k.streams){
            if(!s.data||!s.desc.bytes||s.desc.bytes>max_input-bytes)return false;
            bytes+=s.desc.bytes;
        }
        return true;
    }
    const std::vector<ShaderVertex>* lookup(const Key& k){
        if(!admissible(k)){++bypasses;return nullptr;}
        for(auto& entry:entries_){
            if(entry.program!=k.program||entry.indices!=k.indices||
               entry.viewport!=k.viewport||entry.streams.size()!=k.streams.size()||
               std::memcmp(&entry.environment,&k.environment,sizeof(k.environment))||
               !same_uniforms(*k.program,entry.uniforms,k.uniforms))continue;
            bool match=true;
            for(size_t i=0;i<k.streams.size();++i){
                const auto& a=entry.streams[i];const auto& b=k.streams[i];
                if(a.slot!=b.slot||a.desc.physical!=b.desc.physical||a.desc.bytes!=b.desc.bytes||
                   a.desc.endian!=b.desc.endian||std::memcmp(a.bytes.data(),b.data,b.desc.bytes)){match=false;break;}
            }
            if(match){entry.age=++clock_;++hits;vertices_avoided+=entry.output.size();return &entry.output;}
        }
        ++misses;return nullptr;
    }
    void remember(const Key& k,const std::vector<ShaderVertex>& output){
        if(!admissible(k)||output.size()!=k.indices.size())return;
        Entry e;e.program=k.program;e.uniforms=k.uniforms;e.indices=k.indices;e.viewport=k.viewport;e.environment=k.environment;e.output=output;e.age=++clock_;
        for(const auto& s:k.streams)e.streams.push_back({s.slot,s.desc,std::vector<uint8_t>(s.data,s.data+s.desc.bytes)});
        if(entries_.size()>=capacity){
            auto oldest=std::min_element(entries_.begin(),entries_.end(),[](const auto& a,const auto& b){return a.age<b.age;});
            *oldest=std::move(e);
        }else entries_.push_back(std::move(e));
    }
    void clear()noexcept{entries_.clear();}
    size_t hits=0,misses=0,bypasses=0,vertices_avoided=0;
private:
    static bool same_uniforms(const ShaderProgram& p,const ShaderUniforms& a,const ShaderUniforms& b) noexcept {
        if(!p.static_uniform_dependencies)
            return !std::memcmp(a.values.data(),b.values.data(),sizeof(a.values))&&a.booleans==b.booleans;
        for(unsigned i=0;i<256;++i)if(p.fragment_constants.test(i)&&
            std::memcmp(a.values[i].data(),b.values[i].data(),sizeof(ShaderVec)))return false;
        for(unsigned i=0;i<8;++i)if((a.booleans[i]^b.booleans[i])&p.fragment_booleans[i])return false;
        return true;
    }
    struct Snapshot {unsigned slot;VertexFetch desc;std::vector<uint8_t> bytes;};
    struct Entry {
        std::shared_ptr<const ShaderProgram> program;
        ShaderUniforms uniforms;
        std::vector<uint32_t> indices;
        std::vector<Snapshot> streams;
        std::array<uint32_t,10> viewport{};
        std::fenv_t environment{};
        std::vector<ShaderVertex> output;
        uint64_t age=0;
    };
    std::vector<Entry> entries_;
    uint64_t clock_=0;
};
}
