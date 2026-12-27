#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace hagemi::install_journal {
enum class Operation { fresh, upgrade, remove };
enum class Direction { forward, rollback };
enum class Phase { ready, intent, committed, reverted };
enum class Image { absent, previous, incoming, foreign };
enum class Step { unregister_previous, retire_previous, publish_incoming, register_incoming };
enum class Recovery { manual, persist_intent, execute_forward, execute_reverse, record_completion,
                      commit_ready, rollback_complete, cleanup_ready, done };

struct Snapshot {
  Image active, parked, staged, registration;
};
inline bool operator==(Snapshot a,Snapshot b) noexcept {
  return a.active==b.active && a.parked==b.parked && a.staged==b.staged && a.registration==b.registration;
}
inline bool operator!=(Snapshot a,Snapshot b) noexcept { return !(a==b); }
struct Record {
  Operation operation;
  Direction direction;
  Phase phase;
  unsigned completed;
  std::string nonce, previous_digest, incoming_digest;
};

inline bool hex_id(std::string_view s,std::size_t size) noexcept {
  if (s.size()!=size) return false;
  bool nonzero=false;
  for (char c:s) {
    if (!((c>='0'&&c<='9')||(c>='a'&&c<='f'))) return false;
    nonzero |= c!='0';
  }
  return nonzero;
}
inline unsigned step_count(Operation op) noexcept {
  switch(op) {
    case Operation::fresh:return 2;
    case Operation::upgrade:return 4;
    case Operation::remove:return 2;
  }
  return 0;
}
inline bool valid(const Record& r) noexcept {
  const auto n=step_count(r.operation);
  if (!n||r.completed>n||!hex_id(r.nonce,32)) return false;
  if (r.direction!=Direction::forward&&r.direction!=Direction::rollback) return false;
  switch(r.operation) {
    case Operation::fresh:
      if (r.previous_digest!="-"||!hex_id(r.incoming_digest,64)) return false;
      break;
    case Operation::upgrade:
      if (!hex_id(r.previous_digest,64)||!hex_id(r.incoming_digest,64)||
          r.previous_digest==r.incoming_digest) return false;
      break;
    case Operation::remove:
      if (!hex_id(r.previous_digest,64)||r.incoming_digest!="-") return false;
      break;
    default:return false;
  }
  switch(r.phase) {
    case Phase::ready:return true;
    case Phase::intent:return r.direction==Direction::forward?r.completed<n:r.completed>0;
    case Phase::committed:return r.direction==Direction::forward&&r.completed==n;
    case Phase::reverted:return r.direction==Direction::rollback&&r.completed==0;
  }
  return false;
}

inline std::optional<Step> step_at(Operation op,unsigned index) noexcept {
  constexpr std::array fresh{Step::publish_incoming,Step::register_incoming};
  constexpr std::array upgrade{Step::unregister_previous,Step::retire_previous,
                               Step::publish_incoming,Step::register_incoming};
  constexpr std::array remove{Step::unregister_previous,Step::retire_previous};
  if (index>=step_count(op)) return std::nullopt;
  switch(op) {
    case Operation::fresh:return fresh[index];
    case Operation::upgrade:return upgrade[index];
    case Operation::remove:return remove[index];
  }
  return std::nullopt;
}
inline std::optional<Step> pending_step(const Record& r) noexcept {
  if (!valid(r)||r.phase!=Phase::intent) return std::nullopt;
  return step_at(r.operation,r.direction==Direction::forward?r.completed:r.completed-1);
}
inline std::optional<Snapshot> expected(Operation op,unsigned completed) noexcept {
  if (!step_count(op)||completed>step_count(op)) return std::nullopt;
  Snapshot s{Image::absent,Image::absent,Image::absent,Image::absent};
  if (op!=Operation::fresh) s.active=s.registration=Image::previous;
  if (op!=Operation::remove) s.staged=Image::incoming;
  for (unsigned i=0;i<completed;++i) {
    switch(*step_at(op,i)) {
      case Step::unregister_previous:s.registration=Image::absent;break;
      case Step::retire_previous:s.active=Image::absent;s.parked=Image::previous;break;
      case Step::publish_incoming:s.active=Image::incoming;s.staged=Image::absent;break;
      case Step::register_incoming:s.registration=Image::incoming;break;
    }
  }
  return s;
}
inline Recovery recover(const Record& r,Snapshot observed) noexcept {
  if (!valid(r)) return Recovery::manual;
  const auto before=*expected(r.operation,r.completed);
  if (r.phase==Phase::committed||r.phase==Phase::reverted) {
    auto cleaned=before;
    // Cleanup is a separate later operation: only product-owned parked and
    // staged generations. No caller is authorized to delete user data here.
    cleaned.parked=cleaned.staged=Image::absent;
    if (observed==cleaned) return Recovery::done;
    if (observed==before) return Recovery::cleanup_ready;
    return Recovery::manual;
  }
  if (r.phase==Phase::intent) {
    if (observed==before)
      return r.direction==Direction::forward?Recovery::execute_forward:Recovery::execute_reverse;
    const auto next=r.direction==Direction::forward?r.completed+1:r.completed-1;
    if (observed==*expected(r.operation,next)) return Recovery::record_completion;
    return Recovery::manual;
  }
  if (observed!=before) return Recovery::manual;
  if (r.direction==Direction::forward&&r.completed==step_count(r.operation))
    return Recovery::commit_ready;
  if (r.direction==Direction::rollback&&r.completed==0) return Recovery::rollback_complete;
  return Recovery::persist_intent;
}

// Each returned record is a proposal: a caller must durably persist/read it
// back before performing any effect. No action here mutates disk or registry.
inline std::optional<Record> intent(Record r,Snapshot observed) {
  if (recover(r,observed)!=Recovery::persist_intent) return std::nullopt;
  r.phase=Phase::intent;return r;
}
inline std::optional<Record> complete(Record r,Snapshot observed) {
  if (recover(r,observed)!=Recovery::record_completion) return std::nullopt;
  r.completed=r.direction==Direction::forward?r.completed+1:r.completed-1;
  r.phase=Phase::ready;return r;
}
inline std::optional<Record> clear_unapplied(Record r,Snapshot observed) {
  const auto action=recover(r,observed);
  if (r.phase!=Phase::intent||(action!=Recovery::execute_forward&&action!=Recovery::execute_reverse))
    return std::nullopt;
  r.phase=Phase::ready;return r;
}
inline std::optional<Record> start_rollback(Record r,Snapshot observed) {
  if (!valid(r)||r.phase!=Phase::ready||r.direction!=Direction::forward||
      observed!=*expected(r.operation,r.completed)) return std::nullopt;
  r.direction=Direction::rollback;return r;
}
// Reconcile a pending forward intent and persist the rollback direction
// in the SAME record transition. There must be no durable forward/ready
// gap after acknowledging rollback. Partial/foreign state remains blocked.
inline std::optional<Record> reconcile_and_start_rollback(Record r,Snapshot observed) {
  if (!valid(r)||r.direction!=Direction::forward) return std::nullopt;
  if (r.phase==Phase::ready) return start_rollback(r,observed);
  if (r.phase!=Phase::intent) return std::nullopt;
  const auto action=recover(r,observed);
  if (action==Recovery::record_completion) ++r.completed;
  else if (action!=Recovery::execute_forward) return std::nullopt;
  r.phase=Phase::ready; r.direction=Direction::rollback; return r;
}
inline std::optional<Record> finish(Record r,Snapshot observed) {
  const auto action=recover(r,observed);
  if (action==Recovery::commit_ready) r.phase=Phase::committed;
  else if (action==Recovery::rollback_complete) r.phase=Phase::reverted;
  else return std::nullopt;
  return r;
}
inline std::optional<std::string> encode(const Record& r) {
  if (!valid(r)) return std::nullopt;
  const char op=r.operation==Operation::fresh?'i':r.operation==Operation::upgrade?'u':'r';
  const char direction=r.direction==Direction::forward?'f':'b';
  const char phase=r.phase==Phase::ready?'r':r.phase==Phase::intent?'i':r.phase==Phase::committed?'c':'b';
  std::string out="HAGEMI-INSTALL-JOURNAL-1\n";
  out+=op;out+='\n';out+=direction;out+='\n';out+=phase;out+='\n';
  out+=char('0'+r.completed);out+='\n';out+=r.nonce;out+='\n';
  out+=r.previous_digest;out+='\n';out+=r.incoming_digest;out+='\n';
  return out;
}
inline std::optional<Record> decode(std::string_view text) {
  if (text.empty()||text.size()>256) return std::nullopt;
  std::array<std::string_view,8> lines{};
  for (auto& line:lines) {
    const auto end=text.find('\n');
    if (end==std::string_view::npos) return std::nullopt;
    line=text.substr(0,end);text.remove_prefix(end+1);
  }
  if (!text.empty()||lines[0]!="HAGEMI-INSTALL-JOURNAL-1"||
      lines[1].size()!=1||lines[2].size()!=1||lines[3].size()!=1||
      lines[4].size()!=1||lines[4][0]<'0'||lines[4][0]>'4') return std::nullopt;
  Record r{};
  switch(lines[1][0]) { case 'i':r.operation=Operation::fresh;break;case 'u':r.operation=Operation::upgrade;break;
    case 'r':r.operation=Operation::remove;break;default:return std::nullopt; }
  switch(lines[2][0]) {case 'f':r.direction=Direction::forward;break;case 'b':r.direction=Direction::rollback;break;default:return std::nullopt;}
  switch(lines[3][0]) {case 'r':r.phase=Phase::ready;break;case 'i':r.phase=Phase::intent;break;
    case 'c':r.phase=Phase::committed;break;case 'b':r.phase=Phase::reverted;break;default:return std::nullopt;}
  r.completed=static_cast<unsigned>(lines[4][0]-'0');r.nonce=lines[5];r.previous_digest=lines[6];r.incoming_digest=lines[7];
  return valid(r)?std::optional<Record>(r):std::nullopt;
}
inline bool legal_successor(const std::optional<Record>& old,const Record& next) noexcept {
  if (!valid(next)) return false;
  if (!old) return next.phase==Phase::ready&&next.direction==Direction::forward&&next.completed==0;
  const auto& p=*old;
  if (!valid(p)||p.operation!=next.operation||p.nonce!=next.nonce||
      p.previous_digest!=next.previous_digest||p.incoming_digest!=next.incoming_digest) return false;
  if (p.direction!=next.direction) {
    if(p.direction!=Direction::forward||next.direction!=Direction::rollback||next.phase!=Phase::ready) return false;
    // The caller must observe the exact pre/post state before choosing one
    // of these legal records; the store validates shape and identity only.
    if(p.phase==Phase::ready) return p.completed==next.completed;
    return p.phase==Phase::intent&&(p.completed==next.completed||p.completed+1==next.completed);
  }
  if (p.phase==Phase::ready) {
    if (p.completed!=next.completed) return false;
    return next.phase==Phase::intent||next.phase==Phase::committed||next.phase==Phase::reverted;
  }
  if (p.phase==Phase::intent&&next.phase==Phase::ready) {
    const unsigned completed=p.direction==Direction::forward?p.completed+1:p.completed-1;
    return next.completed==p.completed||next.completed==completed;
  }
  return false;
}

} // namespace hagemi::install_journal
