#include "model.hpp"
#include <algorithm>
#include <unistd.h>

namespace iz {
// Presentation groups are independent of process ownership. In particular a
// launcher match never moves a PID into a module or assigns usage to a window.
std::map<string,AppGroup> associate(const Snapshot &s,const Windows &windows) {
  std::map<string,AppGroup> groups;
  std::map<string,string> direct;
  std::map<string,const Process*> named;
  std::map<int,const Process*> own;
  for (size_t i=0;i<s.processes.size();++i) {
    auto &p=s.processes[i];
    if (p.id.empty()) continue;
    auto &g=groups[p.appKey()];
    if (g.key.empty()) {
      g.key=p.appKey();
      auto host=s.catalog && !p.groupId.empty()?s.catalog->byId(p.groupId):nullptr;
      g.name=host?host->name:p.name;
      g.icon=host?host->icon:p.icon;
    }
    g.restricted|=p.inferred || p.conflict || !p.groupId.empty();
    auto root=p.instance.empty()?p.key():p.instance;
    auto &instance=g.instances[root];
    instance.key=root;
    instance.members.push_back(int(i));
    if (p.uid==getuid()) {
      own.emplace(p.pid,&p);
      direct[lower(p.id)]=g.key;
      if (p.launch.separate) for (auto &id:{p.launch.name,p.launch.windowClass}) {
        if (id.empty()) continue;
        auto [it,inserted]=named.try_emplace(lower(id),&p);
        if (!inserted && it->second!=&p) it->second=nullptr;
      }
    }
  }
  for (auto &[key,w]:windows) {
    auto app=s.catalog?s.catalog->windowEntry(w.id):nullptr;
    bool hint=false;
    if (!app && s.catalog && !w.pid) {
      app=s.catalog->windowHint(w.id);
      hint=app!=nullptr;
    }
    WindowLink link{key,app?app->name:w.id,app?app->icon:"","Unmatched window"};
    if (link.name.empty()) link.name=w.title.empty()?"Untitled window":w.title;
    AppGroup *group=nullptr;
    auto it=direct.find(lower(app?app->id:w.id));
    auto profile=named.find(lower(w.id));
    if (w.pid>0) {
      auto found=own.find(w.pid);
      if (found!=own.end() && found->second->start==w.start) {
        auto p=found->second;
        group=&groups.at(p->appKey());
        link.instance=p->instance;
        link.reason="Window owner PID";
      }
    } else if (it!=direct.end()) {
      group=&groups.at(it->second);
      link.reason=app && lower(w.id)!=lower(app->id)?"Desktop window class":"Application ID";
      if (hint) {
        group->restricted=link.related=true;
        link.reason="Launcher hint";
      }
    } else if (app) {
      // A declared class and a fixed launch profile allow a visual link
      // to a running host. They do not identify an instance or its pid.
      auto parent=s.catalog->host(*app);
      auto id=(parent?parent->id:app->id)+"@"+std::to_string(getuid());
      auto candidate=groups.find(id);
      bool compatible=true;
      if (profile!=named.end()) {
        auto p=profile->second;
        compatible=p && p->appKey()==id &&
          (app->profile.empty() || p->launch.profile.empty() || p->launch.profile==app->profile);
      }
      if (compatible && candidate!=groups.end()) {
        group=&candidate->second;
        link.related=true;
        link.reason=profile==named.end()?"Shared launcher":"Named profile";
        group->restricted=true;
      }
    } else if (profile!=named.end() && profile->second) {
      // A standalone profile may have no desktop shortcut. Use only a
      // unique, explicit name reported by both the process and compositor.
      auto &p=*profile->second;
      group=&groups.at(p.appKey());
      group->restricted=true;
      link.profile=link.related=true;
      link.icon=group->icon;
      link.reason="Named profile";
    }
    if (!group) {
      auto family=w.id.empty() || w.pid?"window:"+key:"unmatched:"+lower(w.id);
      auto &single=groups[family];
      single.key=family;
      single.name=link.name;
      single.icon=link.icon;
      single.restricted=true;
      group=&single;
    }
    if (!group->instances.empty() && !link.profile) {
      if (!app) { link.name=group->name; link.icon=group->icon; }
      else link.profile=group->key!=app->id+"@"+std::to_string(getuid());
    }
    group->windows.push_back(std::move(link));
  }
  return groups;
}
}
