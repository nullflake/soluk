#include "view.hpp"
#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <linux/input-event-codes.h>
#include <sys/wait.h>
#include <thread>
#include <sched.h>
#include <filesystem>
#include <fstream>
#include "providers.hpp"
#include <gio/gunixinputstream.h>
#include <gio/gunixoutputstream.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <unistd.h>

using namespace iz;
using namespace std::chrono_literals;
void check(bool ok,const char *msg) {
  if (!ok) { std::cerr<<"FAIL "<<msg<<'\n'; std::exit(1); }
}
void render(View &v,string name="") {
  auto img=cairo_image_surface_create(CAIRO_FORMAT_RGB24,v.w,v.h);
  auto cr=cairo_create(img);
  v.paint(cr);
  check(!cairo_status(cr),"paint");
  cairo_destroy(cr);
  if (auto dir=getenv("SOLUK_PREVIEWS"); dir && !name.empty())
    check(!cairo_surface_write_to_png(img,(string(dir)+"/"+name+".png").c_str()),"preview");
  cairo_surface_destroy(img);
}
void signalTest() {
  pid_t child=fork();
  if (!child) { sleep(5); _exit(0); }
  check(child>1,"fork");
  Process p;
  check(parseStat(readFile("/proc/"+std::to_string(child)+"/stat"),p),"child stat");
  check(signalTargets({{child,p.start+1}},SIGTERM).starts_with("0/"),"reused PID");
  check(signalTargets({{getpid(),p.start}},SIGKILL).starts_with("0/"),"self");
  check(tune({{child,p.start+1}},19,{}).starts_with("0/"),"nice stale PID");
  auto priority=tune({{child,p.start}},19,{});
  check(priority.starts_with("1/"),"child priority");
  cpu_set_t mask;
  if (!sched_getaffinity(child,sizeof mask,&mask)) {
    int core=0;
    while (core<CPU_SETSIZE && !CPU_ISSET(core,&mask)) ++core;
    check(tune({{child,p.start}},0,{core}).starts_with("1/"),"child affinity");
    check(!sched_getaffinity(child,sizeof mask,&mask) && CPU_COUNT(&mask)==1,"cpu mask");
  }
  for (auto sig:{SIGSTOP,SIGCONT,SIGTERM}) {
    check(signalTargets({{child,p.start}},sig).starts_with("1/"),"pidfd signal");
    int status=0;
    check(waitpid(child,&status,WUNTRACED|WCONTINUED)==child,"wait");
    check(sig==SIGSTOP?WIFSTOPPED(status):sig==SIGCONT?WIFCONTINUED(status):WIFSIGNALED(status),"state");
  }
}
Process makeProc(int pid,string binary,string comm,int parent=0) {
  Process p;
  p.pid=pid; p.parent=parent; p.uid=getuid(); p.start=10000+pid;
  p.comm=comm; p.exe=binary; p.args={binary}; p.user="test"; p.state='S';
  p.ram=(11+pid%137)*MiB; p.io=true; p.read=0; p.write=0;
  return p;
}
// All paths, including the deliberately misleading aliases, belong to this
// isolated catalog. No application or desktop launch command is executed.
void catalogTest() {
  namespace fs=std::filesystem;
  char pattern[]="build/catalog-XXXXXX";
  auto path=mkdtemp(pattern);
  check(path,"create test catalog");
  auto root=fs::absolute(path);
  auto user=root/"user",system=root/"system";
  auto add=[](fs::path base,string id,string name,string exec,string extra="") {
    auto file=base/"applications"/(id+".desktop");
    fs::create_directories(file.parent_path());
    std::ofstream(file)<<"[Desktop Entry]\nType=Application\nName="<<name
      <<"\nExec="<<exec<<"\nIcon=example-icon\n"<<extra<<"\n";
  };
  auto launcher=root/"start-workbench",binary=root/".private-engine-wrapped";
  std::ofstream(binary)<<"mock";
  fs::permissions(binary,fs::perms::owner_all);
  fs::create_symlink(binary,launcher);
  add(user,"org.example.Workbench","Workbench","env A=1 "+launcher.string()+" %U","StartupWMClass=Workspace");
  add(system,"org.example.Workbench","Old workbench","old-binary");
  add(system,"suite/Compose","Compose","tool-suite --compose %U","StartupWMClass=Suite-Compose");
  add(system,"suite/Table","Table","tool-suite --table %U","StartupWMClass=Suite-Table");
  add(system,"suite/Draw","Tool Suite Draw","tool-suite --draw %U");
  add(system,"suite/Main","Tool Suite","tool-suite %U");
  add(system,"suite/Generic","Generic","tool-suite %U","NoDisplay=true");
  add(system,"org.example.Flat","Flat","flatpak run org.example.Flat","X-Flatpak=org.example.Flat");
  add(system,"org.example.Snap","Snap tool","snap run sample","X-SnapInstanceName=sample");
  add(system,"org.example.Image","Image tool","/opt/Example.AppImage %F");
  add(system,"org.example.Service","Service","test-service");
  add(system,"org.example.Script","Script","python3 /opt/editor/start.py %U");
  add(system,"org.example.Term","Terminal","test-terminal","Categories=System;TerminalEmulator;");
  add(system,"org.example.One","One","shared-program");
  add(system,"org.example.Two","Two","shared-program");
  add(system,"org.example.Hidden","Hidden","masked-program");
  add(user,"org.example.Hidden","Hidden","masked-program","Hidden=true");
  add(system,"org.example.Navigator","Navigator","navigator-stable %U");
  add(user,"pinned","Pinned","navigator-stable --app=https://my-site.example/",
      "StartupWMClass=engine-my-site.example__-Default");
  add(user,"wrong","Wrong site","navigator-stable --app=https://other.example",
      "StartupWMClass=engine-wrong.example__-Default");
  for (string id:{"first","second"})
    add(user,id,id,"navigator-stable --app=https://duplicate.example",
        "StartupWMClass=engine-duplicate.example__-Default");
  auto resolver=std::make_shared<Resolver>(vector<string>{user,system});
  auto web=resolver->windowHint("navigator-my-site.example__-Default");
  check(web && web->id=="pinned","web window prefix derived from launcher");
  check(!resolver->windowHint("another-my-site.example__-Default") &&
        !resolver->windowHint("navigator-my-site.example__-Work") &&
        !resolver->windowHint("navigator-wrong.example__-Default") &&
        !resolver->windowHint("navigator-duplicate.example__-Default"),
        "no guessed browser, profile, mismatched site or ambiguous web app");
  Snapshot webSample;
  webSample.catalog=resolver;
  webSample.processes={makeProc(90,"/bin/navigator-stable","navigator")};
  resolver->resolve(webSample.processes);
  auto webGroups=associate(webSample,{{"win",{"navigator-my-site.example__-Default","Page"}}});
  auto &browserGroup=webGroups.begin()->second;
  check(webGroups.size()==1 && browserGroup.name=="Navigator" && browserGroup.restricted &&
        browserGroup.windows.size()==1 && browserGroup.windows[0].name=="Pinned" &&
        browserGroup.windows[0].profile && browserGroup.windows[0].instance.empty(),
        "web launcher hint groups visually without claiming PID ownership");
  auto procDir=root/"proc";
  fs::create_directories(procDir/"root");
  std::ofstream(procDir/"root/.flatpak-info")<<"[Application]\nname=org.example.Flat\n";
  std::ofstream(procDir/"environ")<<"APPIMAGE=/opt/Example.AppImage"<<'\0';
  vector<Process> packages{makeProc(10,"/app/bin/private","private"),
    makeProc(11,"/snap/sample/99/usr/bin/private","private"),
    makeProc(12,"/tmp/.mount_test/usr/bin/private","private"),
    makeProc(13,"/bin/python3","python3"),makeProc(14,"/unknown","unknown"),
    makeProc(15,"/unknown","unknown"),makeProc(16,"/usr/bin/python3","python3")};
  for (auto &p:packages) p.package=packageHints(procDir.string()+"/",p.exe,p.args);
  packages[3].cgroup="0::/slice/app-org.example.Service@123.service/child";
  packages[4].busNames={"org.example.Service"};
  packages[5].busNames={"org.example.Service","org.example.Image"};
  packages[6].cgroup="2:name=systemd:/app-launcher-org.example.Service-34.scope\n0::/app-org.example.Term-22.scope";
  resolver->resolve(packages);
  check(packages[0].id=="org.example.Flat" && packages[1].id=="org.example.Snap" &&
        packages[2].id=="org.example.Image","independent package sources");
  check(packages[3].id=="org.example.Service" && packages[3].inferred,"app service and delegated cgroup");
  check(packages[4].id=="org.example.Service" && packages[4].evidence.contains("D-Bus"),"bus owner");
  check(packages[5].id.empty() && packages[5].conflict,"competing bus owners");
  check(packages[6].id.empty(),"terminal unit must not absorb scripts");
  check(unitAppId("app-org.example.A\\x2dB-42.scope")=="org.example.A-B","systemd escaped app ID");
  packages[4].busNames.clear();
  resolver->resolve(packages);
  check(packages[4].id.empty(),"lost bus evidence expires");
  const string engine="/usr/libexec/electron/electron";
  vector<Process> moved{makeProc(40,engine,"electron"),makeProc(41,engine,"electron",40),
    makeProc(42,engine,"electron",41),makeProc(43,engine,"electron",40),makeProc(44,"/usr/bin/other","other",40)};
  moved[0].cgroup="0::/app.slice/app-org.example.Service-40.scope";
  for (int n=1;n<5;n++) moved[n].cgroup="0::/app.slice/app-launcher-1.scope";
  for (int n:{1,2,4}) moved[n].args.push_back("--type=zygote");
  resolver->resolve(moved);
  check(moved[1].id=="org.example.Service" && moved[2].id==moved[1].id &&
        moved[2].instance==moved[0].instance,"helpers stay with a parent that changed scope");
  check(moved[3].id.empty() && moved[4].id.empty(),"scopes still separate other programs");
  auto s=std::make_shared<Snapshot>();
  s->catalog=resolver;
  auto &ps=s->processes;
  ps.push_back(makeProc(30,binary,".private-engine"));
  ps.push_back(makeProc(31,"/usr/bin/tool-suite","tool-suite"));
  ps.push_back(makeProc(32,"/usr/bin/tool-suite","tool-suite"));
  ps.back().args.push_back("--compose");
  ps.push_back(makeProc(33,"/usr/bin/shared-program","shared-program"));
  ps.push_back(makeProc(34,"/usr/bin/python3","python3"));
  ps.back().args.push_back("/opt/editor/start.py");
  ps.push_back(makeProc(35,"/usr/bin/python3","python3"));
  ps.back().args.push_back("/opt/else/start.py");
  ps.push_back(makeProc(36,"/usr/bin/test-terminal","test-terminal"));
  ps.push_back(makeProc(37,"/usr/bin/electron","electron",36));
  ps.push_back(makeProc(38,"/usr/bin/masked-program","masked-program"));
  resolver->resolve(ps);
  check(ps[0].name=="Workbench" && !resolver->desktop("old-binary"),"symlink and XDG precedence");
  check(ps[1].id=="suite-Main" && ps[2].id=="suite-Compose","default vs explicit profile");
  check(ps[3].id.empty(),"ambiguous alias");
  check(ps[4].name=="Script" && ps[5].id.empty(),"interpreter argument");
  auto extended=Resolver(*resolver,std::set<string>{system});
  check(!extended.desktop("masked-program"),"transient package cannot override hidden XDG entry");
  check(ps[7].id.empty() && ps[8].id.empty(),"terminal and hidden override");
  View view;
  view.windowsAvailable=true;
  view.windowList={{"Workspace","Example"},{"org.example.Missing","Unidentified"}};
  view.update(s);
  check(view.rows.at(1).name=="Workbench" && view.rows.at(1).members.size()==1,"window identity");
  check(view.rows.at(2).depth==-2 && view.rows.at(2).members.empty(),"unmatched window visible");
  render(view,"catalog");
  view.act(Select,1);
  view.motion(90,TableLayout(view.page,view.h).row(2)+12);
  view.click(true);
  check(!view.selection() && !view.menu && !view.process(),"no PID actions on window-only rows");
  auto shared=std::make_shared<Snapshot>();
  shared->catalog=resolver;
  shared->processes={ps[1]};
  view.windowList={{"suite-Main","Welcome"}};
  view.listWindows();
  view.update(shared);
  check(view.rows.size()==2 && view.rows[1].name=="Tool Suite","default window");
  view.windowList={{"suite-Main","First",false,(void*)1},{"suite-Main","Second",true,(void*)2}};
  view.listWindows(); view.rebuild();
  check(!view.windowFor(ps[1]),"a multi-window app must not silently select one window");
  view.act(Expand,1);
  check(view.rows.size()==4 && view.rows[2].key!=view.rows[3].key,"two independent window rows");
  string acted;
  view.handleWindow=[&](Window window,int){acted=window.title;};
  view.act(Select,2); view.act(WindowAction);
  check(acted=="First" && !view.process(),"specific window activation independent of focus");
  view.act(Signal,SIGKILL);
  check(view.targets.empty() && !view.pending,"window cannot signal any PID");
  view.act(WindowAction,1);
  check(view.pending==120,"confirm close by window key");
  view.windowList[0].key="replacement";
  view.listWindows();
  check(!view.pending,"discard stale window confirmation immediately");
  acted.clear(); view.act(Confirm);
  check(acted.empty(),"never close a replacement with a reused handle and title");
  view.act(Expand,1);
  view.windowList={{"suite-Main","Document — Tool Suite Draw"}};
  view.listWindows(); view.rebuild();
  check(view.rows.size()==2 && view.rows[1].name=="Tool Suite","title alone cannot create a module");
  view.windowList={{"org.example.Suite.Compose","Document",true,(void*)1},{"suite-table","Sheet"}};
  view.listWindows(); view.rebuild();
  check(view.rows.size()==4 && view.rows[0].name=="Windowed apps  ·  1" &&
        view.rows[1].members==vector<int>{0},"one app with two modules");
  for (int i:{2,3}) check(view.rows[i].members.empty() && view.rows[i].depth==-2,
        "module windows have no independent usage");
  check(!view.windowFor(ps[1]),"no window action redirect to a profile");
  view.act(Select,1); view.act(Signal,SIGTERM);
  check(view.pending==SIGTERM && view.targets.size()==view.rows[1].members.size(),"an app row targets its own processes only");
  view.dismiss();
  view.query="table"; view.rebuild();
  check(view.rows.size()>=3 && view.rows[1].members==vector<int>{0},"search includes module names");
  view.query.clear();
  shared->processes={ps[2]};
  view.windowList={{"suite-compose","Document"}};
  view.update(shared);
  check(view.rows.size()==3 && view.rows[2].name=="Compose" && view.rows[2].nested,
        "profile started before its default launcher stays visible");
  view.windowList.push_back({"suite-main","Home"});
  view.update(shared);
  check(view.rows.size()==3 && view.rows[2].name=="Compose" && view.rows[1].windowKey=="local-1",
        "opening the host after a profile keeps the host on the parent row");
  view.windowList[1].title="Changed tab";
  view.listWindows(); view.act(Expand,1);
  check(std::ranges::none_of(view.rows,[](auto &row){return row.name=="Changed tab";}),
        "changing tabs does not add the host window to the expanded list");
  view.act(Expand,1);
  shared->processes={ps[1]};
  shared->processes[0].uid=getuid()+1;
  view.update(shared);
  check(view.rows.size()==5 && view.rows[3].key=="#background","no cross-user host association");
  view.go(Details);
  check(view.rows.size()==1 && view.rows[0].depth==0,"details only shows processes");
  auto multi=std::make_shared<Snapshot>();
  multi->catalog=resolver;
  multi->processes={ps[1],makeProc(51,"/usr/bin/tool-suite","tool-suite"),
    makeProc(52,"/usr/bin/tool-suite","tool-suite",51)};
  auto &profiles=multi->processes;
  profiles[2].args.push_back("--type=renderer");
  resolver->resolve(profiles);
  View browser;
  browser.windowsAvailable=true;
  browser.windowList={{"suite-main","Work",true,(void*)4,"work"}};
  browser.update(multi);
  check(browser.groups.size()==1 && browser.groups.begin()->second.instances.size()==2,
        "independent roots stay separate");
  check(!browser.windowFor(profiles[0]),"no instance guess for an app-level window");
  check(browser.rows[1].ram==profiles[0].ram+profiles[1].ram+profiles[2].ram,"no duplicate totals");
  browser.act(Select,1); browser.act(Signal,SIGTERM);
  check(browser.pending==SIGTERM && browser.targets.size()==3 && browser.instances==2,"an app row covers every instance");
  render(browser,"end-instances");
  browser.dismiss();
  browser.act(Expand,1);
  check(browser.rows.size()==4 && browser.rows[3].members.size()==2,"separate instance totals");
  browser.act(Select,3); browser.act(Signal,SIGTERM);
  check(browser.targets.size()==2 && browser.targets[0].pid==51 && browser.targets[1].pid==52,
        "one instance selected");
  browser.dismiss();
  browser.windowList[0].pid=51;
  browser.windowList[0].start=profiles[1].start;
  browser.listWindows(); browser.rebuild();
  check(browser.windowFor(profiles[1]) && !browser.windowFor(profiles[0]),"exact owner lifetime");
  profiles[1].start++;
  resolver->resolve(profiles);
  browser.update(multi);
  check(!browser.windowFor(profiles[1]),"stale owner cannot match reused PID");
  browser.windowList.clear(); browser.listWindows(); browser.rebuild();
  check(browser.rows[0].key=="#background","last window removed");
  browser.windowList={{"org.example.Missing","One"},{"org.example.Missing","Two"}};
  browser.listWindows(); browser.rebuild();
  check(browser.rows[1].expandable && browser.rows[1].members.empty(),"group unknown application windows");
  browser.act(Expand,1);
  check(browser.rows[2].nested && browser.rows[3].nested,"retain unknown window identities");
  browser.windowsAvailable=false; browser.rebuild();
  check(browser.rows[0].name=="Apps  ·  1","no window protocol fallback");
  fs::remove_all(root);
}

void profileTest() {
  namespace fs=std::filesystem;
  char pattern[]="build/profiles-XXXXXX";
  auto path=mkdtemp(pattern);
  check(path,"create profile catalog");
  auto root=fs::absolute(path);
  fs::create_directories(root/"applications");
  auto add=[&](string id,string name,string exec,string extra="") {
    std::ofstream(root/"applications"/(id+".desktop"))
      <<"[Desktop Entry]\nType=Application\nName="<<name<<"\nExec="<<exec<<"\n"<<extra<<"\n";
  };
  add("firefox","Firefox","firefox %u","StartupWMClass=firefox");
  add("mail","Mail","sh -c 'XAPP_FORCE_GTKWINDOW_ICON=\"/icons/Mail App.svg\" firefox "
      "--class Mail-X11 --name Mail-Wayland --profile \"/profiles/Mail App\" --no-remote https://mail.example'",
      "StartupWMClass=Mail-X11");
  add("calendar","Calendar","firefox --no-remote -P Calendar --name=work-calendar https://calendar.example");
  add("ordinary","Ordinary bookmark","firefox --new-window https://example.org");
  add("refused","Compound","sh -c 'firefox --no-remote --name=bad; exit'");
  add("org.example.Engine","Engine","flatpak run --branch=stable org.example.Engine %u",
      "X-Flatpak=org.example.Engine");
  add("chat","Chat","flatpak run --command=engine org.example.Engine --name ChatApp --class ChatX -P Chat");
  auto catalog=std::make_shared<Resolver>(vector<string>{root});
  auto sample=std::make_shared<Snapshot>();
  sample->catalog=catalog;
  auto &ps=sample->processes;
  ps.push_back(makeProc(600,"/usr/bin/firefox","firefox"));
  ps[0].args={"firefox","--new-window","https://example.org"};
  ps.push_back(makeProc(601,"/usr/bin/firefox","firefox",600));
  ps[1].args={"firefox","--no-remote","--profile=/profiles/Mail App","--name=Mail-Wayland","--class","Mail-X11"};
  ps.push_back(makeProc(602,"/usr/bin/firefox","firefox",601));
  ps[2].args={"firefox","-contentproc","--name=Mail-Wayland","--profile=/profiles/Mail App"};
  ps.push_back(makeProc(603,"/usr/bin/firefox","firefox"));
  ps[3].args={"firefox","--name","work-calendar","-P","Calendar","--no-remote"};
  ps.push_back(makeProc(604,"/app/bin/engine","engine"));
  ps[4].package.flatpak="org.example.Engine";
  ps[4].args={"engine","--class=ChatX","--name=ChatApp","-P","Chat"};
  catalog->resolve(ps);
  check(ps[0].id=="firefox" && ps[1].id==ps[0].id && ps[2].instance==ps[1].instance &&
        !ps[2].launch.named(),"ordinary tab and content process retain browser identity");
  check(!catalog->windowHint("bad") && !catalog->windowEntry("bad"),"do not parse compound shell commands");
  View v;
  v.windowsAvailable=true;
  v.windowList={{"firefox","Current tab"},{"Mail-Wayland","Inbox"},{"work-calendar","Today"},{"ChatApp","Messages"}};
  v.update(sample);
  render(v,"named-profiles");
  check(v.rows.size()==6 && v.rows[0].name=="Windowed apps  ·  2","profile windows below two browsers");
  for (string name:{"Mail","Calendar","Chat"})
    check(std::ranges::count_if(v.rows,[&](auto &r){
      return r.name==name && r.nested && r.members.empty() && r.reason=="Named profile";
    })==1,"exact named profile with no separate usage");
  check(v.groups.at(ps[0].appKey()).instances.size()==3,"separate browser roots");
  check(v.groups.at(ps[0].appKey()).restricted,"a profile link marks the group");
  v.windowList={{"Mail-X11","Inbox"}};
  v.update(sample);
  check(v.rows[2].name=="Mail" && v.rows[2].nested,"alternate window class");
  ps[1].args[2]="--profile=/profiles/Other";
  catalog->resolve(ps);
  v.update(sample);
  check(v.rows[1].members.empty() && !v.rows[1].nested,"conflicting profile path");
  ps[1].args={"firefox","--profile","/profiles/standalone","--name","Standalone","--class=Standalone"};
  catalog->resolve(ps);
  v.windowList={{"Standalone","Page"}};
  v.update(sample);
  check(v.rows[2].name=="Standalone" && v.rows[2].nested,"profile without a shortcut");
  Snapshot portable;
  portable.catalog=std::make_shared<Resolver>(false);
  portable.processes={ps[1]};
  portable.catalog->resolve(portable.processes);
  auto groups=associate(portable,v.windows);
  check(groups.size()==1 && groups.begin()->second.restricted &&
        groups.begin()->second.windows.at(0).profile && !groups.begin()->second.instances.empty(),
        "named portable executable without a browser desktop file");
  ps[3].args={"firefox","-P","Other","--name=Standalone"};
  catalog->resolve(ps);
  v.update(sample);
  check(v.rows[1].members.empty(),"ambiguous live profile must not guess");
  v.windowList={{"firefox","Mail-Wayland"}};
  v.update(sample);
  check(v.rows[1].name=="Firefox" && v.rows[2].key=="#background","page title cannot create a web app");
  fs::remove_all(root);
}

void installedPackageTest() {
  namespace fs=std::filesystem;
  auto desktop=fs::canonical(fs::path(getenv("HOME"))/".nix-profile/share/applications/dev.zed.Zed.desktop");
  auto root=desktop.parent_path().parent_path().parent_path();
  auto exe=root/"libexec/.zed-editor-wrapped";
  check(fs::exists(exe),"installed Zed GUI executable");
  auto r=std::make_shared<Resolver>();
  auto s=std::make_shared<Snapshot>();
  s->catalog=r;
  auto &ps=s->processes;
  ps.push_back(makeProc(100,exe,exe.filename().string().substr(0,15)));
  ps.push_back(makeProc(101,root/"libexec/zed-editor","zed-editor"));
  ps.push_back(makeProc(102,root/"bin/zeditor","zeditor"));
  ps.push_back(makeProc(103,"",ps[0].comm));
  ps.back().args.clear();
  r->resolve(ps);
  for (const auto &p:ps)
    check(p.name=="Zed" && p.id=="dev.zed.Zed" && p.icon=="zed","installed package identity");
  View v;
  v.windowsAvailable=true;
  v.windowList={{"dev.zed.Zed","Example workspace",true}};
  v.update(s);
  check(v.rows.size()==2 && v.rows[1].name=="Zed" && v.rows[1].members.size()==4,"installed app grouping");
  render(v,"installed-identity");
  if (auto resources=getenv("SOLUK_RESOURCES_EXE")) {
    auto profile=fs::path(getenv("HOME"))/".nix-profile";
    auto office=fs::canonical(profile/"bin/libreoffice").parent_path()/"soffice.bin";
    auto browser=fs::canonical(profile/"bin/helium").parent_path().parent_path()/"opt/helium/helium";
    check(fs::exists(resources) && fs::exists(office) && fs::exists(browser),"installed executables");
    auto sample=std::make_shared<Snapshot>();
    sample->processes={makeProc(104,fs::canonical(office),"soffice.bin"),makeProc(105,browser,"helium"),
                       makeProc(106,resources,".resources-wrap")};
    std::set<string> dirs;
    for (auto &p:sample->processes)
      if (auto dir=Resolver::packageData(p.exe); !dir.empty()) dirs.insert(dir);
    sample->catalog=std::make_shared<Resolver>(true,dirs);
    sample->catalog->resolve(sample->processes);
    v.windowList={{"libreoffice-writer","Document — LibreOffice Writer"},
      {"chrome-web.whatsapp.com__-Default","WhatsApp"},{"helium","Browser"},{"org.gnome.Resources","Resources"}};
    v.update(sample);
    render(v,"shared");
    auto &res=sample->processes[2];
    check(res.id=="org.gnome.Resources" && fs::exists(res.icon),"uninstalled desktop file and icon");
    check(v.rows.size()==5 && v.rows[0].name=="Windowed apps  ·  3" &&
          std::ranges::none_of(v.rows,[](auto &row){return row.name=="Browser";}),
          "host browser title is not an extra child");
    check(std::ranges::any_of(v.rows,[](auto &row){return row.name=="WhatsApp" && row.nested && row.members.empty();}),
          "browser application");
    check(std::ranges::any_of(v.rows,[](auto &row){return row.name=="LibreOffice Writer" && row.members==vector<int>{0} && row.restricted;}),
          "office module");
  }
}

void resolverTest(View &v,bool installed) {
  Resolver r(installed);
  if (!installed) {
    r.registerApp({"md.obsidian.Obsidian","Obsidian","obsidian"},{"obsidian"});
    r.registerApp({"vesktop","Vesktop","vesktop"},{});
    r.registerApp({"spotify","Spotify","spotify-client"},{});
    r.registerApp({"helium","Helium","helium"},{});
    r.registerApp({"proton-mail","Proton Mail","proton-mail"},{"protonmail-desktop"});
    r.registerApp({"com.heroicgameslauncher.hgl","Heroic Games Launcher","com.heroicgameslauncher.hgl"},{"heroic"});
    r.registerApp({"brave-origin","Brave Origin","brave-origin"},{});
  }
  auto s=std::make_shared<Snapshot>();
  auto &ps=s->processes;
  string e="/nix/store/abc-electron-45.4.1/libexec/electron/.electron-wrapped";
  ps.push_back(makeProc(3101,e,".electron-wrapp"));
  ps[0].args.push_back("/nix/store/xyz-vesktop-1.7.2/opt/Vesktop/resources/app.asar");
  ps[0].cpu=2.1; ps[0].pss=3*MiB; ps[0].net=123;
  ps.push_back(makeProc(3102,e,".electron-wrapp"));
  ps[1].args.push_back("/nix/store/xxx-obsidian-1.15.1/share/obsidian/app.asar");
  ps[1].cpu=1.1;
  ps.push_back(makeProc(3103,e,".electron-wrapp",3101));
  ps[2].args.push_back("--type=renderer");
  ps[2].cpu=.5; ps[2].pss=2*MiB; ps[2].net=321;
  ps.push_back(makeProc(3104,"/nix/store/123-spotify-1.2.95/share/spotify/spotify","spotify"));
  ps[3].cpu=4;
  ps[3].cgroup="0::/user.slice/app-umbriel-1917-24.scope";
  ps.push_back(makeProc(3105,e,".electron-wrapp"));
  ps[4].cgroup="0::/user.slice/app-md.obsidian.Obsidian-123.scope";
  ps.push_back(makeProc(3106,"/nix/store/qw-helium-0.23.3.1/share/helium/chrome","chrome"));
  ps.push_back(makeProc(3107,e,".electron-wrapp"));
  ps[6].args.push_back("/nix/store/123-protonmail-desktop-1.16.1/share/resources/app.asar");
  ps.push_back(makeProc(3108,"/opt/Heroic/heroic","heroic"));
  ps.push_back(makeProc(3109,"/nix/store/d-brave-origin-1.1/libexec/brave","brave"));
  ps.push_back(makeProc(3110,"/bin/sleep","sleep",3102));
  ps.push_back(makeProc(3111,"/bin/chrome_crashpad_handler","chrome_crashpad",1));
  ps.back().cgroup=ps[3].cgroup;
  for (int i=0;i<22;i++) ps.push_back(makeProc(4000+i,"/bin/worker","worker"));
  r.resolve(ps);
  check(ps[0].name=="Vesktop" && ps[1].name=="Obsidian","asar split");
  check(ps[2].id==ps[0].id && ps[4].id==ps[1].id,"parent + scope");
  check(ps[3].name=="Spotify" && ps[3].icon=="spotify-client","spotify");
  check(ps[5].name=="Helium" && ps[6].name=="Proton Mail","packages");
  check(ps[7].id=="com.heroicgameslauncher.hgl" && ps[8].name=="Brave Origin","heroic/brave");
  check(ps[9].id.empty(),"unrelated child");
  check(ps[10].id==ps[3].id && ps[10].instance==ps[3].instance,"orphan in dedicated app scope");
  s->memory=16*1024*MiB; s->model="Test CPU"; s->cpuTemp=49; s->diskTemp=33;
  s->gpu.name="Test GPU"; s->gpu.temperature=44; s->gpu.total=8192*MiB; s->gpu.used=1200*MiB;
  s->cores.resize(16,23); s->sensors={{"k10temp · Tdie",49},{"k10temp · Tctl",59}};
  s->disks.push_back({"nvme0n1",786432,2300,42,1024*1024*MiB});
  auto t=Clock::now();
  for (int j=0;j<68;j++) {
    s->time=t+j*1s;
    s->cpu=17+8*std::sin(j*.7)+j%10;
    s->used=MiB*(5800+j*10);
    s->gpu.usage=9+8*std::sin(j*.4);
    s->read=(j%11)*MiB;
    s->rx=50000*(j%9);
    v.update(std::make_shared<Snapshot>(*s));
  }
  check(v.archive.size()==68,"sample history");
  render(v,"tasks");
  check(v.rows.back().key=="#other","Other processes starts collapsed");
  int otherHeader=int(v.rows.size())-1;
  v.act(Expand,otherHeader);
  v.update(std::make_shared<Snapshot>(*s));
  check(int(v.rows.size())>otherHeader+1,"Other processes stays open after refresh");
  v.go(Details);
  check(v.rows.size()==s->processes.size(),"Details includes all processes");
  v.go(Apps);
  check(int(v.rows.size())>otherHeader+1,"Other processes stays open across tabs");
  v.act(Expand,otherHeader);
  render(v);
  check(v.rows.back().key=="#other","Other processes collapses again");
  check(v.rows[1].name=="Spotify" && v.rows[2].name=="Vesktop","default sort");
  check(v.rows[2].members.size()==2 && v.rows[2].cpu==2.6,"group totals");
  check(v.rows[2].ram==5*MiB && !v.rows[2].estimate && v.rows[2].net==444,"PSS and network totals");
  v.motion(33,TableLayout(v.page,v.h).row(2)+16); v.click(); render(v,"expanded");
  check(v.rows[3].depth==1 && v.rows[3].name=="Vesktop" && v.rows[4].name=="Renderer","expand");
  v.motion(130,TableLayout(v.page,v.h).row(2)+16); v.click(true); render(v,"menu");
  v.h=560; // Short enough for the details to scroll
  check(v.menu,"context menu");
  v.key(KEY_ENTER,"",false); render(v,"info");
  check(v.inspect && v.infoMax>0,"open grouped process details from menu");
  v.key(KEY_DOWN,"",false);
  check(v.infoOffset==1,"scroll process details");
  v.key(KEY_RIGHT,"",false);
  check(v.infoIndex==1 && !v.infoOffset,"scroll resets when changing process");
  v.h=728;
  v.key(KEY_ESC,"",false);
  v.key(KEY_MENU,"",false); v.key(KEY_DELETE,"",false); render(v,"confirm");
  check(v.pending==SIGTERM && v.targets.size()==2,"confirmation");
  v.key(KEY_ESC,"",false);
  v.key(KEY_F,"",true);
  v.key(KEY_O,"o",false); v.key(KEY_B,"b",false);
  check(v.rows.size()==2 && v.rows.back().name=="Obsidian","filter");
  v.key(KEY_DOWN,"",false);
  check(!v.searching && v.query=="ob" && v.selection() && v.selection()->name=="Obsidian","arrow keys enter the results");
  v.key(KEY_ESC,"",false);
  string copied;
  v.copy=[&](string text){copied=std::move(text);};
  v.act(Select,1); v.act(Copy,1);
  check(copied.size() && copied==v.details(1) && copied.find_first_not_of("0123456789 ")==string::npos,"copy PIDs");
  v.key(KEY_C,"",true);
  check(copied.contains("PID: ") && copied.contains("Name: "),"copy process details");
  v.insert("  vesk\nsecond line"); check(v.query=="vesk" && v.searching && v.rows[1].name=="Vesktop","paste one line into the search");
  v.insert(string(300,'a')); check(v.query.size()==128,"limit pasted text");
  v.key(KEY_ESC,"",false);
  v.go(Details); render(v,"details"); v.wheel(200);
  check(v.offset>0,"scroll");
  for (int i=0;i<5;i++) { v.act(Device,i); render(v,"metric"+std::to_string(i)); }
  v.w=800; v.h=560; v.go(Details); render(v,"small");
  check(v.visible>=11,"compact table fits eleven rows at minimum height");
  v.act(Device,0); render(v,"smallcpu");
  v.key(KEY_UP,"",false); check(v.resource()==v.resources().size()-1,"arrow keys wrap around the resource list");
  v.act(Device,1); render(v);
  check(!v.top.empty(),"busiest tasks");
  auto busiest=v.top[0];
  v.expanded.insert("#background");
  v.act(Jump,0);
  check(v.page==Apps && v.selected==busiest && v.selection(),"open a busy task in Processes");
  check(v.expanded.contains("#background"),"opening a task leaves other sections collapsed");
  v.expanded.erase("#background"); v.rebuild();
  auto list=v.resources();
  v.act(Device,int(std::ranges::find(list,string("d:nvme0n1"),&Resource::key)-list.begin())); render(v,"disk");
  check(v.device=="d:nvme0n1" && v.metric==3,"individual disk");
  v.go(Apps);
  render(v);
  auto column=[&](Action action,int id) {
    for (auto h:v.hits) if (h.action==action && h.arg==id) return h;
    std::abort();
  };
  auto edge=column(Resize,3);
  v.motion(edge.x+4,edge.y+12); v.click(); v.motion(edge.x+19,edge.y+12); v.release();
  check(v.widths[3]==125,"resize");
  render(v);
  v.motion(column(Sort,3).x+12,edge.y+12); v.click();
  v.motion(column(Sort,2).x+11,edge.y+12); v.release();
  check(std::ranges::find(v.order,3)<std::ranges::find(v.order,2),"reorder");
  v.canPin=true;
  v.act(Settings); render(v,"settings");
  for (auto cell:{column(Interval,500),column(Column,9),column(Cancel,0)}) {
    if (cell.action==Cancel) v.motion(12,12);
    else v.motion(cell.x+cell.w/2,cell.y+cell.h/2);
    check(v.click()==cell.action,"settings hit geometry");
    render(v);
  }
  check(v.interval==500 && !v.hidden.contains(9),"settings");
  v.act(Select,2); v.key(KEY_MENU,"",false);
  v.key(KEY_DOWN,"",false); v.key(KEY_DOWN,"",false);
  v.key(KEY_ENTER,"",false);
  check(v.page==Performance && v.trendName=="Vesktop","keyboard history");
  v.act(Span,300); render(v,"trend");
  v.go(Apps); v.act(Select,2);
  v.act(Tune,View::priority); render(v,"priority"); v.dismiss();
  v.act(Tune,View::cores); render(v,"affinity"); v.dismiss();
  v.act(Inspect);
  auto prev=v.data;
  s->time+=1s;
  v.update(std::make_shared<Snapshot>(*s));
  check(v.data==prev && v.archive.back().time==s->time,"live sampling while inspecting");
  v.dismiss();
  v.windowList={{"vesktop","Test window",true,(void*)1}};
  v.windowsAvailable=true;
  v.listWindows(); v.rebuild();
  check(v.rows[1].name=="Vesktop","window grouping");
  v.act(Select,1);
  bool activated=false;
  v.handleWindow=[&](Window win,int action){activated=win.active && !action;};
  v.act(WindowAction); check(activated,"window activation");
  s->services={{"test.service","Sample service","active","running",true,true},
               {"sample.service","Second service","failed","failed",false,false}};
  s->startup={{"example.desktop","Example","Enabled","/example",false,true}};
  s->time+=1s;
  v.update(s);
  v.go(Services); v.act(Select,0); render(v,"services");
  check(v.visible==13,
    "service list uses the available height");
  v.act(Select,0);
  Unit wanted;
  v.readLogs=[&](Unit unit){wanted=std::move(unit);};
  auto unit=v.data->services[v.selection()->members[0]].id;
  v.key(KEY_ENTER,"",false); render(v,"logs-loading");
  check(v.panel==View::logs && wanted.id==unit && !v.logsReady,"service logs");
  v.showLogs("other.service","stale");
  check(!v.logsReady,"ignore the log of another service");
  string journal;
  for (int i=0;i<90;i++) journal+="Dec 23 01:02:03 test[7]: entry "+std::to_string(i)+(i%9?"":" "+string(400,'x'))+"\n";
  v.showLogs(unit,journal); render(v,"logs");
  check(v.logLines.size()==90 && v.logRows.size()>90 && v.logMax>0 && v.logOffset==v.logMax,"newest log entries first in view");
  v.key(KEY_HOME,"",false); check(!v.logOffset,"scroll the log");
  check(v.details(0)==journal,"copy the log");
  v.key(KEY_ESC,"",false); check(!v.modal() && v.logLines.empty(),"close the log");
  v.act(RunUnit,2); render(v,"stop"); check(v.pending==112,"service confirmation"); v.dismiss();
  v.act(Filter,1); check(v.rows.size()==1,"service filter");
  v.act(Filter,2); check(v.rows.empty(),"inactive filter excludes failed services");
  v.act(Filter,3); check(v.rows.size()==1 && v.rows[0].name=="Second service","failed service filter");
  v.go(Startup); v.act(Select,0); render(v,"startup");
  check(v.visible>=13,"startup uses the table area");
  v.act(RunUnit,2); check(!v.pending,"startup has no service actions");
  v.act(RunUnit,4); check(v.pending==114,"autostart confirmation"); v.dismiss();
  v.compact=true; v.w=420; v.h=248; render(v,"compact");
}
// Exercise GIO serialisation and the actual owner queries without a session
// daemon, a listening socket, or access to any desktop services.
std::pair<GDBusConnection*,GDBusConnection*> privateBus() {
  int fd[2];
  check(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,fd)==0,"bus socket pair");
  auto connection=[](int fd) {
    auto input=g_unix_input_stream_new(fd,true);
    auto output=g_unix_output_stream_new(dup(fd),true);
    auto stream=g_simple_io_stream_new(input,output);
    auto bus=g_dbus_connection_new_sync(G_IO_STREAM(stream),nullptr,G_DBUS_CONNECTION_FLAGS_NONE,
                                        nullptr,nullptr,nullptr);
    g_object_unref(stream);
    g_object_unref(input);
    g_object_unref(output);
    check(bus,"private bus connection");
    return bus;
  };
  return {connection(fd[0]),connection(fd[1])};
}
void busTest() {
  auto [server,client]=privateBus();
  g_dbus_connection_add_filter(server,[](GDBusConnection *bus,GDBusMessage *msg,gboolean incoming,void*) {
    if (!incoming || g_dbus_message_get_message_type(msg)!=G_DBUS_MESSAGE_TYPE_METHOD_CALL) return msg;
    string method=g_dbus_message_get_member(msg);
    auto reply=g_dbus_message_new_method_reply(msg);
    if (method=="ListNames") {
      const char *names[]={":1.25","org.example.Unknown","org.example.TestOwner",nullptr};
      g_dbus_message_set_body(reply,g_variant_new("(^as)",names));
    } else {
      const char *name;
      g_variant_get(g_dbus_message_get_body(msg),"(&s)",&name);
      check(method=="GetConnectionUnixProcessID" && string(name)=="org.example.TestOwner",
            "ignore private and unknown bus names");
      g_dbus_message_set_body(reply,g_variant_new("(u)",unsigned(getpid())));
    }
    g_dbus_connection_send_message(bus,reply,G_DBUS_SEND_MESSAGE_FLAGS_NONE,nullptr,nullptr);
    g_object_unref(reply);
    g_object_unref(msg);
    return static_cast<GDBusMessage*>(nullptr);
  },nullptr,nullptr);
  Resolver r(false);
  r.registerApp({"org.example.TestOwner","Test owner"},{});
  Process p=makeProc(getpid(),"/bin/test","test");
  check(queryOwners(client,r,{p})[p.key()]==vector<string>{"org.example.TestOwner"},"private D-Bus owner PID");
  g_dbus_connection_close_sync(client,nullptr,nullptr);
  g_object_unref(client);
  g_object_unref(server);
}
// A stand-in for systemd accepts every job and reports the outcome later.
void serviceTest() {
  auto [server,client]=privateBus();
  g_dbus_connection_add_filter(server,[](GDBusConnection *bus,GDBusMessage *msg,gboolean incoming,void*) {
    if (!incoming || g_dbus_message_get_message_type(msg)!=G_DBUS_MESSAGE_TYPE_METHOD_CALL) return msg;
    string method=g_dbus_message_get_member(msg),unit;
    GDBusMessage *reply;
    if (method.ends_with("Unit")) {
      const char *name,*mode;
      g_variant_get(g_dbus_message_get_body(msg),"(&s&s)",&name,&mode);
      unit=name;
    }
    if (unit=="denied.service")
      reply=g_dbus_message_new_method_error_literal(msg,"org.freedesktop.DBus.Error.AccessDenied","Not allowed");
    else reply=g_dbus_message_new_method_reply(msg);
    if (!unit.empty() && unit!="denied.service") g_dbus_message_set_body(reply,g_variant_new("(o)","/job/7"));
    g_dbus_connection_send_message(bus,reply,G_DBUS_SEND_MESSAGE_FLAGS_NONE,nullptr,nullptr);
    if (!unit.empty()) for (auto [job,result]:{std::pair{"/job/6","done"},{"/job/7",unit=="bad.service"?"failed":"done"}})
      g_dbus_connection_emit_signal(bus,nullptr,"/org/freedesktop/systemd1","org.freedesktop.systemd1.Manager",
        "JobRemoved",g_variant_new("(uoss)",7u,job,unit.c_str(),result),nullptr);
    g_object_unref(reply);
    g_object_unref(msg);
    return static_cast<GDBusMessage*>(nullptr);
  },nullptr,nullptr);
  check(runJob(client,"good.service","StartUnit",nullptr)=="good.service started","completed service job");
  check(runJob(client,"bad.service","RestartUnit",nullptr).contains("failed"),"report a failed service job");
  check(runJob(client,"denied.service","StopUnit",nullptr).contains("Not allowed"),"report a denied service request");
  g_dbus_connection_close_sync(client,nullptr,nullptr);
  g_object_unref(client);
  g_object_unref(server);
}
void trafficTest() {
  int listener=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0),out=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0);
  sockaddr_in address{};
  address.sin_family=AF_INET;
  address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
  socklen_t size=sizeof address;
  check(!bind(listener,(sockaddr*)&address,size) && !listen(listener,1) &&
        !getsockname(listener,(sockaddr*)&address,&size) && !connect(out,(sockaddr*)&address,size),"loopback connection");
  int in=accept(listener,nullptr,nullptr);
  Process self;
  check(parseStat(readFile("/proc/self/stat"),self),"own stat");
  self.pid=getpid(); self.uid=getuid();
  Traffic traffic;
  auto sample=[&] {
    vector<Process> ps{self};
    bool available=traffic.sample(ps,1);
    return std::pair{available,ps[0].net};
  };
  auto transfer=[&] {
    char data[4096]{};
    check(write(out,data,sizeof data)==sizeof data && recv(in,data,sizeof data,MSG_WAITALL)==sizeof data,"loopback transfer");
    std::this_thread::sleep_for(60ms); // Allow the acknowledgement to arrive
  };
  if (sample().first) {
    transfer();
    check(sample().second>=4096,"TCP bytes of a known socket");
    check(sample().second==0,"idle TCP socket");
    transfer();
    check(sample().second>=4096,"TCP bytes from the owner cache");
  }
  for (int fd:{listener,out,in}) close(fd);
}
void volumeTest() {
  check(listVolumes("1 2 0:5 / /proc rw - proc proc rw\n3 4 9:9 / /x rw - ext4 /dev/missing rw\nbroken").empty(),"ignore virtual and missing devices");
  for (auto &volume:listVolumes(readFile("/proc/self/mountinfo",1024*1024)))
    check(volume.path.starts_with('/') && !volume.disk.empty() && volume.used<=volume.size && volume.available<=volume.size,"volumes");
}
void textTest() {
  check(fold("İndirici").contains(fold("indir")) && fold("ISI Ölçer").contains(fold("ısı")) &&
        fold("istanbul")==fold("İSTANBUL"),"search ignores the dot of I");
  check(lower("I")!=lower("ı"),"identifiers stay strict");
  auto link=std::filesystem::path(getenv("XDG_CONFIG_HOME"))/"exe";
  std::filesystem::create_symlink("/missing/app (deleted)",link);
  check(executablePath(link)=="/missing/app","replaced executable keeps its path");
  std::filesystem::remove(link);
  std::filesystem::create_symlink("/proc/self/exe",link);
  check(executablePath(link)=="/proc/self/exe","ordinary executable path");
  std::filesystem::remove(link);
  // Turkish Q types a comma with the backslash key and ö with the comma key.
  check(shortcutKey(KEY_BACKSLASH,XKB_KEY_comma)==KEY_COMMA &&
        shortcutKey(KEY_COMMA,XKB_KEY_odiaeresis)==KEY_RESERVED,"shortcuts follow the layout");
  check(shortcutKey(KEY_F,XKB_KEY_Cyrillic_a)==KEY_F && shortcutKey(KEY_1,XKB_KEY_ampersand)==KEY_1,
        "shortcuts keep positions without Latin letters");
  check(navigationKey(KEY_CAPSLOCK,XKB_KEY_Escape)==KEY_ESC && navigationKey(KEY_ESC,XKB_KEY_Caps_Lock)==KEY_RESERVED &&
        navigationKey(KEY_KP8,XKB_KEY_KP_Up)==KEY_UP && navigationKey(KEY_KP8,XKB_KEY_KP_8)==KEY_KP8 &&
        navigationKey(KEY_UP,XKB_KEY_NoSymbol)==KEY_UP && navigationKey(KEY_A,XKB_KEY_a)==KEY_A,"navigation follows the layout");
  string joined="/opt/browser --type=utility --utility-sub-type=network.mojom.NetworkService --lang=en";
  joined+='\0';
  check(commandLine(joined)==vector<string>{"/opt/browser","--type=utility",
    "--utility-sub-type=network.mojom.NetworkService","--lang=en"},"split a joined Chromium command line");
  check(commandLine(string("a b\0--type=x\0",13))==vector<string>{"a b","--type=x"},"keep ordinary arguments");
  check(unitLabel("app-gnome\\x2dkeyring@autostart.service")=="app-gnome-keyring@autostart" &&
    unitLabel("a\\x2")=="a\\x2","readable unit names");
  auto s=std::make_shared<Snapshot>();
  s->time=Clock::now();
  for (auto name:{"Zed","İndirici","alacritty","btop"}) {
    s->processes.push_back(makeProc(6000+int(s->processes.size()),"/bin/x",name));
    s->processes.back().name=name;
  }
  s->services={{"b.service","First","active","",true,true},{"A.service","Second","failed","",false,false}};
  View v;
  v.sort=0; v.desc=false;
  v.go(Details);
  v.update(s);
  vector<string> names;
  for (auto &row:v.rows) names.push_back(row.name);
  check(names==vector<string>{"alacritty","btop","İndirici","Zed"},"name order ignores case");
  v.act(Select,0); v.act(Inspect);
  for (int i=1;i<=3;i++) {
    auto next=std::make_shared<Snapshot>(*s);
    next->time+=i*1s;
    v.update(next);
  }
  check(v.data==s && v.archive.size()==4,"history continues while a dialog is open");
  render(v);
  v.dismiss();
  v.go(Services);
  check(v.rows[0].key=="u:A.service","service order ignores case");
  v.act(UnitSort,1);
  check(v.rows[0].key=="s:b.service","sort services by status");
  v.act(UnitSort,1);
  check(v.rows[0].key=="u:A.service","reverse service order");
  bool requested=false;
  v.runUnit=[&](Unit unit,int op){requested=unit.id=="A.service" && op==1;};
  v.act(Select,0); v.act(RunUnit,1); v.act(Confirm);
  check(requested && !v.modal(),"service request leaves the interface free");
  for (int width:{420,640,757,758,800}) { v.w=width; render(v,"narrow"+std::to_string(width)); }
}
void configTest() {
  namespace fs=std::filesystem;
  auto dir=fs::path(getenv("XDG_CONFIG_HOME"));
  fs::create_directories(dir/"autostart");
  auto file=dir/"autostart/example.desktop";
  std::ofstream(file)<<"[Desktop Entry]\nName=Example\nName[tr]=Örnek\nType=Application\nExec=example\n";
  auto entries=listStartup();
  check(entries.size()==1 && entries.front().enabled,"startup load");
  std::ofstream(file,std::ios::app)<<"# edited during confirmation\n";
  auto changed=readFile(file);
  check(changeUnit(entries[0],4).contains("changed") && readFile(file)==changed,"preserve concurrent edits");
  auto permissions=fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec;
  fs::permissions(file,permissions);
  entries=listStartup();
  changeUnit(entries[0],4);
  check(!listStartup().front().enabled,"startup disable");
  changeUnit(listStartup().front(),4);
  check(listStartup().front().enabled,"startup enable");
  check(fs::status(file).permissions()==permissions,"preserve private startup file mode");
  check(readFile(file).contains("Name[tr]=Örnek") && readFile(file).contains("# edited"),"preserve translations and comments");
  auto shared=fs::path(getenv("XDG_CONFIG_DIRS"))/"autostart";
  fs::create_directories(shared);
  auto system=shared/"example.desktop";
  fs::rename(file,system);
  auto original=readFile(system);
  entries=listStartup();
  check(entries.size()==1 && entries[0].system,"system startup source");
  fs::create_symlink(system,file);
  check(changeUnit(entries[0],4).contains("symlink") && readFile(system)==original,"protect local symlink");
  fs::remove(file);
  changeUnit(entries[0],4);
  auto local=listStartup();
  check(local.size()==1 && !local[0].system && !local[0].enabled && readFile(system)==original,"local startup override");
  check(changeUnit(entries[0],4).contains("changed"),"never overwrite a new local entry");
  View old,now;
  old.interval=5000; old.normalW=1280; old.hidden.clear();
  old.sort=1;
  check(now.nativeControls,"native window controls by default");
  old.nativeControls=false;
  old.preferences(true); now.preferences(false);
  check(now.interval==5000 && now.w==1280 && now.hidden.empty() && !now.nativeControls && now.sort==0,"preferences roundtrip");
}
void refreshTest() {
  auto s=std::make_shared<Snapshot>();
  auto p=makeProc(900001,"/bin/example","example");
  p.name="Example"; p.id="org.example.App";
  s->processes={p};
  s->cores={25,47}; s->cpuIds={0,5};
  s->disks={{"disk1"}};
  View v;
  v.update(s);
  v.act(Select,1);
  v.act(Tune,View::cores);
  render(v);
  auto core=[&](int n){return std::ranges::any_of(v.hits,[&](auto &h){return h.action==Core && h.arg==n;});};
  check(core(0) && core(5) && !core(1),"use kernel CPU numbers with offline CPUs");
  v.dismiss();
  auto next=std::make_shared<Snapshot>(*s);
  next->processes[0].cpu=11;
  v.update(next);
  check(v.selection(),"keep selection across metric changes");
  v.key(KEY_F5,"",false);
  check(v.refreshRequest==1,"F5 requests a fresh sample");
  auto replacement=std::make_shared<Snapshot>(*next);
  replacement->revision=1;
  replacement->processes[0].start++;
  v.update(replacement);
  check(v.data==replacement && !v.selection() && !v.refreshing,"PID reuse clears selection on manual refresh");
  v.key(KEY_DELETE,"",false);
  check(!v.pending,"no action after process replacement");
  auto list=v.resources();
  v.act(Device,int(std::ranges::find(list,3,&Resource::metric)-list.begin()));
  check(v.page==Performance && !v.device.empty(),"open a disk");
  auto unplugged=std::make_shared<Snapshot>(*replacement);
  unplugged->disks.clear();
  unplugged->processes[0].uid=getuid()+1;
  v.update(unplugged);
  check(v.device.empty() && v.metric==3,"fall back to disk totals on disconnect");
  v.go(Apps);
  v.act(Select,1);
  check(v.selection() && std::ranges::none_of(v.actions(),[](auto &a){
    return a.second.first==Signal || a.second.first==Tune;
  }),"no process controls for a different user");
  v.act(Column,2);
  check(v.sort==0 && !v.desc,"hiding the sort column restores name order");
}
int main() {
  auto root=getenv("SOLUK_CONFIG_TEST");
  string pattern=(std::filesystem::path(root?root:"build")/"test-profile-XXXXXX").string();
  check(mkdtemp(pattern.data()),"fresh test profile");
  auto path=std::filesystem::absolute(pattern);
  setenv("XDG_CONFIG_HOME",(path/"home").c_str(),1);
  setenv("XDG_CONFIG_DIRS",(path/"system").c_str(),1);
  configTest();
  refreshTest();
  Process p;
  check(parseStat("12 (odd ) name) S 34 1 1 0 -1 1 1 1 1 1 8 9 0 0 20 -3 7 0 911 888 3",p)
       && p.parent==34 && p.ticks==17 && p.start==911 && p.nice==-3 && p.threads==7,"stat");
  signalTest();
  busTest();
  serviceTest();
  trafficTest();
  textTest();
  volumeTest();
  catalogTest();
  profileTest();
  if (getenv("SOLUK_NIX_TEST")) installedPackageTest();
  View v;
  resolverTest(v,getenv("SOLUK_DESKTOP_TEST")!=nullptr);
  Monitor mon;
  auto initial=mon.sample();
  View fresh;
  fresh.update(std::make_shared<Snapshot>(initial));
  check(!initial.baseline && fresh.archive.empty() && !fresh.data->processes.empty(),"history skips the first sample");
  std::this_thread::sleep_for(150ms);
  auto live=std::make_shared<Snapshot>(mon.sample(0,1));
  check(live->revision==1 && live->catalog!=initial.catalog && live->cpuIds.size()==live->cores.size(),
    "manual catalog refresh and per-core IDs");
  check(live->memory && !live->cores.empty() && live->cpu>=0 && live->cpu<=100,"system");
  check(std::ranges::any_of(live->processes,[](auto &p){return p.pid==getpid();}),"live process");
  View real;
  real.update(live);
  render(real,"live");
  auto shown=[&](Action action){return std::ranges::any_of(real.hits,[&](auto &h){return h.action==action;});};
  check(shown(Settings) && !shown(Close) && !shown(Minimize) && !shown(Maximize),"window buttons hidden by default");
  real.act(NativeControls); render(real,"buttons");
  check(shown(Settings) && shown(Close) && shown(Minimize) && shown(Maximize),"optional window buttons");
  real.go(Performance); render(real,"cpu");
  check(std::ranges::any_of(live->processes,[](auto &p){return p.pid==getpid() && p.pss>0;}),"proportional memory");
  std::filesystem::remove_all(path);
  std::cout<<"OK · "<<live->cores.size()<<" CPUs · "<<temp(live->cpuTemp)<<" · "
    <<bytes(live->memory)<<" · "<<live->disks.size()<<" disks · "<<live->gpu.name<<"\n";
}
