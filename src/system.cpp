#include "providers.hpp"
#include <algorithm>
#include <filesystem>
#include <gio/gio.h>
#include <sched.h>
#include <set>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

namespace iz {
namespace fs=std::filesystem;
static GVariant *manager(bool system,const char *method,string &error) {
  GError *e=nullptr;
  auto bus=g_bus_get_sync(system?G_BUS_TYPE_SYSTEM:G_BUS_TYPE_SESSION,nullptr,&e);
  GVariant *result=nullptr;
  if (bus) {
    result=g_dbus_connection_call_sync(bus,"org.freedesktop.systemd1","/org/freedesktop/systemd1",
      "org.freedesktop.systemd1.Manager",method,nullptr,nullptr,G_DBUS_CALL_FLAGS_NONE,1500,nullptr,&e);
    g_object_unref(bus);
  }
  if (e) { error=e->message; g_error_free(e); }
  return result;
}
vector<Unit> listServices(string &error) {
  vector<Unit> units;
  for (bool system:{false,true}) {
    auto result=manager(system,"ListUnits",error);
    if (!result) continue;
    GVariantIter *iter;
    g_variant_get(result,"(a(ssssssouso))",&iter);
    const char *id,*name,*load,*state,*detail,*follow,*path,*type,*job;
    guint32 number;
    while (g_variant_iter_next(iter,"(&s&s&s&s&s&s&ou&s&o)",&id,&name,&load,&state,&detail,&follow,&path,&number,&type,&job)) {
      if (string(id).ends_with(".service"))
        units.push_back({id,name,state,detail,system,string(state)=="active"});
    }
    g_variant_iter_free(iter);
    g_variant_unref(result);
  }
  std::ranges::sort(units,{},&Unit::id);
  return units;
}
// systemd accepts a request before running it. Wait for the job result so a
// unit that fails to start is not reported as a success. Runs off the UI
// thread because authorization may wait for the user.
string runJob(GDBusConnection *bus,const string &unit,const char *method,GCancellable *cancel) {
  constexpr char name[]="org.freedesktop.systemd1",path[]="/org/freedesktop/systemd1",
    iface[]="org.freedesktop.systemd1.Manager";
  using Results=std::map<string,string>;
  Results finished;
  auto context=g_main_context_new();
  g_main_context_push_thread_default(context);
  auto watch=g_dbus_connection_signal_subscribe(bus,g_dbus_connection_get_unique_name(bus)?name:nullptr,
    iface,"JobRemoved",path,nullptr,G_DBUS_SIGNAL_FLAGS_NONE,
    [](GDBusConnection*,const char*,const char*,const char*,const char*,GVariant *args,void *data) {
      if (!g_variant_is_of_type(args,G_VARIANT_TYPE("(uoss)"))) return;
      guint32 id;
      const char *job,*unit,*result;
      g_variant_get(args,"(u&o&s&s)",&id,&job,&unit,&result);
      (*static_cast<Results*>(data))[job]=result;
    },&finished,nullptr);
  auto call=[&](const char *member,GVariant *args,GError **error) {
    return g_dbus_connection_call_sync(bus,name,path,iface,member,args,nullptr,
      G_DBUS_CALL_FLAGS_ALLOW_INTERACTIVE_AUTHORIZATION,120000,cancel,error);
  };
  if (auto reply=call("Subscribe",nullptr,nullptr)) g_variant_unref(reply);
  GError *error=nullptr;
  string message;
  if (auto reply=call(method,g_variant_new("(ss)",unit.c_str(),"fail"),&error)) {
    string job;
    if (g_variant_is_of_type(reply,G_VARIANT_TYPE("(o)"))) {
      const char *value;
      g_variant_get(reply,"(&o)",&value);
      job=value;
    }
    g_variant_unref(reply);
    auto tick=g_timeout_source_new(200);
    g_source_set_callback(tick,[](void*)->gboolean{return true;},nullptr,nullptr);
    g_source_attach(tick,context);
    auto deadline=Clock::now()+std::chrono::seconds(100);
    while (!finished.contains(job) && !g_cancellable_is_cancelled(cancel) && Clock::now()<deadline)
      g_main_context_iteration(context,true);
    g_source_destroy(tick);
    g_source_unref(tick);
    string verb=string(method)=="StartUnit"?"started":string(method)=="StopUnit"?"stopped":"restarted";
    auto result=finished.find(job);
    message=unit+(result==finished.end()?" · Still in progress":
      result->second=="done"?" "+verb:" · Request failed ("+result->second+")");
  } else message=error?error->message:"Service request failed";
  g_clear_error(&error);
  g_dbus_connection_signal_unsubscribe(bus,watch);
  if (auto reply=call("Unsubscribe",nullptr,nullptr)) g_variant_unref(reply);
  g_main_context_pop_thread_default(context);
  g_main_context_unref(context);
  return message;
}
static string take(gchar *ptr) {
  string s=ptr?ptr:"";
  g_free(ptr);
  return s;
}
static string startupSource(const fs::path &path,char **etag=nullptr) {
  std::error_code ec;
  if (!fs::is_regular_file(path,ec) || fs::file_size(path,ec)>1024*1024) return {};
  auto file=g_file_new_for_path(path.c_str());
  gchar *data=nullptr;
  gsize size=0;
  string source;
  if (g_file_load_contents(file,nullptr,&data,&size,etag,nullptr))
    source.assign(data,size);
  g_free(data);
  g_object_unref(file);
  return source;
}
vector<Unit> listStartup() {
  std::set<string> seen;
  vector<Unit> entries;
  vector<string> dirs{g_get_user_config_dir()};
  for (auto dir=g_get_system_config_dirs();*dir;dir++) dirs.emplace_back(*dir);
  for (auto &dir:dirs) {
    std::error_code ec;
    for (fs::directory_iterator i(dir+"/autostart",ec),end;!ec && i!=end;i.increment(ec)) {
      auto file=i->path();
      if (file.extension()!=".desktop" || !seen.insert(file.filename()).second) continue;
      auto source=startupSource(file);
      auto k=g_key_file_new();
      if (!source.empty() && g_key_file_load_from_data(k,source.data(),source.size(),G_KEY_FILE_NONE,nullptr)
          && g_key_file_has_group(k,"Desktop Entry")) {
        const char *group="Desktop Entry",*key="X-GNOME-Autostart-enabled";
        auto name=take(g_key_file_get_locale_string(k,group,"Name","en",nullptr));
        bool enabled=!g_key_file_get_boolean(k,group,"Hidden",nullptr) &&
          (!g_key_file_has_key(k,group,key,nullptr) || g_key_file_get_boolean(k,group,key,nullptr));
        entries.push_back({file.filename(),name.empty()?file.stem().string():name,
          enabled?"Enabled":"Disabled",file,dir!=dirs[0],enabled,std::move(source)});
      }
      g_key_file_unref(k);
    }
  }
  std::ranges::sort(entries,{},&Unit::name);
  return entries;
}
string changeUnit(const Unit &u,int op,GCancellable *cancel) {
  if (op>=1 && op<=3 && u.id.ends_with(".service")) {
    const char *methods[]={"","StartUnit","StopUnit","RestartUnit"};
    GError *error=nullptr;
    auto bus=g_bus_get_sync(u.system?G_BUS_TYPE_SYSTEM:G_BUS_TYPE_SESSION,cancel,&error);
    if (!bus) {
      string message=error->message;
      g_error_free(error);
      return message;
    }
    auto message=runJob(bus,u.id,methods[op],cancel);
    g_object_unref(bus);
    return message;
  }
  if (op!=4 || !u.id.ends_with(".desktop") || u.id.contains('/')) return "Invalid entry";
  string dir=string(g_get_user_config_dir())+"/autostart";
  auto path=dir+"/"+u.id;
  std::error_code ec;
  if (fs::is_symlink(path,ec) || (u.system && fs::exists(path,ec))) return "Local entry has changed or is a symlink";
  char *tag=nullptr;
  auto current=startupSource(u.detail,&tag);
  auto etag=take(tag);
  if (current.empty() || current!=u.source || (!u.system && (u.detail!=path || etag.empty())))
    return "Startup entry changed. Refresh and try again.";
  if (g_mkdir_with_parents(dir.c_str(),0700)) return g_strerror(errno);
  auto k=g_key_file_new();
  GError *err=nullptr;
  if (g_key_file_load_from_data(k,current.data(),current.size(),
      GKeyFileFlags(G_KEY_FILE_KEEP_COMMENTS|G_KEY_FILE_KEEP_TRANSLATIONS),&err)) {
    g_key_file_set_boolean(k,"Desktop Entry","Hidden",u.enabled);
    if (g_key_file_has_key(k,"Desktop Entry","X-GNOME-Autostart-enabled",nullptr))
      g_key_file_set_boolean(k,"Desktop Entry","X-GNOME-Autostart-enabled",!u.enabled);
    gsize size=0;
    auto data=g_key_file_to_data(k,&size,&err);
    if (data) {
      auto file=g_file_new_for_path(path.c_str());
      if (u.system) {
        // Never overwrite a user override that appeared during confirmation.
        if (auto stream=g_file_create(file,G_FILE_CREATE_PRIVATE,nullptr,&err)) {
          auto out=G_OUTPUT_STREAM(stream);
          bool ok=g_output_stream_write_all(out,data,size,nullptr,nullptr,&err);
          g_output_stream_close(out,nullptr,ok?&err:nullptr);
          g_object_unref(stream);
        }
      } else {
        // Keep the existing mode, including any private or executable bits.
        g_file_replace_contents(file,data,size,etag.c_str(),false,G_FILE_CREATE_NONE,
                                nullptr,nullptr,&err);
      }
      g_object_unref(file);
      g_free(data);
    }
  }
  g_key_file_unref(k);
  string message=err?err->message:"Startup preference saved";
  g_clear_error(&err);
  return message;
}
string tune(const vector<Target> &targets,int nice,const vector<int> &cpus) {
  int ok=0,total=0;
  string error;
  cpu_set_t mask;
  CPU_ZERO(&mask);
  for (int n:cpus) if (n>=0 && n<CPU_SETSIZE) CPU_SET(n,&mask);
  for (auto &target:targets) {
    auto base="/proc/"+std::to_string(target.pid);
    struct stat info{};
    Process p;
    if (target.pid<=1 || target.pid==getpid() || stat(base.c_str(),&info) || info.st_uid!=getuid() ||
        !parseStat(readFile(base+"/stat"),p) || p.start!=target.start) {
      error="Process changed or is protected"; continue;
    }
    std::error_code ec;
    for (fs::directory_iterator it(base+"/task",ec),end; !ec && it!=end;it.increment(ec)) {
      int tid=std::atoi(it->path().filename().c_str());
      if (tid<=1) continue;
      ++total;
      int rc=cpus.empty()?setpriority(PRIO_PROCESS,tid,nice):sched_setaffinity(tid,sizeof mask,&mask);
      if (rc==0) ++ok;
      else error=g_strerror(errno);
    }
  }
  return std::to_string(ok)+"/"+std::to_string(total)+" threads updated"+(error.empty()?"":" · "+error);
}
}
