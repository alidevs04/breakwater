#include "breakwater/sampling.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace breakwater {
namespace {

[[nodiscard]] bool valid_text(std::string_view value, std::size_t maximum) {
  return !value.empty() && value.size() <= maximum &&
         value.find_first_of("\r\n|") == std::string_view::npos;
}

[[nodiscard]] Result<void> validate_actor(
    std::string_view actor, std::string_view organization) {
  if (!valid_text(actor, 160) || !valid_text(organization, 160)) {
    return Error{ErrorCode::invalid_argument, "custody actor or organization is invalid"};
  }
  return {};
}

[[nodiscard]] bool transition_allowed(SampleState from, CustodyAction action) {
  switch (action) {
    case CustodyAction::collected:
      return from == SampleState::scheduled;
    case CustodyAction::transferred:
      return from == SampleState::collected;
    case CustodyAction::received:
      return from == SampleState::collected;
    case CustodyAction::analyzed:
      return from == SampleState::received;
    case CustodyAction::invalidated:
      return from != SampleState::analyzed && from != SampleState::invalidated;
    case CustodyAction::scheduled:
      return false;
  }
  return false;
}

[[nodiscard]] const SamplingRound* find_round(
    const SamplingPlan& plan, std::uint32_t number) {
  const auto found = std::find_if(plan.rounds.begin(), plan.rounds.end(),
      [number](const SamplingRound& round) { return round.number == number; });
  return found == plan.rounds.end() ? nullptr : &*found;
}

[[nodiscard]] SampleAssessment assess_sample(
    const SampleRecord& sample, const SamplingSite& site, const SamplingRound& round,
    const ClearancePolicy& policy, const Timestamp evaluated_at) {
  SampleAssessment assessment;
  assessment.sample_id = sample.id;
  if (sample.state == SampleState::invalidated) {
    assessment.reasons.push_back("sample was invalidated: " + sample.invalidation_reason);
    return assessment;
  }
  if (sample.state != SampleState::analyzed || !sample.result.has_value() ||
      !sample.collected_at.has_value() || !sample.received_at.has_value()) {
    assessment.reasons.push_back("sample lifecycle is incomplete");
    return assessment;
  }
  const Timestamp collected = sample.collected_at.value();
  const Timestamp received = sample.received_at.value();
  const LaboratoryResult& result = sample.result.value();
  if (collected < round.opens_at || collected > round.closes_at) {
    assessment.reasons.push_back("collection time is outside the sampling round window");
  }
  if (received < collected) {
    assessment.reasons.push_back("laboratory receipt precedes collection");
  } else if (received.seconds_since_epoch() - collected.seconds_since_epoch() >
             policy.maximum_transit_seconds) {
    assessment.reasons.push_back("sample transit exceeded policy");
  }
  if (result.analyzed_at < received) {
    assessment.reasons.push_back("analysis precedes laboratory receipt");
  }
  if (evaluated_at.seconds_since_epoch() - collected.seconds_since_epoch() >
      policy.maximum_sample_age_seconds) {
    assessment.reasons.push_back("sample is older than clearance policy allows");
  }
  if (!result.quality_control_accepted) {
    assessment.reasons.push_back("laboratory quality control was not accepted");
  }
  if (!std::isfinite(result.sample_temperature_celsius) ||
      result.sample_temperature_celsius < 0.0 || result.sample_temperature_celsius > 40.0) {
    assessment.reasons.push_back("sample temperature is outside accepted range");
  }
  if (site.purposes.contains(SamplingPurpose::bacteriological) ||
      site.purposes.contains(SamplingPurpose::return_to_service)) {
    if (policy.require_total_coliform_absent) {
      if (!result.total_coliform_present.has_value()) {
        assessment.reasons.push_back("total coliform result is missing");
      } else if (result.total_coliform_present.value()) {
        assessment.reasons.push_back("total coliform was detected");
      }
    }
    if (policy.require_e_coli_absent) {
      if (!result.e_coli_present.has_value()) {
        assessment.reasons.push_back("E. coli result is missing");
      } else if (result.e_coli_present.value()) {
        assessment.reasons.push_back("E. coli was detected");
      }
    }
  }
  if (site.purposes.contains(SamplingPurpose::disinfectant_residual) ||
      site.purposes.contains(SamplingPurpose::return_to_service)) {
    if (!result.chlorine_residual.has_value()) {
      assessment.reasons.push_back("chlorine residual is missing");
    } else if (result.chlorine_residual->value() < policy.minimum_chlorine_mg_l) {
      assessment.reasons.push_back("chlorine residual is below policy minimum");
    }
  }
  if (site.purposes.contains(SamplingPurpose::turbidity) ||
      site.purposes.contains(SamplingPurpose::return_to_service)) {
    if (!result.turbidity.has_value()) {
      assessment.reasons.push_back("turbidity result is missing");
    } else if (result.turbidity->value() > policy.maximum_turbidity_ntu) {
      assessment.reasons.push_back("turbidity exceeds policy maximum");
    }
  }
  assessment.acceptable = assessment.reasons.empty();
  return assessment;
}

}  // namespace

Result<void> validate_sampling_plan(const SamplingPlan& plan) {
  if (!valid_text(plan.id, 120) || plan.advisory_id.empty() || plan.revision == 0 ||
      !valid_text(plan.approved_by, 160)) {
    return Error{ErrorCode::invalid_argument, "sampling plan identity or approval is invalid"};
  }
  if (plan.sites.empty() || plan.sites.size() > 10000 || plan.rounds.empty() ||
      plan.rounds.size() > 100) {
    return Error{ErrorCode::invalid_argument, "sampling plan site or round count is invalid"};
  }
  for (const auto& [id, site] : plan.sites) {
    if (id != site.id || !valid_text(site.id, 120) || site.node_id.empty() ||
        !valid_text(site.description, 300) || site.purposes.empty()) {
      return Error{ErrorCode::invalid_argument, "sampling site is invalid", 0, id};
    }
  }
  std::set<std::uint32_t> round_numbers;
  Timestamp previous_open;
  bool first = true;
  for (const SamplingRound& round : plan.rounds) {
    if (round.number == 0 || !round_numbers.insert(round.number).second ||
        round.closes_at <= round.opens_at || round.site_ids.empty()) {
      return Error{ErrorCode::invalid_argument, "sampling round is invalid"};
    }
    if (!first && round.opens_at <= previous_open) {
      return Error{ErrorCode::invalid_argument, "sampling rounds are not chronological"};
    }
    first = false;
    previous_open = round.opens_at;
    std::set<std::string> unique_sites;
    for (const std::string& site_id : round.site_ids) {
      if (!plan.sites.contains(site_id) || !unique_sites.insert(site_id).second) {
        return Error{ErrorCode::relationship_error,
                     "sampling round references missing or duplicate site", 0, site_id};
      }
    }
  }
  return {};
}

Result<void> validate_clearance_policy(const ClearancePolicy& policy) {
  if (policy.required_rounds == 0 || policy.required_rounds > 20 ||
      policy.minimum_round_spacing_seconds < 0 || policy.maximum_sample_age_seconds <= 0 ||
      policy.maximum_transit_seconds <= 0 || !std::isfinite(policy.minimum_chlorine_mg_l) ||
      policy.minimum_chlorine_mg_l < 0.0 || policy.minimum_chlorine_mg_l > 20.0 ||
      !std::isfinite(policy.maximum_turbidity_ntu) || policy.maximum_turbidity_ntu <= 0.0 ||
      policy.maximum_turbidity_ntu > 1000.0) {
    return Error{ErrorCode::invalid_argument, "clearance policy contains invalid limits"};
  }
  return {};
}

Result<void> SamplingRegistry::register_plan(SamplingPlan plan) {
  if (auto valid = validate_sampling_plan(plan); !valid) return valid.error();
  if (!plans_.emplace(plan.id, std::move(plan)).second) {
    return Error{ErrorCode::duplicate_record, "sampling plan identifier is duplicated"};
  }
  return {};
}

Result<void> SamplingRegistry::schedule_sample(SampleRecord sample) {
  if (sample.id.empty() || !valid_text(sample.plan_id, 120) || !valid_text(sample.site_id, 120) ||
      sample.round_number == 0 || sample.state != SampleState::scheduled ||
      sample.collected_at.has_value() || sample.received_at.has_value() ||
      sample.result.has_value() || sample.revision == 0) {
    return Error{ErrorCode::invalid_argument, "scheduled sample is invalid"};
  }
  const auto plan = plans_.find(sample.plan_id);
  if (plan == plans_.end()) return Error{ErrorCode::missing_record, "sampling plan does not exist"};
  const SamplingRound* round = find_round(plan->second, sample.round_number);
  if (round == nullptr || !plan->second.sites.contains(sample.site_id) ||
      std::find(round->site_ids.begin(), round->site_ids.end(), sample.site_id) ==
          round->site_ids.end()) {
    return Error{ErrorCode::relationship_error, "sample does not match plan round and site"};
  }
  sample.custody.push_back(CustodyEvent{
      CustodyAction::scheduled, plan->second.created_at, plan->second.approved_by,
      "utility", "scheduled by approved sampling plan"});
  if (!samples_.emplace(sample.id, std::move(sample)).second) {
    return Error{ErrorCode::duplicate_record, "sample identifier is duplicated"};
  }
  return {};
}

Result<void> SamplingRegistry::collect(
    const SampleId& sample_id, const Timestamp collected_at, std::string collector,
    std::string organization, std::string note) {
  if (auto valid = validate_actor(collector, organization); !valid) return valid.error();
  const auto found = samples_.find(sample_id);
  if (found == samples_.end()) return Error{ErrorCode::missing_record, "sample does not exist"};
  SampleRecord& sample = found->second;
  if (!transition_allowed(sample.state, CustodyAction::collected)) {
    return Error{ErrorCode::invalid_transition, "sample cannot be collected in current state"};
  }
  const SamplingPlan& plan = plans_.at(sample.plan_id);
  const SamplingRound* round = find_round(plan, sample.round_number);
  if (round == nullptr || collected_at < round->opens_at || collected_at > round->closes_at) {
    return Error{ErrorCode::invalid_argument, "collection time is outside scheduled round"};
  }
  sample.state = SampleState::collected;
  sample.collected_at = collected_at;
  sample.custody.push_back(CustodyEvent{
      CustodyAction::collected, collected_at, std::move(collector), std::move(organization),
      std::move(note)});
  ++sample.revision;
  return {};
}

Result<void> SamplingRegistry::transfer(
    const SampleId& sample_id, const Timestamp transferred_at, std::string actor,
    std::string organization, std::string note) {
  if (auto valid = validate_actor(actor, organization); !valid) return valid.error();
  const auto found = samples_.find(sample_id);
  if (found == samples_.end()) return Error{ErrorCode::missing_record, "sample does not exist"};
  SampleRecord& sample = found->second;
  if (!transition_allowed(sample.state, CustodyAction::transferred) ||
      !sample.collected_at.has_value() || transferred_at < sample.collected_at.value()) {
    return Error{ErrorCode::invalid_transition, "sample transfer is out of sequence"};
  }
  if (!sample.custody.empty() && transferred_at < sample.custody.back().occurred_at) {
    return Error{ErrorCode::invalid_transition, "custody event time moved backwards"};
  }
  sample.custody.push_back(CustodyEvent{
      CustodyAction::transferred, transferred_at, std::move(actor), std::move(organization),
      std::move(note)});
  ++sample.revision;
  return {};
}

Result<void> SamplingRegistry::receive(
    const SampleId& sample_id, const Timestamp received_at, std::string receiver,
    std::string laboratory) {
  if (auto valid = validate_actor(receiver, laboratory); !valid) return valid.error();
  const auto found = samples_.find(sample_id);
  if (found == samples_.end()) return Error{ErrorCode::missing_record, "sample does not exist"};
  SampleRecord& sample = found->second;
  if (!transition_allowed(sample.state, CustodyAction::received) ||
      !sample.collected_at.has_value() || received_at < sample.collected_at.value() ||
      (!sample.custody.empty() && received_at < sample.custody.back().occurred_at)) {
    return Error{ErrorCode::invalid_transition, "laboratory receipt is out of sequence"};
  }
  sample.state = SampleState::received;
  sample.received_at = received_at;
  sample.custody.push_back(CustodyEvent{
      CustodyAction::received, received_at, std::move(receiver), std::move(laboratory), {}});
  ++sample.revision;
  return {};
}

Result<void> SamplingRegistry::analyze(
    const SampleId& sample_id, LaboratoryResult result, std::string analyst) {
  if (!valid_text(analyst, 160) || !valid_text(result.laboratory, 160) ||
      !valid_text(result.method, 160)) {
    return Error{ErrorCode::invalid_argument, "laboratory result identity is invalid"};
  }
  const auto found = samples_.find(sample_id);
  if (found == samples_.end()) return Error{ErrorCode::missing_record, "sample does not exist"};
  SampleRecord& sample = found->second;
  if (!transition_allowed(sample.state, CustodyAction::analyzed) ||
      !sample.received_at.has_value() || result.analyzed_at < sample.received_at.value()) {
    return Error{ErrorCode::invalid_transition, "sample analysis is out of sequence"};
  }
  sample.state = SampleState::analyzed;
  sample.result = std::move(result);
  sample.custody.push_back(CustodyEvent{
      CustodyAction::analyzed, sample.result->analyzed_at, std::move(analyst),
      sample.result->laboratory, sample.result->method});
  ++sample.revision;
  return {};
}

Result<void> SamplingRegistry::invalidate(
    const SampleId& sample_id, const Timestamp invalidated_at, std::string actor,
    std::string reason) {
  if (!valid_text(actor, 160) || !valid_text(reason, 500)) {
    return Error{ErrorCode::invalid_argument, "invalidation actor or reason is invalid"};
  }
  const auto found = samples_.find(sample_id);
  if (found == samples_.end()) return Error{ErrorCode::missing_record, "sample does not exist"};
  SampleRecord& sample = found->second;
  if (!transition_allowed(sample.state, CustodyAction::invalidated) ||
      (!sample.custody.empty() && invalidated_at < sample.custody.back().occurred_at)) {
    return Error{ErrorCode::invalid_transition, "sample cannot be invalidated in current state"};
  }
  sample.state = SampleState::invalidated;
  sample.invalidation_reason = reason;
  sample.custody.push_back(CustodyEvent{
      CustodyAction::invalidated, invalidated_at, std::move(actor), "utility", std::move(reason)});
  ++sample.revision;
  return {};
}

Result<ClearanceAssessment> SamplingRegistry::assess_clearance(
    const std::string_view plan_id, const ClearancePolicy& policy,
    const Timestamp evaluated_at) const {
  if (auto valid = validate_clearance_policy(policy); !valid) return valid.error();
  const auto plan_found = plans_.find(std::string(plan_id));
  if (plan_found == plans_.end()) return Error{ErrorCode::missing_record, "sampling plan does not exist"};
  const SamplingPlan& plan = plan_found->second;
  ClearanceAssessment result;
  std::map<std::uint32_t, Timestamp> round_latest;
  std::set<std::uint32_t> complete_rounds;

  for (const SamplingRound& round : plan.rounds) {
    bool round_complete = true;
    Timestamp latest;
    bool latest_set = false;
    for (const std::string& site_id : round.site_ids) {
      const SamplingSite& site = plan.sites.at(site_id);
      if (!site.required) continue;
      const SampleRecord* matched = nullptr;
      for (const auto& [sample_id, sample] : samples_) {
        static_cast<void>(sample_id);
        if (sample.plan_id == plan.id && sample.site_id == site_id &&
            sample.round_number == round.number) {
          matched = &sample;
          break;
        }
      }
      if (matched == nullptr) {
        result.missing_requirements.push_back(
            "round " + std::to_string(round.number) + " site " + site_id + " has no sample");
        round_complete = false;
        continue;
      }
      SampleAssessment assessment = assess_sample(*matched, site, round, policy, evaluated_at);
      if (!assessment.acceptable) {
        round_complete = false;
        for (const std::string& reason : assessment.reasons) {
          result.hold_reasons.push_back(matched->id.value() + ": " + reason);
        }
      } else if (matched->result.has_value()) {
        const Timestamp analyzed = matched->result->analyzed_at;
        if (!latest_set || analyzed > latest) {
          latest = analyzed;
          latest_set = true;
        }
      }
      result.samples.push_back(std::move(assessment));
    }
    if (round_complete && latest_set) {
      complete_rounds.insert(round.number);
      round_latest.emplace(round.number, latest);
    }
  }

  std::vector<std::uint32_t> qualifying(complete_rounds.begin(), complete_rounds.end());
  std::size_t consecutive = 0;
  Timestamp previous;
  bool previous_set = false;
  for (const std::uint32_t number : qualifying) {
    const Timestamp current = round_latest.at(number);
    if (!previous_set) {
      consecutive = 1;
    } else if (current.seconds_since_epoch() - previous.seconds_since_epoch() >=
               policy.minimum_round_spacing_seconds) {
      ++consecutive;
    } else {
      result.hold_reasons.push_back("qualifying rounds are too close together");
      consecutive = 1;
    }
    previous = current;
    previous_set = true;
    if (!result.latest_qualifying_result.has_value() ||
        current > result.latest_qualifying_result.value()) {
      result.latest_qualifying_result = current;
    }
  }
  if (!result.hold_reasons.empty()) {
    result.state = ClearanceState::hold;
  } else if (consecutive >= policy.required_rounds &&
             result.missing_requirements.empty()) {
    result.state = ClearanceState::eligible;
  } else {
    result.state = ClearanceState::incomplete;
    result.missing_requirements.push_back(
        "fewer than " + std::to_string(policy.required_rounds) +
        " qualifying rounds are complete");
  }
  return result;
}

const std::map<std::string, SamplingPlan>& SamplingRegistry::plans() const noexcept {
  return plans_;
}

const std::map<SampleId, SampleRecord>& SamplingRegistry::samples() const noexcept {
  return samples_;
}

std::string sample_state_name(const SampleState state) {
  switch (state) {
    case SampleState::scheduled: return "scheduled";
    case SampleState::collected: return "collected";
    case SampleState::received: return "received";
    case SampleState::analyzed: return "analyzed";
    case SampleState::invalidated: return "invalidated";
  }
  return "unknown";
}

}  // namespace breakwater

