#include <csignal>
#include "view.hpp"
#include <glib.h>
#include <algorithm>
#include <sstream>
#include <unistd.h>
namespace iz {
void View::preferences(bool save) {
  auto dir=string(g_get_user_config_dir())+"/soluk";
  auto path=dir+"/settings";
  if (save) {
    std::ostringstream out;
    out<<"1 "<<normalW<<" "<<normalH<<" "<<interval<<" "<<span<<" "<<sort<<" "<<desc<<"\n";
    for (int id:order) out<<id<<" "<<widths[id]<<" "<<hidden.contains(id)<<"\n";
    out<<"native "<<nativeControls<<"\n"<<"theme "<<theme<<"\n";
    if (!g_mkdir_with_parents(dir.c_str(),0700))
      g_file_set_contents(path.c_str(),out.str().c_str(),-1,nullptr);
    return;
  }
  std::istringstream in(readFile(path));
  int version,x,y,t,d,col;
  bool direction;
  if (!(in>>version>>x>>y>>t>>d>>col>>direction) || version!=1) return;
  vector<int> ids;
  std::set<int> hide;
  auto sizes=widths;
  for (size_t i=0;i<order.size();i++) {
    int id,width;
    bool off;
    if (!(in>>id>>width>>off) || id<1 || id>11 || std::ranges::find(ids,id)!=ids.end()) return;
    ids.push_back(id);
    sizes[id]=std::clamp(width,58,330);
    if (off) hide.insert(id);
  }
  int value;
  for (string name;in>>name>>value;) {
    if (name=="native") nativeControls=value;
    if (name=="theme" && value>=followSystem && value<=dark) theme=value;
  }
  widths=sizes; order=ids; hidden=hide;
  normalW=w=std::clamp(x,800,8192);
  normalH=h=std::clamp(y,560,8192);
  if (t==500 || t==1000 || t==2000 || t==5000) interval=t;
  if (d==60 || d==300 || d==900) span=d;
  if (col>=0 && col<=11) { sort=col; desc=direction; }
  if (hidden.contains(sort) || detailsOnly(sort)) { sort=0; desc=false; }
}
void View::remember(const Snapshot &s) {
  if (!s.baseline) return; // Its zeros are not measurements
  SamplePoint point{s.time};
  auto reading=[](std::array<double,5> all,double written,double sent) {
    return Reading{all[0],all[1],all[2],all[3],all[4],written,sent};
  };
  point.series[""]=reading(s.metrics(),s.write,s.tx);
  point.cores.assign(s.cores.begin(),s.cores.end());
  for (auto &d:s.disks) point.series["d:"+d.name]=reading({0,0,0,d.read+d.write,0},d.write,0);
  for (auto &n:s.networks) point.series["n:"+n.name]=reading({0,0,0,0,n.rx+n.tx},0,n.tx);
  std::map<string,Row> apps;
  for (auto &p:s.processes) if (!p.id.empty())
    apps[p.appKey()].add(0,p);
  for (auto &[key,r]:apps)
    point.series[key]=reading({r.cpu,s.memory?r.ram*100/s.memory:-1,r.gpu,r.io,r.net},-1,-1);
  archive.push_back(std::move(point));
  while (!archive.empty() && s.time-archive.front().time>std::chrono::seconds(900)) archive.pop_front();
}
void View::listWindows() {
  Windows next;
  size_t index=0;
  for (auto win:windowList) {
    if (win.key.empty()) win.key=win.handle?"handle-"+std::to_string(reinterpret_cast<uintptr_t>(win.handle)):
                                             "local-"+std::to_string(index);
    auto key=win.key;
    next.emplace(key,std::move(win));
    ++index;
  }
  if (menu || pending==120) {
    auto row=selection();
    if (row && !row->windowKey.empty()) {
      auto before=windows.find(row->windowKey),after=next.find(row->windowKey);
      if (!windowsAvailable || before==windows.end() || after==next.end() ||
          before->second.handle!=after->second.handle || before->second.id!=after->second.id) {
        dismiss();
        notify("Window closed or changed");
      }
    }
  }
  windows=std::move(next);
}
const Window *View::windowFor(const Process &p) const {
  if (p.uid!=getuid() || p.id.empty() || !windowsAvailable) return nullptr;
  auto group=groups.find(p.appKey());
  if (group==groups.end()) return nullptr;
  auto &g=group->second;
  if (g.windows.size()!=1) return nullptr;
  auto &link=g.windows.front();
  if (link.related || (link.instance.empty()?g.instances.size()!=1:link.instance!=p.instance)) return nullptr;
  auto w=windows.find(link.key);
  return w==windows.end()?nullptr:&w->second;
}
const Window *View::selectedWindow() const {
  auto row=selection();
  if (!row || !windowsAvailable || row->windowKey.empty()) return nullptr;
  auto it=windows.find(row->windowKey);
  return it==windows.end()?nullptr:&it->second;
}
auto View::actions() const -> vector<std::pair<string,std::pair<Action,int>>> {
  vector<std::pair<string,std::pair<Action,int>>> items;
  auto item=[&](string name,Action a,int arg=0){ items.push_back({name,{a,arg}}); };
  auto p=process();
  auto r=selection();
  if (!r) return items;
  if (p) {
    item("Process info",Inspect);
    item("Open file location",Reveal);
    if (!p->id.empty()) item("Usage history",Trend);
    item(r->members.size()>1?"Copy PIDs":"Copy PID",Copy,1);
    if (!p->args.empty()) item("Copy command",Copy,2);
  }
  if (auto win=selectedWindow(); win && win->handle) {
    item("Switch to window",WindowAction);
    item("Close window…",WindowAction,1);
  }
  if (!p || r->protectedTask) return items;
  item("Priority…",Tune,priority);
  item("CPU affinity…",Tune,cores);
  for (int sig:{r->paused?SIGCONT:SIGSTOP,SIGTERM,SIGKILL}) item(signalName(sig),Signal,sig);
  return items;
}
void View::release() {
  dragging=false;
  if (dragCol>0 && !resizing) {
    if (!moved) act(Sort,dragCol);
    else for (auto &cell:hits) if (cell.action==Sort && cell.arg>0 && cell.contains(mx,my)) {
      auto target=std::ranges::find(order,cell.arg)-order.begin();
      std::erase(order,dragCol);
      order.insert(order.begin()+target,dragCol);
      break;
    }
  }
  dragCol=-1; resizing=moved=false;
}
void View::scroll(double delta) {
  partialScroll+=delta;
  int steps=int(partialScroll);
  if (!steps) return;
  partialScroll-=steps;
  if (panel==cores) coreOffset=std::clamp(coreOffset+steps,0,std::max(0,(int(data->cores.size())-1)/8-4));
  else if (!modal() && page==Performance && mx<26+side()) deviceScroll=std::clamp(deviceScroll+steps,0,deviceMax);
  else wheel(steps);
}
}
