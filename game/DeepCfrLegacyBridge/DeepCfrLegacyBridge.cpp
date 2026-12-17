#include "DeepCfrLegacyBridge.h"

#include <DeepCfrAgent/DeepCfrAgent.h>
#include <DeepCfrAgent/CheckpointCatalog.h>
#include <LlmPlayer/LlmConfig.h>
#include <LlmPlayer/Arch1ActionMapping.h>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <vector>

NAMESPACE_UPP

namespace {

// Checkpoints that must never be opened by the game, even read-only: the
// original PKR run and the verified backup. Paths are compared canonically.
const char* const kProtectedRoots[] = {
	"/home/sblo/Dev/PKR/tmp/nlth_cfr",
	"/home/sblo/deepcfr-backup-20261205-1rulqD",
};

std::string CanonicalPath(const std::string& path)
{
	// Symlinks matter here: ~/Dev points into another volume, so the same
	// checkpoint has two spellings. Both sides are resolved before comparing.
	std::error_code ec;
	std::filesystem::path canonical = std::filesystem::weakly_canonical(path, ec);
	if (ec) canonical = std::filesystem::path(path);
	return canonical.lexically_normal().string();
}

bool IsUnderRoot(const std::string& text, const std::string& root)
{
	return text == root || (text.size() > root.size() && text.compare(0, root.size(), root) == 0 && text[root.size()] == '/');
}

bool IsProtectedPath(const std::string& path, std::string& which)
{
	const std::string lexical = std::filesystem::path(path).lexically_normal().string();
	const std::string canonical = CanonicalPath(path);
	for (const char* root : kProtectedRoots) {
		const std::string lexicalRoot = std::filesystem::path(root).lexically_normal().string();
		const std::string canonicalRoot = CanonicalPath(root);
		if (IsUnderRoot(lexical, lexicalRoot) || IsUnderRoot(canonical, canonicalRoot) ||
		    IsUnderRoot(canonical, lexicalRoot) || IsUnderRoot(lexical, canonicalRoot)) {
			which = root;
			return true;
		}
	}
	return false;
}

bool RaiseCentersMatchMapping()
{
	if (Arch1ActionMapping::kRaiseBucketCount != kDeepCfrRaiseBuckets) return false;
	for (int b = 0; b < kDeepCfrRaiseBuckets; ++b)
		if (Arch1ActionMapping::kRaiseBucketCenters[b] != kDeepCfrRaiseCenters[b]) return false;
	return true;
}

// Virtual two-party events -> DeepCfrAgent's public event stream.
poker::GameEvent ToGameEvent(const DeepCfrVirtualEvent& e)
{
	poker::GameEvent g;
	g.seat = e.seat;
	g.amount = e.amount;
	switch (e.kind) {
	case DeepCfrVirtualEvent::HandStarted: g.type = poker::EventType::HandStarted; break;
	case DeepCfrVirtualEvent::BlindPosted: g.type = poker::EventType::BlindPosted; break;
	case DeepCfrVirtualEvent::BoardDealt: g.type = poker::EventType::BoardDealt; break;
	case DeepCfrVirtualEvent::Action:
		g.type = poker::EventType::Action;
		switch (e.act) {
		case DeepCfrVirtualEvent::Fold: g.action = poker::ActionType::Fold; break;
		case DeepCfrVirtualEvent::CheckCall: g.action = poker::ActionType::CheckCall; break;
		case DeepCfrVirtualEvent::RaiseTo: g.action = poker::ActionType::RaiseTo; break;
		case DeepCfrVirtualEvent::AllIn: g.action = poker::ActionType::AllIn; break;
		}
		break;
	}
	return g;
}

// One hero's policy instance. The agent keeps the per-street token history the
// model was trained on, so it must see every virtual event of its own hand.
class VerifiedArch1Decider : public DeepCfrDecider {
public:
	explicit VerifiedArch1Decider(std::shared_ptr<LlmPlayer> m)
		: model(std::move(m)), agent(model.get()) {}

	std::vector<double> PolicyProbs(const DeepCfrQuery& q) override
	{
		for (const DeepCfrVirtualEvent& e : q.events) agent.OnPokerEvent(ToGameEvent(e));

		poker::Observation obs;
		obs.seat = 0;
		obs.stack = q.stack;
		obs.street_committed = q.street_committed;
		obs.current_bet = q.current_bet;
		obs.to_call = q.to_call;
		obs.min_raise = q.min_raise;
		obs.max_target = q.max_target;
		obs.can_raise = q.can_raise;
		obs.hole = {{q.hole[0], q.hole[1]}};
		obs.board_count = q.board_count;
		for (int i = 0; i < 5; ++i) obs.board[i] = q.board[i];

		// Pot = sum of committed chips; DeepCfrAgent only reads that sum.
		poker::PlayerState hero;
		hero.seat = 0;
		hero.stack = q.stack;
		hero.committed = q.pot;
		hero.street_committed = q.street_committed;
		poker::PlayerState opponent;
		opponent.seat = 1;
		obs.players = {hero, opponent};

		agent.Act(obs); // its own masked action is ignored: the legacy player applies real-table masks
		const Vector<double>& probs = agent.GetLastProbs();
		if (probs.GetCount() != 16) return std::vector<double>();
		std::vector<double> out;
		out.reserve(16);
		for (int i = 0; i < 16; ++i) out.push_back(probs[i]);
		return out;
	}

private:
	std::shared_ptr<LlmPlayer> model; // must outlive the agent
	DeepCfrAgent agent;
};

std::shared_ptr<LlmPlayer> LoadVerifiedArch1(const String& path, const String& expectedSha, String& error)
{
	if (expectedSha.IsEmpty()) {
		error = "DeepCFR model requires the SHA-256 of the disposable copy's source (empty rejected)";
		return nullptr;
	}
	std::string which;
	if (IsProtectedPath(path.ToStd(), which)) {
		error = "refusing to open protected checkpoint location: " + String(which.c_str());
		return nullptr;
	}
	if (!FileExists(path)) {
		error = "DeepCFR model file not found: " + path;
		return nullptr;
	}
	String data = LoadFile(path);
	if (data.IsEmpty()) {
		error = "failed to read DeepCFR model: " + path;
		return nullptr;
	}
	String actual = SHA256String(data);
	if (ToUpper(actual) != ToUpper(expectedSha)) {
		error = "SHA256 mismatch for " + path + ": expected " + ToUpper(expectedSha) + ", got " + ToUpper(actual);
		return nullptr;
	}

	LlmConfig pcfg;
	pcfg.LoadDefault();
	pcfg.net_type = LlmConfig::NET_POLICY;
	pcfg.use_fixed_head_rms_norm = pcfg.use_fixed_head_output_constraint = pcfg.use_attention_weight_constraint = true;
	auto player = std::make_shared<LlmPlayer>();
	player->Init(pcfg);
	if (!player->Load(path)) {
		error = "failed to load policy: " + path;
		return nullptr;
	}
	player->RestoreArchitectureMask();
	player->SetThreads(1);
	if (player->GetArchitecture() != 1) {
		error = Format("unexpected architecture %d (expected 1)", player->GetArchitecture());
		return nullptr;
	}
	if (player->GetLogitMaskSize() != Arch1ActionMapping::kPolicyOutputCount) {
		error = "arch1 mask does not cover the 16 policy outputs";
		return nullptr;
	}
	return player;
}

class TestRandomDecider : public DeepCfrDecider {
public:
	explicit TestRandomDecider(unsigned seed) : state(seed * 2654435761u + 1u) {}

	std::vector<double> PolicyProbs(const DeepCfrQuery&) override
	{
		// 16 pseudo-random weights; the legal argmax then varies across branches.
		std::vector<double> probs(16);
		for (double& p : probs) {
			state = state * 1664525u + 1013904223u;
			p = (double)((state >> 8) & 0xFFFF) / 65536.0;
		}
		return probs;
	}

private:
	unsigned state;
};

} // namespace

DeepCfrDeciderFactory MakeTestRandomDeciderFactory(unsigned seed)
{
	return [seed](int seat) -> std::shared_ptr<DeepCfrDecider> {
		return std::make_shared<TestRandomDecider>(seed + (unsigned)seat * 7919u);
	};
}

bool MakeVerifiedDeepCfrDeciderFactory(const String& policy_path, const String& expected_sha256,
                                       const Vector<int>& seats, DeepCfrDeciderFactory& out, String& error)
{
	if (!RaiseCentersMatchMapping()) {
		error = "arch1 raise-bucket centers differ from the legacy DeepCfrPlayer copy";
		return false;
	}
	std::shared_ptr<LlmPlayer> model = LoadVerifiedArch1(policy_path, expected_sha256, error);
	if (!model) return false;

	std::vector<int> allowed;
	for (int i = 0; i < seats.GetCount(); ++i) allowed.push_back(seats[i]);
	out = [model, allowed](int seat) -> std::shared_ptr<DeepCfrDecider> {
		if (!allowed.empty() && std::find(allowed.begin(), allowed.end(), seat) == allowed.end())
			return nullptr;
		return std::make_shared<VerifiedArch1Decider>(model);
	};
	return true;
}

// SD-CFR trajectory-sampling decider: one loaded advantage-net policy per
// iteration; each hand re-samples the active net with probability proportional
// to its iteration number and plays that net's regret-matched strategy
// consistently for the whole hand (Steinberger et al. section 5.1). The mixture
// equals CFR's linear average strategy in expectation, restoring the mixing
// that a single late-iteration net (regret matching over a saturated cumulative
// advantage) loses.
class EnsembleTrajectoryDecider : public DeepCfrDecider {
public:
	struct Member {
		std::shared_ptr<LlmPlayer> model;
		std::shared_ptr<DeepCfrAgent> agent;
		int iteration = 0;
	};

	void Add(std::shared_ptr<LlmPlayer> model, int iteration)
	{
		Member m;
		m.model = std::move(model);
		m.iteration = iteration;
		m.agent = std::make_shared<DeepCfrAgent>(m.model.get());
		total_weight += std::max(1, iteration);
		members.push_back(std::move(m));
	}

	std::vector<double> PolicyProbs(const DeepCfrQuery& q) override
	{
		bool new_hand = false;
		for (const DeepCfrVirtualEvent& e : q.events)
			if (e.kind == DeepCfrVirtualEvent::HandStarted) { new_hand = true; break; }
		if (new_hand || active >= members.size())
			active = PickWeighted();

		auto& m = members[active];
		for (const DeepCfrVirtualEvent& e : q.events) m.agent->OnPokerEvent(ToGameEvent(e));

		poker::Observation obs;
		obs.seat = 0;
		obs.stack = q.stack;
		obs.street_committed = q.street_committed;
		obs.current_bet = q.current_bet;
		obs.to_call = q.to_call;
		obs.min_raise = q.min_raise;
		obs.max_target = q.max_target;
		obs.can_raise = q.can_raise;
		obs.hole = {{q.hole[0], q.hole[1]}};
		obs.board_count = q.board_count;
		for (int i = 0; i < 5; ++i) obs.board[i] = q.board[i];
		poker::PlayerState hero;
		hero.seat = 0;
		hero.stack = q.stack;
		hero.committed = q.pot;
		hero.street_committed = q.street_committed;
		poker::PlayerState opponent;
		opponent.seat = 1;
		obs.players = {hero, opponent};

		m.agent->Act(obs);
		const Vector<double>& probs = m.agent->GetLastProbs();
		if (probs.GetCount() != 16) return std::vector<double>();
		std::vector<double> out;
		out.reserve(16);
		for (int i = 0; i < 16; ++i) out.push_back(probs[i]);
		return out;
	}

private:
	size_t PickWeighted()
	{
		if (members.empty()) return 0;
		double x = rand01();
		double acc = 0.0;
		for (size_t i = 0; i < members.size(); ++i) {
			acc += std::max(1, members[i].iteration) / total_weight;
			if (x <= acc) return i;
		}
		return members.size() - 1;
	}

	double rand01()
	{
		seed_offset = (seed_offset * 6364136223846793005LL + 1442695040888963407LL) & 0x7fffffffffffffffLL;
		return (double)(seed_offset >> 11) / 9007199254740992.0;
	}

	std::vector<Member> members;
	double total_weight = 0.0;
	size_t active = 0;
	unsigned long long seed_offset = 88172645463325252ULL;

public:
	void Seed(unsigned long long s) { seed_offset = s ? s : 88172645463325252ULL; }
};

bool MakeEnsembleTrajectorySamplingFactory(const String& checkpoint_dir,
                                           int iteration_from, int iteration_to,
                                           const Vector<int>& seats,
                                           DeepCfrDeciderFactory& out, String& error)
{
	if (!RaiseCentersMatchMapping()) {
		error = "arch1 raise-bucket centers differ from the legacy DeepCfrPlayer copy";
		return false;
	}
	if (iteration_from < 1 || iteration_to < iteration_from) {
		error = "ensemble iteration range is empty";
		return false;
	}
	String dir = checkpoint_dir;
	if (dir.GetCount() && dir.Right(1) != "/") dir += "/";
	int loaded = 0;
	auto ensemble = std::make_shared<EnsembleTrajectoryDecider>();
	for (int it = iteration_from; it <= iteration_to; ++it) {
		String path = dir + Format("model_v1_arch1_iter%d_policy.bin", it);
		if (!FileExists(path)) continue;
		std::string which;
		if (IsProtectedPath(path.ToStd(), which)) {
			error = "refusing to open protected checkpoint location: " + String(which.c_str());
			return false;
		}
		String data = LoadFile(path);
		if (data.IsEmpty()) {
			error = "failed to read ensemble policy: " + path;
			return false;
		}
		LlmConfig pcfg;
		pcfg.LoadDefault();
		pcfg.net_type = LlmConfig::NET_POLICY;
		pcfg.use_fixed_head_rms_norm = pcfg.use_fixed_head_output_constraint = pcfg.use_attention_weight_constraint = true;
		auto player = std::make_shared<LlmPlayer>();
		player->Init(pcfg);
		if (!player->Load(path)) {
			error = "failed to load ensemble policy: " + path;
			return false;
		}
		player->RestoreArchitectureMask();
		player->SetThreads(1);
		if (player->GetArchitecture() != 1 || player->GetLogitMaskSize() != Arch1ActionMapping::kPolicyOutputCount) {
			error = "ensemble policy is not arch1 with the 16-output mask: " + path;
			return false;
		}
		ensemble->Add(std::move(player), it);
		loaded++;
	}
	if (loaded == 0) {
		error = "no ensemble policies found in " + checkpoint_dir;
		return false;
	}
	std::vector<int> allowed;
	for (int i = 0; i < seats.GetCount(); ++i) allowed.push_back(seats[i]);
	std::shared_ptr<EnsembleTrajectoryDecider> shared = std::move(ensemble);
	out = [shared, allowed](int seat) -> std::shared_ptr<DeepCfrDecider> {
		if (!allowed.empty() && std::find(allowed.begin(), allowed.end(), seat) == allowed.end())
			return nullptr;
		auto decider = std::make_shared<EnsembleTrajectoryDecider>(*shared);
		decider->Seed(0x9E3779B97F4A7C15ULL * (unsigned long long)(seat + 1));
		return decider;
	};
	return true;
}

bool MakeVerifiedDeepCfrDeciderFactoryFromCatalog(const String& catalog_path, const String& set_name,
                                                  const Vector<int>& seats,
                                                  DeepCfrDeciderFactory& out, String& error)
{
	if (!RaiseCentersMatchMapping()) {
		error = "arch1 raise-bucket centers differ from the legacy DeepCfrPlayer copy";
		return false;
	}
	Vector<CheckpointSetInfo> catalog;
	if (!LoadCheckpointCatalog(catalog_path, catalog, error)) return false;
	CheckpointSetInfo set;
	One<LlmPlayer> model;
	One<LlmPlayer> value_model;
	if (!LoadVerifiedCheckpointSet(catalog, set_name, set, model, value_model, error)) return false;
	value_model.Clear(); // the legacy path plays with the policy only

	std::vector<int> allowed;
	for (int i = 0; i < seats.GetCount(); ++i) allowed.push_back(seats[i]);
	// One<LlmPlayer> is move-only; detach into a shared_ptr so the factory
	// can be copied safely.
	std::shared_ptr<LlmPlayer> shared(model.Detach());
	out = [shared, allowed](int seat) -> std::shared_ptr<DeepCfrDecider> {
		if (!allowed.empty() && std::find(allowed.begin(), allowed.end(), seat) == allowed.end())
			return nullptr;
		return std::make_shared<VerifiedArch1Decider>(shared);
	};
	return true;
}

END_UPP_NAMESPACE
