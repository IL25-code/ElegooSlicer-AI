// SPDX-License-Identifier: AGPL-3.0-only
// Elegoo's cloud allows one live session per account, so signing in on a second PC ends the session
// on the first. Upstream treats that as a logout. Here the first PC keeps its login, waits, and
// reconnects when its user comes back (UserNetworkManager).
#pragma once

#include <atomic>

namespace Slic3r::AISlicer {

class SessionHandover
{
public:
    // Another PC took the session.
    void taken() { m_state = State::Taken; }

    // The user is back at this PC. True if there was a session to take back.
    bool take_back() { return advance(State::Taken, State::Reconnect); }

    // The monitor starts the reconnect that take_back() asked for. True once per take_back().
    bool begin_reconnect() { return advance(State::Reconnect, State::Held); }

    // A fresh login or a logout.
    void reset() { m_state = State::Held; }

    bool held() const { return m_state == State::Held; }
    bool taken_elsewhere() const { return m_state == State::Taken; }
    bool reconnect_due() const { return m_state == State::Reconnect; }

private:
    enum class State { Held, Taken, Reconnect };

    bool advance(State from, State to) { return m_state.compare_exchange_strong(from, to); }

    std::atomic<State> m_state{State::Held};
};

} // namespace Slic3r::AISlicer
