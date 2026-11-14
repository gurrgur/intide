// SPDX-License-Identifier: MIT
#pragma once
#include "model.hpp"
#include <condition_variable>
#include <mutex>
#include <set>
#include <thread>
namespace inspector {
std::string csv_escape(const std::string&);
std::string csv_row(const Packet&,const std::string& kind,const std::string& status);
class Recorder {
public:
 enum class State {Idle,Armed,Recording,Draining,Complete,Cancelled,Error};
 Recorder()=default;
 ~Recorder();
 Recorder(const Recorder&)=delete;
 Recorder& operator=(const Recorder&)=delete;
 bool arm(const std::string& path,double delay,double duration,uint64_t now,const Model&);
 void ingest(const Packet&,uint64_t arrival_ns);
 void tick(uint64_t now);
 void stop(uint64_t now,bool cancel=false);
 void finish();
 State state() const;
 std::string status() const;
 uint64_t start=0,end=0;
 uint64_t queue_loss() const;
private:
 friend struct RecorderTestAccess;
 using SampleKey=std::tuple<uint64_t,uint64_t,uint64_t>;
 mutable std::mutex mutex_;
 std::condition_variable cv_;
 std::deque<std::string> queue_;
 std::thread writer_;
 int fd_=-1;
 bool closing_=false,writer_done_=true;
 State state_=State::Idle;
 std::string error_,final_row_;
 uint64_t lost_=0, late_=0;
 std::map<SampleKey,Packet> pending_;
 uint64_t session_=0,sequence_=0,dropped_=0;
 static constexpr size_t QueueLimit=8192;
 bool enqueue(std::string);
 void worker(std::string path);
 void close_capture(State,const std::string&);
};
}
