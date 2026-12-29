// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_TRAFFIC_IDENTITY_WIN_H
#define HOST_TRAFFIC_IDENTITY_WIN_H
#include "host/traffic_processes.h"
#include <windows.h>
#include <bcrypt.h>
#include <winver.h>
#include <atomic>
#include <algorithm>
#include <condition_variable>
#include <cwchar>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

namespace host::traffic {
struct ImageHints {
    Family family;
    std::string digest,version;
    std::wstring original_exe;
    unsigned kind=0;
};
inline unsigned toolName(const wchar_t* s) {
    // Wire IDs from MonitoringToolTraffic (different order from SessionLab).
    static constexpr struct {const wchar_t* name; unsigned id;} names[]={
        {L"AnyDesk",1},{L"AnyDesk.exe",1},{L"AnyDesk Remote Desktop",1},
        {L"RustDesk",2},{L"RustDesk.exe",2},{L"rustdesk-service.exe",2},{L"RustDesk Service",2},
        {L"TeamViewer",3},{L"TeamViewer.exe",3},{L"TeamViewer_Service.exe",3},
        {L"TeamViewerQS.exe",3},{L"TeamViewer Host",3},{L"TeamViewer QuickSupport",3},
        {L"RuDesktop",4},{L"RuDesktop.exe",4},{L"RuDesktopService.exe",4},
        {L"RuDesktop Service",4},{L"RuDesktopService",4},
        {L"Kontur.Dostup.Abonent.exe",5},{L"kontur.dostup.session.host.exe",5},
        {L"kontur.dostup.gui.host.exe",5},{L"Kontur.Dostup.Operator.exe",5},
        {L"\u041a\u043e\u043d\u0442\u0443\u0440.\u0414\u043e\u0441\u0442\u0443\u043f",5},
        {L"\u041a\u043e\u043d\u0442\u0443\u0440.\u0410\u0434\u043c\u0438\u043d",5},
        {L"RuDesk",6},{L"RuDesk.exe",6}
    };
    for(const auto& n:names)if(!_wcsicmp(n.name,s))return n.id;
    return 0;
}
inline std::uint64_t fileStamp(FILETIME t) {
    return (std::uint64_t(t.dwHighDateTime)<<32)|t.dwLowDateTime;
}
struct LocalFile {
    HANDLE handle;
    explicit LocalFile(HANDLE value):handle(value){}
    LocalFile(const LocalFile&)=delete;
    LocalFile& operator=(const LocalFile&)=delete;
    ~LocalFile(){if(handle && handle!=INVALID_HANDLE_VALUE)CloseHandle(handle);}
};
inline void readVersion(const wchar_t* path,ImageHints& meta) {
    DWORD unused=0;
    const auto length=GetFileVersionInfoSizeW(path,&unused);
    if(!length || length>1024*1024)return;
    std::vector<unsigned char> buffer(length);
    if(!GetFileVersionInfoW(path,0,length,buffer.data()))return;
    void* ptr=nullptr;UINT size=0;
    if(VerQueryValueW(buffer.data(),L"\\",&ptr,&size) && size>=sizeof(VS_FIXEDFILEINFO) && ptr){
        auto* v=static_cast<const VS_FIXEDFILEINFO*>(ptr);
        if(v->dwSignature==0xfeef04bd){
            const DWORD a=v->dwFileVersionMS,b=v->dwFileVersionLS;
            meta.version=std::to_string(HIWORD(a))+"."+std::to_string(LOWORD(a))+"."+
                         std::to_string(HIWORD(b))+"."+std::to_string(LOWORD(b));
        }
    }
    struct Lang {WORD language,page;};
    constexpr Lang fallback[]={{0x409,1200},{0x409,1252},{0,1200},{0x419,1200}};
    const Lang* languages=fallback;
    unsigned count=4;
    if(VerQueryValueW(buffer.data(),L"\\VarFileInfo\\Translation",&ptr,&size) && ptr && size>=sizeof(Lang)){
        languages=static_cast<const Lang*>(ptr);
        count=(std::min)(12u,unsigned(size/sizeof(Lang)));
    }
    for(unsigned i=0;i<count;++i){
        for(const auto* key:{L"OriginalFilename",L"ProductName",L"FileDescription",L"InternalName"}){
            wchar_t field[96]{};
            std::swprintf(field,96,L"\\StringFileInfo\\%04x%04x\\%ls",
                          unsigned(languages[i].language),unsigned(languages[i].page),key);
            if(VerQueryValueW(buffer.data(),field,&ptr,&size) && ptr && size && size<=160){
                auto* value=static_cast<const wchar_t*>(ptr);
                if(value[size-1]==0){
                    meta.family.hint(toolName(value));
                    if(!std::wcscmp(key,L"OriginalFilename") && meta.original_exe.empty() &&
                       size>5 && std::wcslen(value)==size-1)meta.original_exe.assign(value,size-1);
                }
            }
        }
    }
}

struct ImageJob {
    std::uint32_t pid;
    std::uint64_t created;
    std::wstring native;
    bool hash;
};
class ImageResolver final {
public:
    using Id=std::pair<std::uint32_t,std::uint64_t>;
    ImageResolver():thread_([this]{run();}){}
    ~ImageResolver(){
        {std::lock_guard<std::mutex> guard(lock_);quit_.store(true);}
        wake_.notify_one();
        thread_.join();
    }
    bool submit(ImageJob job) {
        std::lock_guard<std::mutex> guard(lock_);
        if(jobs_.size()>=128)return false;
        jobs_.push_back(std::move(job));
        wake_.notify_one();
        return true;
    }
    std::map<Id,ImageHints> results() {
        std::map<Id,ImageHints> out;
        std::lock_guard<std::mutex> guard(lock_);
        out.swap(done_);
        return out;
    }
private:
    using Key=std::tuple<DWORD,DWORD,DWORD,DWORD,std::uint64_t>;
    std::map<Key,ImageHints> cache_;
    std::mutex lock_;
    std::condition_variable wake_;
    std::deque<ImageJob> jobs_;
    std::map<Id,ImageHints> done_;
    std::atomic<bool> quit_{false};
    std::thread thread_;

    std::string digest(HANDLE file,DWORD size) {
        struct Hash {
            BCRYPT_ALG_HANDLE alg=nullptr;
            BCRYPT_HASH_HANDLE state=nullptr;
            ~Hash(){if(state)BCryptDestroyHash(state);if(alg)BCryptCloseAlgorithmProvider(alg,0);}
        } h;
        if(BCryptOpenAlgorithmProvider(&h.alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0 ||
           BCryptCreateHash(h.alg,&h.state,nullptr,0,nullptr,0,0)<0)return {};
        std::array<unsigned char,65536> block;
        DWORD chunk=0;
        for(DWORD left=size;left;){
            DWORD got=0;
            if(quit_.load() || !ReadFile(file,block.data(),(std::min)(left,DWORD(block.size())),&got,nullptr) ||
               !got || BCryptHashData(h.state,block.data(),got,0)<0)return {};
            left-=got;
            // Bound cold-cache throughput (~32 MiB/s before I/O and hashing).
            if(++chunk%16==0)Sleep(32);
        }
        unsigned char sum[32];
        if(BCryptFinishHash(h.state,sum,32,0)<0)return {};
        return std::string(reinterpret_cast<const char*>(sum),sizeof(sum));
    }

    ImageHints inspect(const ImageJob& job) {
        // Only the kernel-reported local device path, never a string from a peer.
        constexpr wchar_t prefix[]=L"\\Device\\HarddiskVolume";
        const auto& n=job.native;
        if(n.compare(0,sizeof(prefix)/sizeof(wchar_t)-1,prefix)!=0)return {};
        const auto first=sizeof(prefix)/sizeof(wchar_t)-1;
        const auto sep=n.find_first_not_of(L"0123456789",first);
        if(sep==first || sep==std::wstring::npos || n[sep]!=L'\\' || n.find(L':')!=std::wstring::npos)return {};
        const std::wstring path=L"\\\\?\\GLOBALROOT"+n;
        LocalFile file(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
                                   FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN,nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        if(file.handle==INVALID_HANDLE_VALUE || GetFileType(file.handle)!=FILE_TYPE_DISK ||
           !GetFileInformationByHandle(file.handle,&info) ||
           (info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_OFFLINE)) ||
           info.nFileSizeHigh || !info.nFileSizeLow || fileStamp(info.ftLastWriteTime)>job.created)return {};
        const Key key{info.dwVolumeSerialNumber,info.nFileIndexHigh,info.nFileIndexLow,
                      info.nFileSizeLow,fileStamp(info.ftLastWriteTime)};
        const bool stable=info.nFileIndexHigh || info.nFileIndexLow;
        auto it=cache_.find(key);
        if(stable && it!=cache_.end())return it->second;
        ImageHints meta;
        readVersion(path.c_str(),meta);
        // Recheck the file identity after path-based version lookups: an update may rename it.
        LocalFile current(CreateFileW(path.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_DELETE,
                                      nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        BY_HANDLE_FILE_INFORMATION again{};
        if(current.handle==INVALID_HANDLE_VALUE || !GetFileInformationByHandle(current.handle,&again) ||
           again.dwVolumeSerialNumber!=info.dwVolumeSerialNumber ||
           again.nFileIndexHigh!=info.nFileIndexHigh || again.nFileIndexLow!=info.nFileIndexLow)return {};
        if(job.hash && info.nFileSizeLow<=128u*1024*1024)
            meta.digest=digest(file.handle,info.nFileSizeLow);
        if(stable){
            if(cache_.size()>=512)cache_.erase(cache_.begin());
            cache_[key]=meta;
        }
        return meta;
    }
    void run() noexcept {
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
        for(;;){
            std::unique_lock<std::mutex> guard(lock_);
            wake_.wait(guard,[&]{return quit_.load() || !jobs_.empty();});
            if(quit_.load())return;
            auto job=std::move(jobs_.front());jobs_.pop_front();
            guard.unlock();
            try {
                auto meta=inspect(job);
                std::lock_guard<std::mutex> finish(lock_);
                if(done_.size()<512)done_[{job.pid,job.created}]=std::move(meta);
            } catch(...) {} // The optional probe must never take down Host.
        }
    }
};
}
#endif
