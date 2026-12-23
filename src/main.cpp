#include "view.hpp"
#include "shell.h"
#include "scale.h"
#include "viewport.h"
#include "optional.h"
#include "foreign.h"
#include "activation.h"
#include "cursor.h"
#include "decoration.h"
#include <gio/gio.h>
#include <glib-unix.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <clocale>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <iostream>
#include <linux/input-event-codes.h>
#include <csignal>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>

namespace {
using namespace iz;
using namespace std::chrono_literals;
View view;
wl_compositor *compositor;
wl_shm *shm;
wl_surface *surface,*cursor;
wl_cursor_theme *theme;
wl_seat *seat;
zxdg_decoration_manager_v1 *decorations;
zxdg_toplevel_decoration_v1 *decoration;
wl_pointer *pointer;
wl_keyboard *keyboard;
xdg_wm_base *wm;
xdg_surface *shell;
xdg_toplevel *top;
wp_viewporter *porter;
wp_viewport *viewport;
wp_fractional_scale_manager_v1 *scaling;
wp_fractional_scale_v1 *fraction;
xkb_context *context;
xkb_state *keys;
bool dirty=true,configured=false,quit=false,ctrl=false;
double scale=1;
int edge=-1;
int repeatRate=25,repeatDelay=500;
unsigned repeatKey=0,repeatCode=0; // As pressed, and as the layout reads it
Clock::time_point nextRepeat;
string repeatText;
uint32_t serialIn=0,serialPress=0;

bool hoverOnly=false;
vector<Hit> changed;
#include "desktop.inc"
Hit oldHover,newHover;
struct Buffer {
  wl_buffer *handle{};
  int width{},height{};
  unsigned char *pixels{};
  bool busy{};
  void reset() {
    if (!handle) return;
    wl_buffer_destroy(handle);
    munmap(pixels,size_t(width)*height*4);
    handle=nullptr;
  }
  void allocate(int w,int h) {
    if (handle && width==w && height==h) return;
    reset();
    width=w; height=h;
    auto length=size_t(w)*h*4;
    if (length>512*1024*1024) throw std::runtime_error("Window size exceeds the limit");
    int fd=memfd_create("soluk",MFD_CLOEXEC);
    if (fd<0 || ftruncate(fd,length)) throw std::runtime_error("memfd");
    pixels=static_cast<unsigned char*>(mmap(nullptr,length,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0));
    if (pixels==MAP_FAILED) throw std::runtime_error("mmap");
    auto pool=wl_shm_create_pool(shm,fd,length);
    close(fd);
    handle=wl_shm_pool_create_buffer(pool,0,w,h,w*4,WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    static const wl_buffer_listener listener{
      [](void *data,wl_buffer*) { static_cast<Buffer*>(data)->busy=false; }
    };
    wl_buffer_add_listener(handle,&listener,this);
  }
};
Buffer buffers[3];
Buffer *lastBuffer=nullptr;
void render() {
  if (!configured || !dirty || quit) return;
  int width=std::round(view.w*scale),height=std::round(view.h*scale);
  for (auto &b:buffers) {
    if (b.busy || &b==lastBuffer) continue;
    b.allocate(width,height);
    auto image=cairo_image_surface_create_for_data(b.pixels,CAIRO_FORMAT_RGB24,width,height,4*width);
    auto cr=cairo_create(image);
    cairo_scale(cr,double(width)/view.w,double(height)/view.h);
    if ((hoverOnly || !changed.empty()) && lastBuffer && lastBuffer->width==width && lastBuffer->height==height) {
      memcpy(b.pixels,lastBuffer->pixels,size_t(width)*height*4);
      if (hoverOnly) {
        for (auto hit:{oldHover,newHover})
          cairo_rectangle(cr,hit.x-3,hit.y-3,hit.w+6,hit.h+6);
      } else {
        for (auto hit:changed) cairo_rectangle(cr,hit.x,hit.y,hit.w,hit.h);
      }
      cairo_clip(cr);
    }
    hoverOnly=false;
    changed.clear();
    view.paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(image);
    cairo_surface_destroy(image);
    if (viewport) wp_viewport_set_destination(viewport,view.w,view.h);
    wl_surface_attach(surface,b.handle,0,0);
    // Compare with the last submitted buffer, not the recycled drawing buffer.
    if (lastBuffer && width==lastBuffer->width && height==lastBuffer->height &&
        wl_surface_get_version(surface)>=4) {
      for (int y=0;y<height;y+=32) {
        int n=std::min(32,height-y),offset=width*y*4;
        if (memcmp(b.pixels+offset,lastBuffer->pixels+offset,n*width*4))
          wl_surface_damage_buffer(surface,0,y,width,n);
      }
    } else wl_surface_damage(surface,0,0,view.w,view.h);
    b.busy=true;
    lastBuffer=&b;
    wl_surface_commit(surface);
    if (activation && !token.empty()) {
      xdg_activation_v1_activate(activation,token.c_str(),surface);
      token.clear();
    }
    dirty=false;
    return;
  }
}
void decorate() {
  if (decoration) zxdg_toplevel_decoration_v1_set_mode(decoration,view.nativeControls?
    ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE:ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
}
int resizeEdge() {
  if (view.pinned || view.maximized || view.modal() || view.dragging || view.dragCol>0) return 0;
  return (view.mx<5?4:view.mx>=view.w-5?8:0) | (view.my<5?1:view.my>=view.h-5?2:0);
}
void updatePointer(wl_fixed_t x,wl_fixed_t y) {
  auto before=view.hit();
  bool wasTip=view.tip;
  view.motion(wl_fixed_to_double(x),wl_fixed_to_double(y));
  auto after=view.hit();
  if (wasTip || view.dragging || view.dragCol>0 || before.action!=after.action || before.arg!=after.arg || before.x!=after.x) {
    hoverOnly=!dirty && !wasTip && !view.modal() && !view.dragging && view.dragCol<0;
    oldHover=before; newHover=after; dirty=true;
  }
  int shape=resizeEdge();
  if (shapes && !shapeDevice) shapeDevice=wp_cursor_shape_manager_v1_get_pointer(shapes,pointer);
  if (shapeDevice) {
    const int edges[]={1,19,22,1,25,21,24,1,18,20,23};
    int id=shape?edges[shape]:after.action==Resize?26:after.action==Search?9:
      after.action==None || after.action==Move?1:4;
    if (edge!=id) wp_cursor_shape_device_v1_set_shape(shapeDevice,serialIn,id);
    edge=id;
    return;
  }
  if (shape==edge) return;
  edge=shape;
  if (!theme) theme=wl_cursor_theme_load(nullptr,24,shm);
  if (!theme) return;
  const char *names[]={"left_ptr","top_side","bottom_side","","left_side","top_left_corner",
    "bottom_left_corner","","right_side","top_right_corner","bottom_right_corner"};
  auto icon=wl_cursor_theme_get_cursor(theme,names[edge]);
  if (!icon || !icon->image_count) return;
  auto img=icon->images[0];
  wl_pointer_set_cursor(pointer,serialIn,cursor,img->hotspot_x,img->hotspot_y);
  wl_surface_attach(cursor,wl_cursor_image_get_buffer(img),0,0);
  wl_surface_damage(cursor,0,0,img->width,img->height);
  wl_surface_commit(cursor);
}
void maximize() {
  if (view.maximized) xdg_toplevel_unset_maximized(top);
  else xdg_toplevel_set_maximized(top);
}
const wl_pointer_listener mouse={
  .enter=[](void*,wl_pointer*,uint32_t serial,wl_surface*,wl_fixed_t x,wl_fixed_t y) {
    serialIn=serial; edge=-1; updatePointer(x,y);
  },
  .leave=[](void*,wl_pointer*,uint32_t,wl_surface*) {
    view.mx=view.my=-1; view.dragging=view.tip=hoverOnly=false; view.dragCol=-1; dirty=true;
  },
  .motion=[](void*,wl_pointer*,uint32_t,wl_fixed_t x,wl_fixed_t y) { updatePointer(x,y); },
  .button=[](void*,wl_pointer*,uint32_t serial,uint32_t time,uint32_t button,uint32_t state) {
    hoverOnly=view.tip=false;
    if (!state) { if (button==BTN_LEFT) view.release(); dirty=true; return; }
    if (button!=BTN_LEFT && button!=BTN_RIGHT) return;
    serialPress=serial;
    if (button==BTN_LEFT && resizeEdge()) {
      xdg_toplevel_resize(top,seat,serial,resizeEdge()); return;
    }
    // Without its own buttons the window still offers the compositor's menu.
    if (button==BTN_RIGHT && top && !view.modal() && view.hit().action==Move) {
      xdg_toplevel_show_window_menu(top,seat,serial,int(view.mx),int(view.my));
      return;
    }
    switch (view.click(button==BTN_RIGHT)) {
      case Close: quit=true; break;
      case Maximize: maximize(); break;
      case Minimize: xdg_toplevel_set_minimized(top); break;
      case Move: {
        if (view.pinned) break;
        static uint32_t previous=0;
        if (previous && time-previous<350) { maximize(); previous=0; }
        else { xdg_toplevel_move(top,seat,serial); previous=time; }
        break;
      }
      default: break;
    }
    dirty=true;
  },
  .axis=[](void*,wl_pointer*,uint32_t,uint32_t axis,wl_fixed_t distance) {
    if (axis!=WL_POINTER_AXIS_VERTICAL_SCROLL || !distance) return;
    view.scroll(wl_fixed_to_double(distance)/5);
    dirty=true;
    hoverOnly=view.tip=false;
  }
};
const wl_keyboard_listener keyboardEvents={
  .keymap=[](void*,wl_keyboard*,uint32_t format,int fd,uint32_t size) {
    if (format==WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size && context) {
      auto map=static_cast<char*>(mmap(nullptr,size,PROT_READ,MAP_PRIVATE,fd,0));
      if (map!=MAP_FAILED) {
        string text(map,size);
        auto layout=xkb_keymap_new_from_string(context,text.c_str(),XKB_KEYMAP_FORMAT_TEXT_V1,XKB_KEYMAP_COMPILE_NO_FLAGS);
        if (layout) {
          xkb_state_unref(keys);
          keys=xkb_state_new(layout);
          xkb_keymap_unref(layout);
        }
        munmap(map,size);
      }
    }
    close(fd);
  },
  .enter=[](void*,wl_keyboard*,uint32_t,wl_surface*,wl_array*) {},
  .leave=[](void*,wl_keyboard*,uint32_t,wl_surface*) {
    ctrl=false; repeatKey=0;
    if (view.menu) { view.dismiss(); dirty=true; }
  },
  .key=[](void*,wl_keyboard*,uint32_t serial,uint32_t,uint32_t code,uint32_t state) {
    // With a keymap the modifier state arrives on its own and follows the layout.
    if (code==KEY_LEFTCTRL || code==KEY_RIGHTCTRL) { if (!keys) ctrl=state; return; }
    if (!state) {
      if (code==repeatKey) repeatKey=0;
      return;
    }
    repeatKey=0;
    serialPress=serial;
    char text[64]{};
    const unsigned pressed=code;
    if (keys) {
      xkb_state_key_get_utf8(keys,pressed+8,text,sizeof text);
      auto symbol=xkb_state_key_get_one_sym(keys,pressed+8);
      code=navigationKey(pressed,symbol);
      if (ctrl) code=shortcutKey(code,symbol);
    }
    if (repeatRate>0 && !ctrl && (code==KEY_BACKSPACE || code==KEY_UP || code==KEY_DOWN ||
        code==KEY_PAGEUP || code==KEY_PAGEDOWN ||
        (view.searching && text[0] && code!=KEY_ENTER && code!=KEY_ESC))) {
      repeatKey=pressed;
      repeatCode=code;
      repeatText=text;
      nextRepeat=Clock::now()+std::chrono::milliseconds(repeatDelay);
    }
    hoverOnly=view.tip=false;
    if (ctrl && code==KEY_Q) quit=true;
    else view.key(code,text,ctrl);
    dirty=true;
  },
  .modifiers=[](void*,wl_keyboard*,uint32_t,uint32_t depressed,uint32_t latched,uint32_t locked,uint32_t group) {
    if (!keys) return;
    xkb_state_update_mask(keys,depressed,latched,locked,0,0,group);
    ctrl=xkb_state_mod_name_is_active(keys,XKB_MOD_NAME_CTRL,XKB_STATE_MODS_EFFECTIVE)>0;
  },
  .repeat_info=[](void*,wl_keyboard*,int32_t rate,int32_t delay) {
    repeatRate=std::clamp(rate,0,100);
    repeatDelay=std::max(delay,0);
    repeatKey=0;
  }
};
const wl_seat_listener seatEvents={
  .capabilities=[](void*,wl_seat *s,uint32_t caps) {
    if ((caps&WL_SEAT_CAPABILITY_POINTER) && !pointer) {
      pointer=wl_seat_get_pointer(s);
      wl_pointer_add_listener(pointer,&mouse,nullptr);
    } else if (!(caps&WL_SEAT_CAPABILITY_POINTER) && pointer) {
      if (shapeDevice) wp_cursor_shape_device_v1_destroy(shapeDevice);
      shapeDevice=nullptr;
      wl_pointer_destroy(pointer); pointer=nullptr;
    }
    if ((caps&WL_SEAT_CAPABILITY_KEYBOARD) && !keyboard) {
      keyboard=wl_seat_get_keyboard(s);
      wl_keyboard_add_listener(keyboard,&keyboardEvents,nullptr);
    } else if (!(caps&WL_SEAT_CAPABILITY_KEYBOARD) && keyboard) {
      wl_keyboard_destroy(keyboard); keyboard=nullptr;
    }
  },
  .name=[](void*,wl_seat*,const char*) {}
};
const wl_registry_listener globals={
  .global=[](void*,wl_registry *reg,uint32_t name,const char *iface,uint32_t version) {
    auto bind=[&](auto *&ptr,const wl_interface &type,uint32_t desired=1) {
      if (!ptr && !strcmp(iface,type.name))
        ptr=static_cast<std::remove_reference_t<decltype(ptr)>>(wl_registry_bind(reg,name,&type,std::min(desired,version)));
    };
    bind(compositor,wl_compositor_interface,4);
    bind(shm,wl_shm_interface);
    bind(shapes,wp_cursor_shape_manager_v1_interface);
    bind(layers,zwlr_layer_shell_v1_interface);
    bind(foreignManager,zwlr_foreign_toplevel_manager_v1_interface);
    bind(foreignList,ext_foreign_toplevel_list_v1_interface);
    bind(activation,xdg_activation_v1_interface);
    bind(decorations,zxdg_decoration_manager_v1_interface);
    bind(clipboard,wl_data_device_manager_interface);
    bind(porter,wp_viewporter_interface);
    bind(scaling,wp_fractional_scale_manager_v1_interface);
    if (!seat) {
      bind(seat,wl_seat_interface,4);
      if (seat) wl_seat_add_listener(seat,&seatEvents,nullptr);
    }
    if (!wm) {
      bind(wm,xdg_wm_base_interface);
      static const xdg_wm_base_listener ping{
        [](void*,xdg_wm_base *sender,uint32_t serial){xdg_wm_base_pong(sender,serial);}
      };
      if (wm) xdg_wm_base_add_listener(wm,&ping,nullptr);
    }
  },
  .global_remove=[](void*,wl_registry*,uint32_t) {}
};
void mapSurface() {
  if (surface) {
    if (fraction) wp_fractional_scale_v1_destroy(fraction);
    if (viewport) wp_viewport_destroy(viewport);
    if (overlay) zwlr_layer_surface_v1_destroy(overlay);
    if (decoration) zxdg_toplevel_decoration_v1_destroy(decoration);
    if (top) xdg_toplevel_destroy(top);
    if (shell) xdg_surface_destroy(shell);
    wl_surface_destroy(surface);
    overlay=nullptr; decoration=nullptr; top=nullptr; shell=nullptr;
  }
  remap=configured=hoverOnly=false;
  view.w=view.compact?420:view.normalW;
  view.h=view.compact?248:view.normalH;
  view.maximized=false;
  view.hits.clear();
  lastBuffer=nullptr;
  surface=wl_compositor_create_surface(compositor);

  if (porter && scaling) {
    viewport=wp_viewporter_get_viewport(porter,surface);
    fraction=wp_fractional_scale_manager_v1_get_fractional_scale(scaling,surface);
    static const wp_fractional_scale_v1_listener listener{
      [](void*,wp_fractional_scale_v1*,uint32_t factor) {
        if (factor) { scale=factor/120.; dirty=true; }
      }
    };
    wp_fractional_scale_v1_add_listener(fraction,&listener,nullptr);
  }
  if (view.pinned && layers) {
    overlay=zwlr_layer_shell_v1_get_layer_surface(layers,surface,nullptr,2,"soluk");
    static const zwlr_layer_surface_v1_listener events{
      [](void*,zwlr_layer_surface_v1 *obj,uint32_t serial,uint32_t w,uint32_t h) {
        zwlr_layer_surface_v1_ack_configure(obj,serial);
        if (w) view.w=w;
        if (h) view.h=h;
        configured=dirty=true;
      },
      [](void*,zwlr_layer_surface_v1*) { view.pinned=false; remap=true; }
    };
    zwlr_layer_surface_v1_add_listener(overlay,&events,nullptr);
    zwlr_layer_surface_v1_set_size(overlay,view.w,view.h);
    zwlr_layer_surface_v1_set_anchor(overlay,9);
    zwlr_layer_surface_v1_set_margin(overlay,12,12,0,0);
    wl_surface_commit(surface);
    return;
  }
  shell=xdg_wm_base_get_xdg_surface(wm,surface);
  static const xdg_surface_listener surfaceEvents{
    [](void*,xdg_surface *s,uint32_t serial) {
      xdg_surface_ack_configure(s,serial);
      configured=dirty=true;
    }
  };
  xdg_surface_add_listener(shell,&surfaceEvents,nullptr);
  top=xdg_surface_get_toplevel(shell);
  static const xdg_toplevel_listener topEvents={
    .configure=[](void*,xdg_toplevel*,int32_t w,int32_t h,wl_array *states) {
      view.maximized=false;
      bool fullscreen=false;
      auto data=static_cast<uint32_t*>(states->data);
      for (size_t i=0;i<states->size/4;i++)
        if (data[i]==XDG_TOPLEVEL_STATE_MAXIMIZED) view.maximized=true;
        else if (data[i]==XDG_TOPLEVEL_STATE_FULLSCREEN) fullscreen=true;
      bool floating=!view.maximized && !fullscreen;
      // A zero dimension leaves the size to the client, usually to restore it.
      if (w>0) view.w=std::min(w,16384);
      else if (floating) view.w=view.compact?420:view.normalW;
      if (h>0) view.h=std::min(h,16384);
      else if (floating) view.h=view.compact?248:view.normalH;
      if (!view.compact && floating) {
        view.normalW=view.w; view.normalH=view.h;
      }
      hoverOnly=false;
    },
    .close=[](void*,xdg_toplevel*){ quit=true; }
  };
  xdg_toplevel_add_listener(top,&topEvents,nullptr);
  if (decorations) {
    decoration=zxdg_decoration_manager_v1_get_toplevel_decoration(decorations,top);
    static const zxdg_toplevel_decoration_v1_listener events{
      [](void*,zxdg_toplevel_decoration_v1*,uint32_t) {}
    };
    zxdg_toplevel_decoration_v1_add_listener(decoration,&events,nullptr);
    decorate();
  }
  xdg_toplevel_set_title(top,"Soluk — Task Manager");
  xdg_toplevel_set_app_id(top,"soluk");
  xdg_toplevel_set_min_size(top,view.compact?380:800,view.compact?248:560);
  // Tiling compositors float windows of a fixed height instead of stretching them.
  if (view.compact) xdg_toplevel_set_max_size(top,840,248);
  wl_surface_commit(surface);
}
// Service jobs can wait for a password or a slow unit. Keep the UI running and
// return the result through the main context.
std::jthread serviceTask;
GCancellable *serviceCancel=g_cancellable_new();
bool serviceBusy=false;
void runService(Unit unit,int op) {
  if (serviceBusy) { feedback("Another service request is still running"); return; }
  serviceBusy=true;
  feedback("Waiting for "+unit.id+"…");
  serviceTask=std::jthread([unit=std::move(unit),op] {
    auto result=new string(changeUnit(unit,op,serviceCancel));
    g_idle_add([](void *data)->gboolean {
      std::unique_ptr<string> text(static_cast<string*>(data));
      serviceBusy=false;
      feedback(*text);
      ++view.refreshRequest;
      return false;
    },result);
  });
}
void window(wl_display *display) {
  auto registry=wl_display_get_registry(display);
  wl_registry_add_listener(registry,&globals,nullptr);
  if (wl_display_roundtrip(display)<0 || !wm || !compositor || !shm)
    throw std::runtime_error("Wayland xdg-shell or wl_shm unavailable");
  context=xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  cursor=wl_compositor_create_surface(compositor);
  view.canPin=layers;
  if (foreignManager) zwlr_foreign_toplevel_manager_v1_add_listener(foreignManager,&managerEvents,nullptr);
  if (foreignList) {
    if (!foreignManager) ext_foreign_toplevel_list_v1_add_listener(foreignList,&listEvents,nullptr);
    else {
      // Consume any initial events before stopping the duplicate list.
      static const ext_foreign_toplevel_list_v1_listener discard{
        [](void*,ext_foreign_toplevel_list_v1*,Ext *f){ext_foreign_toplevel_handle_v1_destroy(f);},
        [](void*,ext_foreign_toplevel_list_v1 *list){ext_foreign_toplevel_list_v1_destroy(list);}
      };
      ext_foreign_toplevel_list_v1_add_listener(foreignList,&discard,nullptr);
      ext_foreign_toplevel_list_v1_stop(foreignList);
    }
  }
  view.windowsAvailable=foreignList || foreignManager;
  view.handleWindow=[](Window win,int action) {
    auto handle=static_cast<Foreign*>(win.handle);
    if (!handle || !knownWindows.contains(handle) || knownWindows.at(handle).key!=win.key) return;
    if (action) zwlr_foreign_toplevel_handle_v1_close(handle);
    else if (seat) zwlr_foreign_toplevel_handle_v1_activate(handle,seat);
  };
  view.runUnit=runService;
  view.readLogs=readJournal;
  if (clipboard && seat) {
    clipboardDevice=wl_data_device_manager_get_data_device(clipboard,seat);
    wl_data_device_add_listener(clipboardDevice,&selectionEvents,nullptr);
    view.copy=copyText;
    view.paste=pasteText;
  }
  view.platform=[](Action action) {
    if (action==Shortcut) { requestShortcut(); return; }
    if (action==NativeControls) { decorate(); return; }
    if (action==Pin && view.canPin) { view.pinned=!view.pinned; view.compact=true; }
    if (action==Compact) { view.compact=!view.compact; view.pinned=false; }
    remap=true;
  };
  mapSurface();
}
// Keep unchanged rows and the title bar when a timer tick updates a table.
// A resize, selection change, sort, overlay or scroll forces a full layout.
void sampleReady(std::shared_ptr<const Snapshot> snapshot) {
  auto before=view.data;
  if (!dirty && !view.modal() && !view.compact && !view.tip &&
      !view.dragging && view.dragCol<0 && (view.page==Apps || view.page==Details)) {
    auto rows=std::move(view.rows);
    auto selected=view.selected;
    view.update(std::move(snapshot));
    if (before->revision==view.data->revision && selected==view.selected && rows.size()==view.rows.size()) {
      TableLayout layout(view.page,view.h);
      // The toolbar follows the selected row, which can gain or lose controls.
      changed.push_back({0,layout.toolbar,view.w,layout.first-layout.toolbar});
      changed.push_back({0,view.h-layout.footer,view.w,layout.footer});
      int last=std::min(int(rows.size()),view.offset+view.visible);
      for (int i=view.offset;i<last;i++) {
        auto &old=rows[i],&now=view.rows[i];
        bool same=old==now;
        if (same && !old.members.empty()) {
          auto &a=before->processes[old.members.front()];
          auto &b=view.data->processes[now.members.front()];
          same=a.pid==b.pid && a.parent==b.parent && a.nice==b.nice;
        }
        if (!same) changed.push_back({0,layout.row(i-view.offset),view.w,layout.stride});
      }
    }
  } else view.update(std::move(snapshot));
  dirty|=before!=view.data || !view.message.empty();
  hoverOnly=false;
  if (Clock::now()>view.until) view.message.clear();
}
void loop(wl_display *display) {
  int fd=eventfd(0,EFD_CLOEXEC|EFD_NONBLOCK);
  if (fd<0) throw std::runtime_error("eventfd");
  std::atomic<std::shared_ptr<const Snapshot>> latest;
  std::atomic<int> period{view.interval},catalog{0};
  std::atomic<unsigned> refresh{0};
  std::mutex mutex;
  std::condition_variable_any wake;
  std::jthread worker([&](std::stop_token stop) {
    Monitor monitor;
    bool first=true;
    while (!stop.stop_requested()) {
      auto start=Clock::now();
      unsigned revision=refresh.load();
      int tab=catalog.load(),delay=period.load();
      latest.store(std::make_shared<Snapshot>(monitor.sample(tab,revision)));
      eventfd_write(fd,1);
      std::unique_lock lock(mutex);
      wake.wait_until(lock,stop,start+(first?300ms:std::chrono::milliseconds(delay)),[&]{
        return period.load()!=delay || catalog.load()!=tab || refresh.load()!=revision;
      });
      first=false;
    }
  });
  auto context=g_main_context_default();
  g_main_context_acquire(context);
  for (int signal:{SIGTERM,SIGINT,SIGHUP})
    g_unix_signal_add(signal,[](void*)->gboolean{quit=true; return true;},nullptr);
  vector<GPollFD> sources(8);
  vector<pollfd> fds;
  while (!quit) {
    if (wl_display_dispatch_pending(display)<0) break;
    while (g_main_context_iteration(nullptr,false)) {}
    if (remap) { repeatKey=0; mapSurface(); }
    int tab=view.page>=Services?int(view.page):0;
    if (period!=view.interval || catalog!=tab || refresh!=view.refreshRequest) {
      {
        std::lock_guard guard(mutex);
        period=view.interval;
        catalog=tab;
        refresh=view.refreshRequest;
      }
      wake.notify_all();
    }
    bool hovering=!view.tip && view.mx>=0 && !view.modal() && !view.compact && view.dragCol<0;
    if (hovering && Clock::now()-view.hoverTime>=650ms) {
      view.tip=dirty=true; hoverOnly=hovering=false;
    }
    if (!view.message.empty() && Clock::now()>=view.until) {
      view.message.clear();
      dirty=true; hoverOnly=false;
    }
    render();
    changed.clear();
    fds={{wl_display_get_fd(display),POLLIN,0},{fd,POLLIN,0}};
    if (wl_display_flush(display)<0) {
      if (errno!=EAGAIN) break;
      fds[0].events|=POLLOUT;
    }
    if (quit) break;
    // Sleep until an event or the next deadline. Never poll on a fixed period.
    int timeout=-1;
    auto within=[&](int ms) { if (ms>=0) timeout=timeout<0?ms:std::min(timeout,ms); };
    auto until=[&](Clock::time_point time) {
      within(std::max(0,int(std::chrono::ceil<std::chrono::milliseconds>(time-Clock::now()).count())));
    };
    if (hovering) until(view.hoverTime+650ms);
    if (!view.message.empty()) until(view.until);
    if (repeatKey) {
      until(nextRepeat);
      if (Clock::now()>=nextRepeat) {
        view.key(repeatCode,repeatText,ctrl);
        nextRepeat=Clock::now()+std::chrono::milliseconds(1000/repeatRate);
        dirty=true;
      }
    }
    int priority=0,delay=-1,count;
    g_main_context_prepare(context,&priority);
    while ((count=g_main_context_query(context,priority,&delay,sources.data(),int(sources.size())))>int(sources.size()))
      sources.resize(count);
    within(delay);
    for (int i=0;i<count;i++) fds.push_back({sources[i].fd,short(sources[i].events),0});
    if (poll(fds.data(),fds.size(),timeout)<0) { if (errno==EINTR) continue; break; }
    if (fds[0].revents&(POLLERR|POLLHUP|POLLNVAL)) break;
    if (fds[0].revents&POLLIN && wl_display_dispatch(display)<0) break;
    if (fds[1].revents&POLLIN) {
      eventfd_t n;
      if (!eventfd_read(fd,&n)) {
        sampleReady(latest.load());
      }
    }
  }
  g_cancellable_cancel(serviceCancel);
  if (serviceTask.joinable()) serviceTask.join();
  worker.request_stop(); worker.join(); close(fd);
  g_main_context_release(context);
}
}
int main(int argc,char **argv) try {
  if (argc==2 && std::string(argv[1])=="--version") { std::cout<<"Soluk 1.2.0\n"; return 0; }
  setlocale(LC_CTYPE,"");
  setlocale(LC_COLLATE,"");
  bool privateDisplay=getenv("WAYLAND_SOCKET")!=nullptr;
  if (!primary()) return 0;
  if (!privateDisplay) {
    view.preferences(false);
    view.save=[]{ view.preferences(true); };
    followTheme();
  }
  auto display=wl_display_connect(nullptr);
  if (!display) throw std::runtime_error(std::string("Could not connect to Wayland: ")+strerror(errno));
  window(display);
  loop(display);
  // The compositor may disappear first when a session ends.
  if (!quit) std::cerr<<"Soluk: The Wayland connection was lost\n";
  if (!privateDisplay) view.preferences(true);
  for (auto &b:buffers) b.reset();
  if (theme) wl_cursor_theme_destroy(theme);
  xkb_state_unref(keys);
  xkb_context_unref(context);
  wl_display_disconnect(display);
  return quit?0:1;
} catch (const std::exception &e) {
  std::cerr<<"Soluk: "<<e.what()<<'\n';
  return 1;
}
