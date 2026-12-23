#include "model.hpp"
#include <algorithm>
#include <dlfcn.h>
#include <filesystem>
#include <limits>

namespace iz {
// Optional NVML ABI. Keep the UI usable even if the driver is absent.
namespace {
using Device = void *;
struct Memory { unsigned long long total,free,used; };
struct Util { unsigned gpu,memory; };
struct ProcessInfo { unsigned pid; unsigned long long memory; unsigned gpuInstance,computeInstance; };
struct Sample { unsigned pid; unsigned long long timestamp; unsigned sm,mem,enc,dec; };
}
struct Nvidia::State {
  void *library{};
  Device device{};
  bool initialized{};
  string name;
  GPU details;
  Clock::time_point detailTime{};
  template<class... A> int call(const char *key,A... args) {
    auto f=reinterpret_cast<int(*)(A...)>(dlsym(library,key));
    return f ? f(args...) : -1;
  }
  ~State() {
    if (initialized) call("nvmlShutdown");
    if (library) dlclose(library);
  }
};
Nvidia::Nvidia() : state(std::make_unique<State>()) {
  auto &d=*state;
  std::error_code ec;
  for (auto &entry:std::filesystem::directory_iterator("/proc/driver/nvidia/gpus",ec)) {
    auto line=readFile(entry.path().string()+"/information");
    auto start=line.find_first_not_of(" \t",6);
    if (line.starts_with("Model:") && start!=string::npos)
      d.name=line.substr(start,line.find('\n')-start);
    break;
  }
  for (auto lib:{"/run/opengl-driver/lib/libnvidia-ml.so.1","libnvidia-ml.so.1"}) {
    d.library=dlopen(lib,RTLD_LAZY | RTLD_LOCAL);
    if (d.library) break;
  }
  if (!d.library || d.call("nvmlInit_v2")) return;
  d.initialized=true;
  if (d.call("nvmlDeviceGetHandleByIndex_v2",0u,&d.device)) { d.device=nullptr; return; }
  char name[128]{};
  if (!d.call("nvmlDeviceGetName",d.device,name,128u)) d.name=name;
}
Nvidia::~Nvidia()=default;
GPU Nvidia::sample(vector<Process> &ps) {
  auto &d=*state;
  GPU gpu;
  gpu.name=d.name;
  if (!d.device) return gpu;
  Util util{};
  Memory mem{};
  unsigned value{};
  if (!d.call("nvmlDeviceGetUtilizationRates",d.device,&util)) gpu.usage=util.gpu;
  if (!d.call("nvmlDeviceGetMemoryInfo",d.device,&mem)) { gpu.used=mem.used; gpu.total=mem.total; }
  if (!d.call("nvmlDeviceGetTemperature",d.device,0u,&value)) gpu.temperature=value;
  // These queries each take several milliseconds in the driver.
  if (Clock::now()-d.detailTime>std::chrono::milliseconds(2900)) {
    d.detailTime=Clock::now();
    d.details={};
    unsigned period{};
    if (!d.call("nvmlDeviceGetPowerUsage",d.device,&value)) d.details.watts=value/1000.;
    if (!d.call("nvmlDeviceGetClockInfo",d.device,0u,&value)) d.details.clock=value;
    if (!d.call("nvmlDeviceGetFanSpeed",d.device,&value)) d.details.fan=value;
    if (!d.call("nvmlDeviceGetEncoderUtilization",d.device,&value,&period)) d.details.enc=value;
    if (!d.call("nvmlDeviceGetDecoderUtilization",d.device,&value,&period)) d.details.dec=value;
  }
  gpu.watts=d.details.watts; gpu.clock=d.details.clock; gpu.fan=d.details.fan;
  gpu.enc=d.details.enc; gpu.dec=d.details.dec;
  std::map<unsigned,Process*> byPid;
  for (auto &p:ps) byPid[p.pid]=&p;
  for (auto key:{"nvmlDeviceGetGraphicsRunningProcesses_v3","nvmlDeviceGetComputeRunningProcesses_v3"}) {
    unsigned count=64;
    vector<ProcessInfo> items(count);
    auto rc=d.call(key,d.device,&count,items.data());
    if (rc==7 && count<65536) {
      items.resize(count);
      rc=d.call(key,d.device,&count,items.data());
    }
    if (rc) continue;
    for (unsigned i=0;i<count;++i) {
      auto &v=items[i];
      if (byPid.contains(v.pid) && v.memory!=std::numeric_limits<unsigned long long>::max())
        byPid.at(v.pid)->vram=v.memory;
    }
  }
  // The driver samples processes irregularly, often seconds apart. Read a short
  // window, since asking only for new samples would mostly find none. A process
  // without one stays unknown, because the card can still be busy with it.
  unsigned long long since=std::chrono::duration_cast<std::chrono::microseconds>(
    std::chrono::system_clock::now().time_since_epoch()-std::chrono::seconds(3)).count();
  unsigned count=512;
  vector<Sample> samples(count);
  auto rc=d.call("nvmlDeviceGetProcessUtilization",d.device,samples.data(),&count,since);
  if (rc==7 && count<65536) {
    samples.resize(count);
    rc=d.call("nvmlDeviceGetProcessUtilization",d.device,samples.data(),&count,since);
  }
  if (!rc) {
    std::map<unsigned,unsigned long long> newest;
    for (unsigned i=0;i<count;i++) {
      auto &v=samples[i];
      if (byPid.contains(v.pid) && v.sm<=100 && newest[v.pid]<=v.timestamp) {
        newest[v.pid]=v.timestamp;
        auto p=byPid.at(v.pid);
        p->gpu=v.sm;
        if (v.enc<=100) p->enc=v.enc;
        if (v.dec<=100) p->dec=v.dec;
      }
    }
  }
  return gpu;
}
}
