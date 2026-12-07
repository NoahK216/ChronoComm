#include "clock_calibration.hpp"
#include <cassert>
#include <cmath>
#include <iostream>

// Four real nodes with >=2 ranks each exercise duplicate/reverse node edges,
// leaders that are not payload endpoints, intra-node edges, and parallel stages.
int main(int argc,char **argv) {
  MPI_Init(&argc,&argv);
  int rank=0,size=0;MPI_Comm_rank(MPI_COMM_WORLD,&rank);MPI_Comm_size(MPI_COMM_WORLD,&size);
  MPI_Comm local;MPI_Comm_split_type(MPI_COMM_WORLD,MPI_COMM_TYPE_SHARED,rank,MPI_INFO_NULL,&local);
  int leader=0;MPI_Allreduce(&rank,&leader,1,MPI_INT,MPI_MIN,local);
  int local_rank=0,local_size=0;
  MPI_Comm_rank(local,&local_rank);MPI_Comm_size(local,&local_size);
  // A common host clock must be consistent with zero offset within the
  // selected local ping-pong's causal interval. Do not infer this from hostname.
  for (int peer=1;peer<local_size;++peer) {
    TimeLine local_clock;
    if (local_rank==0) local_clock=clock_exchange(true,peer,local,128);
    else if (local_rank==peer) clock_exchange(false,0,local,128);
    if (local_rank==0) {
      assert(std::abs(local_clock.offset_s)<=local_clock.rtt_s/2+MPI_Wtick());
      std::cout<<"Host leader "<<rank<<" local clock agrees with zero: offset_ns="
               <<local_clock.offset_s*1e9<<" half_rtt_ns="<<local_clock.rtt_s*5e8<<'\n';
    }
    MPI_Barrier(local);
  }
  std::vector<int> leaders(size);MPI_Allgather(&leader,1,MPI_INT,leaders.data(),1,MPI_INT,MPI_COMM_WORLD);
  std::map<int,std::vector<int>> members;
  for (int r=0;r<size;++r) members[leaders[r]].push_back(r);
  assert(members.size()==4);
  std::vector<std::vector<int>> nodes;
  for (const auto &entry:members) {assert(entry.second.size()>=2);nodes.push_back(entry.second);}
  const std::vector<ClockEdge> edges{{nodes[0][1],nodes[1][1]}, {nodes[0][0],nodes[1][0]},
                                   {nodes[1][1],nodes[0][1]}, {nodes[0][0],nodes[0][1]},
                                   {nodes[2][1],nodes[3][0]}, {nodes[3][1],nodes[2][0]},
                                   {nodes[1][0],nodes[2][1]}};
  for (bool per_connection:{false,true}) {
    ClockCalibrationPlan plan(MPI_COMM_WORLD,edges,per_connection,128);
    assert(plan.exchange_count()==(per_connection ? edges.size() : 3));
    if (!per_connection) assert(plan.stage_count()==2);
    const auto before=plan.calibrate();
    std::vector<double> samples(edges.size());
    for (size_t i=0;i<edges.size();++i) {
      if (rank==edges[i].second) samples[i]=MPI_Wtime();
      MPI_Bcast(&samples[i],1,MPI_DOUBLE,edges[i].second,MPI_COMM_WORLD);
    }
    const auto after=plan.calibrate();
    std::map<ClockEdge,TimeLine> canonical;
    for (size_t i=0;i<edges.size();++i) {
      const auto [a,b]=edges[i];
      std::array<double,3> packet{};
      if (rank==a) {
        const auto &c=before[i];packet={c.offset_s,c.timestamp_s,c.rtt_s};
        assert(std::isfinite(c.offset_s) && c.rtt_s>=0 && std::isfinite(c.rtt_s));
        assert(c.timestamp_s<=samples[i] && samples[i]<=after[i].timestamp_s);
        assert(after[i].timestamp_s>c.timestamp_s);
      }
      MPI_Bcast(packet.data(),3,MPI_DOUBLE,a,MPI_COMM_WORLD);
      TimeLine c{packet[0],packet[1],packet[2]};
      if (!per_connection) {
        const int x=leaders[a],y=leaders[b];
        if (x==y) {assert(c.offset_s==0 && c.rtt_s==0);continue;}
        if (x>y) c=reverse_clock(c);
        const ClockEdge pair{std::min(x,y),std::max(x,y)};
        const auto found=canonical.find(pair);
        if (found==canonical.end()) canonical.emplace(pair,c);
        else {
          assert(std::abs(c.offset_s-found->second.offset_s)<1e-10);
          assert(std::abs(c.timestamp_s-found->second.timestamp_s)<1e-10);
          assert(c.rtt_s==found->second.rtt_s);
        }
      }
    }
    if (rank==0) std::cout<<(per_connection ? "Connection" : "Node")
                         <<" calibration passed: exchanges="<<plan.exchange_count()
                         <<" stages="<<plan.stage_count()<<'\n';
  }
  MPI_Comm_free(&local);
  MPI_Finalize();
}
