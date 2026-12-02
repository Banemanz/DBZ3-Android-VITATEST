#include "vita_recomp/media_install.hpp"
#include "vita_recomp/data_check.hpp"
#include <map>
#include <stdexcept>

namespace vita_recomp {
namespace {
constexpr uint32_t known_size=4890624;
// BaseRom.XEX_SHA_US in the Android source. Match the exact version rather
// than loosening this check or treating an arbitrary XEX as compatible.
constexpr char known_sha[]="b40bba40cfd6c90cb269ebf5020818924f43109bcc86827a3cc37124c052a26b";
const std::string receipt=std::string("vita-recomp-disc-import-v1\n")+known_sha+"\n";
constexpr char executable[]="yae3_xenon.xex";
constexpr const char* required[]={"data_cmn.afs","data_yah.afs","adx_usa.afs","lang_usa.afs"};
constexpr const char* optional[]={"data_eng.afs","data_usi.afs","data_fra.afs","data_ger.afs",
    "data_ita.afs","data_spn.afs","adx_jpn.afs","lang_jpn.afs","opening.sfd","Ending00.sfd","Ending01.sfd"};
std::string lower(std::string v) {for(char& c:v)if(c>='A'&&c<='Z')c=char(c-'A'+'a');return v;}
void verify_executable(const ReadOnlyDisc& f,uint64_t offset,uint64_t size) {
    if(size!=known_size || sha256_range(f,offset,size)!=known_sha)
        throw std::runtime_error("UNSUPPORTED EXECUTABLE VERSION - EXPECTED USA DISC");
}
bool has_file(const std::string& name) {
    try { return ReadOnlyDisc(name).size()>0; } catch(...) {return false;}
}
}

bool installed_media_ready(const std::string& dir,std::string& detail) {
    try {
        auto info=check_extracted_data(dir,executable,"us");
        if(info.status!=DataStatus::present) {detail=info.detail;return false;}
        ReadOnlyDisc xex(dir+"/"+executable);
        verify_executable(xex,0,xex.size());
        for(auto name:required) if(!has_file(dir+"/us/"+name)) {
            detail=std::string("MISSING ")+name;return false;
        }
        if(!has_file(dir+"/us/data_eng.afs")&&!has_file(dir+"/us/data_usi.afs")){
            detail="MISSING ENGLISH DATA";return false;
        }
        if(!has_import_receipt(dir,receipt)){detail="ORIGINAL ISO REQUIRED TO VALIDATE THIS INSTALL";return false;}
        detail="US EXECUTABLE VERIFIED - REQUIRED DATA PRESENT";
        return true;
    } catch(const std::exception& e){detail=e.what();return false;}
}
std::vector<std::string> installed_media_paths(const std::string& dir){
    std::string detail;
    if(!installed_media_ready(dir,detail))throw std::runtime_error(detail);
    std::vector<std::string> paths{executable};
    for(auto n:required)paths.push_back("us/"+std::string(n));
    for(auto n:optional){auto p="us/"+std::string(n);if(has_file(dir+"/"+p))paths.push_back(p);}
    return paths;
}
void import_owned_media(const std::string& iso,const std::string& dest,Progress cb,void* ud) {
    const ReadOnlyDisc disc(iso);
    const auto entries=read_xdvdfs(disc);
    std::map<std::string,DiscEntry> by_name;
    for(const auto& e:entries) by_name.emplace(lower(e.path),e);
    const auto x=by_name.find("dbz3/yae3_xenon.xex");
    if(x==by_name.end())throw std::runtime_error("DBZ3 EXECUTABLE NOT FOUND IN HD DISC");
    verify_executable(disc,x->second.offset,x->second.size);
    std::vector<ImportFile> plan{{x->second,executable}};
    auto add=[&](const char* file,bool mandatory){
        auto found=by_name.find("dbz3/us/"+lower(file));
        if(found==by_name.end()||!found->second.size) {
            if(mandatory)throw std::runtime_error(std::string("MISSING DISC FILE: ")+file);
            return false;
        }
        plan.push_back({found->second,"us/"+std::string(file)});return true;
    };
    for(auto name:required)add(name,true);
    bool english=false;
    for(auto name:optional) {
        bool present=add(name,false);
        if(std::string(name)=="data_eng.afs"||std::string(name)=="data_usi.afs")english|=present;
    }
    if(!english)throw std::runtime_error("MISSING ENGLISH DATA");
    if(has_file(dest+"/"+executable))revalidate_disc_files(disc,plan,dest,receipt,cb,ud);
    else extract_disc_files(disc,plan,dest,cb,ud,receipt);
}
} // namespace vita_recomp
