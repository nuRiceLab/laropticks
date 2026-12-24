/**
 *  Class: LArOpticksAna
 *  Plugin Type: analyzer
 *  File: laropticks/LArOpticksAna/LArOpticksAna_module.cc
 *  Experiment: DUNE
 *  Description: Flat TTree with the photon detector system (OpHits, OpFlashes and the photons
 *  simulated by Opticks), the Pandora reconstruction (PFParticles, vertices, tracks, showers)
 *  and the Geant4 truth behind each of them.
 *
 *  Trees:
 *   - anatree : one entry per event. Every branch is a number or a std::vector of numbers.
 *               Branches sharing a prefix (flash_, trk_, ...) are parallel arrays.
 *   - opdets  : one entry per optical detector (geometry), filled once per job.
 *
 *  Conventions:
 *   - Lengths in cm, momenta and energies of particles in GeV, deposited energies in MeV.
 *   - Reconstructed optical times in us, true times in ns, as in LArSoft.
 *   - *_index branches are positions in another array of the same event; -1 means "none".
 *   - *_true_trackid is a Geant4 track ID (match it to mcpart_trackid); 0 means "none".
 *   - *_true_eve* refers to the particle that started the EM shower, or the particle itself.
**/

// LArSoft
#include "larcore/Geometry/Geometry.h"
#include "larcore/Geometry/WireReadout.h"
#include "larcorealg/Geometry/GeometryCore.h"
#include "larcorealg/Geometry/OpDetGeo.h"
#include "larcorealg/Geometry/WireReadoutGeom.h"
#include "lardata/DetectorInfoServices/DetectorClocksService.h"
#include "lardataobj/AnalysisBase/Calorimetry.h"
#include "lardataobj/AnalysisBase/ParticleID.h"
#include "lardataobj/RawData/OpDetWaveform.h"
#include "lardataobj/RecoBase/Hit.h"
#include "lardataobj/RecoBase/OpFlash.h"
#include "lardataobj/RecoBase/OpHit.h"
#include "lardataobj/RecoBase/OpWaveform.h"
#include "lardataobj/RecoBase/PFParticle.h"
#include "lardataobj/RecoBase/PFParticleMetadata.h"
#include "lardataobj/RecoBase/Shower.h"
#include "lardataobj/RecoBase/SpacePoint.h"
#include "lardataobj/RecoBase/Track.h"
#include "lardataobj/RecoBase/Vertex.h"
#include "lardataobj/Simulation/OpDetBacktrackerRecord.h"
#include "lardataobj/Simulation/SimEnergyDeposit.h"
#include "larsim/MCCheater/BackTrackerService.h"
#include "larsim/MCCheater/ParticleInventoryService.h"
#include "larsim/MCCheater/PhotonBackTrackerService.h"
#include "nusimdata/SimulationBase/MCNeutrino.h"
#include "nusimdata/SimulationBase/MCParticle.h"
#include "nusimdata/SimulationBase/MCTruth.h"

// art
#include "art/Framework/Core/EDAnalyzer.h"
#include "art/Framework/Core/ModuleMacros.h"
#include "art/Framework/Principal/Event.h"
#include "art/Framework/Principal/Handle.h"
#include "art/Framework/Services/Registry/ServiceHandle.h"
#include "art_root_io/TFileService.h"
#include "canvas/Persistency/Common/FindManyP.h"
#include "canvas/Persistency/Common/Ptr.h"
#include "canvas/Utilities/InputTag.h"
#include "cetlib_except/exception.h"
#include "fhiclcpp/types/Atom.h"
#include "fhiclcpp/types/Comment.h"
#include "fhiclcpp/types/Name.h"
#include "messagefacility/MessageLogger/MessageLogger.h"

// ROOT
#include "TTree.h"

// laropticks
#include "PhotonTruth.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace laropticks {

  class LArOpticksAna : public art::EDAnalyzer {
  public:
    struct Config {
      using Name = fhicl::Name;
      using Comment = fhicl::Comment;
      using Tag = fhicl::Atom<art::InputTag>;

      Tag GeneratorLabel{Name("GeneratorLabel"),
                         Comment("simb::MCTruth of the main generator. Its entries come first; "
                                 "those of any other generator (cosmics, ...) follow"),
                         "generator"};
      Tag G4Label{Name("G4Label"), Comment("simb::MCParticle"), "largeant"};
      Tag OpHitLabel{Name("OpHitLabel"), Comment("recob::OpHit used by the flashes"), "ophitspe"};
      Tag OpFlashLabel{Name("OpFlashLabel"), Comment("recob::OpFlash"), "opflash"};
      Tag PFParticleLabel{Name("PFParticleLabel"),
                          Comment("recob::PFParticle, their vertices and metadata"),
                          "pandora"};
      Tag TrackLabel{Name("TrackLabel"), Comment("recob::Track"), "pandoraTrack"};
      Tag ShowerLabel{Name("ShowerLabel"), Comment("recob::Shower"), "pandoraShower"};
      Tag CaloLabel{Name("CaloLabel"), Comment("anab::Calorimetry of the tracks"), "pandoracalo"};
      Tag PIDLabel{Name("PIDLabel"), Comment("anab::ParticleID of the tracks"), "pandorapid"};
      Tag HitLabel{Name("HitLabel"),
                   Comment("recob::Hit given to Pandora. Only used to compute the completeness"),
                   "hitfd"};
      Tag EdepLabel{Name("EdepLabel"),
                    Comment("sim::SimEnergyDeposit with the number of scintillation photons made"),
                    "IonAndScint"};
      fhicl::Atom<bool> Debug{
        Name("Debug"),
        Comment("Print the size of the optical products and the light left after each stage"),
        false};
      fhicl::Atom<bool> SavePhotons{
        Name("SavePhotons"),
        Comment("Save the sdp_ branches: every photon deposit, per detector, ns and particle"),
        true};
    };
    using Parameters = art::EDAnalyzer::Table<Config>;

    explicit LArOpticksAna(Parameters const& config);

    void beginJob() override;
    void analyze(art::Event const& event) override;
    void endJob() override;

  private:
    /// Energy that each particle deposited in a hit [MeV]
    using EnergyByTrack = std::map<int, double>;

    static constexpr float kNoValue = -999.f;
    static constexpr std::size_t kNPlanes = 3;
    static constexpr std::array<int, 4> kPIDHypotheses{{2212, 13, 211, 321}};

    /// The value on a wire plane, or kNoValue if there is none
    static float OnPlane(std::vector<double> const& values, std::size_t plane)
    {
      return plane < values.size() ? float(values[plane]) : kNoValue;
    }

    // --- The best true match of a reconstructed object ---
    struct TrueMatchBranches {
      std::vector<int> trackID, pdg, mcIndex, eveID, evePdg;
      std::vector<float> purity, completeness, evePurity;
    };

    // --- The light behind an OpHit or OpFlash ---
    struct LightBranches {
      std::vector<int> trackID, pdg, mcIndex, mcTruth, eveID, evePdg;
      std::vector<float> photons, frac, eveFrac, x, y, z;
      std::vector<double> firstTime, meanTime;
    };

    // --- Every particle that contributes light, one entry per (object, particle) ---
    struct LightListBranches {
      std::vector<int> parent, trackID, pdg, mcIndex, eveID;
      std::vector<float> photons, frac, energy, x, y, z;
      std::vector<double> firstTime, meanTime;
    };

    /// Adds a per-event vector branch that is emptied before each event.
    template <typename T>
    void Book(std::string const& name, std::vector<T>& column);
    void Book(std::string const& prefix, TrueMatchBranches& b);
    void Book(std::string const& prefix, LightBranches& b);
    void Book(std::string const& prefix, std::string const& parent, LightListBranches& b);

    void FillOpDetGeometry();
    void FillGenerator(art::Event const& event);
    void FillMCParticles(art::Event const& event);
    void FillSimulatedPhotons();
    void FillScintillation(art::Event const& event);
    void FillWaveforms(art::Event const& event);
    void FillOptical(art::Event const& event);
    void FillPandora(art::Event const& event);

    void Fill(LightBranches& b, truth::LightSummary const& light);
    void Fill(LightListBranches& b, int parent, truth::LightSummary const& light);
    void Fill(TrueMatchBranches& b, std::vector<art::Ptr<recob::Hit>> const& hits);

    /// Adds the photons in the PhotonBackTracker time window of this hit.
    void CollectDeposits(recob::OpHit const& hit, truth::PhotonDeposits& deposits) const;
    EnergyByTrack const& HitEnergies(art::Ptr<recob::Hit> const& hit);

    int EveID(int trackID) const;
    int PDG(int trackID) const;
    int MCIndex(int trackID) const;

    /// Fetches a collection. Warns once per job, and gives an invalid handle, if it is missing.
    template <typename T>
    art::Handle<std::vector<T>> Get(art::Event const& event, art::InputTag const& tag);
    void WarnOnce(std::string const& message);

    /// Debug printout. PrintSizes prints one line per collection of T, whatever its label.
    void PrintEvent(art::Event const& event);
    void PrintGeometryFile() const;
    template <typename T>
    void PrintSizes(art::Event const& event, std::string const& type) const;

    art::InputTag const fGeneratorLabel, fG4Label, fOpHitLabel, fOpFlashLabel, fPFParticleLabel,
      fTrackLabel, fShowerLabel, fCaloLabel, fPIDLabel, fHitLabel, fEdepLabel;
    bool const fDebug;
    bool const fSavePhotons;

    TTree* fTree = nullptr;
    TTree* fOpDetTree = nullptr;
    std::vector<std::function<void()>> fClearColumns;
    std::set<std::string> fWarnings;
    bool fGeometrySaved = false;

    // --- Working data of the current event ---
    bool fHasTruth = false;
    std::map<int, std::vector<art::Ptr<sim::OpDetBacktrackerRecord>>> fPhotonRecords; ///< by OpDet
    double fPhotonDelay = 0.; ///< [ns]
    std::optional<detinfo::DetectorClocksData> fClocks;
    std::map<int, int> fMCIndexByTrackID;
    std::map<art::Ptr<simb::MCTruth>, int> fTruthIndex; ///< position in the mctruth_ branches
    std::map<art::Ptr<recob::Hit>, EnergyByTrack> fHitEnergies;
    EnergyByTrack fTotalHitEnergy; ///< summed over all the hits of the event

    // --- Event ---
    int fRun, fSubRun, fEvent;
    bool fIsData;
    double fTriggerTime, fBeamTime;

    // --- Optical detector geometry (opdets tree) ---
    int fGeoOpDet, fGeoNChannels;
    double fGeoX, fGeoY, fGeoZ, fGeoLength, fGeoWidth, fGeoHeight;

    // --- Generator ---
    std::vector<std::string> fTruthLabel;
    std::vector<int> fTruthOrigin, fTruthNParticles, fNuPdg, fNuCCNC, fNuMode, fNuInteraction,
      fNuTarget, fNuLeptonPdg;
    std::vector<float> fNuE, fNuVx, fNuVy, fNuVz, fNuW, fNuX, fNuY, fNuQ2, fNuLeptonE;
    std::vector<double> fNuT;

    // --- MCParticles ---
    std::vector<int> fMCTrackID, fMCPdg, fMCMother, fMCEve, fMCStatus, fMCTruthIndex,
      fMCNDaughters;
    std::vector<std::string> fMCProcess, fMCEndProcess;
    std::vector<float> fMCStartX, fMCStartY, fMCStartZ, fMCEndX, fMCEndY, fMCEndZ, fMCPx, fMCPy,
      fMCPz, fMCE, fMCMass, fMCEndE, fMCLength, fMCPhotons;
    std::vector<double> fMCStartT, fMCEndT;

    // --- Photons simulated by Opticks ---
    LightListBranches fOpDetLight;
    std::vector<int> fSdpOpDet, fSdpTrackID;
    std::vector<float> fSdpPhotons, fSdpEnergy, fSdpX, fSdpY, fSdpZ;
    std::vector<double> fSdpTime;

    // --- Light left after each stage. kNoValue if the input file does not have that product ---
    double fEdepN, fEdepEnergy, fPhotonsMade, fPhotonsMadeFast, fPhotonsMadeSlow, fPhotonsArrived;

    // --- Optical waveforms: digitized (raw), and the part of them that was deconvolved ---
    std::vector<int> fWfChannel, fWfOpDet, fWfNSamples, fWfDecoSamples;
    std::vector<double> fWfStart, fWfPeakTime;
    std::vector<float> fWfBaseline, fWfPeak, fWfDecoPeak;

    /// Number of events that still have something after each stage, for the summary of the job
    struct {
      int events = 0, edeps = 0, arrived = 0, waveforms = 0, hits = 0, flashes = 0;
      double photonsMade = 0., photonsArrived = 0., nWaveforms = 0., nHits = 0., nFlashes = 0.;
    } fJob;

    // --- OpHits ---
    std::vector<int> fHitChannel, fHitOpDet, fHitFrame, fHitFlashIndex;
    std::vector<double> fHitPeakTime, fHitPeakTimeAbs, fHitStartTime;
    std::vector<float> fHitRiseTime, fHitWidth, fHitArea, fHitAmplitude, fHitPE, fHitFastToTotal;
    LightBranches fHitTrue;
    LightListBranches fHitLight;

    // --- OpFlashes ---
    std::vector<int> fFlashFrame, fFlashInBeamFrame, fFlashOnBeamTime, fFlashNHits;
    std::vector<double> fFlashTime, fFlashAbsTime;
    std::vector<float> fFlashTimeWidth, fFlashPE, fFlashFastToTotal, fFlashX, fFlashXWidth,
      fFlashY, fFlashYWidth, fFlashZ, fFlashZWidth;
    std::array<std::vector<float>, kNPlanes> fFlashWireCenter, fFlashWireWidth;
    std::vector<int> fFlashPEFlash, fFlashPEChannel, fFlashPEOpDet;
    std::vector<float> fFlashPEValue;
    LightBranches fFlashTrue;
    LightListBranches fFlashLight;

    // --- Pandora ---
    std::vector<int> fPfpID, fPfpPdg, fPfpParent, fPfpPrimary, fPfpNDaughters, fPfpNSpacePoints,
      fPfpVertex, fPfpTrack, fPfpShower;
    std::vector<float> fPfpTrackScore, fPfpNuScore;

    std::vector<int> fVtxID, fVtxPfp, fVtxIsNu, fVtxNdof;
    std::vector<float> fVtxX, fVtxY, fVtxZ, fVtxChi2;

    std::vector<int> fTrkID, fTrkPfp, fTrkNPoints, fTrkNHits, fTrkNdof;
    std::vector<float> fTrkStartX, fTrkStartY, fTrkStartZ, fTrkEndX, fTrkEndY, fTrkEndZ,
      fTrkStartDirX, fTrkStartDirY, fTrkStartDirZ, fTrkEndDirX, fTrkEndDirY, fTrkEndDirZ,
      fTrkLength, fTrkChi2;
    std::array<std::vector<float>, kNPlanes> fTrkKE, fTrkRange, fTrkPIDA;
    std::array<std::array<std::vector<float>, kPIDHypotheses.size()>, kNPlanes> fTrkPIDChi2;
    TrueMatchBranches fTrkTrue;

    std::vector<int> fShwID, fShwPfp, fShwNHits, fShwBestPlane;
    std::vector<float> fShwStartX, fShwStartY, fShwStartZ, fShwDirX, fShwDirY, fShwDirZ,
      fShwLength, fShwOpenAngle;
    std::array<std::vector<float>, kNPlanes> fShwEnergy, fShwMIPEnergy, fShwdEdx;
    TrueMatchBranches fShwTrue;
  };

  //--------------------------------------------------------------------------//
  LArOpticksAna::LArOpticksAna(Parameters const& config)
    : art::EDAnalyzer{config}
    , fGeneratorLabel(config().GeneratorLabel())
    , fG4Label(config().G4Label())
    , fOpHitLabel(config().OpHitLabel())
    , fOpFlashLabel(config().OpFlashLabel())
    , fPFParticleLabel(config().PFParticleLabel())
    , fTrackLabel(config().TrackLabel())
    , fShowerLabel(config().ShowerLabel())
    , fCaloLabel(config().CaloLabel())
    , fPIDLabel(config().PIDLabel())
    , fHitLabel(config().HitLabel())
    , fEdepLabel(config().EdepLabel())
    , fDebug(config().Debug())
    , fSavePhotons(config().SavePhotons())
  {}

  //--------------------------------------------------------------------------//
  template <typename T>
  void LArOpticksAna::Book(std::string const& name, std::vector<T>& column)
  {
    fTree->Branch(name.c_str(), &column);
    fClearColumns.push_back([&column] { column.clear(); });
  }

  void LArOpticksAna::Book(std::string const& prefix, TrueMatchBranches& b)
  {
    Book(prefix + "trackid", b.trackID);
    Book(prefix + "pdg", b.pdg);
    Book(prefix + "mcpart_index", b.mcIndex);
    Book(prefix + "purity", b.purity);
    Book(prefix + "completeness", b.completeness);
    Book(prefix + "evetrackid", b.eveID);
    Book(prefix + "evepdg", b.evePdg);
    Book(prefix + "evepurity", b.evePurity);
  }

  void LArOpticksAna::Book(std::string const& prefix, LightBranches& b)
  {
    Book(prefix + "trackid", b.trackID);
    Book(prefix + "pdg", b.pdg);
    Book(prefix + "mcpart_index", b.mcIndex);
    Book(prefix + "mctruth_index", b.mcTruth);
    Book(prefix + "frac", b.frac);
    Book(prefix + "evetrackid", b.eveID);
    Book(prefix + "evepdg", b.evePdg);
    Book(prefix + "evefrac", b.eveFrac);
    Book(prefix + "nphotons", b.photons);
    Book(prefix + "firsttime", b.firstTime);
    Book(prefix + "meantime", b.meanTime);
    Book(prefix + "x", b.x);
    Book(prefix + "y", b.y);
    Book(prefix + "z", b.z);
  }

  void LArOpticksAna::Book(std::string const& prefix,
                           std::string const& parent,
                           LightListBranches& b)
  {
    Book(prefix + parent, b.parent);
    Book(prefix + "trackid", b.trackID);
    Book(prefix + "pdg", b.pdg);
    Book(prefix + "mcpart_index", b.mcIndex);
    Book(prefix + "evetrackid", b.eveID);
    Book(prefix + "nphotons", b.photons);
    Book(prefix + "frac", b.frac);
    Book(prefix + "energy", b.energy);
    Book(prefix + "firsttime", b.firstTime);
    Book(prefix + "meantime", b.meanTime);
    Book(prefix + "x", b.x);
    Book(prefix + "y", b.y);
    Book(prefix + "z", b.z);
  }

  //--------------------------------------------------------------------------//
  void LArOpticksAna::beginJob()
  {
    art::ServiceHandle<art::TFileService> tfs;

    fOpDetTree = tfs->make<TTree>("opdets", "Optical detector geometry");
    fOpDetTree->Branch("opdet", &fGeoOpDet);
    fOpDetTree->Branch("nchannels", &fGeoNChannels);
    fOpDetTree->Branch("x", &fGeoX);
    fOpDetTree->Branch("y", &fGeoY);
    fOpDetTree->Branch("z", &fGeoZ);
    fOpDetTree->Branch("length", &fGeoLength);
    fOpDetTree->Branch("width", &fGeoWidth);
    fOpDetTree->Branch("height", &fGeoHeight);

    fTree = tfs->make<TTree>("anatree", "Photon detectors, Pandora and truth");
    fTree->Branch("run", &fRun);
    fTree->Branch("subrun", &fSubRun);
    fTree->Branch("event", &fEvent);
    fTree->Branch("isdata", &fIsData);
    fTree->Branch("trigger_time", &fTriggerTime);
    fTree->Branch("beam_time", &fBeamTime);

    // Light: made by IonAndScint, and reaching the optical detectors
    fTree->Branch("light_nedeps", &fEdepN);
    fTree->Branch("light_edep_energy", &fEdepEnergy); // [MeV]
    fTree->Branch("light_photons_made", &fPhotonsMade);
    fTree->Branch("light_photons_made_fast", &fPhotonsMadeFast);
    fTree->Branch("light_photons_made_slow", &fPhotonsMadeSlow);
    fTree->Branch("light_photons_arrived", &fPhotonsArrived);

    // Generator: one entry per simb::MCTruth. The nu_ values are kNoValue if it has no neutrino.
    Book("mctruth_label", fTruthLabel); // module label of its generator
    Book("mctruth_origin", fTruthOrigin);
    Book("mctruth_nparticles", fTruthNParticles);
    Book("nu_pdg", fNuPdg);
    Book("nu_ccnc", fNuCCNC);
    Book("nu_mode", fNuMode);
    Book("nu_interaction", fNuInteraction);
    Book("nu_target", fNuTarget);
    Book("nu_e", fNuE);
    Book("nu_vx", fNuVx);
    Book("nu_vy", fNuVy);
    Book("nu_vz", fNuVz);
    Book("nu_t", fNuT);
    Book("nu_w", fNuW);
    Book("nu_bjorkenx", fNuX);
    Book("nu_inelasticity", fNuY);
    Book("nu_q2", fNuQ2);
    Book("nu_lepton_pdg", fNuLeptonPdg);
    Book("nu_lepton_e", fNuLeptonE);

    // Geant4 particles
    Book("mcpart_trackid", fMCTrackID);
    Book("mcpart_pdg", fMCPdg);
    Book("mcpart_mother", fMCMother);
    Book("mcpart_evetrackid", fMCEve);
    Book("mcpart_status", fMCStatus);
    Book("mcpart_mctruth_index", fMCTruthIndex);
    Book("mcpart_ndaughters", fMCNDaughters);
    Book("mcpart_process", fMCProcess);
    Book("mcpart_endprocess", fMCEndProcess);
    Book("mcpart_startx", fMCStartX);
    Book("mcpart_starty", fMCStartY);
    Book("mcpart_startz", fMCStartZ);
    Book("mcpart_startt", fMCStartT);
    Book("mcpart_endx", fMCEndX);
    Book("mcpart_endy", fMCEndY);
    Book("mcpart_endz", fMCEndZ);
    Book("mcpart_endt", fMCEndT);
    Book("mcpart_px", fMCPx);
    Book("mcpart_py", fMCPy);
    Book("mcpart_pz", fMCPz);
    Book("mcpart_e", fMCE);
    Book("mcpart_mass", fMCMass);
    Book("mcpart_ende", fMCEndE);
    Book("mcpart_length", fMCLength);
    Book("mcpart_nphotons", fMCPhotons); // photons reaching any optical detector

    // Photons reaching the optical detectors, per (detector, particle) and in full detail
    Book("opdet_mc_", "opdet", fOpDetLight);
    if (fSavePhotons) {
      Book("sdp_opdet", fSdpOpDet);
      Book("sdp_trackid", fSdpTrackID);
      Book("sdp_time", fSdpTime);
      Book("sdp_nphotons", fSdpPhotons);
      Book("sdp_energy", fSdpEnergy);
      Book("sdp_x", fSdpX);
      Book("sdp_y", fSdpY);
      Book("sdp_z", fSdpZ);
    }

    // Digitized waveforms. Times in us, as stamped by the digitizer; amplitudes above baseline
    Book("wf_opchannel", fWfChannel);
    Book("wf_opdet", fWfOpDet);
    Book("wf_start", fWfStart);
    Book("wf_nsamples", fWfNSamples);
    Book("wf_baseline", fWfBaseline); // [ADC]
    Book("wf_peak", fWfPeak);         // [ADC]
    Book("wf_peaktime", fWfPeakTime);
    Book("wf_deco_nsamples", fWfDecoSamples); // samples deconvolved, -1 if no deconvolution
    Book("wf_deco_peak", fWfDecoPeak);

    // OpHits
    Book("ophit_opchannel", fHitChannel);
    Book("ophit_opdet", fHitOpDet);
    Book("ophit_flash_index", fHitFlashIndex);
    Book("ophit_peaktime", fHitPeakTime);
    Book("ophit_peaktimeabs", fHitPeakTimeAbs);
    Book("ophit_starttime", fHitStartTime);
    Book("ophit_risetime", fHitRiseTime);
    Book("ophit_frame", fHitFrame);
    Book("ophit_width", fHitWidth);
    Book("ophit_area", fHitArea);
    Book("ophit_amplitude", fHitAmplitude);
    Book("ophit_pe", fHitPE);
    Book("ophit_fasttototal", fHitFastToTotal);
    Book("ophit_true_", fHitTrue);
    Book("ophit_mc_", "ophit_index", fHitLight);

    // OpFlashes
    Book("flash_time", fFlashTime);
    Book("flash_timewidth", fFlashTimeWidth);
    Book("flash_abstime", fFlashAbsTime);
    Book("flash_frame", fFlashFrame);
    Book("flash_inbeamframe", fFlashInBeamFrame);
    Book("flash_onbeamtime", fFlashOnBeamTime);
    Book("flash_pe", fFlashPE);
    Book("flash_fasttototal", fFlashFastToTotal);
    Book("flash_x", fFlashX);
    Book("flash_xwidth", fFlashXWidth);
    Book("flash_y", fFlashY);
    Book("flash_ywidth", fFlashYWidth);
    Book("flash_z", fFlashZ);
    Book("flash_zwidth", fFlashZWidth);
    for (std::size_t p = 0; p < kNPlanes; ++p) {
      std::string const plane = "_plane" + std::to_string(p);
      Book("flash_wirecenter" + plane, fFlashWireCenter[p]);
      Book("flash_wirewidth" + plane, fFlashWireWidth[p]);
    }
    Book("flash_nhits", fFlashNHits);
    Book("flash_true_", fFlashTrue);
    Book("flash_mc_", "flash_index", fFlashLight);
    Book("flashpe_flash_index", fFlashPEFlash);
    Book("flashpe_opchannel", fFlashPEChannel);
    Book("flashpe_opdet", fFlashPEOpDet);
    Book("flashpe_pe", fFlashPEValue);

    // PFParticles
    Book("pfp_id", fPfpID);
    Book("pfp_pdg", fPfpPdg);
    Book("pfp_parent_id", fPfpParent);
    Book("pfp_isprimary", fPfpPrimary);
    Book("pfp_ndaughters", fPfpNDaughters);
    Book("pfp_nspacepoints", fPfpNSpacePoints);
    Book("pfp_trackscore", fPfpTrackScore);
    Book("pfp_nuscore", fPfpNuScore);
    Book("pfp_vtx_index", fPfpVertex);
    Book("pfp_trk_index", fPfpTrack);
    Book("pfp_shw_index", fPfpShower);

    // Vertices
    Book("vtx_id", fVtxID);
    Book("vtx_pfp_index", fVtxPfp);
    Book("vtx_isnu", fVtxIsNu);
    Book("vtx_x", fVtxX);
    Book("vtx_y", fVtxY);
    Book("vtx_z", fVtxZ);
    Book("vtx_chi2", fVtxChi2);
    Book("vtx_ndof", fVtxNdof);

    // Tracks
    Book("trk_id", fTrkID);
    Book("trk_pfp_index", fTrkPfp);
    Book("trk_npoints", fTrkNPoints);
    Book("trk_nhits", fTrkNHits);
    Book("trk_startx", fTrkStartX);
    Book("trk_starty", fTrkStartY);
    Book("trk_startz", fTrkStartZ);
    Book("trk_endx", fTrkEndX);
    Book("trk_endy", fTrkEndY);
    Book("trk_endz", fTrkEndZ);
    Book("trk_startdirx", fTrkStartDirX);
    Book("trk_startdiry", fTrkStartDirY);
    Book("trk_startdirz", fTrkStartDirZ);
    Book("trk_enddirx", fTrkEndDirX);
    Book("trk_enddiry", fTrkEndDirY);
    Book("trk_enddirz", fTrkEndDirZ);
    Book("trk_length", fTrkLength);
    Book("trk_chi2", fTrkChi2);
    Book("trk_ndof", fTrkNdof);
    for (std::size_t p = 0; p < kNPlanes; ++p) {
      std::string const plane = "_plane" + std::to_string(p);
      Book("trk_ke" + plane, fTrkKE[p]);
      Book("trk_range" + plane, fTrkRange[p]);
      Book("trk_pida" + plane, fTrkPIDA[p]);
      for (std::size_t h = 0; h < kPIDHypotheses.size(); ++h)
        Book("trk_chi2pid" + std::to_string(kPIDHypotheses[h]) + plane, fTrkPIDChi2[p][h]);
    }
    Book("trk_true_", fTrkTrue);

    // Showers
    Book("shw_id", fShwID);
    Book("shw_pfp_index", fShwPfp);
    Book("shw_nhits", fShwNHits);
    Book("shw_startx", fShwStartX);
    Book("shw_starty", fShwStartY);
    Book("shw_startz", fShwStartZ);
    Book("shw_dirx", fShwDirX);
    Book("shw_diry", fShwDirY);
    Book("shw_dirz", fShwDirZ);
    Book("shw_length", fShwLength);
    Book("shw_openangle", fShwOpenAngle);
    Book("shw_bestplane", fShwBestPlane);
    for (std::size_t p = 0; p < kNPlanes; ++p) {
      std::string const plane = "_plane" + std::to_string(p);
      Book("shw_energy" + plane, fShwEnergy[p]);
      Book("shw_mipenergy" + plane, fShwMIPEnergy[p]);
      Book("shw_dedx" + plane, fShwdEdx[p]);
    }
    Book("shw_true_", fShwTrue);
  }

  //--------------------------------------------------------------------------//
  void LArOpticksAna::analyze(art::Event const& event)
  {
    if (!fGeometrySaved) FillOpDetGeometry();

    for (auto const& clear : fClearColumns)
      clear();
    fPhotonRecords.clear();
    fMCIndexByTrackID.clear();
    fTruthIndex.clear();
    fHitEnergies.clear();
    fTotalHitEnergy.clear();

    fClocks.emplace(art::ServiceHandle<detinfo::DetectorClocksService const>()->DataFor(event));
    fRun = event.run();
    fSubRun = event.subRun();
    fEvent = event.event();
    fIsData = event.isRealData();
    fTriggerTime = fClocks->TriggerTime();
    fBeamTime = fClocks->BeamGateTime();

    fHasTruth = !fIsData;
    if (fHasTruth) {
      art::ServiceHandle<cheat::PhotonBackTrackerService> photonBackTracker;
      fPhotonDelay = photonBackTracker->GetDelay();
      for (auto const& record : photonBackTracker->OpDetBTRs())
        fPhotonRecords[record->OpDetNum()].push_back(record);
      if (fPhotonRecords.empty())
        WarnOnce("PhotonBackTracker found no sim::OpDetBacktrackerRecord. Set "
                 "services.PhotonBackTrackerService.PhotonBackTracker.G4ModuleLabels to the "
                 "label of the optical simulation. All the photon truth will be empty.");
      FillGenerator(event);
      FillMCParticles(event);
      FillSimulatedPhotons();
    }
    FillScintillation(event);
    FillWaveforms(event);
    FillOptical(event);
    FillPandora(event);

    ++fJob.events;
    if (fPhotonsMade > 0.) ++fJob.edeps;
    if (fPhotonsArrived > 0.) ++fJob.arrived;
    if (!fWfChannel.empty()) ++fJob.waveforms;
    if (!fHitChannel.empty()) ++fJob.hits;
    if (!fFlashTime.empty()) ++fJob.flashes;
    fJob.photonsMade += std::max(0., fPhotonsMade);
    fJob.photonsArrived += std::max(0., fPhotonsArrived);
    fJob.nWaveforms += fWfChannel.size();
    fJob.nHits += fHitChannel.size();
    fJob.nFlashes += fFlashTime.size();
    if (fDebug) PrintEvent(event);

    fTree->Fill();
  }

  //--------------------------------------------------------------------------//
  void LArOpticksAna::FillOpDetGeometry()
  {
    auto const& geometry = *art::ServiceHandle<geo::Geometry const>();
    auto const& readout = art::ServiceHandle<geo::WireReadout const>()->Get();
    for (unsigned int i = 0; i < geometry.NOpDets(); ++i) {
      geo::OpDetGeo const& opDet = geometry.OpDetGeoFromOpDet(i);
      auto const center = opDet.GetCenter();
      fGeoOpDet = i;
      fGeoNChannels = readout.NOpHardwareChannels(i);
      fGeoX = center.X();
      fGeoY = center.Y();
      fGeoZ = center.Z();
      fGeoLength = opDet.Length();
      fGeoWidth = opDet.Width();
      fGeoHeight = opDet.Height();
      fOpDetTree->Fill();
    }
    fGeometrySaved = true;
  }

  //--------------------------------------------------------------------------//
  void LArOpticksAna::FillGenerator(art::Event const& event)
  {
    // An event can have several generators, e.g. beam, cosmics and radiologicals in ProtoDUNE.
    // The main one goes first, and is skipped when it is seen again among all of them.
    std::vector<art::Handle<std::vector<simb::MCTruth>>> collections{
      Get<simb::MCTruth>(event, fGeneratorLabel)};
    for (auto const& handle : event.getMany<std::vector<simb::MCTruth>>())
      collections.push_back(handle);

    std::vector<std::pair<art::Ptr<simb::MCTruth>, std::string>> truths;
    for (auto const& handle : collections) {
      if (!handle.isValid()) continue;
      for (std::size_t i = 0; i < handle->size(); ++i) {
        art::Ptr<simb::MCTruth> const ptr(handle, i);
        if (fTruthIndex.emplace(ptr, truths.size()).second)
          truths.emplace_back(ptr, handle.provenance()->moduleLabel());
      }
    }

    for (auto const& [ptr, label] : truths) {
      simb::MCTruth const& truth = *ptr;
      fTruthLabel.push_back(label);
      fTruthOrigin.push_back(truth.Origin());
      fTruthNParticles.push_back(truth.NParticles());

      bool const hasNu = truth.NeutrinoSet();
      simb::MCNeutrino const& nu = truth.GetNeutrino();
      auto const value = [hasNu](auto get) { return hasNu ? get() : kNoValue; };
      auto const number = [hasNu](auto get) { return hasNu ? get() : static_cast<int>(kNoValue); };

      fNuPdg.push_back(number([&] { return nu.Nu().PdgCode(); }));
      fNuCCNC.push_back(number([&] { return nu.CCNC(); }));
      fNuMode.push_back(number([&] { return nu.Mode(); }));
      fNuInteraction.push_back(number([&] { return nu.InteractionType(); }));
      fNuTarget.push_back(number([&] { return nu.Target(); }));
      fNuLeptonPdg.push_back(number([&] { return nu.Lepton().PdgCode(); }));
      fNuE.push_back(value([&] { return nu.Nu().E(); }));
      fNuVx.push_back(value([&] { return nu.Nu().Vx(); }));
      fNuVy.push_back(value([&] { return nu.Nu().Vy(); }));
      fNuVz.push_back(value([&] { return nu.Nu().Vz(); }));
      fNuT.push_back(value([&] { return nu.Nu().T(); }));
      fNuW.push_back(value([&] { return nu.W(); }));
      fNuX.push_back(value([&] { return nu.X(); }));
      fNuY.push_back(value([&] { return nu.Y(); }));
      fNuQ2.push_back(value([&] { return nu.QSqr(); }));
      fNuLeptonE.push_back(value([&] { return nu.Lepton().E(); }));
    }
  }

  //--------------------------------------------------------------------------//
  void LArOpticksAna::FillMCParticles(art::Event const& event)
  {
    auto const particles = Get<simb::MCParticle>(event, fG4Label);
    if (!particles.isValid()) return;

    art::FindManyP<simb::MCTruth> const truthOf(particles, event, fG4Label);
    for (std::size_t i = 0; i < particles->size(); ++i)
      fMCIndexByTrackID.emplace((*particles)[i].TrackId(), i);

    for (std::size_t i = 0; i < particles->size(); ++i) {
      simb::MCParticle const& p = (*particles)[i];
      fMCTrackID.push_back(p.TrackId());
      fMCPdg.push_back(p.PdgCode());
      fMCMother.push_back(p.Mother());
      fMCEve.push_back(EveID(p.TrackId()));
      fMCStatus.push_back(p.StatusCode());
      auto const truth = truthOf.isValid() && !truthOf.at(i).empty() ?
                           fTruthIndex.find(truthOf.at(i).front()) :
                           fTruthIndex.end();
      fMCTruthIndex.push_back(truth == fTruthIndex.end() ? -1 : truth->second);
      fMCNDaughters.push_back(p.NumberDaughters());
      fMCProcess.push_back(p.Process());
      fMCEndProcess.push_back(p.EndProcess());
      fMCStartX.push_back(p.Vx());
      fMCStartY.push_back(p.Vy());
      fMCStartZ.push_back(p.Vz());
      fMCStartT.push_back(p.T());
      fMCEndX.push_back(p.EndX());
      fMCEndY.push_back(p.EndY());
      fMCEndZ.push_back(p.EndZ());
      fMCEndT.push_back(p.EndT());
      fMCPx.push_back(p.Px());
      fMCPy.push_back(p.Py());
      fMCPz.push_back(p.Pz());
      fMCE.push_back(p.E());
      fMCMass.push_back(p.Mass());
      fMCEndE.push_back(p.EndE());
      fMCLength.push_back(p.Trajectory().TotalLength());
      fMCPhotons.push_back(0.f); // see FillSimulatedPhotons()
    }
  }

  //--------------------------------------------------------------------------//
  void LArOpticksAna::FillSimulatedPhotons()
  {
    for (auto const& [opDet, records] : fPhotonRecords) {
      truth::PhotonDeposits deposits;
      for (auto const& record : records)
        for (auto const& [time, sdps] : record->timePDclockSDPsMap())
          for (sim::SDP const& sdp : sdps) {
            deposits.emplace(&sdp, time);
            if (!fSavePhotons) continue;
            fSdpOpDet.push_back(opDet);
            fSdpTrackID.push_back(sdp.trackID); // as stored: negative for unsaved EM daughters
            fSdpTime.push_back(time);
            fSdpPhotons.push_back(sdp.numPhotons);
            fSdpEnergy.push_back(sdp.energy);
            fSdpX.push_back(sdp.x);
            fSdpY.push_back(sdp.y);
            fSdpZ.push_back(sdp.z);
          }

      truth::LightSummary const light = truth::Summarize(deposits);
      Fill(fOpDetLight, opDet, light);
      for (truth::Light const& l : light.byTrack)
        if (int const i = MCIndex(l.trackID); i >= 0) fMCPhotons[i] += l.photons;
    }
  }

  //--------------------------------------------------------------------------//
  void LArOpticksAna::FillScintillation(art::Event const& event)
  {
    fEdepN = fEdepEnergy = fPhotonsMade = fPhotonsMadeFast = fPhotonsMadeSlow = kNoValue;
    fPhotonsArrived = kNoValue;
    if (!fHasTruth) return;

    auto const edeps = Get<sim::SimEnergyDeposit>(event, fEdepLabel);
    if (edeps.isValid()) {
      fEdepN = edeps->size();
      fEdepEnergy = fPhotonsMade = fPhotonsMadeFast = fPhotonsMadeSlow = 0.;
      for (sim::SimEnergyDeposit const& edep : *edeps) {
        fEdepEnergy += edep.Energy();
        fPhotonsMade += edep.NumPhotons();
        fPhotonsMadeFast += edep.NumFPhotons();
        fPhotonsMadeSlow += edep.NumSPhotons();
      }
    }

    if (fPhotonRecords.empty()) return;
    fPhotonsArrived = 0.;
    for (float const photons : fOpDetLight.photons)
      fPhotonsArrived += photons;
  }

  //--------------------------------------------------------------------------//
  void LArOpticksAna::FillWaveforms(art::Event const& event)
  {
    auto const& readout = art::ServiceHandle<geo::WireReadout const>()->Get();
    double const tick = fClocks->OpticalClock().TickPeriod(); // [us]
    std::map<std::pair<int, double>, std::size_t> position;   // by channel and start time

    for (auto const& handle : event.getMany<std::vector<raw::OpDetWaveform>>())
      for (raw::OpDetWaveform const& waveform : *handle) {
        std::vector<short> samples(waveform.Waveform().begin(), waveform.Waveform().end());
        if (samples.empty()) continue;
        auto const peak = std::max_element(samples.begin(), samples.end());
        double const peakADC = *peak;
        double const peakTime = waveform.TimeStamp() + tick * (peak - samples.begin());
        auto const middle = samples.begin() + samples.size() / 2;
        std::nth_element(samples.begin(), middle, samples.end()); // the median is the baseline

        int const channel = waveform.ChannelNumber();
        position.emplace(std::make_pair(channel, double(waveform.TimeStamp())), fWfChannel.size());
        fWfChannel.push_back(channel);
        fWfOpDet.push_back(readout.OpDetFromOpChannel(channel));
        fWfStart.push_back(waveform.TimeStamp());
        fWfNSamples.push_back(samples.size());
        fWfBaseline.push_back(*middle);
        fWfPeak.push_back(peakADC - *middle);
        fWfPeakTime.push_back(peakTime);
        fWfDecoSamples.push_back(-1); // filled below
        fWfDecoPeak.push_back(kNoValue);
      }

    for (auto const& handle : event.getMany<std::vector<recob::OpWaveform>>())
      for (recob::OpWaveform const& waveform : *handle) {
        auto const raw =
          position.find(std::make_pair(int(waveform.Channel()), double(waveform.TimeStamp())));
        if (raw == position.end()) continue;
        // The Deconvolution module fills with zeros what it does not deconvolve
        auto const& signal = waveform.SignalROI();
        int nSamples = 0;
        float peak = 0.f;
        for (std::size_t i = 0; i < signal.size(); ++i) {
          float const value = signal[i];
          if (value == 0.f) continue;
          nSamples = i + 1;
          peak = std::max(peak, value);
        }
        fWfDecoSamples[raw->second] = nSamples;
        fWfDecoPeak[raw->second] = peak;
      }
  }

  //--------------------------------------------------------------------------//
  template <typename T>
  void LArOpticksAna::PrintSizes(art::Event const& event, std::string const& type) const
  {
    auto const handles = event.getMany<std::vector<T>>();
    if (handles.empty())
      std::cout << "    " << std::left << std::setw(30) << type << "not in this file\n";
    for (auto const& handle : handles) {
      auto const& source = *handle.provenance();
      std::cout << "    " << std::left << std::setw(30) << type << std::setw(34)
                << source.moduleLabel() + ":" + source.productInstanceName() + ":" +
                     source.processName()
                << std::right << std::setw(10) << handle->size() << "\n";
    }
  }

  void LArOpticksAna::PrintGeometryFile() const
  {
    // Opticks needs the optical properties that only the GDML files of laropticks have
    std::string const path = art::ServiceHandle<geo::Geometry const>()->GDMLFile();
    std::ifstream file(path);
    bool found = false;
    for (std::string line; !found && std::getline(file, line);)
      found = line.find("ArapucaWindowProperties") != std::string::npos;
    std::cout << "\n[LArOpticksAna] Geometry file of this job: " << path << "\n    "
              << (found ? "It has" : "WARNING: it does NOT have")
              << " the ArapucaWindowProperties that Opticks needs\n";
  }

  void LArOpticksAna::PrintEvent(art::Event const& event)
  {
    if (fJob.events == 1) PrintGeometryFile();

    std::cout << "\n[LArOpticksAna] ===== Run " << fRun << ", subrun " << fSubRun << ", event "
              << fEvent << " =====\n  Optical data products (label:instance:process, size)\n";
    PrintSizes<sim::SimEnergyDeposit>(event, "sim::SimEnergyDeposit");
    PrintSizes<sim::OpDetBacktrackerRecord>(event, "sim::OpDetBacktrackerRecord");
    PrintSizes<raw::OpDetWaveform>(event, "raw::OpDetWaveform");
    PrintSizes<recob::OpWaveform>(event, "recob::OpWaveform");
    PrintSizes<recob::OpHit>(event, "recob::OpHit");
    PrintSizes<recob::OpFlash>(event, "recob::OpFlash");

    std::cout << "  Light after each stage\n";
    auto const& geometry = *art::ServiceHandle<geo::Geometry const>();
    int nPrimaries = 0;
    for (std::size_t i = 0; i < fMCTrackID.size(); ++i) {
      if (fMCProcess[i] != "primary" || ++nPrimaries > 5) continue;
      geo::Point_t const start{fMCStartX[i], fMCStartY[i], fMCStartZ[i]};
      std::cout << "    primary PDG " << fMCPdg[i] << ", " << 1000. * (fMCE[i] - fMCMass[i])
                << " MeV kinetic, starts at (" << fMCStartX[i] << ", " << fMCStartY[i] << ", "
                << fMCStartZ[i] << ") cm, "
                << (geometry.FindTPCAtPosition(start).isValid ? "inside" : "OUTSIDE") << " the TPCs\n";
    }
    if (nPrimaries > 5) std::cout << "    ... " << nPrimaries << " primaries in total\n";

    if (fEdepN < 0.)
      std::cout << "    photons made:    unknown, no '" << fEdepLabel.encode()
                << "' deposits in this file (detsim drops them). Run on the g4 file.\n";
    else
      std::cout << "    photons made:    " << fPhotonsMade << " (" << fPhotonsMadeFast << " fast, "
                << fPhotonsMadeSlow << " slow) from " << fEdepEnergy << " MeV in " << fEdepN
                << " deposits\n";

    if (fPhotonsArrived < 0.)
      std::cout << "    photons arrived: unknown, no OpDetBacktrackerRecord was read\n";
    else {
      std::map<int, double> byOpDet;
      for (std::size_t i = 0; i < fOpDetLight.parent.size(); ++i)
        byOpDet[fOpDetLight.parent[i]] += fOpDetLight.photons[i];
      auto const most = std::max_element(
        byOpDet.begin(), byOpDet.end(), [](auto const& a, auto const& b) {
          return a.second < b.second;
        });
      std::cout << "    photons arrived: " << fPhotonsArrived << " on " << byOpDet.size()
                << " optical detectors";
      if (most != byOpDet.end())
        std::cout << ", at most " << most->second << " on detector " << most->first;
      if (fPhotonsMade > 0.)
        std::cout << " (" << 100. * fPhotonsArrived / fPhotonsMade << "% of those made)";
      std::cout << "\n";
    }

    if (!fWfChannel.empty()) {
      std::size_t const most = std::max_element(fWfPeak.begin(), fWfPeak.end()) - fWfPeak.begin();
      std::cout << "    waveforms:       " << fWfChannel.size() << ", highest peak " << fWfPeak[most]
                << " ADC above baseline (channel " << fWfChannel[most] << ", " << fWfPeakTime[most]
                << " us)\n";
      int nCut = 0;
      double lost = 0., all = 0.;
      for (std::size_t i = 0; i < fWfChannel.size(); ++i) {
        if (fWfDecoSamples[i] < 0) continue;
        all += fWfNSamples[i];
        if (fWfDecoSamples[i] >= fWfNSamples[i]) continue;
        ++nCut;
        lost += fWfNSamples[i] - fWfDecoSamples[i];
      }
      if (nCut > 0)
        std::cout << "    deconvolution:   WARNING: " << nCut
                  << " waveforms are longer than what was deconvolved; " << 100. * lost / all
                  << "% of all samples cannot give OpHits\n";
    }
    double hitPE = 0.;
    for (float const pe : fHitPE)
      hitPE += pe;
    std::cout << "    reconstructed:   " << fHitChannel.size() << " OpHits with " << hitPE
              << " PE, " << fFlashTime.size() << " OpFlashes" << std::endl;
  }

  void LArOpticksAna::endJob()
  {
    if (!fDebug) return;
    std::cout << "\n[LArOpticksAna] ===== Summary of " << fJob.events << " events =====\n"
              << "    stage                        events with any         total\n";
    auto const line = [](std::string const& stage, int events, double total) {
      std::cout << "    " << std::left << std::setw(29) << stage << std::right << std::setw(15)
                << events << std::setw(14) << total << "\n";
    };
    line("photons made (" + fEdepLabel.label() + ")", fJob.edeps, fJob.photonsMade);
    line("photons arrived", fJob.arrived, fJob.photonsArrived);
    line("waveforms", fJob.waveforms, fJob.nWaveforms);
    line("OpHits", fJob.hits, fJob.nHits);
    line("OpFlashes", fJob.flashes, fJob.nFlashes);
    std::cout << std::flush;
  }

  //--------------------------------------------------------------------------//
  void LArOpticksAna::FillOptical(art::Event const& event)
  {
    auto const& readout = art::ServiceHandle<geo::WireReadout const>()->Get();

    // --- OpHits ---
    auto const hits = Get<recob::OpHit>(event, fOpHitLabel);
    if (hits.isValid()) {
      for (std::size_t i = 0; i < hits->size(); ++i) {
        recob::OpHit const& hit = (*hits)[i];
        fHitChannel.push_back(hit.OpChannel());
        fHitOpDet.push_back(readout.OpDetFromOpChannel(hit.OpChannel()));
        fHitFlashIndex.push_back(-1); // filled below
        fHitPeakTime.push_back(hit.PeakTime());
        fHitPeakTimeAbs.push_back(hit.PeakTimeAbs());
        fHitStartTime.push_back(hit.HasStartTime() ? hit.StartTime() : kNoValue);
        fHitRiseTime.push_back(hit.RiseTime());
        fHitFrame.push_back(hit.Frame());
        fHitWidth.push_back(hit.Width());
        fHitArea.push_back(hit.Area());
        fHitAmplitude.push_back(hit.Amplitude());
        fHitPE.push_back(hit.PE());
        fHitFastToTotal.push_back(hit.FastToTotal());

        truth::PhotonDeposits deposits;
        CollectDeposits(hit, deposits);
        truth::LightSummary const light = truth::Summarize(deposits);
        Fill(fHitTrue, light);
        Fill(fHitLight, i, light);
      }
    }

    // --- OpFlashes ---
    auto const flashes = Get<recob::OpFlash>(event, fOpFlashLabel);
    if (!flashes.isValid()) return;
    art::FindManyP<recob::OpHit> const hitsOf(flashes, event, fOpFlashLabel);
    if (!hitsOf.isValid())
      WarnOnce("No OpFlash-OpHit associations from '" + fOpFlashLabel.encode() +
               "': the flashes will have no truth.");

    for (std::size_t i = 0; i < flashes->size(); ++i) {
      recob::OpFlash const& flash = (*flashes)[i];
      fFlashTime.push_back(flash.Time());
      fFlashTimeWidth.push_back(flash.TimeWidth());
      fFlashAbsTime.push_back(flash.AbsTime());
      fFlashFrame.push_back(flash.Frame());
      fFlashInBeamFrame.push_back(flash.InBeamFrame());
      fFlashOnBeamTime.push_back(flash.OnBeamTime());
      fFlashPE.push_back(flash.TotalPE());
      fFlashFastToTotal.push_back(flash.FastToTotal());
      fFlashX.push_back(flash.hasXCenter() ? flash.XCenter() : kNoValue);
      fFlashXWidth.push_back(flash.hasXCenter() ? flash.XWidth() : kNoValue);
      fFlashY.push_back(flash.YCenter());
      fFlashYWidth.push_back(flash.YWidth());
      fFlashZ.push_back(flash.ZCenter());
      fFlashZWidth.push_back(flash.ZWidth());
      for (std::size_t p = 0; p < kNPlanes; ++p) {
        fFlashWireCenter[p].push_back(OnPlane(flash.WireCenters(), p));
        fFlashWireWidth[p].push_back(OnPlane(flash.WireWidths(), p));
      }

      // OpFlash::PEs() is indexed by optical channel
      std::vector<double> const& pes = flash.PEs();
      for (std::size_t channel = 0; channel < pes.size(); ++channel) {
        if (pes[channel] == 0.) continue;
        fFlashPEFlash.push_back(i);
        fFlashPEChannel.push_back(channel);
        fFlashPEOpDet.push_back(readout.OpDetFromOpChannel(channel));
        fFlashPEValue.push_back(pes[channel]);
      }

      truth::PhotonDeposits deposits;
      std::size_t nHits = 0;
      if (hitsOf.isValid()) {
        nHits = hitsOf.at(i).size();
        for (art::Ptr<recob::OpHit> const& hit : hitsOf.at(i)) {
          CollectDeposits(*hit, deposits);
          if (hits.isValid() && hit.id() == hits.id())
            fHitFlashIndex[hit.key()] = i;
          else
            WarnOnce("The flashes were not made from the OpHits in '" + fOpHitLabel.encode() +
                     "': ophit_flash_index will be -1. Check OpHitLabel.");
        }
      }
      fFlashNHits.push_back(nHits);
      truth::LightSummary const light = truth::Summarize(deposits);
      Fill(fFlashTrue, light);
      Fill(fFlashLight, i, light);
    }
  }

  //--------------------------------------------------------------------------//
  void LArOpticksAna::FillPandora(art::Event const& event)
  {
    auto const tracks = Get<recob::Track>(event, fTrackLabel);
    auto const showers = Get<recob::Shower>(event, fShowerLabel);
    auto const pfps = Get<recob::PFParticle>(event, fPFParticleLabel);
    auto const vertices = Get<recob::Vertex>(event, fPFParticleLabel);

    // The completeness needs the true energy in all the hits, reconstructed or not
    if (fHasTruth) {
      auto const hits = Get<recob::Hit>(event, fHitLabel);
      if (hits.isValid())
        for (std::size_t i = 0; i < hits->size(); ++i)
          for (auto const& [id, energy] : HitEnergies(art::Ptr<recob::Hit>(hits, i)))
            fTotalHitEnergy[id] += energy;
    }

    // --- Vertices ---
    if (vertices.isValid())
      for (recob::Vertex const& vertex : *vertices) {
        fVtxID.push_back(vertex.ID());
        fVtxPfp.push_back(-1); // filled below
        fVtxIsNu.push_back(0); // filled below
        fVtxX.push_back(vertex.position().X());
        fVtxY.push_back(vertex.position().Y());
        fVtxZ.push_back(vertex.position().Z());
        fVtxChi2.push_back(vertex.chi2());
        fVtxNdof.push_back(vertex.ndof());
      }

    // --- Tracks ---
    if (tracks.isValid()) {
      art::FindManyP<recob::Hit> const hitsOf(tracks, event, fTrackLabel);
      art::FindManyP<anab::Calorimetry> const caloOf(tracks, event, fCaloLabel);
      art::FindManyP<anab::ParticleID> const pidOf(tracks, event, fPIDLabel);

      for (std::size_t i = 0; i < tracks->size(); ++i) {
        recob::Track const& track = (*tracks)[i];
        auto const start = track.Start();
        auto const end = track.End();
        auto const startDir = track.StartDirection();
        auto const endDir = track.EndDirection();
        fTrkID.push_back(track.ID());
        fTrkPfp.push_back(-1); // filled below
        fTrkNPoints.push_back(track.CountValidPoints());
        fTrkStartX.push_back(start.X());
        fTrkStartY.push_back(start.Y());
        fTrkStartZ.push_back(start.Z());
        fTrkEndX.push_back(end.X());
        fTrkEndY.push_back(end.Y());
        fTrkEndZ.push_back(end.Z());
        fTrkStartDirX.push_back(startDir.X());
        fTrkStartDirY.push_back(startDir.Y());
        fTrkStartDirZ.push_back(startDir.Z());
        fTrkEndDirX.push_back(endDir.X());
        fTrkEndDirY.push_back(endDir.Y());
        fTrkEndDirZ.push_back(endDir.Z());
        fTrkLength.push_back(track.Length());
        fTrkChi2.push_back(track.Chi2());
        fTrkNdof.push_back(track.Ndof());

        for (std::size_t p = 0; p < kNPlanes; ++p) {
          fTrkKE[p].push_back(kNoValue);
          fTrkRange[p].push_back(kNoValue);
          fTrkPIDA[p].push_back(kNoValue);
          for (auto& chi2 : fTrkPIDChi2[p])
            chi2.push_back(kNoValue);
        }
        if (caloOf.isValid())
          for (auto const& calo : caloOf.at(i)) {
            if (!calo->PlaneID().isValid || calo->PlaneID().Plane >= kNPlanes) continue;
            fTrkKE[calo->PlaneID().Plane].back() = calo->KineticEnergy();
            fTrkRange[calo->PlaneID().Plane].back() = calo->Range();
          }
        if (pidOf.isValid())
          for (auto const& pid : pidOf.at(i))
            for (auto const& score : pid->ParticleIDAlgScores())
              for (std::size_t p = 0; p < kNPlanes; ++p) {
                if (!score.fPlaneMask.test(p)) continue;
                if (score.fAlgName == "PIDA_mean") fTrkPIDA[p].back() = score.fValue;
                if (score.fAlgName != "Chi2") continue;
                for (std::size_t h = 0; h < kPIDHypotheses.size(); ++h)
                  if (std::abs(score.fAssumedPdg) == kPIDHypotheses[h])
                    fTrkPIDChi2[p][h].back() = score.fValue;
              }

        std::vector<art::Ptr<recob::Hit>> const trackHits =
          hitsOf.isValid() ? hitsOf.at(i) : std::vector<art::Ptr<recob::Hit>>{};
        fTrkNHits.push_back(trackHits.size());
        Fill(fTrkTrue, trackHits);
      }
    }

    // --- Showers ---
    if (showers.isValid()) {
      art::FindManyP<recob::Hit> const hitsOf(showers, event, fShowerLabel);

      for (std::size_t i = 0; i < showers->size(); ++i) {
        recob::Shower const& shower = (*showers)[i];
        fShwID.push_back(shower.ID());
        fShwPfp.push_back(-1); // filled below
        fShwStartX.push_back(shower.ShowerStart().X());
        fShwStartY.push_back(shower.ShowerStart().Y());
        fShwStartZ.push_back(shower.ShowerStart().Z());
        fShwDirX.push_back(shower.Direction().X());
        fShwDirY.push_back(shower.Direction().Y());
        fShwDirZ.push_back(shower.Direction().Z());
        fShwLength.push_back(shower.has_length() ? shower.Length() : kNoValue);
        fShwOpenAngle.push_back(shower.has_open_angle() ? shower.OpenAngle() : kNoValue);
        fShwBestPlane.push_back(shower.best_plane());
        for (std::size_t p = 0; p < kNPlanes; ++p) {
          fShwEnergy[p].push_back(OnPlane(shower.Energy(), p));
          fShwMIPEnergy[p].push_back(OnPlane(shower.MIPEnergy(), p));
          fShwdEdx[p].push_back(OnPlane(shower.dEdx(), p));
        }

        std::vector<art::Ptr<recob::Hit>> const showerHits =
          hitsOf.isValid() ? hitsOf.at(i) : std::vector<art::Ptr<recob::Hit>>{};
        fShwNHits.push_back(showerHits.size());
        Fill(fShwTrue, showerHits);
      }
    }

    // --- PFParticles, and their links to the objects above ---
    if (!pfps.isValid()) return;
    art::FindManyP<recob::Vertex> const vertexOf(pfps, event, fPFParticleLabel);
    art::FindManyP<recob::Track> const trackOf(pfps, event, fTrackLabel);
    art::FindManyP<recob::Shower> const showerOf(pfps, event, fShowerLabel);
    art::FindManyP<recob::SpacePoint> const pointsOf(pfps, event, fPFParticleLabel);
    art::FindManyP<larpandoraobj::PFParticleMetadata> const metadataOf(
      pfps, event, fPFParticleLabel);

    // Returns the index of the first associated object, and points it back to PFParticle i
    auto const link = [](auto const& found, std::size_t i, std::vector<int>& backLink) {
      if (!found.isValid() || found.at(i).empty()) return -1;
      std::size_t const key = found.at(i).front().key();
      if (key >= backLink.size()) return -1;
      if (backLink[key] < 0) backLink[key] = i;
      return int(key);
    };

    for (std::size_t i = 0; i < pfps->size(); ++i) {
      recob::PFParticle const& pfp = (*pfps)[i];
      int const pdg = std::abs(pfp.PdgCode());
      fPfpID.push_back(pfp.Self());
      fPfpPdg.push_back(pfp.PdgCode());
      fPfpParent.push_back(pfp.IsPrimary() ? -1 : int(pfp.Parent()));
      fPfpPrimary.push_back(pfp.IsPrimary());
      fPfpNDaughters.push_back(pfp.NumDaughters());
      fPfpNSpacePoints.push_back(pointsOf.isValid() ? pointsOf.at(i).size() : 0);
      fPfpVertex.push_back(link(vertexOf, i, fVtxPfp));
      fPfpTrack.push_back(link(trackOf, i, fTrkPfp));
      fPfpShower.push_back(link(showerOf, i, fShwPfp));
      if (fPfpVertex.back() >= 0 && pfp.IsPrimary() && (pdg == 12 || pdg == 14 || pdg == 16))
        fVtxIsNu[fPfpVertex.back()] = 1;

      auto const property = [&](std::string const& name) {
        if (metadataOf.isValid() && !metadataOf.at(i).empty()) {
          auto const& properties = metadataOf.at(i).front()->GetPropertiesMap();
          if (auto const it = properties.find(name); it != properties.end()) return it->second;
        }
        return kNoValue;
      };
      fPfpTrackScore.push_back(property("TrackScore"));
      fPfpNuScore.push_back(property("NuScore"));
    }
  }

  //--------------------------------------------------------------------------//
  void LArOpticksAna::Fill(LightBranches& b, truth::LightSummary const& light)
  {
    truth::Light const best = light.byTrack.empty() ? truth::Light{} : light.byTrack.front();
    truth::LightSummary const eves =
      truth::Regroup(light, [this](int trackID) { return EveID(trackID); });
    truth::Light const eve = eves.byTrack.empty() ? truth::Light{} : eves.byTrack.front();
    double const total = light.total.photons;
    bool const any = total > 0.;
    int const mcIndex = MCIndex(best.trackID);

    b.trackID.push_back(best.trackID);
    b.pdg.push_back(PDG(best.trackID));
    b.mcIndex.push_back(mcIndex);
    b.mcTruth.push_back(mcIndex < 0 ? -1 : fMCTruthIndex[mcIndex]);
    b.frac.push_back(any ? best.photons / total : 0.);
    b.eveID.push_back(eve.trackID);
    b.evePdg.push_back(PDG(eve.trackID));
    b.eveFrac.push_back(any ? eve.photons / total : 0.);
    b.photons.push_back(total);
    b.firstTime.push_back(any ? light.total.firstTime : kNoValue);
    b.meanTime.push_back(any ? light.total.meanTime : kNoValue);
    b.x.push_back(any ? light.total.x : kNoValue);
    b.y.push_back(any ? light.total.y : kNoValue);
    b.z.push_back(any ? light.total.z : kNoValue);
  }

  void LArOpticksAna::Fill(LightListBranches& b, int parent, truth::LightSummary const& light)
  {
    for (truth::Light const& l : light.byTrack) {
      b.parent.push_back(parent);
      b.trackID.push_back(l.trackID);
      b.pdg.push_back(PDG(l.trackID));
      b.mcIndex.push_back(MCIndex(l.trackID));
      b.eveID.push_back(EveID(l.trackID));
      b.photons.push_back(l.photons);
      b.frac.push_back(l.photons / light.total.photons);
      b.energy.push_back(l.energy);
      b.firstTime.push_back(l.firstTime);
      b.meanTime.push_back(l.meanTime);
      b.x.push_back(l.x);
      b.y.push_back(l.y);
      b.z.push_back(l.z);
    }
  }

  void LArOpticksAna::Fill(TrueMatchBranches& b, std::vector<art::Ptr<recob::Hit>> const& hits)
  {
    EnergyByTrack byTrack, byEve;
    double total = 0.;
    if (fHasTruth)
      for (auto const& hit : hits)
        for (auto const& [id, energy] : HitEnergies(hit)) {
          byTrack[id] += energy;
          byEve[EveID(id)] += energy;
          total += energy;
        }
    auto const largest = [](EnergyByTrack const& m) {
      auto const it = std::max_element(
        m.begin(), m.end(), [](auto const& l, auto const& r) { return l.second < r.second; });
      return it == m.end() ? std::pair<int, double>{truth::kNoTrack, 0.} :
                             std::pair<int, double>{*it};
    };
    auto const [id, energy] = largest(byTrack);
    auto const [eveID, eveEnergy] = largest(byEve);
    auto const all = fTotalHitEnergy.find(id);

    b.trackID.push_back(id);
    b.pdg.push_back(PDG(id));
    b.mcIndex.push_back(MCIndex(id));
    b.purity.push_back(total > 0. ? energy / total : 0.);
    b.completeness.push_back(
      all != fTotalHitEnergy.end() && all->second > 0. ? energy / all->second : kNoValue);
    b.eveID.push_back(eveID);
    b.evePdg.push_back(PDG(eveID));
    b.evePurity.push_back(total > 0. ? eveEnergy / total : 0.);
  }

  //--------------------------------------------------------------------------//
  void LArOpticksAna::CollectDeposits(recob::OpHit const& hit,
                                      truth::PhotonDeposits& deposits) const
  {
    if (fPhotonRecords.empty()) return;
    auto const& readout = art::ServiceHandle<geo::WireReadout const>()->Get();
    auto const records = fPhotonRecords.find(readout.OpDetFromOpChannel(hit.OpChannel()));
    if (records == fPhotonRecords.end()) return;

    // Same window as cheat::PhotonBackTracker::OpHitToTrackSDPs(); us to ns
    double const start = (hit.PeakTime() - hit.Width()) * 1000. - fPhotonDelay;
    double const end = (hit.PeakTime() + hit.Width()) * 1000. - fPhotonDelay;
    for (auto const& record : records->second)
      truth::CollectDeposits(*record, start, end, deposits);
  }

  LArOpticksAna::EnergyByTrack const& LArOpticksAna::HitEnergies(art::Ptr<recob::Hit> const& hit)
  {
    auto const [entry, isNew] = fHitEnergies.try_emplace(hit);
    if (!isNew) return entry->second;
    try {
      art::ServiceHandle<cheat::BackTrackerService const> backTracker;
      for (sim::TrackIDE const& ide : backTracker->HitToTrackIDEs(*fClocks, *hit))
        entry->second[truth::SavedTrackID(ide.trackID)] += ide.energy;
    }
    catch (cet::exception const& e) {
      WarnOnce(std::string("BackTracker could not match TPC hits. Check "
                           "services.BackTrackerService.BackTracker.SimChannelModuleLabel. ") +
               e.what());
    }
    return entry->second;
  }

  //--------------------------------------------------------------------------//
  int LArOpticksAna::MCIndex(int trackID) const
  {
    auto const it = fMCIndexByTrackID.find(trackID);
    return it == fMCIndexByTrackID.end() ? -1 : it->second;
  }

  int LArOpticksAna::PDG(int trackID) const
  {
    int const i = MCIndex(trackID);
    return i < 0 ? 0 : fMCPdg[i];
  }

  int LArOpticksAna::EveID(int trackID) const
  {
    if (MCIndex(trackID) < 0) return truth::kNoTrack;
    return art::ServiceHandle<cheat::ParticleInventoryService const>()->TrackIdToEveTrackId(
      trackID);
  }

  //--------------------------------------------------------------------------//
  template <typename T>
  art::Handle<std::vector<T>> LArOpticksAna::Get(art::Event const& event, art::InputTag const& tag)
  {
    auto const handle = event.getHandle<std::vector<T>>(tag);
    if (!handle.isValid())
      WarnOnce("Missing data product '" + tag.encode() + "'. Its branches will be empty.");
    return handle;
  }

  void LArOpticksAna::WarnOnce(std::string const& message)
  {
    if (fWarnings.insert(message).second) mf::LogWarning("LArOpticksAna") << message;
  }

} // namespace laropticks

DEFINE_ART_MODULE(laropticks::LArOpticksAna)
