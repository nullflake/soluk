#include "view.hpp"
#include <algorithm>
#include <cmath>
#include <csignal>
#include <filesystem>
#include <glib.h>
#include <librsvg/rsvg.h>
#include <pango/pangocairo.h>
#include <sched.h>
#include <unistd.h>

namespace iz {
namespace {
using std::to_string;
Palette tone=darkPalette; // Of the view being painted
const int &bg=tone.bg, &card=tone.card, &raised=tone.raised, &line=tone.line,
  &fg=tone.fg, &muted=tone.muted, &dim=tone.dim, &faint=tone.faint, &danger=tone.danger, &accent=tone.accent, &blue=tone.blue,
  &red=tone.red, &green=tone.green;
const auto &colors=tone.colors;
const auto &second=tone.second;
const char *columns[]={"Name","PID","CPU","Memory","Disk","GPU","VRAM","PPID","Nice","TCP","Encode","Decode"};
const string labels[]={"CPU","Memory","GPU","Disk","Network"};
string rate(double val) { return val<0?"—":bytes(val)+"/s"; }
string unit(double val,string suffix) { return val<0?"—":pretty(val,0)+suffix; }
string value(int i,double n) { return i<3?percentage(n):rate(n); }
string keyValue(const string &path,const char *group,const char *key) {
  auto file=g_key_file_new();
  g_key_file_load_from_file(file,path.c_str(),G_KEY_FILE_NONE,nullptr);
  auto val=g_key_file_get_string(file,group,key,nullptr);
  string result=val?val:"";
  g_free(val);
  g_key_file_unref(file);
  return result;
}
struct Icons {
  unsigned revision{};
  vector<string> folders;
  std::map<string,cairo_surface_t*> cache;
  explicit Icons(unsigned current):revision(current) {
    vector<string> roots{string(g_get_home_dir())+"/.icons",string(g_get_user_data_dir())+"/icons"};
    for (auto i=g_get_system_data_dirs();*i;i++) roots.push_back(string(*i)+"/icons");
    auto theme=keyValue(string(g_get_user_config_dir())+"/gtk-3.0/settings.ini","Settings","gtk-icon-theme-name");
    std::set<string> visited;
    auto add=[&](this auto &&self,string name)->void {
      if (name.empty() || !visited.insert(name).second || visited.size()>32) return;
      string inherits;
      for (auto &root:roots) {
        string base=root+"/"+name+"/";
        if (access(base.c_str(),R_OK)) continue;
        if (inherits.empty()) inherits=keyValue(base+"index.theme","Icon Theme","Inherits");
        for (auto size:{"48x48","scalable","32x32","64x64","72x72","96x96","128x128","192x192","256x256",
                        "36x36","24x24","512x512","1024x1024","22x22","16x16"})
          for (auto sub:{string(size)+"/apps/","apps/"+string(size)+"/"})
            if (!access((base+sub).c_str(),R_OK)) folders.push_back(base+sub);
      }
      auto split=g_strsplit(inherits.c_str(),",",-1);
      for (auto t=split; *t; ++t) self(g_strstrip(*t));
      g_strfreev(split);
    };
    add(theme); add("hicolor"); add("Adwaita");
    for (auto i=g_get_system_data_dirs();*i;i++) folders.push_back(string(*i)+"/pixmaps/");
    // Find the own icon next to the build directory or in an unlisted prefix.
    std::error_code ec;
    auto root=std::filesystem::read_symlink("/proc/self/exe",ec).parent_path().parent_path();
    if (!access((root/"soluk.svg").c_str(),R_OK)) folders.push_back(root.string()+"/");
    folders.push_back(root.string()+"/share/icons/hicolor/scalable/apps/");
  }
  ~Icons() {
    for (auto &[k,v]:cache) if (v) cairo_surface_destroy(v);
  }
  cairo_surface_t *load(const string &path) {
    // Some packages install an SVG under a .png name, so trust the content.
    auto head=readFile(path,8);
    if (head.empty()) return nullptr;
    if (!head.starts_with("\x89PNG")) {
      auto handle=rsvg_handle_new_from_file(path.c_str(),nullptr);
      if (!handle) return nullptr;
      auto img=cairo_image_surface_create(CAIRO_FORMAT_ARGB32,64,64);
      auto c=cairo_create(img);
      RsvgRectangle rect{0,0,64,64};
      bool ok=rsvg_handle_render_document(handle,c,&rect,nullptr);
      cairo_destroy(c);
      g_object_unref(handle);
      if (ok) return img;
      cairo_surface_destroy(img);
    } else {
      auto img=cairo_image_surface_create_from_png(path.c_str());
      if (cairo_surface_status(img)==CAIRO_STATUS_SUCCESS) return img;
      cairo_surface_destroy(img);
    }
    return nullptr;
  }
  cairo_surface_t *icon(string name) {
    if (name.empty()) return nullptr;
    if (cache.contains(name)) return cache[name];
    auto &img=cache[name];
    if (name.starts_with('/')) return img=load(name);
    for (auto &folder:folders)
      for (auto suffix:{".svg",".png"})
        if ((img=load(folder+name+suffix))) return img;
    return nullptr;
  }
};
struct Painter {
  View &v;
  cairo_t *c;
  const Snapshot &s;
  int w,h;
  TableLayout tableLayout{v.page,h};
  PangoLayout *layout;
  PangoFontDescription *font;
  PangoAttrList *tabular;
  double zoom=1;
  Painter(View &view,cairo_t *cr):v(view),c(cr),s(*v.data),w(v.w),h(v.h) {
    // Lay text out in device pixels so glyphs stay sharp at fractional scales.
    cairo_matrix_t matrix;
    cairo_get_matrix(c,&matrix);
    zoom=matrix.xx;
    cairo_save(c);
    cairo_identity_matrix(c);
    layout=pango_cairo_create_layout(c);
    cairo_restore(c);
    font=pango_font_description_from_string("Inter");
    pango_layout_set_ellipsize(layout,PANGO_ELLIPSIZE_END);
    pango_layout_set_single_paragraph_mode(layout,true);
    tabular=pango_attr_list_new();
    pango_attr_list_insert(tabular,pango_attr_font_features_new("tnum=1"));
    cairo_set_line_cap(c,CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(c,CAIRO_LINE_JOIN_ROUND);
  }
  ~Painter() { g_object_unref(layout); pango_attr_list_unref(tabular); pango_font_description_free(font); }
  void ink(int color,double a=1) {
    cairo_set_source_rgba(c,(color>>16&255)/255.,(color>>8&255)/255.,(color&255)/255.,a);
  }
  void rect(double x,double y,double width,double height,int col,double r=0,double a=1) {
    if (width<=0 || height<=0) return;
    outline(x,y,width,height,r);
    ink(col,a); cairo_fill(c);
  }
  void outline(double x,double y,double width,double height,double r) {
    r=std::min({r,width/2,height/2});
    if (r>0) {
      cairo_new_sub_path(c);
      cairo_arc(c,x+width-r,y+r,r,-M_PI/2,0);
      cairo_arc(c,x+width-r,y+height-r,r,0,M_PI/2);
      cairo_arc(c,x+r,y+height-r,r,M_PI/2,M_PI);
      cairo_arc(c,x+r,y+r,r,M_PI,1.5*M_PI);
    } else cairo_rectangle(c,x,y,width,height);
  }
  void path(std::initializer_list<std::pair<double,double>> points,int col,double width=1.6) {
    for (auto [x,y]:points) cairo_line_to(c,x,y);
    ink(col); cairo_set_line_width(c,width); cairo_stroke(c);
  }
  void content(const string &label) {
    auto safe=clean(label);
    // Fixed-width figures also widen hyphens and dots, so only values use them.
    auto figures=safe.starts_with("≈")?safe.substr(3):safe;
    bool number=!figures.empty() && (g_ascii_isdigit(figures[0]) || figures[0]=='-');
    pango_layout_set_attributes(layout,number?tabular:nullptr);
    pango_layout_set_text(layout,safe.c_str(),-1);
  }
  void text(int x,int y,int width,const string &label,int size=14,int col=fg,int weight=450,int align=0) {
    if (width<=0 || label.empty()) return;
    double x0,y0,x1,y1;
    cairo_clip_extents(c,&x0,&y0,&x1,&y1);
    if (x+width<x0 || x>x1 || y+size<y0 || y-size>y1) return;
    pango_font_description_set_absolute_size(font,size*zoom*PANGO_SCALE);
    pango_font_description_set_weight(font,PangoWeight(weight));
    pango_layout_set_font_description(layout,font);
    content(label);
    pango_layout_set_width(layout,int(width*zoom)*PANGO_SCALE);
    pango_layout_set_alignment(layout,PangoAlignment(align));
    int height=0;
    pango_layout_get_pixel_size(layout,nullptr,&height);
    double left=x,middle=y;
    cairo_user_to_device(c,&left,&middle);
    cairo_save(c);
    cairo_identity_matrix(c);
    cairo_move_to(c,std::round(left),std::round(middle-height/2.));
    ink(col); pango_cairo_show_layout(c,layout); cairo_new_path(c);
    cairo_restore(c);
  }
  int measure(const string &label,int size,int weight) {
    pango_font_description_set_absolute_size(font,size*zoom*PANGO_SCALE);
    pango_font_description_set_weight(font,PangoWeight(weight));
    pango_layout_set_font_description(layout,font);
    content(label);
    pango_layout_set_width(layout,-1);
    int width=0;
    pango_layout_get_pixel_size(layout,&width,nullptr);
    return int(std::ceil(width/zoom));
  }
  bool hit(int x,int y,int width,int height,Action a,int arg=0) {
    v.hits.push_back({x,y,width,height,a,arg});
    return v.hits.back().contains(v.mx,v.my);
  }
  // Unavailable actions keep their place so the toolbar never jumps.
  void disabled(int x,int y,int width,const string &name) {
    rect(x,y,width,32,card,7);
    text(x+4,y+16,width-8,name,13,faint,520,1);
  }
  void segments(int x,int y,int each,const vector<string> &names,Action a,const vector<int> &args,int current) {
    rect(x,y,each*int(names.size()),32,line,7,.55);
    for (int i=0;i<int(names.size());i++) {
      int left=x+i*each;
      bool on=args[i]==current,over=hit(left,y,each,32,a,args[i]);
      if (on || over) rect(left+2,y+2,each-4,28,on?blue:raised,6);
      text(left,y+16,each,names[i],13,on?accent:muted,540,1);
    }
  }
  void button(int x,int y,int width,string name,Action a,int arg=0,int color=fg,int fill=raised) {
    bool hover=hit(x,y,width,32,a,arg);
    int lit=fill==accent?tone.bright:fill==danger?tone.alarm:line;
    rect(x,y,width,32,hover?lit:fill,7);
    text(x+4,y+16,width-8,name,13,color,fill==accent?620:550,1);
  }
  void branch(double x,int y,int height,bool last) {
    double middle=y+height/2+.5;
    path({{x,double(y)},{x,last?middle:double(y+height)}},faint,1);
    path({{x,middle},{x+8,middle}},faint,1);
  }
  void chevron(double x,double y,bool open,int color=muted) {
    if (open) path({{x-4,y-2},{x,y+2},{x+4,y-2}},color);
    else path({{x-2,y-4},{x+2,y},{x-2,y+4}},color);
  }
  void icon(const string &key,int x,int y,const string &label) {
    static std::unique_ptr<Icons> icons;
    if (!icons || icons->revision!=s.revision) icons=std::make_unique<Icons>(s.revision);
    if (auto img=icons->icon(key)) {
      cairo_save(c);
      cairo_translate(c,x,y);
      cairo_scale(c,22./cairo_image_surface_get_width(img),22./cairo_image_surface_get_height(img));
      cairo_set_source_surface(c,img,0,0);
      cairo_paint(c); cairo_restore(c);
    } else if (!label.empty()) {
      auto color=colors[g_str_hash(label.c_str())%std::size(colors)];
      char initial[7]{};
      g_unichar_to_utf8(g_unichar_toupper(g_utf8_get_char(clean(label).c_str())),initial);
      rect(x+1,y+1,20,20,color,6,.18);
      text(x+1,y+11,20,initial,13,color,650,1);
    } else {
      rect(x+1,y+2,20,18,line,4); rect(x+4,y+6,14,10,card,2);
      path({{x+7.,y+9.},{x+9.,y+11.},{x+7.,y+13.}},muted,1.3);
      rect(x+11,y+12,4,1,muted);
    }
  }
  // Window buttons with the thin glyphs of KDE's Breeze. The pointer only
  // brings up a quiet circle, the same for all of them.
  void control(double x,double y,Action action,bool hover) {
    if (hover) rect(x-12,y-12,24,24,line,12);
    int color=hover?fg:muted;
    if (action==Close) {
      path({{x-4.5,y-4.5},{x+4.5,y+4.5}},color,1.5);
      path({{x-4.5,y+4.5},{x+4.5,y-4.5}},color,1.5);
    } else if (action==Minimize) path({{x-5.5,y-2.5},{x,y+3},{x+5.5,y-2.5}},color,1.5);
    else if (v.maximized) path({{x,y-5.5},{x+5.5,y},{x,y+5.5},{x-5.5,y},{x,y-5.5}},color,1.5);
    else path({{x-5.5,y+2.5},{x,y-3},{x+5.5,y+2.5}},color,1.5);
  }
  void header() {
    rect(0,0,w,tableLayout.header,card);
    hit(0,0,w,tableLayout.header,Move);
    rect(0,47,w,1,line);
    // Tabs start at the content margin. Narrow tiles shrink them before the buttons.
    constexpr int widest=122+103+3*87+5*2;
    int controls=v.nativeControls?62:158,x=9;
    bool narrow=w-controls-x<widest;
    double fit=std::min(1.,double(w-controls-x)/widest);
    int i=0;
    for (auto name:{"Processes","Performance","Details","Services","Startup"}) {
      int width=int((i==1?122:i==0?103:87)*fit);
      bool hover=hit(x,5,width,42,Tab,i);
      if (hover) rect(x,7,width,34,raised,7);
      if (i==v.page) rect(x+9,45,width-18,3,accent,1.5);
      text(x,24,width,name,narrow?13:14,i==v.page?accent:muted,i==v.page?630:510,1);
      ++i; x+=width+2;
    }
    int left=v.nativeControls?w-54:w-150;
    if (hit(left,7,36,34,Settings)) rect(left,7,36,34,line,7);
    for (int d:{-5,5}) {
      double cx=left+18,cy=24+d*.8;
      path({{cx-7,cy},{cx+7,cy}},fg);
      rect(cx+(d<0?1:-5),cy-2.5,5,5,fg,2.5);
    }
    if (v.nativeControls) return;
    rect(w-107,13,1,22,line);
    // The last target reaches the corner, where the pointer stops by itself.
    for (int j=0;j<3;j++)
      control(w-83+30*j,24,Action(Minimize+j),hit(w-98+30*j,0,j==2?38:30,47,Action(Minimize+j)));
  }
  std::deque<Point> series;
  void prepare(const string &key,int seconds) {
    series.clear();
    for (auto &p:v.archive) {
      // Samples keep arriving while a dialog holds the displayed snapshot.
      if (p.time>s.time || s.time-p.time>std::chrono::seconds(seconds)) continue;
      if (auto it=p.series.find(key);it!=p.series.end()) series.push_back({p.time,it->second});
      else series.push_back({p.time,unknown});
    }
  }
  // The large disk and network graphs draw both directions on one scale.
  bool split(int i) const {
    return i>=3 && std::ranges::any_of(series,[&](auto &p){return p.values[i+2]>=0;});
  }
  static double part(const Point &p,int i,int which) {
    double all=p.values[i];
    return !which || all<0?all:which==2?p.values[i+2]:std::max(0.,all-p.values[i+2]);
  }
  double peak(int i,bool big=true) const {
    if (i<3) {
      // Thumbnails show the shape of light loads. The large graph keeps 0-100%.
      double top=25;
      if (!big) for (auto &point:series) top=std::max(top,point.values[i]*1.25);
      return big?100:std::min(100.,top);
    }
    double m=1024;
    bool both=big && split(i);
    for (auto &point:series) m=std::max(m,both?std::max(part(point,i,1),part(point,i,2)):point.values[i]);
    return std::exp2(std::ceil(std::log2(m)));
  }
  void graph(int i,double x,double y,double width,double height,bool big,int which=0) {
    int color=which==2?second[i-3]:colors[i];
    double max=peak(i,big);
    bool active=false;
    double start=0,last=0;
    cairo_save(c);
    cairo_rectangle(c,x,y-1,width+1,height+2);
    cairo_clip(c);
    auto finish=[&] {
      if (!active) return;
      ink(color); cairo_set_line_width(c,big?2:1.6); cairo_stroke_preserve(c);
      cairo_line_to(c,last,y+height);
      cairo_line_to(c,start,y+height);
      auto pat=cairo_pattern_create_linear(0,y,0,y+height);
      for (int j=0;j<2;j++)
        cairo_pattern_add_color_stop_rgba(pat,j,(color>>16)/255.,(color>>8&255)/255.,(color&255)/255.,j?.025:which?.18:.32);
      cairo_set_source(c,pat); cairo_fill(c); cairo_pattern_destroy(pat);
      active=false;
    };
    for (auto &p:series) {
      if (p.values[i]<0) { finish(); continue; }
      double age=std::chrono::duration<double>(s.time-p.time).count();
      double xx=x+width*(1-age/(big?v.span:60)), yy=y+height*(1-part(p,i,which)/max);
      if (!active) { start=xx; active=true; cairo_move_to(c,xx,yy); }
      last=xx;
      cairo_line_to(c,xx,yy);
    }
    finish();
    cairo_restore(c);
  }
  void scrollbar(int top,int height,int count,int stride) {
    v.visible=std::max(1,height/stride);
    v.maxOffset=std::max(0,count-v.visible);
    v.offset=std::clamp(v.offset,0,v.maxOffset);
    if (!v.maxOffset) return;
    v.scrollTop=top; v.scrollHeight=height;
    v.thumbHeight=std::max(25,height*v.visible/count);
    int y=top+(height-v.thumbHeight)*v.offset/v.maxOffset;
    hit(w-15,top,13,height,Scroll);
    bool hover=hit(w-15,y,13,v.thumbHeight,Scroll);
    rect(w-11,y,5,v.thumbHeight,hover||v.dragging?muted:line,3);
  }
  void table();
  void performance();
  void dialogs();
  void menuIcon(int x,int y,Action a,int arg,int color);
  void settings();
  void journal();
  void units(int filters);
  bool tight() const { return w<(v.page==Services?900:760); }
  int filterWidth() const { return tight()?107:v.page==Services?296:222; }
  // The footer message is dimmed behind a dialog, so its button confirms too.
  bool copied() const { return v.message.starts_with("Copied") && Clock::now()<v.until; }
  bool loading() const { return v.page>=Services && s.listed!=v.page; }
  int tableWidth() const { return w-36; } // The scroll bar sits in the margin
  void tooltip();
  void draw() {
    v.hits.clear();
    rect(0,0,w,h,bg);
    prepare("",60);
    if (v.compact) {
      hit(0,0,w,h,Move);
      text(15,20,w-200,"Soluk",13,fg,570);
      if (v.canPin) button(w-(v.nativeControls && !v.pinned?142:178),4,74,v.pinned?"Unpin":"Pin",Pin);
      bool close=!v.nativeControls || v.pinned;
      button(w-(close?99:63),4,55,"Open",Compact);
      if (close) control(w-23,20,Close,hit(w-40,0,40,40,Close));
      for (int i=0;i<5;i++) {
        int y=43+i*(h-46)/5,hh=(h-46)/5-3;
        rect(8,y,w-16,hh,card,6);
        const double heat[]={s.cpuTemp,-1,s.gpu.temperature,s.diskTemp,-1};
        cairo_save(c);
        outline(8,y,w-16,hh,6);
        cairo_clip(c);
        graph(i,w*.55,y+4,w*.45-8,hh-4,false);
        cairo_restore(c);
        text(18,y+hh/2,66,labels[i],13,muted,540);
        text(84,y+hh/2,96,value(i,s.metrics()[i]),14,colors[i],610);
        if (heat[i]>=0) text(180,y+hh/2,int(w*.55)-184,temp(heat[i]),12,dim);
      }
      return;
    }
    header();
    if (v.page==Performance) performance(); else table();
    rect(0,h-tableLayout.footer,w,1,line);
    auto count=v.page>=Services?v.rows.size():s.processes.size();
    string noun=v.page==Services?"service":v.page==Startup?"entry":"process";
    if (count!=1) noun=v.page==Services?"services":v.page==Startup?"entries":"processes";
    text(20,h-18,253,s.time==Clock::time_point{}?"Sampling…":loading()?"Loading…":to_string(count)+" "+noun+
      (v.page==Services && !s.serviceError.empty() && !s.services.empty()?"  ·  Some could not be listed":""),12,muted);
    if (Clock::now()<v.until) text(280,h-18,w-300,v.message,12,accent,480,2);
    if (v.panel==1) settings();
    else if (v.panel==View::logs) journal();
    else dialogs();
    if (v.tip && !v.modal()) tooltip();
  }
};
#include "panels.inc"
void Painter::table() {
  auto &layout=tableLayout;
  int bar=layout.toolbar,mid=bar+16;
  int searchW=std::clamp(w-36-(v.page>=Services?filterWidth()+(v.page==Services?340:232):260),160,360);
  hit(18,bar,searchW,32,Search);
  rect(18,bar,searchW,32,v.searching?accent:line,7);
  rect(19,bar+1,searchW-2,30,card,6);
  cairo_arc(c,35,mid-1,5.5,0,2*M_PI); ink(muted); cairo_set_line_width(c,1.6); cairo_stroke(c);
  path({{39,mid+3.},{44,mid+8.}},muted);
  text(54,mid,searchW-72,v.query.empty()&&!v.searching?(v.page==Services?"Search services":v.page==Startup?"Search startup apps":"Search by name, user or PID"):v.query+(v.searching?"│":""),
       13,v.query.empty()?muted:fg);
  if (!v.query.empty()) {
    hit(searchW-14,bar,32,32,Clear); text(searchW-14,mid,32,"×",19,muted,500,1);
  } else if (!v.searching && searchW>=290) text(searchW-47,mid,53,"Ctrl+F",12,dim,450,2);
  if (v.page>=Services) { units(28+searchW); return; }
  int wide=tableWidth();
  auto selected=v.selection();
  auto win=v.selectedWindow();
  bool tasks=selected && !selected->members.empty(),window=win && win->handle;
  if (tasks) button(w-258,bar,100,"Info",Inspect);
  else if (window) button(w-258,bar,100,"Switch",WindowAction);
  else disabled(w-258,bar,100,"Info");
  if (tasks && !selected->protectedTask) button(w-149,bar,131,"End task",Signal,SIGTERM,red,danger);
  else if (window) button(w-149,bar,131,"Close window",WindowAction,1,red,danger);
  else if (selected && selected->expandable)
    button(w-149,bar,131,v.expanded.contains(selected->key)?"Collapse":"Expand",Expand,int(selected-v.rows.data()));
  else disabled(w-149,bar,131,"End task");
  struct Column { int id,width; const char *name; };
  vector<Column> cols;
  int sum=0;
  for (int id:v.order) {
    if (v.hidden.contains(id) || (v.page!=Details && detailsOnly(id))) continue;
    cols.push_back({id,v.widths[id],columns[id]});
    sum+=v.widths[id];
  }
  // Shortened numbers mislead, so the ID columns keep their width.
  int fixed=0;
  for (auto &col:cols) if (col.id==1 || col.id==7) fixed+=col.width;
  double scale=std::clamp(double(w-215-fixed)/std::max(1,sum-fixed),0.,1.);
  int first=wide;
  for (auto &col:cols) { if (col.id!=1 && col.id!=7) col.width=int(col.width*scale); first-=col.width; }
  cols.insert(cols.begin(),{0,first,v.page==Apps?"Name":"Process name"});
  int x=18;
  int head=layout.columns;
  // System totals head the columns whose rows add up to them.
  auto total=[&](int id)->std::pair<string,double> {
    auto &g=s.gpu;
    switch (id) {
      case 2: return {percentage(s.cpu),s.cpu};
      case 3: return {bytes(s.used),s.memory>0?100*s.used/s.memory:0};
      case 4: return {rate(s.read+s.write),0};
      case 5: return {percentage(g.usage),g.usage};
      case 6: return {bytes(g.used),g.total>0?100*g.used/g.total:0};
      case 10: return {percentage(g.enc),g.enc};
      case 11: return {percentage(g.dec),g.dec};
      default: return {};
    }
  };
  for (auto [id,width,name]:cols) {
    bool active=v.sort==id;
    if (hit(x,head,width,45,Sort,id)) rect(x,head,width,43,raised,6);
    auto [sum,load]=total(id);
    if (sum!="—") text(x+3,head+13,width-12,sum,15,load>=90?red:fg,610,2);
    string mark=active?(v.desc?" ↓":" ↑"):"";
    text(x+(id?3:9),head+32,width-12,name+mark,12,active?accent:muted,560,id?2:0);
    if (id && hit(x+width-5,head,9,45,Resize,id)) rect(x+width-2,head+3,2,38,accent);
    if (v.dragCol==id) rect(x,head+43,width,2,accent);
    x+=width;
  }
  rect(18,head+45,wide,1,line);
  int stride=layout.stride;
  scrollbar(layout.first,h-layout.first-layout.footer-3,int(v.rows.size()),stride);
  if (v.rows.empty()) text(18,(h+layout.first-layout.footer)/2,w-36,s.processes.empty()?"Sampling…":"No results",15,muted,500,1);
  for (int i=v.offset;i<std::min(int(v.rows.size()),v.offset+v.visible);i++) {
    auto &r=v.rows[i];
    int y=layout.row(i-v.offset),cy=y+stride/2;
    if (r.depth==-2) {
      auto it=v.windows.find(r.windowKey);
      bool enabled=it!=v.windows.end() && it->second.handle;
      bool hover=hit(18,y,wide,stride,r.expandable?Expand:enabled?Select:WindowOnly,i);
      if (r.key==v.selected || (enabled && hover)) rect(18,y,wide,stride-1,r.key==v.selected?blue:raised,6);
      int left=r.nested?84:53;
      if (r.expandable) chevron(35,cy,v.expanded.contains(r.key),accent);
      if (r.nested) branch(left-20,y,stride,r.last);
      icon(r.icon,left,cy-11,r.name);
      int meta=std::min(first+26,w-250);
      text(left+32,cy,meta-left-42,r.name,r.nested?13:14,fg,480);
      string title=it!=v.windows.end()?it->second.title:"";
      if (r.expandable) title="Window only · "+r.reason;
      else if (!r.nested) title=title.empty()?"Window only":"Window only · "+title;
      else if (title.empty() || title==r.name) title=r.reason;
      if (r.nested) {
        rect(meta,cy-9,62,18,accent,5,.11);
        text(meta,cy,62,"Window",12,accent,520,1);
        meta+=72;
      }
      text(meta,cy,w-meta-31,title,13,muted);
      continue;
    }
    bool group=r.depth==-1;
    bool hover=hit(18,y,wide,stride,group?Expand:Select,i);
    bool chosen=r.key==v.selected;
    // Preserve hit targets even when Cairo can reuse the last row.
    double x0,y0,x1,y1;
    cairo_clip_extents(c,&x0,&y0,&x1,&y1);
    if (y+stride<y0 || y>y1) {
      if (!group && v.page==Apps && r.expandable) hit(18,y,34,stride,Expand,i);
      continue;
    }
    if (chosen || hover) rect(18,y,wide,stride-1,chosen?blue:raised,6);
    if (group) {
      chevron(35,cy,!v.expanded.contains(r.key),dim);
      text(53,cy,w-95,r.name,12,dim,620);
      continue;
    }
    auto &p=s.processes[r.members.front()];
    int left=29;
    if (v.page==Apps) {
      if (r.expandable) {
        hit(18,y,34,stride,Expand,i);
        chevron(35,cy,v.expanded.contains(r.key));
      }
      left=53;
    }
    if (r.depth==1) {
      left+=r.nested?59:31;
      branch(left-20,y,stride,r.last);
    } else { icon(r.icon,left,cy-11,p.id.empty()?"":p.name); left+=32; }
    int end=first+8;
    if (r.paused) { text(end-20,cy,20,"Ⅱ",12,colors[3]); end-=24; }
    if (r.members.size()>1) {
      int tag=std::min(end-32,left+measure(r.name,r.depth==1?13:14,480)+10);
      rect(tag,cy-10,32,20,chosen?card:raised,6);
      text(tag,cy,32,to_string(r.members.size()),12,muted,550,1);
      end=tag-6;
    }
    bool kernel=p.exe.empty() && !p.ram;
    text(left,cy,end-left,r.name,r.depth==1?13:14,kernel?dim:r.depth==1?muted:fg,480);
    if (r.depth==1 && r.members.size()==1) {
      // Several children share a role, so their PID tells them apart.
      int at=left+measure(r.name,13,480)+10;
      if (at+58<end) text(at,cy,58,to_string(p.pid),12,chosen?dim:faint);
    }
    x=18+first;
    for (auto [id,width,name]:cols) {
      if (!id) continue;
      string str;
      double ratio=0;
      switch(id) {
        case 1: str=r.members.size()>1?"":to_string(p.pid); break;
        case 2: str=percentage(r.cpu<.05?0:r.cpu); ratio=r.cpu/25; break;
        case 3: str=kernel?"—":(r.estimate?"≈":"")+bytes(r.ram); ratio=r.ram/std::max(1.,s.memory*.25); break;
        case 4: str=rate(r.io); ratio=r.io/(50*MiB); break;
        case 5: str=percentage(r.gpu); ratio=r.gpu/50; break;
        case 6: str=bytes(r.vram); ratio=s.gpu.total>0?r.vram/s.gpu.total:0; break;
        case 7: str=to_string(p.parent); break;
        case 8: str=to_string(p.nice); break;
        case 9: str=rate(r.net); break;
        case 10: str=percentage(r.enc); break;
        case 11: str=percentage(r.dec); break;
      }
      // Shade only notable use, so busy rows stand out from idle ones.
      if (ratio>=.03 && !chosen) rect(x+1,y+1,width-2,stride-3,tone.heat,3,.05+.33*std::min(1.,ratio));
      bool idle=str=="—" || str=="0%" || str=="0 B/s" || str=="0 B";
      text(x+3,cy,width-12,str,13,idle?(chosen?dim:faint):(id==1||id>=7?muted:fg),450,2);
      x+=width;
    }
    if (!chosen && !hover && !(r.depth==1 && !r.last)) rect(24,y+stride-1,wide-12,1,line,0,.4);
  }
}
void Painter::performance() {
  auto devices=v.resources();
  size_t selected=v.resource();
  bool app=!v.trendName.empty();
  int i=v.metric,color=colors[i],count=int(devices.size());
  auto &g=s.gpu;
  constexpr int top=58;
  int side=v.side(),left=18+side+16,wide=w-18-left,floor=h-tableLayout.footer-10;

  // Resource cards. Each one carries its own recent history.
  int list=top;
  if (app) { button(18,top,side,"‹  Back to system",System); list+=40; }
  int step=std::clamp((floor-list+8)/std::max(1,count),62,92),tall=step-8;
  v.deviceVisible=std::max(1,(floor-list+8)/step);
  v.deviceMax=std::max(0,count-v.deviceVisible);
  v.deviceScroll=std::clamp(v.deviceScroll,0,v.deviceMax);
  for (int k=v.deviceScroll;k<std::min(count,v.deviceVisible+v.deviceScroll);k++) {
    auto &item=devices[k];
    int y=list+(k-v.deviceScroll)*step;
    bool chosen=k==int(selected),roomy=tall>=74 && !item.detail.empty();
    bool hover=hit(18,y,side,tall,Device,k);
    rect(18,y,side,tall,chosen?blue:hover?raised:card,10);
    prepare(item.key,60);
    double now=series.empty()?-1:series.back().values[item.metric];
    int plot=roomy?tall-46:tall-28;
    cairo_save(c);
    outline(18,y,side,tall,10);
    cairo_clip(c);
    bool idle=std::ranges::none_of(series,[&](auto &p){return p.values[item.metric]>0;});
    if (!idle) graph(item.metric,18,y+tall-plot,side,plot,false);
    cairo_restore(c);
    auto val=value(item.metric,now);
    int space=measure(val,15,620)+4;
    text(30,y+17,side-34-space,item.label,14,fg,600);
    text(18+side-12-space,y+17,space,val,15,now>0?colors[item.metric]:chosen?muted:faint,620,2);
    if (roomy) text(30,y+36,side-24,item.detail,12,chosen?muted:dim);
  }
  if (v.deviceMax) {
    int track=floor-list,thumb=std::max(24,track*v.deviceVisible/count);
    rect(18+side+6,list+(track-thumb)*v.deviceScroll/v.deviceMax,4,thumb,line,2);
  }

  // The facts that belong to the selected resource
  vector<std::pair<string,string>> stats,facts;
  string factsTitle,model;
  auto pressure=[&](int n){ stats.emplace_back("Pressure, 10 s",percentage(s.psi[n])); };
  prepare(v.device,v.span);
  if (app) {
    double total=0,highest=-1,n=0;
    for (auto &p:series) if (p.values[i]>=0) { total+=p.values[i]; highest=std::max(highest,p.values[i]); n++; }
    stats={{"Latest",value(i,series.empty()?-1:series.back().values[i])},{"Average",value(i,n?total/n:-1)},{"Peak",value(i,highest)}};
    model=devices[selected].label;
  } else if (i==0) {
    int time=s.uptime;
    model=s.model;
    stats={{"Usage",percentage(s.cpu)},{"Temperature",temp(s.cpuTemp)},{"Average clock",s.mhz?pretty(s.mhz/1000)+" GHz":"—"},
      {"Uptime",time<86400?to_string(time/3600)+" h "+to_string(time/60%60)+" min":
        to_string(time/86400)+" d "+to_string(time/3600%24)+" h"}};
    pressure(0);
    factsTitle="Sensors";
    for (auto &[name,degrees]:s.sensors) facts.emplace_back(name,temp(degrees));
    facts.insert(facts.end(),s.extraSensors.begin(),s.extraSensors.end());
  } else if (i==1) {
    model=bytes(s.memory);
    stats={{"In use",bytes(s.used)},{"Available",bytes(s.memory-s.used)},{"Swap in use",bytes(s.swapped)}};
    pressure(1);
  } else if (i==2) {
    model=g.name;
    stats={{"Usage",percentage(g.usage)},{"Temperature",temp(g.temperature)},
      {"VRAM",bytes(g.used)+(g.total>0?" / "+bytes(g.total):"")},{"Power",unit(g.watts," W")}};
    factsTitle="Graphics card";
    facts={{"Clock speed",unit(g.clock," MHz")},{"Fan",percentage(g.fan)},{"Encode",percentage(g.enc)},{"Decode",percentage(g.dec)}};
  } else if (i==3) {
    Disk all{"",s.read,s.write,-1,0};
    for (auto &d:s.disks) if (v.device=="d:"+d.name) all=d;
    stats={{"Read",rate(all.read)},{"Write",rate(all.write)}};
    if (all.busy>=0) stats.emplace_back("Active time",percentage(all.busy));
    bool only=std::ranges::count_if(s.disks,[](auto &d){return d.name.starts_with("nvme");})==1;
    if (only && all.name.starts_with("nvme") && s.diskTemp>=0) stats.emplace_back("Temperature",temp(s.diskTemp));
    pressure(2);
    model=devices[selected].detail;
  } else {
    double rx=s.rx,tx=s.tx;
    for (auto &n:s.networks) if (v.device=="n:"+n.name) { rx=n.rx; tx=n.tx; }
    stats={{"Download",rate(rx)},{"Upload",rate(tx)},{"Total",rate(rx+tx)}};
    model=devices[selected].detail;
  }

  // Busiest tasks, grouped like the rows on the Processes page
  struct Entry { string key,name,icon,note; bool known; double amount; };
  vector<Entry> busy;
  if (!app) {
    std::map<string,Row> tasks;
    for (size_t n=0;n<s.processes.size();n++) {
      auto &p=s.processes[n];
      auto key=p.id.empty()?p.key():p.appKey();
      auto [it,added]=tasks.try_emplace(key);
      if (added) { it->second.key=key; it->second.name=p.name; it->second.icon=p.icon; }
      it->second.add(int(n),p);
    }
    for (auto &[key,row]:tasks) {
      double amount=i==0?row.cpu:i==1?row.ram:i==2?row.vram:i==3?row.io:row.net;
      if (amount<=(i==0?.05:0)) continue;
      auto note=i==0?percentage(amount):i<3?bytes(amount):rate(amount);
      if (row.gpu>0 && i==2) note=percentage(row.gpu)+"   "+note;
      busy.push_back({key,row.name,row.icon,note,!s.processes[row.members[0]].id.empty(),amount});
    }
    std::ranges::stable_sort(busy,std::greater{},&Entry::amount);
  }
  string busyTitles[]={"Top CPU usage","Top memory usage","Top VRAM usage",s.disks.size()>1?"Top disk usage, all disks":"Top disk usage",
    s.networks.size()>1?"Top TCP traffic, all networks":"Top TCP traffic"};

  // Everything below the graph is a list of equal rows that can scroll.
  vector<std::function<void(int)>> rows;
  auto heading=[&](int x,int cy,int space,const string &label){ text(x,cy+2,space,label,14,fg,600); };
  if (!app && i==0) {
    int cols=wide>=900?8:4;
    rows.push_back([=,this](int cy){ heading(left,cy,wide,(s.physicalCores?to_string(s.physicalCores)+" cores, ":"")+to_string(s.cores.size())+" threads"); });
    for (size_t n=0;n<s.cores.size();n+=cols) rows.push_back([=,this](int cy) {
      for (int k=0;k<cols && n+k<s.cores.size();k++) {
        int x=left+(wide+6)*k/cols,cell=left+(wide+6)*(k+1)/cols-x-6;
        double load=s.cores[n+k];
        rect(x,cy-13,cell,26,card,6);
        cairo_save(c);
        outline(x,cy-13,cell,26,6);
        cairo_clip(c);
        rect(x,cy-13,cell,26,color,0,.2*load/100);
        // The history runs between the number of the core and its load.
        double start=-1,from=x+34,span=std::max(0,cell-96),last=from+span;
        for (auto p=v.archive.rbegin();p!=v.archive.rend();++p) {
          double age=std::chrono::duration<double>(s.time-p->time).count();
          if (age<0) continue;
          if (age>60 || n+k>=p->cores.size()) break;
          last=from+span*(1-age/60);
          if (start<0) { start=last; cairo_move_to(c,start,cy+13); }
          cairo_line_to(c,last,cy+13-24*p->cores[n+k]/100);
        }
        if (start>=0) { cairo_line_to(c,last,cy+13); ink(color,.3); cairo_fill(c); }
        cairo_restore(c);
        text(x+9,cy,cell/2,to_string(s.cpuId(n+k)),12,dim,520);
        text(x+cell/2-14,cy,cell/2+6,percentage(load),13,load<.5?faint:fg,520,2);
      }
    });
  }
  if (!app && (i==1 || i==3)) {
    auto bar=[&](string label,double all,vector<std::tuple<string,double,double>> parts) {
      rows.push_back([=,this](int cy) {
        heading(left,cy,i==1?110:wide-300,label);
        int x=left+wide;
        for (auto part=parts.rbegin();part!=parts.rend();++part) {
          auto &[name,size,alpha]=*part;
          auto note=name+"  "+bytes(size);
          int space=measure(note,12,480)+6;
          x-=space;
          text(x,cy+2,space,note,12,muted,480);
          x-=14;
          rect(x,cy-2,8,8,alpha?color:line,4,alpha?alpha:1);
          x-=14;
        }
      });
      rows.push_back([=,this](int cy) {
        cairo_save(c);
        outline(left,cy-8,wide,14,5);
        cairo_clip(c);
        rect(left,cy-8,wide,14,line);
        double x=left;
        bool full=i==3 && std::get<1>(parts[0])>.9*all;
        for (auto &[name,size,alpha]:parts) {
          double part=wide*std::max(0.,size)/all;
          if (alpha) rect(x,cy-8,part,14,full?red:color,0,alpha);
          x+=part;
        }
        cairo_restore(c);
      });
    };
    double cached=std::min(s.cached,std::max(0.,s.memory-s.used));
    if (i==1 && s.memory>0) bar("Physical",s.memory,{{"In use",s.used,.9},{"Cached",cached,.35},{"Free",s.memory-s.used-cached,0}});
    if (i==1 && s.swap>0) bar("Swap",s.swap,{{"In use",s.swapped,.9},{"Free",s.swap-s.swapped,0}});
    if (i==3) for (auto &volume:s.volumes) if (v.device.empty() || v.device=="d:"+volume.disk)
      bar(volume.path,volume.size,{{"In use",volume.used,.9},{"Free",volume.available,0}});
  }
  v.top.clear();
  if (!app) {
    // Without facts of its own, the task list takes both columns.
    bool split=!facts.empty();
    int half=(wide-24)/2,depth=h>=1100?10:6; // Fixed, so the graph keeps its size as tasks come and go
    int lines=std::max(depth,int(facts.size())),shown=std::min(int(busy.size()),split?depth:2*depth);
    for (int n=0;n<shown;n++) v.top.push_back(busy[n].key);
    rows.push_back([=,this](int cy) {
      heading(left,cy,half,busyTitles[i]);
      if (split) heading(left+half+24,cy,half,factsTitle);
    });
    auto task=[=,this](int n,int x,int cy) {
      auto &entry=busy[n];
      bool hover=hit(x,cy-15,half,30,Jump,n);
      if (hover) rect(x,cy-15,half,30,raised,6);
      else rect(x,cy-14,std::max(34.,half*entry.amount/busy[0].amount),28,color,6,.10);
      icon(entry.icon,x+6,cy-11,entry.known?entry.name:"");
      text(x+36,cy,half-50-measure(entry.note,13,540),entry.name,13,fg,480);
      text(x+half-138,cy,130,entry.note,13,fg,540,2);
    };
    for (int n=0;n<lines;n++) rows.push_back([=,this](int cy) {
      if (n<shown) task(n,left,cy);
      else if (!n) text(left,cy,half,"No activity right now",13,dim);
      if (split && n<int(facts.size())) {
        int x=left+half+24;
        text(x,cy,half-96,facts[n].first,13,muted);
        text(x+half-94,cy,94,facts[n].second,13,fg,520,2);
        rect(x,cy+15,half,1,line,0,.4);
      } else if (!split && n+lines<shown) task(n+lines,left+half+24,cy);
    });
  }

  // The graph takes whatever height those rows leave.
  constexpr int row=31,band=58;
  int least=std::max(250,h*42/100),need=int(rows.size())*row+(rows.empty()?0:8);
  int bottom=std::clamp(floor-need-band-10,least,rows.empty()?floor:std::max(least,h*70/100));
  rect(left,top,wide,bottom-top,card,10);
  string name=app?v.trendName:devices[selected].label;
  int title=std::min(measure(name,18,620)+2,wide-230);
  text(left+16,top+26,title,name,18,fg,620);
  text(left+16+title+12,top+27,wide-title-246,model,13,dim);
  segments(left+wide-194,top+10,60,{"1 min","5 min","15 min"},Span,{60,300,900},v.span);
  auto axis=[&](int seconds) {
    if (v.span==60) return to_string(seconds)+" s";
    int rest=seconds%60;
    return to_string(seconds/60)+(rest?(rest<10?":0":":")+to_string(rest):string{})+(rest?"":" min");
  };
  int px=left+16,py=top+58,gh=bottom-32-py,gw=wide-108;
  for (int j=0;j<=4;j++) {
    rect(px,py+j*gh/4,gw,1,line,0,j==4?1:.6);
    if (j%2==0) text(px+gw+6,py+j*gh/4,72,i<3?pretty(100-j*25,0)+"%":value(i,peak(i)*(1-j*.25)),12,dim,450,2);
  }
  for (int j=0;j<5;j++) text(j==0?px:j==4?px+gw-60:px+gw*j/4-30,bottom-15,60,j==4?"Now":axis(v.span-j*v.span/4),11,dim,450,j==0?0:j==4?2:1);
  auto samples=std::ranges::count_if(series,[&](auto &p){return p.values[i]>=0;});
  if (samples<2) text(px,py+gh/2,gw,samples?"Collecting samples…":"No data available",14,muted,500,1);
  else if (split(i)) for (int which:{1,2}) graph(i,px,py,gw,gh,true,which);
  else graph(i,px,py,gw,gh,true);

  int y=bottom+10,tiles=int(stats.size());
  rect(left,y,wide,band,card,10);
  for (int j=0;j<tiles;j++) {
    int x=left+wide*j/tiles,space=wide/tiles;
    if (j) rect(x,y+13,1,band-26,line);
    bool keyed=!app && i>=3 && j<2; // These two tiles name the lines of the graph
    if (keyed) rect(x+16,y+14,8,8,j?second[i-3]:color,4);
    text(x+(keyed?30:16),y+18,space-(keyed?36:22),stats[j].first,12,dim);
    text(x+16,y+38,space-20,stats[j].second,measure(stats[j].second,16,600)>space-20?13:16,fg,600);
  }
  y+=band+8;
  scrollbar(y,floor+6-y,int(rows.size()),row);
  for (int j=v.offset;j<std::min(int(rows.size()),v.offset+v.visible);j++) rows[j](y+15+(j-v.offset)*row);
}
void Painter::dialogs() {
  auto row=v.selection();
  if (!row || (!v.menu && !v.inspect && !v.pending)) return;
  auto p=v.process();
  v.hits.clear();
  hit(0,0,w,h,Cancel);
  if (v.menu) {
    auto actions=v.actions();
    auto section=[](Action action,int arg) {
      if (action==WindowAction) return 1;
      if (action==Tune || (action==Signal && (arg==SIGSTOP || arg==SIGCONT))) return 2;
      return action==Signal?3:0;
    };
    int last=-1,height=12;
    for (auto &[label,item]:actions) {
      int group=section(item.first,item.second);
      height+=32+(last>=0 && last!=group?9:0);
      last=group;
    }
    int x=std::clamp(v.menuX,6,std::max(6,w-248)),y=std::clamp(v.menuY,6,std::max(6,h-height-8));
    rect(x-3,y-1,246,height+6,0x000000,13,tone.shadow);
    rect(x,y,240,height,line,11); rect(x+1,y+1,238,height-2,card,10);
    hit(x,y,240,height,None);
    y+=6;
    int n=0;
    last=-1;
    for (auto &[label,pair]:actions) {
      auto [a,arg]=pair;
      int group=section(a,arg);
      if (last>=0 && last!=group) {
        rect(x+13,y+4,214,1,line);
        y+=9;
      }
      last=group;
      hit(x+6,y,228,32,a,arg);
      if (n++==v.menuPos) rect(x+6,y,228,32,group==3?danger:blue,6);
      int color=group==3?red:muted;
      menuIcon(x+24,y+16,a,arg,color);
      text(x+44,y+16,180,label,14,group==3?red:fg);
      if (a==Signal && arg==SIGTERM) text(x+150,y+16,72,"Del",12,muted,450,2);
      y+=32;
    }
    return;
  }
  rect(0,0,w,h,0x090c10,0,tone.scrim);
  int coreRows=std::clamp((int(s.cores.size())+7)/8,1,5);
  int width=v.pending?466:std::min(w-80,790),height=v.pending==View::cores?195+39*coreRows:206;
  int x=(w-width)/2,y=(h-height)/2;
  auto frame=[&] {
    hit(x,y,width,height,None);
    rect(x,y,width,height,line,14); rect(x+1,y+1,width-2,height-2,card,13);
  };
  if (v.pending) {
    frame();
    string label=signalName(v.pending);
    bool tuning=v.pending==View::priority || v.pending==View::cores;
    if (v.pending==View::priority) label="Priority";
    if (v.pending==View::cores) label="CPU affinity";
    if (v.pending==120) label="Close window";
    if (v.pending>View::unitOp && v.pending<=114) {
      const char *ops[]={"","Start","Stop","Restart",v.chosen.enabled?"Disable at startup":"Enable at startup"};
      label=ops[v.pending-View::unitOp];
    }
    bool end=v.pending==SIGKILL || v.pending==SIGTERM;
    text(x+24,y+33,width-48,label+(tuning?"":"?"),19,fg,600);
    text(x+24,y+74,width-48,v.pendingName+(v.targets.empty()?"":"   ·   "+to_string(v.targets.size())+(v.targets.size()==1?" process":" processes")),15,accent,540);
    if (v.pending==View::priority) {
      text(x+24,y+113,255,"Lower nice values raise priority",13,muted);
      button(x+286,y+97,38,"−",Nice,-1);
      text(x+324,y+113,64,to_string(v.nice),14,accent,600,1);
      button(x+388,y+97,38,"+",Nice,1);
    } else if (v.pending==View::cores) {
      for (int n=0;n<40;n++) {
        int index=n+8*v.coreOffset;
        if (index>=int(s.cores.size())) break;
        int cpu=s.cpuId(index);
        if (cpu>=CPU_SETSIZE) continue;
        bool on=v.affinity.contains(cpu);
        button(x+25+(n%8)*52,y+102+(n/8)*39,47,to_string(cpu),Core,cpu,on?accent:muted,on?blue:raised);
      }
      text(x+25,y+113+39*coreRows,402,to_string(v.affinity.size())+" selected"+(s.cores.size()>40?"   ·   Scroll for more CPUs":""),12,muted);
    } else {
      string note="Unsaved changes may be lost.",more;
      if (end && v.instances>1) note="This closes "+to_string(v.instances)+" instances. Unsaved changes may be lost.";
      if (v.targets.size() && v.uncertain) more="Some processes were matched by indirect evidence. Info shows how.";
      if (v.pending==SIGSTOP) note="It stops responding until you resume it.";
      if (v.pending==SIGCONT) note="It continues where it stopped.";
      if (v.pending==111) note="systemd also starts the units it needs.";
      if (v.pending==112 || v.pending==113) note="Programs that use this service may be interrupted.";
      if (v.pending==114) note="This applies only to your account.";
      if (v.targets.size() && !end && v.instances>1) note="This applies to "+to_string(v.instances)+" instances.";
      text(x+24,y+103,width-48,note,14,muted);
      text(x+24,y+126,width-48,more,12,dim);
    }
    button(x+width-306,y+height-56,103,"Cancel",Cancel);
    button(x+width-193,y+height-56,170,tuning?"Apply":label,Confirm,0,end?red:bg,end?danger:accent);
    return;
  }
  string cmd;
  for (auto &a:p->args) cmd+=(cmd.empty()?"":" ")+a;
  struct Field { string label,value; };
  struct Detail { Field left,right; bool heading=false,split=false; };
  vector<Detail> lines;
  int half=(width-48)/2;
  // Keep wrapped text aligned with its label, including after scrolling.
  pango_layout_set_ellipsize(layout,PANGO_ELLIPSIZE_NONE);
  pango_layout_set_wrap(layout,PANGO_WRAP_WORD_CHAR);
  pango_font_description_set_absolute_size(font,13*zoom*PANGO_SCALE);
  pango_layout_set_attributes(layout,nullptr);
  pango_font_description_set_weight(font,PangoWeight(450));
  pango_layout_set_font_description(layout,font);
  auto section=[&](string title){lines.push_back({{title,{}},{},true});};
  auto fields=[&](Field left,Field right={}) {
    bool split=!right.label.empty();
    auto first=lines.size();
    auto append=[&](const Field &field,bool second) {
      int space=split?half-128:width-174;
      pango_layout_set_width(layout,int(space*zoom)*PANGO_SCALE);
      auto str=clean(field.value.empty()?"—":field.value);
      pango_layout_set_text(layout,str.c_str(),-1);
      size_t index=first;
      for (auto l=pango_layout_get_lines_readonly(layout);l;l=l->next,++index) {
        auto part=static_cast<PangoLayoutLine*>(l->data);
        if (index==lines.size()) lines.push_back({{},{},false,split});
        auto &out=second?lines[index].right:lines[index].left;
        out={index==first?field.label:"",str.substr(part->start_index,part->length)};
      }
    };
    append(left,false);
    if (split) append(right,true);
  };
  section("Process");
  fields({"Name",p->comm},{"State",statusName(p->state)});
  fields({"PID / PPID",to_string(p->pid)+" / "+to_string(p->parent)},{"User",p->user});
  fields({"Threads",to_string(p->threads)},{"Nice",to_string(p->nice)});
  section("Resources");
  fields({"CPU",percentage(p->cpu)},{"GPU",percentage(p->gpu)});
  fields({"PSS / RSS",bytes(p->pss)+"  /  "+bytes(p->ram)},{"VRAM",bytes(p->vram)});
  fields({"Disk","↓ "+rate(p->read)+"   ↑ "+rate(p->write)},{"TCP",rate(p->net)});
  fields({"Encode",percentage(p->enc)},{"Decode",percentage(p->dec)});
  section("Application");
  if (!p->id.empty()) fields({"Application ID",p->id},{"Instance",p->instance});
  fields({"Match",p->evidence});
  if (auto group=v.groups.find(p->appKey()); group!=v.groups.end())
    for (auto &link:group->second.windows)
      if (auto win=v.windows.find(link.key);win!=v.windows.end())
        fields({"App window",win->second.title+" · "+link.reason+" · "+win->second.id});
  section("Launch details");
  fields({"Group",p->cgroup});
  fields({"Location",p->exe});
  fields({"Command",cmd});
  pango_layout_set_ellipsize(layout,PANGO_ELLIPSIZE_END);
  constexpr int step=25;
  int visible=std::clamp(int(lines.size()),10,std::max(10,(h-190)/step)),track=visible*step;
  height=134+track;
  y=(h-height)/2;
  frame();
  icon(p->icon,x+22,y+22,p->id.empty()?"":p->name);
  text(x+56,y+33,width-250,p->name,18,fg,610);
  if (row->members.size()>1) {
    button(x+width-180,y+16,36,"‹",Inspect,-1);
    text(x+width-141,y+32,75,to_string(v.infoIndex+1)+" / "+to_string(row->members.size()),13,muted,450,1);
    button(x+width-62,y+16,36,"›",Inspect,1);
  }
  v.infoMax=std::max(0,int(lines.size())-visible);
  v.infoOffset=std::clamp(v.infoOffset,0,v.infoMax);
  for (int i=v.infoOffset;i<std::min(int(lines.size()),v.infoOffset+visible);i++) {
    auto &lineInfo=lines[i];
    int cy=y+74+(i-v.infoOffset)*step;
    if (lineInfo.heading) {
      text(x+24,cy,119,lineInfo.left.label,13,accent,630);
      rect(x+143,cy,width-175,1,line);
      continue;
    }
    auto paintField=[&](int at,const Field &field) {
      text(at,cy,109,field.label,13,muted);
      text(at+114,cy,lineInfo.split?half-126:width-170,field.value,13);
    };
    paintField(x+24,lineInfo.left);
    if (lineInfo.split) paintField(x+24+half,lineInfo.right);
  }
  if (v.infoMax) {
    int thumb=std::max(20,track*visible/int(lines.size()));
    rect(x+width-14,y+62,4,track,line,2);
    rect(x+width-14,y+62+(track-thumb)*v.infoOffset/v.infoMax,4,thumb,muted,2);
  }
  button(x+22,y+height-54,184,"Open file location",Reveal);
  if (v.copy) button(x+214,y+height-54,105,copied()?"Copied":"Copy all",Copy);
  button(x+width-127,y+height-54,105,"Close",Cancel,0,bg,accent);
}
}
void View::paint(cairo_t *cr) {
  tone=palette();
  Painter(*this,cr).draw();
}
}
