// Linux shim for ESP32 NVS <Preferences.h>: file-backed key/value per namespace
// (~/.hackmesh/<ns>.kv), so settings persist. Minimal subset the firmware uses.
#pragma once
#include <Arduino.h>
#include <map>
#include <fstream>
#include <sstream>
class Preferences {
  std::string ns_; std::map<std::string,std::string> kv_; bool ro_=false;
  std::string path() const { std::string h=getenv("HOME")?getenv("HOME"):"/tmp"; return h+"/.hackmesh/"+ns_+".kv"; }
  void load() { kv_.clear(); std::ifstream f(path()); std::string line;
    while(std::getline(f,line)){ auto p=line.find('='); if(p!=std::string::npos) kv_[line.substr(0,p)]=line.substr(p+1); } }
  void save() { std::string h=getenv("HOME")?getenv("HOME"):"/tmp"; system(("mkdir -p "+h+"/.hackmesh").c_str());
    std::ofstream f(path()); for(auto&e:kv_) f<<e.first<<"="<<e.second<<"\n"; }
public:
  bool begin(const char* ns, bool readOnly=false){ ns_=ns; ro_=readOnly; load(); return true; }
  void end(){}
  bool clear(){ kv_.clear(); save(); return true; }
  bool remove(const char* k){ kv_.erase(k); save(); return true; }
  bool isKey(const char* k){ return kv_.count(k)>0; }
  size_t putString(const char* k,const String& v){ kv_[k]=v.s; save(); return v.length(); }
  size_t putString(const char* k,const char* v){ kv_[k]=v; save(); return strlen(v); }
  String getString(const char* k,const String& d=String()){ auto it=kv_.find(k); return it==kv_.end()?d:String(it->second); }
  size_t putBool(const char* k,bool v){ kv_[k]=v?"1":"0"; save(); return 1; }
  bool getBool(const char* k,bool d=false){ auto it=kv_.find(k); return it==kv_.end()?d:(it->second!="0"); }
  size_t putUChar(const char* k,uint8_t v){ kv_[k]=std::to_string(v); save(); return 1; }
  uint8_t getUChar(const char* k,uint8_t d=0){ auto it=kv_.find(k); return it==kv_.end()?d:(uint8_t)atoi(it->second.c_str()); }
  size_t putUInt(const char* k,uint32_t v){ kv_[k]=std::to_string(v); save(); return 4; }
  uint32_t getUInt(const char* k,uint32_t d=0){ auto it=kv_.find(k); return it==kv_.end()?d:(uint32_t)strtoul(it->second.c_str(),0,10); }
  size_t putInt(const char* k,int32_t v){ kv_[k]=std::to_string(v); save(); return 4; }
  int32_t getInt(const char* k,int32_t d=0){ auto it=kv_.find(k); return it==kv_.end()?d:atoi(it->second.c_str()); }
  // Binary blobs (config/channels/keys/identity) hex-encoded into the kv file so
  // they survive restarts. Hex avoids the '=' separator + newline framing.
  size_t putBytes(const char* k,const void* data,size_t n){
    static const char* H="0123456789abcdef";
    const uint8_t* b=(const uint8_t*)data; std::string s; s.reserve(n*2);
    for(size_t i=0;i<n;i++){ s+=H[b[i]>>4]; s+=H[b[i]&0xf]; }
    kv_[k]=s; save(); return n;
  }
  size_t getBytesLength(const char* k){ auto it=kv_.find(k); return it==kv_.end()?0:it->second.size()/2; }
  size_t getBytes(const char* k,void* out,size_t n){
    auto it=kv_.find(k); if(it==kv_.end()) return 0;
    const std::string& s=it->second; size_t have=s.size()/2; size_t take=have<n?have:n;
    auto hv=[](char c)->int{ if(c>='0'&&c<='9')return c-'0'; if(c>='a'&&c<='f')return c-'a'+10; if(c>='A'&&c<='F')return c-'A'+10; return 0; };
    uint8_t* o=(uint8_t*)out;
    for(size_t i=0;i<take;i++) o[i]=(uint8_t)((hv(s[i*2])<<4)|hv(s[i*2+1]));
    return take;
  }
};
