// SPDX-License-Identifier: MIT
#pragma once
#include "performance-inspector.h"
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <vector>
namespace inspector {
using Packet = wfde_inspector_packet;
using Key = std::pair<uint64_t,uint64_t>;
constexpr size_t MaxCount=16384, MaxEntries=4096, MaxSamples=131072;
constexpr uint64_t GraceNs=500000000;
uint64_t monotonic_ns();
bool valid_count(int n);
bool capture_bounds(uint64_t now, double delay, double duration, uint64_t& start, uint64_t& end);
std::optional<double> interval_ms(uint64_t start, uint64_t end);
std::optional<double> metric(const Packet&, int which);
std::string readiness(const Packet&);
std::string classification(const Packet&);
struct Sample { Packet packet{}; uint64_t epoch=0; };
struct Entry { Packet metadata{}; bool alive=true, metadata_known=false; std::deque<Sample> samples; };
struct PlotData { std::vector<double> time, value, histogram; size_t unknown=0; };
class Model {
public:
 std::map<Key,Entry> entries;
 uint64_t lost=0, entry_loss=0, history_evictions=0, epoch=0;
 int timeline_count=240, histogram_count=2048;
 bool set_counts(int n,int m);
 void ingest(const Packet&);
 PlotData plot(const Entry&,int which) const;
 size_t sample_count() const;
private:
 uint64_t session_=0, sequence_=0, dropped_=0;
 size_t samples_=0;
 void trim();
};
std::vector<size_t> histogram_fixture(const std::vector<double>& values, size_t bins, double lo, double hi);
}
