// SPDX-License-Identifier: AGPL-3.0-only
#include <SessionHandover.hpp>

#include <catch2/catch_test_macros.hpp>

using Slic3r::AISlicer::SessionHandover;

TEST_CASE("A PC that lost the session does not take it back by itself", "[AISlicer][SessionHandover]")
{
    SessionHandover session;
    CHECK(session.held());
    session.taken();
    CHECK(session.taken_elsewhere());
    // The monitor asks on every tick. Two PCs answering yes here would evict each other for ever.
    for (int tick = 0; tick < 3; ++tick)
        CHECK_FALSE(session.begin_reconnect());
    CHECK(session.taken_elsewhere());
}

TEST_CASE("The user's return reconnects once", "[AISlicer][SessionHandover]")
{
    SessionHandover session;
    CHECK_FALSE(session.take_back()); // nothing was taken: a window activation changes nothing
    CHECK(session.held());

    session.taken();
    CHECK(session.take_back());
    CHECK_FALSE(session.take_back());
    CHECK(session.reconnect_due());
    CHECK_FALSE(session.held()); // no token refresh yet: elegoo-link refuses it until we reconnect

    CHECK(session.begin_reconnect());
    CHECK_FALSE(session.begin_reconnect());
    CHECK(session.held());
}

TEST_CASE("Losing the session again while reconnecting wins", "[AISlicer][SessionHandover]")
{
    SessionHandover session;
    session.taken();
    REQUIRE(session.take_back());
    SECTION("before the monitor picked it up")
    {
        session.taken();
        CHECK_FALSE(session.begin_reconnect());
    }
    SECTION("while it connects")
    {
        REQUIRE(session.begin_reconnect());
        session.taken();
    }
    CHECK(session.taken_elsewhere());
    CHECK(session.take_back());
}

TEST_CASE("Logging in or out forgets the handover", "[AISlicer][SessionHandover]")
{
    SessionHandover session;
    session.taken();
    session.reset();
    CHECK(session.held());
    CHECK_FALSE(session.take_back());
}
