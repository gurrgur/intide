// SPDX-License-Identifier: MIT
#include "model.hpp"
#include "recorder.hpp"
#include "ipc.hpp"
#include <cassert>
#include <cmath>
#include <csignal>
#include <cstring>
#include <fstream>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <sstream>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
using namespace inspector;
#ifndef INSPECTOR_RENDER_TESTS
static Packet packet(uint64_t id,uint64_t t,uint64_t surface=1) {Packet p{};p.magic=WFDE_INSPECTOR_MAGIC;p.version=1;p.type=WFDE_PI_COMMIT;p.flags=WFDE_PI_PAIRED;p.session=1;p.client_id=surface;p.surface_id=surface;p.sample_id=id;p.sequence=id;p.timestamp_ns=p.commit_ns=t;p.callback_ns=t-1000000;return p;}
static std::string contents(const std::string& path){std::ifstream f(path);std::stringstream s;s<<f.rdbuf();return s.str();}
namespace inspector {
struct RecorderTestAccess {
 static void saturated_capture(Recorder& r,const std::string& path) {
  // Hold the writer unstarted until finalization, making saturation deterministic.
  r.start=1000000000;r.end=2000000000;r.state_=Recorder::State::Recording;r.writer_done_=false;
  for(size_t i=0;i<Recorder::QueueLimit;++i)r.queue_.push_back(csv_row(Packet{},"fixture","full queue"));
  for(uint64_t i=1;i<=10;++i){auto p=packet(i,1500000000);r.pending_.emplace(Recorder::SampleKey{p.session,p.surface_id,p.sample_id},p);}
  r.tick(r.end+GraceNs);
  r.writer_=std::thread(&Recorder::worker,&r,path);
 }
};
}
int main(){
 uint64_t start,end;assert(capture_bounds(1000000000,2,3,start,end)&&start==3000000000&&end==6000000000);
 assert(!capture_bounds(1,-1,2,start,end));assert(!capture_bounds(1,0,0,start,end));assert(!capture_bounds(1,NAN,1,start,end));assert(!capture_bounds(1,0,INFINITY,start,end));assert(!capture_bounds(UINT64_MAX,0,1,start,end));assert(!capture_bounds(1,0,1e-12,start,end));
 assert(!valid_count(0)&&!valid_count(-1)&&valid_count(16384)&&!valid_count(16385));
 assert(!interval_ms(0,20)&&!interval_ms(30,20)&&interval_ms(10,10).value()==0);
 Model model;assert(model.set_counts(3,5));assert(!model.set_counts(0,5));
 for(int i=1;i<=8;++i)model.ingest(packet(i,1000000000+i*1000000));
 auto& e=model.entries.begin()->second;assert(e.samples.size()==5);auto d=model.plot(e,0);assert(d.time.size()==3&&d.histogram.size()==5&&d.time.front()<d.time.back());
 auto unknown=packet(9,1010000000);unknown.flags=WFDE_PI_UNSOLICITED;model.ingest(unknown);d=model.plot(e,0);assert(std::isnan(d.value.back())&&d.histogram.size()==4);
 auto ready=packet(8,1008000000);ready.type=WFDE_PI_READY;ready.ready_ns=ready.commit_ns+2000000;ready.ready_kind=WFDE_PI_EXPLICIT;model.ingest(ready);assert(metric(e.samples[e.samples.size()-2].packet,1).value()==3.0);
 auto gap=packet(12,1012000000);gap.dropped=2;model.ingest(gap);assert(model.lost>=2);d=model.plot(e,0);bool has_nan=false;for(double v:d.value)has_nan|=std::isnan(v);assert(has_nan);
 auto counts=histogram_fixture({1,1,2,3,NAN},3,.5,3.5);assert((counts==std::vector<size_t>{2,1,1}));
 assert(csv_escape("a,\"b\n")=="\"a,\"\"b\n\"");
 char dir[]="/tmp/inspector-test-XXXXXX";assert(mkdtemp(dir));std::string path=std::string(dir)+"/capture.csv";
 Recorder rec;assert(rec.arm(path,1,2,1000000000,model));assert(rec.state()==Recorder::State::Armed);
 struct stat st{};
 auto before=packet(100,1999999999,2);rec.ingest(before,before.timestamp_ns);
 auto begin=packet(101,2000000000,2);strcpy(begin.title,"a,\"b\n");rec.ingest(begin,begin.timestamp_ns);rec.tick(2000000000);assert(rec.state()==Recorder::State::Recording);
 auto last=packet(102,3999999999,3);rec.ingest(last,last.timestamp_ns);
 auto at_end=packet(103,4000000000,4);rec.ingest(at_end,at_end.timestamp_ns);rec.tick(4000000000);assert(rec.state()==Recorder::State::Draining);
 begin.type=WFDE_PI_READY;begin.timestamp_ns=4200000000;begin.ready_ns=4100000000;begin.ready_kind=WFDE_PI_IMPLICIT;rec.ingest(begin,begin.timestamp_ns);
 Packet health{};health.type=WFDE_PI_STATUS;health.session=1;health.sequence=106;health.dropped=2;health.timestamp_ns=4200000000;rec.ingest(health,health.timestamp_ns);
 rec.tick(4500000000);rec.finish();assert(rec.state()==Recorder::State::Complete);
 assert(!stat(path.c_str(),&st)&&(st.st_mode&0777)==0600);
 auto csv=contents(path);assert(csv.find("2000000000")!=std::string::npos&&csv.find("3999999999")!=std::string::npos&&csv.find("1999999999")==std::string::npos);assert(csv.find("a,\"\"b\n")!=std::string::npos);assert(csv.find("incomplete_ready=1")!=std::string::npos);assert(csv.find("ready_after_end=1")!=std::string::npos);
 assert(csv.find(csv_row(at_end,"event",classification(at_end)+"; "+readiness(at_end)))==std::string::npos);
 assert(csv.find("telemetry_loss=")!=std::string::npos);
 last.type=WFDE_PI_READY;last.ready_kind=WFDE_PI_EXPLICIT;last.ready_ns=5000000000;rec.ingest(last,5000000000);assert(contents(path)==csv); // after bounded grace: incomplete gap remains
 assert(rec.arm(path,0,1,1000000000,model));rec.finish();assert(rec.state()==Recorder::State::Error&&contents(path)==csv);
 assert(rec.arm(std::string(dir)+"/missing/file",0,1,1000000000,model));rec.finish();assert(rec.state()==Recorder::State::Error);
 auto stopped=std::string(dir)+"/stop.csv";assert(rec.arm(stopped,0,10,1000000000,model));rec.stop(2000000000);assert(rec.end==2000000000&&rec.state()==Recorder::State::Draining);rec.tick(2500000000);rec.finish();assert(rec.state()==Recorder::State::Complete);
 auto cancelled=std::string(dir)+"/cancel.csv";assert(rec.arm(cancelled,20,1,1000000000,model));rec.stop(1000000000,true);rec.finish();assert(rec.state()==Recorder::State::Cancelled&&contents(cancelled).find("user cancelled")!=std::string::npos);
 // Association updates during delay are context, not in-window timed samples.
 auto associations=std::string(dir)+"/associations.csv";assert(rec.arm(associations,1,1,1000000000,Model{}));
 Packet association{};association.session=1;association.sequence=1;association.client_id=2;association.surface_id=20;association.type=WFDE_PI_SURFACE;association.timestamp_ns=1400000000;strcpy(association.title,"Created during delay");rec.ingest(association,1400000000);
 association.sequence=2;association.timestamp_ns=1600000000;strcpy(association.title,"Renamed during delay");rec.ingest(association,1600000000);
 auto associated=packet(3,2100000000,20);associated.client_id=2;rec.ingest(associated,2100000000);rec.tick(3500000000);rec.finish();
 auto associations_csv=contents(associations);auto created_row=associations_csv.find("Created during delay");auto renamed_row=associations_csv.find("Renamed during delay");auto commit_row=associations_csv.find(csv_row(associated,"event",classification(associated)+"; "+readiness(associated)));
 assert(created_row<renamed_row&&renamed_row<commit_row&&commit_row!=std::string::npos);
 assert(associations_csv.find("metadata_association")!=std::string::npos&&associations_csv.find("association outside timed sample interval")!=std::string::npos);
 // Per-packet arrival, without a tick between packets in the same receive batch.
 auto deadline_path=std::string(dir)+"/deadline.csv";assert(rec.arm(deadline_path,0,1,1000000000,Model{}));
 auto first=packet(1,1200000000),second=packet(2,1300000000);rec.ingest(first,1200000000);rec.ingest(second,1300000000);
 first.type=second.type=WFDE_PI_READY;first.ready_kind=second.ready_kind=WFDE_PI_EXPLICIT;first.ready_ns=second.ready_ns=1900000000;first.timestamp_ns=second.timestamp_ns=1900000000;
 rec.ingest(first,2499999999);rec.ingest(second,2500000000);rec.finish();auto deadline_csv=contents(deadline_path);
 assert(deadline_csv.find(csv_row(first,"event",classification(first)+"; "+readiness(first)))!=std::string::npos);
 assert(deadline_csv.find(csv_row(second,"event",classification(second)+"; "+readiness(second)))==std::string::npos&&deadline_csv.find("incomplete_ready=1")!=std::string::npos);
 // A full queue rejects all ten detail rows; reserved totals must say so.
 auto saturated=std::string(dir)+"/saturated.csv";Recorder saturated_rec;RecorderTestAccess::saturated_capture(saturated_rec,saturated);saturated_rec.finish();auto saturated_csv=contents(saturated);
 assert(saturated_csv.find("incomplete readiness at bounded capture drain")==std::string::npos);
 assert(saturated_csv.find("incomplete_ready=10; incomplete_detail_omitted=10")!=std::string::npos&&saturated_rec.queue_loss()==10);
 // RLIMIT_FSIZE makes a real regular-file write fail without special test hooks.
 auto errorfile=std::string(dir)+"/write-error.csv";rlimit old{};assert(!getrlimit(RLIMIT_FSIZE,&old));rlimit limit=old;limit.rlim_cur=1;signal(SIGXFSZ,SIG_IGN);assert(!setrlimit(RLIMIT_FSIZE,&limit));assert(rec.arm(errorfile,0,1,1000000000,model));rec.finish();assert(rec.state()==Recorder::State::Error&&rec.queue_loss()>0);assert(!setrlimit(RLIMIT_FSIZE,&old));
 std::string err;auto p=packet(1,1000000000);assert(validate_packet(p,err));p.magic=0;assert(!validate_packet(p,err));p.magic=WFDE_INSPECTOR_MAGIC;p.flags|=WFDE_PI_LIMIT|WFDE_PI_FENCE_ERROR;assert(!metric(p,1)&&classification(p).find("resource limit")!=std::string::npos&&classification(p).find("fence error")!=std::string::npos);p.version=99;assert(!validate_packet(p,err));p.version=1;memset(p.title,'x',sizeof p.title);assert(!validate_packet(p,err));
 int sockets[2];assert(!socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_NONBLOCK,0,sockets));
 {Ipc ipc;ipc.fd=sockets[1];p=packet(1,1000000000);assert(send(sockets[0],&p,sizeof p,0)==sizeof p);Packet out{};assert(ipc.receive(out)==1&&out.client_id==1);assert(ipc.receive(out)==0);assert(send(sockets[0],&p,1,0)==1);assert(ipc.receive(out)==-1);}
 close(sockets[0]);
 assert(!socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_NONBLOCK,0,sockets));
 {Ipc ipc;ipc.fd=sockets[1];p=packet(1,1000000000);
  alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};iovec io{&p,sizeof p};msghdr msg{};msg.msg_iov=&io;msg.msg_iovlen=1;msg.msg_control=control;msg.msg_controllen=sizeof control;
  auto c=CMSG_FIRSTHDR(&msg);c->cmsg_level=SOL_SOCKET;c->cmsg_type=SCM_RIGHTS;c->cmsg_len=CMSG_LEN(sizeof(int));
  int file=open("/dev/null",O_RDONLY);assert(file>=0);memcpy(CMSG_DATA(c),&file,sizeof file);
  auto fds=[](){size_t n=0;DIR* d=opendir("/proc/self/fd");assert(d);while(readdir(d))++n;closedir(d);return n;};
  size_t baseline=fds();assert(sendmsg(sockets[0],&msg,0)==sizeof p);Packet out{};assert(ipc.receive(out)==-1);assert(fds()==baseline);close(file);
  char oversized[sizeof(Packet)+1]{};assert(send(sockets[0],oversized,sizeof oversized,0)==sizeof oversized);assert(ipc.receive(out)==-1);
 }
 close(sockets[0]);
 Model chronological;chronological.set_counts(2,3);chronological.ingest(packet(1,1003000000));chronological.ingest(packet(2,1001000000));chronological.ingest(packet(3,1002000000));auto ordered=chronological.plot(chronological.entries.begin()->second,0);assert(ordered.time.size()==2&&ordered.time[0]<ordered.time[1]&&ordered.histogram.size()==3);
 // Latest N is independent of M, even when a late old commit exceeds capacity.
 std::vector<double> latest;
 for(int histogram_count:{2,3}) {
  Model chronological_cap;chronological_cap.set_counts(2,histogram_count);
  auto thirty=packet(1,30000000),forty=packet(2,40000000),ten=packet(3,10000000);
  chronological_cap.ingest(thirty);chronological_cap.ingest(forty);chronological_cap.ingest(ten);
  auto& entry=chronological_cap.entries.begin()->second;auto result=chronological_cap.plot(entry,0);
  if(latest.empty())latest=result.time;else assert(latest==result.time);
  assert((result.time==std::vector<double>{.03,.04}));
  thirty.type=WFDE_PI_READY;thirty.ready_kind=WFDE_PI_EXPLICIT;thirty.ready_ns=35000000;chronological_cap.ingest(thirty);
  auto joined=chronological_cap.plot(entry,1);assert(joined.value[0]==6.0&&std::isnan(joined.value[1]));
  assert(entry.samples.front().packet.sample_id==(histogram_count==2?1u:3u));
 }
 // Global entry and sample caps include nonview clients and never key by PID.
 Model bounded;bounded.set_counts(16384,16384);for(size_t i=1;i<=MaxEntries+1;++i)bounded.ingest(packet(i,1000000000+i,i));assert(bounded.entries.size()==MaxEntries&&bounded.entry_loss==1);
 auto dead=packet(MaxEntries+2,2000000000,1);dead.type=WFDE_PI_DESTROY;bounded.ingest(dead);bounded.ingest(packet(MaxEntries+3,2000000001,MaxEntries+2));assert(bounded.entries.size()==MaxEntries&&bounded.entries.count({1,MaxEntries+2})==1&&bounded.entries.count({1,1})==0&&bounded.sample_count()==MaxEntries);
 Model sample_cap;sample_cap.set_counts(16384,16384);
 for(size_t i=1;i<=MaxSamples+1;++i)sample_cap.ingest(packet(i,1000000000+i,1+(i%9)));
 assert(sample_cap.sample_count()==MaxSamples&&sample_cap.history_evictions==1);
 unlink(path.c_str());unlink(stopped.c_str());unlink(cancelled.c_str());unlink(errorfile.c_str());unlink(associations.c_str());unlink(deadline_path.c_str());unlink(saturated.c_str());rmdir(dir);
}
#else
#include "plot.hpp"
int main() {
 IMGUI_CHECKVERSION();ImGui::CreateContext();ImPlot::CreateContext();
 auto& io=ImGui::GetIO();io.IniFilename=nullptr;io.DisplaySize=ImVec2(800,600);io.DeltaTime=1.0f/60;
 unsigned char* pixels;int width,height;io.Fonts->GetTexDataAsRGBA32(&pixels,&width,&height);
 for(const auto& values:std::vector<std::vector<double>>{{NAN,1,2},{1,2,NAN,3,4}}) {
  PlotData data;data.value=values;for(size_t i=0;i<values.size();++i)data.time.push_back(double(i));
  size_t generated=0;
  for(int frame=0;frame<2;++frame) {
   ImGui::NewFrame();ImGui::SetNextWindowPos(ImVec2(0,0));ImGui::SetNextWindowSize(ImVec2(800,600));ImGui::Begin("finite draw regression");
   if(ImPlot::BeginPlot("finite shaded runs",ImVec2(700,400))) {
    ImPlot::SetupAxesLimits(0,5,0,6,ImPlotCond_Always);
    ImPlot::PlotToPixels(0,0); // Finish axis setup before measuring item geometry.
    auto* draw=ImPlot::GetPlotDrawList();int first=draw->VtxBuffer.Size;
    assert(plot_timeline(data)==(values.size()==3?1u:2u));
    for(int i=first;i<draw->VtxBuffer.Size;++i) {
     auto pos=draw->VtxBuffer[i].pos;assert(std::isfinite(pos.x)&&std::isfinite(pos.y));++generated;
     if(values.size()==5)assert(std::abs(pos.x-ImPlot::PlotToPixels(2,0).x)>2); // No triangle bridges the loss gap.
    }
    ImPlot::EndPlot();
   }
   ImGui::End();ImGui::Render();auto* rendered=ImGui::GetDrawData();
   for(auto* list:rendered->CmdLists)for(const auto& vertex:list->VtxBuffer)assert(std::isfinite(vertex.pos.x)&&std::isfinite(vertex.pos.y));
  }
  assert(generated>0); // Check actual ImPlot-generated vertices, not only model values.
 }
 ImPlot::DestroyContext();ImGui::DestroyContext();
}
#endif
