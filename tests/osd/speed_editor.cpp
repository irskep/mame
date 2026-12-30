// license:BSD-3-Clause
#include "catch.hpp"

#include "modules/input/speed_editor.h"

TEST_CASE("Speed Editor accumulates relative jog reports across polls", "[osd]")
{
	osd::speed_editor_state state;
	uint8_t const forward[] = { 3, 0, 104, 1, 0, 0, 0 }; // +360
	uint8_t const reverse[] = { 3, 2, 152, 254, 255, 255, 0 }; // -360
	state.report(forward);
	state.report(forward);
	state.report(reverse);
	REQUIRE(state.consume(512) == 32);
	REQUIRE(state.consume(512) == 0);
	state.report(reverse);
	REQUIRE(state.consume(512) == -32);

	uint8_t tiny[] = { 3, 0, 1, 0, 0, 0, 0 };
	int total = 0;
	for (int i = 0; i < 5760; ++i)
	{
		state.report(tiny);
		total += state.consume(512);
	}
	REQUIRE(total == 512);
	tiny[1] = 1;
	state.report(tiny);
	tiny[1] = 3;
	state.report(tiny);
	state.report({ forward, 6 });
	REQUIRE(state.pending == 0);
	REQUIRE(state.remainder == 0);
}

TEST_CASE("Speed Editor key reports replace held keys independently of the wheel", "[osd]")
{
	osd::speed_editor_state state;
	uint8_t keys[13] = { 4, 7, 0, 8, 0, 60, 0, 255, 255 };
	uint8_t const jog[] = { 3, 0, 104, 1, 0, 0, 0 };
	state.report(keys);
	state.report(jog);
	state.report({ keys, 3 });
	REQUIRE(state.buttons[7] == 0x80);
	REQUIRE(state.buttons[8] == 0x80);
	REQUIRE(state.buttons[60] == 0x80);
	uint8_t const released[13] = { 4 };
	state.report(released);
	REQUIRE_FALSE(state.buttons[7]);
	REQUIRE_FALSE(state.buttons[8]);
	REQUIRE_FALSE(state.buttons[60]);
	REQUIRE(state.consume(512) == 32);
}

TEST_CASE("Speed Editor buffers reports delivered with the device match", "[osd]")
{
	osd::speed_editor_input input;
	uint8_t const keys[13] = { 4, 28, 0, 29 };
	uint8_t const jog[] = { 3, 0, 104, 1, 0, 0, 0 };

	// Matching and input callbacks can run together before the worker starts.
	input.connected();
	input.report(keys);
	input.report(jog);
	input.session_started();
	input.poll(true, 512);
	REQUIRE_FALSE(input.buttons[28]);
	REQUIRE(input.axis == 0);
	input.session_complete(true, {});
	input.poll(false, 512);
	REQUIRE(input.buttons[28] == 0x80);
	REQUIRE(input.buttons[29] == 0x80);
	REQUIRE(input.axis == 0);
	input.poll(true, 512);
	REQUIRE(input.axis == 32);
	input.poll(true, 512);
	REQUIRE(input.axis == 0);
}

TEST_CASE("Speed Editor drops pending and published input when a session ends", "[osd]")
{
	using namespace std::chrono_literals;
	osd::speed_editor_input input;
	auto const now = osd::speed_editor_input::clock::time_point{};
	uint8_t const keys[13] = { 4, 60 };
	uint8_t const jog[] = { 3, 0, 104, 1, 0, 0, 0 };

	input.connected();
	input.session_started();
	input.session_complete(true, now);
	input.report(keys);
	input.report(jog);
	input.poll(true, 512);
	REQUIRE(input.buttons[60] == 0x80);
	REQUIRE(input.axis == 32);
	input.report(jog);

	SECTION("Removal while a button is held")
	{
		input.disconnected();
		REQUIRE_FALSE(input.ready());
		REQUIRE_FALSE(input.buttons[60]);
		REQUIRE(input.axis == 0);
		input.connected();
		REQUIRE(input.session_due(now));
	}
	SECTION("Failed renewal and retry")
	{
		input.session_started();
		input.session_complete(false, now);
		REQUIRE_FALSE(input.ready());
		REQUIRE_FALSE(input.buttons[60]);
		REQUIRE(input.axis == 0);
		REQUIRE_FALSE(input.session_due(now + 4s));
		input.report(keys);
		input.report(jog);
		REQUIRE(input.session_due(now + 5s));
	}
	SECTION("Focus loss")
	{
		input.reset();
		REQUIRE(input.ready());
		REQUIRE_FALSE(input.session_due(now + 1min));
		input.poll(true, 512);
		REQUIRE_FALSE(input.buttons[60]);
		REQUIRE(input.axis == 0);
		return;
	}

	input.session_started();
	input.session_complete(true, now + 5s);
	input.poll(true, 512);
	REQUIRE_FALSE(input.buttons[60]);
	REQUIRE(input.axis == 0);
}

TEST_CASE("Speed Editor renewal uses the time USB work finished", "[osd]")
{
	using namespace std::chrono_literals;
	osd::speed_editor_input input;
	auto const completed = osd::speed_editor_input::clock::time_point{} + 1min;
	input.connected();
	input.session_started();
	input.session_complete(true, completed);
	REQUIRE_FALSE(input.session_due(completed + 299s));
	REQUIRE(input.session_due(completed + 5min));
	// A completion collected after a long focus loss is already due.
	REQUIRE(input.session_due(completed + 10min));
}
