#include "vita_recomp/movie_install.hpp"
#include <cstdio>
#include <array>
namespace vita_recomp {
InstalledMovie installed_movie(const std::string& directory,const std::string& basename,bool verify){
    if(basename!="opening"&&basename!="Ending00"&&basename!="Ending01")return {};
    InstalledMovie result{directory+"/us/"+basename+".sfd",directory+"/native-movies/"+basename+".mp4"};
    try{
        ReadOnlyDisc original(result.original);
        if(!original.size())return result;
        result.state=MovieInstallState::original;
        ReadOnlyDisc prepared(result.prepared);
        if(!prepared.size())return result;
        ReadOnlyDisc record(result.prepared+".receipt");
        // Bounded canonical receipt; no arbitrary path from disk.
        if(record.size()>256||record.size()<150)return result;
        std::array<char,257> data{};record.read(0,data.data(),size_t(record.size()));
        unsigned long long source_size=0,cache_size=0;char src[65]{},dst[65]{};int used=0;
        if(std::sscanf(data.data(),"vita-avc-cache-v1\n%llu\n%64[0-9a-f]\n%llu\n%64[0-9a-f]\n%n",
            &source_size,src,&cache_size,dst,&used)!=4||used!=int(record.size())||
            source_size!=original.size()||cache_size!=prepared.size()||
            std::char_traits<char>::length(src)!=64||std::char_traits<char>::length(dst)!=64)return result;
        result.state=MovieInstallState::cache_candidate;
        if(verify){
            if(sha256_range(original,0,original.size())==src&&sha256_range(prepared,0,prepared.size())==dst)
                result.state=MovieInstallState::cache_verified;
            else result.state=MovieInstallState::original;
        }
    }catch(...){/* Original or prepared file absent; retain safe state. */}
    return result;
}
}
