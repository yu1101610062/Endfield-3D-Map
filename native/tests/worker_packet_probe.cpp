#include "assets/packet.hpp"
#include "assets/scene.hpp"
#include "worker_protocol.hpp"
#include "win32_raii.hpp"
#include <psapi.h>
#include <iostream>
#include <fstream>
using namespace endfield_map;
int wmain(int argc,wchar_t **argv) {
    using namespace assets;
    try {
        require(argc==4,"map_worker_packet_probe <game-root> <scene> <result.json>");
        constexpr size_t limit=2ull*1024*1024*1024;
        win32::Handle job(CreateJobObjectW(nullptr,nullptr));
        win32::check(bool(job.h),"Create offline process-budget job");
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        limits.ProcessMemoryLimit=limit;
        win32::check(SetInformationJobObject(job.h,JobObjectExtendedLimitInformation,&limits,sizeof(limits)),"Set offline process budget");
        win32::check(AssignProcessToJobObject(job.h,GetCurrentProcess()),"Assign offline process budget");
        win32::Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(ipc::Shared),nullptr));
        auto *shared=static_cast<ipc::Shared*>(MapViewOfFile(mapping.h,FILE_MAP_ALL_ACCESS,0,0,sizeof(ipc::Shared)));
        win32::check(shared!=nullptr,"Map offline IPC region");
        struct Unmap {void *p;~Unmap(){UnmapViewOfFile(p);}} unmap{shared};
        std::memset(shared,0,sizeof(ipc::Shared));
        const auto started=GetTickCount64();
        Installation installation(argv[1]);
        const auto name=std::filesystem::path(argv[2]).string();
        auto scene=installation.load(name);
        auto packet=encode_scene_packet(scene);
        require(packet.size()<=shared->bulk.size(),"Encoded scene exceeds shared buffer");
        std::copy(packet.begin(),packet.end(),shared->bulk.begin());
        require(crc32(View(shared->bulk).first(packet.size()))==crc32(packet),"Shared buffer CRC mismatch");
        PROCESS_MEMORY_COUNTERS_EX memory{};memory.cb=sizeof(memory);
        win32::check(GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),sizeof(memory)),"Read offline memory measurement");
        Json result={{"scene",name},{"loaded",true},{"scope","production scene load and encode with IPC mapping; collision-cache generation excluded"},
            {"process_limit_bytes",limit},{"shared_mapping_bytes",sizeof(ipc::Shared)},{"transport_bytes",packet.size()},
            {"peak_commit_bytes",memory.PeakPagefileUsage},{"peak_working_set_bytes",memory.PeakWorkingSetSize},
            {"elapsed_ms",GetTickCount64()-started},{"shared_crc_verified",true}};
        std::ofstream(std::filesystem::path(argv[3]))<<result.dump(2);
        std::cout<<result.dump()<<'\n';return 0;
    }catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}
}
