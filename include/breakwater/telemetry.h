#ifndef BREAKWATER_TELEMETRY_H
#define BREAKWATER_TELEMETRY_H

#include "breakwater/network.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace breakwater {

enum class SensorKind { pressure_kpa, flow_lps, chlorine_mg_l, turbidity_ntu };
enum class ObservationQuality { good, suspect, bad, maintenance, estimated };

struct Sensor {
  std::string id;
  SensorKind kind{SensorKind::pressure_kpa};
  std::optional<NodeId> node_id;
  std::optional<PipeId> pipe_id;
  double minimum_value{0.0};
  double maximum_value{0.0};
  double accuracy{0.0};
  std::int64_t expected_interval_seconds{300};
  Timestamp calibrated_at;
  Timestamp calibration_expires_at;
  bool enabled{true};
};

struct Observation {
  std::string sensor_id;
  Timestamp observed_at;
  double value{0.0};
  ObservationQuality quality{ObservationQuality::good};
  std::uint64_t source_sequence{0};
};

struct TelemetryPolicy {
  std::size_t maximum_sensors{100000};
  std::size_t maximum_observations_per_sensor{1000000};
  std::int64_t maximum_future_skew_seconds{300};
  double outlier_accuracy_multiplier{5.0};
  std::size_t gap_interval_multiplier{3};
};

struct WindowStatistics {
  std::string sensor_id;
  Timestamp from;
  Timestamp to;
  std::size_t accepted_count{0};
  std::size_t rejected_count{0};
  double minimum{0.0};
  double maximum{0.0};
  double mean{0.0};
  double median{0.0};
  double standard_deviation{0.0};
  std::size_t gap_count{0};
  std::vector<Timestamp> outlier_times;
};

struct PressureLossPolicy {
  double absolute_threshold_kpa{70.0};
  double baseline_drop_fraction{0.5};
  std::int64_t persistence_seconds{600};
  std::size_t minimum_observations{3};
  std::size_t minimum_sensors{1};
};

struct PressureLossEvidence {
  bool confirmed{false};
  Timestamp window_start;
  Timestamp window_end;
  std::vector<std::string> confirming_sensors;
  std::map<std::string, double> minimum_pressure_by_sensor;
  std::vector<std::string> reasons;
};

class TelemetryStore {
 public:
  explicit TelemetryStore(TelemetryPolicy policy = {});

  [[nodiscard]] Result<void> register_sensor(Sensor sensor);
  [[nodiscard]] Result<void> ingest(Observation observation, Timestamp received_at);
  [[nodiscard]] Result<void> ingest_batch(
      std::vector<Observation> observations, Timestamp received_at);
  [[nodiscard]] Result<WindowStatistics> statistics(
      std::string_view sensor_id, Timestamp from, Timestamp to) const;
  [[nodiscard]] Result<PressureLossEvidence> detect_pressure_loss(
      const std::vector<std::string>& sensor_ids, Timestamp baseline_from,
      Timestamp baseline_to, Timestamp event_from, Timestamp event_to,
      const PressureLossPolicy& policy = {}) const;

  [[nodiscard]] const std::map<std::string, Sensor>& sensors() const noexcept;
  [[nodiscard]] const std::map<std::string, std::vector<Observation>>& observations() const noexcept;

 private:
  TelemetryPolicy policy_;
  std::map<std::string, Sensor> sensors_;
  std::map<std::string, std::vector<Observation>> observations_;
};

[[nodiscard]] Result<void> validate_sensor(const Sensor& sensor);
[[nodiscard]] std::string sensor_kind_name(SensorKind kind);

}  // namespace breakwater

#endif

