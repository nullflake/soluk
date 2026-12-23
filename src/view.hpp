#pragma once
#include "model.hpp"
#include "theme.hpp"
#include <cairo.h>
#include <deque>
#include <set>
#include <functional>

namespace iz {
enum Page { Apps, Performance, Details, Services, Startup };
// Painting, hit testing and Wayland damage tracking share one geometry.
struct TableLayout {
  static constexpr int header=48,footer=35;
  int gap,toolbar,columns,first,stride;
  TableLayout(Page page,int height) :
    gap(height<650?8:10),toolbar(header+gap),columns(toolbar+32+gap),
    first(columns+(page>=Services?32:49)),stride(height<650?30:33) {}
  int row(int index) const { return first+index*stride; }
};
enum Action {
  None, Move, Minimize, Maximize, Close, Tab, Search, Clear, Sort, Select,
  Expand, Inspect, Signal, Confirm, Cancel, Reveal, Scroll, Refresh, Settings, Column, Resize, Interval, Compact, Pin, Shortcut, Span,
  Device, Trend, Tune, Nice, Core, RunUnit, Filter, WindowAction, WindowOnly, UnitSort, NativeControls, System, Jump, Copy, Logs, Theme
};
struct Hit {
  int x{}, y{}, w{}, h{};
  Action action{};
  int arg{};
  bool contains(double px,double py) const { return px>=x && py>=y && px<x+w && py<y+h; }
};
struct Row {
  string key, name, icon;
  vector<int> members;
  int depth{}; // -2 window without a process, -1 section, 0 application or process, 1 child
  double cpu{}, ram{}, io=-1, gpu=-1, vram=-1;
  double net=-1,enc=-1,dec=-1;
  bool paused{},estimate{},protectedTask{};
  string windowKey,reason,collation;
  bool restricted{},expandable{},nested{},active{},actionable{};
  bool last{}; // Closes its branch of the tree
  bool selectable() const { return depth>=0 || actionable; }
  bool operator==(const Row&) const = default;
  void add(int index,const Process &p);
};
// CPU, memory, GPU, disk and network totals, then disk writes and uploads
using Reading=std::array<double,7>;
constexpr Reading unknown{-1,-1,-1,-1,-1,-1,-1};
struct Point { Clock::time_point time; Reading values; };
struct SamplePoint {
  Clock::time_point time;
  std::map<string,Reading> series;
  vector<float> cores;
};
struct Resource { int metric; string key,label,detail; };
// These identify single processes, so grouped rows have nothing to show.
constexpr bool detailsOnly(int column) { return column==1 || column==7 || column==8; }
struct View {
  vector<int> order{1,7,8,2,3,4,9,5,6,10,11};
  std::set<int> hidden{9,10,11};
  std::array<int,12> widths{0,72,98,110,115,90,100,72,70,110,85,85};
  std::deque<SamplePoint> archive;
  Windows windows;
  std::map<string,AppGroup> groups;
  vector<Window> windowList;
  string device,trendName;
  unsigned refreshRequest{};
  bool refreshing=false;
  int interval=1000,span=60,deviceScroll=0,deviceMax=0,deviceVisible=99;
  int dragCol=-1,startWidth{},menuPos{},panel{},nice{},coreOffset{},filter{};
  bool resizing=false,moved=false,compact=false,pinned=false,canPin=false,shortcut=false;
  bool windowsAvailable=false,tip=false,unitDesc=false;
  bool nativeControls=true; // The desktop draws or replaces the window buttons
  int unitSort{};
  static constexpr int followSystem=0, light=1, dark=2;
  int theme=followSystem;
  Palette desktop=darkPalette; // What the system asks for
  const Palette &palette() const { return theme==light?lightPalette:theme==dark?darkPalette:desktop; }
  int normalW=1080,normalH=728;
  double startX{},partialScroll{};
  std::set<int> affinity;
  string pendingWindow;
  Unit chosen;
  Clock::time_point hoverTime;
  vector<std::pair<string,std::pair<Action,int>>> actions() const;
  void release();
  void preferences(bool save);
  void remember(const Snapshot &s);
  void listWindows();
  void scroll(double delta);

  const Window *windowFor(const Process&) const;
  const Window *selectedWindow() const;
  std::function<void(Window,int)> handleWindow;
  std::function<void(Action)> platform;
  std::function<void(Unit,int)> runUnit;
  std::function<void()> save;
  std::function<void(string)> copy;
  std::function<void()> paste;
  std::function<void(Unit)> readLogs;
  void insert(const string &text);
  void showLogs(const string &id,const string &text);
  string details(int part) const;
  vector<string> logLines,logRows; // As read, and wrapped to the window
  int logWidth{};
  bool logsReady=false;
  int logOffset{},logMax{},logPage{1};
  bool modal() const { return menu || pending || inspect || panel; }
  static constexpr int priority=100, cores=101, logs=102, unitOp=110;

  int w=1080,h=728;
  Page page=Apps;
  int metric=0, sort=2, offset=0, maxOffset=0, visible=1;
  bool desc=true, searching=false, maximized=false;
  string query, selected, message;
  Clock::time_point until;
  // Section keys mark collapsed sections, while row keys mark expanded rows.
  std::set<string> expanded{"#other"};
  std::shared_ptr<const Snapshot> data=std::make_shared<Snapshot>();
  vector<Row> rows;
  vector<Hit> hits;
  double mx=-1,my=-1;
  bool menu=false, inspect=false, dragging=false;
  int menuX{},menuY{},pending{},infoIndex{},infoOffset{},infoMax{},scrollTop{},scrollHeight{},thumbHeight{},grab{};
  string pendingName;
  vector<Target> targets;
  int instances{};   // Behind the pending action
  bool uncertain{};  // It includes processes matched by indirect evidence
  void update(std::shared_ptr<const Snapshot> s);
  void rebuild();
  vector<Resource> resources() const;
  size_t resource() const;
  vector<string> top; // Row keys behind the busiest tasks on Performance
  int side() const { return w>=1000?248:w>=760?212:172; }
  void go(Page next);
  void notify(string msg);
  void dismiss();
  void wheel(int steps);
  void motion(double x,double y);
  Action click(bool right=false);
  void key(unsigned code,const string &utf8,bool ctrl);
  void act(Action action,int arg=0);
  const Row *selection() const;
  const Process *process() const;
  Hit hit() const;
  void paint(cairo_t *cr);
};
string statusName(char code);
unsigned navigationKey(unsigned code,unsigned symbol);
unsigned shortcutKey(unsigned code,unsigned symbol);
string signalName(int sig);
}
