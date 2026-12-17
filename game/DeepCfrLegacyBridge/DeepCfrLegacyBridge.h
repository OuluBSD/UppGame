#ifndef _DeepCfrLegacyBridge_DeepCfrLegacyBridge_h_
#define _DeepCfrLegacyBridge_DeepCfrLegacyBridge_h_

#include <Core/Core.h>
#include <Poker/DeepCfrDecider.h>

NAMESPACE_UPP

// Loads an arch1 DeepCFR policy for the legacy engine's DeepCfrPlayer seats.
//
// Fails closed: the file must be a disposable copy (never the original PKR
// checkpoints or the backup), must exist, must match expected_sha256, must load
// as an arch1 policy with the 16-output mask, and the raise-bucket centers must
// equal the ones the policy was trained with. On any failure the function
// returns false, sets error, and leaves out untouched.
//
// seats: legacy seat ids that become DeepCFR seats; empty means every computer
// seat. Other seats get no decider and keep the PokerTh baseline.
bool MakeVerifiedDeepCfrDeciderFactory(const String& policy_path, const String& expected_sha256,
                                        const Vector<int>& seats, DeepCfrDeciderFactory& out, String& error);

// Catalog-driven variant. The JSON catalog (schema
// pkr.deepcfr-checkpoint-catalog.v1, see DeepCfrAgent/CheckpointCatalog.h)
// records path, SHA-256, arch, version, iteration, provenance and lineage for
// each checkpoint set. set_name selects by exact name; empty picks the
// highest-iteration set whose policy file exists. The same fail-closed rules
// apply: disposable copies only, verified hashes, arch1 with the 16-output
// mask. Returns false with error on any failure.
bool MakeVerifiedDeepCfrDeciderFactoryFromCatalog(const String& catalog_path, const String& set_name,
                                                  const Vector<int>& seats,
                                                  DeepCfrDeciderFactory& out, String& error);

// SD-CFR trajectory-sampling ensemble (Steinberger et al., section 5.1): loads the
// per-iteration advantage-net policies from checkpoint_dir
// (model_v1_arch1_iterN_policy.bin for iteration_from..iteration_to), verifies
// each like the single-file path (arch1, 16-output mask), and returns a factory
// whose deciders re-sample one net per HAND with probability proportional to its
// iteration number, then play that net's regret-matched strategy consistently
// for the whole hand. The mixture equals CFR's linear average strategy exactly
// in expectation - this restores the mixing that the single-net artifact
// (regret matching over a saturated cumulative advantage) loses.
bool MakeEnsembleTrajectorySamplingFactory(const String& checkpoint_dir,
                                           int iteration_from, int iteration_to,
                                           const Vector<int>& seats,
                                           DeepCfrDeciderFactory& out, String& error);

// TEST ONLY: deterministic pseudo-random policy probabilities (no model). It
// exists to drive every legacy action branch (fold, check, call, all-in, each
// raise bucket) through the real engine in scripted games; it is never a
// DeepCFR policy and is only reachable through an explicit --deepcfr-test-random flag.
DeepCfrDeciderFactory MakeTestRandomDeciderFactory(unsigned seed);

END_UPP_NAMESPACE

#endif
