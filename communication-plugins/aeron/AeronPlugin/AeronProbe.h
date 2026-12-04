#pragma once

#include <atomic>

namespace Graftcode::Plugins::Aeron
{
	// Counts real aeron_driver_start / aeron_driver_close calls. configure() must not move the start count.
	std::atomic<int>& MediaDriverStartCalls();
	std::atomic<int>& MediaDriverCloseCalls();
}
