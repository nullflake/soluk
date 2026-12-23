// Wayland extensions are negotiated independently. Clients on an xdg-shell
// only compositor retain the full process view.
wp_cursor_shape_manager_v1 *shapes;
wp_cursor_shape_device_v1 *shapeDevice;
zwlr_layer_shell_v1 *layers;
zwlr_layer_surface_v1 *overlay;
zwlr_foreign_toplevel_manager_v1 *foreignManager;
ext_foreign_toplevel_list_v1 *foreignList;
xdg_activation_v1 *activation;
bool remap=false;
string token;
std::map<void*,Window> pendingWindows,knownWindows;
U64 nextWindow=0;
void publishWindows() {
  view.windowList.clear();
  for (auto &[id,window]:knownWindows) view.windowList.push_back(window);
  view.listWindows();
  if (view.menu && view.actions().empty()) view.dismiss();
  if (!view.modal()) view.rebuild();
  hoverOnly=false;
  dirty=true;
}
void forget(void *ptr) {
  pendingWindows.erase(ptr);
  knownWindows.erase(ptr);
  publishWindows();
}
using Foreign=zwlr_foreign_toplevel_handle_v1;
using Ext=ext_foreign_toplevel_handle_v1;
const zwlr_foreign_toplevel_handle_v1_listener windowEvents{
  [](void*,Foreign *f,const char *s){pendingWindows[f].title=s;},
  [](void*,Foreign *f,const char *s){pendingWindows[f].id=s;},
  [](void*,Foreign*,wl_output*){},
  [](void*,Foreign*,wl_output*){},
  [](void*,Foreign *f,wl_array *states){
    auto values=static_cast<uint32_t*>(states->data);
    pendingWindows[f].active=false;
    for (size_t i=0;i<states->size/4;i++) if (values[i]==2) pendingWindows[f].active=true;
  },
  [](void*,Foreign *f){
    pendingWindows[f].handle=f;
    knownWindows[f]=pendingWindows[f];
    publishWindows();
  },
  [](void*,Foreign *f){forget(f); zwlr_foreign_toplevel_handle_v1_destroy(f);}
};
const zwlr_foreign_toplevel_manager_v1_listener managerEvents{
  [](void*,zwlr_foreign_toplevel_manager_v1*,Foreign *f){
    pendingWindows[f].key="wlr-"+std::to_string(++nextWindow);
    zwlr_foreign_toplevel_handle_v1_add_listener(f,&windowEvents,nullptr);
  },
  [](void*,zwlr_foreign_toplevel_manager_v1*){view.windowsAvailable=false; knownWindows.clear(); publishWindows();}
};
const ext_foreign_toplevel_handle_v1_listener extEvents{
  [](void*,Ext *f){forget(f); ext_foreign_toplevel_handle_v1_destroy(f);},
  [](void*,Ext *f){knownWindows[f]=pendingWindows[f]; publishWindows();},
  [](void*,Ext *f,const char *s){pendingWindows[f].title=s;},
  [](void*,Ext *f,const char *s){pendingWindows[f].id=s;},
  [](void*,Ext *f,const char *id){pendingWindows[f].key="ext-"+string(id);}
};
const ext_foreign_toplevel_list_v1_listener listEvents{
  [](void*,ext_foreign_toplevel_list_v1*,Ext *f){
    pendingWindows[f].key="local-"+std::to_string(++nextWindow);
    ext_foreign_toplevel_handle_v1_add_listener(f,&extEvents,nullptr);
  },
  [](void*,ext_foreign_toplevel_list_v1*){view.windowsAvailable=false; knownWindows.clear(); publishWindows();}
};
void bringForward(const char *value) {
  if (!surface) return;
  if (view.compact) { view.compact=view.pinned=false; remap=true; }
  if (activation && value && *value) token=value;
  else remap=true;
  dirty=true;
}
GApplication *app;
GDBusConnection *sessionBus;
constexpr char portal[]="org.freedesktop.portal.Desktop";
constexpr char shortcuts[]="org.freedesktop.portal.GlobalShortcuts";
string shortcutSession,requestPath;
void feedback(string text) {
  view.notify(std::move(text));
  dirty=true;
}
void portalCall(const char *method,GVariant *params) {
  GError *error=nullptr;
  auto reply=g_dbus_connection_call_sync(sessionBus,portal,"/org/freedesktop/portal/desktop",
    shortcuts,method,params,G_VARIANT_TYPE("(o)"),G_DBUS_CALL_FLAGS_NONE,2000,nullptr,&error);
  if (!reply) {
    feedback(error?error->message:"Shortcut portal unavailable");
    g_clear_error(&error);
    return;
  }
  const char *path;
  g_variant_get(reply,"(&o)",&path);
  requestPath=path;
  g_variant_unref(reply);
}
void requestShortcut() {
  if (!sessionBus) { feedback("Session bus unavailable"); return; }
  if (view.shortcut || !requestPath.empty()) return;
  GVariantBuilder options;
  g_variant_builder_init(&options,G_VARIANT_TYPE_VARDICT);
  portalCall("CreateSession",g_variant_new("(a{sv})",&options));
}
void portalReply(GDBusConnection*,const char*,const char *path,const char*,const char*,GVariant *reply,void*) {
  if (requestPath!=path) return;
  requestPath.clear();
  guint code;
  GVariant *options;
  g_variant_get(reply,"(u@a{sv})",&code,&options);
  const char *session=nullptr;
  if (code) feedback("Shortcut request declined");
  else if (g_variant_lookup(options,"session_handle","&s",&session)) {
    shortcutSession=session;
    GVariantBuilder entries,props,opts;
    g_variant_builder_init(&entries,G_VARIANT_TYPE("a(sa{sv})"));
    g_variant_builder_init(&props,G_VARIANT_TYPE_VARDICT);
    g_variant_builder_init(&opts,G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&props,"{sv}","description",g_variant_new_string("Show Soluk"));
    g_variant_builder_add(&props,"{sv}","preferred_trigger",g_variant_new_string("CTRL+SHIFT+Escape"));
    g_variant_builder_add(&entries,"(sa{sv})","show",&props);
    portalCall("BindShortcuts",g_variant_new("(oa(sa{sv})sa{sv})",session,&entries,"",&opts));
  } else {
    auto list=g_variant_lookup_value(options,"shortcuts",G_VARIANT_TYPE("a(sa{sv})"));
    view.shortcut=list && g_variant_n_children(list);
    if (list) g_variant_unref(list);
    feedback(view.shortcut?"Shortcut enabled":"Could not assign shortcut");
  }
  g_variant_unref(options);
}
void activated(GDBusConnection*,const char*,const char*,const char*,const char*,GVariant *args,void*) {
  const char *session,*id,*value=nullptr;
  guint64 timestamp;
  GVariant *options;
  g_variant_get(args,"(&o&st@a{sv})",&session,&id,&timestamp,&options);
  g_variant_lookup(options,"activation_token","&s",&value);
  if (session==shortcutSession && !strcmp(id,"show")) bringForward(value);
  g_variant_unref(options);
}
bool primary() {
  if (getenv("WAYLAND_SOCKET")) return true;
  app=g_application_new("io.github.nullflake.Soluk",G_APPLICATION_DEFAULT_FLAGS);
  GSimpleAction *show=g_simple_action_new("show",G_VARIANT_TYPE_STRING);
  auto callback=+[](GSimpleAction*,GVariant *arg,void*) {bringForward(g_variant_get_string(arg,nullptr));};
  g_signal_connect(show,"activate",G_CALLBACK(callback),nullptr);
  g_action_map_add_action(G_ACTION_MAP(app),G_ACTION(show));
  g_object_unref(show);
  if (!g_application_register(app,nullptr,nullptr)) return true;
  auto initial=getenv("XDG_ACTIVATION_TOKEN");
  if (g_application_get_is_remote(app)) {
    g_action_group_activate_action(G_ACTION_GROUP(app),"show",g_variant_new_string(initial?initial:""));
    if (auto bus=g_application_get_dbus_connection(app)) g_dbus_connection_flush_sync(bus,nullptr,nullptr);
    return false;
  }
  if (initial) token=initial;
  sessionBus=g_application_get_dbus_connection(app);
  if (sessionBus) {
    g_dbus_connection_signal_subscribe(sessionBus,portal,"org.freedesktop.portal.Request","Response",
        nullptr,nullptr,G_DBUS_SIGNAL_FLAGS_NONE,portalReply,nullptr,nullptr);
    g_dbus_connection_signal_subscribe(sessionBus,portal,shortcuts,"Activated",
        nullptr,nullptr,G_DBUS_SIGNAL_FLAGS_NONE,activated,nullptr,nullptr);
  }
  return true;
}

// Theming tools can write colors.toml. Without it the desktop's light or dark
// preference picks a palette.
constexpr char appearance[]="org.freedesktop.appearance";
bool preferLight=false;
void restyle() {
  auto custom=customPalette(string(g_get_user_config_dir())+"/soluk/colors.toml");
  view.desktop=custom?*custom:preferLight?lightPalette:darkPalette;
  changed.clear();
  hoverOnly=false;
  dirty=true;
}
void setScheme(GVariant *value) {
  // Older portals wrap the value twice.
  g_variant_ref(value);
  while (g_variant_is_of_type(value,G_VARIANT_TYPE_VARIANT)) {
    auto inner=g_variant_get_variant(value);
    g_variant_unref(value);
    value=inner;
  }
  if (g_variant_is_of_type(value,G_VARIANT_TYPE_UINT32)) preferLight=g_variant_get_uint32(value)==2;
  g_variant_unref(value);
}
void schemeReply(GObject *bus,GAsyncResult *result,void*) {
  auto reply=g_dbus_connection_call_finish(G_DBUS_CONNECTION(bus),result,nullptr);
  if (!reply) return;
  auto value=g_variant_get_child_value(reply,0);
  setScheme(value);
  g_variant_unref(value); g_variant_unref(reply);
  restyle();
}
void schemeChanged(GDBusConnection*,const char*,const char*,const char*,const char*,GVariant *args,void*) {
  const char *group,*key;
  GVariant *value;
  g_variant_get(args,"(&s&s@v)",&group,&key,&value);
  if (!strcmp(key,"color-scheme")) { setScheme(value); restyle(); }
  g_variant_unref(value);
}
void followTheme() {
  constexpr char settings[]="org.freedesktop.portal.Settings",path[]="/org/freedesktop/portal/desktop";
  if (sessionBus) {
    g_dbus_connection_signal_subscribe(sessionBus,portal,settings,"SettingChanged",path,appearance,
        G_DBUS_SIGNAL_FLAGS_NONE,schemeChanged,nullptr,nullptr);
    // Wait briefly to open in the right colors, but never hold up the window.
    auto ask=[]{ return g_variant_new("(ss)",appearance,"color-scheme"); };
    GError *error=nullptr;
    auto reply=g_dbus_connection_call_sync(sessionBus,portal,path,settings,"Read",ask(),G_VARIANT_TYPE("(v)"),
        G_DBUS_CALL_FLAGS_NONE,300,nullptr,&error);
    if (reply) {
      auto value=g_variant_get_child_value(reply,0);
      setScheme(value);
      g_variant_unref(value); g_variant_unref(reply);
    } else if (g_error_matches(error,G_IO_ERROR,G_IO_ERROR_TIMED_OUT))
      g_dbus_connection_call(sessionBus,portal,path,settings,"Read",ask(),G_VARIANT_TYPE("(v)"),
          G_DBUS_CALL_FLAGS_NONE,-1,nullptr,schemeReply,nullptr);
    g_clear_error(&error);
  }
  restyle();
  // The folder has to exist to be watched.
  auto folder=string(g_get_user_config_dir())+"/soluk";
  if (g_mkdir_with_parents(folder.c_str(),0700)) return;
  auto file=g_file_new_for_path((folder+"/colors.toml").c_str());
  static auto monitor=g_file_monitor_file(file,G_FILE_MONITOR_WATCH_MOVES,nullptr,nullptr);
  g_object_unref(file);
  if (!monitor) return;
  // Tools may empty the file before they fill it, so wait until it settles.
  static guint settle=0;
  auto touched=+[](GFileMonitor*,GFile*,GFile*,GFileMonitorEvent,void*) {
    if (settle) g_source_remove(settle);
    settle=g_timeout_add(120,[](void*)->gboolean{ settle=0; restyle(); return false; },nullptr);
  };
  g_signal_connect(monitor,"changed",G_CALLBACK(touched),nullptr);
}

// The journal can take a moment to search, so read it without blocking.
void readJournal(Unit unit) {
  vector<const char*> args{"journalctl"};
  if (!unit.system) args.push_back("--user");
  auto name="--unit="+unit.id;
  for (auto arg:{name.c_str(),"--lines=300","--no-pager","--no-hostname","--output=short"}) args.push_back(arg);
  args.push_back(nullptr);
  GError *error=nullptr;
  auto process=g_subprocess_newv(args.data(),
    GSubprocessFlags(G_SUBPROCESS_FLAGS_STDOUT_PIPE|G_SUBPROCESS_FLAGS_STDERR_MERGE),&error);
  if (!process) {
    view.showLogs(unit.id,error->message);
    g_error_free(error);
    return;
  }
  g_subprocess_communicate_async(process,nullptr,nullptr,[](GObject *source,GAsyncResult *result,void *data) {
    std::unique_ptr<string> id(static_cast<string*>(data));
    GBytes *output=nullptr;
    GError *error=nullptr;
    string text;
    if (g_subprocess_communicate_finish(G_SUBPROCESS(source),result,&output,nullptr,&error)) {
      gsize size=0;
      if (auto raw=output?static_cast<const char*>(g_bytes_get_data(output,&size)):nullptr) text.assign(raw,size);
    } else text=error->message;
    g_clear_error(&error);
    if (output) g_bytes_unref(output);
    view.showLogs(*id,text);
    hoverOnly=false;
    dirty=true;
  },new string(unit.id));
  g_object_unref(process);
}
// Clipboard. Text only: the best type on offer is remembered per offer.
wl_data_device_manager *clipboard;
wl_data_device *clipboardDevice;
wl_data_offer *selectionOffer,*dragOffer;
std::map<wl_data_offer*,int> offers;
constexpr const char *textTypes[]={"","text/plain","UTF8_STRING","text/plain;charset=utf-8"};
const wl_data_offer_listener offerEvents{
  .offer=[](void*,wl_data_offer *offer,const char *type) {
    for (int i=1;i<int(std::size(textTypes));i++) if (!strcmp(type,textTypes[i])) offers[offer]=std::max(offers[offer],i);
  },
  .source_actions=[](void*,wl_data_offer*,uint32_t) {},
  .action=[](void*,wl_data_offer*,uint32_t) {}
};
void forgetOffer(wl_data_offer *&offer) {
  if (offer) { offers.erase(offer); wl_data_offer_destroy(offer); }
  offer=nullptr;
}
const wl_data_device_listener selectionEvents{
  .data_offer=[](void*,wl_data_device*,wl_data_offer *offer) {
    offers[offer]=0;
    wl_data_offer_add_listener(offer,&offerEvents,nullptr);
  },
  .enter=[](void*,wl_data_device*,uint32_t,wl_surface*,wl_fixed_t,wl_fixed_t,wl_data_offer *offer) {
    forgetOffer(dragOffer); dragOffer=offer;
  },
  .leave=[](void*,wl_data_device*) { forgetOffer(dragOffer); },
  .motion=[](void*,wl_data_device*,uint32_t,wl_fixed_t,wl_fixed_t) {},
  .drop=[](void*,wl_data_device*) {},
  .selection=[](void*,wl_data_device*,wl_data_offer *offer) {
    if (offer!=selectionOffer) forgetOffer(selectionOffer);
    selectionOffer=offer;
  }
};
// The reader sets the pace and may never read, so write from a thread. A
// closed pipe must not end the program.
void sendText(string text,int fd) {
  std::thread([text=std::move(text),fd] {
    sigset_t pipe;
    sigemptyset(&pipe); sigaddset(&pipe,SIGPIPE);
    pthread_sigmask(SIG_BLOCK,&pipe,nullptr);
    fcntl(fd,F_SETFL,fcntl(fd,F_GETFL)|O_NONBLOCK);
    for (size_t sent=0;sent<text.size();) {
      auto n=write(fd,text.data()+sent,text.size()-sent);
      if (n>0) { sent+=n; continue; }
      pollfd ready{fd,POLLOUT,0};
      if (n<0 && errno==EINTR) continue;
      if (n>=0 || errno!=EAGAIN || poll(&ready,1,5000)<=0) break;
    }
    close(fd);
  }).detach();
}
const wl_data_source_listener sourceEvents{
  .target=[](void*,wl_data_source*,const char*) {},
  .send=[](void *data,wl_data_source*,const char*,int fd) { sendText(*static_cast<string*>(data),fd); },
  .cancelled=[](void *data,wl_data_source *source) {
    delete static_cast<string*>(data);
    wl_data_source_destroy(source);
  },
  .dnd_drop_performed=[](void*,wl_data_source*) {},
  .dnd_finished=[](void*,wl_data_source*) {},
  .action=[](void*,wl_data_source*,uint32_t) {}
};
void copyText(string text) {
  auto source=wl_data_device_manager_create_data_source(clipboard);
  wl_data_source_add_listener(source,&sourceEvents,new string(std::move(text)));
  for (auto type:textTypes) if (*type) wl_data_source_offer(source,type);
  wl_data_device_set_selection(clipboardDevice,source,serialPress);
}
void pasteText() {
  if (!selectionOffer || !offers[selectionOffer]) { feedback("The clipboard has no text"); return; }
  int ends[2];
  if (pipe2(ends,O_CLOEXEC)) return;
  wl_data_offer_receive(selectionOffer,textTypes[offers[selectionOffer]],ends[1]);
  close(ends[1]);
  fcntl(ends[0],F_SETFL,O_NONBLOCK);
  g_unix_fd_add_full(G_PRIORITY_DEFAULT,ends[0],GIOCondition(G_IO_IN|G_IO_HUP|G_IO_ERR),
    [](int fd,GIOCondition,void *data)->gboolean {
      auto &text=*static_cast<string*>(data);
      char buffer[1024];
      auto n=read(fd,buffer,sizeof buffer);
      if (n<0 && (errno==EAGAIN || errno==EINTR)) return true;
      if (n>0) text.append(buffer,n);
      if (n>0 && text.size()<4096) return true;
      close(fd);
      view.insert(text);
      hoverOnly=false;
      dirty=true;
      return false;
    },new string,[](void *data) { delete static_cast<string*>(data); });
}
