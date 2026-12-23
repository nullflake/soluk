void Painter::settings() {
  v.hits.clear();
  hit(0,0,w,h,Cancel);
  rect(0,0,w,h,0x090c10,0,tone.scrim);
  constexpr int height=504;
  int x=(w-620)/2,y=(h-height)/2;
  hit(x,y,620,height,None);
  rect(x,y,620,height,line,14);
  rect(x+1,y+1,618,height-2,card,13);
  text(x+24,y+30,500,"Settings",19,fg,630);
  if (hit(x+561,y+12,36,36,Cancel)) rect(x+561,y+12,36,36,raised,7);
  text(x+561,y+30,36,"×",21,muted,500,1);
  for (int dy:{56,172,356,410}) rect(x+24,y+dy,572,1,line);
  text(x+24,y+91,180,"Refresh interval",14,fg,540);
  segments(x+268,y+75,82,{"0.5 s","1 s","2 s","5 s"},Interval,{500,1000,2000,5000},v.interval);
  text(x+24,y+137,180,"Theme",14,fg,540);
  segments(x+268,y+121,109,{"System","Light","Dark"},Theme,{View::followSystem,View::light,View::dark},v.theme);
  text(x+24,y+196,210,"Process columns",14,fg,570);
  text(x+226,y+196,370,"PID, PPID and Nice appear in Details only",12,muted,450,2);
  for (int id=1;id<=11;id++) {
    bool on=!v.hidden.contains(id);
    int left=x+24+(id-1)%4*147,cy=y+229+(id-1)/4*32;
    if (hit(left-6,cy-15,140,30,Column,id)) rect(left-6,cy-15,140,30,raised,5);
    rect(left,cy-8,16,16,on?accent:dim,4);
    if (on) path({{left+4.,cy+0.},{left+7.,cy+3.},{left+12.,cy-3.}},bg,1.8);
    else rect(left+1,cy-7,14,14,card,3);
    text(left+26,cy,108,columns[id],13,on?fg:muted,510);
  }
  text(x+24,y+329,572,"Drag a header to reorder columns or its right edge to resize.",12,muted);
  if (hit(x+18,y+363,584,40,NativeControls)) rect(x+18,y+363,584,40,raised,6);
  bool native=v.nativeControls;
  rect(x+24,y+375,16,16,native?accent:dim,4);
  if (native) path({{x+28.,y+383.},{x+31.,y+386.},{x+36.,y+380.}},bg,1.8);
  else rect(x+25,y+376,14,14,card,3);
  text(x+50,y+383,220,"Use native window controls",14,fg,540);
  text(x+276,y+383,320,native?"Clear to show Soluk's own window buttons":"Minimize, maximize and close are in the header",12,muted,450,2);
  text(x+24,y+434,180,"Window",14,fg,540);
  button(x+24,y+451,156,"Compact view",Compact);
  if (v.canPin) button(x+188,y+451,138,"Keep on top",Pin);
  text(x+347,y+434,249,"Global shortcut",14,fg,540);
  button(x+347,y+451,249,v.shortcut?"Ctrl+Shift+Esc enabled":"Request Ctrl+Shift+Esc",Shortcut);
}
// Recent journal entries of one service
void Painter::journal() {
  v.hits.clear();
  hit(0,0,w,h,Cancel);
  rect(0,0,w,h,0x090c10,0,tone.scrim);
  constexpr int step=19;
  int width=std::min(w-48,1040),height=std::min(h-48,760),x=(w-width)/2,y=(h-height)/2;
  hit(x,y,width,height,None);
  rect(x,y,width,height,line,14); rect(x+1,y+1,width-2,height-2,card,13);
  text(x+24,y+31,width-48,unitLabel(v.chosen.id)+"  ·  Recent log entries",17,fg,610);
  rect(x+24,y+56,width-48,1,line);
  int top=y+66,track=height-66-68,space=width-60;
  if (v.logsReady && v.logWidth!=space) {
    v.logWidth=space;
    v.logRows.clear();
    pango_layout_set_ellipsize(layout,PANGO_ELLIPSIZE_NONE);
    pango_layout_set_wrap(layout,PANGO_WRAP_WORD_CHAR);
    pango_layout_set_attributes(layout,nullptr);
    pango_font_description_set_absolute_size(font,12*zoom*PANGO_SCALE);
    pango_font_description_set_weight(font,PangoWeight(450));
    pango_layout_set_font_description(layout,font);
    pango_layout_set_width(layout,int((space-6)*zoom)*PANGO_SCALE);
    for (auto &entry:v.logLines) {
      pango_layout_set_text(layout,entry.c_str(),-1);
      for (auto l=pango_layout_get_lines_readonly(layout);l;l=l->next) {
        auto part=static_cast<PangoLayoutLine*>(l->data);
        v.logRows.push_back((part->start_index?"      ":"")+entry.substr(part->start_index,part->length));
      }
    }
    pango_layout_set_ellipsize(layout,PANGO_ELLIPSIZE_END);
  }
  int count=v.logsReady?int(v.logRows.size()):0;
  v.logPage=std::max(1,track/step);
  v.logMax=std::max(0,count-v.logPage);
  v.logOffset=v.logsReady?std::clamp(v.logOffset,0,v.logMax):0;
  if (!count) text(x+24,top+20,width-48,v.logsReady?"No log entries":"Loading…",14,muted);
  for (int i=v.logOffset;i<std::min(count,v.logOffset+v.logPage);i++)
    text(x+24,top+step/2+(i-v.logOffset)*step,space+20,v.logRows[i],12,muted);
  if (v.logMax) {
    int thumb=std::max(20,track*v.logPage/count);
    rect(x+width-14,top,4,track,line,2);
    rect(x+width-14,top+(track-thumb)*v.logOffset/v.logMax,4,thumb,muted,2);
  }
  if (count && v.copy) button(x+22,y+height-50,105,copied()?"Copied":"Copy all",Copy);
  button(x+width-127,y+height-50,105,"Close",Cancel,0,bg,accent);
}
void Painter::units(int filters) {
  auto &layout=tableLayout;
  int bar=layout.toolbar,head=layout.columns;
  bool services=v.page==Services;
  int wide=tableWidth();
  vector<string> names=services?vector<string>{"All","Active","Inactive","Failed"}:vector<string>{"All","Enabled","Disabled"};
  int count=int(names.size());
  if (tight()) button(filters,bar,107,names[v.filter],Filter,(v.filter+1)%count);
  else {
    vector<int> args;
    for (int i=0;i<count;i++) args.push_back(i);
    segments(filters,bar,74,names,Filter,args,v.filter);
  }
  auto &units=services?s.services:s.startup;
  auto chosen=v.selection();
  auto unit=chosen?&units[chosen->members.front()]:nullptr;
  if (services) {
    if (unit) button(w-334,bar,100,"Logs",Logs);
    else disabled(w-334,bar,100,"Logs");
  }
  if (!services) {
    if (unit) button(w-188,bar,170,unit->enabled?"Disable at startup":"Enable at startup",RunUnit,4);
    else disabled(w-188,bar,170,"Disable at startup");
  } else if (unit && !unit->enabled) {
    disabled(w-226,bar,100,"Restart");
    button(w-118,bar,100,"Start",RunUnit,1,bg,accent);
  } else if (unit) {
    button(w-226,bar,100,"Restart",RunUnit,3);
    button(w-118,bar,100,"Stop",RunUnit,2,red,danger);
  } else {
    disabled(w-226,bar,100,"Restart");
    disabled(w-118,bar,100,"Stop");
  }
  rect(18,head+29,wide,1,line);
  int mid=w*37/100;
  const char *titles[]={services?"Service":"App","Status","Source",services?"Description":"Entry"};
  int edges[]={18,mid-9,mid+101,mid+210,18+wide},starts[]={31,mid,mid+110,mid+219};
  for (int i=0;i<4;i++) {
    bool active=v.unitSort==i;
    if (hit(edges[i],head,edges[i+1]-edges[i],29,UnitSort,i)) rect(edges[i],head,edges[i+1]-edges[i],28,raised,6);
    text(starts[i],head+15,edges[i+1]-starts[i]-4,string(titles[i])+(active?v.unitDesc?" ↓":" ↑":""),
         12,active?accent:muted,560);
  }
  scrollbar(layout.first,h-layout.first-layout.footer-3,v.rows.size(),layout.stride);
  if (v.rows.empty()) text(28,layout.first+35,w-56,loading()?"Loading…":units.empty() && services && !s.serviceError.empty()?
      "systemd · "+s.serviceError:units.empty()?"No entries found":"No results",14,muted);
  for (int i=v.offset;i<std::min(int(v.rows.size()),v.offset+v.visible);i++) {
    auto &row=v.rows[i];
    auto &u=units[row.members.front()];
    int y=layout.row(i-v.offset),cy=y+layout.stride/2;
    bool hover=hit(18,y,wide,layout.stride,Select,i);
    if (hover || row.key==v.selected) rect(18,y,wide,layout.stride-1,row.key==v.selected?blue:raised,6);
    else rect(24,y+layout.stride-1,wide-12,1,line,0,.4);
    text(31,cy,mid-44,services?unitLabel(u.id):u.name,14,fg,480);
    int stateColor=u.enabled?green:u.state=="failed"?red:muted;
    rect(mid,cy-3,6,6,stateColor,3);
    auto state=u.state;
    if (!state.empty()) state[0]=g_ascii_toupper(state[0]);
    // The dot carries the usual states. Only failures color the word.
    text(mid+12,cy,97,state,13,u.state=="failed"?red:u.enabled?fg:dim);
    text(mid+110,cy,105,u.system?"System":"User",13,muted);
    text(mid+219,cy,w-mid-250,services?u.name==u.id?"":u.name:std::filesystem::path(u.detail).filename().string(),13,muted);
  }
}
void Painter::tooltip() {
  auto hit=v.hit();
  string label;
  if (hit.action==Select && hit.arg<int(v.rows.size())) {
    auto &r=v.rows[hit.arg];
    if (v.page>=Services) label=(v.page==Services?s.services:s.startup)[r.members.front()].detail;
    else if (!r.members.empty()) {
      auto &p=s.processes[r.members.front()];
      auto win=v.windowFor(p);
      label=win?win->title:p.exe;
    }
  }
  if ((hit.action==WindowOnly || hit.action==Select) && hit.arg<int(v.rows.size())) {
    auto &row=v.rows[hit.arg];
    if (auto it=v.windows.find(row.windowKey);it!=v.windows.end())
      label=it->second.title+" · "+row.reason;
  }
  if (hit.action==Sort) label=hit.arg==3?"PSS · ≈ includes RSS estimates":
    hit.arg==9?"TCP traffic · Excludes UDP":"Click to sort    Drag to move    Right-click for columns";
  if (hit.action==Resize) label="Resize column";
  if (hit.action==Settings) label="Settings   Ctrl+,";
  if (hit.action==Jump) label="Show in Processes";
  if (label.empty()) return;
  int width=std::clamp(int(g_utf8_strlen(label.c_str(),-1))*8+27,135,510);
  int x=std::clamp(int(v.mx)+10,6,std::max(6,w-width-6)),y=int(v.my)+19;
  if (y>h-40) y=int(v.my)-41;
  rect(x,y,width,32,line,7); text(x+10,y+16,width-20,label,12,fg);
}

void Painter::menuIcon(int x,int y,Action action,int arg,int color) {
  cairo_save(c);
  cairo_translate(c,x,y);
  auto ring=[&](double r) {
    cairo_arc(c,0,0,r,0,2*M_PI);
    cairo_set_line_width(c,1.45);
    ink(color); cairo_stroke(c);
  };
  auto cross=[&] {
    path({{-3,-3},{3,3}},color);
    path({{-3,3},{3,-3}},color);
  };
  switch (action) {
    case Inspect:
      ring(7);
      rect(-1,-4,2,2,color,1);
      path({{0,0},{0,4}},color,1.8); break;
    case Reveal:
      path({{-7,5},{-7,-6},{-2,-6},{0,-4},{7,-4},{7,5},{-7,5}},color,1.4);
      path({{-7,-1},{7,-1}},color,1.4); break;
    case Copy:
      path({{-6,3},{-6,-6},{3,-6}},color,1.4);
      path({{-3,-3},{6,-3},{6,6},{-3,6},{-3,-3}},color,1.4); break;
    case Trend:
      path({{-7,5},{-7,-6}},color,1.4);
      path({{-7,5},{7,5}},color,1.4);
      path({{-4,1},{-1,-2},{2,0},{7,-5}},color); break;
    case WindowAction:
      path({{-7,-6},{7,-6},{7,6},{-7,6},{-7,-6}},color,1.4);
      if (arg) cross();
      else path({{-7,-2},{7,-2}},color,1.4);
      break;
    case Tune:
      if (arg==View::priority) {
        path({{-6,0},{0,-5},{6,0}},color);
        path({{-6,5},{0,0},{6,5}},color);
      } else for (int dx:{-6,1}) for (int dy:{-6,1}) rect(dx,dy,5,5,color,1);
      break;
    case Signal:
      if (arg==SIGCONT) path({{-4,-6},{6,0},{-4,6},{-4,-6}},color);
      else if (arg==SIGSTOP) { rect(-5,-6,3,12,color,1); rect(2,-6,3,12,color,1); }
      else {
        ring(7);
        if (arg==SIGKILL) cross();
        else rect(-3,-3,6,6,color,1);
      }
      break;
    default: break;
  }
  cairo_restore(c);
}
