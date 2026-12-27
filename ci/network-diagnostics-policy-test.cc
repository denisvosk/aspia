#include "common/network_diagnostics_policy.h"
#include <iostream>
#include <string>
using namespace common::network_diagnostics;
int main() {
    uint32_t local=0, peer=0;
    if(!ipv4("192.168.10.11", &local)||!ipv4("192.168.10.20", &peer)||!sameSubnet(local,peer,24))return 1;
    for(const char* ip:{"192.168.11.20","192.168.10.11","192.168.10.0","192.168.10.255","127.0.0.1","224.0.0.1"}) {
        if(!ipv4(ip,&peer)||sameSubnet(local,peer,24))return 2;
    }
    for(const char* ip:{"192.168.010.20","256.1.1.1","1.2.3","1.2.3.4.5","1.2.3.4\n","0x7f.0.0.1"})if(ipv4(ip,&peer))return 3;
    if(sameSubnet(local,local+1,0)||sameSubnet(local,local+1,32))return 4;
    Share share;
    if(!uncShare("\\\\files.example\\Data",&share)||share.server!="files.example"||share.name!="Data")return 5;
    if(!uncShare("\\\\192.168.10.20\\Shared Files\\",&share)||share.unc!="\\\\192.168.10.20\\Shared Files")return 6;
    for(const char* p:{"C:\\Data","\\\\?\\C:\\Data","\\\\.\\pipe","\\\\server\\C$","\\\\server\\IPC$","\\\\server\\Data\\file","\\\\server\\..","\\\\server\\Data.","\\\\server\\Data:stream","\\\\server\\Data\\\\"})
        if(uncShare(p,&share))return 7;
    std::string embedded("\\\\server\\A\0B",12);if(uncShare(embedded,&share))return 8;
    if(kMaxLanBytes!=268435456ull||kMaxInternetBytes!=33554432ull)return 9;
    std::cout<<"Network diagnostic target validation and subnet boundaries passed\n";
}
