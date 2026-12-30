#pragma once

// Everything Settle does to actors, their 3D and its own state runs from here, on the game's main thread.
//
// SKSE's AddTask is NOT the main thread: its queue is emptied by the game's job threads (Settle 2.0.1's own log shows
// eight different threads), while the main thread keeps running. Settle 2.0.1 therefore changed skeletons and its own
// tables from several threads at once. Now jobs are queued here and run once per frame in the late-frame hook, right
// after FSMP has written the simulated cloth for the frame (no physics step is running then).

namespace settle::mainq
{
	// Queue a job for the next frame. Any thread.
	void Post(std::function<void()> a_job);

	// Installs the late-frame hook (after FSMP's own hook on the same call). If the call is not where it should be, a
	// timer thread runs the queue through SKSE tasks instead. a_everyFrame runs once per frame after the queue.
	// Returns true if the hook is in place.
	bool Start(std::function<void()> a_everyFrame);
	bool Hooked();

	// Held while jobs run. SKSE messages (loading a save) can come on another thread: take it there too.
	std::recursive_mutex& Lock();
}
