// license:BSD-3-Clause
#ifndef MAME_OSD_MODULES_INPUT_SPEED_EDITOR_H
#define MAME_OSD_MODULES_INPUT_SPEED_EDITOR_H

#include <array>
#include <chrono>
#include <cstdint>
#include <span>

namespace osd {

struct speed_editor_state
{
	using button_state = std::array<uint8_t, 61>;

	button_state buttons{};
	int64_t pending = 0, remainder = 0;

	void report(std::span<uint8_t const> data)
	{
		if (data.size() == 7 && data[0] == 3 && (data[1] == 0 || data[1] == 2))
		{
			uint32_t const raw = data[2] | (data[3] << 8) | (data[4] << 16) | (uint32_t(data[5]) << 24);
			pending += int32_t(raw);
		}
		else if (data.size() == 13 && data[0] == 4)
		{
			// Each report replaces the entire set of held buttons.
			buttons.fill(0);
			for (unsigned i = 1; i < data.size(); i += 2)
			{
				unsigned const key = data[i] | (data[i + 1] << 8);
				if (key && key < buttons.size())
					buttons[key] = 0x80;
			}
		}
	}

	int32_t consume(int units_per_pixel)
	{
		// Empirical magic number for one step at 100% sensitivity.
		// A larger divisor slows the dial. Carry fractions across frames.
		constexpr int units_per_step = 5760;
		int64_t const scaled = pending * units_per_pixel + remainder;
		pending = 0;
		remainder = scaled % units_per_step;
		return int32_t(scaled / units_per_step);
	}
};

// Accept reports as soon as the device matches, including those delivered
// before the first poll. Only expose them to MAME after session setup.
struct speed_editor_input
{
	using clock = std::chrono::steady_clock;

	speed_editor_state::button_state buttons{};
	int32_t axis = 0;

	void reset()
	{
		m_reports = {};
		buttons.fill(0);
		axis = 0;
	}

	void connected()
	{
		m_phase = phase::STARTING;
		m_next_session = {};
	}

	void disconnected()
	{
		m_phase = phase::IDLE;
		reset();
	}

	bool ready() const { return m_phase == phase::ACTIVE; }
	bool session_due(clock::time_point now) const { return now >= m_next_session; }

	void session_started()
	{
		if (!ready())
			m_phase = phase::STARTING;
	}

	void session_complete(bool success, clock::time_point completed)
	{
		using namespace std::chrono_literals;
		// Magic intervals: renew proactively, but back off after a failed request.
		// Polling may have stopped while MAME was in the background.
		m_next_session = completed + (success ? 5min : 5s);
		m_phase = success ? phase::ACTIVE : phase::IDLE;
		if (!success)
			reset();
	}

	void report(std::span<uint8_t const> data)
	{
		if (m_phase != phase::IDLE)
			m_reports.report(data);
	}

	void poll(bool relative_reset, int units_per_pixel)
	{
		if (ready())
		{
			buttons = m_reports.buttons;
			if (relative_reset)
				axis = m_reports.consume(units_per_pixel);
		}
	}

private:
	enum class phase { IDLE, STARTING, ACTIVE };
	phase m_phase = phase::IDLE;
	clock::time_point m_next_session{};
	speed_editor_state m_reports;
};

} // namespace osd

#endif
