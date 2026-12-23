#include "model.hpp"
#include <algorithm>
#include <charconv>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fcntl.h>
#include <gio/gio.h>
#include <set>
#include <sstream>
#include <sys/pidfd.h>
#include <sys/stat.h>
#include <unistd.h>

namespace iz {
namespace fs = std::filesystem;

string readFile(const string &path, size_t limit) {
  int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return {};
  string data;
  char buf[4096];
  while (data.size() < limit) {
    auto n = read(fd, buf, std::min(limit - data.size(), sizeof buf));
    if (n <= 0) break;
    data.append(buf, n);
  }
  close(fd);
  if (data.ends_with('\n')) data.pop_back();
  return data;
}
static string take(char *s) {
  string result = s ? s : "";
  g_free(s);
  return result;
}
// systemd escapes characters as \xNN. The type suffix is the same on every row.
string unitLabel(string id) {
  if (id.ends_with(".service")) id.resize(id.size()-8);
  string label;
  for (size_t i=0;i<id.size();i++) {
    if (id.compare(i,2,"\\x")==0 && i+3<id.size() && g_ascii_isxdigit(id[i+2]) && g_ascii_isxdigit(id[i+3])) {
      label+=char(g_ascii_xdigit_value(id[i+2])*16+g_ascii_xdigit_value(id[i+3]));
      i+=3;
    } else label+=id[i];
  }
  return clean(label);
}
string clean(string s) {
  for (auto &c : s) if ((unsigned char)c < 32) c = ' ';
  if (g_utf8_validate(s.c_str(), -1, nullptr)) return s;
  return take(g_utf8_make_valid(s.c_str(), -1));
}
string lower(string s) { return take(g_utf8_casefold(clean(s).c_str(), -1)); }
// Search and name order treat the dotted and dotless forms of I alike.
// Identifiers keep the stricter comparison in lower().
string fold(const string &s) {
  auto text=lower(s);
  for (auto [from,to]:{std::pair{"\u0307",""},{"ı","i"}})
    for (size_t i=0;(i=text.find(from,i))!=string::npos;) text.replace(i,strlen(from),to);
  return text;
}
// The kernel marks a running binary that an upgrade has replaced.
string executablePath(const string &link) {
  std::error_code ec;
  auto path=fs::read_symlink(link,ec).string();
  constexpr std::string_view mark=" (deleted)";
  if (path.ends_with(mark) && access(path.c_str(),F_OK)) path.resize(path.size()-mark.size());
  return path;
}
vector<string> commandLine(const string &raw) {
  vector<string> args;
  for (size_t i=0;i<raw.size();) {
    auto j=raw.find('\0',i);
    args.push_back(clean(raw.substr(i,j-i)));
    if (j==string::npos) break;
    i=j+1;
  }
  // Chromium children overwrite their arguments with one joined string.
  if (args.size()==1 && args[0].contains(" --type=")) {
    auto joined=std::move(args[0]);
    args.clear();
    for (size_t i=0,j;i<joined.size();i=j+1) {
      j=std::min(joined.find(" --",i),joined.size());
      args.push_back(joined.substr(i,j-i));
    }
  }
  return args;
}
string pretty(double value, int digits) {
  char buf[64];
  g_ascii_formatd(buf, sizeof buf, digits ? "%.1f" : "%.0f", value);
  return buf;
}
string bytes(double n) {
  if (n < 0) return "—";
  const char *units[] = {" B"," KiB"," MiB"," GiB"," TiB"," PiB"};
  int i = 0;
  while (n >= 1024 && i < 5) { ++i; n /= 1024; }
  return pretty(n, i && n < 100) + units[i];
}
string percentage(double n) { return n < 0 ? "—" : pretty(n,n < 100 && n > 0) + "%"; }
string temp(double n) { return n < 0 ? "—" : pretty(n,0) + " °C"; }

string Process::key() const { return std::to_string(pid) + "/" + std::to_string(start); }
bool parseStat(const string &s, Process &p) {
  auto a = s.find('('), b = s.rfind(')');
  if (a == string::npos || b == string::npos || a >= b || b+2 >= s.size()) return false;
  p.comm = clean(s.substr(a+1,b-a-1));
  p.state = s[b+2];
  auto ptr = s.data()+b+3, end = s.data()+s.size();
  U64 fields[25]{};
  for (int idx=4; idx<=24; ++idx) {
    while (ptr < end && *ptr == ' ') ++ptr;
    bool neg = ptr < end && *ptr == '-';
    if (neg) ++ptr;
    auto [next,err] = std::from_chars(ptr,end,fields[idx]);
    if (err != std::errc{}) return false;
    if (neg) fields[idx] = -fields[idx];
    ptr = next;
  }
  p.parent = fields[4];
  p.ticks = fields[14]+fields[15];
  p.nice = int(fields[19]);
  p.threads = fields[20];
  p.start = fields[22];
  static long pagesize = sysconf(_SC_PAGESIZE);
  p.ram = double(fields[24])*pagesize;
  return true;
}

static string normalize(string s) {
  s = lower(fs::path(s).filename().string());
  if (s.starts_with('.')) s.erase(0,1);
  for (auto suffix : {".desktop","-wrapped","-unwrapped","-bin"})
    if (s.ends_with(suffix)) s.resize(s.size()-strlen(suffix));
  return s;
}
// A desktop file and its launcher can belong to different store outputs.
// Resolve both once per catalog refresh, never by running the launcher.
static string storeRoot(const string &path) {
  constexpr std::string_view prefix="/nix/store/";
  if (!path.starts_with(prefix)) return {};
  return path.substr(0,path.find('/',prefix.size()));
}
static string package(const string &path) {
  auto root=storeRoot(path);
  if (root.empty()) return {};
  string pkg=root.substr(11);
  auto dash=pkg.find('-');
  if (dash==string::npos) return {};
  pkg.erase(0,dash+1);
  for (size_t i=1;i+1<pkg.size();++i)
    if (pkg[i]=='-' && g_ascii_isdigit(pkg[i+1])) { pkg.resize(i); break; }
  return normalize(pkg);
}
static bool runtime(const string &s) {
  static const std::set<string> generic = {"","sh","bash","zsh","fish","dash","env","flatpak","bwrap",
    "snap","python","python2","python3","java","javaw","node","mono","wine","wine64","xdg-open","gio",
    "systemd-run","nix","nix-shell","app","app.asar","chromium-sandbox","perl","ruby","deno"};
  return generic.contains(s) || s.starts_with("electron") || s.starts_with("python3.");
}
void Resolver::offer(const Application &e,const string &key,int rank) {
  auto &candidate=index[key];
  if (rank>candidate.rank) candidate={e,rank};
  else if (rank==candidate.rank && candidate.entry.id!=e.id)
    candidate.entry={}; // conflicting evidence must not depend on directory order
}
void Resolver::alias(const Application &e,const string &key,int rank) {
  string k=normalize(key);
  if (!runtime(k)) offer(e,"alias:"+k,rank);
}
const Application *Resolver::find(const string &key) const {
  auto it=index.find(key);
  return it==index.end() || it->second.entry.id.empty()?nullptr:&it->second.entry;
}
const Application *Resolver::desktop(const string &key) const {
  return find("alias:"+normalize(key));
}
const Application *Resolver::byId(const string &id) const {
  return find("id:"+lower(id));
}
const Application *Resolver::windowEntry(const string &id) const {
  // Keep the Wayland ID namespace separate from display names and executables.
  if (id.empty()) return nullptr;
  if (auto exact=byId(id)) return exact;
  if (auto wm=find("wm:"+lower(id))) return wm;
  return find("export:"+lower(id));
}
const Application *Resolver::windowHint(const string &id) const {
  if (id.empty() || id.contains('/')) return nullptr;
  auto key=lower(id);
  // An ambiguous explicit class must not be resolved by a weaker hint.
  if (index.contains("wm:"+key) || index.contains("id:"+key) || index.contains("export:"+key))
    return nullptr;
  if (auto cmd=find("command:"+key)) return cmd;
  if (auto named=find("named:"+key); named && host(*named)) return named;
  if (auto web=find("web:"+key); web && host(*web)) return web;
  // Qualified module IDs can end in the two components of a declared
  // Suite-Module window class. Require an explicit launcher relationship.
  auto last=key.rfind('.');
  if (last==string::npos || !last) return nullptr;
  auto prefix=key.rfind('.',last-1);
  if (prefix==string::npos) return nullptr;
  key[last]='-';
  auto entry=find("wm:"+key.substr(prefix+1));
  return entry && host(*entry)?entry:nullptr;
}
const Application *Resolver::host(const Application &profile) const {
  if (profile.launcher.empty() || profile.wmClass.empty()) return nullptr;
  return find("host:"+profile.launcher);
}
void Resolver::registerApp(Application e,const vector<string> &aliases) {
  offer(e,"id:"+lower(e.id),1);
  if (!e.wmClass.empty()) offer(e,"wm:"+lower(e.wmClass),1);
  for (auto &key:aliases) if (!key.empty()) offer(e,"export:"+lower(key),1);
  alias(e,e.id,100);
  for (auto &key:aliases) alias(e,key,70);
}
string Resolver::packageData(const string &exe) {
  auto root=storeRoot(exe);
  if (root.empty() || access((root+"/share/applications").c_str(),R_OK|X_OK)) return {};
  return root+"/share";
}
Resolver::Resolver(bool installed,const std::set<string> &packages) {
  if (!installed) return;
  vector<string> dirs{g_get_user_data_dir()};
  for (auto d=g_get_system_data_dirs();*d;d++) dirs.emplace_back(*d);
  dirs.push_back(string(g_get_user_data_dir())+"/flatpak/exports/share");
  dirs.emplace_back("/var/lib/flatpak/exports/share");
  dirs.emplace_back("/var/lib/snapd/desktop");
  scan(dirs,packages);
  registerApp({"soluk","Soluk","soluk"},{});
}

static string realPath(const fs::path &file) {
  std::error_code ec;
  return fs::canonical(file,ec).string();
}
static vector<string> commandTokens(const string &cmd,bool wrapped=false) {
  char **argv=nullptr;
  vector<string> tokens;
  if (!g_shell_parse_argv(cmd.c_str(),nullptr,&argv,nullptr)) return tokens;
  for (int n=0;argv[n];++n) {
    string token=argv[n];
    if (tokens.empty()) {
      if (normalize(token)=="env" || (wrapped && token=="exec") ||
          token.starts_with('-') || token.contains('=')) continue;
    } else if (token.starts_with('%')) continue;
    tokens.push_back(token);
  }
  g_strfreev(argv);
  // Web app launchers sometimes put environment assignments and a single
  // literal command inside sh -c. Do not interpret shell code or expansions.
  if (!wrapped && tokens.size()==3 && tokens[1]=="-c" &&
      (normalize(tokens[0])=="sh" || normalize(tokens[0])=="bash")) {
    if (tokens[2].find_first_of("$`;&|<>\n\r()")!=string::npos) return {};
    return commandTokens(tokens[2],true);
  }
  return tokens;
}
// Both desktop launchers and the eventual browser process may supply GTK
// identity switches. Ignore argument order, URL content and window titles.
static LaunchProfile launchProfile(const vector<string> &args) {
  LaunchProfile out;
  for (size_t i=1;i<args.size();i++) {
    const auto &arg=args[i];
    if (arg=="--") break;
    if (arg.empty() || arg.front()!='-') continue;
    auto eq=arg.find('=');
    auto flag=arg.substr(0,eq);
    if (flag=="--no-remote" || flag=="-no-remote" ||
        flag=="--new-instance" || flag=="-new-instance") {
      out.separate=true;
      continue;
    }
    string *field=nullptr;
    if (flag=="--name" || flag=="-name") field=&out.name;
    else if (flag=="--class" || flag=="-class") field=&out.windowClass;
    else if (flag=="--profile" || flag=="-profile" || flag=="-P") field=&out.profile;
    if (!field) continue;
    if (eq==string::npos && (i+1==args.size() || args[i+1].starts_with('-'))) return {};
    auto value=eq==string::npos?args[++i]:arg.substr(eq+1);
    if (value.empty() || value.starts_with('%')) return {};
    if (field==&out.profile) {
      value=(flag=="-P"?"name:":"path:")+value;
      out.separate=true;
    } else if (value.contains('/') || value.size()>255) return {};
    if (!field->empty() && *field!=value) return {};
    *field=std::move(value);
  }
  return out;
}

static string flatpakLauncher(const vector<string> &tokens) {
  if (tokens.size()<3 || normalize(tokens.front())!="flatpak" || tokens[1]!="run") return {};
  for (size_t i=2;i<tokens.size();++i) {
    if (tokens[i].starts_with('-')) continue;
    if (g_application_id_is_valid(tokens[i].c_str())) return "flatpak:"+tokens[i];
    break;
  }
  return {};
}
// Some --app launchers substitute their product name in the window class.
// Keep the full site and profile suffix. Never match by a page title or a
// domain alone, and leave non-root URLs to explicit desktop mappings.
static string webClassSuffix(const vector<string> &tokens,const string &wmClass) {
  string url;
  for (auto &arg:tokens) if (arg.starts_with("--app=")) {
    if (!url.empty()) return {};
    url=arg.substr(6);
  }
  if (url.empty() || wmClass.empty()) return {};
  std::unique_ptr<GUri,decltype(&g_uri_unref)> uri(
    g_uri_parse(url.c_str(),G_URI_FLAGS_NONE,nullptr),g_uri_unref);
  auto u=uri.get();
  if (!u || !g_uri_get_host(u) || !*g_uri_get_host(u) || g_uri_get_userinfo(u) ||
      g_uri_get_port(u)!=-1 || g_uri_get_query(u) || g_uri_get_fragment(u)) return {};
  std::string_view scheme=g_uri_get_scheme(u),path=g_uri_get_path(u);
  if ((scheme!="https" && scheme!="http") || (!path.empty() && path!="/")) return {};
  auto key=lower(wmClass);
  auto marker="-"+lower(g_uri_get_host(u))+"__-";
  auto pos=key.find(marker);
  if (pos==string::npos || !pos || pos+marker.size()==key.size()) return {};
  return key.substr(pos);
}
void Resolver::scan(const vector<string> &dataDirs,const std::set<string> &packages) {
  auto dirs=dataDirs;
  dirs.insert(dirs.end(),packages.begin(),packages.end());
  for (const auto &dir:dirs) {
    fs::path base=fs::path(dir)/"applications";
    std::error_code ec;
    constexpr auto options=fs::directory_options::skip_permission_denied;
    for (fs::recursive_directory_iterator i(base,options,ec),end; !ec && i!=end; i.increment(ec)) {
      auto file=i->path();
      if (file.extension()!=".desktop" || !i->is_regular_file(ec)) continue;
      auto id=file.lexically_relative(base).replace_extension().string();
      std::replace(id.begin(),id.end(),'/','-');
      if (!visited.insert(id).second) continue;
      std::unique_ptr<GKeyFile,decltype(&g_key_file_unref)> key(g_key_file_new(),g_key_file_unref);
      auto k=key.get();
      constexpr auto group="Desktop Entry";
      if (!g_key_file_load_from_file(k,file.c_str(),G_KEY_FILE_KEEP_TRANSLATIONS,nullptr)
          || g_key_file_get_boolean(k,group,"Hidden",nullptr)) continue;
      auto get=[&](const char *field){return take(g_key_file_get_string(k,group,field,nullptr));};
      Application e{id,take(g_key_file_get_locale_string(k,group,"Name","en",nullptr)),get("Icon"),get("StartupWMClass")};
      e.terminal=(";"+get("Categories")+";").contains(";TerminalEmulator;");
      if (e.name.empty() || get("Type")!="Application") continue;
      if (packages.contains(dir) && !e.icon.empty() && !e.icon.contains('/')) {
        for (auto size:{"scalable","48x48","64x64","32x32","128x128","256x256"}) {
          string path=dir+"/icons/hicolor/"+size+"/apps/"+e.icon+
                      (string(size)=="scalable"?".svg":".png");
          if (!access(path.c_str(),R_OK)) { e.icon=path; break; }
        }
      }
      auto tokens=commandTokens(get("Exec"));
      e.handler=tokens.size()>1 && g_key_file_get_boolean(k,group,"NoDisplay",nullptr) &&
        get("MimeType").starts_with("x-scheme-handler/");
      auto command=tokens.empty()?string{}:tokens.front();
      auto binary=normalize(command);
      auto launch=launchProfile(tokens);
      bool opensUrl=std::ranges::any_of(tokens,[](const string &t) {
        return t.starts_with("https://") || t.starts_with("http://");
      });
      bool named=launch.named() && (launch.separate || opensUrl);
      bool defaultLauncher=tokens.size()==1 || (launch.named() && !named &&
        (lower(launch.name)==lower(e.id) || lower(launch.windowClass)==lower(e.id)));
      if (named) {
        e.profile=launch.profile;
        if (e.wmClass.empty()) e.wmClass=launch.windowClass.empty()?launch.name:launch.windowClass;
      }
      // Prefer the default launcher over actions, URL handlers and profiles.
      int rank=(tokens.size()==1?4:0)+(!g_key_file_get_boolean(k,group,"NoDisplay",nullptr)?2:0)
               +(normalize(e.name)==binary || normalize(e.id)==binary?1:0);
      // Relate profiles to a unique default entry. This is evidence for
      // displaying a shared launcher, never for redirecting process controls.
      auto program=runtime(binary)?string{}:take(g_find_program_in_path(command.c_str()));
      auto resolved=program.empty()?string{}:realPath(program);
      if (!runtime(binary) && !e.terminal && (resolved.empty() || !runtime(normalize(resolved)))) {
        auto launcher=resolved.empty()?command:resolved;
        if (defaultLauncher) offer(e,"host:"+launcher,rank+1);
        else e.launcher=launcher;
      }
      auto flatpak=get("X-Flatpak");
      if (!flatpak.empty() && !named) offer(e,"host:flatpak:"+flatpak,rank+1);
      if (named && binary=="flatpak") e.launcher=flatpakLauncher(tokens);
      registerApp(e,{flatpak,get("X-SnapInstanceName")});
      if (named && !e.launcher.empty()) {
        for (auto &id:{launch.name,launch.windowClass})
          if (!id.empty()) offer(e,"named:"+lower(id),1);
        // A named shortcut is not a default handler for its executable.
        // The browser and its worker processes retain their own identity.
        continue;
      }
      // Opening a URL can simply forward a tab to an existing process.
      // A literal URL alone does not identify the browser or a profile.
      if (e.wmClass.empty() && opensUrl) continue;
      if (!e.launcher.empty()) {
        auto suffix=webClassSuffix(tokens,e.wmClass);
        if (!suffix.empty()) {
          // Include the launcher's base name without its build/channel suffix.
          // Equal candidates are ambiguous and offer() discards them.
          offer(e,"web:"+binary+suffix,1);
          if (auto dash=binary.rfind('-');dash!=string::npos && dash>0)
            offer(e,"web:"+binary.substr(0,dash)+suffix,1);
        }
      }
      if (command.ends_with(".AppImage") || command.ends_with(".appimage"))
        offer(e,"image:"+(resolved.empty()?command:resolved),1);
      auto provider=[&](const string &path) {
        auto root=storeRoot(path),pkg=package(path);
        if (root.empty() || runtime(pkg)) return;
        offer(e,"root:"+root,rank+1);
        alias(e,pkg,20+rank);
        // Linux comm can be the first 15 bytes of a hidden wrapper.
        string wrapper="."+pkg+"-wrapped";
        if (wrapper.size()>15) offer(e,"comm:"+wrapper.substr(0,15),rank+1);
      };
      // For a shared executable, prefer the longest declared argument
      // prefix. Do not read filenames in place of desktop field codes.
      if (tokens.size()>1 && !runtime(binary)) {
        string signature="args:"+binary;
        for (size_t n=1;n<tokens.size();++n) signature+='\0'+tokens[n];
        offer(e,signature,rank+1);
        prefixLengths[binary]=std::max(prefixLengths[binary],tokens.size());
      }
      auto source=realPath(file);
      if (source.starts_with(storeRoot(source)+"/share/applications/")) provider(source);
      for (auto &cmd:{command,get("TryExec")}) {
        if (runtime(normalize(cmd))) continue;
        alias(e,cmd,60+rank);
        if (tokens.size()==1) offer(e,"command:"+normalize(cmd),rank+1);
        auto target=cmd==command?resolved:realPath(take(g_find_program_in_path(cmd.c_str())));
        if (target.empty() || runtime(normalize(target))) continue;
        offer(e,"exe:"+target,rank+1);
        alias(e,target,60+rank);
        if (tokens.size()==1) offer(e,"command:"+normalize(target),rank+1);
        provider(target);
      }
      // Script and bundle arguments identify apps sharing an interpreter.
      if (runtime(binary)) for (size_t j=1;j<tokens.size();++j)
        if (tokens[j].starts_with('/')) {
          offer(e,"bundle:"+tokens[j],rank+1);
          break;
        }
    }
  }
}
static bool helper(const Process &p) {
  return p.comm.contains("crashpad") ||
         std::ranges::any_of(p.args,[](auto &a){return a.starts_with("--type=") || a=="-contentproc";});
}

void Resolver::identify(Process &p) const {
  p.id.clear(); p.icon.clear(); p.wmClass.clear(); p.groupId.clear(); p.instance.clear();
  p.inferred=p.conflict=false;
  p.appUnit=appUnit(p.cgroup);
  p.launch=helper(p)?LaunchProfile{}:launchProfile(p.args);
  string binary=normalize(p.exe),argv0=p.args.empty()?"":normalize(p.args.front()),comm=normalize(p.comm);
  bool electron=binary.starts_with("electron") || argv0.starts_with("electron") || comm.starts_with("electron");
  p.name=electron?"Electron":!runtime(binary)?binary:p.comm;
  p.evidence="No matching desktop entry";

  // Independent sources can corroborate or contradict one another. A weak
  // name match cannot break a tie between incompatible direct identities.
  const Application *best=nullptr;
  enum Rank { None, Truncated, Comm, Directory, Argument, Output, Binary,
              Unit, Package, Bundle, Launcher, Direct };
  Rank strength=None;
  string reasons;
  auto consider=[&](const Application *candidate,Rank weight,const string &why) {
    if (!candidate) return;
    if (best && candidate->id!=best->id) {
      if (weight==strength || (weight>=Bundle && strength>=Bundle)) {
        p.conflict=true;
        p.evidence="Conflicting IDs: "+best->id+" / "+candidate->id;
      }
      if (weight<=strength) return;
    }
    if (weight>strength) {
      best=candidate;
      strength=weight;
      reasons=why;
    } else if (weight==strength && !reasons.contains(why)) reasons+=" + "+why;
  };
  for (auto &name:p.busNames) consider(byId(name),Direct,"Session D-Bus owner");
  auto exported=[&](const string &id) {
    if (auto e=byId(id)) return e;
    return find("export:"+lower(id));
  };
  if (!p.package.flatpak.empty()) consider(exported(p.package.flatpak),Direct,"Flatpak application ID");
  if (!p.package.snap.empty()) consider(exported(p.package.snap),Package,"Snap instance");
  if (!p.package.appImage.empty()) consider(find("image:"+p.package.appImage),Direct,"AppImage path");

  auto unitId=unitAppId(p.appUnit);
  if (!unitId.empty()) {
    auto unit=exported(unitId);
    auto dash=unitId.find('-');
    if (!unit && dash!=string::npos) unit=exported(unitId.substr(dash+1));
    // A shell can launch arbitrary programs in its own unit.
    if (unit && !unit->terminal && (electron || helper(p) || binary.empty() ||
        (runtime(binary) && binary!="bash" && binary!="sh" && binary!="zsh") ||
        p.exe.starts_with("/app/") || p.appUnit.ends_with(".service")))
      consider(unit,Unit,"Application unit");
  }

  auto provider=[&](const string &path)->const Application* {
    auto root=storeRoot(path);
    if (root.empty()) return nullptr;
    if (auto e=find("root:"+root)) return e;
    return desktop(package(path));
  };
  if (electron || runtime(binary)) {
    for (size_t j=1;j<p.args.size();++j) {
      const auto &arg=p.args[j];
      if (arg.starts_with('-')) continue;
      if (arg.starts_with('/')) consider(find("bundle:"+arg),Direct,"Desktop bundle path");
      if (electron && arg.ends_with(".asar")) {
        consider(provider(arg),Bundle,"Electron package");
        auto path=fs::path(arg);
        consider(desktop(path.stem()),Argument,"Bundle name");
        for (auto d=path.parent_path();!d.empty() && d!=d.root_path();d=d.parent_path())
          if (normalize(d.filename())!="resources" && desktop(d.filename())) {
            consider(desktop(d.filename()),Directory,"Bundle directory");
            break;
          }
      }
      break;
    }
  }
  const Application *profile=nullptr;
  for (const auto &key:{binary,argv0}) {
    auto length=prefixLengths.find(key);
    if (length==prefixLengths.end()) continue;
    string signature="args:"+key;
    for (size_t n=1;n<std::min(length->second,p.args.size());++n) {
      signature+='\0'+p.args[n];
      if (auto e=find(signature)) profile=e;
    }
    if (profile) break;
  }
  auto exe=runtime(binary)?nullptr:find("exe:"+p.exe);
  if (profile) consider(profile,Launcher,"Desktop launcher arguments");
  // An argument match refines its own launcher. A different resolved path
  // must never be relabelled by an argv[0] alias alone.
  if (exe && (!profile || profile->launcher!=p.exe))
    consider(exe,Launcher,"Executable path");
  if (!runtime(binary)) consider(desktop(binary),Binary,"Executable name");
  if (!argv0.empty() && argv0!=binary) consider(desktop(argv0),Argument,"Launcher name");
  auto root=storeRoot(p.exe);
  if (!root.empty() && !runtime(binary) &&
      (!p.exe.starts_with(root+"/bin/") || binary==package(p.exe)))
    consider(provider(p.exe),Output,"Nix output");
  if (strength==None) {
    consider(desktop(comm),Comm,"Process name");
    if (p.exe.empty() && p.comm.size()==15) consider(find("comm:"+p.comm),Truncated,"Truncated wrapper");
  }
  if (p.conflict) return;
  if (!best) {
    // Portable launches can lack both a browser entry and a shortcut.
    // Keep separate installations apart by full executable path.
    if (!p.launch.profile.empty() && p.launch.named() && !runtime(binary) && p.exe.starts_with('/')) {
      p.id="executable:"+p.exe;
      p.inferred=true;
      p.evidence="Named profile executable";
    }
    return;
  }
  p.id=best->id; p.name=best->handler && !runtime(binary)?binary:best->name; p.icon=best->icon; p.wmClass=best->wmClass;
  p.evidence=reasons;
  p.inferred=strength<Output || strength==Unit || strength==Package;
  if (auto parent=host(*best)) p.groupId=parent->id;
}

void Resolver::resolve(vector<Process> &ps) const {
  std::map<int,Process*> byPid;
  std::map<std::pair<uid_t,string>,Process*> owners;
  for (auto &p:ps) {
    byPid[p.pid]=&p;
    identify(p);
    if (p.id.empty() || p.appUnit.empty() || helper(p)) continue;
    auto [it,added]=owners.try_emplace({p.uid,p.appUnit},&p);
    if (!added) it->second=nullptr;
  }
  auto parentOf=[&](const Process &p)->Process* {
    auto it=byPid.find(p.parent);
    if (it==byPid.end()) return nullptr;
    auto q=it->second;
    if (q==&p || q->uid!=p.uid || q->start>p.start) return nullptr;
    // Electron moves itself into its own scope after starting its first
    // helpers. Those still run the same program as their real parent.
    if (q->appUnit!=p.appUnit && !(helper(p) && !p.exe.empty() && p.exe==q->exe)) return nullptr;
    return q;
  };
  for (auto &p:ps) {
    if (p.conflict || !helper(p)) continue;
    auto q=parentOf(p);
    for (int i=0;q && i<32 && q->id.empty() && !q->conflict;i++) {
      if (!helper(*q)) { q=nullptr; break; }
      q=parentOf(*q);
    }
    bool orphan=!q || q->id.empty();
    if ((!q || q->id.empty()) && !p.appUnit.empty() && (p.parent<=1 || !byPid.contains(p.parent))) {
      auto it=owners.find({p.uid,p.appUnit});
      if (it!=owners.end()) q=it->second;
    }
    if (!q || q->id.empty() || q->conflict || (!p.id.empty() && p.appKey()!=q->appKey())) continue;
    if (auto app=byId(q->id); app && app->terminal) continue;
    p.id=q->id; p.name=q->name; p.icon=q->icon; p.wmClass=q->wmClass; p.groupId=q->groupId;
    p.evidence=orphan?"Unique helper unit":"Helper parent PID "+std::to_string(q->pid);
    p.inferred=orphan || q->inferred;
    if (orphan) p.instance=q->key();
  }
  // Scope membership alone never combines independent roots or profiles.
  for (auto &p:ps) {
    if (p.id.empty() || !p.instance.empty()) continue;
    auto root=&p;
    for (int i=0;i<64;i++) {
      if (root->launch.separate) break;
      auto q=parentOf(*root);
      if (!q || q->id!=root->id || q->conflict) break;
      root=q;
    }
    p.instance=root->key();
  }
  // Crash handlers detach from their parent. With a single running instance
  // of the same app there is only one place they can belong to.
  std::map<string,string> single;
  for (auto &p:ps) if (!p.id.empty() && !p.comm.contains("crashpad")) {
    auto [it,added]=single.try_emplace(p.appKey(),p.instance);
    if (!added && it->second!=p.instance) it->second.clear();
  }
  for (auto &p:ps) if (!p.id.empty() && p.comm.contains("crashpad") && p.instance==p.key())
    if (auto it=single.find(p.appKey());it!=single.end() && !it->second.empty()) p.instance=it->second;
}
string signalTargets(const vector<Target> &targets, int sig) {
  int sent = 0;
  string error;
  for (auto [pid,start] : targets) {
    if (pid <= 1 || pid == getpid()) { error="Protected process"; continue; }
    int fd = pidfd_open(pid,0);
    if (fd < 0) { error=strerror(errno); continue; }
    struct stat info{};
    Process p;
    string base = "/proc/"+std::to_string(pid);
    if (stat(base.c_str(),&info) || info.st_uid != getuid()) error="Access denied";
    else if (!parseStat(readFile(base+"/stat"),p) || p.start!=start) error="Process changed";
    else if (pidfd_send_signal(fd,sig,nullptr,0)) error=strerror(errno);
    else ++sent;
    close(fd);
  }
  return std::to_string(sent)+"/"+std::to_string(targets.size())+" processes signaled"+
    (error.empty() ? "" : " · "+error);
}
}
