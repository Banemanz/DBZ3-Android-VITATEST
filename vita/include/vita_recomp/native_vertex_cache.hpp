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
    static constexpr size_t max_input=128*1024,max_output=128*1024,capacity=8,max_reads=8192;
    // Captures bytes actually fetched by deterministic shader execution.
    // Inputs of a dynamic subsequent fetch are among these same bytes;
    // checking all witnesses + shader, uniforms and indices proves the
    // same fetch/control sequence on replay. It is never a sampled hash.
    struct Read {unsigned slot;VertexFetchSpan span;};
    struct Witness {
        std::vector<Read> reads;
        bool valid=true;
        void record(unsigned slot,VertexFetchSpan span)noexcept{
            if(!valid)return;
            if(reads.size()>=max_reads){valid=false;return;}
            try{reads.push_back({slot,span});}catch(const std::bad_alloc&){valid=false;}
        }
        void merge(Witness&& other)noexcept{
            if(!valid||!other.valid||other.reads.size()>max_reads-reads.size()){valid=false;return;}
            if(reads.empty()){reads=std::move(other.reads);return;}
            try{reads.insert(reads.end(),other.reads.begin(),other.reads.end());}
            catch(const std::bad_alloc&){valid=false;}
        }
    };
    bool witness_admissible(const Key& k)const noexcept{
        return k.program&&k.program->vertex&&!k.indices.empty()&&k.indices.size()<=max_output/sizeof(ShaderVertex);
    }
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
        if(!admissible(k)&&!witness_admissible(k)){++bypasses;return nullptr;}
        for(auto& entry:entries_){
            if(entry.program!=k.program||entry.indices!=k.indices||
               entry.viewport!=k.viewport||entry.streams.size()!=k.streams.size()||
               std::memcmp(&entry.environment,&k.environment,sizeof(k.environment))||
               !same_uniforms(*k.program,entry.uniforms,k.uniforms))continue;
            bool match=true;
            for(size_t i=0;i<k.streams.size();++i){
                const auto& a=entry.streams[i];const auto& b=k.streams[i];
                if(!b.data||a.slot!=b.slot||a.desc.physical!=b.desc.physical||a.desc.bytes!=b.desc.bytes||
                   a.desc.endian!=b.desc.endian){match=false;break;}
                for(const auto& span:a.spans)if(std::memcmp(a.bytes.data()+span.first,b.data+span.offset,span.count)){
                    match=false;break;
                }
                if(!match)break;
            }
            if(match){entry.age=++clock_;++hits;vertices_avoided+=entry.output.size();return &entry.output;}
        }
        ++misses;return nullptr;
    }
    void remember(const Key& k,const std::vector<ShaderVertex>& output){
        if(!admissible(k)||output.size()!=k.indices.size())return;
        Entry e;e.program=k.program;e.uniforms=k.uniforms;e.indices=k.indices;e.viewport=k.viewport;e.environment=k.environment;e.output=output;e.age=++clock_;
        for(const auto& s:k.streams)e.streams.push_back({s.slot,s.desc,{{0,0,s.desc.bytes}},std::vector<uint8_t>(s.data,s.data+s.desc.bytes)});
        insert(std::move(e));
    }
    void remember_witness(const Key& k,const std::vector<ShaderVertex>& output,Witness witness){
        if(!witness.valid||!witness_admissible(k)||output.size()!=k.indices.size())return;
        Entry e;e.program=k.program;e.uniforms=k.uniforms;e.indices=k.indices;e.viewport=k.viewport;e.environment=k.environment;e.output=output;e.age=++clock_;
        for(const auto& s:k.streams){
            if(!s.data||!s.desc.bytes)return;
            e.streams.push_back({s.slot,s.desc,{},{}});
        }
        std::sort(witness.reads.begin(),witness.reads.end(),[](const Read& a,const Read& b){
            return a.slot<b.slot||(a.slot==b.slot&&a.span.offset<b.span.offset);
        });
        size_t bytes=0;
        for(size_t i=0;i<witness.reads.size();){
            const auto slot=witness.reads[i].slot;
            const auto start=witness.reads[i].span.offset;
            uint64_t end=uint64_t(start)+witness.reads[i++].span.bytes;
            while(i<witness.reads.size()&&witness.reads[i].slot==slot&&witness.reads[i].span.offset<=end){
                auto span=witness.reads[i++].span;
                end=std::max(end,uint64_t(span.offset)+span.bytes);
            }
            auto at=std::find_if(k.streams.begin(),k.streams.end(),[&](const auto& s){return s.slot==slot;});
            if(at==k.streams.end()||end>at->desc.bytes||end<=start||end-start>max_input-bytes)return;
            auto& dst=e.streams[size_t(at-k.streams.begin())];
            dst.spans.push_back({start,uint32_t(dst.bytes.size()),uint32_t(end-start)});
            dst.bytes.insert(dst.bytes.end(),at->data+start,at->data+end);
            bytes+=size_t(end-start);
        }
        witness_bytes+=bytes;++witness_entries;
        insert(std::move(e));
    }
    void clear()noexcept{entries_.clear();resident_bytes_=0;}
    size_t hits=0,misses=0,bypasses=0,vertices_avoided=0,witness_entries=0,witness_bytes=0;
private:
    struct Span {uint32_t offset,first,count;};
    // Flat byte arena per stream: thousands of noncontiguous vertex
    // touches now incur only amortized vector allocations, not one heap
    // allocation and a vector object per witness.
    struct Snapshot {unsigned slot;VertexFetch desc;std::vector<Span> spans;std::vector<uint8_t> bytes;};
    struct Entry {
        std::shared_ptr<const ShaderProgram> program;
        ShaderUniforms uniforms;
        std::vector<uint32_t> indices;
        std::vector<Snapshot> streams;
        std::array<uint32_t,10> viewport{};
        std::fenv_t environment{};
        std::vector<ShaderVertex> output;
        uint64_t age=0;
        size_t charge=0;
    };
    void insert(Entry e){
        e.charge=sizeof(Entry)+e.indices.size()*sizeof(uint32_t)+e.output.size()*sizeof(ShaderVertex);
        for(const auto& s:e.streams)e.charge+=sizeof(Snapshot)+s.spans.capacity()*sizeof(Span)+s.bytes.capacity();
        constexpr size_t budget=768*1024;
        if(e.charge>budget)return;
        while(!entries_.empty()&&(entries_.size()>=capacity||resident_bytes_+e.charge>budget)){
            auto oldest=std::min_element(entries_.begin(),entries_.end(),[](const auto& a,const auto& b){return a.age<b.age;});
            resident_bytes_-=oldest->charge;entries_.erase(oldest);
        }
        const auto charge=e.charge;entries_.push_back(std::move(e));resident_bytes_+=charge;
    }
    static bool same_uniforms(const ShaderProgram& p,const ShaderUniforms& a,const ShaderUniforms& b) noexcept {
        if(!p.static_uniform_dependencies)
            return !std::memcmp(a.values.data(),b.values.data(),sizeof(a.values))&&a.booleans==b.booleans;
        for(unsigned i=0;i<256;++i)if(p.fragment_constants.test(i)&&
            std::memcmp(a.values[i].data(),b.values[i].data(),sizeof(ShaderVec)))return false;
        for(unsigned i=0;i<8;++i)if((a.booleans[i]^b.booleans[i])&p.fragment_booleans[i])return false;
        return true;
    }
    std::vector<Entry> entries_;
    size_t resident_bytes_=0;
    uint64_t clock_=0;
};
}
