#pragma once
#include "model.hpp"
#include <gio/gio.h>

namespace iz {
using BusOwners=std::map<string,vector<string>>;
BusOwners queryOwners(GDBusConnection*,const Resolver&,const vector<Process>&);
string runJob(GDBusConnection*,const string &unit,const char *method,GCancellable*);
BusOwners sessionOwners(const Resolver&,const vector<Process>&);
}
