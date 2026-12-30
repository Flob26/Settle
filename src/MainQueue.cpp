#include "MainQueue.h"

namespace settle::mainq
{
	namespace
	{
		std::mutex                         g_queueLock;  // only for g_queue
		std::vector<std::function<void()>> g_queue;
		std::function<void()>              g_everyFrame;
		bool                               g_hooked = false;

		// An exception that leaves Settle here would take the game down with it.
		void Guarded(const std::function<void()>& a_job)
		{
			try {
				a_job();
			} catch (const std::exception& e) {
				SKSE::log::error("a Settle job failed: {}", e.what());
			} catch (...) {
				SKSE::log::error("a Settle job failed");
			}
		}

		void RunFrame()
		{
			std::scoped_lock guard(Lock());
			std::vector<std::function<void()>> jobs;
			{
				std::scoped_lock q(g_queueLock);
				jobs.swap(g_queue);  // jobs queued by these run in the next frame
			}
			for (const auto& job : jobs) {
				Guarded(job);
			}
			if (g_everyFrame) {
				Guarded(g_everyFrame);
			}
		}

		// The call FSMP hooks to send its FrameSync event (FSMP Hooks.h MainHooks::Unk_sub; 1.6.x: 36564 + 0x9DC). FSMP
		// installs its hook at kPostPostLoad, Settle at kDataLoaded, so the original Settle calls here is FSMP's hook:
		// after it returns, FSMP has written this frame's simulated bone transforms.
		struct LateFrame
		{
			static void Thunk(void* a_this)
			{
				func(a_this);
				RunFrame();
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};
	}

	std::recursive_mutex& Lock()
	{
		static std::recursive_mutex lock;
		return lock;
	}

	void Post(std::function<void()> a_job)
	{
		std::scoped_lock q(g_queueLock);
		g_queue.push_back(std::move(a_job));
	}

	bool Hooked() { return g_hooked; }

	bool Start(std::function<void()> a_everyFrame)
	{
		static bool started = false;
		if (started) {
			return g_hooked;
		}
		started = true;
		g_everyFrame = std::move(a_everyFrame);

		const std::size_t offAE = REL::Module::IsAtLeast(REL::Version(1, 7, 99, 0)) ? 0x9EE : 0x9DC;
		REL::Relocation<std::uintptr_t> site{ REL::VariantID(35565, 36564, 0x05BAB10), REL::VariantOffset(0x56D, offAE, 0x611) };
		if (*reinterpret_cast<const std::uint8_t*>(site.address()) == 0xE8) {
			SKSE::AllocTrampoline(14);
			LateFrame::func = SKSE::GetTrampoline().write_call<5>(site.address(), LateFrame::Thunk);
			g_hooked = true;
			SKSE::log::info("late-frame hook installed (Settle runs once per frame, right after FSMP's frame sync)");
			return true;
		}

		SKSE::log::warn("late-frame hook: unexpected code at the frame-sync call; Settle runs through SKSE tasks, freeze is off");
		std::thread([]() {
			std::atomic<bool> waiting{ false };
			for (;;) {
				std::this_thread::sleep_for(std::chrono::milliseconds(50));
				if (!waiting.exchange(true)) {  // never more than one in SKSE's queue (it does not run in every menu)
					SKSE::GetTaskInterface()->AddTask([&waiting]() {
						RunFrame();
						waiting = false;
					});
				}
			}
		}).detach();
		return false;
	}
}
