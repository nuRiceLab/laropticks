/**
 *  File: LArOpticksAna/PhotonTruth.h
 *  Description: Works out which Geant4 particles made the light in an OpHit or OpFlash.
 *
 *  Contributions are ranked by NUMBER OF PHOTONS, not by the energy fractions returned by
 *  cheat::PhotonBackTracker. In larsoft v10_20_00 sim::OpDetBacktrackerRecord::TrackIDsAndEnergies()
 *  does not add up the energy when it merges time ticks, so those fractions only reflect
 *  the first tick of each track. The photon counts are merged correctly.
**/
#ifndef LAROPTICKS_LAROPTICKSANA_PHOTONTRUTH_H
#define LAROPTICKS_LAROPTICKSANA_PHOTONTRUTH_H

#include "lardataobj/Simulation/OpDetBacktrackerRecord.h"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <map>
#include <vector>

namespace laropticks::truth {

  /// Track ID used for photons that cannot be traced to any particle.
  constexpr int kNoTrack = 0;

  /// Geant4 stores light from EM daughters it did not save as -(ID of the saved ancestor).
  inline int SavedTrackID(int id)
  {
    return id == std::numeric_limits<int>::min() ? kNoTrack : std::abs(id);
  }

  /// Photon deposits and their arrival time [ns]. Keyed on the address, so that a deposit
  /// seen by two overlapping OpHits of one flash is counted once.
  using PhotonDeposits = std::map<sim::SDP const*, double>;

  /// Adds the deposits of one optical detector arriving in [start, end] ns.
  inline void CollectDeposits(sim::OpDetBacktrackerRecord const& record,
                              double start,
                              double end,
                              PhotonDeposits& deposits)
  {
    auto const& ticks = record.timePDclockSDPsMap(); // sorted by time
    auto it = std::lower_bound(
      ticks.begin(), ticks.end(), start, [](auto const& tick, double t) { return tick.first < t; });
    for (; it != ticks.end() && it->first <= end; ++it)
      for (sim::SDP const& sdp : it->second)
        deposits.emplace(&sdp, it->first);
  }

  /// Light from one particle, or from a set of particles.
  struct Light {
    int trackID = kNoTrack;
    double photons = 0.;
    double energy = 0.; ///< deposited energy these photons stand for [MeV]
    double firstTime = std::numeric_limits<double>::max(); ///< [ns]
    double meanTime = 0.;                                  ///< photon-weighted [ns]
    double x = 0., y = 0., z = 0.; ///< photon-weighted emission point [cm]

    void Add(double n, double e, double first, double mean, double px, double py, double pz)
    {
      double const total = photons + n;
      if (total <= 0.) return;
      auto average = [&](double a, double b) { return (a * photons + b * n) / total; };
      meanTime = average(meanTime, mean);
      x = average(x, px);
      y = average(y, py);
      z = average(z, pz);
      firstTime = std::min(firstTime, first);
      energy += e;
      photons = total;
    }
    void Add(Light const& o)
    {
      Add(o.photons, o.energy, o.firstTime, o.meanTime, o.x, o.y, o.z);
    }
  };

  struct LightSummary {
    Light total;
    std::vector<Light> byTrack; ///< most photons first
  };

  /// Sorts by photons, breaking ties by track ID so that the output is reproducible.
  inline LightSummary Summarize(std::map<int, Light> const& lightByTrack)
  {
    LightSummary summary;
    for (auto const& [id, light] : lightByTrack) {
      summary.total.Add(light);
      summary.byTrack.push_back(light);
      summary.byTrack.back().trackID = id;
    }
    std::stable_sort(summary.byTrack.begin(),
                     summary.byTrack.end(),
                     [](Light const& a, Light const& b) { return a.photons > b.photons; });
    return summary;
  }

  inline LightSummary Summarize(PhotonDeposits const& deposits)
  {
    std::map<int, Light> byTrack;
    for (auto const& [sdp, time] : deposits)
      byTrack[SavedTrackID(sdp->trackID)].Add(
        sdp->numPhotons, sdp->energy, time, time, sdp->x, sdp->y, sdp->z);
    return Summarize(byTrack);
  }

  /// Regroups a summary, e.g. from particle to the "eve" particle that started its EM shower.
  template <typename IDMap>
  LightSummary Regroup(LightSummary const& in, IDMap&& newID)
  {
    std::map<int, Light> grouped;
    for (Light const& light : in.byTrack)
      grouped[light.trackID == kNoTrack ? kNoTrack : newID(light.trackID)].Add(light);
    return Summarize(grouped);
  }

} // namespace laropticks::truth

#endif
