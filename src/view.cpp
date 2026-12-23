#include "view.hpp"
#include <algorithm>
#include <climits>
#include <cstring>
#include <csignal>
#include <filesystem>
#include <gio/gio.h>
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <unistd.h>
#include <sched.h>

namespace iz {
string statusName(char c) {
  switch(c) {
    case 'R': return "Running";
    case 'S': return "Sleeping";
    case 'D': return "Waiting for I/O";
    case 't': case 'T': return "Suspended";
    case 'Z': return "Zombie";
    case 'I': return "Idle";
    default: return string(1,c);
  }
}
string signalName(int sig) {
  switch(sig) {
    case SIGTERM: return "End task";
    case SIGKILL: return "Force quit";
    case SIGSTOP: return "Suspend";
    case SIGCONT: return "Resume";
    default: return "";
  }
}
// Layout options can move Escape, Ctrl or the arrows to other keys, and the
// keypad doubles as arrows. The symbol decides, not the position.
unsigned navigationKey(unsigned code,unsigned symbol) {
  switch (symbol) {
    case XKB_KEY_NoSymbol: return code;
    case XKB_KEY_Escape: return KEY_ESC;
    case XKB_KEY_Return: case XKB_KEY_KP_Enter: return KEY_ENTER;
    case XKB_KEY_BackSpace: return KEY_BACKSPACE;
    case XKB_KEY_Delete: case XKB_KEY_KP_Delete: return KEY_DELETE;
    case XKB_KEY_Up: case XKB_KEY_KP_Up: return KEY_UP;
    case XKB_KEY_Down: case XKB_KEY_KP_Down: return KEY_DOWN;
    case XKB_KEY_Left: case XKB_KEY_KP_Left: return KEY_LEFT;
    case XKB_KEY_Right: case XKB_KEY_KP_Right: return KEY_RIGHT;
    case XKB_KEY_Page_Up: case XKB_KEY_KP_Page_Up: return KEY_PAGEUP;
    case XKB_KEY_Page_Down: case XKB_KEY_KP_Page_Down: return KEY_PAGEDOWN;
    case XKB_KEY_Home: case XKB_KEY_KP_Home: return KEY_HOME;
    case XKB_KEY_End: case XKB_KEY_KP_End: return KEY_END;
    case XKB_KEY_Menu: return KEY_MENU;
    case XKB_KEY_F5: return KEY_F5;
  }
  switch (code) {
    case KEY_ESC: case KEY_ENTER: case KEY_KPENTER: case KEY_BACKSPACE: case KEY_DELETE:
    case KEY_UP: case KEY_DOWN: case KEY_LEFT: case KEY_RIGHT: case KEY_PAGEUP: case KEY_PAGEDOWN:
    case KEY_HOME: case KEY_END: case KEY_MENU: case KEY_F5: return KEY_RESERVED;
  }
  return code;
}
// Shortcuts follow the active layout. Layouts without Latin letters or plain
// digits keep the physical position.
unsigned shortcutKey(unsigned code,unsigned symbol) {
  switch (symbol) {
    case XKB_KEY_f: case XKB_KEY_F: return KEY_F;
    case XKB_KEY_u: case XKB_KEY_U: return KEY_U;
    case XKB_KEY_m: case XKB_KEY_M: return KEY_M;
    case XKB_KEY_q: case XKB_KEY_Q: return KEY_Q;
    case XKB_KEY_c: case XKB_KEY_C: return KEY_C;
    case XKB_KEY_v: case XKB_KEY_V: return KEY_V;
    case XKB_KEY_comma: return KEY_COMMA;
    case XKB_KEY_1: case XKB_KEY_2: case XKB_KEY_3: case XKB_KEY_4: case XKB_KEY_5:
      return KEY_1+symbol-XKB_KEY_1;
  }
  bool letter=code==KEY_F || code==KEY_U || code==KEY_M || code==KEY_Q || code==KEY_C || code==KEY_V || code==KEY_COMMA;
  return letter && symbol && symbol<0x400?unsigned(KEY_RESERVED):code;
}
void Row::add(int index,const Process &p) {
  members.push_back(index);
  protectedTask|=p.uid!=getuid() || p.pid<=1 || p.pid==getpid();
  cpu=std::min(100.,cpu+p.cpu);
  ram+=p.pss>=0?p.pss:p.ram;
  estimate|=p.pss<0;
  if (p.net>=0) net=std::max(0.,net)+p.net;
  if (p.enc>=0) enc=std::min(100.,std::max(0.,enc)+p.enc);
  if (p.dec>=0) dec=std::min(100.,std::max(0.,dec)+p.dec);
  if (p.io) io=std::max(0.,io)+p.read+p.write;
  if (p.gpu>=0) gpu=std::min(100.,std::max(0.,gpu)+p.gpu);
  if (p.vram>=0) vram=std::max(0.,vram)+p.vram;
  paused |= p.state=='T' || p.state=='t';
}
void View::update(std::shared_ptr<const Snapshot> s) {
  remember(*s);
  if (menu || inspect || pending || dragging || dragCol>=0) return;
  if (refreshing && s->revision==refreshRequest) notify("Refreshed");
  data=std::move(s);
  if (page==Performance && trendName.empty() && !device.empty() && !archive.empty() && !archive.back().series.contains(device)) {
    device.clear();
    offset=0;
    notify("Device disconnected · Showing system totals");
  }
  listWindows();
  rebuild();
}
static string role(const Process &p) {
  if (p.comm.contains("crashpad")) return "Crash reporter";
  if (std::ranges::contains(p.args,"--extension-process")) return "Extension";
  constexpr std::string_view service="--utility-sub-type=";
  for (auto &a:p.args) if (a.starts_with(service)) {
    // "network.mojom.NetworkService" reads as "Network service".
    string text;
    for (char c:a.substr(std::max(a.rfind('.')+1,service.size()))) {
      if (g_ascii_isupper(c) && !text.empty()) { text+=' '; c=g_ascii_tolower(c); }
      text+=c;
    }
    if (!text.empty()) return text;
  }
  for (auto &a:p.args) {
    if (a=="-contentproc") return "Content process";
    if (a=="--type=broker") return "Broker";
    if (a=="--type=renderer") return "Renderer";
    if (a=="--type=gpu-process") return "GPU process";
    if (a=="--type=zygote") return "Process launcher";
    if (a=="--type=utility") return "Utility process";
  }
  return p.name;
}
void View::rebuild() {
  hits.clear();
  rows.clear();
  offset=std::max(0,offset);
  if (page==Performance) return;
  if (page>=Services) {
    auto &units=page==Services?data->services:data->startup;
    for (size_t i=0;i<units.size();i++) {
      auto &u=units[i];
      if ((filter==1 && !u.enabled) || (filter==2 && (page==Services?u.state!="inactive":u.enabled)) ||
          (filter==3 && u.state!="failed")) continue;
      if (!query.empty() && !fold(u.name+" "+u.id+" "+unitLabel(u.id)+" "+u.detail).contains(fold(query))) continue;
      rows.push_back({(u.system?"s:":"u:")+u.id,u.name,"",{int(i)}});
    }
    auto field=[&](const Row &row) {
      auto &u=units[row.members.front()];
      return fold(unitSort==1?u.state:unitSort==2?(u.system?"system":"user"):
        (unitSort==3)==(page==Services)?u.name:unitSort==3?u.detail:unitLabel(u.id));
    };
    for (auto &row:rows) row.collation=field(row);
    std::ranges::stable_sort(rows,[&](const Row &a,const Row &b) {
      return unitDesc?a.collation>b.collation:a.collation<b.collation;
    });
    if (!selection()) selected.clear();
    return;
  }
  const auto &ps=data->processes;
  vector<Row> apps,other,background;
  const auto filter=fold(query);
  static const Windows noWindows;
  auto next=associate(*data,windowsAvailable?windows:noWindows);
  // Desktop IDs survive restarts. Never transfer a selection to a different
  // set of process lifetimes, even when the kernel reuses the PID.
  if (auto prior=groups.find(selected);prior!=groups.end()) {
    auto current=next.find(selected);
    if (current==next.end() || prior->second.restricted!=current->second.restricted ||
        !std::ranges::equal(prior->second.instances,current->second.instances,
          [](const auto &a,const auto &b){return a.first==b.first;}))
      selected.clear();
  }
  groups=std::move(next);
  auto windowRow=[&](const WindowLink &link,bool nested) {
    auto &win=windows.at(link.key);
    Row row{"window:"+link.key,link.name,link.icon,{},-2};
    row.nested=nested;
    row.actionable=win.handle!=nullptr;
    row.active=win.active;
    row.windowKey=link.key;
    row.reason=link.reason;
    row.restricted=true;
    return row;
  };
  auto addMembers=[&](Row &row,const Instance &instance) {
    for (bool root:{true,false})
      for (auto i:instance.members) if ((ps[i].key()==instance.key)==root) row.add(i,ps[i]);
  };
  if (page==Apps) for (auto &[key,group]:groups) {
    if (group.instances.empty()) {
      if (group.windows.size()==1) apps.push_back(windowRow(group.windows.front(),false));
      else {
        Row header{key,group.name,group.icon,{},-2};
        header.expandable=header.restricted=true;
        header.reason=std::to_string(group.windows.size())+" windows";
        apps.push_back(std::move(header));
      }
      continue;
    }
    Row row{key,group.name,group.icon};
    // Lead with the main process of the largest instance.
    auto largest=std::ranges::max_element(group.instances,{},[](auto &item){return item.second.members.size();});
    addMembers(row,largest->second);
    for (auto &[id,instance]:group.instances) if (id!=largest->first) addMembers(row,instance);
    row.restricted=group.restricted || group.instances.size()>1;
    row.expandable=row.members.size()>1 || group.windows.size()>1 || row.restricted;
    row.active=std::ranges::any_of(group.windows,[&](auto &w){return windows.at(w.key).active;});
    if (group.windows.size()==1) {
      auto &link=group.windows.front();
      row.reason=link.reason;
      if (link.name.starts_with(row.name+" ")) {
        row.name=link.name;
        row.icon=link.icon;
      }
      if (!link.profile || row.name!=group.name) row.windowKey=link.key;
    } else if (std::ranges::count(group.windows,false,&WindowLink::profile)==1) {
      // The main row represents the host window even when a profile is active.
      auto &host=*std::ranges::find(group.windows,false,&WindowLink::profile);
      row.windowKey=host.key;
      row.reason=host.reason;
    }
    auto &section=windowsAvailable && group.windows.empty()?background:apps;
    section.push_back(std::move(row));
  }
  for (size_t i=0;i<ps.size();++i) {
    auto &p=ps[i];
    if (page==Apps && !p.id.empty()) continue;
    other.push_back({p.key(),page==Details?p.comm:p.name,p.icon});
    other.back().add(i,p);
  }
  auto value=[&](const Row &r)->double {
    auto &p=ps[r.members.front()];
    switch(sort) {
      case 1: return p.pid;
      case 2: return r.cpu;
      case 3: return r.ram;
      case 4: return r.io;
      case 5: return r.gpu;
      case 6: return r.vram;
      case 7: return p.parent;
      case 8: return p.nice;
      case 9: return r.net;
      case 10: return r.enc;
      case 11: return r.dec;
      default: return 0;
    }
  };
  auto compare=[&](const Row &a,const Row &b) {
    if (sort==0 && a.collation!=b.collation) return desc?a.collation>b.collation:a.collation<b.collation;
    if (a.members.empty()!=b.members.empty()) return !a.members.empty();
    if (a.members.empty()) return a.key<b.key;
    if (value(a)!=value(b)) return desc?value(a)>value(b):value(a)<value(b);
    return ps[a.members[0]].pid<ps[b.members[0]].pid;
  };
  auto arrange=[&](vector<Row> &group) {
    if (sort==0) for (auto &row:group) {
      auto key=g_utf8_collate_key(fold(row.name).c_str(),-1);
      row.collation=key;
      g_free(key);
    }
    std::ranges::sort(group,compare);
  };
  auto section=[&](vector<Row> &group,string title,string key) {
    if (!filter.empty()) {
      std::erase_if(group,[&](auto &row) {
        if (fold(row.name+" "+row.key).contains(filter)) return false;
        if (auto it=groups.find(row.key);it!=groups.end()) {
          for (auto &link:it->second.windows) {
            auto &win=windows.at(link.key);
            if (fold(link.name+" "+win.id+" "+win.title).contains(filter)) return false;
          }
        }
        return std::ranges::none_of(row.members,[&](int i) {
          auto &p=ps[i];
          return fold(p.name+" "+p.id+" "+p.comm+" "+p.user+" "+std::to_string(p.pid)+" "+p.exe).contains(filter);
        });
      });
    }
    if (group.empty()) return;
    arrange(group);
    if (page==Apps) {
      rows.push_back({key,title+"  ·  "+std::to_string(group.size()),"",{},-1});
      if (expanded.contains(key)) return;
    }
    for (auto &r:group) {
      rows.push_back(r);
      if (page!=Apps || !groups.contains(r.key)) continue;
      auto &app=groups.at(r.key);
      if (r.depth==-2 && !r.expandable) continue;
      bool open=expanded.contains(r.key);
      for (auto &link:app.windows) {
        if (link.key==r.windowKey) continue;
        if (!link.profile && !open && filter.empty()) continue;
        auto &win=windows.at(link.key);
        auto child=windowRow(link,true);
        if (!link.profile && !win.title.empty()) child.name=win.title;
        rows.push_back(std::move(child));
      }
      if (!open || app.instances.empty()) continue;
      auto processes=[&](const Instance &instance,bool nested) {
        vector<Row> children;
        for (auto i:instance.members) {
          auto &p=ps[i];
          Row child{p.key(),role(p),"",{},1};
          child.nested=nested;
          child.add(i,p);
          children.push_back(std::move(child));
        }
        arrange(children);
        rows.insert(rows.end(),children.begin(),children.end());
      };
      for (auto &[key,instance]:app.instances) {
        if (app.instances.size()==1 || instance.members.size()==1) {
          if (r.members.size()>1 || r.restricted) processes(instance,false);
          continue;
        }
        auto root=std::ranges::find_if(instance.members,[&](int i){return ps[i].key()==key;});
        auto &main=ps[root==instance.members.end()?instance.members.front():*root];
        Row item{"instance:"+key,main.name+" · "+std::to_string(main.pid),"",{},1};
        item.expandable=true;
        addMembers(item,instance);
        for (auto i:instance.members) item.restricted|=ps[i].inferred;
        rows.push_back(item);
        if (expanded.contains(item.key)) processes(instance,true);
      }
    }
  };
  section(apps,windowsAvailable?"Windowed apps":"Apps","#apps");
  section(background,"Background apps","#background");
  section(other,"Other processes","#other");
  bool outer=true,inner=true;
  for (size_t i=rows.size();i-->0;) {
    auto &row=rows[i];
    if (row.depth==1 && row.nested) { row.last=inner; inner=false; }
    else if (row.depth==1 || (row.depth==-2 && row.nested)) { row.last=outer; outer=false; inner=true; }
    else outer=inner=true;
  }
  if (!selection()) selected.clear();
}
vector<Resource> View::resources() const {
  auto &s=*data;
  if (!trendName.empty()) return {{0,device,"CPU",""},{1,device,"Memory",""},{2,device,"GPU",""},
    {3,device,"Disk",""},{4,device,"TCP",""}};
  auto join=[](string a,const string &b){ return a.empty() || b.empty()?a+b:a+"  ·  "+b; };
  auto heat=[](double t){ return t<0?string{}:temp(t); };
  vector<Resource> list{
    {0,"","CPU",join(heat(s.cpuTemp),s.mhz?pretty(s.mhz/1000)+" GHz":"")},
    {1,"","Memory",bytes(s.used)+" of "+bytes(s.memory)}};
  if (!s.gpu.name.empty() || metric==2)
    list.push_back({2,"","GPU",join(heat(s.gpu.temperature),s.gpu.used>=0?bytes(s.gpu.used)+" VRAM":"")});
  // Totals only stand in for a device that has just gone away.
  if (metric==3 && device.empty()) list.push_back({3,"","All disks",""});
  for (auto &d:s.disks) list.push_back({3,"d:"+d.name,d.name,"Disk  ·  "+bytes(d.size)});
  if (metric==4 && device.empty()) list.push_back({4,"","All networks",""});
  for (auto &n:s.networks) list.push_back({4,"n:"+n.name,n.name,
    n.name.starts_with("wl")?"Wi-Fi":n.name.starts_with("en") || n.name.starts_with("eth")?"Ethernet":"Network"});
  return list;
}
size_t View::resource() const {
  auto list=resources();
  auto it=std::ranges::find_if(list,[&](auto &r){return r.metric==metric && r.key==device;});
  return it==list.end()?0:it-list.begin();
}
const Row *View::selection() const {
  for (auto &r:rows) if (r.key==selected && r.selectable()) return &r;
  return nullptr;
}
const Process *View::process() const {
  if (page>=Services) return nullptr;
  auto r=selection();
  if (!r || r->members.empty()) return nullptr;
  return &data->processes[r->members[std::clamp(infoIndex,0,int(r->members.size())-1)]];
}
void View::go(Page next) {
  dismiss();
  if (page!=next) { filter=0; query.clear(); }
  if (next!=Performance) { device.clear(); trendName.clear(); }
  page=next;
  offset=0;
  selected.clear();
  searching=false;
  if (page!=Details && detailsOnly(sort)) { sort=hidden.contains(2)?0:2; desc=sort!=0; }
  rebuild();
}
void View::notify(string msg) {
  refreshing=false;
  message=std::move(msg);
  until=Clock::now()+std::chrono::seconds(4);
}
void View::dismiss() {
  if (panel==1 && save) save();
  hits.clear();
  pending=panel=menuPos=coreOffset=0;
  menu=inspect=dragging=false;
  infoIndex=infoOffset=infoMax=0;
  targets.clear();
  logLines.clear();
}
void View::showLogs(const string &id,const string &text) {
  if (panel!=logs || logsReady || chosen.id!=id) return; // Closed or reopened meanwhile
  logLines.clear();
  for (size_t i=0;i<text.size();) {
    auto end=std::min(text.find('\n',i),text.size());
    if (end>i) logLines.push_back(clean(text.substr(i,end-i)));
    i=end+1;
  }
  logsReady=true;
  logWidth=0;
  logOffset=INT_MAX; // Start at the newest entries
}
void View::insert(const string &text) {
  if (modal() || compact) return;
  auto part=clean(text.substr(0,text.find_first_of("\r\n",text.find_first_not_of(" \t\r\n"))));
  part.erase(0,part.find_first_not_of(' '));
  if (part.empty()) return;
  if (page==Performance) go(Apps);
  searching=true;
  for (auto c=part.c_str();*c && query.size()<128;c=g_utf8_next_char(c)) query.append(c,g_utf8_next_char(c)-c);
  offset=0; rebuild();
}
// Part 1 is the PIDs of the row, 2 the command and 0 everything known.
string View::details(int part) const {
  auto r=selection();
  if (panel==logs) {
    string text;
    for (auto &row:logLines) text+=row+"\n";
    return text;
  }
  if (page>=Services) {
    if (!r) return {};
    auto &u=(page==Services?data->services:data->startup)[r->members.front()];
    return page==Services?u.id:u.detail;
  }
  auto p=process();
  if (!p) return {};
  string pids,command;
  for (int i:r->members) pids+=(pids.empty()?"":" ")+std::to_string(data->processes[i].pid);
  if (part==1) return pids;
  // Quote what a shell would split, so the command can run again.
  for (auto &arg:p->args) {
    bool plain=!arg.empty() && std::ranges::all_of(arg,[](char c){return g_ascii_isalnum(c) || strchr("-_./=:,+@%",c);});
    auto quoted=plain?nullptr:g_shell_quote(arg.c_str());
    command+=(command.empty()?"":" ")+(quoted?string(quoted):arg);
    g_free(quoted);
  }
  if (part==2) return command;
  string text="Name: "+p->name+"\nPID: "+std::to_string(p->pid)+"\nParent PID: "+std::to_string(p->parent)+
    "\nUser: "+p->user+"\nState: "+statusName(p->state)+"\nCPU: "+percentage(p->cpu)+
    "\nMemory: "+bytes(p->pss>=0?p->pss:p->ram)+"\n";
  for (auto &[label,value]:{std::pair<string,string>{"Application ID",p->id},{"Group",p->cgroup},{"Location",p->exe},{"Command",command}})
    if (!value.empty()) text+=label+": "+value+"\n";
  return text;
}
void View::wheel(int steps) {
  if (inspect) infoOffset=std::clamp(infoOffset+steps,0,infoMax);
  else if (panel==logs) logOffset=std::clamp(std::min(logOffset,logMax)+steps,0,logMax);
  else if (!menu && !pending)
    offset=std::clamp(offset+steps,0,maxOffset);
}
Hit View::hit() const {
  for (auto i=hits.rbegin();i!=hits.rend();++i) if (i->contains(mx,my)) return *i;
  return {};
}
void View::motion(double x,double y) {
  mx=x; my=y; tip=false; hoverTime=Clock::now();
  if (dragCol>0 && std::abs(x-startX)>3) moved=true;
  if (resizing && dragCol>0) widths[dragCol]=std::clamp(int(startWidth+x-startX),58,330);
  if (menu) {
    auto h=hit();
    auto list=actions();
    for (int i=0;i<int(list.size());i++)
      if (list[i].second==std::pair{h.action,h.arg}) menuPos=i;
  }
  if (dragging && scrollHeight>thumbHeight)
    offset=std::clamp(int((y-grab-scrollTop)*maxOffset/(scrollHeight-thumbHeight)+.5),0,maxOffset);
}
Action View::click(bool right) {
  auto [x,y,width,height,action,arg]=hit();
  if (action==WindowOnly) { selected.clear(); return None; }
  if (right) {
    if (action==Sort || action==Resize) act(Settings);
    else if (action==Select && page<Services) {
      act(Select,arg);
      menu=true;
      menuX=mx;
      menuY=my;
    } else if (menu) dismiss();
    return None;
  }
  if (action!=Search && action!=Clear) searching=false;
  if ((action==Sort || action==Resize) && arg>0) {
    dragCol=arg; startX=mx; startWidth=widths[arg]; resizing=action==Resize; moved=false;
  } else if (action==Scroll) {
    dragging=true;
    grab=std::clamp(int(my)-y,0,height);
    if (height==scrollHeight) grab=thumbHeight/2;
    motion(mx,my);
  } else act(action,arg);
  return action;
}
void View::act(Action action,int arg) {
  switch (action) {
    case Tab: go(Page(arg)); break;
    case Device: {
      auto list=resources();
      if (arg<0 || arg>=int(list.size())) break;
      if (page!=Performance) go(Performance);
      metric=list[arg].metric;
      if (trendName.empty()) device=list[arg].key;
      deviceScroll=std::clamp(deviceScroll,std::max(0,arg-deviceVisible+1),arg);
      offset=0; break;
    }
    case System:
      device.clear(); trendName.clear();
      if (metric>=3) metric=0;
      offset=deviceScroll=0; break;
    case Jump: {
      if (arg<0 || arg>=int(top.size())) break;
      auto key=top[arg];
      go(Apps);
      auto find=[&]{ return std::ranges::find(rows,key,&Row::key); };
      // Open only the collapsed section that holds the row.
      for (auto section:{"#apps","#background","#other"}) {
        if (find()!=rows.end()) break;
        if (!expanded.erase(section)) continue;
        rebuild();
        if (find()==rows.end()) { expanded.insert(section); rebuild(); }
      }
      if (auto row=find();row!=rows.end()) {
        selected=key;
        offset=std::max(0,int(row-rows.begin())-3);
      }
      break;
    }
    case Trend:
      if (auto p=process()) {
        trendName=p->name;
        device=p->appKey();
        metric=0; go(Performance);
      }
      break;
    case Settings: dismiss(); panel=1; break;
    case Refresh:
      dismiss();
      ++refreshRequest;
      notify("Refreshing processes and desktop entries…");
      refreshing=true;
      break;
    case Column:
      if (!hidden.erase(arg)) hidden.insert(arg);
      if (hidden.contains(sort)) { sort=0; desc=false; rebuild(); }
      break;
    case Span: span=arg; break;
    case Interval: interval=arg; break;
    case Theme: theme=std::clamp(arg,0,2); break;
    case NativeControls:
      nativeControls=!nativeControls;
      if (platform) platform(action);
      break;
    case Compact: case Pin: case Shortcut:
      dismiss();
      if (platform) platform(action);
      break;
    case UnitSort:
      unitDesc=arg==unitSort && !unitDesc;
      unitSort=arg; offset=0; rebuild(); break;
    case Filter: filter=std::clamp(arg,0,page==Services?3:2); offset=0; rebuild(); break;
    case RunUnit:
      if (auto r=selection(); r && ((page==Services && arg>=1 && arg<=3) || (page==Startup && arg==4))) {
        chosen=(page==Services?data->services:data->startup)[r->members[0]];
        pending=unitOp+arg;
        pendingName=page==Services?unitLabel(chosen.id):chosen.name;
      }
      break;
    case WindowAction:
      if (auto w=selectedWindow(); w && w->handle) {
        dismiss();
        if (arg) { pending=120; pendingName=w->title; pendingWindow=w->key; }
        else if (handleWindow) handleWindow(*w,0);
      }
      break;
    case Nice: nice=std::clamp(nice+arg,-20,19); break;
    case Core: if (!affinity.erase(arg)) affinity.insert(arg); break;
    case Tune:
      if (auto p=process()) {
        nice=p->nice;
        affinity.clear();
        cpu_set_t set;
        if (!sched_getaffinity(p->pid,sizeof set,&set))
          for (int n=0;n<CPU_SETSIZE;n++) if (CPU_ISSET(n,&set)) affinity.insert(n);
        act(Signal,arg);
        if (pending) panel=arg;
      }
      break;
    case Copy: {
      auto text=details(arg);
      if (text.empty() || !copy) break;
      if (menu) dismiss();
      notify("Copied to the clipboard");
      copy(std::move(text));
      break;
    }
    case Logs:
      if (auto r=selection();r && page==Services && readLogs) {
        auto unit=data->services[r->members.front()];
        dismiss();
        chosen=std::move(unit);
        panel=logs; logsReady=false;
        readLogs(chosen);
      }
      break;
    case Search: searching=true; break;
    case Clear: query.clear(); offset=0; rebuild(); break;
    case Sort:
      desc=arg==sort ? !desc : arg>=2;
      sort=arg; offset=0; rebuild(); break;
    case Select:
    case Expand: {
      if (arg<0 || arg>=int(rows.size())) break;
      auto &r=rows[arg];
      if (r.selectable()) selected=r.key;
      if (action==Expand) {
        if (!expanded.erase(r.key)) expanded.insert(r.key);
        rebuild();
      }
      break;
    }
    case Cancel: dismiss(); break;
    case Inspect:
      if (page>=Services) break;
      menu=false;
      if (auto r=selection(); r && !r->members.empty()) {
        inspect=true;
        infoOffset=infoMax=0;
        infoIndex=std::clamp(infoIndex+arg,0,int(r->members.size())-1);
      }
      break;
    case Reveal: {
      auto p=process();
      if (p && !p->exe.empty()) {
        auto path=std::filesystem::path(p->exe).parent_path();
        auto uri=g_filename_to_uri(path.c_str(),nullptr,nullptr);
        GError *err=nullptr;
        if (!uri || !g_app_info_launch_default_for_uri(uri,nullptr,&err))
          notify(err?err->message:"Could not open location");
        g_clear_error(&err);
        g_free(uri);
      } else notify("Could not read the file path");
      dismiss();
      break;
    }
    case Signal: {
      if (page>=Services) break;
      dismiss();
      auto r=selection();
      if (!r || r->members.empty()) break;
      uncertain=false;
      for (auto i:r->members) {
        auto &p=data->processes[i];
        if (p.uid!=getuid() || p.pid<=1 || p.pid==getpid()) {
          targets.clear(); notify("This task is protected or belongs to another user"); return;
        }
        targets.push_back({p.pid,p.start});
        uncertain|=p.inferred;
      }
      auto group=groups.find(r->key);
      instances=page==Apps && group!=groups.end()?int(group->second.instances.size()):1;
      pendingName=r->name;
      pending=arg;
      break;
    }
    case Confirm:
      if (pending==120) {
        if (auto w=selectedWindow(); w && w->handle && w->key==pendingWindow && handleWindow)
          handleWindow(*w,1);
      } else if (pending>unitOp) {
        if (int op=pending-unitOp; op<=3 && runUnit) runUnit(chosen,op);
        else {
          notify(changeUnit(chosen,op));
          ++refreshRequest;
        }
      }
      else if (pending==priority || pending==cores) {
        if (pending==cores && affinity.empty()) { notify("Select at least one CPU"); break; }
        notify(tune(targets,nice,pending==cores?vector<int>(affinity.begin(),affinity.end()):vector<int>{}));
      } else if (pending) notify(signalTargets(targets,pending));
      dismiss(); break;
    default: break;
  }
}
void View::key(unsigned code,const string &utf8,bool ctrl) {
  if (code==KEY_KPENTER) code=KEY_ENTER;
  if (code==KEY_ESC) {
    if (modal()) dismiss();
    else { searching=false; act(Clear); }
    return;
  }
  if (code==KEY_F5 && (!modal() || panel==1)) { act(Refresh); return; }
  if (modal()) {
    if (menu) {
      auto items=actions();
      int size=items.size();
      if (!size) return;
      if (code==KEY_DELETE && std::ranges::any_of(items,[](const auto &item) {
            return item.second.first==Signal && item.second.second==SIGTERM;
          })) {
        act(Signal,SIGTERM);
        return;
      }
      if (code==KEY_DOWN || code==KEY_UP) menuPos=(menuPos+(code==KEY_DOWN?1:size-1))%size;
      if (code==KEY_ENTER && menuPos<size) act(items[menuPos].second.first,items[menuPos].second.second);
      return;
    }
    if (ctrl && code==KEY_C && (inspect || panel==logs)) { act(Copy); return; }
    if (panel==logs) {
      if (code==KEY_UP || code==KEY_DOWN) wheel(code==KEY_UP?-1:1);
      if (code==KEY_PAGEUP || code==KEY_PAGEDOWN) wheel((code==KEY_PAGEUP?-1:1)*logPage);
      if (code==KEY_HOME || code==KEY_END) logOffset=code==KEY_HOME?0:logMax;
      return;
    }
    if (pending && code==KEY_ENTER) act(Confirm);
    if (inspect && (code==KEY_UP || code==KEY_DOWN)) wheel(code==KEY_UP?-1:1);
    if (inspect && (code==KEY_LEFT || code==KEY_RIGHT)) act(Inspect,code==KEY_LEFT?-1:1);
    return;
  }
  if (compact) {
    if (ctrl && code==KEY_M) act(Compact);
    return;
  }
  if (ctrl && code==KEY_COMMA) { act(Settings); return; }
  if (ctrl && code==KEY_M) { act(Compact); return; }
  if (ctrl && code==KEY_C) { act(Copy); return; }
  if (ctrl && code==KEY_V) { if (paste) paste(); return; }
  if (code==KEY_MENU && page<Services && !actions().empty()) { menu=true; menuX=w/2; menuY=h/3; return; }
  if (ctrl && code==KEY_F) {
    if (page==Performance) go(Apps);
    searching=true;
    return;
  }
  // Moving through the results ends typing but keeps the filter.
  if (code==KEY_UP || code==KEY_DOWN || code==KEY_PAGEUP || code==KEY_PAGEDOWN) searching=false;
  if (ctrl && code>=KEY_1 && code<=KEY_5) go(Page(code-KEY_1));
  else if (searching) {
    if (code==KEY_BACKSPACE && !query.empty()) query.resize(g_utf8_prev_char(query.data()+query.size())-query.data());
    else if (code==KEY_ENTER) { searching=false; return; }
    else if (ctrl && code==KEY_U) query.clear();
    else if (!ctrl && !utf8.empty() && g_unichar_isprint(g_utf8_get_char(utf8.c_str())) && query.size()<128)
      query+=utf8;
    else return;
    offset=0; rebuild();
  } else if (code==KEY_DELETE) act(Signal,SIGTERM);
  else if (code==KEY_ENTER) act(page==Services?Logs:process()?Inspect:WindowAction);
  else if (code==KEY_PAGEUP || code==KEY_PAGEDOWN) wheel((code==KEY_PAGEUP?-1:1)*visible);
  else if (code==KEY_HOME || code==KEY_END) offset=code==KEY_HOME?0:maxOffset;
  else if (page==Performance) {
    int count=int(resources().size()),step=code==KEY_LEFT || code==KEY_UP?count-1:1;
    if (code==KEY_LEFT || code==KEY_RIGHT || code==KEY_UP || code==KEY_DOWN)
      act(Device,(int(resource())+step)%count);
  } else if (code==KEY_UP || code==KEY_DOWN) {
    int step=code==KEY_UP?-1:1;
    auto r=selection();
    int i=r?int(r-rows.data())+step:offset;
    while (i>=0 && i<int(rows.size()) && !rows[i].selectable()) i+=step;
    if (i>=0 && i<int(rows.size())) {
      selected=rows[i].key;
      offset=std::clamp(offset,std::max(0,i-visible+1),i);
    }
  } else if (code==KEY_RIGHT || code==KEY_LEFT) {
    auto r=selection();
    if (r && r->expandable && expanded.contains(r->key)==(code==KEY_LEFT))
      act(Expand,int(r-rows.data()));
  }
}
}
