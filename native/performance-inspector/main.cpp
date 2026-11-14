// SPDX-License-Identifier: MIT
#include "ipc.hpp"
#include "recorder.hpp"
#include "plot.hpp"
#include <SDL3/SDL.h>
#include "imgui.h"
#include "implot.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unistd.h>
using namespace inspector;
static const char* Metrics[]={"Client response: callback -> buffer commit","Callback -> observed buffer ready","Buffer commit -> observed ready"};
static void value_cell(std::optional<double> v) { if(v)ImGui::Text("%.3f ms",*v);else ImGui::TextDisabled("unknown"); }
int main(int argc,char** argv) {
 bool smoke=argc==3&&!strcmp(argv[1],"--smoke-seconds");
 double smoke_seconds=smoke?strtod(argv[2],nullptr):0;
 if(argc!=1&&(!smoke||!std::isfinite(smoke_seconds)||smoke_seconds<=0||smoke_seconds>120)){fprintf(stderr,"Usage: performance-inspector [--smoke-seconds 1..120]\n");return 2;}
 Ipc ipc;if(!ipc.connect_inherited()){fprintf(stderr,"%s\n",ipc.status.c_str());return 1;}
 SDL_SetHint(SDL_HINT_VIDEO_DRIVER,"wayland");
 SDL_SetHint(SDL_HINT_APP_ID,"labwc-performance-inspector");
 SDL_SetHint(SDL_HINT_VIDEO_WAYLAND_PREFER_LIBDECOR,"0");
 SDL_SetHint(SDL_HINT_VIDEO_WAYLAND_ALLOW_LIBDECOR,"0");
 if(!SDL_Init(SDL_INIT_VIDEO)){fprintf(stderr,"SDL_Init: %s\n",SDL_GetError());return 1;}
 if(!SDL_GetCurrentVideoDriver()||strcmp(SDL_GetCurrentVideoDriver(),"wayland")){fprintf(stderr,"Native Wayland driver required\n");SDL_Quit();return 1;}
 auto window=SDL_CreateWindow("Performance Inspector",1120,920,SDL_WINDOW_RESIZABLE|SDL_WINDOW_HIGH_PIXEL_DENSITY);
 auto renderer=window?SDL_CreateRenderer(window,nullptr):nullptr;
 if(!window||!renderer){fprintf(stderr,"SDL window/renderer: %s\n",SDL_GetError());if(window)SDL_DestroyWindow(window);SDL_Quit();return 1;}
 fprintf(stderr,"driver=%s renderer=%s app_id=labwc-performance-inspector SDL=%d\n",SDL_GetCurrentVideoDriver(),SDL_GetRendererName(renderer),SDL_GetVersion());
 IMGUI_CHECKVERSION();ImGui::CreateContext();ImPlot::CreateContext();ImGui::GetIO().IniFilename=nullptr;
 bool sdl_backend=ImGui_ImplSDL3_InitForSDLRenderer(window,renderer);
 bool render_backend=sdl_backend&&ImGui_ImplSDLRenderer3_Init(renderer);
 if(!render_backend){fprintf(stderr,"ImGui backend initialization failed: %s\n",SDL_GetError());if(sdl_backend)ImGui_ImplSDL3_Shutdown();ImPlot::DestroyContext();ImGui::DestroyContext();SDL_DestroyRenderer(renderer);SDL_DestroyWindow(window);SDL_Quit();return 1;}
 Model model;Recorder recorder;Key selected{};int which=0,n=240,m=2048;double delay=0,duration=10;
 char path[1024];snprintf(path,sizeof path,"/tmp/labwc-inspector-%llu.csv",static_cast<unsigned long long>(monotonic_ns()));
 if(smoke)fprintf(stderr,"mock_smoke_capture_path=%s\n",path);
 int logged_n=-1,logged_m=-1,logged_metric=-1;double logged_delay=-1,logged_duration=-1;
 bool run=true,connected=true;uint64_t boot=monotonic_ns(),next_frame=0;
 auto event=[&](const SDL_Event& e){ImGui_ImplSDL3_ProcessEvent(&e);if(e.type==SDL_EVENT_QUIT||(e.type==SDL_EVENT_WINDOW_CLOSE_REQUESTED&&e.window.windowID==SDL_GetWindowID(window)))run=false;};
 while(run) {
  SDL_Event e;while(SDL_PollEvent(&e))event(e);
  recorder.tick(monotonic_ns());
  uint64_t budget=monotonic_ns();
  for(int i=0;connected&&i<2048&&monotonic_ns()-budget<4000000;++i){Packet p{};int r=ipc.receive(p);if(!r)break;if(r<0){connected=false;close(ipc.fd);ipc.fd=-1;recorder.stop(monotonic_ns(),true);break;}uint64_t arrival=monotonic_ns();model.ingest(p);recorder.ingest(p,arrival);}
  uint64_t now=monotonic_ns();recorder.tick(now);
  if(smoke&&double(now-boot)/1e9>=smoke_seconds)run=false;
  if(now>=next_frame) {
   next_frame=now+100000000; // Fixed 10Hz GUI, independent event timestamps and recorder.
   ImGui_ImplSDLRenderer3_NewFrame();ImGui_ImplSDL3_NewFrame();ImGui::NewFrame();
   ImGui::SetNextWindowPos(ImVec2(0,0));ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
   ImGui::Begin("Inspector",nullptr,ImGuiWindowFlags_NoDecoration|ImGuiWindowFlags_NoMove|ImGuiWindowFlags_NoSavedSettings);
   ImGui::TextUnformatted("Client response and observed buffer readiness (not GPU execution time)");
   ImGui::TextWrapped("%s | all surfaces, including nonview clients | GUI refresh 10 Hz",ipc.status.c_str());
   ImGui::Text("Loss: telemetry %llu; entry cap %llu; history evictions %llu; retained %zu/%zu samples; %zu/%zu surfaces",(unsigned long long)model.lost,(unsigned long long)model.entry_loss,(unsigned long long)model.history_evictions,model.sample_count(),MaxSamples,model.entries.size(),MaxEntries);
   ImGui::TextWrapped("Observer effect: this inspector is itself a client and can affect workload. Unknown/unpaired values are gaps, never zero. PID/title are metadata, not identity.");
   ImGui::SetNextItemWidth(140);ImGui::InputInt("Timeline N (observations)",&n);ImGui::SameLine();ImGui::SetNextItemWidth(140);ImGui::InputInt("Histogram M (samples, not bins)",&m);
   if(valid_count(n)&&valid_count(m))model.set_counts(n,m);else ImGui::TextColored(ImVec4(1,.4f,.2f,1),"N and M must be 1..16384; previous valid values retained.");
   ImGui::SetNextItemWidth(500);ImGui::Combo("Metric",&which,Metrics,3);
   if(ImGui::BeginTable("All clients and surfaces",6,ImGuiTableFlags_ScrollY|ImGuiTableFlags_Borders|ImGuiTableFlags_RowBg,ImVec2(0,185))) {
    ImGui::TableSetupColumn("Session / client / surface");ImGui::TableSetupColumn("View / state");ImGui::TableSetupColumn("App / title / PID");ImGui::TableSetupColumn("Response");ImGui::TableSetupColumn("Callback -> ready");ImGui::TableSetupColumn("Readiness");ImGui::TableHeadersRow();
    for(auto& kv:model.entries) {
     auto& entry=kv.second;auto& meta=entry.metadata;auto* latest=entry.samples.empty()?nullptr:&entry.samples.back().packet;
     ImGui::TableNextRow();ImGui::TableNextColumn();char label[160];snprintf(label,sizeof label,"%llu / %llu / %llu",(unsigned long long)kv.first.first,(unsigned long long)meta.client_id,(unsigned long long)kv.first.second);
     if(ImGui::Selectable(label,selected==kv.first,ImGuiSelectableFlags_SpanAllColumns))selected=kv.first;
     ImGui::TableNextColumn();ImGui::Text("%llu / %s",(unsigned long long)(entry.metadata_known?meta.view_id:0),entry.alive?"live":"destroyed");
     ImGui::TableNextColumn();if(entry.metadata_known)ImGui::Text("%s / %s / %d",meta.app_id,meta.title,meta.pid);else ImGui::TextDisabled("metadata unavailable (loss / no snapshot)");
     ImGui::TableNextColumn();value_cell(latest?metric(*latest,0):std::optional<double>{});
     ImGui::TableNextColumn();value_cell(latest?metric(*latest,1):std::optional<double>{});
     ImGui::TableNextColumn();ImGui::TextUnformatted(latest?readiness(*latest).c_str():"no samples");
    }ImGui::EndTable();
   }
   if(selected==Key{}&&!model.entries.empty())selected=model.entries.begin()->first;
   auto it=model.entries.find(selected);
   if(it!=model.entries.end()) {
    auto data=model.plot(it->second,which);
    if(!it->second.samples.empty())ImGui::TextWrapped("Selected: %s; %s",classification(it->second.samples.back().packet).c_str(),readiness(it->second.samples.back().packet).c_str());
    ImGui::Text("Latest %d observations: %zu unknown; histogram uses %zu known of latest %d samples",model.timeline_count,data.unknown,data.histogram.size(),model.histogram_count);
    if(ImPlot::BeginPlot("Filled latest-N timeline",ImVec2(-1,185))) {
     ImPlot::SetupAxes("Commit timestamp (CLOCK_MONOTONIC seconds)","Interval (ms)",ImPlotAxisFlags_AutoFit,ImPlotAxisFlags_AutoFit);
     plot_timeline(data);
     ImPlot::EndPlot();
    }
    if(data.time.size()<2)ImGui::TextDisabled("Need at least two observations for filled timeline.");
    if(ImPlot::BeginPlot("Latest-M sample histogram",ImVec2(-1,150))) {
     ImPlot::SetupAxes("Interval (ms)","Sample count",ImPlotAxisFlags_AutoFit,ImPlotAxisFlags_AutoFit);
     if(!data.histogram.empty())ImPlot::PlotHistogram("Count",data.histogram.data(),int(data.histogram.size()),ImPlotBin_Sturges);
     ImPlot::EndPlot();
    }
   }else ImGui::TextDisabled("Waiting for surface metadata / samples.");
   ImGui::Separator();ImGui::InputText("CSV path (new file only, mode 0600)",path,sizeof path);
   ImGui::SetNextItemWidth(120);ImGui::InputDouble("Delay L (s)",&delay);ImGui::SameLine();ImGui::SetNextItemWidth(120);ImGui::InputDouble("Duration K (s)",&duration);
   if(smoke&&(logged_n!=n||logged_m!=m||logged_metric!=which||logged_delay!=delay||logged_duration!=duration)) {
    fprintf(stderr,"smoke_controls n=%d m=%d metric=%d delay=%.3f duration=%.3f\n",n,m,which,delay,duration);
    logged_n=n;logged_m=m;logged_metric=which;logged_delay=delay;logged_duration=duration;
   }
   auto state=recorder.state();bool active=state==Recorder::State::Armed||state==Recorder::State::Recording||state==Recorder::State::Draining;
   ImGui::BeginDisabled(active);if(ImGui::Button("Arm ALL clients / both metrics"))recorder.arm(path,delay,duration,monotonic_ns(),model);ImGui::EndDisabled();
   if(active){ImGui::SameLine();if(ImGui::Button("Stop"))recorder.stop(monotonic_ns());ImGui::SameLine();if(ImGui::Button("Cancel"))recorder.stop(monotonic_ns(),true);}
   ImGui::TextWrapped("Capture: %s | %s",path,recorder.status().c_str());
   if(active)ImGui::Text("%s %.3f s; commit-selected [start,end), late READY drain <=500 ms",now<recorder.start?"Starts in":"Ends in",now<recorder.start?double(recorder.start-now)/1e9:now<recorder.end?double(recorder.end-now)/1e9:0.0);
   ImGui::End();ImGui::Render();SDL_SetRenderDrawColor(renderer,20,22,25,255);SDL_RenderClear(renderer);ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(),renderer);SDL_RenderPresent(renderer);
  }
  SDL_Event waited;if(SDL_WaitEventTimeout(&waited,10))event(waited);
 }
 recorder.finish();ImGui_ImplSDLRenderer3_Shutdown();ImGui_ImplSDL3_Shutdown();ImPlot::DestroyContext();ImGui::DestroyContext();SDL_DestroyRenderer(renderer);SDL_DestroyWindow(window);SDL_Quit();return 0;
}
