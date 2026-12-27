// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef COMMON_NETWORK_RESOURCES_POLICY_H
#define COMMON_NETWORK_RESOURCES_POLICY_H
#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
namespace common::network_resources {
// File-server identities only. RDP/web/application credential targets are never accepted.
// This value is compared locally; it is never used to initiate a connection.
inline std::string fileServerIdentity(std::string value) {
    if(value.size()>512)return {};
    std::transform(value.begin(),value.end(),value.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
    constexpr std::string_view prefix="domain:target=";
    if(value.compare(0,prefix.size(),prefix)==0)value.erase(0,prefix.size());
    if(value.rfind("\\\\",0)==0) {
        value.erase(0,2);
        const auto slash=value.find('\\');if(slash!=std::string::npos)value.resize(slash);
    }
    if(value.empty()||value.size()>255||value=="."||value=="..")return {};
    for(unsigned char c:value) {
        if(c<=32||c==127||c=='/'||c=='\\'||c=='='||c=='@'||c=='?'||c==';'||c=='"'||c=='\'')return {};
    }
    if(value.find(':')!=std::string::npos) {
        // Colon-bearing names are accepted only as an IPv6 literal, not app:target.
        for(unsigned char c:value)if(!std::isxdigit(c)&&c!=':'&&c!='.'&&c!='['&&c!=']')return {};
    }
    while(!value.empty()&&value.back()=='.')value.pop_back();
    return value;
}
// A UNC path must contain a server and share; reject device namespaces and IPC pipes.
inline std::string uncServer(std::string_view path) {
    if(path.size()>2048 || path.substr(0,2)!="\\\\" || path.find('\0')!=std::string_view::npos)return {};
    const auto slash=path.find('\\',2);if(slash==std::string_view::npos||slash+1>=path.size())return {};
    const auto server=fileServerIdentity(std::string(path.substr(2,slash-2)));
    const auto end=path.find('\\',slash+1);
    std::string share(path.substr(slash+1,end==std::string_view::npos?end:end-slash-1));
    std::transform(share.begin(),share.end(),share.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
    if(server.empty()||share.empty()||share=="ipc$"||share=="pipe"||share=="."||share=="..")return {};
    return server;
}
// Only one absolute UNC document argument, never options or a command line.
inline bool documentArgument(std::string_view path) {
    if(uncServer(path).empty()||path.find_first_of("/:<>|?*\"")!=std::string_view::npos)return false;
    const auto share=path.find('\\',2);
    if(path.find('\\',share+1)==std::string_view::npos)return false;
    for(size_t i=2;i<path.size();) {
        const auto end=path.find('\\',i);
        const auto part=path.substr(i,end-i);
        if(part.empty()||part.back()=='.'||part.back()==' '||
           std::any_of(part.begin(),part.end(),[](unsigned char c){return c<32;}))return false;
        if(end==std::string_view::npos)return true;
        i=end+1;
    }
    return false;
}
inline bool localFilesystemPath(std::string_view value) {
    if(value.empty()||value.size()>2048||value.find('\0')!=std::string_view::npos)return false;
    if(value.rfind("\\\\?\\",0)==0) {
        value.remove_prefix(4);
        if(value.rfind("Volume{",0)==0) {
            const auto end=value.find('}');return end!=std::string_view::npos&&end+1<value.size()&&value[end+1]=='\\';
        }
    }
    return value.size()>=3&&std::isalpha(static_cast<unsigned char>(value[0]))&&value[1]==':'&&value[2]=='\\';
}
inline bool savedFileAccountAllowed(const std::string& target,const std::string& file_server) {
    const auto normalized=fileServerIdentity(target);
    return !normalized.empty()&&normalized==fileServerIdentity(file_server);
}
}
#endif
