#include "providers.hpp"
#include <algorithm>
#include <filesystem>
#include <sstream>
#include <unistd.h>

namespace iz {
namespace fs=std::filesystem;

// Prefer the unified hierarchy, then the systemd controller on cgroup v1.
// A delegated subgroup can sit below the actual app unit.
string appUnit(const string &cgroup) {
  std::istringstream input(cgroup);
  string fallback;
  for (string line;std::getline(input,line);) {
    auto slash=line.find('/');
    if (slash==string::npos) continue;
    bool unified=line.starts_with("0::");
    if (!unified && !line.substr(0,slash).contains("name=systemd")) continue;
    for (auto &part:fs::path(line.substr(slash))) {
      auto unit=part.string();
      if (!unit.starts_with("app-") || !(unit.ends_with(".scope") || unit.ends_with(".service"))) continue;
      if (unified) return unit;
      fallback=unit;
    }
  }
  return fallback;
}
string unitAppId(const string &unit) {
  if (!unit.starts_with("app-")) return {};
  string id=unit.substr(4);
  if (id.ends_with(".scope")) {
    id.resize(id.size()-6);
    auto end=id.rfind('-');
    if (end==string::npos) return {};
    id.resize(end);
  } else if (id.ends_with(".service")) {
    id.resize(id.size()-8);
    if (auto end=id.find('@');end!=string::npos) id.resize(end);
  } else return {};
  // Decode the app ID after removing the instance suffix.
  for (size_t i=0;(i=id.find("\\x",i))!=string::npos;) {
    if (i+3>=id.size()) return {};
    int hi=g_ascii_xdigit_value(id[i+2]),lo=g_ascii_xdigit_value(id[i+3]);
    if (hi<0 || lo<0 || hi*16+lo<32) return {};
    id.replace(i,4,1,char(hi*16+lo));
    ++i;
  }
  return id;
}

static string flatpakId(const string &proc) {
  auto info=readFile(proc+"root/.flatpak-info");
  if (info.empty()) return {};
  auto file=g_key_file_new();
  g_key_file_load_from_data(file,info.data(),info.size(),G_KEY_FILE_NONE,nullptr);
  auto value=g_key_file_get_string(file,"Application","name",nullptr);
  string id=value?value:"";
  g_free(value);
  g_key_file_unref(file);
  return id;
}
static string snapName(const string &exe) {
  for (string prefix:{"/snap/","/var/lib/snapd/snap/"}) {
    if (!exe.starts_with(prefix)) continue;
    auto end=exe.find('/',prefix.size());
    if (end!=string::npos) return exe.substr(prefix.size(),end-prefix.size());
  }
  return {};
}
static string imagePath(const string &proc,const string &exe) {
  // Do not retain the environment or inherit an image ID in external tools.
  if (!exe.contains("/.mount_")) return {};
  auto env=readFile(proc+"environ",131072);
  for (size_t i=0;i<env.size();) {
    auto end=env.find('\0',i);
    if (end==string::npos) break;
    if (env.compare(i,10,"APPIMAGE=/")==0) return env.substr(i+9,end-i-9);
    i=end+1;
  }
  return {};
}
PackageHints packageHints(const string &proc,const string &exe,const vector<string> &args) {
  PackageHints hints;
  if (exe.starts_with("/app/")) hints.flatpak=flatpakId(proc);
  hints.snap=snapName(exe);
  hints.appImage=imagePath(proc,exe);
  // A wrapper and its actual binary can be in different store outputs.
  auto add=[&](const string &path) {
    if (!path.starts_with("/nix/store/") || path.contains("/../")) return;
    if (auto dir=Resolver::packageData(path); !dir.empty()) hints.dataDirs.insert(dir);
  };
  add(exe);
  if (!args.empty() && args.front()!=exe) add(args.front());
  if (fs::path(exe).filename().string().contains("electron")) {
    for (auto &arg:args) if (arg.ends_with(".asar")) { add(arg); break; }
  }
  return hints;
}

// Query only names that are already on the session bus. Never activate an
// application. Limit latency on the sampler thread and key cached results by
// process lifetime, not PID alone.
BusOwners sessionOwners(const Resolver &catalog,const vector<Process> &ps) {
  if (!g_getenv("DBUS_SESSION_BUS_ADDRESS")) return {};
  auto bus=g_bus_get_sync(G_BUS_TYPE_SESSION,nullptr,nullptr);
  if (!bus) return {};
  auto result=queryOwners(bus,catalog,ps);
  g_object_unref(bus);
  return result;
}
BusOwners queryOwners(GDBusConnection *bus,const Resolver &catalog,const vector<Process> &ps) {
  BusOwners owners;
  auto deadline=Clock::now()+std::chrono::milliseconds(65);
  auto call=[&](const char *method,GVariant *args,const GVariantType *type) {
    return g_dbus_connection_call_sync(bus,"org.freedesktop.DBus","/org/freedesktop/DBus",
      "org.freedesktop.DBus",method,args,type,G_DBUS_CALL_FLAGS_NO_AUTO_START,40,nullptr,nullptr);
  };
  if (auto reply=call("ListNames",nullptr,G_VARIANT_TYPE("(as)"))) {
    std::map<unsigned,const Process*> procs;
    for (auto &p:ps) if (p.uid==getuid()) procs.emplace(p.pid,&p);
    GVariantIter *names;
    g_variant_get(reply,"(as)",&names);
    const char *name;
    while (Clock::now()<deadline && g_variant_iter_next(names,"&s",&name)) {
      if (*name==':') continue;
      auto app=catalog.byId(name);
      if (!app || app->id!=name) continue;
      auto pidReply=call("GetConnectionUnixProcessID",g_variant_new("(s)",name),G_VARIANT_TYPE("(u)"));
      if (!pidReply) continue;
      unsigned pid;
      g_variant_get(pidReply,"(u)",&pid);
      g_variant_unref(pidReply);
      if (auto it=procs.find(pid);it!=procs.end()) owners[it->second->key()].push_back(name);
    }
    g_variant_iter_free(names);
    g_variant_unref(reply);
  }
  return owners;
}
}
