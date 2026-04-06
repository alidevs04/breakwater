#include "breakwater/telemetry.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <set>
#include <tuple>

namespace breakwater {
namespace {

[[nodiscard]] bool valid_id(const std::string_view value) {
  return !value.empty() && value.size() <= 120 &&
         value.find_first_of("\r\n|") == std::string_view::npos;
}

[[nodiscard]] bool accepted_quality(const ObservationQuality quality) {
  return quality == ObservationQuality::good || quality == ObservationQuality::estimated;
}

[[nodiscard]] Result<void> validate_pressure_policy(const PressureLossPolicy& policy) {
  if (!std::isfinite(policy.absolute_threshold_kpa) || policy.absolute_threshold_kpa < 0.0 ||
      !std::isfinite(policy.baseline_drop_fraction) || policy.baseline_drop_fraction <= 0.0 ||
      policy.baseline_drop_fraction >= 1.0 || policy.persistence_seconds <= 0 ||
      policy.minimum_observations == 0 || policy.minimum_sensors == 0) {
    return Error{ErrorCode::invalid_argument, "pressure loss policy is invalid"};
  }
  return {};
}

[[nodiscard]] std::vector<double> accepted_values(
    const std::vector<Observation>& observations, const Timestamp from, const Timestamp to) {
  std::vector<double> values;
  for (const Observation& observation : observations) {
    if (observation.observed_at >= from && observation.observed_at <= to &&
        accepted_quality(observation.quality)) {
      values.push_back(observation.value);
    }
  }
  return values;
}

[[nodiscard]] double median(std::vector<double> values) {
  if (values.empty()) return 0.0;
  std::sort(values.begin(), values.end());
  const std::size_t middle = values.size() / 2;
  if (values.size() % 2U == 1U) return values[middle];
  return (values[middle - 1] + values[middle]) / 2.0;
}

}  // namespace

Result<void> validate_sensor(const Sensor& sensor) {
  if (!valid_id(sensor.id) || (sensor.node_id.has_value() == sensor.pipe_id.has_value()) ||
      !std::isfinite(sensor.minimum_value) || !std::isfinite(sensor.maximum_value) ||
      sensor.maximum_value <= sensor.minimum_value || !std::isfinite(sensor.accuracy) ||
      sensor.accuracy < 0.0 || sensor.expected_interval_seconds <= 0 ||
      sensor.expected_interval_seconds > 86400 ||
      sensor.calibration_expires_at <= sensor.calibrated_at) {
    return Error{ErrorCode::invalid_argument, "sensor definition is invalid"};
  }
  return {};
}

TelemetryStore::TelemetryStore(TelemetryPolicy policy) : policy_(std::move(policy)) {}

Result<void> TelemetryStore::register_sensor(Sensor sensor) {
  if (auto valid = validate_sensor(sensor); !valid) return valid.error();
  if (sensors_.size() >= policy_.maximum_sensors) {
    return Error{ErrorCode::limit_exceeded, "sensor count exceeds policy"};
  }
  if (!sensors_.emplace(sensor.id, std::move(sensor)).second) {
    return Error{ErrorCode::duplicate_record, "sensor identifier is duplicated"};
  }
  return {};
}

Result<void> TelemetryStore::ingest(
    Observation observation, const Timestamp received_at) {
  const auto sensor = sensors_.find(observation.sensor_id);
  if (sensor == sensors_.end()) return Error{ErrorCode::missing_record, "sensor does not exist"};
  if (!sensor->second.enabled) return Error{ErrorCode::conflict, "sensor is disabled"};
  if (!std::isfinite(observation.value) || observation.source_sequence == 0 ||
      observation.observed_at.seconds_since_epoch() - received_at.seconds_since_epoch() >
          policy_.maximum_future_skew_seconds) {
    return Error{ErrorCode::invalid_argument, "observation value, sequence, or time is invalid"};
  }
  if (observation.value < sensor->second.minimum_value ||
      observation.value > sensor->second.maximum_value) {
    observation.quality = ObservationQuality::bad;
  }
  auto& series = observations_[observation.sensor_id];
  if (series.size() >= policy_.maximum_observations_per_sensor) {
    return Error{ErrorCode::limit_exceeded, "sensor observation count exceeds policy"};
  }
  const auto duplicate = std::find_if(series.begin(), series.end(), [&](const Observation& existing) {
    return existing.source_sequence == observation.source_sequence ||
           existing.observed_at == observation.observed_at;
  });
  if (duplicate != series.end()) {
    return Error{ErrorCode::duplicate_record, "observation sequence or timestamp is duplicated"};
  }
  const auto position = std::lower_bound(series.begin(), series.end(), observation,
      [](const Observation& left, const Observation& right) {
        return std::tie(left.observed_at, left.source_sequence) <
               std::tie(right.observed_at, right.source_sequence);
      });
  // Reserve capacity before inserting to avoid repeated small reallocations when
  // ingesting many observations for a single sensor.
  if (series.capacity() == series.size()) series.reserve(series.size() + 64);
  series.insert(position, std::move(observation));
  return {};
}

Result<void> TelemetryStore::ingest_batch(
    std::vector<Observation> observations, const Timestamp received_at) {
  if (observations.empty() || observations.size() > 100000) {
    return Error{ErrorCode::invalid_argument, "observation batch size is invalid"};
  }
  TelemetryStore proposed = *this;
  for (Observation& observation : observations) {
    if (auto ingested = proposed.ingest(std::move(observation), received_at); !ingested) {
      return ingested.error();
    }
  }
  *this = std::move(proposed);
  return {};
}

Result<WindowStatistics> TelemetryStore::statistics(
    const std::string_view sensor_id, const Timestamp from, const Timestamp to) const {
  const auto sensor = sensors_.find(std::string(sensor_id));
  if (sensor == sensors_.end()) return Error{ErrorCode::missing_record, "sensor does not exist"};
  if (to < from) return Error{ErrorCode::invalid_argument, "statistics window is reversed"};
  WindowStatistics result;
  result.sensor_id = std::string(sensor_id);
  result.from = from;
  result.to = to;
  std::vector<double> values;
  std::optional<Timestamp> previous;
  const auto series = observations_.find(std::string(sensor_id));
  if (series != observations_.end()) {
    for (const Observation& observation : series->second) {
      if (observation.observed_at < from || observation.observed_at > to) continue;
      if (!accepted_quality(observation.quality)) {
        ++result.rejected_count;
        continue;
      }
      if (previous.has_value() &&
          observation.observed_at.seconds_since_epoch() - previous->seconds_since_epoch() >
              sensor->second.expected_interval_seconds *
                  static_cast<std::int64_t>(policy_.gap_interval_multiplier)) {
        ++result.gap_count;
      }
      previous = observation.observed_at;
      values.push_back(observation.value);
      ++result.accepted_count;
    }
  }
  if (values.empty()) return result;
  result.minimum = *std::min_element(values.begin(), values.end());
  result.maximum = *std::max_element(values.begin(), values.end());
  result.mean = std::accumulate(values.begin(), values.end(), 0.0) /
                static_cast<double>(values.size());
  result.median = median(values);
  double squared = 0.0;
  for (const double value : values) squared += (value - result.mean) * (value - result.mean);
  result.standard_deviation = std::sqrt(squared / static_cast<double>(values.size()));
  if (series != observations_.end()) {
    for (const Observation& observation : series->second) {
      if (observation.observed_at >= from && observation.observed_at <= to &&
          accepted_quality(observation.quality) &&
          std::abs(observation.value - result.median) >
              sensor->second.accuracy * policy_.outlier_accuracy_multiplier) {
        result.outlier_times.push_back(observation.observed_at);
      }
    }
  }
  return result;
}

Result<PressureLossEvidence> TelemetryStore::detect_pressure_loss(
    const std::vector<std::string>& sensor_ids, const Timestamp baseline_from,
    const Timestamp baseline_to, const Timestamp event_from, const Timestamp event_to,
    const PressureLossPolicy& policy) const {
  if (auto valid = validate_pressure_policy(policy); !valid) return valid.error();
  if (sensor_ids.empty() || baseline_to <= baseline_from || event_to <= event_from ||
      event_from < baseline_to) {
    return Error{ErrorCode::invalid_argument, "pressure loss windows or sensors are invalid"};
  }
  PressureLossEvidence result;
  result.window_start = event_from;
  result.window_end = event_to;
  std::set<std::string> unique;
  for (const std::string& id : sensor_ids) {
    if (!unique.insert(id).second) {
      return Error{ErrorCode::duplicate_record, "pressure sensor is repeated", 0, id};
    }
    const auto sensor = sensors_.find(id);
    if (sensor == sensors_.end() || sensor->second.kind != SensorKind::pressure_kpa) {
      return Error{ErrorCode::relationship_error, "pressure evidence references invalid sensor", 0,
                   id};
    }
    const auto series = observations_.find(id);
    if (series == observations_.end()) {
      result.reasons.push_back(id + ": no observations");
      continue;
    }
    const std::vector<double> baseline =
        accepted_values(series->second, baseline_from, baseline_to);
    std::vector<Observation> event_values;
    for (const Observation& observation : series->second) {
      if (observation.observed_at >= event_from && observation.observed_at <= event_to &&
          accepted_quality(observation.quality)) {
        event_values.push_back(observation);
      }
    }
    if (baseline.size() < policy.minimum_observations ||
        event_values.size() < policy.minimum_observations) {
      result.reasons.push_back(id + ": insufficient observations");
      continue;
    }
    const double baseline_median = median(baseline);
    const double threshold = std::min(
        policy.absolute_threshold_kpa, baseline_median * policy.baseline_drop_fraction);
    std::size_t run = 0;
    std::optional<Timestamp> run_start;
    double minimum = event_values.front().value;
    bool sustained = false;
    for (const Observation& observation : event_values) {
      minimum = std::min(minimum, observation.value);
      if (observation.value <= threshold) {
        if (run == 0) run_start = observation.observed_at;
        ++run;
        if (run >= policy.minimum_observations && run_start.has_value() &&
            observation.observed_at.seconds_since_epoch() - run_start->seconds_since_epoch() >=
                policy.persistence_seconds) {
          sustained = true;
        }
      } else {
        run = 0;
        run_start.reset();
      }
    }
    result.minimum_pressure_by_sensor[id] = minimum;
    if (sustained) {
      result.confirming_sensors.push_back(id);
    } else {
      result.reasons.push_back(id + ": pressure loss was not sustained");
    }
  }
  result.confirmed = result.confirming_sensors.size() >= policy.minimum_sensors;
  if (!result.confirmed) result.reasons.push_back("too few sensors confirmed sustained pressure loss");
  return result;
}

const std::map<std::string, Sensor>& TelemetryStore::sensors() const noexcept { return sensors_; }

const std::map<std::string, std::vector<Observation>>& TelemetryStore::observations() const noexcept {
  return observations_;
}

std::string sensor_kind_name(const SensorKind kind) {
  switch (kind) {
    case SensorKind::pressure_kpa: return "pressure_kpa";
    case SensorKind::flow_lps: return "flow_lps";
    case SensorKind::chlorine_mg_l: return "chlorine_mg_l";
    case SensorKind::turbidity_ntu: return "turbidity_ntu";
  }
  return "unknown";
}

}  // namespace breakwater
