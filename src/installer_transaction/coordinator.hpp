#pragma once
#include "../installer_journal/install_journal.hpp"

namespace hagemi::installer_transaction {
using namespace hagemi::install_journal;
enum class ReadStatus { absent, present, blocked };
enum class PersistStatus { applied, refused, ambiguous };
enum class TickResult { progressed, done, no_effect, blocked };
struct Readback { ReadStatus status; std::optional<Record> record; };

// Production implementation MUST hold an authenticated product root, lease,
// independently verified generation manifests and exact registration identity.
// Observe must return no value on any partial/foreign/unverifiable state.
// No implementation of privileged effects is supplied by this coordinator.
class Backend {
 public:
  virtual ~Backend()=default;
  virtual Readback read()=0;
  virtual PersistStatus persist(const std::optional<Record>& previous,const Record& next)=0;
  virtual std::optional<Snapshot> observe(const Record& record)=0;
  virtual void apply(const Record& intent_record,Step step)=0;
  virtual void cleanup(const Record& terminal_record)=0;
};

inline bool exact_record(const Record& a,const Record& b) {
  const auto x=encode(a),y=encode(b);return x&&y&&x==y;
}
inline bool matches(const Readback& actual,const Record& expected) {
  return actual.status==ReadStatus::present&&actual.record&&exact_record(*actual.record,expected);
}
inline bool durable(Backend& b,const std::optional<Record>& previous,const Record& next) {
  // An ambiguous return never authorizes an effect, even if a later read
  // seems correct. A new explicit tick can recover from the persisted record.
  return legal_successor(previous,next)&&b.persist(previous,next)==PersistStatus::applied&&matches(b.read(),next);
}
inline TickResult begin(Backend& b,const Record& initial) noexcept {
  try {
    if(!legal_successor(std::nullopt,initial)) return TickResult::blocked;
    const auto read=b.read();
    if(read.status!=ReadStatus::absent||read.record) return TickResult::blocked;
    const auto observed=b.observe(initial);
    if(!observed||recover(initial,*observed)!=Recovery::persist_intent) return TickResult::blocked;
    return durable(b,std::nullopt,initial)?TickResult::progressed:TickResult::blocked;
  } catch(...) {return TickResult::blocked;}
}

inline TickResult write_transition(Backend& b,const Record& current,const std::optional<Record>& next) {
  if(!next||!matches(b.read(),current)) return TickResult::blocked;
  return durable(b,current,*next)?TickResult::progressed:TickResult::blocked;
}

// One bounded operation or one persisted transition per call. No internal
// retries and no effect after a failed/ambiguous journal update.
// A new invocation always re-reads the durable record and observed state.
inline TickResult advance(Backend& b) noexcept {
  try {
    const auto first=b.read();
    if(first.status!=ReadStatus::present||!first.record||!valid(*first.record)) return TickResult::blocked;
    const auto& r=*first.record;
    const auto observed=b.observe(r);
    if(!observed) return TickResult::blocked;
    const auto action=recover(r,*observed);
    switch(action) {
      case Recovery::persist_intent:return write_transition(b,r,intent(r,*observed));
      case Recovery::record_completion:return write_transition(b,r,complete(r,*observed));
      case Recovery::commit_ready:
      case Recovery::rollback_complete:return write_transition(b,r,finish(r,*observed));
      case Recovery::done:return TickResult::done;
      case Recovery::execute_forward:
      case Recovery::execute_reverse: {
        const auto step=pending_step(r);
        // Mandatory read-back and state recheck just before every effect.
        // The backend's exclusive product lease prevents legitimate peers
        // from changing this verified state after the recheck.
        if(!step||!matches(b.read(),r)||b.observe(r)!=observed) return TickResult::blocked;
        b.apply(r,*step);
        if(!matches(b.read(),r)) return TickResult::blocked;
        const auto after=b.observe(r);
        if(!after) return TickResult::blocked;
        if(recover(r,*after)==Recovery::record_completion) return TickResult::progressed;
        if(*after==*observed) return TickResult::no_effect;
        return TickResult::blocked;
      }
      case Recovery::cleanup_ready: {
        if(!matches(b.read(),r)||b.observe(r)!=observed) return TickResult::blocked;
        b.cleanup(r);
        if(!matches(b.read(),r)) return TickResult::blocked;
        const auto after=b.observe(r);
        if(!after) return TickResult::blocked;
        if(recover(r,*after)==Recovery::done) return TickResult::done;
        if(*after==*observed) return TickResult::no_effect;
        return TickResult::blocked;
      }
      case Recovery::manual:return TickResult::blocked;
    }
    return TickResult::blocked;
  } catch(...) {return TickResult::blocked;}
}

// Explicit rollback request, never implicit after an ambiguous failure.
// If the pending effect is already applied, first persist completion; if
// still unapplied, first clear intent. The next explicit call then switches
// direction while stable. Terminal records cannot be rolled back here.
inline TickResult request_rollback(Backend& b) noexcept {
  try {
    const auto first=b.read();
    if(first.status!=ReadStatus::present||!first.record||!valid(*first.record))return TickResult::blocked;
    const auto& r=*first.record;
    if(r.direction!=Direction::forward||r.phase==Phase::committed||r.phase==Phase::reverted) return TickResult::blocked;
    const auto observed=b.observe(r);
    if(!observed) return TickResult::blocked;
    if(r.phase==Phase::intent) {
      if(recover(r,*observed)==Recovery::record_completion) return write_transition(b,r,complete(r,*observed));
      return write_transition(b,r,clear_unapplied(r,*observed));
    }
    return write_transition(b,r,start_rollback(r,*observed));
  } catch(...) {return TickResult::blocked;}
}
} // namespace hagemi::installer_transaction
