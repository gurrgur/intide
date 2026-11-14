// SPDX-License-Identifier: MIT
#include "recorder.hpp"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>
namespace inspector {
std::string csv_escape(const std::string& s) { std::string r="\"";for(char c:s){if(c=='\"')r+='\"';r+=c;}return r+'\"'; }
static std::string number(std::optional<double> v) { if(!v)return "";std::ostringstream s;s.precision(17);s<<*v;return s.str(); }
std::string csv_row(const Packet& p,const std::string& kind,const std::string& status) {
 std::ostringstream s;
 s<<csv_escape(kind)<<','<<csv_escape(status)<<','<<p.type<<','<<p.session<<','<<p.client_id<<','<<p.surface_id<<','<<p.parent_id<<','<<p.view_id<<','<<p.sample_id<<','<<p.sequence<<','<<p.dropped<<','<<p.timestamp_ns<<','<<p.callback_ns<<','<<p.commit_ns<<','<<p.ready_ns<<','<<p.commit_seq<<','<<p.callback_count<<','<<p.flags<<','<<p.ready_kind<<','<<p.pid<<','<<csv_escape(p.app_id)<<','<<csv_escape(p.title)<<','<<number(metric(p,0))<<','<<number(metric(p,1))<<','<<number(metric(p,2))<<'\n';return s.str();
}
Recorder::~Recorder(){finish();}
Recorder::State Recorder::state()const{std::lock_guard<std::mutex> l(mutex_);return state_;}
uint64_t Recorder::queue_loss()const{std::lock_guard<std::mutex> l(mutex_);return lost_;}
std::string Recorder::status()const {
 std::lock_guard<std::mutex> l(mutex_);
 const char* names[]={"idle","armed","recording","draining (500ms grace)","complete","cancelled","file error"};
 return std::string(names[int(state_)])+(closing_&&!writer_done_?" (flushing writer)":"")+"; queue loss="+std::to_string(lost_)+"; "+error_;
}
bool Recorder::enqueue(std::string row) {
 std::lock_guard<std::mutex> l(mutex_);
 if(writer_done_||closing_||state_==State::Error)return false;
 if(queue_.size()>=QueueLimit){++lost_;return false;}
 queue_.push_back(std::move(row));cv_.notify_one();return true;
}
bool Recorder::arm(const std::string& path,double delay,double duration,uint64_t now,const Model& model) {
 auto s=state();if(s==State::Armed||s==State::Recording||s==State::Draining)return false;
 {std::lock_guard<std::mutex> l(mutex_);if(!writer_done_){error_="previous writer still flushing; retry when finished";return false;}}
 uint64_t a,b;if(!capture_bounds(now,delay,duration,a,b)) {std::lock_guard<std::mutex> l(mutex_);error_="invalid delay/duration or timestamp overflow";return false;}
 if(path.empty()||path.size()>4096){std::lock_guard<std::mutex> l(mutex_);error_="path must be 1..4096 bytes";return false;}
 finish();
 {std::lock_guard<std::mutex> l(mutex_);closing_=false;writer_done_=false;state_=delay>0?State::Armed:State::Recording;error_.clear();final_row_.clear();lost_=0;queue_.clear();}
 start=a;end=b;late_=0;pending_.clear();session_=sequence_=dropped_=0;
 try {writer_=std::thread(&Recorder::worker,this,path);}
 catch(const std::exception& e) {std::lock_guard<std::mutex> l(mutex_);writer_done_=true;state_=State::Error;error_=e.what();return false;}
 enqueue("kind,status,event_type,session_id,client_id,surface_id,parent_id,view_id,sample_id,sequence,dropped,event_ns,callback_ns,commit_ns,ready_ns,commit_seq,callback_count,flags,ready_kind,pid,app_id,title,client_response_ms,callback_to_ready_ms,commit_to_ready_ms\n");
 Packet p{};p.timestamp_ns=now;
 enqueue(csv_row(p,"capture","start_ns="+std::to_string(start)+"; end_ns="+std::to_string(end)+"; commit-selected [start,end); grace_ns="+std::to_string(GraceNs)+"; known telemetry loss="+std::to_string(model.lost)+"; entry loss="+std::to_string(model.entry_loss)));
 for(auto& kv:model.entries)enqueue(csv_row(kv.second.metadata,"metadata_snapshot",kv.second.metadata_known?"association at arm":"association unknown/stale after loss"));
 return true;
}
void Recorder::ingest(const Packet& p,uint64_t arrival_ns) {
 tick(arrival_ns);
 auto s=state();if(s!=State::Armed&&s!=State::Recording&&s!=State::Draining)return;
 SampleKey key={p.session,p.surface_id,p.sample_id};
 if(session_!=p.session){session_=p.session;sequence_=dropped_=0;}
 uint64_t missing=sequence_&&p.sequence>sequence_&&p.sequence-sequence_>1?p.sequence-sequence_-1:0;
 uint64_t delta=p.dropped>=dropped_?p.dropped-dropped_:0;
 if(missing||delta)enqueue(csv_row(p,"gap","telemetry_loss="+std::to_string(std::max(missing,delta))));
 sequence_=p.sequence;dropped_=p.dropped;
 bool in=p.timestamp_ns>=start&&p.timestamp_ns<end;
 if(p.type==WFDE_PI_SURFACE&&!in) {
  enqueue(csv_row(p,"metadata_association","association outside timed sample interval"));return;
 }
 if(p.type==WFDE_PI_COMMIT) {
  in=p.commit_ns>=start&&p.commit_ns<end;
  if(in && !p.ready_ns) {
   if(pending_.size()<MaxSamples)pending_.emplace(key,p);
   else enqueue(csv_row(p,"gap","pending readiness tracking limit"));
  }
 }
 if(p.type==WFDE_PI_READY) {
  in=p.commit_ns>=start&&p.commit_ns<end;
  if(in) {pending_.erase(key);if(p.timestamp_ns>=end)++late_;}
 }
 if(in)enqueue(csv_row(p,p.type==WFDE_PI_SURFACE?"metadata":p.type==WFDE_PI_STATUS?"health":"event",classification(p)+"; "+readiness(p)));
}
void Recorder::tick(uint64_t now) {
 {std::lock_guard<std::mutex> l(mutex_);
  if(state_==State::Armed&&now>=start)state_=State::Recording;
  if((state_==State::Armed||state_==State::Recording)&&now>=end)state_=State::Draining;
 }
 if(state()==State::Draining&&now>=end+GraceNs)close_capture(State::Complete,"bounded drain finished");
}
void Recorder::close_capture(State s,const std::string& reason) {
 Packet p{};p.timestamp_ns=monotonic_ns();
 size_t details=0,attempted=0;
 for(auto& kv:pending_) {
  if(attempted++==256)break;
  if(enqueue(csv_row(kv.second,"gap","incomplete readiness at bounded capture drain")))++details;
 }
 std::string final=csv_row(p,"capture_end",reason+"; effective_end_ns="+std::to_string(end)+"; incomplete_ready="+std::to_string(pending_.size())+"; incomplete_detail_omitted="+std::to_string(pending_.size()-details)+"; ready_after_end="+std::to_string(late_));
 std::lock_guard<std::mutex> l(mutex_);final_row_=std::move(final);if(state_!=State::Error)state_=s;closing_=true;cv_.notify_one();
}
void Recorder::stop(uint64_t now,bool cancel) {
 auto s=state();if(s!=State::Armed&&s!=State::Recording&&s!=State::Draining)return;
 if(cancel||s==State::Armed)close_capture(State::Cancelled,"user cancelled; partial capture preserved");
 else {end=std::min(end,now);std::lock_guard<std::mutex> l(mutex_);if(state_!=State::Error)state_=State::Draining;}
}
void Recorder::finish() {
 auto s=state();if(s==State::Armed||s==State::Recording||s==State::Draining)close_capture(State::Cancelled,"helper closing; partial capture preserved");
 {std::lock_guard<std::mutex> l(mutex_);closing_=true;cv_.notify_one();}
 if(writer_.joinable())writer_.join();
}
void Recorder::worker(std::string path) {
 fd_=open(path.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NONBLOCK|O_NOFOLLOW,0600);
 struct stat st{};
 if(fd_<0||fstat(fd_,&st)||!S_ISREG(st.st_mode)) {
  std::string error=fd_<0?strerror(errno):"capture must be a new regular file";
  if(fd_>=0)::close(fd_);
  std::lock_guard<std::mutex> l(mutex_);fd_=-1;state_=State::Error;error_=error;closing_=true;writer_done_=true;lost_+=queue_.size();queue_.clear();return;
 }
 for(;;) {
  std::string row;
  {std::unique_lock<std::mutex> l(mutex_);cv_.wait(l,[&]{return closing_||!queue_.empty();});if(queue_.empty()&&closing_)break;row=std::move(queue_.front());queue_.pop_front();}
  size_t offset=0;
  while(offset<row.size()) {ssize_t n=write(fd_,row.data()+offset,row.size()-offset);if(n<0&&errno==EINTR)continue;
   if(n<=0) {std::lock_guard<std::mutex> l(mutex_);error_=strerror(n<0?errno:EIO);state_=State::Error;closing_=true;lost_+=queue_.size()+1;queue_.clear();break;}offset+=size_t(n);
  }
  if(state()==State::Error)break;
 }
 if(state()==State::Error) {
  std::string error_row="\n"+csv_row(Packet{},"writer_error",status());
  const ssize_t written=write(fd_,error_row.data(),error_row.size());
  (void)written; // Best effort: failing storage may reject its own error record.
 }
 // Final loss accounting bypasses the full queue. Disk failures remain visible in GUI.
 std::string summary;
 {std::lock_guard<std::mutex> l(mutex_);summary=final_row_;}
 summary+=csv_row(Packet{},"writer_summary","queue_dropped="+std::to_string(queue_loss()));
 if(state()!=State::Error) {
  size_t at=0;while(at<summary.size()){ssize_t n=write(fd_,summary.data()+at,summary.size()-at);if(n<0&&errno==EINTR)continue;if(n<=0){std::lock_guard<std::mutex> l(mutex_);state_=State::Error;error_=strerror(errno);break;}at+=size_t(n);}
 }
 if(::close(fd_)<0){std::lock_guard<std::mutex> l(mutex_);state_=State::Error;error_=strerror(errno);}
 std::lock_guard<std::mutex> l(mutex_);fd_=-1;writer_done_=true;
}
}
