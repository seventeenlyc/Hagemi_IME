#pragma once
#include "install_journal.hpp"

namespace hagemi::install_journal {
// Exact digest observations supplied by a trusted observer under the SAME
// exclusive root lease as the journal replacement. "-" means independently
// verified absent. Unknown/partial evidence must be represented by nullopt,
// not by "-". Evidence owns its digest bytes, and present images must be independently verified in full.
struct DigestSnapshot {
  std::string active, parked, staged, registration;
};

// Terminal committed install/upgrade owns incoming; committed remove owns
// nothing. Rollback restores previous (or absence for a fresh install).
inline std::optional<std::string> terminal_active_digest(const Record& terminal) {
  if(!valid(terminal)) return std::nullopt;
  if(terminal.phase==Phase::committed) return terminal.incoming_digest;
  if(terminal.phase==Phase::reverted) return terminal.previous_digest;
  return std::nullopt;
}

// A separate transition, not a legal_successor. It never authorizes any
// effect or cleanup. A new explicit request may adopt an already verified
// staged generation with exactly its intended digest. No parked generation,
// partial registration or differing active generation may be displaced.
inline bool legal_terminal_rollover(const Record& terminal,const Record& initial,
                                    const std::optional<DigestSnapshot>& observed) {
  const auto active=terminal_active_digest(terminal);
  if(!active||!legal_successor(std::nullopt,initial)||terminal.nonce==initial.nonce||
     !observed) return false;
  return *active==initial.previous_digest &&
         observed->active==*active && observed->registration==*active &&
         observed->parked=="-" && observed->staged==initial.incoming_digest;
}
} // namespace hagemi::install_journal
