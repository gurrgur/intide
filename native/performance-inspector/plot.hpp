// SPDX-License-Identifier: MIT
#pragma once
#include "model.hpp"
#include "implot.h"
#include <cmath>
namespace inspector {
// Unknown observations and loss separators break shaded geometry, not only lines.
inline size_t plot_timeline(const PlotData& data) {
 ImPlotSpec fill;fill.FillAlpha=.45f;
 size_t runs=0,i=0;
 while(i<data.time.size()) {
  while(i<data.time.size()&&(!std::isfinite(data.time[i])||!std::isfinite(data.value[i])))++i;
  size_t first=i;
  while(i<data.time.size()&&std::isfinite(data.time[i])&&std::isfinite(data.value[i]))++i;
  if(i-first<2)continue;
  ImPlot::PlotShaded("Interval",data.time.data()+first,data.value.data()+first,int(i-first),0.0,fill);
  ImPlot::PlotLine("Interval",data.time.data()+first,data.value.data()+first,int(i-first));
  ++runs;
 }
 return runs;
}
}
