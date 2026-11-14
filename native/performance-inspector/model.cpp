// SPDX-License-Identifier: MIT
#include "model.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <time.h>
namespace inspector {
uint64_t monotonic_ns() { timespec ts{}; clock_gettime(CLOCK_MONOTONIC,&ts); return uint64_t(ts.tv_sec)*1000000000+ts.tv_nsec; }
bool valid_count(int n) { return n>=1 && n<=int(MaxCount); }
bool capture_bounds(uint64_t now,double delay,double duration,uint64_t& start,uint64_t& end) {
 if(!std::isfinite(delay)||!std::isfinite(duration)||delay<0||duration<=0) return false;
 long double d=static_cast<long double>(delay)*1e9L, k=static_cast<long double>(duration)*1e9L;
 // Reserve the fixed drain grace as well as the requested interval.
 long double max=std::numeric_limits<uint64_t>::max()-GraceNs;
 if(k<1 || d>max || k>max || static_cast<long double>(now)+d+k>max) return false;
 start=now+uint64_t(d); end=start+uint64_t(k); return end>start;
}
std::optional<double> interval_ms(uint64_t start,uint64_t end) {
 if(!start||!end||end<start) return {};
 return double(end-start)/1e6;
}
std::optional<double> metric(const Packet& p,int which) {
 if(which<2 && !(p.flags&WFDE_PI_PAIRED)) return {};
 if(which==0) return interval_ms(p.callback_ns,p.commit_ns);
 if(!p.ready_kind) return {};
 return interval_ms(which==1?p.callback_ns:p.commit_ns,p.ready_ns);
}
std::string readiness(const Packet& p) {
 switch(p.ready_kind) { case WFDE_PI_SHM:return "SHM/CPU ready"; case WFDE_PI_EXPLICIT:return "explicit acquire signaled"; case WFDE_PI_IMPLICIT:return "implicit producer fence"; default:return "unknown / unsupported"; }
}
std::string classification(const Packet& p) {
 std::string s=(p.flags&WFDE_PI_PAIRED)?"callback paired":"not callback paired";
 if(p.flags&WFDE_PI_BATCHED) s+="; batched";
 if(p.flags&WFDE_PI_SUPERSEDED) s+="; superseded origin";
 if(p.flags&WFDE_PI_CACHED) s+="; cached";
 if(p.flags&WFDE_PI_FENCE_ERROR) s+="; fence error";
 if(p.flags&WFDE_PI_LIMIT) s+="; resource limit";
 return s;
}
size_t Model::sample_count() const { return samples_; }
bool Model::set_counts(int n,int m) { if(!valid_count(n)||!valid_count(m))return false; if(n==timeline_count&&m==histogram_count)return true;timeline_count=n;histogram_count=m;trim();return true; }
void Model::trim() {
 size_t cap=std::max(timeline_count,histogram_count);
 for(auto& kv:entries) while(kv.second.samples.size()>cap) {kv.second.samples.pop_front();--samples_;++history_evictions;}
 while(samples_>MaxSamples) {
  auto oldest=entries.end();
  for(auto it=entries.begin();it!=entries.end();++it) if(!it->second.samples.empty() && (oldest==entries.end()||it->second.samples.front().packet.commit_ns<oldest->second.samples.front().packet.commit_ns))oldest=it;
  oldest->second.samples.pop_front();--samples_;++history_evictions;
 }
}
void Model::ingest(const Packet& p) {
 if(p.session!=session_) { session_=p.session;sequence_=0;dropped_=0;++epoch; }
 uint64_t gap=sequence_&&p.sequence>sequence_&&p.sequence-sequence_>1?p.sequence-sequence_-1:0;
 uint64_t delta=p.dropped>=dropped_?p.dropped-dropped_:0;
 if(gap||delta) {
  uint64_t missing=std::max(gap,delta);lost=missing>UINT64_MAX-lost?UINT64_MAX:lost+missing;
  ++epoch;for(auto& kv:entries)kv.second.metadata_known=false;
 }
 sequence_=p.sequence;dropped_=p.dropped;
 if(!p.surface_id)return;
 Key key={p.session,p.surface_id};
 auto it=entries.find(key);
 if(it==entries.end()) {
  if(entries.size()>=MaxEntries) {
   ++entry_loss;
   auto dead=std::find_if(entries.begin(),entries.end(),[](auto& kv){return !kv.second.alive;});
   if(dead==entries.end())return;
   samples_-=dead->second.samples.size();history_evictions+=dead->second.samples.size();entries.erase(dead);
  }
  it=entries.emplace(key,Entry{}).first;it->second.metadata=p;
 }
 auto& e=it->second;
 if(p.type==WFDE_PI_SURFACE) {e.metadata=p;e.alive=true;e.metadata_known=true;}
 if(p.type==WFDE_PI_DESTROY)e.alive=false;
 if(p.type==WFDE_PI_COMMIT) {
  auto position=std::upper_bound(e.samples.begin(),e.samples.end(),p.commit_ns,[](uint64_t time,const Sample& s){return time<s.packet.commit_ns;});
  e.samples.insert(position,{p,epoch});++samples_;
  if(e.samples.size()>size_t(std::max(timeline_count,histogram_count))){e.samples.pop_front();--samples_;++history_evictions;}
  if(samples_>MaxSamples)trim();
 }
 if(p.type==WFDE_PI_READY) {
  for(auto s=e.samples.rbegin();s!=e.samples.rend();++s) if(s->packet.sample_id==p.sample_id) {s->packet=p;return;}
 }
}
PlotData Model::plot(const Entry& e,int which) const {
 PlotData out;const auto& ordered=e.samples;
 size_t n=ordered.size(), first=n>size_t(timeline_count)?n-timeline_count:0;
 uint64_t last_epoch=0;double nan=std::numeric_limits<double>::quiet_NaN();
 for(size_t i=first;i<n;++i) {
  auto& s=ordered[i]; auto v=metric(s.packet,which);
  if(last_epoch && last_epoch!=s.epoch) {out.time.push_back(double(s.packet.commit_ns)/1e9);out.value.push_back(nan);}
  out.time.push_back(double(s.packet.commit_ns)/1e9);out.value.push_back(v.value_or(nan));if(!v)++out.unknown;last_epoch=s.epoch;
 }
 first=n>size_t(histogram_count)?n-histogram_count:0;
 for(size_t i=first;i<n;++i) {auto v=metric(ordered[i].packet,which);if(v)out.histogram.push_back(*v);}
 return out;
}
std::vector<size_t> histogram_fixture(const std::vector<double>& values,size_t bins,double lo,double hi) {
 if(!bins||bins>MaxCount||!std::isfinite(lo)||!std::isfinite(hi)||hi<=lo)return {};
 std::vector<size_t> counts(bins);
 for(double v:values)if(std::isfinite(v)&&v>=lo&&v<=hi)++counts[std::min(bins-1,size_t((v-lo)/(hi-lo)*bins))];
 return counts;
}
}
