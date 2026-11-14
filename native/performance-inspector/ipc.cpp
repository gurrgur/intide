// SPDX-License-Identifier: MIT
#include "ipc.hpp"
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
namespace inspector {
bool validate_packet(const Packet& p,std::string& error) {
 if(p.magic!=WFDE_INSPECTOR_MAGIC||p.version!=WFDE_INSPECTOR_VERSION||p.type<WFDE_PI_HELLO||p.type>WFDE_PI_STATUS||p.ready_kind>WFDE_PI_IMPLICIT||!memchr(p.app_id,0,sizeof p.app_id)||!memchr(p.title,0,sizeof p.title)) {error="invalid IPC packet (version/type/text/readiness)";return false;}
 return true;
}
Ipc::~Ipc(){if(fd>=0)close(fd);}
bool Ipc::connect_inherited() {
 const char* env=getenv(WFDE_INSPECTOR_FD_ENV);
 if(!env||!*env){status="Missing WFDE_INSPECTOR_FD: launch through labwc PerformanceInspector action.";return false;}
 for(auto p=env;*p;++p)if(*p<'0'||*p>'9'){status="invalid inherited FD";return false;}
 errno=0;char* end;long n=strtol(env,&end,10);if(errno||*end||n>INT_MAX){status="invalid inherited FD";return false;}
 int type=0;socklen_t len=sizeof type;
 if(getsockopt(int(n),SOL_SOCKET,SO_TYPE,&type,&len)||type!=SOCK_SEQPACKET){status="inherited FD is not SOCK_SEQPACKET";return false;}
 sockaddr_storage address{};len=sizeof address;
 if(getsockname(int(n),reinterpret_cast<sockaddr*>(&address),&len)||address.ss_family!=AF_UNIX){status="inherited socket is not AF_UNIX";return false;}
 ucred cred{};len=sizeof cred;if(getsockopt(int(n),SOL_SOCKET,SO_PEERCRED,&cred,&len)||cred.uid!=getuid()){status="inherited socket peer UID mismatch";return false;}
 fd=int(n);int flags=fcntl(fd,F_GETFL);if(flags<0||fcntl(fd,F_SETFL,flags|O_NONBLOCK)<0){status="cannot set nonblocking IPC";return false;}
 Packet hello{};hello.magic=WFDE_INSPECTOR_MAGIC;hello.version=WFDE_INSPECTOR_VERSION;hello.type=WFDE_PI_CLIENT_HELLO;
 if(send(fd,&hello,sizeof hello,MSG_DONTWAIT|MSG_NOSIGNAL)!=sizeof hello){status="CLIENT_HELLO send failed";return false;}
 status="connected; waiting for telemetry";return true;
}
int Ipc::receive(Packet& p) {
 alignas(cmsghdr) char control[CMSG_SPACE(64*sizeof(int))]{};
 iovec io{&p,sizeof p};msghdr msg{};msg.msg_iov=&io;msg.msg_iovlen=1;msg.msg_control=control;msg.msg_controllen=sizeof control;
 ssize_t n=recvmsg(fd,&msg,MSG_DONTWAIT|MSG_CMSG_CLOEXEC);
 if(n<0&&(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR))return 0;
 bool ancillary=CMSG_FIRSTHDR(&msg)!=nullptr;
 for(auto c=CMSG_FIRSTHDR(&msg);c;c=CMSG_NXTHDR(&msg,c))if(c->cmsg_level==SOL_SOCKET&&c->cmsg_type==SCM_RIGHTS&&c->cmsg_len>=CMSG_LEN(0)) {
  size_t count=(c->cmsg_len-CMSG_LEN(0))/sizeof(int);auto fds=reinterpret_cast<int*>(CMSG_DATA(c));for(size_t i=0;i<count;++i)close(fds[i]);
 }
 if(n<=0){status=n==0?"telemetry disconnected":"telemetry receive error";return -1;}
 if(n!=sizeof p||ancillary||(msg.msg_flags&(MSG_TRUNC|MSG_CTRUNC))){status="rejected malformed/truncated/ancillary IPC";return -1;}
 if(!validate_packet(p,status))return -1;
 status="telemetry connected";return 1;
}
}
