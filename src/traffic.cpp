#include "model.hpp"
#include <dirent.h>
#include <sys/socket.h>
#include <linux/inet_diag.h>
#include <linux/rtnetlink.h>
#include <linux/tcp.h>
#include <cstring>
#include <unistd.h>
#include <cstdlib>
#include <linux/sock_diag.h>

namespace iz {
// The kernel reports cumulative TCP counters per socket. Use socket cookies
// for deltas, then attribute each inode once (fork can share descriptors).
struct Socket { U64 cookie, bytes; uid_t uid; };
static bool dump(int family,std::map<unsigned,Socket> &result) {
  int fd=socket(AF_NETLINK,SOCK_DGRAM|SOCK_CLOEXEC,NETLINK_SOCK_DIAG);
  if (fd<0) return false;
  struct Guard { int fd; ~Guard(){close(fd);} } guard{fd};
  timeval timeout{0,75000};
  if (setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof timeout)) return false;
  struct { nlmsghdr h; inet_diag_req_v2 q; } request{};
  request.h.nlmsg_len=sizeof request;
  request.h.nlmsg_type=SOCK_DIAG_BY_FAMILY;
  request.h.nlmsg_flags=NLM_F_REQUEST|NLM_F_DUMP;
  request.q.sdiag_family=family;
  request.q.sdiag_protocol=6;
  request.q.idiag_states=~0u;
  request.q.idiag_ext=1<<(INET_DIAG_INFO-1);
  sockaddr_nl kernel{};
  kernel.nl_family=AF_NETLINK;
  if (sendto(fd,&request,sizeof request,0,(sockaddr*)&kernel,sizeof kernel)<0) return false;
  alignas(nlmsghdr) char buf[65536];
  while (true) {
    int n=recv(fd,buf,sizeof buf,0);
    if (n<=0) return false;
    for (auto h=(nlmsghdr*)buf; NLMSG_OK(h,n); h=NLMSG_NEXT(h,n)) {
      if (h->nlmsg_type==NLMSG_DONE) return true;
      if (h->nlmsg_type==NLMSG_ERROR || h->nlmsg_len<NLMSG_LENGTH(sizeof(inet_diag_msg))) return false;
      auto msg=(inet_diag_msg*)NLMSG_DATA(h);
      if (!msg->idiag_inode) continue;
      int size=h->nlmsg_len-NLMSG_LENGTH(sizeof *msg);
      for (auto a=(rtattr*)(msg+1); RTA_OK(a,size); a=RTA_NEXT(a,size)) {
        if (a->rta_type!=INET_DIAG_INFO || RTA_PAYLOAD(a)<offsetof(tcp_info,tcpi_bytes_received)+8) continue;
        tcp_info t{};
        memcpy(&t,RTA_DATA(a),std::min<size_t>(sizeof t,RTA_PAYLOAD(a)));
        auto cookie=msg->id.idiag_cookie;
        result[msg->idiag_inode]={U64(cookie[0])|(U64(cookie[1])<<32),t.tcpi_bytes_received+t.tcpi_bytes_acked,msg->idiag_uid};
      }
    }
  }
}
// Finding the owner of a socket means reading every descriptor of every
// process. Remember owners and search only when an unknown socket appears.
bool Traffic::sample(vector<Process> &ps,double seconds) {
  std::map<unsigned,Socket> sockets;
  if (!dump(AF_INET,sockets)) { flows.clear(); return false; }
  dump(AF_INET6,sockets);
  std::map<string,Process*> own;
  for (auto &p:ps) if (p.uid==getuid()) own.emplace(p.key(),&p);
  // Verify every owner occasionally. A server can hand a socket to a child
  // and close its own copy, and other users' sockets rarely resolve at all.
  bool retry=Clock::now()-lastScan>std::chrono::seconds(10);
  if (retry) lastScan=Clock::now();
  std::map<U64,Flow> current;
  std::map<unsigned,U64> unknown;
  std::set<string> active;
  for (auto &[inode,socket]:sockets) {
    auto &flow=current[socket.cookie];
    flow.bytes=socket.bytes;
    auto old=flows.find(socket.cookie);
    bool known=old!=flows.end() && own.contains(old->second.owner);
    if (known) active.insert(old->second.owner);
    if (known && !retry) flow.owner=old->second.owner;
    else if (retry || (socket.uid==getuid() && (old==flows.end() || !old->second.owner.empty())))
      unknown.emplace(inode,socket.cookie);
  }
  auto search=[&](const string &key,const Process &p) {
    auto d=opendir(("/proc/"+std::to_string(p.pid)+"/fd").c_str());
    if (!d) return;
    while (auto entry=unknown.empty()?nullptr:readdir(d)) {
      char path[80]{};
      if (readlinkat(dirfd(d),entry->d_name,path,sizeof(path)-1)<10 || strncmp(path,"socket:[",8)) continue;
      auto i=unknown.find(strtoul(path+8,nullptr,10));
      if (i==unknown.end()) continue;
      current.at(i->second).owner=key;
      unknown.erase(i);
    }
    closedir(d);
  };
  // A process that already owns sockets is the likeliest owner of a new one.
  for (bool likely:{true,false})
    for (auto &[key,p]:own)
      if (!unknown.empty() && active.contains(key)==likely) search(key,*p);
  for (auto &[cookie,flow]:current) {
    auto old=flows.find(cookie);
    if (flow.owner.empty() || old==flows.end() || flow.bytes<old->second.bytes) continue;
    auto &net=own.at(flow.owner)->net;
    net=std::max(0.,net)+(flow.bytes-old->second.bytes)/seconds;
  }
  flows=std::move(current);
  return true;
}
}
