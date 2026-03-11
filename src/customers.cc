#include "breakwater/customers.h"

#include "breakwater/hash.h"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace breakwater {
namespace {

[[nodiscard]] bool valid_text(std::string_view value, std::size_t maximum) {
  return !value.empty() && value.size() <= maximum &&
         value.find_first_of("\r\n|") == std::string_view::npos;
}

[[nodiscard]] Result<void> validate_contacts(const std::vector<ContactEndpoint>& contacts) {
  if (contacts.size() > 100) {
    return Error{ErrorCode::limit_exceeded, "customer has too many contact endpoints"};
  }
  std::set<std::string> ids;
  for (const ContactEndpoint& contact : contacts) {
    if (!valid_text(contact.id, 120) || !ids.insert(contact.id).second ||
        !valid_text(contact.address, 500) || !valid_text(contact.language, 20) ||
        contact.priority == 0 || contact.priority > 10000) {
      return Error{ErrorCode::invalid_argument, "customer contact endpoint is invalid"};
    }
  }
  return {};
}

[[nodiscard]] double class_score(const CustomerClass value, const ImpactPolicy& policy) {
  switch (value) {
    case CustomerClass::hospital: return policy.hospital_score;
    case CustomerClass::emergency_service: return policy.emergency_score;
    case CustomerClass::care_home: return policy.care_home_score;
    case CustomerClass::school: return policy.school_score;
    case CustomerClass::food_service: return policy.food_service_score;
    case CustomerClass::residential:
    case CustomerClass::commercial:
    case CustomerClass::industrial:
      return 0.0;
  }
  return 0.0;
}

[[nodiscard]] ImpactPriority priority_for(const double score, const ImpactPolicy& policy) {
  if (score >= policy.critical_threshold) return ImpactPriority::critical;
  if (score >= policy.urgent_threshold) return ImpactPriority::urgent;
  if (score >= policy.elevated_threshold) return ImpactPriority::elevated;
  return ImpactPriority::routine;
}

[[nodiscard]] bool terminal_delivery(const DeliveryState state) {
  return state == DeliveryState::delivered || state == DeliveryState::acknowledged ||
         state == DeliveryState::cancelled;
}

[[nodiscard]] bool attempt_transition_allowed(DeliveryState from, DeliveryState to) {
  if (terminal_delivery(from)) return false;
  return to == DeliveryState::sent || to == DeliveryState::delivered ||
         to == DeliveryState::failed;
}

[[nodiscard]] std::string message_key(
    const Advisory& advisory, const CustomerImpact& impact, const ContactEndpoint& contact) {
  return advisory.id.value() + ':' + std::to_string(advisory.notices.back().revision) + ':' +
         impact.customer_id + ':' + contact.id;
}

}  // namespace

Result<void> validate_customer(const CustomerAccount& customer) {
  if (!valid_text(customer.id, 120) || !valid_text(customer.name, 200) ||
      customer.service_node.empty() || customer.occupants > 1000000) {
    return Error{ErrorCode::invalid_argument, "customer identity or service details are invalid"};
  }
  for (const std::string& tag : customer.tags) {
    if (!valid_text(tag, 80)) return Error{ErrorCode::invalid_argument, "customer tag is invalid"};
  }
  return validate_contacts(customer.contacts);
}

Result<void> CustomerRegistry::add(CustomerAccount account) {
  if (auto valid = validate_customer(account); !valid) return valid.error();
  if (!accounts_.emplace(account.id, std::move(account)).second) {
    return Error{ErrorCode::duplicate_record, "customer identifier is duplicated"};
  }
  return {};
}

Result<void> CustomerRegistry::update_contacts(
    const std::string_view customer_id, std::vector<ContactEndpoint> contacts) {
  const auto found = accounts_.find(std::string(customer_id));
  if (found == accounts_.end()) return Error{ErrorCode::missing_record, "customer does not exist"};
  if (auto valid = validate_contacts(contacts); !valid) return valid.error();
  found->second.contacts = std::move(contacts);
  return {};
}

Result<ImpactSummary> CustomerRegistry::assess(
    const AdvisoryBoundary& boundary, const ImpactPolicy& policy) const {
  if (auto valid = validate_advisory_boundary(boundary); !valid) return valid.error();
  if (!std::isfinite(policy.critical_threshold) || !std::isfinite(policy.urgent_threshold) ||
      !std::isfinite(policy.elevated_threshold) || policy.critical_threshold < policy.urgent_threshold ||
      policy.urgent_threshold < policy.elevated_threshold || policy.elevated_threshold < 0.0 ||
      policy.occupant_weight < 0.0) {
    return Error{ErrorCode::invalid_argument, "customer impact policy is invalid"};
  }
  ImpactSummary result;
  for (const auto& [id, customer] : accounts_) {
    if (!boundary.nodes.contains(customer.service_node)) continue;
    CustomerImpact impact;
    impact.customer_id = id;
    impact.score = class_score(customer.customer_class, policy) +
                   static_cast<double>(customer.occupants) * policy.occupant_weight;
    if (class_score(customer.customer_class, policy) > 0.0) {
      impact.reasons.push_back("priority customer class: " +
                               customer_class_name(customer.customer_class));
    }
    if (customer.medically_vulnerable) {
      impact.score += policy.medically_vulnerable_score;
      impact.reasons.push_back("medically vulnerable account");
    }
    if (customer.mobility_support_required) {
      impact.score += policy.mobility_support_score;
      impact.reasons.push_back("mobility support required");
    }
    if (!customer.alternate_water_supply) {
      impact.score += policy.no_alternate_supply_score;
      impact.reasons.push_back("no alternate water supply recorded");
    }
    impact.priority = priority_for(impact.score, policy);
    for (const ContactEndpoint& contact : customer.contacts) {
      if (contact.emergency_opt_in) impact.eligible_contacts.push_back(contact);
    }
    std::sort(impact.eligible_contacts.begin(), impact.eligible_contacts.end(),
              [](const ContactEndpoint& left, const ContactEndpoint& right) {
                return std::tie(left.priority, left.channel, left.id) <
                       std::tie(right.priority, right.channel, right.id);
              });
    result.estimated_people += customer.occupants;
    ++result.affected_accounts;
    ++result.by_class[customer.customer_class];
    if (impact.priority == ImpactPriority::critical) ++result.critical_accounts;
    if (impact.eligible_contacts.empty()) ++result.accounts_without_contact;
    result.customers.push_back(std::move(impact));
  }
  std::sort(result.customers.begin(), result.customers.end(),
            [](const CustomerImpact& left, const CustomerImpact& right) {
              if (left.priority != right.priority) return left.priority > right.priority;
              if (left.score != right.score) return left.score > right.score;
              return left.customer_id < right.customer_id;
            });
  return result;
}

const std::map<std::string, CustomerAccount>& CustomerRegistry::accounts() const noexcept {
  return accounts_;
}

NotificationLedger::NotificationLedger(NotificationPolicy policy) : policy_(std::move(policy)) {}

Result<std::vector<NotificationMessage>> NotificationLedger::prepare(
    const Advisory& advisory, const ImpactSummary& impact, std::string subject,
    std::map<std::string, std::string> body_by_language, const Timestamp queued_at) {
  if ((advisory.state != AdvisoryState::issued && advisory.state != AdvisoryState::revised &&
       advisory.state != AdvisoryState::clearance_pending) || advisory.notices.empty() ||
      !valid_text(subject, 300) || body_by_language.empty() || policy_.maximum_messages == 0 ||
      policy_.maximum_attempts == 0 || policy_.retry_delay_seconds < 0) {
    return Error{ErrorCode::invalid_argument, "notification request or policy is invalid"};
  }
  for (const auto& [language, body] : body_by_language) {
    if (!valid_text(language, 20) || body.empty() || body.size() > 20000) {
      return Error{ErrorCode::invalid_argument, "notification language or body is invalid"};
    }
  }
  std::vector<NotificationMessage> prepared;
  for (const CustomerImpact& customer : impact.customers) {
    std::set<ContactChannel> selected_channels;
    for (const ContactEndpoint& contact : customer.eligible_contacts) {
      if (!contact.verified &&
          !(policy_.include_unverified_for_critical &&
            customer.priority == ImpactPriority::critical)) {
        if (policy_.require_verified_contact) continue;
      }
      if (policy_.one_contact_per_channel && !selected_channels.insert(contact.channel).second) {
        continue;
      }
      const std::string key = message_key(advisory, customer, contact);
      if (deduplication_keys_.contains(key)) continue;
      if (deliveries_.size() + prepared.size() >= policy_.maximum_messages) {
        return Error{ErrorCode::limit_exceeded, "notification message limit exceeded"};
      }
      const auto localized = body_by_language.find(contact.language);
      const auto fallback = body_by_language.find("en");
      if (localized == body_by_language.end() && fallback == body_by_language.end()) {
        continue;
      }
      NotificationMessage message;
      message.id = "msg-" + hex_digest(sha256(key)).substr(0, 24);
      message.advisory_id = advisory.id;
      message.notice_revision = advisory.notices.back().revision;
      message.customer_id = customer.customer_id;
      message.contact_id = contact.id;
      message.channel = contact.channel;
      message.destination = contact.address;
      message.language = localized != body_by_language.end() ? contact.language : "en";
      message.subject = subject;
      message.body = localized != body_by_language.end() ? localized->second : fallback->second;
      message.priority = customer.priority;
      message.queued_at = queued_at;
      prepared.push_back(std::move(message));
      deduplication_keys_.insert(key);
    }
  }
  for (const NotificationMessage& message : prepared) {
    deliveries_.emplace(
        message.id,
        NotificationDelivery{message, DeliveryState::queued, {}, std::nullopt});
  }
  return prepared;
}

Result<void> NotificationLedger::record_attempt(
    const std::string_view message_id, const Timestamp occurred_at, const DeliveryState state,
    std::string provider_reference, std::string detail) {
  const auto found = deliveries_.find(std::string(message_id));
  if (found == deliveries_.end()) return Error{ErrorCode::missing_record, "message does not exist"};
  NotificationDelivery& delivery = found->second;
  if (!attempt_transition_allowed(delivery.state, state) ||
      occurred_at < delivery.message.queued_at ||
      (!delivery.attempts.empty() && occurred_at < delivery.attempts.back().occurred_at) ||
      delivery.attempts.size() >= policy_.maximum_attempts ||
      (!provider_reference.empty() && !valid_text(provider_reference, 300)) ||
      (!detail.empty() && detail.size() > 1000)) {
    return Error{ErrorCode::invalid_transition, "delivery attempt is invalid in current state"};
  }
  delivery.state = state;
  delivery.attempts.push_back(DeliveryAttempt{
      static_cast<std::uint32_t>(delivery.attempts.size() + 1U), occurred_at, state,
      std::move(provider_reference), std::move(detail)});
  return {};
}

Result<void> NotificationLedger::acknowledge(
    const std::string_view message_id, const Timestamp acknowledged_at, const std::string actor) {
  const auto found = deliveries_.find(std::string(message_id));
  if (found == deliveries_.end()) return Error{ErrorCode::missing_record, "message does not exist"};
  NotificationDelivery& delivery = found->second;
  if ((delivery.state != DeliveryState::sent && delivery.state != DeliveryState::delivered) ||
      acknowledged_at < delivery.message.queued_at || !valid_text(actor, 160)) {
    return Error{ErrorCode::invalid_transition, "message cannot be acknowledged in current state"};
  }
  delivery.state = DeliveryState::acknowledged;
  delivery.acknowledged_at = acknowledged_at;
  return {};
}

std::vector<const NotificationDelivery*> NotificationLedger::retryable(
    const Timestamp now) const {
  std::vector<const NotificationDelivery*> result;
  for (const auto& [id, delivery] : deliveries_) {
    static_cast<void>(id);
    if (delivery.state != DeliveryState::failed ||
        delivery.attempts.size() >= policy_.maximum_attempts || delivery.attempts.empty()) {
      continue;
    }
    if (now.seconds_since_epoch() - delivery.attempts.back().occurred_at.seconds_since_epoch() >=
        policy_.retry_delay_seconds) {
      result.push_back(&delivery);
    }
  }
  std::sort(result.begin(), result.end(), [](const NotificationDelivery* left,
                                             const NotificationDelivery* right) {
    if (left->message.priority != right->message.priority) {
      return left->message.priority > right->message.priority;
    }
    return left->message.id < right->message.id;
  });
  return result;
}

const std::map<std::string, NotificationDelivery>& NotificationLedger::deliveries() const noexcept {
  return deliveries_;
}

std::string customer_class_name(const CustomerClass customer_class) {
  switch (customer_class) {
    case CustomerClass::residential: return "residential";
    case CustomerClass::commercial: return "commercial";
    case CustomerClass::industrial: return "industrial";
    case CustomerClass::hospital: return "hospital";
    case CustomerClass::care_home: return "care_home";
    case CustomerClass::school: return "school";
    case CustomerClass::food_service: return "food_service";
    case CustomerClass::emergency_service: return "emergency_service";
  }
  return "unknown";
}

std::string contact_channel_name(const ContactChannel channel) {
  switch (channel) {
    case ContactChannel::sms: return "sms";
    case ContactChannel::voice: return "voice";
    case ContactChannel::email: return "email";
    case ContactChannel::operator_call: return "operator_call";
    case ContactChannel::door_hanger: return "door_hanger";
  }
  return "unknown";
}

}  // namespace breakwater
