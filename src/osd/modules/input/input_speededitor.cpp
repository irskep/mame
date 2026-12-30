// license:BSD-3-Clause
// Blackmagic Design DaVinci Resolve Speed Editor USB input on macOS

#include "input_module.h"

#if defined(SDLMAME_MACOSX) || defined(OSD_MAC)

#include "input_common.h"
#include "speed_editor.h"
#include "speed_editor_session.h"
#include "interface/inputseq.h"
#include "modules/lib/osdobj_common.h"

#include "inpttype.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <dispatch/dispatch.h>
#include <IOKit/hid/IOHIDManager.h>

namespace osd {

namespace {

class speed_editor_device : public device_info
{
public:
	using device_info::device_info;

	~speed_editor_device() override
	{
		close_manager();
	}

	void configure(input_device &device) override
	{
		device.add_item("Jog wheel", {}, ITEM_ID_XAXIS, generic_axis_get_state<s32>, &m_input.axis);

		// MAME maps mouse buttons 1, 3, 2 to player buttons 1, 2, 3.
		// Keep this order stable as saved configurations use the item IDs.
		static constexpr struct { unsigned code; char const *name; } keys[] = {
			{ 60, "Stop/Play" }, { 15, "Cut" }, { 17, "Smooth Cut" },
			{ 1, "Smart Insert" }, { 2, "Append" }, { 3, "Ripple Overwrite" },
			{ 4, "Close Up" }, { 5, "Place On Top" }, { 6, "Source Overwrite" },
			{ 9, "Trim In" }, { 10, "Trim Out" }, { 11, "Roll" },
			{ 12, "Slip Source" }, { 13, "Slip Dest" }, { 14, "Transition Duration" },
			{ 7, "In" }, { 16, "Dissolve" }, { 8, "Out" },
			{ 26, "Source" }, { 27, "Timeline" }, { 28, "Shuttle" },
			{ 29, "Jog" }, { 30, "Scroll" }, { 31, "Sync Bin" },
			{ 34, "Transition" }, { 37, "Video Only" }, { 38, "Audio Only" },
			{ 43, "Ripple Delete" }, { 44, "Audio Level" }, { 45, "Full View" },
			{ 46, "Snap" }, { 47, "Split" }, { 48, "Live Overwrite" }, { 49, "Esc" },
			{ 51, "Cam 1" }, { 52, "Cam 2" }, { 53, "Cam 3" },
			{ 54, "Cam 4" }, { 55, "Cam 5" }, { 56, "Cam 6" },
			{ 57, "Cam 7" }, { 58, "Cam 8" }, { 59, "Cam 9" }
		};
		static_assert(std::size(keys) <= INPUT_MAX_BUTTONS + INPUT_MAX_ADD_SWITCH);
		input_device::assignment_vector assignments;
		for (unsigned i = 0; i < std::size(keys); ++i)
		{
			auto const id = input_item_id(i < INPUT_MAX_BUTTONS
					? ITEM_ID_BUTTON1 + i
					: ITEM_ID_ADD_SWITCH1 + i - INPUT_MAX_BUTTONS);
			auto const actual = device.add_item(keys[i].name, {}, id, generic_button_get_state<u8>, &m_input.buttons[keys[i].code]);
			input_seq const seq(input_code(DEVICE_CLASS_MOUSE, 0, ITEM_CLASS_SWITCH, ITEM_MODIFIER_NONE, actual));
			switch (keys[i].code)
			{
			case 28: // SHTL
				assignments.emplace_back(IPT_COIN1, SEQ_TYPE_STANDARD, seq);
				break;
			case 29: // JOG
				assignments.emplace_back(IPT_START1, SEQ_TYPE_STANDARD, seq);
				break;
			case 49: // ESC
				assignments.emplace_back(IPT_UI_BACK, SEQ_TYPE_STANDARD, seq);
				assignments.emplace_back(IPT_UI_CANCEL, SEQ_TYPE_STANDARD, seq);
				break;
			}
		}
		device.set_default_assignments(std::move(assignments));
	}

	void poll(bool relative_reset) override
	{
		if (m_retry_manager && !m_device)
		{
			close_manager();
			m_retry_manager = false;
			m_next_open = clock::now() + RETRY_DELAY;
		}
		if (!m_manager && (clock::now() >= m_next_open))
			open_manager();
		update_session();
		m_input.poll(relative_reset, input_device::RELATIVE_PER_PIXEL);
	}

	void reset() override
	{
		// Focus loss clears held inputs without discarding the USB session.
		m_input.reset();
	}

	// Drain removal notifications while unfocused as well.
	static void pump()
	{
		while (CFRunLoopRunInMode(mode(), 0, true) == kCFRunLoopRunHandledSource) { }
	}

private:
	using clock = speed_editor_input::clock;
	static constexpr auto RETRY_DELAY = std::chrono::seconds(5);

	void close_manager()
	{
		m_session.reset();
		m_device = nullptr;
		m_input.disconnected();
		if (m_manager)
		{
			IOHIDManagerUnscheduleFromRunLoop(m_manager, CFRunLoopGetCurrent(), mode());
			IOHIDManagerClose(m_manager, 0);
			CFRelease(m_manager);
			m_manager = nullptr;
		}
	}

	static CFStringRef mode() { return CFSTR("org.mamedev.speededitor"); }

	void open_manager()
	{
		m_manager = IOHIDManagerCreate(nullptr, 0);
		if (!m_manager)
		{
			osd_printf_error("Speed Editor: failed to create HID manager, retrying\n");
			m_next_open = clock::now() + RETRY_DELAY;
			return;
		}
		int const vid = 0x1edb, pid = 0xda0e;
		auto vendor = CFNumberCreate(nullptr, kCFNumberIntType, &vid);
		auto product = CFNumberCreate(nullptr, kCFNumberIntType, &pid);
		void const *fields[] = { CFSTR("VendorID"), CFSTR("ProductID"), CFSTR("Transport") };
		void const *values[] = { vendor, product, CFSTR("USB") };
		auto match = CFDictionaryCreate(nullptr, fields, values, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		IOHIDManagerSetDeviceMatching(m_manager, match);
		CFRelease(match);
		CFRelease(product);
		CFRelease(vendor);

		IOHIDManagerRegisterDeviceMatchingCallback(m_manager, connected, this);
		IOHIDManagerRegisterDeviceRemovalCallback(m_manager, removed, this);
		IOHIDManagerRegisterInputReportCallback(m_manager, input, this);
		IOHIDManagerScheduleWithRunLoop(m_manager, CFRunLoopGetCurrent(), mode());
		IOReturn const status = IOHIDManagerOpen(m_manager, 0);
		if (status != kIOReturnSuccess)
		{
			osd_printf_error("Speed Editor: shared HID open failed (%08x). Check Input Monitoring. Retrying.\n", status);
			close_manager();
			m_next_open = clock::now() + RETRY_DELAY;
		}
	}

	// The worker retains the device, never the input module. On disconnect,
	// drop the result without waiting for USB I/O from the old connection.
	struct session_request
	{
		clock::time_point completed;
		bool success = false;
		std::atomic<bool> done{ false };
	};

	void update_session()
	{
		if (m_session)
		{
			if (!m_session->done.load(std::memory_order_acquire))
				return;
			m_input.session_complete(m_session->success, m_session->completed);
			m_session.reset();
			if (m_input.ready())
				osd_printf_verbose("Speed Editor: session active\n");
			else
				osd_printf_warning("Speed Editor: session failed, retrying\n");
		}
		if (!m_device || !m_input.session_due(clock::now()))
			return;

		m_input.session_started();
		m_session = std::make_shared<session_request>();
		std::weak_ptr<session_request> const request = m_session;
		auto const device = m_device;
		bool const initial = !m_input.ready();
		CFRetain(device);
		dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
			speededitor::SpeedEditorHID client(device);
			bool success = !request.expired() && client.authenticate() && client.transport_ok();
			if (success && initial && !request.expired())
			{
				// Select relative jog mode once per connection.
				uint8_t const jog[] = { 3, 0, 0, 0, 0, 0, 0xff };
				success = IOHIDDeviceSetReport(device, kIOHIDReportTypeOutput, jog[0], jog, sizeof(jog)) == kIOReturnSuccess;
			}
			CFRelease(device);
			if (auto result = request.lock())
			{
				result->completed = clock::now();
				result->success = success;
				result->done.store(true, std::memory_order_release);
			}
		});
	}

	static void connected(void *ctx, IOReturn status, void *, IOHIDDeviceRef device)
	{
		auto &self = *static_cast<speed_editor_device *>(ctx);
		if (status != kIOReturnSuccess)
		{
			osd_printf_warning("Speed Editor: USB match failed (%08x)\n", status);
			// Reopen after draining callbacks, unless another device matched.
			if (!self.m_device)
				self.m_retry_manager = true;
			return;
		}
		if (self.m_device && self.m_device != device)
			osd_printf_warning("Speed Editor: only one USB controller is supported, ignoring additional device\n");
		if (!self.m_device)
		{
			self.m_device = device;
			self.m_retry_manager = false;
			self.m_input.connected();
			self.m_last_mode = -1;
			self.m_seen_keys = false;
			osd_printf_verbose("Speed Editor: USB connected\n");
		}
	}

	static void removed(void *ctx, IOReturn, void *, IOHIDDeviceRef device)
	{
		auto &self = *static_cast<speed_editor_device *>(ctx);
		if (self.m_device == device)
		{
			self.m_device = nullptr;
			self.m_session.reset();
			self.m_input.disconnected();
			osd_printf_verbose("Speed Editor: USB disconnected\n");
		}
	}

	static void input(void *ctx, IOReturn status, void *sender, IOHIDReportType, uint32_t id, uint8_t *data, CFIndex length)
	{
		auto &self = *static_cast<speed_editor_device *>(ctx);
		if (!status && self.m_device && self.m_device == sender && length > 0 && data[0] == id)
		{
			self.m_input.report({ data, size_t(length) });
			if (id == 3 && length == 7 && self.m_last_mode != data[1])
			{
				self.m_last_mode = data[1];
				osd_printf_verbose("Speed Editor: wheel mode %d\n", self.m_last_mode);
				if (data[1] != 0 && data[1] != 2)
					osd_printf_warning("Speed Editor: ignoring non-relative wheel mode %d\n", self.m_last_mode);
			}
			else if (id == 4 && length == 13 && !self.m_seen_keys)
			{
				self.m_seen_keys = true;
				osd_printf_verbose("Speed Editor: received key report\n");
			}
		}
	}

	IOHIDManagerRef m_manager = nullptr;
	IOHIDDeviceRef m_device = nullptr;
	std::shared_ptr<session_request> m_session;
	clock::time_point m_next_open{};
	bool m_retry_manager = false;
	speed_editor_input m_input;
	int m_last_mode = -1;
	bool m_seen_keys = false;
};

class speed_editor_module : public input_module_impl<speed_editor_device, osd_common_t>
{
public:
	speed_editor_module() : input_module_impl(OSD_MOUSEINPUT_PROVIDER, "speededitor") { }

	void input_init(running_machine &machine) override
	{
		input_module_base::input_init(machine);
		create_device<speed_editor_device>(DEVICE_CLASS_MOUSE, "Blackmagic Speed Editor", "USB_1edb_da0e");
	}

	// Device auto-selection happens after input_init. Delay USB access
	// until the mouse class is enabled, including via -dial_device mouse.
	bool should_poll_devices() override
	{
		return manager().class_enabled(DEVICE_CLASS_MOUSE) && input_module_impl::should_poll_devices();
	}

	void before_poll() override
	{
		input_module_impl::before_poll();
		speed_editor_device::pump();
	}
};

} // anonymous namespace

} // namespace osd

MODULE_DEFINITION(MOUSEINPUT_SPEEDEDITOR, osd::speed_editor_module)

#endif // defined(SDLMAME_MACOSX) || defined(OSD_MAC)
