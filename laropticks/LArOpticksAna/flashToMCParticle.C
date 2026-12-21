// Prints, for every optical flash, the MCParticles that made its light and the Pandora
// tracks and showers matched to the same particle.
//
//   root -l -b -q 'flashToMCParticle.C("laropticks_anatree.root")'

#include "TFile.h"
#include "TTree.h"
#include "TTreeReader.h"
#include "TTreeReaderValue.h"

#include <cstdio>
#include <vector>

void flashToMCParticle(char const* fileName, double minFraction = 0.05)
{
  TFile file(fileName);
  TTreeReader reader("ana/anatree", &file); // "ana" is the name of the analyzer in the FHiCL file
  using Ints = TTreeReaderValue<std::vector<int>>;
  using Floats = TTreeReaderValue<std::vector<float>>;
  using Doubles = TTreeReaderValue<std::vector<double>>;

  TTreeReaderValue<int> event(reader, "event");
  Doubles flashTime(reader, "flash_time");
  Floats flashPE(reader, "flash_pe");
  Floats flashPhotons(reader, "flash_true_nphotons");

  Ints mcFlash(reader, "flash_mc_flash_index");
  Ints mcTrackID(reader, "flash_mc_trackid");
  Ints mcPdg(reader, "flash_mc_pdg");
  Ints mcIndex(reader, "flash_mc_mcpart_index");
  Floats mcFraction(reader, "flash_mc_frac");

  Floats particleE(reader, "mcpart_e");
  Ints trackTrueID(reader, "trk_true_trackid");
  Ints showerTrueID(reader, "shw_true_trackid");

  while (reader.Next()) {
    for (std::size_t f = 0; f < flashTime->size(); ++f) {
      std::printf("Event %d, flash %zu: %.3f us, %.1f PE, %.0f true photons\n",
                  *event, f, (*flashTime)[f], (*flashPE)[f], (*flashPhotons)[f]);

      for (std::size_t i = 0; i < mcFlash->size(); ++i) {
        if ((*mcFlash)[i] != int(f) || (*mcFraction)[i] < minFraction) continue;
        int const id = (*mcTrackID)[i];
        int const p = (*mcIndex)[i];
        std::printf("   %5.1f%% from PDG %d (track ID %d, E = %.4f GeV)",
                    100. * (*mcFraction)[i], (*mcPdg)[i], id, p < 0 ? 0. : (*particleE)[p]);
        for (std::size_t t = 0; id != 0 && t < trackTrueID->size(); ++t)
          if ((*trackTrueID)[t] == id) std::printf(", Pandora track %zu", t);
        for (std::size_t s = 0; id != 0 && s < showerTrueID->size(); ++s)
          if ((*showerTrueID)[s] == id) std::printf(", Pandora shower %zu", s);
        std::printf("\n");
      }
    }
  }
}
