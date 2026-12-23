#pragma once
#include <array>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include <sys/types.h>

struct _GCancellable;
namespace iz {
using std::string;
using std::vector;
using Clock = std::chrono::steady_clock;
using U64 = uint64_t;
constexpr double MiB = 1048576;
string readFile(const string &path, size_t limit = 65536);
string clean(string s);
string unitLabel(string id);
string lower(string s);
string fold(const string &s);
string executablePath(const string &link);
vector<string> commandLine(const string &raw);
string pretty(double value, int digits = 1);
string bytes(double n);
string percentage(double n);
string temp(double n);

struct PackageHints {
  string flatpak, snap, appImage;
  std::set<string> dataDirs;
};
struct LaunchProfile {
  string name,windowClass,profile;
  bool separate=false;
  bool named() const { return !name.empty() || !windowClass.empty(); }
};
struct Process {
  int pid{}, parent{}, nice{}, threads{};
  uid_t uid{};
  U64 start{}, ticks{}, in{}, out{};
  char state{};
  string comm, exe, cgroup, user, name, id, icon, wmClass;
  vector<string> args;
  double cpu{}, ram{}, read = -1, write = -1, gpu = -1, vram = -1;
  double pss=-1,net=-1,enc=-1,dec=-1;
  bool io{};
  PackageHints package;
  LaunchProfile launch;
  vector<string> busNames;
  string evidence,instance,appUnit,groupId;
  bool inferred=false,conflict=false;
  string key() const;
  string appKey() const { return (groupId.empty()?id:groupId)+"@"+std::to_string(uid); }
};
bool parseStat(const string &s, Process &p);
struct Application {
  string id, name, icon, wmClass;
  bool terminal=false;
  string launcher;
  string profile;
  bool handler=false; // Only opens links on behalf of a program
};
class Resolver {
  struct Candidate { Application entry; int rank{}; };
  std::map<string,Candidate> index;
  std::map<string,size_t> prefixLengths;
  std::set<string> visited;
  void offer(const Application &entry,const string &key,int rank);
  void alias(const Application &entry,const string &key,int rank);
  void scan(const vector<string> &dataDirs,const std::set<string> &packages={});
  const Application *find(const string &key) const;
  void identify(Process &p) const;
public:
  explicit Resolver(bool desktop = true,const std::set<string> &packages={});
  Resolver(const Resolver &base,const std::set<string> &packages):Resolver(base) { scan({},packages); }
  static string packageData(const string &exe);
  explicit Resolver(const vector<string> &dataDirs) { scan(dataDirs); }
  void registerApp(Application entry, const vector<string> &aliases);
  const Application *desktop(const string &key) const;
  const Application *windowEntry(const string &id) const;
  const Application *windowHint(const string &id) const;
  const Application *byId(const string &id) const;
  const Application *host(const Application &profile) const;
  void resolve(vector<Process> &processes) const;
};
struct Target { int pid; U64 start; };
string signalTargets(const vector<Target> &targets, int sig);

struct GPU {
  string name;
  double usage = -1, temperature = -1, used = -1, total = -1, watts = -1,
         clock = -1, fan = -1, enc=-1, dec=-1;
};
class Nvidia {
  struct State;
  std::unique_ptr<State> state;
public:
  Nvidia();
  ~Nvidia();
  GPU sample(vector<Process> &processes);
};
struct Disk {
  string name;
  double read{}, write{}, busy{}, size{};
};
struct Network { string name; double rx{}, tx{}; };
struct Volume { string disk,path; double size{}, used{}, available{}; };
struct Unit {
  string id,name,state,detail;
  bool system=false,enabled=false;
  string source;
};
struct Snapshot {
  unsigned revision{};
  int listed{}; // Page whose services or startup entries were read
  std::shared_ptr<const Resolver> catalog;
  std::array<double,3> psi{-1,-1,-1};
  vector<Unit> services,startup;
  string serviceError;
  int physicalCores{};
  Clock::time_point time;
  bool baseline=true; // Rates need an earlier sample to compare with
  string model;
  double cpu{}, mhz{}, cpuTemp = -1, diskTemp = -1, uptime{};
  double memory{}, used{}, swap{}, swapped{}, cached{};
  double read{}, write{}, rx{}, tx{};
  vector<double> cores;
  vector<int> cpuIds;
  int cpuId(size_t n) const { return n<cpuIds.size()?cpuIds[n]:int(n); }
  vector<std::pair<string,double>> sensors;
  vector<std::pair<string,string>> extraSensors;
  vector<Disk> disks;
  vector<Network> networks;
  vector<Volume> volumes;
  GPU gpu;
  vector<Process> processes;
  std::array<double,5> metrics() const;
};
class Traffic {
  struct Flow { U64 bytes{}; string owner; };
  std::map<U64,Flow> flows;
  Clock::time_point lastScan{};
public:
  bool sample(vector<Process> &processes,double seconds);
};
class Monitor {
  unsigned revision{};
  std::shared_ptr<const Resolver> baseCatalog,resolver;
  std::set<string> packages;
  Clock::time_point lastBus{};
  std::map<string,vector<string>> busOwners;
  Nvidia nvidia;
  std::map<string,std::array<U64,3>> previous;
  std::map<uid_t,string> users;
  struct Cached {
    string comm,exe,cgroup;
    PackageHints package;
    vector<string> args;
    Clock::time_point identity,rollup;
    double pss=-1,rss{};
    uid_t uid{},owner{};
  };
  std::map<string,Cached> cache;
  Traffic traffic;
  Clock::time_point last,lastCatalog,lastVolumes;
  vector<Volume> volumes;
  void proportional(Snapshot &s,double seconds);
public:
  Snapshot sample(int catalog=0,unsigned refresh=0);
};
vector<Volume> listVolumes(const string &mounts);
vector<Unit> listStartup();
vector<Unit> listServices(string &error);
string changeUnit(const Unit&,int,_GCancellable *cancel=nullptr);
string tune(const vector<Target>&,int,const vector<int>&);
struct Window {
  string id,title;
  bool active{};
  void *handle{};
  string key;
  int pid{}; // Optional owner from a window provider
  U64 start{};
};
struct Instance {
  string key;
  vector<int> members;
};
struct WindowLink {
  string key,name,icon,reason,instance;
  bool related=false,profile=false;
  bool operator==(const WindowLink&) const = default;
};
struct AppGroup {
  string key,name,icon;
  std::map<string,Instance> instances;
  vector<WindowLink> windows;
  bool restricted=false;
};
using Windows=std::map<string,Window>;
std::map<string,AppGroup> associate(const Snapshot&,const Windows&);
PackageHints packageHints(const string &proc,const string &exe,const vector<string> &args);
string appUnit(const string &cgroup);
string unitAppId(const string &unit);
}
