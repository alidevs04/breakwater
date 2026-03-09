#ifndef BREAKWATER_CUSTOMERS_H
#define BREAKWATER_CUSTOMERS_H

#include "breakwater/advisory.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace breakwater {

enum class CustomerClass {
  residential,
  commercial,
  industrial,
  hospital,
  care_home,
  school,
  food_service,
  emergency_service,
};

enum class ContactChannel { sms, voice, email, operator_call, door_hanger };
enum class DeliveryState { queued, sent, delivered, failed, acknowledged, cancelled };
enum class ImpactPriority { routine, elevated, urgent, critical };

struct ContactEndpoint {
  std::string id;
  ContactChannel channel{ContactChannel::sms};
  std::string address;
  std::string language{"en"};
  bool verified{false};
  bool emergency_opt_in{true};
  std::uint32_t priority{100};
};

struct CustomerAccount {
  std::string id;
  std::string name;
  CustomerClass customer_class{CustomerClass::residential};
  NodeId service_node;
  std::size_t occupants{1};
  bool medically_vulnerable{false};
  bool mobility_support_required{false};
  bool alternate_water_supply{false};
  std::vector<ContactEndpoint> contacts;
  std::set<std::string> tags;
};

struct CustomerImpact {
  std::string customer_id;
  ImpactPriority priority{ImpactPriority::routine};
  double score{0.0};
  std::vector<std::string> reasons;
  std::vector<ContactEndpoint> eligible_contacts;
};

struct ImpactSummary {
  std::vector<CustomerImpact> customers;
  std::size_t affected_accounts{0};
  std::size_t estimated_people{0};
  std::size_t critical_accounts{0};
  std::size_t accounts_without_contact{0};
  std::map<CustomerClass, std::size_t> by_class;
};

struct ImpactPolicy {
  double hospital_score{1000.0};
  double emergency_score{900.0};
  double care_home_score{800.0};
  double school_score{500.0};
  double food_service_score{400.0};
  double medically_vulnerable_score{600.0};
  double mobility_support_score{300.0};
  double no_alternate_supply_score{100.0};
  double occupant_weight{0.5};
  double critical_threshold{800.0};
  double urgent_threshold{500.0};
  double elevated_threshold{200.0};
};

struct NotificationMessage {
  std::string id;
  AdvisoryId advisory_id;
  std::uint64_t notice_revision{0};
  std::string customer_id;
  std::string contact_id;
  ContactChannel channel{ContactChannel::sms};
  std::string destination;
  std::string language;
  std::string subject;
  std::string body;
  ImpactPriority priority{ImpactPriority::routine};
  Timestamp queued_at;
};

struct DeliveryAttempt {
  std::uint32_t number{1};
  Timestamp occurred_at;
  DeliveryState state{DeliveryState::queued};
  std::string provider_reference;
  std::string detail;
};

struct NotificationDelivery {
  NotificationMessage message;
  DeliveryState state{DeliveryState::queued};
  std::vector<DeliveryAttempt> attempts;
  std::optional<Timestamp> acknowledged_at;
};

struct NotificationPolicy {
  std::size_t maximum_messages{1000000};
  std::uint32_t maximum_attempts{4};
  std::int64_t retry_delay_seconds{15 * 60};
  bool require_verified_contact{true};
  bool include_unverified_for_critical{true};
  bool one_contact_per_channel{true};
};

class CustomerRegistry {
 public:
  [[nodiscard]] Result<void> add(CustomerAccount account);
  [[nodiscard]] Result<void> update_contacts(
      std::string_view customer_id, std::vector<ContactEndpoint> contacts);
  [[nodiscard]] Result<ImpactSummary> assess(
      const AdvisoryBoundary& boundary, const ImpactPolicy& policy = {}) const;
  [[nodiscard]] const std::map<std::string, CustomerAccount>& accounts() const noexcept;

 private:
  std::map<std::string, CustomerAccount> accounts_;
};

class NotificationLedger {
 public:
  explicit NotificationLedger(NotificationPolicy policy = {});

  [[nodiscard]] Result<std::vector<NotificationMessage>> prepare(
      const Advisory& advisory, const ImpactSummary& impact, std::string subject,
      std::map<std::string, std::string> body_by_language, Timestamp queued_at);
  [[nodiscard]] Result<void> record_attempt(
      std::string_view message_id, Timestamp occurred_at, DeliveryState state,
      std::string provider_reference, std::string detail);
  [[nodiscard]] Result<void> acknowledge(
      std::string_view message_id, Timestamp acknowledged_at, std::string actor);
  [[nodiscard]] std::vector<const NotificationDelivery*> retryable(Timestamp now) const;
  [[nodiscard]] const std::map<std::string, NotificationDelivery>& deliveries() const noexcept;

 private:
  NotificationPolicy policy_;
  std::map<std::string, NotificationDelivery> deliveries_;
  std::set<std::string> deduplication_keys_;
};

[[nodiscard]] Result<void> validate_customer(const CustomerAccount& customer);
[[nodiscard]] std::string customer_class_name(CustomerClass customer_class);
[[nodiscard]] std::string contact_channel_name(ContactChannel channel);

}  // namespace breakwater

#endif

