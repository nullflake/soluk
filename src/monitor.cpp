#include "providers.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <numeric>
#include <set>
#include <pwd.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>

namespace iz {
namespace fs = std::filesystem;
using std::istringstream;

static vector<string> list(const string &dir) {
  vector<string> files;
  std::error_code ec;
  for (fs::directory_iterator i(dir,ec),end; !ec && i!=end; i.increment(ec))
    files.push_back(i->path().filename());
  std::ranges::sort(files);
  return files;
}
static void sensors(Snapshot &s) {
  int best = 0;
  for (const auto &hw : list("/sys/class/hwmon")) {
    string base = "/sys/class/hwmon/"+hw+"/";
    string chip = readFile(base+"name");
    for (const auto &file : list(base)) {
      if (!file.ends_with("_input") && !file.ends_with("_average")) continue;
      if (file.starts_with("fan") || file.starts_with("power") || file.starts_with("in")) {
        auto input=readFile(base+file);
        if (input.empty()) continue;
        auto field=file.substr(0,file.find('_'));
        auto label=readFile(base+field+"_label");
        auto value=std::atof(input.c_str());
        if (!value && file.starts_with("in")) continue; // Unconnected input
        auto quantity=file.starts_with("fan")?pretty(value,0)+" RPM":
          file.starts_with("power")?pretty(value/1e6)+" W":pretty(value/1000)+" V";
        s.extraSensors.emplace_back(chip+" · "+(label.empty()?field:label),quantity);
        continue;
      }
      if (!file.starts_with("temp")) continue;
      auto input = readFile(base+file);
      if (input.empty()) continue;
      double c = std::atof(input.c_str())/1000;
      if (c < 0 || c > 150) continue;
      auto label = readFile(base+file.substr(0,file.size()-6)+"_label");
      s.sensors.emplace_back(chip+" · "+(label.empty()?file.substr(0,file.size()-6):label),c);
      if (chip=="nvme" && (label=="Composite" || s.diskTemp<0))
        s.diskTemp=std::max(s.diskTemp,c);
      if (chip=="k10temp" || chip=="coretemp" || chip=="zenpower" || chip=="cpu_thermal") {
        int rank = label=="Tdie" || label.starts_with("Package") ? 3 : label=="Tctl" ? 2 : 1;
        if (rank>best || (rank==best && c>s.cpuTemp)) { s.cpuTemp=c; best=rank; }
      }
    }
  }
}
// Standard DRM counters vary by driver. Missing fields stay unknown.
static GPU drmGpu() {
  for (auto &card:list("/sys/class/drm")) {
    if (!card.starts_with("card") || card.contains('-')) continue;
    string base="/sys/class/drm/"+card+"/device/";
    auto vendor=readFile(base+"vendor");
    if (vendor!="0x1002" && vendor!="0x8086") continue;
    GPU result;
    result.name=readFile(base+"product_name");
    if (result.name.empty()) result.name=(vendor=="0x1002"?"AMD · ":"Intel · ")+card;
    auto number=[](string path,double divisor=1.) {
      auto raw=readFile(path);
      return raw.empty()?-1.:std::atof(raw.c_str())/divisor;
    };
    result.usage=number(base+"gpu_busy_percent");
    result.used=number(base+"mem_info_vram_used");
    result.total=number(base+"mem_info_vram_total");
    for (auto &hw:list(base+"hwmon")) {
      auto path=base+"hwmon/"+hw+"/";
      result.temperature=number(path+"temp1_input",1000);
      result.watts=number(path+"power1_average",1e6);
      if (result.watts<0) result.watts=number(path+"power1_input",1e6);
      result.clock=number(path+"freq1_input",1e6);
      auto speed=number(path+"fan1_input"),max=number(path+"fan1_max");
      if (max>0 && speed>=0) result.fan=100*speed/max;
    }
    return result;
  }
  return {};
}
// Follow a partition or a mapped device down to the disks that hold it.
static void holders(const string &device,std::set<string> &disks,int depth=0) {
  std::error_code ec;
  auto path=fs::canonical(device,ec);
  if (ec || depth>8) return;
  if (fs::exists(path/"partition",ec)) path=path.parent_path();
  auto below=list(path/"slaves");
  if (below.empty()) disks.insert(path.filename());
  for (auto &next:below) holders("/sys/class/block/"+next,disks,depth+1);
}
// Only local block devices. A network share that hangs would block sampling.
vector<Volume> listVolumes(const string &mounts) {
  std::map<dev_t,string> points;
  istringstream lines(mounts);
  for (string text;getline(lines,text);) {
    istringstream fields(text);
    string skip,point,type,source;
    fields >> skip >> skip >> skip >> skip >> point;
    while (fields >> skip && skip!="-") {}
    fields >> type >> source;
    struct stat info{};
    if (!source.starts_with("/dev/") || stat(source.c_str(),&info) || !S_ISBLK(info.st_mode)) continue;
    // Bind mounts and subvolumes share their space. Keep the shortest path.
    auto &known=points[info.st_rdev];
    if (known.empty() || point.size()<known.size()) known=point;
  }
  vector<Volume> volumes;
  for (auto &[device,point]:points) {
    string path; // The kernel writes spaces as \040
    for (size_t i=0;i<point.size();i++)
      if (point[i]=='\\' && i+3<point.size()) { path+=char(std::strtol(point.substr(i+1,3).c_str(),nullptr,8)); i+=3; }
      else path+=point[i];
    struct statvfs space{};
    if (statvfs(path.c_str(),&space) || !space.f_blocks) continue;
    std::set<string> disks;
    holders("/sys/dev/block/"+std::to_string(major(device))+":"+std::to_string(minor(device)),disks);
    double unit=space.f_frsize;
    for (auto &disk:disks)
      volumes.push_back({disk,path,unit*space.f_blocks,unit*(space.f_blocks-space.f_bfree),unit*space.f_bavail});
  }
  std::ranges::sort(volumes,{},&Volume::path);
  return volumes;
}
std::array<double,5> Snapshot::metrics() const {
  return {cpu,memory ? used/memory*100 : -1,gpu.usage,read+write,rx+tx};
}
// Reading PSS makes the kernel walk every mapping of a process, which costs far
// more than all other counters together. Read new processes at once, then
// those whose RSS moved, then the oldest values, within a fixed time share.
void Monitor::proportional(Snapshot &s,double seconds) {
  struct Stale { Cached *item; Process *process; bool changed; };
  vector<Stale> queue;
  auto read=[&](Cached &item,const Process &p) {
    auto rollup=readFile("/proc/"+std::to_string(p.pid)+"/smaps_rollup");
    auto pos=rollup.find("\nPss:");
    item.pss=pos==string::npos?-1:1024*std::atof(rollup.c_str()+pos+5);
    item.rss=p.ram;
    item.rollup=s.time;
  };
  for (auto &p:s.processes) {
    auto &item=cache.at(p.key());
    auto age=s.time-item.rollup;
    if (item.rollup==Clock::time_point{}) read(item,p);
    else if (bool changed=item.pss>=0 && std::abs(p.ram-item.rss)>std::max(MiB,item.rss*.02);
             age>std::chrono::seconds(changed?3:30)) queue.push_back({&item,&p,changed});
  }
  std::ranges::sort(queue,[](const Stale &a,const Stale &b) {
    return a.changed!=b.changed?a.changed:a.item->rollup<b.item->rollup;
  });
  auto deadline=Clock::now()+std::chrono::microseconds(int(10000*std::clamp(seconds,.5,5.)));
  for (auto &stale:queue) {
    read(*stale.item,*stale.process);
    if (Clock::now()>deadline) break;
  }
  for (auto &p:s.processes) p.pss=cache.at(p.key()).pss;
}
Snapshot Monitor::sample(int catalog,unsigned refresh) {
  Snapshot s;
  if (refresh!=revision) {
    revision=refresh;
    baseCatalog.reset();
    cache.clear();
  }
  s.revision=revision;
  s.listed=catalog;
  s.baseline=!previous.empty();
  s.time=Clock::now();
  double seconds=std::max(0.001,std::chrono::duration<double>(s.time-last).count());
  last=s.time;
  decltype(previous) now;
  auto delta = [&](const string &key, std::array<U64,3> value) {
    now[key]=value;
    std::array<double,3> result{};
    if (auto it=previous.find(key); it!=previous.end())
      for (int n=0; n<3; ++n)
        if (value[n]>=it->second[n]) result[n]=double(value[n]-it->second[n]);
    return result;
  };
  string line,key;
  istringstream statFile(readFile("/proc/stat",1024*1024));
  while (getline(statFile,line) && line.starts_with("cpu")) {
    istringstream fields(line);
    fields >> key;
    U64 a[8]{};
    for (auto &v:a) fields >> v;
    auto [total,idle,unused]=delta(key,{std::accumulate(a,a+8,U64{}),a[3]+a[4]});
    double usage=total ? std::clamp(100*(1-idle/total),0.,100.) : 0;
    if (key=="cpu") s.cpu=usage;
    else {
      s.cores.push_back(usage);
      s.cpuIds.push_back(std::atoi(key.c_str()+3));
    }
  }
  istringstream cpuInfo(readFile("/proc/cpuinfo",1024*1024));
  int count=0;
  std::set<std::pair<int,int>> cores;
  int socket=0;
  while (getline(cpuInfo,line)) {
    auto colon=line.find(':');
    if (colon==string::npos) continue;
    auto value=line.c_str()+colon+1;
    if (line.starts_with("physical id")) socket=std::atoi(value);
    if (line.starts_with("core id")) cores.emplace(socket,std::atoi(value));
    if (line.starts_with("model name")) s.model=*value==' '?value+1:value;
    if (line.starts_with("cpu MHz")) {
      s.mhz+=std::atof(value);
      ++count;
    }
  }
  if (count) s.mhz/=count;
  s.physicalCores=cores.size();
  int index=0;
  for (auto name:{"cpu","memory","io"}) {
    auto pressure=readFile(string("/proc/pressure/")+name);
    auto pos=pressure.find("avg10=");
    if (pos!=string::npos) s.psi[index]=std::atof(pressure.c_str()+pos+6);
    ++index;
  }
  s.uptime=std::atof(readFile("/proc/uptime").c_str());
  istringstream mem(readFile("/proc/meminfo"));
  std::map<string,double> values;
  U64 n;
  while (getline(mem,line)) {
    istringstream fields(line);
    if (fields >> key >> n) values[key]=n*1024.;
  }
  s.memory=values["MemTotal:"];
  double available=values.contains("MemAvailable:")?values["MemAvailable:"]:
    values["MemFree:"]+values["Buffers:"]+values["Cached:"]+values["SReclaimable:"]-values["Shmem:"];
  s.used=std::clamp(s.memory-available,0.,s.memory);
  s.swap=values["SwapTotal:"];
  s.swapped=s.swap-values["SwapFree:"];
  s.cached=values["Cached:"];
  for (const auto &disk:list("/sys/block")) {
    string base="/sys/block/"+disk+"/";
    if (access((base+"device").c_str(),F_OK)) continue;
    istringstream fields(readFile(base+"stat"));
    U64 f[11]{};
    for (auto &v:f) fields >> v;
    if (!fields) continue;
    auto [r,w,t]=delta("disk/"+disk,{f[2],f[6],f[9]});
    double size=std::atof(readFile(base+"size").c_str())*512;
    if (!size) continue;
    s.disks.push_back({disk,512*r/seconds,512*w/seconds,std::min(100.,t/seconds/10),size});
    s.read+=s.disks.back().read;
    s.write+=s.disks.back().write;
  }
  if (lastVolumes==Clock::time_point{} || s.time-lastVolumes>std::chrono::seconds(10)) {
    volumes=listVolumes(readFile("/proc/self/mountinfo",1024*1024));
    lastVolumes=s.time;
  }
  s.volumes=volumes;
  istringstream network(readFile("/proc/net/dev"));
  bool physical=false;
  while (getline(network,line)) {
    auto colon=line.find(':');
    if (colon==string::npos) continue;
    string dev=line.substr(0,colon);
    dev.erase(0,dev.find_first_not_of(' '));
    if (dev=="lo") continue;
    istringstream fields(line.substr(colon+1));
    U64 f[9]{};
    for (auto &v:f) fields >> v;
    if (!fields) continue;
    auto [r,t,unused]=delta("net/"+dev,{f[0],f[8]});
    s.networks.push_back({dev,r/seconds,t/seconds});
    if (!access(("/sys/class/net/"+dev+"/device").c_str(),F_OK)) {
      physical=true;
      s.rx+=r/seconds;
      s.tx+=t/seconds;
    }
  }
  if (!physical) for (auto &net:s.networks) { s.rx+=net.rx; s.tx+=net.tx; }
  sensors(s);
  std::set<string> activePackages;
  double ticks=seconds*sysconf(_SC_CLK_TCK)*std::max<size_t>(1,s.cores.size());
  for (auto &dir:list("/proc")) {
    if (dir.empty() || !isdigit(dir[0])) continue;
    string base="/proc/"+dir+"/";
    Process p;
    p.pid=std::atoi(dir.c_str());
    struct stat info{};
    if (stat(base.c_str(),&info) || !parseStat(readFile(base+"stat"),p)) continue;
    p.uid=info.st_uid;
    auto &item=cache[p.key()];
    p.exe=executablePath(base+"exe");
    bool identify=item.comm!=p.comm || item.exe!=p.exe || item.owner!=info.st_uid ||
      s.time-item.identity>std::chrono::seconds(10);
    if (identify) {
      item.uid=item.owner=info.st_uid;
      istringstream status(readFile(base+"status"));
      while (getline(status,line))
        if (line.starts_with("Uid:")) { istringstream(line.substr(4)) >> item.uid; break; }
    }
    p.uid=item.uid;
    if (!users.contains(p.uid)) {
      char buffer[16384];
      passwd pwd{}, *user=nullptr;
      getpwuid_r(p.uid,&pwd,buffer,sizeof buffer,&user);
      users[p.uid]=user ? string(user->pw_name) : std::to_string(p.uid);
    }
    p.user=users[p.uid];
    if (identify) {
      if (item.exe!=p.exe) item.rollup={};
      item.identity=s.time;
      item.comm=p.comm;
      item.exe=p.exe;
      item.args=commandLine(readFile(base+"cmdline",16384));
      item.cgroup=readFile(base+"cgroup");
      item.package=p.uid==getuid()?packageHints(base,p.exe,item.args):PackageHints{};
    }
    if (p.uid==getuid()) {
      p.package=item.package;
      activePackages.insert(item.package.dataDirs.begin(),item.package.dataDirs.end());
    }
    p.args=item.args;
    p.cgroup=item.cgroup;
    istringstream io(readFile(base+"io"));
    bool haveRead=false,haveWrite=false;
    while (io >> key >> n) {
      if (key=="read_bytes:") { p.in=n; haveRead=true; }
      if (key=="write_bytes:") { p.out=n; haveWrite=true; }
    }
    auto cpu=delta(p.key(),{p.ticks})[0];
    p.cpu=std::min(100.,100*cpu/ticks);
    // A missing I/O sample breaks the counter baseline, independently of CPU.
    p.io=haveRead && haveWrite;
    if (p.io) {
      auto [r,w,unused]=delta("io/"+p.key(),{p.in,p.out});
      p.read=r/seconds;
      p.write=w/seconds;
    }
    s.processes.push_back(std::move(p));
  }
  std::erase_if(cache,[&](auto &kv){return !now.contains(kv.first);});
  previous=std::move(now);
  proportional(s,seconds);
  if (catalog==3) { s.services=listServices(s.serviceError); }
  if (catalog==4) s.startup=listStartup();
  traffic.sample(s.processes,seconds);
  // Reuse the immutable XDG index when transient package outputs come and go.
  if (!baseCatalog || s.time-lastCatalog>std::chrono::seconds(30)) {
    baseCatalog=std::make_shared<Resolver>();
    resolver.reset();
    lastCatalog=s.time;
  }
  if (!resolver || packages!=activePackages) {
    packages=std::move(activePackages);
    resolver=packages.empty()?baseCatalog:std::make_shared<Resolver>(*baseCatalog,packages);
    lastBus={};
  }
  s.catalog=resolver;
  if (lastBus==Clock::time_point{} || s.time-lastBus>=std::chrono::seconds(3)) {
    busOwners=sessionOwners(*resolver,s.processes);
    lastBus=s.time;
  }
  for (auto &p:s.processes)
    if (auto it=busOwners.find(p.key());it!=busOwners.end()) p.busNames=it->second;
  resolver->resolve(s.processes);
  s.gpu=nvidia.sample(s.processes);
  if (s.gpu.name.empty()) s.gpu=drmGpu();
  return s;
}
}
