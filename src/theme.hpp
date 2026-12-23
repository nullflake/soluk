#pragma once
#include <optional>
#include <string>

namespace iz {
struct Palette {
  int bg,card,raised,line,fg,muted,dim,faint,danger,accent,blue,red,green;
  int bright,alarm;     // Hovered accent and danger buttons
  int heat;             // Tint of busy table cells
  int colors[5];        // CPU, memory, GPU, disk and network
  int second[2];        // Writes and uploads
  double scrim,shadow;  // Opacity behind dialogs and menus
};
extern const Palette darkPalette,lightPalette;
double contrast(int a,int b);
// Colors from a file that the user or a theming tool wrote. Missing ones are derived.
std::optional<Palette> customPalette(const std::string &path);
}
