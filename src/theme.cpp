#include "model.hpp"
#include "theme.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <sstream>

namespace iz {
const Palette darkPalette{
  .bg=0x191c1f,.card=0x232629,.raised=0x2d3135,.line=0x383c40,
  .fg=0xe2e6eb,.muted=0xb5bcc5,.dim=0x959eaa,.faint=0x737c87,
  .danger=0x462b32,.accent=0x9bc2ed,.blue=0x33485f,.red=0xf19a9f,.green=0x85cbaf,
  .bright=0xb7d5f6,.alarm=0x563039,.heat=0x6c9cd3,
  .colors={0x9bc2ed,0xc3a9ef,0x85cbaf,0xe9ba82,0x82cddc},.second={0xe58fb4,0xa9a4f5},
  .scrim=.64,.shadow=.32};
const Palette lightPalette{
  .bg=0xf1f2f4,.card=0xfbfcfd,.raised=0xe3e6e9,.line=0xcfd3d8,
  .fg=0x191c1f,.muted=0x434950,.dim=0x59616a,.faint=0x6f7780,
  .danger=0xf5d5da,.accent=0x2752b5,.blue=0xcbdaf4,.red=0xb01b3c,.green=0x1c7a4c,
  .bright=0x1c429b,.alarm=0xefc3ca,.heat=0x4f82d6,
  .colors={0x2752b5,0x8445c2,0x1c7a4c,0x9a5b0b,0x0f7480},.second={0xb52d6c,0x5a4fc7},
  .scrim=.38,.shadow=.14};
namespace {
int mix(int from,int to,double amount) {
  int out=0;
  for (int shift:{16,8,0}) {
    int a=from>>shift&255,b=to>>shift&255;
    out|=int(std::lround(a+(b-a)*amount))<<shift;
  }
  return out;
}
double luminance(int color) {
  auto part=[&](int shift) {
    double x=(color>>shift&255)/255.;
    return x<=.04045?x/12.92:std::pow((x+.055)/1.055,2.4);
  };
  return .2126*part(16)+.7152*part(8)+.0722*part(0);
}
// Move a color towards the text color until it is legible.
int legible(int color,int on,int fg,double least) {
  for (int i=0;i<20 && contrast(color,on)<least;i++) color=mix(color,fg,.1);
  return color;
}
// Reads name = "#rrggbb" lines, a subset of TOML.
std::map<string,int> readColors(const string &path) {
  std::map<string,int> colors;
  std::istringstream in(readFile(path));
  for (string line;std::getline(in,line);) {
    char name[32],value[8];
    int end=0;
    if (std::sscanf(line.c_str()," %31[a-z] = \"#%7[0-9a-fA-F]\"%n",name,value,&end)==2 && end && strlen(value)==6)
      colors[name]=int(std::strtol(value,nullptr,16));
  }
  return colors;
}
}
double contrast(int a,int b) {
  double x=luminance(a),y=luminance(b);
  return (std::max(x,y)+.05)/(std::min(x,y)+.05);
}
std::optional<Palette> customPalette(const string &path) {
  auto colors=readColors(path);
  auto read=[&](const char *name,int fallback) {
    auto it=colors.find(name);
    return it==colors.end()?fallback:it->second;
  };
  for (auto name:{"background","foreground","accent"}) if (!colors.contains(name)) return {};
  int bg=colors["background"],fg=colors["foreground"];
  // Unreadable colors are worse than the built-in palettes.
  if (contrast(bg,fg)<4.5) return {};
  Palette p=luminance(bg)>luminance(fg)?lightPalette:darkPalette;
  p.bg=bg; p.fg=fg;
  p.card=read("card",mix(bg,fg,.05));
  if (contrast(p.card,fg)<4.5) p.card=mix(bg,fg,.05);
  // Text sits on both surfaces, so check it against the closer one.
  int ground=contrast(p.card,fg)<contrast(bg,fg)?p.card:bg;
  p.raised=mix(bg,fg,.11);
  p.line=mix(bg,fg,.18);
  p.muted=legible(mix(bg,fg,.82),ground,fg,4.5);
  p.dim=legible(mix(bg,fg,.68),ground,fg,4.5);
  p.faint=legible(mix(bg,fg,.52),ground,fg,3);
  p.accent=legible(colors["accent"],ground,fg,4.5);
  p.blue=mix(bg,p.accent,.24);
  p.bright=mix(p.accent,fg,.25);
  p.heat=p.accent;
  int red=read("error",p.red);
  p.danger=mix(bg,red,.18);
  p.alarm=mix(bg,red,.26);
  p.red=legible(red,p.danger,fg,4.5);
  const char *graphs[]={"cpu","memory","gpu","disk","network"},*others[]={"writes","uploads"};
  p.colors[0]=p.accent;
  for (int i=0;i<5;i++) p.colors[i]=legible(read(graphs[i],p.colors[i]),ground,fg,3);
  for (int i=0;i<2;i++) p.second[i]=legible(read(others[i],p.second[i]),ground,fg,3);
  p.green=p.colors[2];
  return p;
}
}
