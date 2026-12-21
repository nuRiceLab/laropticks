cet_build_plugin(LArOpticksAna art::EDAnalyzer
  LIBRARIES PRIVATE
  larsim::MCCheater_BackTrackerService_service
  larsim::MCCheater_ParticleInventoryService_service
  larsim::MCCheater_PhotonBackTrackerService_service
  larcore::Geometry_Geometry_service
  larcore::WireReadout
  larcorealg::Geometry
  lardata::DetectorClocksService
  lardataalg::DetectorInfo
  lardataobj::AnalysisBase
  lardataobj::RecoBase
  lardataobj::Simulation
  nug4::ParticleNavigation
  nusimdata::SimulationBase
  art::Framework_Principal
  art::Framework_Services_Registry
  art_root_io::TFileService_service
  art_root_io::tfile_support
  canvas::canvas
  cetlib_except::cetlib_except
  fhiclcpp::types
  messagefacility::MF_MessageLogger
  ROOT::Core
  ROOT::Tree
)

install_headers()
install_source()
install_fhicl()
